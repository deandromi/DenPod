#ifndef DEN_AUDIO_FIXED_H
#define DEN_AUDIO_FIXED_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_fixed.h — the arithmetic of §11.4, and nothing else.
 *
 * "Fixed point, integer samples from the decoder to the DMA. No floating point
 * anywhere in the audio path, which is not a preference but a consequence of
 * §1.2: there is no FPU on this chip." §11.4 then names the three things it
 * costs — speed, code volume, headroom — and this file is the second of those:
 * guard bits, saturation and 64-bit accumulation written out, once, so that the
 * stages above it do not each invent their own.
 *
 * The four rules that make this module auditable:
 *
 *   1. Every function is pure. No state, no allocation, no globals (§13.14).
 *   2. Every function saturates instead of wrapping. A wrap in audio is a click,
 *      and a click is the one artefact a person notices immediately.
 *   3. Rounding is round-half-away-from-zero, applied to the magnitude, so the
 *      two signs round alike and a symmetric signal gains no DC. Rounding half
 *      *up* instead would give -0.5 -> 0 and +0.5 -> 1, which is half an LSB of
 *      offset on every signal whose mean is zero.
 *   4. There is no division here. §11.4: "anything with a division in it *is
 *      expensive* on this core", and §1.2's core has no divide instruction at
 *      all — so a divide would be a library call inside the audio path. Where a
 *      stage needs to divide by a constant, it multiplies by a reciprocal that
 *      was computed where a divide was affordable (the companion, §7.7, or a
 *      table built once at startup), and den_audio_scale() applies it.
 *
 * No shared error type is included. That is deliberate and it is a report, not a
 * preference: shared/core/ currently holds three mutually exclusive ones —
 * den_err.h, den_error.h and den_status.h — each defining DEN_OK, so including
 * any of them here would make this file a party to a choice that is the
 * integrator's to make (§3.1.2). None of the functions below can fail; they
 * return a value.
 */

#include <stdint.h>

/* Q15 for a 16-bit sample, Q30 for a gain. 2^30 = 1.0 exactly, which is what
 * makes unity a representable value rather than an approximation — and unity
 * being representable is what lets §11.11 demand that the multiply be *skipped*
 * instead of performed with a unity coefficient. */
#define DEN_AUDIO_UNITY_Q30 1073741824

/* int16 limits, spelled out because <limits.h> is not in §12.18's named set. */
#define DEN_AUDIO_MIN16 (-32768)
#define DEN_AUDIO_MAX16 32767

/* Clamp to what a sample can hold. The input is wider on purpose: a stage that
 * has already summed three bands hands over a 32-bit value and lets the last
 * clamp decide, rather than clamping three times and hiding which one bound. */
int16_t den_audio_sat16(int32_t value);
int32_t den_audio_sat32(int64_t value);

/* Rounding right shift, then saturate. `shift` of zero is legal and means the
 * value is only clamped. Round half away from zero: a remainder of exactly half
 * the divisor lands an equal step from zero on both sides, so a symmetric signal
 * acquires no offset. The magnitude is rounded and the sign put back, which is
 * what keeps that true at the most negative input as well.
 *
 * `shift` must be 0..47; anything larger is a caller bug, and since this is the
 * audio path and not a parser, the guard is a compile-time-visible constant
 * rather than a status code. */
int16_t den_audio_round_shift16(int64_t value, uint8_t shift);
int32_t den_audio_round_shift32(int64_t value, uint8_t shift);

/* One sample times one gain, rounded, saturated. This is the whole of a linear
 * stage: the equaliser's bands, ReplayGain's scalar (§11.12) and the headroom
 * (§11.11) are each some number of these.
 *
 * At gain == DEN_AUDIO_UNITY_Q30 the result is the input, exactly, for every
 * int16 — which is a property of the arithmetic and is *not* licence to use it:
 * §11.11 says a bypassed stage performs no multiply at all, and
 * den_audio_gain.h is where that rule lives. */
int16_t den_audio_apply_q30(int16_t sample, int32_t gain_q30);

/* Q31 × Q31 -> Q31, rounded and saturated. The biquads of §11.11 are written in
 * this form: coefficients in Q31, a 64-bit accumulator, and one clamp at the
 * end. */
int32_t den_audio_mul_q31(int32_t a, int32_t b);

/* Division by a constant is not here yet, and that absence is deliberate.
 *
 * §11.4 names "multiplication by reciprocal" as the way to divide on this
 * machine, and the first draft of this file had it. Two things sent it back:
 *
 *   1. Nothing in the tree calls it yet. A helper with no caller is arithmetic
 *      nobody has needed, and unused arithmetic is where a bug waits.
 *   2. The obvious version is wrong, and the suite proved it within the hour.
 *      Take r = ceil(2^shift / d) and compute (value * r) >> shift: for positive
 *      values that is floor(value / d), but for a *negative exact multiple* it
 *      is floor(value / d) - 1, because the product lands a hair below the
 *      integer it belongs on and the arithmetic shift floors. -3 with d = 3 came
 *      out as -2.
 *
 * So when a caller exists (§11.10's ladder, §11.11's coefficients — both
 * setup-time, not per sample), the shape is: a struct holding the reciprocal,
 * the shift *and the divisor*, an init that computes them once, and an apply
 * that corrects by one when q * d > value or q * d <= value - d. Corrections
 * need the divisor, which is exactly what the first draft threw away. The init's
 * divide must itself be written without `/` (a 32-step binary division), or the
 * object grows the __aeabi_uidiv call that audio-checks exists to refuse.
 */

#endif /* DEN_AUDIO_FIXED_H */
