/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_ring.c — indices and two counters. No memory, no divide, no state
 * outside the ring the caller holds.
 */
#include "den_audio_ring.h"

uint32_t den_audio_ring_difference(uint32_t later, uint32_t earlier)
{
    /* Unsigned subtraction wraps by definition (C99 6.2.5p9), so this is the
     * occupancy even when the counters pass 2^32 — no branch, no divide. */
    return (uint32_t)(later - earlier);
}

int den_audio_ring_init(den_audio_ring *ring, uint32_t chunks)
{
    if (ring == 0)
    {
        return 0;
    }
    if (chunks < DEN_AUDIO_RING_MIN_CHUNKS)
    {
        return 0;
    }
    /* A power of two, tested without `%`: n & (n - 1) is zero only for 1 and the
     * powers of two, and 1 is already excluded. */
    if ((chunks & (chunks - 1u)) != 0u)
    {
        return 0;
    }
    ring->chunks = chunks;
    ring->mask = chunks - 1u;
    ring->write = 0u;
    ring->read = 0u;
    return 1;
}

uint32_t den_audio_ring_chunks(const den_audio_ring *ring)
{
    return (ring == 0) ? 0u : ring->chunks;
}

uint32_t den_audio_ring_filled(const den_audio_ring *ring)
{
    if (ring == 0)
    {
        return 0u;
    }
    return den_audio_ring_difference(ring->write, ring->read);
}

uint32_t den_audio_ring_space(const den_audio_ring *ring)
{
    if (ring == 0)
    {
        return 0u;
    }
    return (uint32_t)(ring->chunks - den_audio_ring_filled(ring));
}

int den_audio_ring_next_write(const den_audio_ring *ring, uint32_t *index)
{
    if ((ring == 0) || (index == 0))
    {
        return 0;
    }
    if (den_audio_ring_filled(ring) >= ring->chunks)
    {
        return 0;
    }
    *index = (uint32_t)(ring->write & ring->mask);
    return 1;
}

int den_audio_ring_next_read(const den_audio_ring *ring, uint32_t *index)
{
    if ((ring == 0) || (index == 0))
    {
        return 0;
    }
    if (den_audio_ring_filled(ring) == 0u)
    {
        return 0;
    }
    *index = (uint32_t)(ring->read & ring->mask);
    return 1;
}

int den_audio_ring_publish(den_audio_ring *ring)
{
    if (ring == 0)
    {
        return 0;
    }
    if (den_audio_ring_filled(ring) >= ring->chunks)
    {
        return 0;
    }
    ring->write++;
    return 1;
}

int den_audio_ring_consume(den_audio_ring *ring)
{
    if (ring == 0)
    {
        return 0;
    }
    if (den_audio_ring_filled(ring) == 0u)
    {
        return 0;
    }
    ring->read++;
    return 1;
}
