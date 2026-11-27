/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_wav.c — the RIFF walk and the copy that is the whole decode.
 *
 * §11.3 gives WAV's decode arithmetic as "none — the samples are the file",
 * and this file takes that literally. The work is in the container: a chunk
 * walk that must skip what it does not understand by the size it was given,
 * honour the pad byte after an odd-sized chunk, and find `fmt ` and `data`
 * without ever guessing. The samples themselves are 16-bit little-endian
 * words, which are already the device's order (§11.6), so `stage()` is a
 * pair of byte loads per sample and `pull` is a copy. No sample is added,
 * multiplied, divided or rounded anywhere in this module.
 *
 * What is deliberately refused rather than guessed:
 *
 *   - WAVE_FORMAT_EXTENSIBLE even when its subformat GUID says PCM. Its
 *     valid-bits and channel-mask fields change what the bytes mean, and
 *     §11.3's scope is the plain case; the sync converts the rest (§7.7).
 *   - every other non-PCM tag, including IEEE float, A-law, mu-law and
 *     ADPCM, each with the tag checked before the depth so the reason is the
 *     format rather than a symptom of it.
 *   - a data chunk whose size is not a whole number of frames. In 16-bit
 *     PCM that is half a sample; decoding the whole frames and dropping the
 *     odd byte would be inventing a sample count (§11.8).
 *   - a file that ends inside anything it declared: a chunk header, a fmt
 *     body, a skipped chunk or the data itself. PCM has no sync word and no
 *     frame CRC, so there is no honest boundary at which to resume the way
 *     §11.14 resumes a damaged FLAC frame.
 *   - a rate outside 32000/44100/48000. §11.5 names those three as the ones
 *     the codec can clock, and §11.15 says the firmware has no rate converter.
 *
 * No divide, no float, no heap, no recursion (§11.4, §13.5, §13.6). The
 * frame arithmetic is a shift because the frame is 2 or 4 bytes; the chunk
 * walk is a loop with one state byte.
 */

#include "den_wav.h"

/* --- §12.2: the formats layer includes nothing but its own header. stdint.h
 * is the compiler's own freestanding header, on the build's include path. --- */

/* The feed state machine. */
#define DEN_WAV_S_RIFF 0u
#define DEN_WAV_S_CHUNK 1u
#define DEN_WAV_S_FMT 2u
#define DEN_WAV_S_SKIP 3u
#define DEN_WAV_S_DATA 4u
#define DEN_WAV_S_TRAIL 5u

/* The one format tag this module decodes, and the one it names separately. */
#define DEN_WAV_TAG_PCM 1u
#define DEN_WAV_TAG_EXTENSIBLE 0xfffeu

/* --- little-endian reads, for the container only ------------------------ */

static uint16_t den_wav_le16(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t den_wav_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int den_wav_id(const uint8_t *p, uint8_t a, uint8_t b, uint8_t c,
                      uint8_t d)
{
    return (p[0] == a) && (p[1] == b) && (p[2] == c) && (p[3] == d);
}

/* §11.5's three clocks: 44.1 and 48 are native, 32 runs the codec with the
 * 8 MHz master clock. There is no other divider in the design, so there is
 * no other rate this module will hand on. */
static int den_wav_rate_ok(uint32_t rate)
{
    return (rate == 48000u) || (rate == 44100u) || (rate == 32000u);
}

/* Read `frames` whole 16-bit little-endian frames into the staged block.
 * A mono frame is written to both slots, which is the same duplication
 * den_flac_pull and den_alac_pull perform, so the consumer never branches
 * on the channel count. */
static void den_wav_stage(den_wav *w, const uint8_t *p, uint32_t frames)
{
    uint32_t i;

    if (w->channels == 2u)
    {
        for (i = 0u; i < frames; i++)
        {
            w->pair[2u * i] = (int16_t)(uint16_t)((uint32_t)p[0] |
                                                  ((uint32_t)p[1] << 8));
            w->pair[(2u * i) + 1u] =
                (int16_t)(uint16_t)((uint32_t)p[2] |
                                    ((uint32_t)p[3] << 8));
            p += 4u;
        }
    }
    else
    {
        for (i = 0u; i < frames; i++)
        {
            int16_t sample = (int16_t)(uint16_t)((uint32_t)p[0] |
                                                 ((uint32_t)p[1] << 8));

            w->pair[2u * i] = sample;
            w->pair[(2u * i) + 1u] = sample;
            p += 2u;
        }
    }
}

/* --- the public seam ---------------------------------------------------- */

void den_wav_init(den_wav *w)
{
    uint32_t i;

    if (w == 0)
    {
        return;
    }
    w->sample_rate = 0u;
    w->total_samples = 0u;
    w->data_bytes = 0u;
    w->data_left = 0u;
    w->riff_size = 0u;
    w->chunks_skipped = 0u;
    w->skipped_bytes = 0u;
    w->block_frames = 0u;
    w->block_offset = 0u;
    w->channels = 0u;
    w->bps = 0u;
    w->frame_shift = 0u;
    w->state = (uint8_t)DEN_WAV_S_RIFF;
    w->finished = 0u;
    w->has_block = 0u;
    w->have_fmt = 0u;
    w->data_started = 0u;
    w->skip_left = 0u;
    w->fmt_size = 0u;
    for (i = 0u; i < (2u * DEN_WAV_MAX_BLOCK); i++)
    {
        w->pair[i] = 0;
    }
}

int32_t den_wav_feed(den_wav *w, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed)
{
    uint32_t pos = 0u;
    uint8_t empty = 0u;

#define DEN_WAV_LEAVE(status)   \
    do                          \
    {                           \
        *consumed = pos;        \
        return (status);        \
    } while (0)

    if (consumed == 0)
    {
        return DEN_WAV_BAD;
    }
    *consumed = 0u;
    if ((w == 0) || ((bytes == 0) && (len != 0u)))
    {
        return DEN_WAV_BAD;
    }
    if (bytes == 0)
    {
        /* an empty window is legal, but no later branch may carry a NULL
         * pointer into a read; nothing below reads with len == 0 */
        bytes = &empty;
    }

    for (;;)
    {
        if (w->state == DEN_WAV_S_RIFF)
        {
            if (len < DEN_WAV_HEADER)
            {
                if (w->finished == 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_MORE);
                }
                DEN_WAV_LEAVE((len == 0u) ? DEN_WAV_BAD
                                          : DEN_WAV_BAD_TRUNCATED);
            }
            if ((den_wav_id(bytes, 'R', 'I', 'F', 'F') == 0) ||
                (den_wav_id(bytes + 8, 'W', 'A', 'V', 'E') == 0))
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD);
            }
            w->riff_size = den_wav_le32(bytes + 4);
            pos += DEN_WAV_HEADER;
            w->state = (uint8_t)DEN_WAV_S_CHUNK;
            DEN_WAV_LEAVE(DEN_WAV_OK);
        }

        if (w->state == DEN_WAV_S_CHUNK)
        {
            uint32_t size;

            if (len < 8u)
            {
                if (w->finished == 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_MORE);
                }
                DEN_WAV_LEAVE((len == 0u) ? DEN_WAV_BAD_ORDER
                                          : DEN_WAV_BAD_TRUNCATED);
            }
            size = den_wav_le32(bytes + 4);

            if (den_wav_id(bytes, 'f', 'm', 't', ' ') != 0)
            {
                if ((size < DEN_WAV_FMT_MIN) || (size > DEN_WAV_FMT_MAX))
                {
                    DEN_WAV_LEAVE(DEN_WAV_BAD_LENGTH);
                }
                w->fmt_size = size;
                w->state = (uint8_t)DEN_WAV_S_FMT;
                pos += 8u;
                DEN_WAV_LEAVE(DEN_WAV_OK);
            }

            if (den_wav_id(bytes, 'd', 'a', 't', 'a') != 0)
            {
                uint32_t mask;

                if (w->have_fmt == 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_BAD_ORDER);
                }
                mask = (1u << w->frame_shift) - 1u;
                if ((size & mask) != 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_BAD_LENGTH);
                }
                w->data_bytes = size;
                w->data_left = size;
                w->total_samples = size >> w->frame_shift;
                w->data_started = 1u;
                w->state = (uint8_t)DEN_WAV_S_DATA;
                pos += 8u;
                DEN_WAV_LEAVE(DEN_WAV_OK);
            }

            /* LIST, bext, id3, or a chunk nobody has heard of: its size is
             * the whole contract, and the pad byte after an odd body is part
             * of the walk rather than part of the chunk. */
            w->chunks_skipped += 1u;
            w->skipped_bytes += (uint64_t)size;
            w->skip_left = (uint64_t)size + (uint64_t)(size & 1u);
            w->state = (uint8_t)DEN_WAV_S_SKIP;
            pos += 8u;
            DEN_WAV_LEAVE(DEN_WAV_OK);
        }

        if (w->state == DEN_WAV_S_FMT)
        {
            uint32_t tag;
            uint32_t channels;
            uint32_t bits;
            uint32_t rate;
            uint32_t align;

            if (len < w->fmt_size)
            {
                if (w->finished == 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_MORE);
                }
                DEN_WAV_LEAVE(DEN_WAV_BAD_TRUNCATED);
            }
            tag = (uint32_t)den_wav_le16(bytes);
            channels = (uint32_t)den_wav_le16(bytes + 2);
            rate = den_wav_le32(bytes + 4);
            align = (uint32_t)den_wav_le16(bytes + 12);
            bits = (uint32_t)den_wav_le16(bytes + 14);

            if (tag == DEN_WAV_TAG_EXTENSIBLE)
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD_EXTENSIBLE);
            }
            if (tag != DEN_WAV_TAG_PCM)
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD_FORMAT);
            }
            if ((channels == 0u) || (channels > 2u))
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD_CHANNELS);
            }
            if (bits != 16u)
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD_DEPTH);
            }
            if (den_wav_rate_ok(rate) == 0)
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD_RATE);
            }
            if (align != (channels * 2u))
            {
                DEN_WAV_LEAVE(DEN_WAV_BAD_LENGTH);
            }

            w->sample_rate = rate;
            w->channels = (uint16_t)channels;
            w->bps = 16u;
            w->frame_shift = (uint8_t)((channels == 2u) ? 2u : 1u);
            w->have_fmt = 1u;
            pos += w->fmt_size;
            w->skip_left = (uint64_t)(w->fmt_size & 1u);
            w->state = (w->skip_left != 0u) ? (uint8_t)DEN_WAV_S_SKIP
                                            : (uint8_t)DEN_WAV_S_CHUNK;
            DEN_WAV_LEAVE(DEN_WAV_OK);
        }

        if (w->state == DEN_WAV_S_SKIP)
        {
            uint32_t take;

            if (w->skip_left == 0u)
            {
                w->state = (uint8_t)DEN_WAV_S_CHUNK;
                continue;
            }
            if (len == 0u)
            {
                if (w->finished == 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_MORE);
                }
                DEN_WAV_LEAVE(DEN_WAV_BAD_TRUNCATED);
            }
            take = (len < w->skip_left) ? len : (uint32_t)w->skip_left;
            pos += take;
            w->skip_left -= (uint64_t)take;
            if (w->skip_left == 0u)
            {
                w->state = (uint8_t)DEN_WAV_S_CHUNK;
            }
            DEN_WAV_LEAVE(DEN_WAV_OK);
        }

        if (w->state == DEN_WAV_S_DATA)
        {
            uint32_t frames_in;
            uint32_t frames_left;
            uint32_t room;
            uint32_t take;
            uint32_t bytes_taken;

            if (w->data_left == 0u)
            {
                w->state = (uint8_t)DEN_WAV_S_TRAIL;
                continue;
            }
            if (w->block_frames != w->block_offset)
            {
                /* a block is staged and not drained; pull it before asking
                 * for another one */
                DEN_WAV_LEAVE(DEN_WAV_OK);
            }
            frames_in = len >> w->frame_shift;
            frames_left = w->data_left >> w->frame_shift;
            if (frames_in == 0u)
            {
                if (w->finished == 0u)
                {
                    DEN_WAV_LEAVE(DEN_WAV_MORE);
                }
                DEN_WAV_LEAVE(DEN_WAV_BAD_TRUNCATED);
            }
            room = DEN_WAV_MAX_BLOCK - w->block_frames;
            take = (frames_in < frames_left) ? frames_in : frames_left;
            if (take > room)
            {
                take = room;
            }
            bytes_taken = take << w->frame_shift;
            den_wav_stage(w, bytes, take);
            w->block_frames += take;
            w->data_left -= bytes_taken;
            w->has_block = 1u;
            pos += bytes_taken;
            if (w->data_left == 0u)
            {
                w->state = (uint8_t)DEN_WAV_S_TRAIL;
            }
            DEN_WAV_LEAVE(DEN_WAV_OK);
        }

        if (w->state == DEN_WAV_S_TRAIL)
        {
            if (len != 0u)
            {
                pos = len;
                DEN_WAV_LEAVE(DEN_WAV_OK);
            }
            if (w->finished != 0u)
            {
                DEN_WAV_LEAVE(DEN_WAV_DONE);
            }
            DEN_WAV_LEAVE(DEN_WAV_MORE);
        }

        DEN_WAV_LEAVE(DEN_WAV_BAD);
    }

#undef DEN_WAV_LEAVE
}

void den_wav_finish(den_wav *w)
{
    if (w == 0)
    {
        return;
    }
    w->finished = 1u;
}

int32_t den_wav_pull(den_wav *w, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs)
{
    uint32_t remaining;
    uint32_t n;
    uint32_t i;

    if (pairs != 0)
    {
        *pairs = 0u;
    }
    if ((w == 0) || (w->has_block == 0u) || (out == 0) || (max_pairs == 0u))
    {
        return 0;
    }

    remaining = w->block_frames - w->block_offset;
    n = (max_pairs < remaining) ? max_pairs : remaining;
    for (i = 0u; i < (2u * n); i++)
    {
        out[i] = w->pair[(2u * w->block_offset) + i];
    }
    w->block_offset += n;
    if (w->block_offset == w->block_frames)
    {
        w->block_frames = 0u;
        w->block_offset = 0u;
        w->has_block = 0u;
    }
    if (pairs != 0)
    {
        *pairs = n;
    }
    return 1;
}
