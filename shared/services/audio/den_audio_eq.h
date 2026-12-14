#ifndef DEN_AUDIO_EQ_H
#define DEN_AUDIO_EQ_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_eq.h — §11.11's equaliser, and §11.12's scalar sharing its headroom.
 *
 * §11.11 states three rules, and each one is a shape of this file rather than a
 * paragraph in it:
 *
 *   1. "Bypassed means no multiply. Not 'coefficients set to unity' — the stage
 *      is skipped, so §11.2's claim survives with the equaliser in the chain but
 *      off." `den_audio_eq_apply` therefore returns without touching the block
 *      when `bypass` is set, and `multiplies` counts samples that went through
 *      the arithmetic, not samples that happened to arrive. A flat curve with
 *      ReplayGain off is bypass too: an enabled stage with nothing to do is a
 *      stage that does nothing.
 *
 *   2. "Every band declares its headroom, and the headroom stage is set from the
 *      sum of the boosts." Each of the five bands stores `headroom_q16`: the
 *      peak gain of its biquad, `max(1, gain)`, times a guard of 1.000977 that
 *      covers the coefficient quantisation and the rounding of the sample path.
 *      The stage's `headroom_q16` is the product — a sum in decibels — and the
 *      attenuation applied before the final clamp is its reciprocal. A curve
 *      whose product exceeds `DEN_AUDIO_EQ_MAX_HEADROOM_Q16` (9.0, 19.08 dB) is
 *      refused rather than silently clamped, so the number the caller set and
 *      the number the stage uses are the same number.
 *
 *   3. "Clipping is a test, not a hope." The processing runs in a 32-bit
 *      accumulator — five peaking biquads in series, a Q15 sample with sixteen
 *      guard bits — and the only conversion to int16 is the last line of
 *      `den_audio_eq_apply`. `clipped` counts every sample that line altered.
 *      The suite drives every preset and the extreme of the person's curve with
 *      full-scale DC, alternating and band-corner material and requires it to
 *      stay zero. The clamp is a guard, not the mechanism.
 *
 * **The headroom lives here, and the codec's digital stage stays at 0 dB.** §11.2
 * draws the headroom stage after the processing and §11.10 places it in the
 * codec's digital master volume, but a codec register after the 16-bit I2S
 * interface cannot stop an overflow that happened inside the biquads. So this
 * module applies the attenuation itself, after the biquads and before the int16
 * clamp, and the codec's digital stage is left at 0 dB. §11.2's order is
 * logical, not numerical: processing, then headroom, then the DAC.
 *
 * **The topology.** Five peaking biquads in series, after the decoder. The
 * corners and Q are fixed (60, 240, 1000, 3500 and 10000 Hz; Q 0.7071, 1, 1, 1,
 * 0.7071); what a preset or the person's own curve sets is one gain per band.
 * This is a graphic equaliser, not a parametric one: the band structure is the
 * engine's, and the curve is the five gains over it.
 *
 * **The gain is dB at the boundary, Q29 inside.** The 1 dB grid is the contract,
 * not a rounding rule applied to a wider input: `den_audio_eq_set_curve` and
 * `den_audio_eq_set_band` take `int8_t` decibels, and a value outside -12..+12
 * is refused. There is no snap scan and no way to ask for a gain between steps.
 * Inside, everything that multiplies is Q29 (`band[i].gain_q29`, the biquad
 * coefficients, the ReplayGain scalar); the conversion from dB happens once, at
 * set-up, through the engine's own 25-entry table.
 *
 * **The fixed-point formats, named because §11.4 asks for them:**
 *
 *   gain_db          integer decibels, -12..+12, the caller's unit
 *   gain_q29         Q29, 1.0 = 536870912, the response at the band's corner
 *   headroom_q16     Q16.16, 1.0 = 65536
 *   attenuation_q30  Q30, 1.0 = 1073741824
 *   biquad ..._q29   Q29 coefficients, a0 normalised to 1.0
 *
 * Q29 is not an accident. A Q30 gain in an int32 tops out at 1.999999999, which
 * is +6.02 dB, and §11.11's own example is a 9 dB boost. Q29 buys the range
 * (+12 dB is 3.981) at one bit of precision, and 2^-29 is far below a 16-bit
 * sample's own least significant bit. The headroom is Q16.16 because its range
 * matters more than its precision; the attenuation is Q30 because it is the
 * multiplier immediately before the clamp.
 *
 * **ReplayGain (§11.12).** Off by default. `den_audio_eq_set_replaygain` takes
 * the scalar the tag reader produced; this module does not read tags. When it is
 * on, it is one Q29 multiply per sample after the headroom. A boost is included
 * in the headroom's product, so the two together are bounded; a cut is not,
 * because a cut cannot raise a peak. A ReplayGain of exactly unity still counts
 * as on: the caller asked for it, and the counter says the stage multiplied.
 *
 * **What this module deliberately does not do.** It does not choose the preset
 * names or the curve the UI draws — §4.7 owns the settings list and §3.2 freezes
 * the design. The five presets below are engine fixtures that exercise every
 * code path, not a design decision. It does not compute the ReplayGain value
 * from tags; that is the model/formats seam. It does not allocate, and it has no
 * globals: the caller owns the `den_audio_eq` it passes in.
 */

#include <stdint.h>

/* Five bands, one biquad each. The number is the engine's contract with the
 * preset table and with the curve a caller stores. */
#define DEN_AUDIO_EQ_BANDS 5u

/* The three rates §11.5 permits the firmware to play. There is no other table:
 * the coefficients are different, and an unsupported rate is refused rather
 * than silently played with the wrong corners. */
#define DEN_AUDIO_EQ_RATE_44100 44100u
#define DEN_AUDIO_EQ_RATE_48000 48000u
#define DEN_AUDIO_EQ_RATE_32000 32000u

/* The gain grid: 25 steps from -12 to +12 dB, 1 dB apart. The dB is the
 * boundary's unit, so the step count is also the range check. */
#define DEN_AUDIO_EQ_GAIN_STEPS 25u

/* Q16.16 linear gain, 1.0 = 65536. The guard is 1.000977 — 64 Q16.16 steps,
 * about 0.0085 dB per active band — and covers the quantised coefficients and
 * the rounding of the sample path. The cap is 9.0 (19.08 dB): a curve whose
 * product is larger is refused, not clamped. */
#define DEN_AUDIO_EQ_UNITY_Q16 65536
#define DEN_AUDIO_EQ_HEADROOM_GUARD_Q16 64
#define DEN_AUDIO_EQ_MAX_HEADROOM_Q16 (9 * DEN_AUDIO_EQ_UNITY_Q16)

/* Q30, 1.0 = 1073741824. The unity value is the identity the headroom multiply
 * is skipped at, and it is representable exactly. */
#define DEN_AUDIO_EQ_UNITY_Q30 1073741824

/* Q29, 1.0 = 536870912. The band gains and the ReplayGain scalar are Q29
 * because Q30 in an int32 cannot hold the 9 dB §11.11 names. */
#define DEN_AUDIO_EQ_UNITY_Q29 536870912

/* ReplayGain's range: -24 dB (0.0631) to +12 dB (3.981). A tag outside this is
 * a tag the engine refuses; the caller may clamp it at the tag seam. */
#define DEN_AUDIO_EQ_REPLAYGAIN_MIN_Q29 33874264
#define DEN_AUDIO_EQ_REPLAYGAIN_MAX_Q29 2137321597

/* One band's engine shape: the fixed corner and Q, and the three rates' compiled
 * cosine and alpha. The table of these is the only place the shape lives; the
 * stage's band carries no writable copy of it. */
typedef struct
{
    int32_t cos_q30;
    int32_t alpha_q30;
} den_audio_eq_shape_coef;

typedef struct
{
    uint32_t corner_hz;                    /* integer Hz */
    uint32_t q_q16;                        /* Q16.16; the peaking filter's Q */
    den_audio_eq_shape_coef coef[3];       /* 0 = 44.1, 1 = 48, 2 = 32 kHz */
} den_audio_eq_shape;

/* One band of the current curve. `gain_q29` is the response at the shape's
 * corner; `headroom_q16` is derived at set-up and is part of the
 * declaration rather than a hidden constant: a band that boosts 9 dB says so
 * here. The corner and Q are not fields: they are the const shape table's. */
typedef struct
{
    int32_t gain_q29;       /* Q29; the response at the band's corner */
    int32_t headroom_q16;   /* Q16.16; max(1, gain) times the guard */
} den_audio_eq_band;

/* A named shape. The names and the gains are fixtures: they exist so the suite
 * and the caller have a set of curves that are known to be inside the headroom
 * cap and to exercise boosts, cuts and both extremes. §4.7 owns the real list.
 * The unit is the boundary's: integer decibels on the 1 dB grid. */
typedef struct
{
    const char *name;
    int8_t gain_db[DEN_AUDIO_EQ_BANDS];
} den_audio_eq_preset;

/* The biquad's normalised coefficients, a0 = 1. Q29. `a1` and `b1` are equal
 * for a peaking filter; they are stored separately because the sample path
 * applies the general difference equation. */
typedef struct
{
    int32_t b0_q29;
    int32_t b1_q29;
    int32_t b2_q29;
    int32_t a1_q29;
    int32_t a2_q29;
} den_audio_eq_coef;

/* Transposed direct form II: two state words per biquad per channel, Q15.10
 * (a 64-bit accumulator with ten fractional bits). The fractional bits are not
 * decoration: a 60 Hz biquad has a pole at 0.994, so a half-LSB rounding error
 * at every coefficient term is amplified about 166 times into a 60 Hz ring. Ten
 * fractional bits put that ring below a quarter of a sample LSB, which is what
 * lets the filter's output track the ideal to a couple of LSB instead of a few
 * percent. The output is rounded once, at the biquad's return. */
typedef struct
{
    int64_t s1;
    int64_t s2;
} den_audio_eq_state;

/* The stage. The caller owns it; nothing here allocates. The fields above the
 * counters are the public state the header describes; `coef` and `state` are
 * the engine's and a caller must not interpret them. `active_band` is the
 * per-band skip mask, built where the curve is committed so the sample path
 * reads one byte instead of comparing a Q29 gain on every band and sample. */
typedef struct
{
    den_audio_eq_band  band[DEN_AUDIO_EQ_BANDS];
    den_audio_eq_coef  coef[DEN_AUDIO_EQ_BANDS];
    den_audio_eq_state state[2][DEN_AUDIO_EQ_BANDS];
    int32_t  headroom_q16;     /* the product of the active bands' headrooms */
    int32_t  attenuation_q30;  /* 1 / headroom, Q30 */
    int32_t  replaygain_q29;   /* Q29; unity when off */
    uint32_t multiplies;       /* samples through the arithmetic, §14.10 */
    uint32_t clipped;          /* samples the final clamp altered */
    uint32_t rate;             /* 44100, 48000 or 32000, or 0 after a failed init */
    uint8_t  rate_index;       /* 0 = 44.1 kHz, 1 = 48 kHz, 2 = 32 kHz */
    uint8_t  enabled;          /* the caller's switch */
    uint8_t  replaygain_on;    /* off by default */
    uint8_t  bypass;           /* effective: nothing to do, so no multiply */
    uint8_t  bands_active;     /* at least one band is not at 0 dB */
    uint8_t  active_band[DEN_AUDIO_EQ_BANDS]; /* 1 = this band is applied */
} den_audio_eq;

/* A stage at 0 dB on every band, ReplayGain off and bypassed — the state the
 * device boots in. `band[]`, `coef[]` and the state are zeroed before the rate
 * is looked at, so a refused init leaves a stage that is visibly unbuilt and
 * cannot be mistaken for a flat one. Returns 1 for 44100, 48000 or 32000 and 0
 * for NULL or any other rate; a refused init leaves the stage bypassed and
 * unusable until it is initialised again. */
int den_audio_eq_init(den_audio_eq *eq, uint32_t sample_rate);

/* Zeroes the biquad state for both channels and all bands, and nothing else:
 * the curve, the headroom and the counters stay as they are. Called by init,
 * and exposed because a caller that stops the stream and resumes at another
 * position needs the filters' history gone without rebuilding the curve.
 * Returns 1, or 0 for NULL. */
int den_audio_eq_reset(den_audio_eq *eq);

/* The caller's on/off switch. Off is bypass regardless of the curve. On with a
 * flat curve and ReplayGain off is also bypass: there is nothing to multiply.
 * Turning it on resets the biquad states, so a stage that was skipped does not
 * start from a stale history. Returns 1, or 0 for NULL or a stage that was
 * never built (no valid rate) — an unbuilt stage cannot be enabled. */
int den_audio_eq_set_enabled(den_audio_eq *eq, uint8_t enabled);

/* Sets the five band gains in integer decibels, -12..+12, and commits the whole
 * curve. Returns 1 when the curve was accepted; 0 for NULL, a gain outside the
 * grid, or a curve whose headroom product exceeds the cap. The current
 * ReplayGain setting is part of that product, so a curve that fits with
 * ReplayGain off can be refused with a boost on. On 0 nothing changes — the
 * previous curve, coefficients, skip mask and headroom stay in force — so a
 * refused edit is a refusal and not a half-applied one. */
int den_audio_eq_set_curve(den_audio_eq *eq,
                           const int8_t gain_db[DEN_AUDIO_EQ_BANDS]);

/* One band of the current curve, with the same rules and the same refusal. */
int den_audio_eq_set_band(den_audio_eq *eq, uint32_t index, int8_t gain_db);

/* A preset from the engine's fixture table. The preset's gains go through
 * `den_audio_eq_set_curve`; a preset that would exceed the cap is refused, which
 * is a bug in the table rather than a device condition. */
int den_audio_eq_set_preset(den_audio_eq *eq, const den_audio_eq_preset *preset);

/* ReplayGain, §11.12. Off by default. When `enabled` is zero the gain is ignored
 * and unity is stored. When it is on, `gain_q29` must be in the range above; a
 * boost is folded into the headroom product and the setting is refused if that
 * would exceed the cap, while a cut is not (a cut cannot raise a peak). Returns
 * 1 on success and 0 for NULL, an out-of-range gain, or a refused headroom. */
int den_audio_eq_set_replaygain(den_audio_eq *eq, int32_t gain_q29,
                                 uint8_t enabled);

/* Processes interleaved left/right int16 in place. `samples` counts int16
 * values, so a stereo block is even; an odd count, a NULL block or zero samples
 * returns 0 and touches nothing. Returns the number of samples handled.
 *
 * In bypass nothing is written, not even the value that was already there.
 * Otherwise every sample goes through the active bands (the skip mask is read
 * per band), the headroom multiply (unless it is unity), the ReplayGain
 * multiply when it is on, and the one int16 clamp. `multiplies` advances by one
 * per sample in that path. */
uint32_t den_audio_eq_apply(den_audio_eq *eq, int16_t *interleaved,
                            uint32_t samples);

/* §14.10's counters, for a caller holding a const pointer. A NULL stage has
 * counted nothing and is bypassed. */
uint32_t den_audio_eq_multiplies(const den_audio_eq *eq);
uint32_t den_audio_eq_clipped(const den_audio_eq *eq);
int den_audio_eq_is_bypassed(const den_audio_eq *eq);

/* The fixture table. `preset_at` returns NULL past the end. */
uint32_t den_audio_eq_preset_count(void);
const den_audio_eq_preset *den_audio_eq_preset_at(uint32_t index);

/* The band declaration, for a caller drawing a value or checking a limit (the
 * gain and headroom of the current curve). NULL when the stage is NULL or the
 * index is past five. */
const den_audio_eq_band *den_audio_eq_band_at(const den_audio_eq *eq,
                                               uint32_t index);

/* The engine's fixed shape for one band: corner, Q and both rates' coefficients.
 * Const, because it is the engine's and no caller may rewrite the band
 * structure. NULL past five. */
const den_audio_eq_shape *den_audio_eq_shape_at(uint32_t index);

#endif /* DEN_AUDIO_EQ_H */
