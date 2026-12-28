/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_aiff.c — the IFF walk, the 80-bit rate without a float, and a byteswap.
 *
 * §11.3 gives AIFF's decode arithmetic as "none": the samples are the file.
 * The work is in three places, and each has a trap worth naming.
 *
 * The IFF walk is RIFF's shape with big-endian sizes: FORM and a form type,
 * then chunks with a four-byte identifier and a four-byte size, and a pad
 * byte after an odd-sized body. COMM must come before SSND; a fed decoder
 * cannot seek back to a byte count it has already passed, and guessing would
 * be worse than the refusal. Unknown chunks are skipped by their size.
 *
 * The sample rate in COMM is the famous trap: ten bytes of IEEE 754 extended,
 * one sign bit, a fifteen-bit exponent and a sixty-four-bit mantissa with an
 * explicit integer bit. §11.4 has no floating point anywhere in an image, so
 * den_aiff_extended() evaluates
 *
 *     (-1)^sign * mantissa * 2^(exponent - 16383 - 63)
 *
 * with integer shifts only. It refuses a negative sign, exponent zero, the
 * infinity/NaN exponent, a fractional result (the bits shifted out are not
 * all zero), and anything above 2^32 - 1. Those are DEN_AIFF_BAD_EXTENDED,
 * not DEN_AIFF_BAD_RATE, because a malformed number and a well-formed 96 kHz
 * one are different facts and the sync should not have to guess which it saw.
 * The cursor then checks the three rates §11.5 names: 32,000, 44,100 and
 * 48,000 Hz. 44.1 and 48 are native; 32 runs the codec's master clock at
 * 8 MHz. There is no converter in the firmware (§11.15), so no other rate is
 * accepted and the sync has already converted the rest (§7.7).
 *
 * The samples are big-endian two's complement. A staged word is built as
 * ((hi << 8) | lo) and assigned through uint16_t to int16_t — a shift of the
 * two bytes into the device's memory order, not a conversion. That stage and
 * the pull beside it are den_pcm's, shared with den_wav.c word for word
 * because den_wav.h's little-endian copy was the identical function (§3.1.2);
 * what stays here is the walk and the rate parser. No sample is added,
 * multiplied, divided or rounded.
 *
 * What is deliberately refused rather than guessed:
 *
 *   - AIFC, with DEN_AIFF_BAD_FORM. Its COMM carries a compression type and
 *     a name; §11.3's list is AIFF, and the sync writes BEI16 AIFF.
 *   - an SSND whose payload disagrees with COMM's numSampleFrames, or whose
 *     block-size field is nonzero. Choosing one of two numbers, or decoding
 *     block-aligned data as plain PCM, would both be inventions.
 *   - a file that ends inside anything it declared: a header, a COMM body,
 *     the SSND offset, a skipped chunk or the SSND payload itself. PCM has
 *     no sync word and no CRC, so §11.14's damaged-frame skip has no frame
 *     to skip.
 *
 * No divide, no float, no heap, no recursion (§11.4, §13.5, §13.6). The
 * frame arithmetic is a shift because the frame is 2 or 4 bytes; the walk is
 * a loop with one state byte.
 */

#include "den_aiff.h"

/* --- §12.2: the formats layer includes nothing but its own header. stdint.h
 * is the compiler's own freestanding header, on the build's include path. --- */

/* The feed state machine. */
#define DEN_AIFF_S_FORM 0u
#define DEN_AIFF_S_CHUNK 1u
#define DEN_AIFF_S_COMM 2u
#define DEN_AIFF_S_SSND 3u
#define DEN_AIFF_S_OFFSET 4u
#define DEN_AIFF_S_SKIP 5u
#define DEN_AIFF_S_DATA 6u
#define DEN_AIFF_S_TRAIL 7u

/* The extended rate's bias, and the 63 bits between the exponent's unit and
 * the mantissa's integer bit: value = mantissa * 2^(exponent - 16383 - 63). */
#define DEN_AIFF_EXT_BIAS 16383u
#define DEN_AIFF_EXT_SHIFT (DEN_AIFF_EXT_BIAS + 63u)

/* --- big-endian reads, for the container only --------------------------- */

static uint16_t den_aiff_be16(const uint8_t *p)
{
    return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static uint32_t den_aiff_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int den_aiff_id(const uint8_t *p, uint8_t a, uint8_t b, uint8_t c,
                       uint8_t d)
{
    return (p[0] == a) && (p[1] == b) && (p[2] == c) && (p[3] == d);
}

/* §11.5's three clocks, the same list den_wav.c carries. */
static int den_aiff_rate_ok(uint32_t rate)
{
    return (rate == 48000u) || (rate == 44100u) || (rate == 32000u);
}

/* The 80-bit extended rate, with integer arithmetic only. Returns
 * DEN_AIFF_OK and writes *rate for a finite, positive, integral value that
 * fits in 32 bits; DEN_AIFF_BAD_EXTENDED for everything else. The accepted
 * rate list is the caller's job, so a well-formed 96 kHz number reaches
 * DEN_AIFF_BAD_RATE rather than being called malformed. */
static int32_t den_aiff_extended(const uint8_t *p, uint32_t *rate)
{
    uint32_t sign = (uint32_t)p[0] >> 7;
    uint32_t exponent = (((uint32_t)p[0] & 0x7fu) << 8) | (uint32_t)p[1];
    uint64_t mantissa = ((uint64_t)den_aiff_be32(p + 2) << 32) |
                        (uint64_t)den_aiff_be32(p + 6);
    uint64_t value;
    uint32_t shift;

    if ((sign != 0u) || (exponent == 0u) || (exponent == 0x7fffu) ||
        (mantissa == 0u))
    {
        return DEN_AIFF_BAD_EXTENDED;
    }

    if (exponent >= DEN_AIFF_EXT_SHIFT)
    {
        /* value = mantissa << shift; it must stay inside 32 bits */
        shift = exponent - DEN_AIFF_EXT_SHIFT;
        if (shift >= 32u)
        {
            return DEN_AIFF_BAD_EXTENDED;
        }
        if (mantissa > (0xffffffffull >> shift))
        {
            return DEN_AIFF_BAD_EXTENDED;
        }
        value = mantissa << shift;
    }
    else
    {
        /* value = mantissa >> shift; the bits shifted out must be zero or
         * the rate is fractional, which no clock can play and this module
         * will not round */
        shift = DEN_AIFF_EXT_SHIFT - exponent;
        if (shift >= 64u)
        {
            return DEN_AIFF_BAD_EXTENDED;
        }
        if ((mantissa & ((1ull << shift) - 1ull)) != 0ull)
        {
            return DEN_AIFF_BAD_EXTENDED;
        }
        value = mantissa >> shift;
    }

    if ((value == 0u) || (value > 0xffffffffull))
    {
        return DEN_AIFF_BAD_EXTENDED;
    }
    *rate = (uint32_t)value;
    return DEN_AIFF_OK;
}

/* --- the public seam ---------------------------------------------------- */

void den_aiff_init(den_aiff *a)
{
    if (a == 0)
    {
        return;
    }
    a->sample_rate = 0u;
    a->total_samples = 0u;
    a->data_bytes = 0u;
    a->data_left = 0u;
    a->form_size = 0u;
    a->chunks_skipped = 0u;
    a->skipped_bytes = 0u;
    den_pcm_init(&a->pcm);
    a->channels = 0u;
    a->bps = 0u;
    a->frame_shift = 0u;
    a->state = (uint8_t)DEN_AIFF_S_FORM;
    a->finished = 0u;
    a->has_frame = 0u;
    a->have_comm = 0u;
    a->data_started = 0u;
    a->skip_left = 0u;
    a->file_pos = 0u;
    a->data_offset = 0u;
    a->comm_size = 0u;
    a->ssnd_size = 0u;
}

int32_t den_aiff_feed(den_aiff *a, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed)
{
    uint32_t pos = 0u;
    uint8_t empty = 0u;

#define DEN_AIFF_LEAVE(status)           \
    do                                   \
    {                                    \
        *consumed = pos;                 \
        a->file_pos += (uint64_t)pos;    \
        return (status);                 \
    } while (0)

    if (consumed == 0)
    {
        return DEN_AIFF_BAD;
    }
    *consumed = 0u;
    if ((a == 0) || ((bytes == 0) && (len != 0u)))
    {
        return DEN_AIFF_BAD;
    }
    if (a->has_frame != 0u)
    {
        /* a block is staged and not drained: the caller's bug, not the stream's
         * (den_decode.h's DEN_DEC_STAGED) */
        return DEN_AIFF_STAGED;
    }
    if (bytes == 0)
    {
        /* an empty window is legal, but no later branch may carry a NULL
         * pointer into a read; nothing below reads with len == 0 */
        bytes = &empty;
    }

    for (;;)
    {
        if (a->state == DEN_AIFF_S_FORM)
        {
            if (len < DEN_AIFF_HEADER)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE((len == 0u) ? DEN_AIFF_BAD
                                           : DEN_AIFF_BAD_TRUNCATED);
            }
            if (den_aiff_id(bytes, 'F', 'O', 'R', 'M') == 0)
            {
                DEN_AIFF_LEAVE(DEN_AIFF_BAD);
            }
            if ((den_aiff_id(bytes + 8, 'A', 'I', 'F', 'F') == 0))
            {
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_FORM);
            }
            a->form_size = den_aiff_be32(bytes + 4);
            pos += DEN_AIFF_HEADER;
            a->state = (uint8_t)DEN_AIFF_S_CHUNK;
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_CHUNK)
        {
            uint32_t size;

            if (len < 8u)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE((len == 0u) ? DEN_AIFF_BAD_ORDER
                                           : DEN_AIFF_BAD_TRUNCATED);
            }
            size = den_aiff_be32(bytes + 4);

            if (den_aiff_id(bytes, 'C', 'O', 'M', 'M') != 0)
            {
                if ((size < DEN_AIFF_COMM_MIN) || (size > DEN_AIFF_COMM_MAX))
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_BAD_LENGTH);
                }
                a->comm_size = size;
                a->state = (uint8_t)DEN_AIFF_S_COMM;
                pos += 8u;
                DEN_AIFF_LEAVE(DEN_AIFF_OK);
            }

            if (den_aiff_id(bytes, 'S', 'S', 'N', 'D') != 0)
            {
                if (a->have_comm == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_BAD_ORDER);
                }
                if (size < 8u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_BAD_LENGTH);
                }
                a->ssnd_size = size;
                a->state = (uint8_t)DEN_AIFF_S_SSND;
                pos += 8u;
                DEN_AIFF_LEAVE(DEN_AIFF_OK);
            }

            /* NAME, AUTH, ANNO, APPL, COMT, or a chunk nobody has heard of:
             * its size is the whole contract, and the pad byte after an odd
             * body belongs to the walk rather than to the chunk. */
            a->chunks_skipped += 1u;
            a->skipped_bytes += (uint64_t)size;
            a->skip_left = (uint64_t)size + (uint64_t)(size & 1u);
            a->state = (uint8_t)DEN_AIFF_S_SKIP;
            pos += 8u;
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_COMM)
        {
            uint32_t channels;
            uint32_t frames;
            uint32_t bits;
            uint32_t rate;
            int32_t status;

            if (len < a->comm_size)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_TRUNCATED);
            }
            channels = (uint32_t)den_aiff_be16(bytes);
            frames = den_aiff_be32(bytes + 2);
            bits = (uint32_t)den_aiff_be16(bytes + 6);
            rate = 0u;

            if ((channels == 0u) || (channels > 2u))
            {
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_CHANNELS);
            }
            if (bits != 16u)
            {
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_DEPTH);
            }
            status = den_aiff_extended(bytes + 8, &rate);
            if (status != DEN_AIFF_OK)
            {
                DEN_AIFF_LEAVE(status);
            }
            if (den_aiff_rate_ok(rate) == 0)
            {
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_RATE);
            }

            a->sample_rate = rate;
            a->total_samples = frames;
            a->channels = (uint16_t)channels;
            a->bps = 16u;
            a->frame_shift = (uint8_t)((channels == 2u) ? 2u : 1u);
            a->have_comm = 1u;
            pos += a->comm_size;
            a->skip_left = (uint64_t)(a->comm_size & 1u);
            a->state = (a->skip_left != 0u) ? (uint8_t)DEN_AIFF_S_SKIP
                                            : (uint8_t)DEN_AIFF_S_CHUNK;
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_SSND)
        {
            uint32_t offset;
            uint32_t block;
            uint32_t data;
            uint64_t expected;

            if (len < 8u)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_TRUNCATED);
            }
            offset = den_aiff_be32(bytes);
            block = den_aiff_be32(bytes + 4);
            if (block != 0u)
            {
                /* block-aligned sound data is not plain interleaved PCM */
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_LENGTH);
            }
            if (offset > (a->ssnd_size - 8u))
            {
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_LENGTH);
            }
            data = a->ssnd_size - 8u - offset;
            expected = (uint64_t)a->total_samples << a->frame_shift;
            if ((uint64_t)data != expected)
            {
                /* COMM's frame count and SSND's payload are the two exact
                 * sample counts this format offers; if they disagree there
                 * is no honest one to believe */
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_LENGTH);
            }
            a->data_bytes = data;
            a->data_left = data;
            a->data_started = 1u;
            a->skip_left = (uint64_t)offset;
            a->state = (offset != 0u) ? (uint8_t)DEN_AIFF_S_OFFSET
                                      : (uint8_t)DEN_AIFF_S_DATA;
            pos += 8u;
            if (offset == 0u)
            {
                a->data_offset = a->file_pos + (uint64_t)pos;
            }
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_OFFSET)
        {
            uint32_t take;

            if (a->skip_left == 0u)
            {
                a->data_offset = a->file_pos + (uint64_t)pos;
                a->state = (uint8_t)DEN_AIFF_S_DATA;
                continue;
            }
            if (len == 0u)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_TRUNCATED);
            }
            take = (len < a->skip_left) ? len : (uint32_t)a->skip_left;
            pos += take;
            a->skip_left -= (uint64_t)take;
            if (a->skip_left == 0u)
            {
                a->data_offset = a->file_pos + (uint64_t)pos;
                a->state = (uint8_t)DEN_AIFF_S_DATA;
            }
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_SKIP)
        {
            uint32_t take;

            if (a->skip_left == 0u)
            {
                a->state = (uint8_t)DEN_AIFF_S_CHUNK;
                continue;
            }
            if (len == 0u)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_TRUNCATED);
            }
            take = (len < a->skip_left) ? len : (uint32_t)a->skip_left;
            pos += take;
            a->skip_left -= (uint64_t)take;
            if (a->skip_left == 0u)
            {
                a->state = (uint8_t)DEN_AIFF_S_CHUNK;
            }
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_DATA)
        {
            uint32_t frames_in;
            uint32_t frames_left;
            uint32_t room;
            uint32_t take;
            uint32_t bytes_taken;

            if (a->data_left == 0u)
            {
                a->state = (uint8_t)DEN_AIFF_S_TRAIL;
                continue;
            }
            frames_in = len >> a->frame_shift;
            frames_left = a->data_left >> a->frame_shift;
            if (frames_in == 0u)
            {
                if (a->finished == 0u)
                {
                    DEN_AIFF_LEAVE(DEN_AIFF_MORE);
                }
                DEN_AIFF_LEAVE(DEN_AIFF_BAD_TRUNCATED);
            }
            room = den_pcm_room(&a->pcm);
            take = (frames_in < frames_left) ? frames_in : frames_left;
            if (take > room)
            {
                take = room;
            }
            bytes_taken = take << a->frame_shift;
            den_pcm_stage_be(&a->pcm, bytes, take, (uint32_t)a->channels);
            a->data_left -= bytes_taken;
            a->has_frame = 1u;
            pos += bytes_taken;
            if (a->data_left == 0u)
            {
                a->state = (uint8_t)DEN_AIFF_S_TRAIL;
            }
            DEN_AIFF_LEAVE(DEN_AIFF_OK);
        }

        if (a->state == DEN_AIFF_S_TRAIL)
        {
            if (len != 0u)
            {
                pos = len;
                DEN_AIFF_LEAVE(DEN_AIFF_OK);
            }
            if (a->finished != 0u)
            {
                DEN_AIFF_LEAVE(DEN_AIFF_DONE);
            }
            DEN_AIFF_LEAVE(DEN_AIFF_MORE);
        }

        DEN_AIFF_LEAVE(DEN_AIFF_BAD);
    }

#undef DEN_AIFF_LEAVE
}

void den_aiff_finish(den_aiff *a)
{
    if (a == 0)
    {
        return;
    }
    a->finished = 1u;
}

int32_t den_aiff_pull(den_aiff *a, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs)
{
    if (pairs != 0)
    {
        *pairs = 0u;
    }
    if ((a == 0) || (a->has_frame == 0u))
    {
        return 0;
    }
    /* den_pcm writes the pairs and keeps the place; `has_frame` is this
     * decoder's and is cleared when the block is drained. */
    if (den_pcm_pull(&a->pcm, out, max_pairs, pairs) == 0)
    {
        return 0;
    }
    if (den_pcm_waiting(&a->pcm) == 0u)
    {
        a->has_frame = 0u;
    }
    return 1;
}

int32_t den_aiff_seek(den_aiff *a, uint32_t target_sample,
                      uint64_t *out_file_offset)
{
    uint64_t byte_off;

    /* data_started names an accepted SSND header, but with a nonzero
     * offset the sample bytes do not begin until the offset skip
     * finishes, and data_offset is only assigned there. Seeking mid-skip
     * would hand back offset zero plus the sample offset — the header
     * region — and force the walk into S_DATA on bytes that are not PCM. */
    if ((a == 0) || (out_file_offset == 0) || (a->data_started == 0u) ||
        (a->state == (uint8_t)DEN_AIFF_S_OFFSET))
    {
        return DEN_AIFF_BAD;
    }
    if (target_sample > a->total_samples)
    {
        target_sample = a->total_samples;
    }
    byte_off = (uint64_t)target_sample << a->frame_shift;
    *out_file_offset = a->data_offset + byte_off;
    a->file_pos = *out_file_offset;
    a->data_left = a->data_bytes - (uint32_t)byte_off;
    a->state = (a->data_left > 0u) ? (uint8_t)DEN_AIFF_S_DATA
                                   : (uint8_t)DEN_AIFF_S_TRAIL;
    a->has_frame = 0u;
    a->finished = 0u;
    den_pcm_init(&a->pcm);
    return DEN_AIFF_OK;
}
