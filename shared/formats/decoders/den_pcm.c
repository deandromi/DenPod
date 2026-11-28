/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_pcm.c — the block WAV and AIFF stage into, and the copy that hands it
 * on.
 *
 * See the header for the contract. Everything here is a byte load, a shift and
 * an assignment: no sample is added, multiplied, divided or rounded, because for
 * these two formats the samples are the file (§11.3).
 */
#include "den_pcm.h"

/* --- one word, in the file's order -------------------------------------- */

/* A 16-bit word read as unsigned and cast at the assignment rather than here:
 * the cast to int16_t is the two's complement interpretation of the same bits,
 * and doing it once keeps the sign extension out of the byte arithmetic. */
static uint16_t den_pcm_word(const uint8_t *p, uint32_t big_endian)
{
    if (big_endian != 0u)
    {
        return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
    }
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

/* The one stage body. A mono frame is written to both slots, which is the same
 * duplication den_flac_pull and den_alac_pull perform, so the consumer never
 * branches on the channel count. */
static void den_pcm_stage(den_pcm *p, const uint8_t *bytes, uint32_t frames,
                          uint32_t channels, uint32_t big_endian)
{
    uint32_t i;

    if (channels == 2u)
    {
        for (i = 0u; i < frames; i++)
        {
            p->pair[2u * i] = (int16_t)den_pcm_word(bytes, big_endian);
            p->pair[(2u * i) + 1u] =
                (int16_t)den_pcm_word(bytes + 2u, big_endian);
            bytes += 4u;
        }
    }
    else
    {
        for (i = 0u; i < frames; i++)
        {
            const int16_t sample = (int16_t)den_pcm_word(bytes, big_endian);

            p->pair[2u * i] = sample;
            p->pair[(2u * i) + 1u] = sample;
            bytes += 2u;
        }
    }
    p->frames += frames;
}

/* --- the public seam ---------------------------------------------------- */

void den_pcm_init(den_pcm *p)
{
    uint32_t i;

    if (p == 0)
    {
        return;
    }
    p->frames = 0u;
    p->offset = 0u;
    for (i = 0u; i < (2u * DEN_PCM_MAX_BLOCK); i++)
    {
        p->pair[i] = 0;
    }
}

void den_pcm_stage_le(den_pcm *p, const uint8_t *bytes, uint32_t frames,
                      uint32_t channels)
{
    den_pcm_stage(p, bytes, frames, channels, 0u);
}

void den_pcm_stage_be(den_pcm *p, const uint8_t *bytes, uint32_t frames,
                      uint32_t channels)
{
    den_pcm_stage(p, bytes, frames, channels, 1u);
}

uint32_t den_pcm_room(const den_pcm *p)
{
    return DEN_PCM_MAX_BLOCK - p->frames;
}

uint32_t den_pcm_waiting(const den_pcm *p)
{
    return p->frames - p->offset;
}

int32_t den_pcm_pull(den_pcm *p, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs)
{
    uint32_t remaining;
    uint32_t n;
    uint32_t i;

    if (pairs != 0)
    {
        *pairs = 0u;
    }
    if ((p == 0) || (out == 0) || (max_pairs == 0u))
    {
        return 0;
    }

    remaining = p->frames - p->offset;
    if (remaining == 0u)
    {
        return 0;
    }
    n = (max_pairs < remaining) ? max_pairs : remaining;
    for (i = 0u; i < (2u * n); i++)
    {
        out[i] = p->pair[(2u * p->offset) + i];
    }
    p->offset += n;
    if (p->offset == p->frames)
    {
        p->frames = 0u;
        p->offset = 0u;
    }
    if (pairs != 0)
    {
        *pairs = n;
    }
    return 1;
}
