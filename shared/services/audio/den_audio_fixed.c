/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_fixed.c — see the header for the contracts this file implements.
 *
 * Everything here is arithmetic and a clamp. There is no state, no branch on a
 * global, and nowhere a divide (§11.4).
 */
#include "den_audio_fixed.h"

/* Round half away from zero, on the magnitude, then put the sign back.
 *
 * The magnitude is taken without negating the whole value: -(-2^63) is not
 * representable, and den_audio_scale() can be handed exactly that when a caller
 * multiplies the most negative int32 by a full-scale reciprocal. Working on the
 * magnitude with unsigned arithmetic costs one branch and removes the one input
 * that would otherwise be undefined behaviour.
 *
 * Symmetric rounding is not a detail: rounding half *up* instead would give
 * -0.5 -> 0 and +0.5 -> 1, which is half a least-significant bit of DC on every
 * symmetric signal. Ties here land an equal distance from zero on both sides.
 */
static int64_t den_audio_round_away(int64_t value, uint8_t shift)
{
    const uint64_t half = (uint64_t)1 << (shift - 1u);
    uint64_t magnitude;
    uint64_t rounded;
    int64_t result;

    if (value < 0)
    {
        magnitude = (uint64_t)(-(value + 1)) + 1u;
    }
    else
    {
        magnitude = (uint64_t)value;
    }
    rounded = (magnitude + half) >> shift;

    /* `rounded` cannot exceed 2^62 for shift >= 1, so the cast back is safe; a
     * shift of zero never reaches here. */
    result = (int64_t)rounded;
    return (value < 0) ? -result : result;
}

int16_t den_audio_sat16(int32_t value)
{
    if (value > DEN_AUDIO_MAX16)
    {
        return (int16_t)DEN_AUDIO_MAX16;
    }
    if (value < DEN_AUDIO_MIN16)
    {
        return (int16_t)DEN_AUDIO_MIN16;
    }
    return (int16_t)value;
}

int32_t den_audio_sat32(int64_t value)
{
    if (value > 2147483647LL)
    {
        return 2147483647;
    }
    if (value < -2147483648LL)
    {
        return -2147483647 - 1;
    }
    return (int32_t)value;
}

/* The shift is applied to a 64-bit value before the clamp, so a stage that has
 * summed three bands cannot overflow on the way to the clamp: the narrowest
 * point in the path is the sample, and it is the last thing that happens. */
/* The same rounding without a clamp. The equaliser's biquad keeps ten
 * fractional bits so its 60 Hz pole does not amplify a half-LSB rounding error
 * into an audible ring; that path saturates once, when the biquad returns its
 * int16-range sample. A shift of zero is legal and returns the value. */
int64_t den_audio_round_shift64(int64_t value, uint8_t shift)
{
    if (shift == 0u)
    {
        return value;
    }
    return den_audio_round_away(value, shift);
}

int16_t den_audio_round_shift16(int64_t value, uint8_t shift)
{
    if (shift == 0u)
    {
        return den_audio_sat16(den_audio_sat32(value));
    }
    return den_audio_sat16(den_audio_sat32(den_audio_round_away(value, shift)));
}

int32_t den_audio_round_shift32(int64_t value, uint8_t shift)
{
    if (shift == 0u)
    {
        return den_audio_sat32(value);
    }
    return den_audio_sat32(den_audio_round_away(value, shift));
}

int16_t den_audio_apply_q30(int16_t sample, int32_t gain_q30)
{
    /* int64 on purpose: 2^15 times 2^31 is 2^46 and does not fit anything
     * narrower. On this core that is one library call (§11.4's "64-bit
     * accumulation is written out"), and the alternative — two 32-bit
     * multiplies and a shift dance — is more code for the same result. */
    const int64_t product = (int64_t)sample * (int64_t)gain_q30;

    return den_audio_round_shift16(product, 30u);
}

int32_t den_audio_mul_q31(int32_t a, int32_t b)
{
    const int64_t product = (int64_t)a * (int64_t)b;

    return den_audio_round_shift32(product, 31u);
}
