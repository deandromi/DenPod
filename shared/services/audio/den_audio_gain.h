#ifndef DEN_AUDIO_GAIN_H
#define DEN_AUDIO_GAIN_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_gain.h — one linear stage, and the rule that makes §11.2 testable.
 *
 * §11.11 states the rule this file exists for: "Bypassed means no multiply. Not
 * 'coefficients set to unity' — the stage is skipped, so §11.2's claim survives
 * with the equaliser in the chain but off."
 *
 * That is not a micro-optimisation to be traded away later. §11.2 claims that
 * with the processing bypassed and every gain at 0 dB, "the samples that reach
 * the DAC are the samples the decoder produced" — identical, not similar. A
 * multiply by a unity coefficient *happens* to be exact in int16 for the Q30
 * representation, but it is exact by lucky rounding rather than by construction,
 * and it costs a multiply per sample and per channel on a machine with no
 * multiplier to spare. So unity is not represented by a coefficient at all: it
 * is represented by `bypass`, and the counter proves no multiply happened.
 *
 * The counter is §14.10's: every performance claim in this project names a
 * counter compiled into the build, and "the equaliser is off, so it costs
 * nothing" is a performance claim.
 *
 * Scope, stated because it is easy to over-read: this is one gain, applied to a
 * block. It is not the equaliser (the bands are §11.11's and their design is not
 * written), it is not the volume (that is the codec's analog stage, §11.10), and
 * it does not compute the headroom. Note that a gain *above* unity through this
 * stage clamps at full scale, which means §11.11's "a preset that boosts 9 dB
 * cannot clip" cannot be built out of this function alone — see the report
 * attached to this branch: it needs the headroom stage's position settled, and
 * §11.2's diagram puts the codec's digital master *after* the processing.
 */

#include <stdint.h>

typedef struct
{
    int32_t  gain_q30;  /* 2^30 = 1.0; the Q30 convention of den_audio_fixed.h */
    uint8_t  bypass;    /* 1 = unity, and the multiply is not performed */
    uint32_t multiplies; /* samples multiplied since init — §14.10's counter */
} den_audio_gain;

/* A gain that is 0 dB and bypassed. The state a device boots in, and the only
 * state in which §11.2's claim is expected to hold by construction. */
void den_audio_gain_init(den_audio_gain *gain);

/* Sets the gain. Returns 1 when the gain was stored and 0 when `gain` is NULL —
 * the only failure this module has, and it is a caller bug rather than a device
 * condition, which is why it is a return value and not a status type (§3.1.2:
 * this module takes no side in shared/core's three competing error headers).
 *
 * A gain of exactly DEN_AUDIO_UNITY_Q30 sets bypass; any other value clears it. */
int den_audio_gain_set(den_audio_gain *gain, int32_t gain_q30);

/* Applies the gain to interleaved left/right samples in place, and returns how
 * many it handled. NULL or a count of zero handles nothing and returns zero; a
 * NULL block is therefore not an error, because "nothing to do" is a legal
 * request from a refill that arrived empty.
 *
 * In bypass nothing is written, not even the value that was already there: a
 * stage that touches memory to prove it ran is a stage that costs bandwidth. */
uint32_t den_audio_gain_apply(den_audio_gain *gain, int16_t *interleaved,
                              uint32_t samples);

/* The counter, for a caller holding a const pointer. */
uint32_t den_audio_gain_multiplies(const den_audio_gain *gain);

#endif /* DEN_AUDIO_GAIN_H */
