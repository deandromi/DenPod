/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_trim.c — the intersection of a block with the music of a stream.
 *
 * No state beyond the cursor, no allocation, no divide, no branch on a global.
 * The one thing to be careful about is the arithmetic at the edges: `position`
 * and `keep` are 32-bit and a stream may be an hour long, so the sums are taken
 * in 64 bits and only the answer is narrowed.
 */
#include "den_audio_trim.h"

int den_audio_trim_init(den_audio_trim *trim, const den_audio_span *span)
{
    uint64_t keep;

    if ((trim == 0) || (span == 0))
    {
        return 0;
    }
    trim->position = 0u;
    trim->clamped = 0u;
    trim->timing = span->timing;
    trim->start = 0u;
    trim->keep = 0u;

    if (span->timing != DEN_AUDIO_TIMING_EXACT)
    {
        /* §11.8: where the data is absent the person gets a short and honest
         * silence. The honest part is here — every frame the stream has is
         * music as far as this module knows, and nothing is faded at the seam. */
        trim->keep = span->total;
        return 1;
    }

    if (span->lead >= span->total)
    {
        /* All lead, or lead past the end: there is no music, and a lead that
         * runs past the stream is a corrupt tag rather than an empty track. */
        trim->clamped = (span->lead > span->total) ? 1u : 0u;
        return 1;
    }

    keep = (uint64_t)span->total - (uint64_t)span->lead;
    if ((uint64_t)span->tail > keep)
    {
        /* More padding than music: clamp to nothing and say the tag was wrong.
         * §11.14's rule for a damaged stream is the same shape — note it, keep
         * the queue moving. */
        trim->clamped = 1u;
        return 1;
    }

    trim->start = span->lead;
    trim->keep = (uint32_t)(keep - (uint64_t)span->tail);
    return 1;
}

uint32_t den_audio_trim_block(den_audio_trim *trim, uint32_t frames, uint32_t *first)
{
    uint64_t music_start;
    uint64_t music_end;
    uint64_t block_start;
    uint64_t block_end;
    uint64_t from;
    uint64_t to;
    uint32_t count = 0u;

    if ((trim == 0) || (frames == 0u))
    {
        return 0u;
    }

    music_start = (uint64_t)trim->start;
    music_end = (uint64_t)trim->start + (uint64_t)trim->keep;
    block_start = (uint64_t)trim->position;
    block_end = block_start + (uint64_t)frames;

    from = (block_start > music_start) ? block_start : music_start;
    to = (block_end < music_end) ? block_end : music_end;

    if (to > from)
    {
        count = (uint32_t)(to - from);
        if (first != 0)
        {
            *first = (uint32_t)(from - block_start);
        }
    }
    /* Nothing to emit leaves `first` alone, which is what makes a caller that
     * ignores the return value still safe: it copies zero frames from index 0. */

    trim->position = (uint32_t)block_end;
    return count;
}

uint32_t den_audio_trim_keep(const den_audio_trim *trim)
{
    return (trim == 0) ? 0u : trim->keep;
}

uint32_t den_audio_trim_position(const den_audio_trim *trim)
{
    return (trim == 0) ? 0u : trim->position;
}

int den_audio_trim_done(const den_audio_trim *trim)
{
    if (trim == 0)
    {
        return 1;
    }
    return ((uint64_t)trim->position
            >= (uint64_t)trim->start + (uint64_t)trim->keep) ? 1 : 0;
}
