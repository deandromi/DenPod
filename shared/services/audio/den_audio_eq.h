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
 * **The topology.** Five peaking biquads in series, after the decoder and before
 * the headroom of §11.2. The corners and Q are fixed (60, 240, 1000, 3500 and
 * 10000 Hz; Q 0.7071, 1, 1, 1, 0.7071); what a preset or the person's own curve
 * sets is one gain per band. This is a graphic equaliser, not a parametric one:
 * the band structure is the engine's, and the curve is the five gains over it.
 *
 * **The fixed-point formats, named because §11.4 asks for them:**
 *
 *   corner_hz        integer hertz, no fractional part
 *   q_q16            Q16.16, 1.0 = 65536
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
 * **The gain is quantised to 1 dB.** The biquads' coefficients are built at
 * setup from a 25-entry table (-12..+12 dB in 1 dB steps), so a requested gain
 * lands on the nearest step and the band reports the gain it actually applies.
 * The curve a person edits is therefore a graphic equaliser with a 1 dB step;
 * the step is an engine fixture, not a §4.7 design decision.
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
 *
 * **The one open question, stated where the next reader will find it.** §11.2
 * draws the headroom stage after the processing, and §11.10 places it in the
 * codec's digital master volume. A codec register after a 16-bit I2S interface
 * cannot stop an overflow that happened inside the processing, so this module
 * applies the headroom attenuation itself, after the biquads and before the
 * int16 clamp. `headroom_q16` and `attenuation_q30` are exposed so the caller
 * can see the number §11.11 asks for and hold the codec's digital stage at 0 dB;
 * applying both would attenuate twice. Whether the codec stage or this one is
 * the headroom is the owner's decision (§14.4), not this header's.
 */

#include <stdint.h>

/* Five bands, one biquad each. The number is the engine's contract with the
 * preset table and with the curve a caller stores. */
#define DEN_AUDIO_EQ_BANDS 5u

/* The two rates §11.5 permits the firmware to play. There is no other table:
 * the coefficients are different, and an unsupported rate is refused rather
 * than silently played with the wrong corners. */
#define DEN_AUDIO_EQ_RATE_44100 44100u
#define DEN_AUDIO_EQ_RATE_48000 48000u

/* The gain grid: 25 steps from -12 to +12 dB, 1 dB apart. The Q29 values are
 * the response at the band's corner, not the biquad's A parameter. */
#define DEN_AUDIO_EQ_GAIN_STEPS 25u
#define DEN_AUDIO_EQ_GAIN_MIN_DB (-12)
#define DEN_AUDIO_EQ_GAIN_MAX_DB 12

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

/* One band's declaration. `corner_hz` and `q_q16` are fixed by the engine's
 * shape table; a caller reads them and sets only `gain_q29`. `headroom_q16` is
 * derived at set-up and is part of the declaration rather than a hidden
 * constant: a band that boosts 9 dB says so here. */
typedef struct
{
    uint32_t corner_hz;     /* integer Hz */
    uint32_t q_q16;         /* Q16.16; the peaking filter's Q */
    int32_t  gain_q29;      /* Q29; the response at corner_hz */
    int32_t  headroom_q16;  /* Q16.16; max(1, gain) times the guard */
} den_audio_eq_band;

/* A named shape. The names and the gains are fixtures: they exist so the suite
 * and the caller have a set of curves that are known to be inside the headroom
 * cap and to exercise boosts, cuts and both extremes. §4.7 owns the real list. */
typedef struct
{
    const char *name;
    int32_t gain_q29[DEN_AUDIO_EQ_BANDS];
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
 * the engine's and a caller must not interpret them. */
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
    uint32_t rate;             /* 44100 or 48000, or 0 after a failed init */
    uint8_t  rate_index;       /* 0 = 44.1 kHz, 1 = 48 kHz */
    uint8_t  enabled;          /* the caller's switch */
    uint8_t  replaygain_on;    /* off by default */
    uint8_t  bypass;           /* effective: nothing to do, so no multiply */
    uint8_t  bands_active;     /* at least one band is not at 0 dB */
} den_audio_eq;

/* A stage at 0 dB on every band, ReplayGain off and bypassed — the state the
 * device boots in. Returns 1 for 44100 or 48000 and 0 for NULL or any other
 * rate; a refused init leaves the stage bypassed and unusable until it is
 * initialised again, so a caller that ignores the return value cannot process
 * samples with an unbuilt coefficient set. */
int den_audio_eq_init(den_audio_eq *eq, uint32_t sample_rate);

/* The caller's on/off switch. Off is bypass regardless of the curve. On with a
 * flat curve and ReplayGain off is also bypass: there is nothing to multiply.
 * Turning it on resets the biquad states, so a stage that was skipped does not
 * start from a stale history. Returns 1, or 0 for NULL. */
int den_audio_eq_set_enabled(den_audio_eq *eq, uint8_t enabled);

/* Sets the five band gains, Q29, and quantises each to the nearest 1 dB step.
 * Returns 1 when the whole curve was accepted; 0 for NULL, a gain outside
 * -12..+12 dB, or a curve whose headroom product exceeds the cap. The current
 * ReplayGain setting is part of that product, so a curve that fits with
 * ReplayGain off can be refused with a boost on. On 0 nothing changes — the
 * previous curve, coefficients and headroom stay in force — so a refused edit
 * is a refusal and not a half-applied one. */
int den_audio_eq_set_curve(den_audio_eq *eq,
                           const int32_t gain_q29[DEN_AUDIO_EQ_BANDS]);

/* One band of the current curve, with the same rules and the same refusal. */
int den_audio_eq_set_band(den_audio_eq *eq, uint32_t index, int32_t gain_q29);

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
 * Otherwise every sample goes through the active bands, the headroom multiply
 * (unless it is unity), the ReplayGain multiply when it is on, and the one
 * int16 clamp. `multiplies` advances by one per sample in that path. */
uint32_t den_audio_eq_apply(den_audio_eq *eq, int16_t *interleaved,
                            uint32_t samples);

/* §14.10's counters, for a caller holding a const pointer. A NULL stage has
 * counted nothing and is bypassed. */
uint32_t den_audio_eq_multiplies(const den_audio_eq *eq);
uint32_t den_audio_eq_clipped(const den_audio_eq *eq);
int den_audio_eq_is_bypassed(const den_audio_eq *eq);

/* The gain grid's endpoints, Q29. A caller that wants the extreme of the
 * person's own curve reads these rather than recomputing 10^(x/20) with a
 * divide the device does not have. */
int32_t den_audio_eq_gain_min_q29(void);
int32_t den_audio_eq_gain_max_q29(void);

/* The fixture table. `preset_at` returns NULL past the end. */
uint32_t den_audio_eq_preset_count(void);
const den_audio_eq_preset *den_audio_eq_preset_at(uint32_t index);

/* The band declaration, for a caller drawing a value or checking a limit. NULL
 * when the stage is NULL or the index is past five. */
const den_audio_eq_band *den_audio_eq_band_at(const den_audio_eq *eq,
                                               uint32_t index);

#endif /* DEN_AUDIO_EQ_H */
