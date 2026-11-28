/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_eq.c — §11.11's five biquads, their headroom, and §11.12's scalar.
 *
 * The header states the contract. This file states the arithmetic.
 *
 * The biquads are the RBJ cookbook's peaking filter, written in the form the
 * cookbook uses and then normalised so a0 is exactly 1.0:
 *
 *     A     = 10^(dB/40)                       the amplitude parameter
 *     w0    = 2*pi*f0/Fs
 *     alpha = sin(w0)/(2Q)
 *     b0 = 1 + alpha*A     b1 = -2*cos(w0)     b2 = 1 - alpha*A
 *     a0 = 1 + alpha/A     a1 = -2*cos(w0)     a2 = 1 - alpha/A
 *
 * The peaking response at f0 is A^2, which is why a band of g dB declares the
 * gain 10^(g/20): that is A^2, and it is what `gain_q29` stores. Outside the
 * band the response returns to 1.0.
 *
 * The coefficient builder runs at set-up, never in the sample path. It uses
 * `den_audio_round_shift64` because its intermediate Q30 values exceed an
 * int32; the sample path uses the saturating 32-bit form because a sample that
 * would leave the range is a click rather than a filter shape. There is no `/`
 * and no `%` here: the two reciprocals are a 31-step binary search over an
 * integer quotient, which is a shift, a multiply and a compare per step.
 *
 * The cos and alpha tables are compiled constants for the two rates §11.5
 * permits. The A table is a 25-entry 1 dB grid; the gain a caller asks for is
 * snapped to the nearest entry and the band reports the snapped value, so the
 * number in `band[i].gain_q29` is always the number the biquad applies.
 */
#include "den_audio_eq.h"

#include "den_audio_fixed.h"

/* Five bands, fixed at the engine's corners. The Q is Q16.16; 46341 is
 * 0.70710678 and 65536 is 1.0. */
typedef struct
{
    uint32_t corner_hz;
    uint32_t q_q16;
} den_audio_eq_shape;

static const den_audio_eq_shape s_shape[DEN_AUDIO_EQ_BANDS] = {
    { 60u,    46341u },
    { 240u,   65536u },
    { 1000u,  65536u },
    { 3500u,  65536u },
    { 10000u, 46341u },
};

/* cos(w0) and sin(w0)/(2Q) in Q30, per rate and band. These are the only
 * trigonometry the engine needs; computing them on the device would need a
 * divide and a sine table, and neither belongs in a booting player.
 *
 * s_shape above and s_shape_coef here are one table split in two: the rows must
 * stay in the same order and describe the same corner and Q. A change to one is
 * a change to both. */
typedef struct
{
    int32_t cos_q30;
    int32_t alpha_q30;
} den_audio_eq_shape_coef;

static const den_audio_eq_shape_coef s_shape_coef[2][DEN_AUDIO_EQ_BANDS] = {
    {
        { 1073702591, 6490410 },
        { 1073114152, 18354297 },
        { 1062862106, 76232619 },
        { 942983234, 256760650 },
        { 156250068, 751168232 },
    },
    {
        { 1073708707, 5963075 },
        { 1073211997, 16863523 },
        { 1064555814, 70075716 },
        { 963009773, 237451932 },
        { 277904834, 733379306 },
    },
};

/* The 1 dB grid. `s_sqrt_a_q30` is A^(1/2) in Q30, from which A = sqrtA^2 and
 * the band gain A^2 = sqrtA^4 are two rounded multiplies; the second table is
 * the resulting Q29 gain, so the snap does not have to recompute it and a
 * caller can read the exact numbers the engine uses. */
static const int32_t s_sqrt_a_q30[DEN_AUDIO_EQ_GAIN_STEPS] = {
    760150998,  782347808,  805192776,  828704830,  852903448,
    877808678,  903441154,  929822112,  956973408,  984917536,
    1013677647, 1043277569, 1073741824, 1105095651, 1137365027,
    1170576685, 1204758142, 1239937715, 1276144550, 1313408643,
    1351760868, 1391232998, 1431857735, 1473668736, 1516700640,
};

static const int32_t s_gain_q29[DEN_AUDIO_EQ_GAIN_STEPS] = {
    134855876,  151310782,  169773489,  190488988,  213732160,
    239811427,  269072847,  301904700,  338742645,  380075499,
    426451723,  478486704,  536870912,  602379070,  675880434,
    758350319,  850883055,  954706490,  1071198301, 1201904259,
    1348558759, 1513107815, 1697734893, 1904889880, 2137321598,
};

/* The fixture table. These are not the §4.7 list; they are curves that between
 * them exercise every band, a boost, a cut and both ends of the grid. */
static const den_audio_eq_preset s_presets[] = {
    {
        "flat",
        { DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29,
          DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29 }
    },
    {
        "bass",
        { 1071198301, 758350319, DEN_AUDIO_EQ_UNITY_Q29,
          DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29 }
    },
    {
        "treble",
        { DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29,
          758350319, 1071198301 }
    },
    {
        "vocal",
        { 426451723, 675880434, 1071198301, 758350319, 478486704 }
    },
    {
        "loudness",
        { 954706490, DEN_AUDIO_EQ_UNITY_Q29, 426451723,
          DEN_AUDIO_EQ_UNITY_Q29, 954706490 }
    },
};

/* floor(2^(30+fractional_bits) / denominator), in Q30. The binary search is
 * 31 steps of a 64-bit multiply and a compare; it is the divide §11.4 says not
 * to put in the audio path, done once at set-up, written without `/`. The
 * denominator is a normalised a0 (near 1.0, Q30) or the headroom (Q16.16); the
 * quotient is at most 2.0, so the search's upper bound is INT32_MAX. */
static int32_t den_audio_eq_recip_q30(uint32_t denominator,
                                       uint8_t fractional_bits)
{
    const uint64_t target = (uint64_t)1u << (30u + fractional_bits);
    uint32_t low = 0u;
    uint32_t high = 0x7FFFFFFFu;

    while (low < high)
    {
        const uint32_t mid = low + ((high - low + 1u) >> 1);

        if ((uint64_t)mid * (uint64_t)denominator <= target)
        {
            low = mid;
        }
        else
        {
            high = mid - 1u;
        }
    }
    return (int32_t)low;
}

/* The nearest 1 dB step, by absolute distance in Q29. A request outside the
 * grid is refused rather than clamped: silently moving a +14 dB request to
 * +12 dB is the kind of "it looks applied" that §11.11's declared headroom is
 * meant to make impossible. */
static int den_audio_eq_step(int32_t gain_q29, uint32_t *step)
{
    uint32_t i;
    uint32_t best = 0u;
    int64_t best_diff = 0x7FFFFFFFFFFFFFFFLL;

    if ((gain_q29 < s_gain_q29[0]) ||
        (gain_q29 > s_gain_q29[DEN_AUDIO_EQ_GAIN_STEPS - 1u]))
    {
        return 0;
    }
    for (i = 0u; i < DEN_AUDIO_EQ_GAIN_STEPS; i++)
    {
        const int64_t difference = (int64_t)s_gain_q29[i] - (int64_t)gain_q29;
        const int64_t magnitude = (difference < 0) ? -difference : difference;

        if (magnitude < best_diff)
        {
            best_diff = magnitude;
            best = i;
        }
    }
    *step = best;
    return 1;
}

/* The RBJ peaking coefficients for one band and one grid step, Q29, a0 = 1. */
static void den_audio_eq_build_coef(den_audio_eq_coef *coef, uint32_t rate_index,
                                     uint32_t band, uint32_t step)
{
    const int32_t cos_q30 = s_shape_coef[rate_index][band].cos_q30;
    const int32_t alpha_q30 = s_shape_coef[rate_index][band].alpha_q30;
    const int32_t sqrt_a_q30 = s_sqrt_a_q30[step];
    int32_t a_q30;
    int32_t inv_a_q30;
    int32_t inv_a0_q30;
    int64_t b0_q30;
    int64_t b1_q30;
    int64_t b2_q30;
    int64_t a0_q30;
    int64_t a2_q30;
    int64_t term;

    a_q30 = (int32_t)den_audio_round_shift64(
        (int64_t)sqrt_a_q30 * (int64_t)sqrt_a_q30, 30u);
    inv_a_q30 = den_audio_eq_recip_q30((uint32_t)a_q30, 30u);

    term = den_audio_round_shift64((int64_t)alpha_q30 * (int64_t)a_q30, 30u);
    b0_q30 = (int64_t)DEN_AUDIO_EQ_UNITY_Q30 + term;
    b2_q30 = (int64_t)DEN_AUDIO_EQ_UNITY_Q30 - term;

    term = den_audio_round_shift64((int64_t)alpha_q30 * (int64_t)inv_a_q30, 30u);
    a0_q30 = (int64_t)DEN_AUDIO_EQ_UNITY_Q30 + term;
    a2_q30 = (int64_t)DEN_AUDIO_EQ_UNITY_Q30 - term;

    b1_q30 = -2 * (int64_t)cos_q30;
    inv_a0_q30 = den_audio_eq_recip_q30((uint32_t)a0_q30, 30u);

    /* a0 is normalised to 1.0; the shift is 31 because the product is Q60 and
     * the coefficient is Q29. Q29 covers the builder's unnormalised b0 (2.396
     * at 10 kHz, +12 dB) with room to spare; the normalised value is stored. */
    coef->b0_q29 = (int32_t)den_audio_round_shift64(
        b0_q30 * (int64_t)inv_a0_q30, 31u);
    coef->b1_q29 = (int32_t)den_audio_round_shift64(
        b1_q30 * (int64_t)inv_a0_q30, 31u);
    coef->b2_q29 = (int32_t)den_audio_round_shift64(
        b2_q30 * (int64_t)inv_a0_q30, 31u);
    /* The peaking filter's b1 and a1 are both -2cos/a0. */
    coef->a1_q29 = coef->b1_q29;
    coef->a2_q29 = (int32_t)den_audio_round_shift64(
        a2_q30 * (int64_t)inv_a0_q30, 31u);
}

/* max(1, gain) times the guard, Q16.16. A cut still declares the guard: its
 * biquad does not raise a steady-state peak, but the guard is the margin that
 * covers the coefficient quantisation and the sample path's rounding. A 0 dB
 * band is skipped by the stage and declares exactly 1.0. */
static int32_t den_audio_eq_band_headroom(int32_t gain_q29)
{
    const int64_t peak = (gain_q29 > DEN_AUDIO_EQ_UNITY_Q29)
                             ? (int64_t)gain_q29
                             : (int64_t)DEN_AUDIO_EQ_UNITY_Q29;

    return (int32_t)((peak * (int64_t)(DEN_AUDIO_EQ_UNITY_Q16 +
                                       DEN_AUDIO_EQ_HEADROOM_GUARD_Q16)) >> 29);
}

/* Recomputes `bypass` from the switch and the work to do, and starts a stage
 * that was skipped from zero state rather than from the history it had before
 * the skip. */
static void den_audio_eq_update_bypass(den_audio_eq *eq)
{
    uint8_t bypass;
    uint32_t channel;
    uint32_t band;

    bypass = ((eq->enabled == 0u) ||
              ((eq->bands_active == 0u) && (eq->replaygain_on == 0u))) ? 1u : 0u;
    if ((eq->bypass != 0u) && (bypass == 0u))
    {
        for (channel = 0u; channel < 2u; channel++)
        {
            for (band = 0u; band < DEN_AUDIO_EQ_BANDS; band++)
            {
                eq->state[channel][band].s1 = 0;
                eq->state[channel][band].s2 = 0;
            }
        }
    }
    eq->bypass = (uint8_t)((bypass != 0u) ? 1u : 0u);
}

/* The one place a curve is built and committed. Everything is computed into
 * locals first, so a refused curve changes nothing; the commit is the last
 * block. */
static int den_audio_eq_rebuild(den_audio_eq *eq,
                                 const int32_t gain_q29[DEN_AUDIO_EQ_BANDS],
                                 int32_t replaygain_q29, uint8_t replaygain_on)
{
    den_audio_eq_band bands[DEN_AUDIO_EQ_BANDS];
    den_audio_eq_coef coefs[DEN_AUDIO_EQ_BANDS];
    int64_t total_q16 = DEN_AUDIO_EQ_UNITY_Q16;
    uint8_t active = 0u;
    uint32_t i;

    if ((eq->rate != DEN_AUDIO_EQ_RATE_44100) &&
        (eq->rate != DEN_AUDIO_EQ_RATE_48000))
    {
        return 0;
    }

    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        uint32_t step;

        if (den_audio_eq_step(gain_q29[i], &step) == 0)
        {
            return 0;
        }
        bands[i].corner_hz = s_shape[i].corner_hz;
        bands[i].q_q16 = s_shape[i].q_q16;
        bands[i].gain_q29 = s_gain_q29[step];
        bands[i].headroom_q16 =
            (bands[i].gain_q29 == DEN_AUDIO_EQ_UNITY_Q29)
                ? DEN_AUDIO_EQ_UNITY_Q16
                : den_audio_eq_band_headroom(bands[i].gain_q29);
        den_audio_eq_build_coef(&coefs[i], eq->rate_index, i, step);

        if (bands[i].gain_q29 != DEN_AUDIO_EQ_UNITY_Q29)
        {
            active = 1u;
            total_q16 = (total_q16 * (int64_t)bands[i].headroom_q16) >> 16;
            if (total_q16 > (int64_t)DEN_AUDIO_EQ_MAX_HEADROOM_Q16)
            {
                return 0;
            }
        }
    }

    if ((replaygain_on != 0u) &&
        (replaygain_q29 > DEN_AUDIO_EQ_UNITY_Q29))
    {
        const int32_t rg_headroom_q16 = (int32_t)(
            ((int64_t)replaygain_q29 *
             (int64_t)(DEN_AUDIO_EQ_UNITY_Q16 +
                       DEN_AUDIO_EQ_HEADROOM_GUARD_Q16)) >> 29);

        total_q16 = (total_q16 * (int64_t)rg_headroom_q16) >> 16;
        if (total_q16 > (int64_t)DEN_AUDIO_EQ_MAX_HEADROOM_Q16)
        {
            return 0;
        }
    }

    /* Commit. A band that was at 0 dB was skipped in the sample path, so its
     * history is not the input's; start it at zero when it starts working. */
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        if ((eq->band[i].gain_q29 == DEN_AUDIO_EQ_UNITY_Q29) &&
            (bands[i].gain_q29 != DEN_AUDIO_EQ_UNITY_Q29))
        {
            eq->state[0][i].s1 = 0;
            eq->state[0][i].s2 = 0;
            eq->state[1][i].s1 = 0;
            eq->state[1][i].s2 = 0;
        }
        eq->band[i] = bands[i];
        eq->coef[i] = coefs[i];
    }
    eq->headroom_q16 = (int32_t)total_q16;
    eq->attenuation_q30 =
        den_audio_eq_recip_q30((uint32_t)total_q16, 16u);
    eq->replaygain_q29 = replaygain_q29;
    eq->replaygain_on = (uint8_t)((replaygain_on != 0u) ? 1u : 0u);
    eq->bands_active = (uint8_t)((active != 0u) ? 1u : 0u);
    den_audio_eq_update_bypass(eq);
    return 1;
}

/* One biquad, transposed direct form II, with the state carrying ten
 * fractional bits. The coefficients are Q29, so a coefficient times a Q15.10
 * word is Q44.10 and one rounded shift by 29 brings it back to Q15.10. The
 * state is int64 because the last band's input can be the previous bands'
 * headroom-wide output; at Q15.10 that is still three hundred million, and a
 * Q29 coefficient times it is three hundred quadrillion, comfortably inside a
 * 64-bit word. The output is rounded once, at the return: rounding the state
 * every sample would put the rounding noise inside the 60 Hz pole and ring up. */
static int32_t den_audio_eq_biquad(den_audio_eq_state *state,
                                    const den_audio_eq_coef *coef, int32_t x)
{
    /* Q15 -> Q15.10 by multiplication: a signed left shift of a negative value
     * is undefined, and the samples here are signed. */
    const int64_t x_q10 = (int64_t)x * 1024;
    const int64_t y_q10 = den_audio_round_shift64(
                              (int64_t)coef->b0_q29 * x_q10, 29u) + state->s1;
    const int64_t s1 = den_audio_round_shift64(
                           (int64_t)coef->b1_q29 * x_q10, 29u)
                       - den_audio_round_shift64(
                           (int64_t)coef->a1_q29 * y_q10, 29u) + state->s2;
    const int64_t s2 = den_audio_round_shift64(
                           (int64_t)coef->b2_q29 * x_q10, 29u)
                       - den_audio_round_shift64(
                           (int64_t)coef->a2_q29 * y_q10, 29u);

    state->s1 = s1;
    state->s2 = s2;
    return den_audio_round_shift32(y_q10, 10u);
}

int den_audio_eq_init(den_audio_eq *eq, uint32_t sample_rate)
{
    uint32_t band;
    uint32_t channel;
    static const int32_t flat[DEN_AUDIO_EQ_BANDS] = {
        DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29,
        DEN_AUDIO_EQ_UNITY_Q29, DEN_AUDIO_EQ_UNITY_Q29
    };

    if (eq == 0)
    {
        return 0;
    }
    eq->rate = 0u;
    eq->rate_index = (uint8_t)0u;
    eq->enabled = (uint8_t)0u;
    eq->replaygain_on = (uint8_t)0u;
    eq->bypass = (uint8_t)1u;
    eq->bands_active = (uint8_t)0u;
    eq->multiplies = 0u;
    eq->clipped = 0u;
    eq->headroom_q16 = DEN_AUDIO_EQ_UNITY_Q16;
    eq->attenuation_q30 = DEN_AUDIO_EQ_UNITY_Q30;
    eq->replaygain_q29 = DEN_AUDIO_EQ_UNITY_Q29;
    for (channel = 0u; channel < 2u; channel++)
    {
        for (band = 0u; band < DEN_AUDIO_EQ_BANDS; band++)
        {
            eq->state[channel][band].s1 = 0;
            eq->state[channel][band].s2 = 0;
        }
    }
    if ((sample_rate != DEN_AUDIO_EQ_RATE_44100) &&
        (sample_rate != DEN_AUDIO_EQ_RATE_48000))
    {
        return 0;
    }
    eq->rate = sample_rate;
    eq->rate_index = (uint8_t)((sample_rate == DEN_AUDIO_EQ_RATE_44100)
                                   ? 0u : 1u);
    /* The flat curve cannot fail: every gain is on the grid, the product is
     * unity and the rate is one of the two above. If it ever does, the stage is
     * left unusable rather than half-built. */
    if (den_audio_eq_rebuild(eq, flat, DEN_AUDIO_EQ_UNITY_Q29, 0u) == 0)
    {
        eq->rate = 0u;
        eq->bypass = (uint8_t)1u;
        return 0;
    }
    return 1;
}

int den_audio_eq_set_enabled(den_audio_eq *eq, uint8_t enabled)
{
    if (eq == 0)
    {
        return 0;
    }
    eq->enabled = (uint8_t)((enabled != 0u) ? 1u : 0u);
    den_audio_eq_update_bypass(eq);
    return 1;
}

int den_audio_eq_set_curve(den_audio_eq *eq,
                            const int32_t gain_q29[DEN_AUDIO_EQ_BANDS])
{
    if ((eq == 0) || (gain_q29 == 0))
    {
        return 0;
    }
    return den_audio_eq_rebuild(eq, gain_q29, eq->replaygain_q29,
                                 eq->replaygain_on);
}

int den_audio_eq_set_band(den_audio_eq *eq, uint32_t index, int32_t gain_q29)
{
    int32_t gains[DEN_AUDIO_EQ_BANDS];
    uint32_t i;

    if ((eq == 0) || (index >= DEN_AUDIO_EQ_BANDS))
    {
        return 0;
    }
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        gains[i] = eq->band[i].gain_q29;
    }
    gains[index] = gain_q29;
    return den_audio_eq_set_curve(eq, gains);
}

int den_audio_eq_set_preset(den_audio_eq *eq, const den_audio_eq_preset *preset)
{
    if ((eq == 0) || (preset == 0))
    {
        return 0;
    }
    return den_audio_eq_set_curve(eq, preset->gain_q29);
}

int den_audio_eq_set_replaygain(den_audio_eq *eq, int32_t gain_q29,
                                 uint8_t enabled)
{
    int32_t gains[DEN_AUDIO_EQ_BANDS];
    uint32_t i;

    if (eq == 0)
    {
        return 0;
    }
    if (enabled != 0u)
    {
        if ((gain_q29 < DEN_AUDIO_EQ_REPLAYGAIN_MIN_Q29) ||
            (gain_q29 > DEN_AUDIO_EQ_REPLAYGAIN_MAX_Q29))
        {
            return 0;
        }
    }
    else
    {
        gain_q29 = DEN_AUDIO_EQ_UNITY_Q29;
    }
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        gains[i] = eq->band[i].gain_q29;
    }
    return den_audio_eq_rebuild(eq, gains, gain_q29,
                                 (enabled != 0u) ? 1u : 0u);
}

uint32_t den_audio_eq_apply(den_audio_eq *eq, int16_t *interleaved,
                            uint32_t samples)
{
    uint32_t i;

    if ((eq == 0) || (interleaved == 0) || (samples == 0u) ||
        ((samples & 1u) != 0u))
    {
        return 0u;
    }
    if (eq->bypass != 0u)
    {
        return samples;
    }

    for (i = 0u; i < samples; i++)
    {
        const uint32_t channel = i & 1u;
        int32_t value = (int32_t)interleaved[i];
        uint32_t band;

        if (eq->bands_active != 0u)
        {
            for (band = 0u; band < DEN_AUDIO_EQ_BANDS; band++)
            {
                if (eq->band[band].gain_q29 == DEN_AUDIO_EQ_UNITY_Q29)
                {
                    continue;
                }
                value = den_audio_eq_biquad(&eq->state[channel][band],
                                             &eq->coef[band], value);
            }
        }
        if (eq->attenuation_q30 != DEN_AUDIO_EQ_UNITY_Q30)
        {
            value = den_audio_round_shift32(
                (int64_t)value * (int64_t)eq->attenuation_q30, 30u);
        }
        if (eq->replaygain_on != 0u)
        {
            value = den_audio_round_shift32(
                (int64_t)value * (int64_t)eq->replaygain_q29, 29u);
        }
        if (value > DEN_AUDIO_MAX16)
        {
            value = DEN_AUDIO_MAX16;
            eq->clipped++;
        }
        else if (value < DEN_AUDIO_MIN16)
        {
            value = DEN_AUDIO_MIN16;
            eq->clipped++;
        }
        interleaved[i] = (int16_t)value;
        eq->multiplies++;
    }
    return samples;
}

uint32_t den_audio_eq_multiplies(const den_audio_eq *eq)
{
    return (eq == 0) ? 0u : eq->multiplies;
}

uint32_t den_audio_eq_clipped(const den_audio_eq *eq)
{
    return (eq == 0) ? 0u : eq->clipped;
}

int den_audio_eq_is_bypassed(const den_audio_eq *eq)
{
    return (eq == 0) ? 1 : ((eq->bypass != 0u) ? 1 : 0);
}

int32_t den_audio_eq_gain_min_q29(void)
{
    return s_gain_q29[0];
}

int32_t den_audio_eq_gain_max_q29(void)
{
    return s_gain_q29[DEN_AUDIO_EQ_GAIN_STEPS - 1u];
}

uint32_t den_audio_eq_preset_count(void)
{
    return (uint32_t)(sizeof(s_presets) / sizeof(s_presets[0]));
}

const den_audio_eq_preset *den_audio_eq_preset_at(uint32_t index)
{
    return (index < den_audio_eq_preset_count()) ? &s_presets[index] : 0;
}

const den_audio_eq_band *den_audio_eq_band_at(const den_audio_eq *eq,
                                               uint32_t index)
{
    return ((eq == 0) || (index >= DEN_AUDIO_EQ_BANDS)) ? 0 : &eq->band[index];
}
