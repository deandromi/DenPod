/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_eq.c — §11.11's three rules as assertions, and §11.12's shared headroom.
 *
 * The suite is deliberately blunt about the evidence it is producing:
 *
 *   1. Bypass is proved with a *non-flat* curve: a bass preset is applied, the
 *      block is seen to change, the stage is switched off, and the next block
 *      is byte-identical with the multiply counter standing still. "No
 *      multiply" is therefore a counted fact, not a claim about intent.
 *   2. Every preset and the extreme of a person's curve is driven with
 *      full-scale DC (+32767 and -32768), alternating, opposite-channel
 *      alternating, and a full-scale sine at each of the five corners. The
 *      final clamp's counter must stay at zero, which is the only honest way to
 *      say the 32-bit accumulator never left the 16-bit range: the output type
 *      is int16, so "in range" is the clamp; "did not clip" is the counter.
 *   3. The headroom is checked twice: the stored per-band declaration against
 *      max(1, gain) times the guard, and the stage's total against the product
 *      of those declarations. The attenuation is then checked as the reciprocal
 *      within one Q30 least-significant bit.
 *
 * The boundary's unit is the decibel. The suite passes int8 decibels and reads
 * the Q29 the engine stored, and it walks all 25 steps to prove the grid is the
 * contract rather than a rounding rule: there is no input between steps to
 * snap.
 *
 * The sines are generated with libm in the suite. That is a host test, not an
 * image: the module under test is compiled for the device and refused a
 * floating-point helper by `audio-checks`; the test vector generator is not in
 * that object and never will be.
 */
#include "den_test.h"

#include "den_audio_eq.h"
#include "den_audio_fixed.h"

#include <math.h>

#define BLOCK 4096u
#define TAIL  1024u

/* The engine's Q29 value of each 1 dB step, copied from the contract so the
 * suite can name the number it expects instead of asking the engine what it
 * just did. Index 0 is -12 dB, index 24 is +12 dB. */
static const int32_t s_gain_q29[DEN_AUDIO_EQ_GAIN_STEPS] = {
    134855876,  151310782,  169773489,  190488988,  213732160,
    239811427,  269072847,  301904700,  338742645,  380075499,
    426451723,  478486704,  536870912,  602379070,  675880434,
    758350319,  850883055,  954706490,  1071198301, 1201904259,
    1348558759, 1513107815, 1697734893, 1904889880, 2137321598,
};

/* Named Q29 values for the tests that still speak Q29: the ReplayGain scalar
 * and the gain a curve's decibels are expected to store. */
#define G_M6 269072847
#define G_0  536870912
#define G_6  1071198301

static int16_t s_in[BLOCK];
static int16_t s_out[BLOCK];
static int16_t s_ref[BLOCK];

enum
{
    PATTERN_DC_POS = 0,
    PATTERN_DC_NEG,
    PATTERN_ALT,
    PATTERN_ALT_OPPOSITE,
    PATTERN_SINE_60,
    PATTERN_SINE_240,
    PATTERN_SINE_1000,
    PATTERN_SINE_3500,
    PATTERN_SINE_10000,
    PATTERN_COUNT
};

static int32_t gain_q29_of(int32_t db)
{
    return s_gain_q29[(uint32_t)(db + 12)];
}

static void copy_block(const int16_t *from, int16_t *to, uint32_t samples)
{
    uint32_t i;

    for (i = 0u; i < samples; i++)
    {
        to[i] = from[i];
    }
}

static int same_block(const int16_t *a, const int16_t *b, uint32_t samples)
{
    uint32_t i;

    for (i = 0u; i < samples; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }
    return 1;
}

static void fill_const(int16_t *block, uint32_t samples, int16_t value)
{
    uint32_t i;

    for (i = 0u; i < samples; i++)
    {
        block[i] = value;
    }
}

static void fill_sine_amp(int16_t *block, uint32_t samples, uint32_t rate,
                          uint32_t freq, int32_t amplitude)
{
    const double step = 6.28318530717958647692 * (double)freq / (double)rate;
    uint32_t i;

    for (i = 0u; i < samples; i++)
    {
        const double value = sin(step * (double)(i / 2u)) * (double)amplitude;

        block[i] = (int16_t)value;
    }
}

static void fill_pattern(int16_t *block, uint32_t samples, uint32_t rate,
                         uint32_t pattern)
{
    uint32_t i;

    switch (pattern)
    {
    case PATTERN_DC_POS:
        fill_const(block, samples, (int16_t)DEN_AUDIO_MAX16);
        break;
    case PATTERN_DC_NEG:
        fill_const(block, samples, (int16_t)DEN_AUDIO_MIN16);
        break;
    case PATTERN_ALT:
        for (i = 0u; i < samples; i++)
        {
            block[i] = (((i / 2u) & 1u) != 0u) ? (int16_t)DEN_AUDIO_MIN16
                                                : (int16_t)DEN_AUDIO_MAX16;
        }
        break;
    case PATTERN_ALT_OPPOSITE:
        for (i = 0u; i < samples; i++)
        {
            const uint32_t frame = i / 2u;
            const uint32_t channel = i & 1u;
            const uint32_t negative = (frame ^ channel) & 1u;

            block[i] = (negative != 0u) ? (int16_t)DEN_AUDIO_MIN16
                                         : (int16_t)DEN_AUDIO_MAX16;
        }
        break;
    case PATTERN_SINE_60:
        fill_sine_amp(block, samples, rate, 60u, 32767);
        break;
    case PATTERN_SINE_240:
        fill_sine_amp(block, samples, rate, 240u, 32767);
        break;
    case PATTERN_SINE_1000:
        fill_sine_amp(block, samples, rate, 1000u, 32767);
        break;
    case PATTERN_SINE_3500:
        fill_sine_amp(block, samples, rate, 3500u, 32767);
        break;
    case PATTERN_SINE_10000:
        fill_sine_amp(block, samples, rate, 10000u, 32767);
        break;
    default:
        fill_const(block, samples, 0);
        break;
    }
}

static int32_t peak_tail(const int16_t *block, uint32_t samples, uint32_t tail)
{
    int32_t peak = 0;
    uint32_t i;

    for (i = samples - tail; i < samples; i++)
    {
        int32_t value = (int32_t)block[i];

        if (value < 0)
        {
            value = -value;
        }
        if (value > peak)
        {
            peak = value;
        }
    }
    return peak;
}

static int32_t expected_band_headroom(int32_t gain_q29)
{
    const int64_t peak = (gain_q29 > DEN_AUDIO_EQ_UNITY_Q29)
                             ? (int64_t)gain_q29
                             : (int64_t)DEN_AUDIO_EQ_UNITY_Q29;

    return (int32_t)((peak * (int64_t)(DEN_AUDIO_EQ_UNITY_Q16 +
                                        DEN_AUDIO_EQ_HEADROOM_GUARD_Q16))
                     >> 29);
}

/* The declaration and the stage must agree, and the attenuation must be the
 * reciprocal of the declaration within one Q30 step. */
static int check_headroom(const den_audio_eq *eq)
{
    int64_t total = DEN_AUDIO_EQ_UNITY_Q16;
    uint32_t i;

    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        const den_audio_eq_band *band = &eq->band[i];
        int32_t expected;

        if (band->gain_q29 == DEN_AUDIO_EQ_UNITY_Q29)
        {
            expected = DEN_AUDIO_EQ_UNITY_Q16;
        }
        else
        {
            expected = expected_band_headroom(band->gain_q29);
            total = (total * (int64_t)expected) >> 16;
        }
        if (band->headroom_q16 != expected)
        {
            return 1;
        }
        if (eq->active_band[i] !=
            ((band->gain_q29 == DEN_AUDIO_EQ_UNITY_Q29) ? 0u : 1u))
        {
            return 1;
        }
    }
    if ((eq->replaygain_on != 0u) &&
        (eq->replaygain_q29 > DEN_AUDIO_EQ_UNITY_Q29))
    {
        const int32_t rg = (int32_t)(
            ((int64_t)eq->replaygain_q29 *
             (int64_t)(DEN_AUDIO_EQ_UNITY_Q16 +
                       DEN_AUDIO_EQ_HEADROOM_GUARD_Q16)) >> 29);

        total = (total * (int64_t)rg) >> 16;
    }
    if (eq->headroom_q16 != (int32_t)total)
    {
        return 1;
    }
    if (eq->headroom_q16 > DEN_AUDIO_EQ_MAX_HEADROOM_Q16)
    {
        return 1;
    }
    {
        const int64_t product = (int64_t)eq->attenuation_q30 *
                                (int64_t)eq->headroom_q16;

        if (product > (int64_t)(1LL << 46))
        {
            return 1;
        }
        if (product < (int64_t)(1LL << 46) -
                      (int64_t)eq->headroom_q16)
        {
            return 1;
        }
    }
    return 0;
}

static int test_init_defaults(void)
{
    den_audio_eq eq;
    den_audio_eq refused;
    static const int8_t bass[DEN_AUDIO_EQ_BANDS] = { 6, 3, 0, 0, 0 };
    uint32_t i;

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(eq.rate, DEN_AUDIO_EQ_RATE_44100);
    CHECK_EQ(eq.rate_index, 0u);
    CHECK_EQ(eq.enabled, 0u);
    CHECK_EQ(eq.replaygain_on, 0u);
    CHECK_EQ(eq.bypass, 1u);
    CHECK_EQ(eq.bands_active, 0u);
    CHECK_EQ(eq.headroom_q16, DEN_AUDIO_EQ_UNITY_Q16);
    CHECK_EQ(eq.attenuation_q30, DEN_AUDIO_EQ_UNITY_Q30);
    CHECK_EQ(eq.replaygain_q29, DEN_AUDIO_EQ_UNITY_Q29);
    CHECK_EQ(eq.multiplies, 0u);
    CHECK_EQ(eq.clipped, 0u);
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        const den_audio_eq_band *band = den_audio_eq_band_at(&eq, i);

        CHECK(band != 0);
        CHECK_EQ(band->gain_q29, DEN_AUDIO_EQ_UNITY_Q29);
        CHECK_EQ(band->headroom_q16, DEN_AUDIO_EQ_UNITY_Q16);
        CHECK_EQ(eq.active_band[i], 0u);
    }

    /* The shape is the const table's, read through its own accessor. */
    CHECK_EQ(den_audio_eq_shape_at(0u)->corner_hz, 60u);
    CHECK_EQ(den_audio_eq_shape_at(1u)->corner_hz, 240u);
    CHECK_EQ(den_audio_eq_shape_at(2u)->corner_hz, 1000u);
    CHECK_EQ(den_audio_eq_shape_at(3u)->corner_hz, 3500u);
    CHECK_EQ(den_audio_eq_shape_at(4u)->corner_hz, 10000u);
    CHECK_EQ(den_audio_eq_shape_at(0u)->q_q16, 46341u);
    CHECK_EQ(den_audio_eq_shape_at(2u)->q_q16, 65536u);
    CHECK(den_audio_eq_shape_at(DEN_AUDIO_EQ_BANDS) == 0);

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_48000), 1);
    CHECK_EQ(eq.rate, DEN_AUDIO_EQ_RATE_48000);
    CHECK_EQ(eq.rate_index, 1u);
    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_32000), 1);
    CHECK_EQ(eq.rate, DEN_AUDIO_EQ_RATE_32000);
    CHECK_EQ(eq.rate_index, 2u);
    CHECK_EQ(den_audio_eq_shape_at(0u)->coef[2].cos_q30, 1073667312);
    CHECK_EQ(den_audio_eq_shape_at(4u)->coef[2].alpha_q30, 701455652);

    /* A refused init is not a flat stage: the previous curve and coefficients
     * are zeroed before the rate is looked at, and the stage cannot be enabled
     * until a valid init succeeds. */
    CHECK_EQ(den_audio_eq_init(&refused, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_curve(&refused, bass), 1);
    CHECK(refused.band[0].gain_q29 != 0);
    CHECK_EQ(den_audio_eq_init(&refused, 22050u), 0);
    CHECK_EQ(refused.rate, 0u);
    CHECK_EQ(refused.bypass, 1u);
    CHECK_EQ(refused.bands_active, 0u);
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
    {
        CHECK_EQ(refused.band[i].gain_q29, 0);
        CHECK_EQ(refused.band[i].headroom_q16, 0);
        CHECK_EQ(refused.coef[i].b0_q29, 0);
        CHECK_EQ(refused.coef[i].b1_q29, 0);
        CHECK_EQ(refused.coef[i].b2_q29, 0);
        CHECK_EQ(refused.coef[i].a1_q29, 0);
        CHECK_EQ(refused.coef[i].a2_q29, 0);
        CHECK_EQ(refused.active_band[i], 0u);
    }
    {
        static const int8_t flat[DEN_AUDIO_EQ_BANDS] = { 0, 0, 0, 0, 0 };

        CHECK_EQ(den_audio_eq_set_enabled(&refused, 1u), 0);
        CHECK_EQ(den_audio_eq_set_curve(&refused, flat), 0);
        CHECK_EQ(den_audio_eq_set_band(&refused, 0u, 0), 0);
        CHECK_EQ(den_audio_eq_set_replaygain(&refused, G_0, 1u), 0);
        CHECK_EQ(refused.bypass, 1u);
    }
    CHECK_EQ(den_audio_eq_init(0, DEN_AUDIO_EQ_RATE_44100), 0);

    CHECK(den_audio_eq_preset_count() >= 5u);
    CHECK(den_audio_eq_preset_at(0u) != 0);
    CHECK(den_audio_eq_preset_at(den_audio_eq_preset_count()) == 0);
    return 0;
}

static int test_every_grid_step_is_exact(void)
{
    den_audio_eq eq;
    int32_t db;

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
    for (db = -12; db <= 12; db++)
    {
        int8_t curve[DEN_AUDIO_EQ_BANDS] = { (int8_t)db, 0, 0, 0, 0 };

        CHECK_EQ(den_audio_eq_set_curve(&eq, curve), 1);
        CHECK_EQ(eq.band[0].gain_q29, gain_q29_of(db));
        CHECK_EQ(eq.band[0].headroom_q16,
                 (db == 0) ? DEN_AUDIO_EQ_UNITY_Q16
                           : expected_band_headroom(gain_q29_of(db)));
        CHECK_EQ(eq.active_band[0], (db == 0) ? 0u : 1u);
        CHECK_EQ(eq.active_band[1], 0u);

        /* The same step through the one-band setter, on a band of its own so
         * the headroom cap cannot confuse a grid test with a sum test. */
        CHECK_EQ(den_audio_eq_set_band(&eq, 0u, 0), 1);
        CHECK_EQ(den_audio_eq_set_band(&eq, 1u, (int8_t)db), 1);
        CHECK_EQ(eq.band[0].gain_q29, DEN_AUDIO_EQ_UNITY_Q29);
        CHECK_EQ(eq.band[1].gain_q29, gain_q29_of(db));
        CHECK_EQ(den_audio_eq_set_band(&eq, 1u, 0), 1);
    }

    /* There is no step between the steps: the boundary refuses one decibel
     * past either end, and leaves the committed curve alone. */
    {
        static const int8_t middle[DEN_AUDIO_EQ_BANDS] = { 6, 0, 0, 0, 0 };
        static const int8_t over[DEN_AUDIO_EQ_BANDS] = { 13, 0, 0, 0, 0 };
        static const int8_t under[DEN_AUDIO_EQ_BANDS] = { -13, 0, 0, 0, 0 };
        int32_t gain;

        CHECK_EQ(den_audio_eq_set_curve(&eq, middle), 1);
        gain = eq.band[0].gain_q29;
        CHECK_EQ(den_audio_eq_set_curve(&eq, over), 0);
        CHECK_EQ(den_audio_eq_set_curve(&eq, under), 0);
        CHECK_EQ(den_audio_eq_set_band(&eq, 0u, 13), 0);
        CHECK_EQ(den_audio_eq_set_band(&eq, 0u, -13), 0);
        CHECK_EQ(eq.band[0].gain_q29, gain);
    }
    return 0;
}

static int test_presets_are_fixtures(void)
{
    den_audio_eq eq;
    uint32_t rate;
    uint32_t p;

    for (rate = 0u; rate < 3u; rate++)
    {
        const uint32_t hz = (rate == 0u) ? DEN_AUDIO_EQ_RATE_44100
                             : ((rate == 1u) ? DEN_AUDIO_EQ_RATE_48000
                                             : DEN_AUDIO_EQ_RATE_32000);

        CHECK_EQ(den_audio_eq_init(&eq, hz), 1);
        CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
        for (p = 0u; p < den_audio_eq_preset_count(); p++)
        {
            const den_audio_eq_preset *preset = den_audio_eq_preset_at(p);
            uint32_t i;

            CHECK(preset != 0);
            CHECK(preset->name != 0);
            CHECK_EQ(den_audio_eq_set_preset(&eq, preset), 1);
            if (den_test_same_string(preset->name, "flat") != 0)
            {
                CHECK_EQ(eq.bypass, 1u);
                CHECK_EQ(eq.bands_active, 0u);
            }
            else
            {
                CHECK_EQ(eq.bypass, 0u);
                CHECK_EQ(eq.bands_active, 1u);
            }
            for (i = 0u; i < DEN_AUDIO_EQ_BANDS; i++)
            {
                CHECK(preset->gain_db[i] >= -12);
                CHECK(preset->gain_db[i] <= 12);
                CHECK_EQ(eq.band[i].gain_q29,
                         gain_q29_of((int32_t)preset->gain_db[i]));
            }
            CHECK_EQ(check_headroom(&eq), 0);
        }
    }
    return 0;
}

static int test_bypass_is_byte_identical(void)
{
    den_audio_eq eq;
    const den_audio_eq_preset *bass = 0;
    uint32_t before;
    uint32_t p;

    for (p = 0u; p < den_audio_eq_preset_count(); p++)
    {
        const den_audio_eq_preset *preset = den_audio_eq_preset_at(p);

        if ((preset != 0) && (den_test_same_string(preset->name, "bass") != 0))
        {
            bass = preset;
        }
    }
    CHECK(bass != 0);

    fill_pattern(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, PATTERN_ALT_OPPOSITE);
    copy_block(s_in, s_ref, BLOCK);
    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);

    /* An enabled stage with a flat curve and ReplayGain off has nothing to do,
     * so it is bypass and the block is untouched. */
    copy_block(s_ref, s_out, BLOCK);
    before = den_audio_eq_multiplies(&eq);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK(same_block(s_out, s_ref, BLOCK));
    CHECK_EQ(den_audio_eq_multiplies(&eq), before);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    /* A real curve is seen to change the block and to count every sample. */
    CHECK_EQ(den_audio_eq_set_preset(&eq, bass), 1);
    CHECK_EQ(eq.bypass, 0u);
    copy_block(s_ref, s_out, BLOCK);
    before = den_audio_eq_multiplies(&eq);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK(same_block(s_out, s_ref, BLOCK) == 0);
    CHECK_EQ(den_audio_eq_multiplies(&eq), before + BLOCK);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    /* Switching the stage off keeps the curve but skips it: the block is
     * byte-identical again and the counter does not move. */
    copy_block(s_ref, s_out, BLOCK);
    before = den_audio_eq_multiplies(&eq);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 0u), 1);
    CHECK_EQ(eq.bypass, 1u);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK(same_block(s_out, s_ref, BLOCK));
    CHECK_EQ(den_audio_eq_multiplies(&eq), before);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);
    return 0;
}

static int test_headroom_is_the_declared_product(void)
{
    den_audio_eq eq;
    uint32_t rate;
    uint32_t p;

    for (rate = 0u; rate < 3u; rate++)
    {
        const uint32_t hz = (rate == 0u) ? DEN_AUDIO_EQ_RATE_44100
                             : ((rate == 1u) ? DEN_AUDIO_EQ_RATE_48000
                                             : DEN_AUDIO_EQ_RATE_32000);

        CHECK_EQ(den_audio_eq_init(&eq, hz), 1);
        CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
        for (p = 0u; p < den_audio_eq_preset_count(); p++)
        {
            CHECK_EQ(den_audio_eq_set_preset(
                         &eq, den_audio_eq_preset_at(p)), 1);
            CHECK_EQ(check_headroom(&eq), 0);
        }

        /* Cuts declare the guard but do not ask for a boost's headroom: a
         * cut-only curve must not attenuate the whole signal by a boost's
         * amount. Two -6 dB bands are two guards, about 0.017 dB. */
        {
            static const int8_t cuts[DEN_AUDIO_EQ_BANDS] = {
                -6, -6, 0, 0, 0
            };

            CHECK_EQ(den_audio_eq_set_curve(&eq, cuts), 1);
            CHECK_EQ(check_headroom(&eq), 0);
            CHECK(eq.headroom_q16 <
                  DEN_AUDIO_EQ_UNITY_Q16 + DEN_AUDIO_EQ_UNITY_Q16 / 100);
            CHECK(eq.attenuation_q30 >
                  DEN_AUDIO_EQ_UNITY_Q30 - DEN_AUDIO_EQ_UNITY_Q30 / 50);
        }
    }
    return 0;
}

static int test_full_scale_presets(void)
{
    den_audio_eq eq;
    uint32_t rate;
    uint32_t p;
    uint32_t pattern;

    for (rate = 0u; rate < 3u; rate++)
    {
        const uint32_t hz = (rate == 0u) ? DEN_AUDIO_EQ_RATE_44100
                             : ((rate == 1u) ? DEN_AUDIO_EQ_RATE_48000
                                             : DEN_AUDIO_EQ_RATE_32000);

        CHECK_EQ(den_audio_eq_init(&eq, hz), 1);
        CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
        for (p = 0u; p < den_audio_eq_preset_count(); p++)
        {
            CHECK_EQ(den_audio_eq_set_preset(
                         &eq, den_audio_eq_preset_at(p)), 1);
            for (pattern = 0u; pattern < (uint32_t)PATTERN_COUNT; pattern++)
            {
                const uint32_t before_m = den_audio_eq_multiplies(&eq);
                const uint32_t before_c = den_audio_eq_clipped(&eq);

                fill_pattern(s_in, BLOCK, hz, pattern);
                copy_block(s_in, s_out, BLOCK);
                CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
                CHECK_EQ(den_audio_eq_clipped(&eq), before_c);
                CHECK_EQ(den_audio_eq_clipped(&eq), 0u);
                if (den_audio_eq_is_bypassed(&eq) != 0)
                {
                    CHECK_EQ(den_audio_eq_multiplies(&eq), before_m);
                    CHECK(same_block(s_out, s_in, BLOCK));
                }
                else
                {
                    CHECK_EQ(den_audio_eq_multiplies(&eq), before_m + BLOCK);
                }
            }
        }
    }
    return 0;
}

static int test_full_scale_extreme_curve(void)
{
    static const int8_t extreme[DEN_AUDIO_EQ_BANDS] = { 9, 9, 1, 0, 0 };
    static const int8_t over[DEN_AUDIO_EQ_BANDS] = { 9, 9, 2, 0, 0 };
    static const int8_t single_max[DEN_AUDIO_EQ_BANDS] = { 12, 0, 0, 0, 0 };
    den_audio_eq eq;
    uint32_t rate;
    uint32_t pattern;

    for (rate = 0u; rate < 3u; rate++)
    {
        const uint32_t hz = (rate == 0u) ? DEN_AUDIO_EQ_RATE_44100
                             : ((rate == 1u) ? DEN_AUDIO_EQ_RATE_48000
                                             : DEN_AUDIO_EQ_RATE_32000);

        CHECK_EQ(den_audio_eq_init(&eq, hz), 1);
        CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
        CHECK_EQ(den_audio_eq_set_curve(&eq, extreme), 1);
        CHECK_EQ(eq.bypass, 0u);
        CHECK_EQ(check_headroom(&eq), 0);
        CHECK(eq.headroom_q16 <= DEN_AUDIO_EQ_MAX_HEADROOM_Q16);

        for (pattern = 0u; pattern < (uint32_t)PATTERN_COUNT; pattern++)
        {
            const uint32_t before_m = den_audio_eq_multiplies(&eq);
            const uint32_t before_c = den_audio_eq_clipped(&eq);

            fill_pattern(s_in, BLOCK, hz, pattern);
            copy_block(s_in, s_out, BLOCK);
            CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
            CHECK_EQ(den_audio_eq_clipped(&eq), before_c);
            CHECK_EQ(den_audio_eq_clipped(&eq), 0u);
            CHECK_EQ(den_audio_eq_multiplies(&eq), before_m + BLOCK);
        }

        /* One more dB on the third band takes the product over the cap, and the
         * refusal must leave the previous curve exactly in force. */
        {
            const int32_t headroom = eq.headroom_q16;
            const int32_t attenuation = eq.attenuation_q30;
            const int32_t third = eq.band[2].gain_q29;

            CHECK_EQ(den_audio_eq_set_curve(&eq, over), 0);
            CHECK_EQ(eq.headroom_q16, headroom);
            CHECK_EQ(eq.attenuation_q30, attenuation);
            CHECK_EQ(eq.band[2].gain_q29, third);
        }

        /* The grid's top step on its own is inside the cap; the refusal above
         * was about the sum, not about +12 dB existing. */
        CHECK_EQ(den_audio_eq_set_curve(&eq, single_max), 1);
        CHECK_EQ(check_headroom(&eq), 0);
        CHECK(eq.headroom_q16 <= DEN_AUDIO_EQ_MAX_HEADROOM_Q16);
    }
    return 0;
}

static int test_replaygain(void)
{
    den_audio_eq eq;
    static const int8_t extreme[DEN_AUDIO_EQ_BANDS] = { 9, 9, 1, 0, 0 };
    uint32_t before;
    uint32_t i;
    int32_t expected;

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
    CHECK_EQ(eq.bypass, 1u);

    /* Unity on is one multiply per sample, exact, and no longer bypass. */
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_0, 1u), 1);
    CHECK_EQ(eq.replaygain_on, 1u);
    CHECK_EQ(eq.replaygain_q29, G_0);
    CHECK_EQ(eq.bypass, 0u);
    CHECK_EQ(eq.attenuation_q30, DEN_AUDIO_EQ_UNITY_Q30);
    fill_const(s_in, BLOCK, 10000);
    copy_block(s_in, s_out, BLOCK);
    before = den_audio_eq_multiplies(&eq);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK_EQ(den_audio_eq_multiplies(&eq), before + BLOCK);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);
    for (i = 0u; i < BLOCK; i++)
    {
        CHECK_EQ(s_out[i], 10000);
    }

    /* A cut adds no headroom and is exactly the one multiply. */
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_M6, 1u), 1);
    CHECK_EQ(eq.headroom_q16, DEN_AUDIO_EQ_UNITY_Q16);
    CHECK_EQ(eq.attenuation_q30, DEN_AUDIO_EQ_UNITY_Q30);
    fill_const(s_in, BLOCK, 10000);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    expected = den_audio_round_shift32((int64_t)10000 * (int64_t)G_M6, 29u);
    for (i = 0u; i < BLOCK; i++)
    {
        CHECK_EQ(s_out[i], expected);
    }
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    /* A boost is folded into the headroom, so the two together are bounded and
     * the net level is back where it started, not twice as loud. */
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_6, 1u), 1);
    CHECK(eq.headroom_q16 > DEN_AUDIO_EQ_UNITY_Q16);
    CHECK(eq.headroom_q16 < 2 * DEN_AUDIO_EQ_UNITY_Q16);
    fill_const(s_in, BLOCK, 10000);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    expected = den_audio_round_shift32((int64_t)10000 *
                                        (int64_t)eq.attenuation_q30, 30u);
    expected = den_audio_round_shift32((int64_t)expected * (int64_t)G_6, 29u);
    for (i = 0u; i < BLOCK; i++)
    {
        CHECK_EQ(s_out[i], expected);
    }
    CHECK(expected > 10000 - 32);
    CHECK(expected < 10000 + 32);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    /* Off is off again, and the flat curve makes it bypass. */
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_6, 0u), 1);
    CHECK_EQ(eq.replaygain_on, 0u);
    CHECK_EQ(eq.replaygain_q29, DEN_AUDIO_EQ_UNITY_Q29);
    CHECK_EQ(eq.bypass, 1u);

    CHECK_EQ(den_audio_eq_set_replaygain(&eq, 0, 1u), 0);
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, 100, 1u), 0);
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_0, 1u), 1);
    CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_0, 0u), 1);

    /* The extreme curve and a ReplayGain boost share one cap. +1 dB on top of
     * the 19 dB curve is over 9.0 and is refused; unity and a cut fit. */
    {
        int32_t extreme_headroom;

        CHECK_EQ(den_audio_eq_set_curve(&eq, extreme), 1);
        extreme_headroom = eq.headroom_q16;
        CHECK_EQ(den_audio_eq_set_replaygain(&eq, 602379070, 1u), 0);
        CHECK_EQ(eq.replaygain_on, 0u);
        CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_0, 1u), 1);
        CHECK_EQ(eq.headroom_q16, extreme_headroom);
        CHECK_EQ(check_headroom(&eq), 0);
        CHECK_EQ(den_audio_eq_set_replaygain(&eq, G_M6, 1u), 1);
        CHECK_EQ(eq.headroom_q16, extreme_headroom);
        CHECK_EQ(check_headroom(&eq), 0);
    }
    return 0;
}

static int test_shape_and_headroom_are_audible(void)
{
    den_audio_eq eq;
    int8_t curve[DEN_AUDIO_EQ_BANDS] = { 6, 0, 0, 0, 0 };
    int32_t peak;

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
    CHECK_EQ(den_audio_eq_set_curve(&eq, curve), 1);

    /* At the corner the +6 dB band cancels the headroom, so the band is
     * preserved; off the corner the headroom is all that is left. */
    fill_sine_amp(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, 60u, 10000);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    peak = peak_tail(s_out, BLOCK, TAIL);
    CHECK(peak > 9000);
    CHECK(peak < 11000);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    fill_sine_amp(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, 5000u, 10000);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    peak = peak_tail(s_out, BLOCK, TAIL);
    CHECK(peak > 4800);
    CHECK(peak < 5200);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    /* A -6 dB cut at the same corner is a cut, not a boost: the band is halved
     * and the rest of the signal is left alone. */
    curve[0] = -6;
    CHECK_EQ(den_audio_eq_set_curve(&eq, curve), 1);
    fill_sine_amp(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, 60u, 10000);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    peak = peak_tail(s_out, BLOCK, TAIL);
    CHECK(peak > 4800);
    CHECK(peak < 5200);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    fill_sine_amp(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, 5000u, 10000);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    peak = peak_tail(s_out, BLOCK, TAIL);
    CHECK(peak > 9500);
    CHECK(peak <= 10000);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);
    return 0;
}

static int test_reset_zeroes_history(void)
{
    den_audio_eq eq;
    static const int8_t curve[DEN_AUDIO_EQ_BANDS] = { 6, 0, 0, 0, 0 };
    uint32_t channel;
    uint32_t band;
    uint32_t multiplies;

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
    CHECK_EQ(den_audio_eq_set_curve(&eq, curve), 1);
    fill_pattern(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, PATTERN_ALT);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    multiplies = den_audio_eq_multiplies(&eq);
    CHECK(multiplies == BLOCK);

    /* The loud block left the filters with a history; reset must remove it all
     * and nothing else. */
    CHECK(eq.state[0][0].s1 != 0);
    CHECK_EQ(den_audio_eq_reset(&eq), 1);
    for (channel = 0u; channel < 2u; channel++)
    {
        for (band = 0u; band < DEN_AUDIO_EQ_BANDS; band++)
        {
            CHECK_EQ(eq.state[channel][band].s1, 0);
            CHECK_EQ(eq.state[channel][band].s2, 0);
        }
    }
    CHECK_EQ(eq.band[0].gain_q29, gain_q29_of(6));
    CHECK_EQ(eq.multiplies, multiplies);
    CHECK_EQ(eq.bypass, 0u);

    /* With the history gone, a block of silence is silence: no ring from the
     * block that preceded it. */
    fill_const(s_in, BLOCK, 0);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK(same_block(s_out, s_in, BLOCK));

    CHECK_EQ(den_audio_eq_reset(0), 0);
    return 0;
}

static int test_nulls_and_odd_counts(void)
{
    den_audio_eq eq;
    const den_audio_eq_preset *bass = 0;
    static const int8_t curve[DEN_AUDIO_EQ_BANDS] = { 6, 0, 0, 0, 0 };
    uint32_t before;
    uint32_t p;

    for (p = 0u; p < den_audio_eq_preset_count(); p++)
    {
        const den_audio_eq_preset *preset = den_audio_eq_preset_at(p);

        if ((preset != 0) && (den_test_same_string(preset->name, "bass") != 0))
        {
            bass = preset;
        }
    }
    CHECK(bass != 0);
    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
    CHECK_EQ(den_audio_eq_set_curve(&eq, curve), 1);
    fill_pattern(s_in, BLOCK, DEN_AUDIO_EQ_RATE_44100, PATTERN_ALT);
    copy_block(s_in, s_ref, BLOCK);
    copy_block(s_ref, s_out, BLOCK);
    before = den_audio_eq_multiplies(&eq);

    CHECK_EQ(den_audio_eq_apply(0, s_out, BLOCK), 0u);
    CHECK_EQ(den_audio_eq_apply(&eq, 0, BLOCK), 0u);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, 0u), 0u);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, 3u), 0u);
    CHECK_EQ(den_audio_eq_multiplies(&eq), before);
    CHECK(same_block(s_out, s_ref, BLOCK));

    CHECK_EQ(den_audio_eq_set_curve(0, curve), 0);
    CHECK_EQ(den_audio_eq_set_curve(&eq, 0), 0);
    CHECK_EQ(den_audio_eq_set_band(0, 0u, 0), 0);
    CHECK_EQ(den_audio_eq_set_band(&eq, DEN_AUDIO_EQ_BANDS, 0), 0);
    CHECK_EQ(den_audio_eq_set_preset(0, bass), 0);
    CHECK_EQ(den_audio_eq_set_preset(&eq, 0), 0);
    CHECK_EQ(den_audio_eq_set_replaygain(0, G_0, 1u), 0);
    CHECK_EQ(den_audio_eq_set_enabled(0, 1u), 0);
    CHECK(den_audio_eq_band_at(0, 0u) == 0);
    CHECK(den_audio_eq_band_at(&eq, DEN_AUDIO_EQ_BANDS) == 0);
    CHECK(den_audio_eq_band_at(&eq, 0u) != 0);
    CHECK_EQ(den_audio_eq_multiplies(0), 0u);
    CHECK_EQ(den_audio_eq_clipped(0), 0u);
    CHECK_EQ(den_audio_eq_is_bypassed(0), 1);
    return 0;
}

static int test_impulse_decays_to_zero(void)
{
    den_audio_eq eq;
    static const int8_t extreme[DEN_AUDIO_EQ_BANDS] = { 9, 9, 1, 0, 0 };

    CHECK_EQ(den_audio_eq_init(&eq, DEN_AUDIO_EQ_RATE_44100), 1);
    CHECK_EQ(den_audio_eq_set_enabled(&eq, 1u), 1);
    CHECK_EQ(den_audio_eq_set_curve(&eq, extreme), 1);

    fill_const(s_in, BLOCK, 0);
    s_in[0] = (int16_t)DEN_AUDIO_MAX16;
    s_in[1] = (int16_t)DEN_AUDIO_MAX16;
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);

    fill_const(s_in, BLOCK, 0);
    copy_block(s_in, s_out, BLOCK);
    CHECK_EQ(den_audio_eq_apply(&eq, s_out, BLOCK), BLOCK);
    CHECK_EQ(den_audio_eq_clipped(&eq), 0u);
    /* The cascade is stable: the ring of the 60 Hz band is a limit cycle of a
     * few least-significant bits by the end of the second block, not a DC
     * offset and not a growing oscillation. */
    CHECK(peak_tail(s_out, BLOCK, 64u) < 256);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "init defaults", test_init_defaults },
        { "every grid step is exact", test_every_grid_step_is_exact },
        { "presets are fixtures", test_presets_are_fixtures },
        { "bypass is byte-identical", test_bypass_is_byte_identical },
        { "headroom is the declared product",
          test_headroom_is_the_declared_product },
        { "full-scale presets", test_full_scale_presets },
        { "full-scale extreme curve", test_full_scale_extreme_curve },
        { "replaygain", test_replaygain },
        { "shape and headroom", test_shape_and_headroom_are_audible },
        { "reset zeroes history", test_reset_zeroes_history },
        { "nulls and odd counts", test_nulls_and_odd_counts },
        { "impulse decays to zero", test_impulse_decays_to_zero },
    };

    return den_test_run("audio equaliser", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
