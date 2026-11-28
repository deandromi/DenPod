#ifndef DEN_PCM_H
#define DEN_PCM_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_pcm.h — the staged block that WAV and AIFF share: two stages and a pull.
 *
 * den_aiff.h says it out loud in its own words — "its decode arithmetic as
 * none, the same sentence as WAV's: the samples are the file" — and the two
 * readers proved it by carrying the same three functions twice. The stage was a
 * pair of byte loads per sample, the byte order was the only difference between
 * the copies, and the pull was a copy with a place kept in a counter. That is
 * §3.1.2's failure in its smallest form: one contract, two bodies, and the first
 * correction to one of them drifting from the other.
 *
 * So this module is the body, and both readers embed it:
 *
 *     den_pcm_stage_le   WAV: 16-bit little-endian words, already the device's
 *     den_pcm_stage_be   AIFF: 16-bit big-endian words, byteswapped into it
 *     den_pcm_pull       interleaved left/right out, up to `max_pairs`, with the
 *                        place kept so a small ring refills one block over
 *                        several calls
 *
 * **Mono writes both slots.** A one-channel file stages its sample twice, as
 * den_flac_pull and den_alac_pull do, so the consumer of any decoder never has a
 * channel-count branch. That rule lives here now rather than in two readers.
 *
 * What is deliberately not here: the walk. RIFF's and IFF's state machines keep
 * their own skip loop, their own rate parsers and their own named refusals,
 * because each must return its own vocabulary and advance its own state byte.
 * The skip loop is the same twelve lines in both readers and stays duplicated on
 * purpose: it is the walk, it has no PCM in it, and folding two formats'
 * refusals into a shared function would be a third contract rather than one
 * fewer.
 *
 * No divide, no float, no heap (§11.4, §13.6): the block is a 4,096-frame
 * sample-frame shift, and every sample is a byte load and a cast.
 */

#include <stdint.h>

/* The staged block, in sample frames. 4,096 is the slice the scheduler already
 * budgets for ALAC (§11.13), and it is a power of two so the frame arithmetic in
 * every reader is a shift — this module and both readers have no divide
 * anywhere, because a divide is a library call on this core (§1.2, §11.4). */
#define DEN_PCM_MAX_BLOCK 4096u

/* One staged block of interleaved 16-bit pairs. The caller owns the storage
 * (§12.10: no heap), and the structure is in this header so a reader can embed
 * it and a caller can place the whole decoder in an arena. */
typedef struct
{
    uint32_t frames; /* frames staged in pair[] */
    uint32_t offset; /* frames of that block already pulled */
    int16_t  pair[2u * DEN_PCM_MAX_BLOCK];
} den_pcm;

/* An empty block. Idempotent; NULL is survivable and does nothing. */
void den_pcm_init(den_pcm *p);

/* Stages `frames` whole 16-bit little-endian frames (WAV's order).
 *
 * `channels` is 1 or 2 and is the reader's, because the channel count is a fact
 * of its header — the fmt body, the COMM body — and not of the block. One
 * channel duplicates its sample into both slots; two interleave.
 *
 * The block is written from its first pair, and the seam guarantees that is
 * where the write belongs: a reader refuses a feed while a block is staged, and
 * a pull that empties the block resets it, so `frames` is zero when a stage
 * begins. `frames` accumulates rather than being assigned so the accounting
 * reads the same as the two readers' own `block_frames += take` did. */
void den_pcm_stage_le(den_pcm *p, const uint8_t *bytes, uint32_t frames,
                      uint32_t channels);

/* The same, for 16-bit big-endian frames (AIFF's order). The byteswap is the
 * whole of AIFF's decode: the word's two bytes are put into the device's order
 * and the value is the same two's complement number. */
void den_pcm_stage_be(den_pcm *p, const uint8_t *bytes, uint32_t frames,
                      uint32_t channels);

/* Frames that still fit in the block: DEN_PCM_MAX_BLOCK - frames. A reader
 * takes at most this many from a window, so a block is never overfilled. */
uint32_t den_pcm_room(const den_pcm *p);

/* Frames staged and not yet pulled: frames - offset. Zero means the block is
 * drained, which is when a reader's own staged flag is cleared. */
uint32_t den_pcm_waiting(const den_pcm *p);

/* Writes the staged block as interleaved left/right 16-bit samples up to
 * `max_pairs`, and sets `*pairs`. A block larger than `max_pairs` stays staged
 * with its place kept in `offset`, so a small ring refills it across calls.
 * Returns 1 when anything was written, 0 when no block is staged (or `out` is
 * NULL, or `max_pairs` is zero, which is a legal empty request rather than an
 * error). `*pairs` is set to zero on every path, including the empty one. */
int32_t den_pcm_pull(den_pcm *p, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs);

#endif /* DEN_PCM_H */
