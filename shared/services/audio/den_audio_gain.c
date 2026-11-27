/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_gain.c — one gain, and the skip that §11.11 requires.
 */
#include "den_audio_gain.h"

#include "den_audio_fixed.h"

void den_audio_gain_init(den_audio_gain *gain)
{
    if (gain == 0)
    {
        return;
    }
    gain->gain_q30 = DEN_AUDIO_UNITY_Q30;
    gain->bypass = 1u;
    gain->multiplies = 0u;
}

int den_audio_gain_set(den_audio_gain *gain, int32_t gain_q30)
{
    if (gain == 0)
    {
        return 0;
    }
    gain->gain_q30 = gain_q30;
    /* Unity is the only value that means "do nothing", so it is the only value
     * that sets the skip. The comparison is exact and not a tolerance: 1.0 is
     * representable in Q30, which is the reason the convention was chosen. */
    gain->bypass = (gain_q30 == DEN_AUDIO_UNITY_Q30) ? 1u : 0u;
    return 1;
}

uint32_t den_audio_gain_apply(den_audio_gain *gain, int16_t *interleaved,
                              uint32_t samples)
{
    uint32_t i;

    if ((gain == 0) || (interleaved == 0) || (samples == 0u))
    {
        return 0u;
    }
    if (gain->bypass != 0u)
    {
        return samples;
    }
    for (i = 0u; i < samples; i++)
    {
        interleaved[i] = den_audio_apply_q30(interleaved[i], gain->gain_q30);
    }
    gain->multiplies += samples;
    return samples;
}

uint32_t den_audio_gain_multiplies(const den_audio_gain *gain)
{
    return (gain == 0) ? 0u : gain->multiplies;
}
