#ifndef DEN_AUDIO_RING_H
#define DEN_AUDIO_RING_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_ring.h — §12.9's chunk bookkeeping, and none of its memory.
 *
 * "A ring of fixed chunks, not one block." §12.9 gives three consequences and
 * this file is the first and the third of them:
 *
 *   - the ring may take whatever free memory it can find, in pieces, because the
 *     DMA gathers across a descriptor list — so this module never holds a
 *     pointer and never assumes the chunks are adjacent. It deals in *indices*,
 *     and the caller (or the descriptor chain, which is the HAL's) turns an
 *     index into an address.
 *   - "the ring is a power of two of chunks, so advancing is a mask rather than
 *     a modulo — and there is no integer divide on this chip (§1.2) to do the
 *     modulo with." That is not a micro-optimisation: `%` on this core is a
 *     library call, and a library call inside the refill path is exactly what
 *     §11.13 forbids. There is no `%` and no `/` in this file, and
 *     `audio-checks` refuses the object if one appears.
 *
 * Full and empty cannot be told apart by two cursors alone, so they are
 * free-running 32-bit counters and the occupancy is their *difference*: unsigned
 * arithmetic wraps by definition, so the difference is correct across the wrap
 * without a branch (the same reasoning den_time.h uses). `den_audio_ring_difference`
 * is that subtraction, exposed so the wrap can be proved on its own rather than
 * only by filling a ring four billion times.
 *
 * What is deliberately not here: the number of chunks (that follows from §11.7's
 * measured number of seconds, and a chosen number is a number without a status —
 * §12.8), the refill policy ("one size, two policies" is §11.7's, and neither
 * policy is decided), the descriptors, and any memory at all (§12.10).
 */

#include <stdint.h>

/* Two chunks is the smallest ring that can hold one playing and one filling. */
#define DEN_AUDIO_RING_MIN_CHUNKS 2u

typedef struct
{
    uint32_t chunks; /* a power of two */
    uint32_t mask;   /* chunks - 1 */
    uint32_t write;  /* chunks published since init, free-running */
    uint32_t read;   /* chunks released since init, free-running */
} den_audio_ring;

/* Returns 1 when the ring was usable. A count of zero, one, or not a power of
 * two is refused — 0 for the caller, and the power-of-two rule is a property of
 * the ring rather than advice (§12.9). */
int den_audio_ring_init(den_audio_ring *ring, uint32_t chunks);

/* The chunk the producer should fill, and the chunk the consumer should play.
 * Both are refused when there is nothing to do: a full ring has no next write,
 * an empty ring has no next read. Refusing rather than wrapping is the whole of
 * "a producer never overwrites a chunk the consumer has not released" — the
 * alternative is a refill that silently eats the music it was meant to precede. */
int den_audio_ring_next_write(const den_audio_ring *ring, uint32_t *index);
int den_audio_ring_next_read(const den_audio_ring *ring, uint32_t *index);

/* Advance the cursor that `next_write` / `next_read` named. Returns 1 on
 * success and 0 when the ring is full or empty respectively — the same refusal
 * as above, so a caller that advances without asking still cannot corrupt the
 * occupancy. */
int den_audio_ring_publish(den_audio_ring *ring);
int den_audio_ring_consume(den_audio_ring *ring);

uint32_t den_audio_ring_chunks(const den_audio_ring *ring);
uint32_t den_audio_ring_filled(const den_audio_ring *ring);
uint32_t den_audio_ring_space(const den_audio_ring *ring);

/* later - earlier, in 32-bit unsigned arithmetic: correct across the wrap. */
uint32_t den_audio_ring_difference(uint32_t later, uint32_t earlier);

#endif /* DEN_AUDIO_RING_H */
