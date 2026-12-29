/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_flac.c — FLAC, ported from Rockbox's fixed-point decoder.
 *
 * Provenance (§12.5: the decoders are the one place Rockbox's code is
 * carried; this file records exactly what was carried and what was not):
 *
 *   Rockbox master be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf, whose head of
 *   lib/rbcodec/codecs/libffmpegFLAC is 7b7a2dde98cbf17a3bdd24a75e137d20efd3aef6
 *   ("libffmpegFLAC: harden the frame decoder against corruption").
 *
 *   decoder.c          the tables, the frame and subframe decode, the Rice
 *                      reader's chunked bounds checks, the unsigned arithmetic
 *                      on garbage, and the 32/64-bit LPC paths. Ported with
 *                      the arithmetic kept as written, casts added for §13.8.
 *   golomb.h           get_ur_golomb_jpegls / get_sr_golomb_flac, unchanged
 *                      in behaviour.
 *   ffmpeg_get_bits.h  the ALT_BITSTREAM_READER (big-endian), as static
 *                      functions rather than macros, same semantics.
 *   flac.c             (the codec entry) the STREAMINFO fields and the
 *                      frame sync scan.
 *
 * Deviations, each of which is a decision this repository made rather than
 * a thing Rockbox did:
 *
 *   - No assembly. §13.4's list is closed (arm.S is not on it), and the
 *     repo's own gate refuses a .S file here, so the C paths are what ships.
 *     The analyze-remodulate pass went with them: it exists to A/B
 *     Rockbox's 32-bit assembly kernel against the 64-bit C one, and with
 *     no assembly there is nothing to A/B. The 64-bit filter
 *     (flac_lpc_32_c upstream) is the reference and is what runs.
 *   - No downmix. Rockbox folds 3-7 channels to stereo; this decoder
 *     refuses them (see the header's scope: the sync converts, §7.7).
 *   - No seek, no elapsed-time arithmetic, no bitrate: those live in the
 *     model layer, and none of them is arithmetic this module owns.
 *   - The frame footer's CRC-16 stays unchecked, as upstream leaves it.
 *   - The feed state machine (magic, metadata, frames, resync) is new,
 *     because §11.13 wants a decoder that is fed in slices rather than a
 *     codec that owns a file handle. Rockbox's codec entry did that work
 *     against its own buffer API; the seam, not the arithmetic, is ours.
 *
 * Constraints this port inherits from the design and answers in code:
 * integer samples throughout (§11.4: there is no float and no divide — the
 * build refuses the object if a helper for either appears), no recursion
 * (§13.5), no heap (§13.6: the caller owns the whole struct), fixed-width
 * types at the boundary (§13.7).
 */

#include "den_flac.h"

/* --- §12.2: the formats layer includes nothing but its own header. stdint.h
 * is the compiler's own freestanding header, on the build's include path. --- */

/* The depth upstream hands its DSP: 29 bits, one of them sign. Samples leave
 * this module at 16 bits, so the shift down is 13 and it is exact, because
 * the shift up lost nothing. */
#define DEN_FLAC_OUT_DEPTH 29
#define DEN_FLAC_SHIFT_DOWN (DEN_FLAC_OUT_DEPTH - 16)

/* How far a resync scans before the stream is called unplayable, from
 * upstream's MAX_RESYNC_BYTES. */
#define DEN_FLAC_MAX_RESYNC (1024u * 1024u)

/* Channel assignments a frame header may declare. */
#define DEN_FLAC_CH_INDEPENDENT 0
#define DEN_FLAC_CH_LEFT_SIDE 1
#define DEN_FLAC_CH_RIGHT_SIDE 2
#define DEN_FLAC_CH_MID_SIDE 3

/* The feed state machine. */
#define DEN_FLAC_S_MAGIC 0u
#define DEN_FLAC_S_META_HEADER 1u
#define DEN_FLAC_S_STREAMINFO 2u
#define DEN_FLAC_S_META_SKIP 3u
#define DEN_FLAC_S_FRAME 4u

typedef struct
{
    const uint8_t *buf; /* the padded frame copy, never the caller's window */
    int32_t index;      /* bit position; every read is checked against the end */
    int32_t size_in_bits;
    int32_t error;      /* sticky: a read beyond the copied frame refuses it */
} den_bits;

/* --- the bit reader: ffmpeg_get_bits.h, ALT_BITSTREAM_READER, big endian ---
 * The cache is recomputed from `index` on every read, exactly as the upstream
 * macros do; there is no cache in the struct to keep consistent. A 32-bit
 * cache load may touch the zero padding after the last valid byte, but no
 * read may advance past size_in_bits. The sticky error makes truncation a
 * refused frame instead of samples invented from that padding. */

static inline uint32_t den_rb32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline int32_t den_bits_left(const den_bits *gb)
{
    return gb->size_in_bits - gb->index;
}

static int32_t den_bits_require(den_bits *gb, int32_t n)
{
    if (gb->error != 0)
    {
        return 0;
    }
    if ((n < 0) || (n > 32) || (gb->index < 0) ||
        (n > den_bits_left(gb)))
    {
        gb->error = 1;
        return 0;
    }
    return 1;
}

static inline uint32_t den_bits_cache(const den_bits *gb)
{
    if ((gb->error != 0) || (gb->index < 0) ||
        (gb->index >= gb->size_in_bits))
    {
        return 0u;
    }
    return den_rb32(gb->buf + ((uint32_t)gb->index >> 3)) <<
           ((uint32_t)gb->index & 7u);
}

static uint32_t den_get_bits(den_bits *gb, int32_t n)
{
    uint32_t value;

    if (n == 0)
    {
        return 0u;
    }
    if (!den_bits_require(gb, n))
    {
        return 0u;
    }
    value = den_bits_cache(gb) >> (32 - n);
    gb->index += n;
    return value;
}

static int32_t den_get_sbits(den_bits *gb, int32_t n)
{
    int32_t value;

    if (n == 0)
    {
        return 0;
    }
    if (!den_bits_require(gb, n))
    {
        return 0;
    }
    value = (int32_t)den_bits_cache(gb) >> (32 - n);
    gb->index += n;
    return value;
}

static uint32_t den_get_bits1(den_bits *gb)
{
    uint32_t byte;
    uint32_t bit;

    if (!den_bits_require(gb, 1))
    {
        return 0u;
    }
    byte = (uint32_t)gb->buf[(uint32_t)gb->index >> 3];
    bit = ((byte << ((uint32_t)gb->index & 7u)) & 0x80u) >> 7;
    gb->index += 1;
    return bit;
}

static void den_skip_bits(den_bits *gb, int32_t n)
{
    if ((n == 0) || !den_bits_require(gb, n))
    {
        return;
    }
    gb->index += n;
}

static void den_align_bits(den_bits *gb)
{
    int32_t aligned;

    if (gb->error != 0)
    {
        return;
    }
    aligned = (gb->index + 7) & ~7;
    if (aligned > gb->size_in_bits)
    {
        gb->error = 1;
        return;
    }
    gb->index = aligned;
}

static uint32_t den_get_bits_long(den_bits *gb, int32_t n)
{
    uint32_t high;
    uint32_t low;

    if (n <= 25)
    {
        return den_get_bits(gb, n);
    }
    high = den_get_bits(gb, 16);
    low = den_get_bits(gb, n - 16);
    return (gb->error != 0) ? 0u : ((high << (n - 16)) | low);
}

/* get_sbits_long, for an escaped partition's width of up to 31 bits. */
static int32_t den_get_sbits_long(den_bits *gb, int32_t n)
{
    uint32_t value;

    if ((n <= 0) || (n > 31))
    {
        gb->error = 1;
        return 0;
    }
    value = den_get_bits_long(gb, n);
    if (gb->error != 0)
    {
        return 0;
    }
    /* Sign-extend in 64-bit arithmetic. Shifting a signed 32-bit value into
     * its sign bit is undefined in C, including for an escaped Rice value
     * whose unsigned representation has the high bit set. */
    if ((value & ((uint32_t)1u << (n - 1))) != 0u)
    {
        return (int32_t)((int64_t)value - ((int64_t)1 << n));
    }
    return (int32_t)value;
}

/* av_log2, as a count of leading zeros. Rockbox and FFmpeg build it from a
 * table; this core has CLZ (ARMv5TE) and the compiler uses it. Zero, which
 * upstream's table answers with -1, keeps that answer here. */
static int32_t den_flac_log2(uint32_t value)
{
    if (value == 0u)
    {
        return -1;
    }
    return 31 - __builtin_clz(value);
}

/* --- golomb.h: the Rice codes FLAC residuals are written in ------------- */

static int32_t den_get_ur_golomb_jpegls(den_bits *gb, int32_t k, int32_t limit,
                                        int32_t esc_len)
{
    uint32_t buf;
    int32_t log;
    int32_t i;

    if (gb->error != 0)
    {
        return -1;
    }
    buf = den_bits_cache(gb);
    log = den_flac_log2(buf);

    if (((log - k) >= 7) && ((32 - log) < limit))
    {
        int32_t used = 32 + k - log;

        if (!den_bits_require(gb, used))
        {
            return -1;
        }
        buf >>= (log - k);
        buf += (30u - (uint32_t)log) << (uint32_t)k;
        gb->index += used;
        return (int32_t)buf;
    }

    i = 0;
    while (((i + 25) <= limit) && ((den_bits_cache(gb) >> 7) == 0u))
    {
        if (!den_bits_require(gb, 25))
        {
            return -1;
        }
        gb->index += 25;
        i += 25;
    }
    while (i < limit)
    {
        uint32_t bit = den_get_bits1(gb);

        if (gb->error != 0)
        {
            return -1;
        }
        if (bit != 0u)
        {
            break;
        }
        i += 1;
    }
    /* the stop bit is consumed, as upstream's LAST_SKIP_BITS(1) does */
    if (i < (limit - 1))
    {
        if (k > 0)
        {
            if (k > 24)
            {
                buf = den_get_bits(gb, 16) << (k - 16);
                buf |= den_get_bits(gb, k - 16);
            }
            else
            {
                buf = den_get_bits(gb, k);
            }
        }
        else
        {
            buf = 0u;
        }
        buf += (uint32_t)i << (uint32_t)k;
    }
    else if ((i == (limit - 1)) && (esc_len != 0))
    {
        buf = den_get_bits(gb, esc_len) + 1u;
    }
    else
    {
        buf = 0xffffffffu;
    }
    return (gb->error != 0) ? -1 : (int32_t)buf;
}

/* The folded value can use all 32 bits, so unfold it as unsigned. */
static int32_t den_get_sr_golomb_flac(den_bits *gb, int32_t k, int32_t limit,
                                      int32_t esc_len)
{
    uint32_t v = (uint32_t)den_get_ur_golomb_jpegls(gb, k, limit, esc_len);

    return (int32_t)((v >> 1) ^ (0u - (v & 1u)));
}

/* --- decoder.c: the tables ---------------------------------------------- */

static const int32_t den_flac_sample_rates[16] = {
    0, 88200, 176400, 192000,
    8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000,
    0, 0, 0, 0
};

static const int32_t den_flac_sample_sizes[8] = {
    0, 8, 12, 0, 16, 20, 24, 0
};

static const int32_t den_flac_blocksizes[16] = {
    0, 192, 576 << 0, 576 << 1, 576 << 2, 576 << 3, 0, 0,
    256 << 0, 256 << 1, 256 << 2, 256 << 3, 256 << 4, 256 << 5, 256 << 6,
    256 << 7
};

/* CRC-8 of a frame header, poly x^8 + x^2 + x + 1, as a table read. */
static const uint8_t den_flac_crc8_table[256] = {
    0x00, 0x07, 0x0e, 0x09, 0x1c, 0x1b, 0x12, 0x15,
    0x38, 0x3f, 0x36, 0x31, 0x24, 0x23, 0x2a, 0x2d,
    0x70, 0x77, 0x7e, 0x79, 0x6c, 0x6b, 0x62, 0x65,
    0x48, 0x4f, 0x46, 0x41, 0x54, 0x53, 0x5a, 0x5d,
    0xe0, 0xe7, 0xee, 0xe9, 0xfc, 0xfb, 0xf2, 0xf5,
    0xd8, 0xdf, 0xd6, 0xd1, 0xc4, 0xc3, 0xca, 0xcd,
    0x90, 0x97, 0x9e, 0x99, 0x8c, 0x8b, 0x82, 0x85,
    0xa8, 0xaf, 0xa6, 0xa1, 0xb4, 0xb3, 0xba, 0xbd,
    0xc7, 0xc0, 0xc9, 0xce, 0xdb, 0xdc, 0xd5, 0xd2,
    0xff, 0xf8, 0xf1, 0xf6, 0xe3, 0xe4, 0xed, 0xea,
    0xb7, 0xb0, 0xb9, 0xbe, 0xab, 0xac, 0xa5, 0xa2,
    0x8f, 0x88, 0x81, 0x86, 0x93, 0x94, 0x9d, 0x9a,
    0x27, 0x20, 0x29, 0x2e, 0x3b, 0x3c, 0x35, 0x32,
    0x1f, 0x18, 0x11, 0x16, 0x03, 0x04, 0x0d, 0x0a,
    0x57, 0x50, 0x59, 0x5e, 0x4b, 0x4c, 0x45, 0x42,
    0x6f, 0x68, 0x61, 0x66, 0x73, 0x74, 0x7d, 0x7a,
    0x89, 0x8e, 0x87, 0x80, 0x95, 0x92, 0x9b, 0x9c,
    0xb1, 0xb6, 0xbf, 0xb8, 0xad, 0xaa, 0xa3, 0xa4,
    0xf9, 0xfe, 0xf7, 0xf0, 0xe5, 0xe2, 0xeb, 0xec,
    0xc1, 0xc6, 0xcf, 0xc8, 0xdd, 0xda, 0xd3, 0xd4,
    0x69, 0x6e, 0x67, 0x60, 0x75, 0x72, 0x7b, 0x7c,
    0x51, 0x56, 0x5f, 0x58, 0x4d, 0x4a, 0x43, 0x44,
    0x19, 0x1e, 0x17, 0x10, 0x05, 0x02, 0x0b, 0x0c,
    0x21, 0x26, 0x2f, 0x28, 0x3d, 0x3a, 0x33, 0x34,
    0x4e, 0x49, 0x40, 0x47, 0x52, 0x55, 0x5c, 0x5b,
    0x76, 0x71, 0x78, 0x7f, 0x6a, 0x6d, 0x64, 0x63,
    0x3e, 0x39, 0x30, 0x37, 0x22, 0x25, 0x2c, 0x2b,
    0x06, 0x01, 0x08, 0x0f, 0x1a, 0x1d, 0x14, 0x13,
    0xae, 0xa9, 0xa0, 0xa7, 0xb2, 0xb5, 0xbc, 0xbb,
    0x96, 0x91, 0x98, 0x9f, 0x8a, 0x8d, 0x84, 0x83,
    0xde, 0xd9, 0xd0, 0xd7, 0xc2, 0xc5, 0xcc, 0xcb,
    0xe6, 0xe1, 0xe8, 0xef, 0xfa, 0xfd, 0xf4, 0xf3
};

static int32_t den_flac_crc8(const uint8_t *buf, uint32_t count)
{
    uint32_t crc = 0u;
    uint32_t i;

    for (i = 0u; i < count; i++)
    {
        crc = (uint32_t)den_flac_crc8_table[crc ^ buf[i]];
    }
    return (int32_t)crc;
}

/* The number of a frame's first sample, or of the frame itself: UTF-8
 * coded, up to seven bytes. Invalid lead or continuation bytes are
 * refused, as the hardening commit made them. */
static int64_t den_flac_get_utf8(den_bits *gb)
{
    uint64_t val;
    int32_t ones = 0;
    int32_t bytes;

    while (den_get_bits1(gb) != 0u)
    {
        ones += 1;
        if ((gb->error != 0) || (ones > 7))
        {
            return -1;
        }
    }
    if (gb->error != 0)
    {
        return -1;
    }

    if (ones == 0)
    {
        bytes = 0;
    }
    else if (ones == 1)
    {
        return -1;
    }
    else
    {
        bytes = ones - 1;
    }

    val = (ones < 7) ? (uint64_t)den_get_bits(gb, 7 - ones) : 0u;
    while (bytes > 0)
    {
        uint32_t tmp = den_get_bits(gb, 8);

        bytes -= 1;
        if ((tmp >> 6) != 2u)
        {
            return -2;
        }
        val = (val << 6) | (uint64_t)(tmp & 0x3fu);
    }
    return (gb->error != 0) ? -1 : (int64_t)val;
}

/* --- decoder.c: one frame's decode, over the padded frame copy ---------- */

/* The frame scope. Rockbox carries these in FLACContext; here they are the
 * state of one decode, which is atomic, and the public struct keeps only
 * what survives between calls. */
typedef struct
{
    den_bits gb;
    int32_t *decoded[2];
    int32_t bps;
    int32_t channels;
    int32_t ch_mode;
    uint32_t blocksize;
    uint64_t samplenumber;
    uint32_t min_blocksize;
    uint32_t max_blocksize;
    int32_t sample_rate; /* parsed and consumed; then ignored, because the
                          * stream's rate, from STREAMINFO, is what the
                          * caller is told, and a frame that disagrees with
                          * its stream is a broken file upstream plays
                          * wrongly too. */
} den_flac_frame;

/* Rice codes decoded between checks for the end of the data. A code is at
 * most 56 bits, so a corrupt frame is caught within about 1 KiB of its end. */
#define DEN_FLAC_RICE_CHUNK 128

/* Escaped partitions are rare. A width of 0 means all residuals are zero,
 * and a width can reach 31, beyond the 25 bits one get_sbits can read. */
static int32_t *den_flac_decode_escaped(den_bits *gb, int32_t *decoded,
                                        uint32_t count, int32_t width)
{
    while (count > 0u)
    {
        count -= 1u;
        *decoded = (width != 0) ? den_get_sbits_long(gb, width) : 0;
        decoded += 1;
    }
    return decoded;
}

static int32_t den_flac_decode_residuals(den_flac_frame *s, int32_t *decoded,
                                         int32_t pred_order)
{
    den_bits gb = s->gb;
    int32_t tmp;
    int32_t partition;
    int32_t method_type;
    int32_t rice_order;
    int32_t rice_bits;
    int32_t rice_esc;
    uint32_t samples;
    uint32_t i;

    method_type = (int32_t)den_get_bits(&gb, 2);
    rice_order = (int32_t)den_get_bits(&gb, 4);
    if (gb.error != 0)
    {
        return -3;
    }

    samples = s->blocksize >> (uint32_t)rice_order;
    rice_bits = 4 + method_type;
    /* RFC 9639 §9.2.7: the all-ones parameter is the escape code. */
    rice_esc = (1 << rice_bits) - 1;

    decoded += pred_order;
    i = (uint32_t)pred_order;

    if ((method_type > 1) ||
        ((samples << (uint32_t)rice_order) != s->blocksize) ||
        ((uint32_t)pred_order > samples))
    {
        return -3;
    }

    for (partition = 0; partition < (1 << rice_order); partition++)
    {
        tmp = (int32_t)den_get_bits(&gb, rice_bits);
        if (gb.error != 0)
        {
            return -3;
        }
        if (tmp == rice_esc)
        {
            tmp = (int32_t)den_get_bits(&gb, 5);
            if ((gb.error != 0) || (den_bits_left(&gb) < 0) ||
                (((int64_t)(samples - i) * (int64_t)tmp) >
                 (int64_t)den_bits_left(&gb)))
            {
                return -3;
            }
            decoded = den_flac_decode_escaped(&gb, decoded, samples - i, tmp);
            if (gb.error != 0)
            {
                return -3;
            }
        }
        else
        {
            uint32_t lim = (tmp != 0) ? ((0xffffffffu >> (uint32_t)tmp) + 2u)
                                      : 0x7fffffffu;
            int32_t real_limit = (lim > 0x7fffffffu) ? 0x7fffffff : (int32_t)lim;

            while (i < samples)
            {
                uint32_t end = ((samples - i) > (uint32_t)DEN_FLAC_RICE_CHUNK)
                                   ? (i + (uint32_t)DEN_FLAC_RICE_CHUNK)
                                   : samples;

                /* a corrupt partition can run past the end of the data, so
                 * check every DEN_FLAC_RICE_CHUNK codes that it has not */
                if ((gb.error != 0) || (den_bits_left(&gb) < 0))
                {
                    return -3;
                }
                while (i < end)
                {
                    int32_t v = den_get_sr_golomb_flac(&gb, tmp, real_limit, 0);

                    if ((gb.error != 0) || ((uint32_t)v == 0x80000000u))
                    {
                        return -3;
                    }
                    *decoded = v;
                    decoded += 1;
                    i += 1u;
                }
            }
        }
        i = 0u;
    }

    /* only a frame that decoded whole advances the shared reader, which is
     * upstream's local-copy discipline: a refused frame leaves no trace. */
    if (gb.error != 0)
    {
        return -3;
    }
    s->gb = gb;
    return 0;
}

static int32_t den_flac_decode_subframe_fixed(den_flac_frame *s, int32_t *decoded,
                                              int32_t pred_order, int32_t bps)
{
    const uint32_t blocksize = s->blocksize;
    uint32_t a;
    uint32_t b = 0u;
    uint32_t c = 0u;
    uint32_t d = 0u;
    uint32_t i;

    /* warm up samples */
    for (i = 0u; i < (uint32_t)pred_order; i++)
    {
        decoded[i] = den_get_sbits(&s->gb, bps);
    }
    if (s->gb.error != 0)
    {
        return -4;
    }

    if (den_flac_decode_residuals(s, decoded, pred_order) < 0)
    {
        return -4;
    }

    /* The differences run in unsigned, as the hardening commit made them: a
     * corrupt stream wraps — which -fwrapv and unsigned arithmetic define —
     * instead of overflowing a signed integer. A valid stream never comes
     * near the wrap. */
    switch (pred_order)
    {
        case 0:
            break;
        case 1:
            a = (uint32_t)decoded[pred_order - 1];
            for (i = (uint32_t)pred_order; i < blocksize; i++)
            {
                a += (uint32_t)decoded[i];
                decoded[i] = (int32_t)a;
            }
            break;
        case 2:
            a = (uint32_t)decoded[pred_order - 1];
            b = a - (uint32_t)decoded[pred_order - 2];
            for (i = (uint32_t)pred_order; i < blocksize; i++)
            {
                b += (uint32_t)decoded[i];
                a += b;
                decoded[i] = (int32_t)a;
            }
            break;
        case 3:
            a = (uint32_t)decoded[pred_order - 1];
            b = a - (uint32_t)decoded[pred_order - 2];
            c = b - (uint32_t)decoded[pred_order - 2] +
                (uint32_t)decoded[pred_order - 3];
            for (i = (uint32_t)pred_order; i < blocksize; i++)
            {
                c += (uint32_t)decoded[i];
                b += c;
                a += b;
                decoded[i] = (int32_t)a;
            }
            break;
        case 4:
            a = (uint32_t)decoded[pred_order - 1];
            b = a - (uint32_t)decoded[pred_order - 2];
            c = b - (uint32_t)decoded[pred_order - 2] +
                (uint32_t)decoded[pred_order - 3];
            d = c - (uint32_t)decoded[pred_order - 2] +
                2u * (uint32_t)decoded[pred_order - 3] -
                (uint32_t)decoded[pred_order - 4];
            for (i = (uint32_t)pred_order; i < blocksize; i++)
            {
                d += (uint32_t)decoded[i];
                c += d;
                b += c;
                a += b;
                decoded[i] = (int32_t)a;
            }
            break;
        default:
            return -5;
    }

    return 0;
}

/* The wide LPC filter: 64-bit accumulation, the reference the assembly
 * kernels in Rockbox are held against. The sum stays far inside 64 bits on
 * any stream, valid or not; the final add to the sample wraps in unsigned,
 * the same two's-complement wrap -fwrapv gave the signed original. */
static void den_flac_lpc_32(int32_t *decoded, const int32_t *coeffs,
                            int32_t pred_order, int32_t qlevel, int32_t len)
{
    int32_t i;
    int32_t j;

    /* NOTE coeffs[] is in reverse order compared to libFLAC, which is the
     * upstream convention and is kept. */
    for (i = pred_order; i < len; i++, decoded++)
    {
        int64_t sum = 0;

        for (j = 0; j < pred_order; j++)
        {
            sum += (int64_t)coeffs[pred_order - j - 1] * decoded[j];
        }
        decoded[j] = (int32_t)((uint32_t)decoded[j] +
                               (uint32_t)(int32_t)(sum >> qlevel));
    }
}

static int32_t den_flac_decode_subframe_lpc(den_flac_frame *s, int32_t *decoded,
                                            int32_t pred_order, int32_t bps)
{
    /* FLAC's highest LPC order is 32, so the coefficients are a fixed array
     * where upstream had a VLA: §13.6 refuses a stack sized by the data. */
    int32_t coeffs[32];
    int32_t coeff_prec;
    int32_t qlevel;
    int32_t i;
    int32_t j;

    /* warm up samples */
    for (i = 0; i < pred_order; i++)
    {
        decoded[i] = den_get_sbits(&s->gb, bps);
    }
    if (s->gb.error != 0)
    {
        return -6;
    }

    coeff_prec = (int32_t)den_get_bits(&s->gb, 4) + 1;
    if ((s->gb.error != 0) || (coeff_prec == 16))
    {
        return -6;
    }
    qlevel = den_get_sbits(&s->gb, 5);
    if ((s->gb.error != 0) || (qlevel < 0))
    {
        return -7;
    }

    for (j = 0; j < pred_order; j++)
    {
        coeffs[j] = den_get_sbits(&s->gb, coeff_prec);
    }
    if (s->gb.error != 0)
    {
        return -6;
    }

    if (den_flac_decode_residuals(s, decoded, pred_order) < 0)
    {
        return -8;
    }

    /* bps is this subframe's width, one more than the stream's on a side
     * channel, and it is what decides whether the sum fits in 32 bits. */
    if ((bps + coeff_prec + den_flac_log2((uint32_t)pred_order)) <= 32)
    {
        /* The accumulator wraps in unsigned, which is the two's-complement
         * wrap -fwrapv gave the signed original, now written so C99 defines
         * it without the flag (the fuzz build does not use -fwrapv). The
         * final shift must still be arithmetic on the signed interpretation,
         * or a negative sum truncates the wrong way and the predictor runs
         * away. Found by the corpus, at the first frame whose sum went
         * negative. */
        uint32_t sum;

        for (i = pred_order; i < (int32_t)s->blocksize; i++)
        {
            sum = 0u;
            for (j = 0; j < pred_order; j++)
            {
                sum += (uint32_t)coeffs[j] *
                       (uint32_t)decoded[i - j - 1];
            }
            decoded[i] = (int32_t)((uint32_t)decoded[i] +
                                   (uint32_t)((int32_t)sum >> qlevel));
        }
    }
    else
    {
        den_flac_lpc_32(decoded, coeffs, pred_order, qlevel,
                       (int32_t)s->blocksize);
    }

    return 0;
}

static int32_t den_flac_decode_subframe(den_flac_frame *s, int32_t channel,
                                        int32_t *decoded)
{
    int32_t type;
    int32_t wasted = 0;
    int32_t i;
    int32_t tmp;
    int32_t bps = s->bps;
    uint32_t block;

    if (channel == 0)
    {
        if (s->ch_mode == DEN_FLAC_CH_RIGHT_SIDE)
        {
            bps += 1;
        }
    }
    else
    {
        if ((s->ch_mode == DEN_FLAC_CH_LEFT_SIDE) ||
            (s->ch_mode == DEN_FLAC_CH_MID_SIDE))
        {
            bps += 1;
        }
    }

    /* stop a corrupt frame that has run past the end of the data */
    if ((den_bits_left(&s->gb) < 0) || (den_get_bits1(&s->gb) != 0u))
    {
        return -9;
    }
    type = (int32_t)den_get_bits(&s->gb, 6);

    if (den_get_bits1(&s->gb) != 0u)
    {
        /* at least one bit must be left to read */
        wasted = 1;
        while (den_get_bits1(&s->gb) == 0u)
        {
            wasted += 1;
            if (wasted >= bps)
            {
                return -13;
            }
        }
        bps -= wasted;
    }

    if (type == 0)
    {
        /* constant */
        tmp = den_get_sbits(&s->gb, bps);
        for (block = 0u; block < s->blocksize; block++)
        {
            decoded[block] = tmp;
        }
    }
    else if (type == 1)
    {
        /* verbatim */
        if (((int64_t)s->blocksize * bps) > (int64_t)den_bits_left(&s->gb))
        {
            return -12;
        }
        for (block = 0u; block < s->blocksize; block++)
        {
            decoded[block] = den_get_sbits(&s->gb, bps);
        }
    }
    else if ((type >= 8) && (type <= 12))
    {
        /* the warm-up samples must fit in the block */
        if ((uint32_t)(type & ~8) > s->blocksize)
        {
            return -10;
        }
        if (den_flac_decode_subframe_fixed(s, decoded, type & ~8, bps) < 0)
        {
            return -10;
        }
    }
    else if (type >= 32)
    {
        if (((uint32_t)(type & ~0x20) + 1u) > s->blocksize)
        {
            return -11;
        }
        if (den_flac_decode_subframe_lpc(s, decoded, (type & ~0x20) + 1, bps) < 0)
        {
            return -11;
        }
    }
    else
    {
        return -12;
    }

    if (s->gb.error != 0)
    {
        return -9;
    }
    if ((wasted != 0) && (wasted < 32))
    {
        for (block = 0u; block < s->blocksize; block++)
        {
            decoded[block] =
                (int32_t)((uint32_t)decoded[block] << (uint32_t)wasted);
        }
    }

    (void)i;
    return 0;
}

static int32_t den_flac_decode_frame(den_flac_frame *s,
                                    int32_t variable_blocksize)
{
    int32_t blocksize_code;
    int32_t sample_rate_code;
    int32_t sample_size_code;
    int32_t ch_mode;
    int32_t bps;
    uint32_t blocksize;
    int32_t res;
    int32_t ch;
    int64_t number;
    den_bits *gb = &s->gb;

    blocksize_code = (int32_t)den_get_bits(gb, 4);

    sample_rate_code = (int32_t)den_get_bits(gb, 4);

    ch_mode = (int32_t)den_get_bits(gb, 4); /* channel assignment */
    if ((ch_mode < 8) && (s->channels == (ch_mode + 1)))
    {
        ch_mode = DEN_FLAC_CH_INDEPENDENT;
    }
    else if ((ch_mode >= 8) && (ch_mode < 11) && (s->channels == 2))
    {
        ch_mode = DEN_FLAC_CH_LEFT_SIDE + ch_mode - 8;
    }
    else
    {
        return -13;
    }

    sample_size_code = (int32_t)den_get_bits(gb, 3);
    if (sample_size_code == 0)
    {
        bps = s->bps;
    }
    else if ((sample_size_code != 3) && (sample_size_code != 7))
    {
        bps = den_flac_sample_sizes[sample_size_code];
    }
    else
    {
        return -14;
    }
    /* This module plays 16-bit streams (the header's scope); a frame that
     * disagrees with its own STREAMINFO is not something to interpret. */
    if (bps != 16)
    {
        return -14;
    }

    if (den_get_bits1(gb) != 0u)
    {
        return -15;
    }

    /* The number of the first sample in this block, or of the frame */
    number = den_flac_get_utf8(gb);
    if (number < 0)
    {
        return -19;
    }

    if (blocksize_code == 0)
    {
        blocksize = s->min_blocksize;
    }
    else if (blocksize_code == 6)
    {
        blocksize = (uint32_t)den_get_bits(gb, 8) + 1u;
    }
    else if (blocksize_code == 7)
    {
        blocksize = (uint32_t)den_get_bits(gb, 16) + 1u;
    }
    else
    {
        blocksize = (uint32_t)den_flac_blocksizes[blocksize_code];
    }

    if (blocksize > s->max_blocksize)
    {
        return -16;
    }

    /* The header's blocking strategy bit tells which number it holds. A
     * stream with a fixed block size numbers its frames instead, and every
     * frame but a shorter last one has the maximum block size. Using the
     * maximum rather than this frame's size keeps that last frame's number
     * right. Streams written before the bit was defined (Flake 0.11) leave
     * it clear and number their samples, so as libFLAC does, a stream whose
     * STREAMINFO block sizes differ is taken as variable too. */
    if (variable_blocksize == 0)
    {
        number *= (int64_t)s->max_blocksize;
    }
    s->samplenumber = (uint64_t)number;

    if (sample_rate_code == 0)
    {
        /* "the STREAMINFO rate": nothing to consume, nothing to store. */
        s->sample_rate = 0;
    }
    else if (sample_rate_code < 12)
    {
        s->sample_rate = den_flac_sample_rates[sample_rate_code];
    }
    else if (sample_rate_code == 12)
    {
        s->sample_rate = (int32_t)(den_get_bits(gb, 8) * 1000u);
    }
    else if (sample_rate_code == 13)
    {
        s->sample_rate = (int32_t)den_get_bits(gb, 16);
    }
    else if (sample_rate_code == 14)
    {
        s->sample_rate = (int32_t)(den_get_bits(gb, 16) * 10u);
    }
    else
    {
        return -17;
    }

    den_skip_bits(gb, 8);
    if (den_flac_crc8(gb->buf, (uint32_t)gb->index >> 3) != 0)
    {
        return -18;
    }

    s->blocksize = blocksize;
    s->ch_mode = ch_mode;
    s->bps = bps;

    for (ch = 0; ch < s->channels; ++ch)
    {
        res = den_flac_decode_subframe(s, ch, s->decoded[ch]);
        if (res < 0)
        {
            return res - 100;
        }
    }

    den_align_bits(gb);

    /* frame footer: the data CRC-16, skipped as upstream skips it. The
     * payload was checked by decoding it, and a frame that fails either
     * way gets §11.14's same silent skip. */
    den_skip_bits(gb, 16);

    return 0;
}

/* Channel decorrelation, in the unsigned arithmetic the hardening commit
 * put here. The mid-side identity is the one §11.4 carries:
 * mid - (side >> 1), then left = mid' + side, right = mid', folds to the
 * same values as libFLAC's (side + (side & 1)) >> 1 for both signs. */
static void den_flac_decorrelate(den_flac_frame *s)
{
    const int32_t scale = DEN_FLAC_OUT_DEPTH - s->bps;
    const uint32_t block = s->blocksize;
    uint32_t i;

    switch (s->ch_mode)
    {
        case DEN_FLAC_CH_INDEPENDENT:
            for (i = 0u; i < block; i++)
            {
                s->decoded[0][i] =
                    (int32_t)((uint32_t)s->decoded[0][i] << (uint32_t)scale);
                if (s->channels == 2)
                {
                    s->decoded[1][i] =
                        (int32_t)((uint32_t)s->decoded[1][i] << (uint32_t)scale);
                }
            }
            break;
        case DEN_FLAC_CH_LEFT_SIDE:
            for (i = 0u; i < block; i++)
            {
                uint32_t a = (uint32_t)s->decoded[0][i];
                uint32_t b = (uint32_t)s->decoded[1][i];

                s->decoded[0][i] = (int32_t)(a << (uint32_t)scale);
                s->decoded[1][i] = (int32_t)((a - b) << (uint32_t)scale);
            }
            break;
        case DEN_FLAC_CH_RIGHT_SIDE:
            for (i = 0u; i < block; i++)
            {
                uint32_t a = (uint32_t)s->decoded[0][i];
                uint32_t b = (uint32_t)s->decoded[1][i];

                s->decoded[0][i] = (int32_t)((a + b) << (uint32_t)scale);
                s->decoded[1][i] = (int32_t)(b << (uint32_t)scale);
            }
            break;
        case DEN_FLAC_CH_MID_SIDE:
        default:
            for (i = 0u; i < block; i++)
            {
                uint32_t a = (uint32_t)s->decoded[0][i];
                /* side shifts as a SIGNED value, as upstream shifts it:
                 * the identity needs floor(side/2), and a logical shift
                 * of an odd negative side rounds the wrong way. */
                uint32_t side_half = (uint32_t)(s->decoded[1][i] >> 1);

                a = a - side_half; /* mid - floor(side/2) */
                s->decoded[0][i] = (int32_t)((a + (uint32_t)s->decoded[1][i]) <<
                                            (uint32_t)scale);
                s->decoded[1][i] = (int32_t)(a << (uint32_t)scale);
            }
            break;
    }
}

/* Attempt one frame from the padded copy in f->frame. Returns 0 and stages
 * the frame, or negative if the frame does not decode as it stands. */
static int32_t den_flac_try_frame(den_flac *f, uint32_t copied,
                                  uint32_t *frame_bytes)
{
    den_flac_frame s;
    int32_t variable;
    int32_t result;
    uint32_t sync;

    s.gb.buf = f->frame;
    s.gb.index = 0;
    s.gb.size_in_bits = (int32_t)(copied * 8u);
    s.gb.error = 0;
    s.bps = (int32_t)f->bps;
    s.channels = (int32_t)f->channels;
    s.ch_mode = DEN_FLAC_CH_INDEPENDENT;
    s.blocksize = 0u;
    s.samplenumber = 0u;
    s.min_blocksize = (uint32_t)f->min_blocksize;
    s.max_blocksize = (uint32_t)f->max_blocksize;
    s.sample_rate = 0;
    s.decoded[0] = f->decoded[0];
    s.decoded[1] = f->decoded[1];

    sync = den_get_bits(&s.gb, 16);
    if ((sync & 0xfffeu) != 0xfff8u)
    {
        return -41;
    }
    variable = ((sync & 1u) != 0u) ? 1 : 0;
    if (f->min_blocksize != f->max_blocksize)
    {
        variable = 1;
    }

    result = den_flac_decode_frame(&s, variable);
    if ((result < 0) || (s.gb.error != 0))
    {
        return (result < 0) ? result : -42;
    }

    den_flac_decorrelate(&s);

    f->frame_first_sample = s.samplenumber;
    f->frame_samples = s.blocksize;
    f->frame_offset = 0u;
    *frame_bytes = ((uint32_t)s.gb.index + 7u) >> 3;
    return 0;
}

/* --- flac.c: STREAMINFO, and the sync scan ------------------------------- */

/* The 18 bytes of STREAMINFO's fields (the block continues with a 16-byte
 * MD5 the caller's skip state drains). Every refusal here is a stream this
 * decoder will not play, which is §11.3's "decided at sync": the sync (§7.7)
 * converts anything outside the scope before the device sees it. */
static int32_t den_flac_take_streaminfo(den_flac *f, const uint8_t *b)
{
    uint32_t max_blocksize;
    uint32_t max_framesize;
    uint32_t rate;
    uint32_t channels;
    uint32_t bps;

    f->min_blocksize = (uint16_t)(((uint32_t)b[0] << 8) | (uint32_t)b[1]);
    max_blocksize = ((uint32_t)b[2] << 8) | (uint32_t)b[3];

    /* The format requires 16 <= min <= max, and this build caps max at
     * DEN_FLAC_MAX_BLOCK, which is Rockbox's own small-memory cap. */
    if ((f->min_blocksize < 16u) || (max_blocksize < (uint32_t)f->min_blocksize) ||
        (max_blocksize > DEN_FLAC_MAX_BLOCK))
    {
        return DEN_FLAC_BAD;
    }
    f->max_blocksize = (uint16_t)max_blocksize;

    /* min/max frame sizes, 3 bytes each; 0 means the encoder wrote none. */
    max_framesize =
        ((uint32_t)b[7] << 16) | ((uint32_t)b[8] << 8) | (uint32_t)b[9];

    rate = ((uint32_t)b[10] << 12) | ((uint32_t)b[11] << 4) |
           ((uint32_t)b[12] >> 4);
    channels = (((uint32_t)b[12] & 0x0eu) >> 1) + 1u;
    bps = ((((uint32_t)b[12] & 0x01u) << 4) |
           (((uint32_t)b[13] & 0xf0u) >> 4)) + 1u;

    /* totalsamples is a 36-bit field; the high four bits exceed the
     * 32-bit duration/seek counter and must be refused explicitly. */
    if ((b[13] & 0x0fu) != 0u)
    {
        return DEN_FLAC_BAD;
    }
    f->total_samples = ((uint32_t)b[14] << 24) | ((uint32_t)b[15] << 16) |
                       ((uint32_t)b[16] << 8) | (uint32_t)b[17];

    if ((rate == 0u) || (channels > 2u) || (bps != 16u))
    {
        return DEN_FLAC_BAD;
    }
    if ((max_framesize != 0u) && (max_framesize > DEN_FLAC_FRAME_BYTES))
    {
        return DEN_FLAC_BAD;
    }
    f->sample_rate = rate;
    f->channels = (uint16_t)channels;
    f->bps = (uint16_t)bps;
    {
        uint32_t bound =
            ((((uint32_t)f->max_blocksize * 2u * 17u) + 7u) >> 3) + 64u;
        if (bound > DEN_FLAC_FRAME_BYTES)
        {
            bound = DEN_FLAC_FRAME_BYTES;
        }
        f->frame_bound = (max_framesize != 0u) ? max_framesize : bound;
    }
    return DEN_FLAC_OK;
}

/* The offset of the next 0xFF + 111110xx pair at or after `from`, or wlen
 * when there is none. Upstream's frame_sync re-examines a doubled 0xFF by
 * caching it; scanning every position does the same without the cache. */
static uint32_t den_flac_find_sync(const uint8_t *w, uint32_t wlen,
                                   uint32_t from)
{
    uint32_t k = from;

    while ((k + 1u) < wlen)
    {
        if ((w[k] == 0xffu) && ((w[k + 1u] >> 2) == 0x3eu))
        {
            return k;
        }
        k += 1u;
    }
    return wlen;
}

/* A window that ends in 0xFF may end half a sync code: hold the byte back
 * so the next, longer window can judge it. */
static uint32_t den_flac_trailing_hold(const uint8_t *w, uint32_t wlen)
{
    if (wlen == 0u)
    {
        return 0u;
    }
    return (w[wlen - 1u] == 0xffu) ? 1u : 0u;
}

/* The frame state: at most one sync candidate and one frame attempt per
 * call, which is the slice §11.13 budgets. `*pos` is advanced by whatever
 * is safely consumed, and the caller folds it into its own offset. */
static int32_t den_flac_feed_frame(den_flac *f, const uint8_t *w, uint32_t wlen,
                                   uint32_t *pos)
{
    uint32_t k;

    if (wlen < DEN_FLAC_MIN_FRAME)
    {
        return (f->finished != 0u) ? DEN_FLAC_DONE : DEN_FLAC_MORE;
    }

    if ((w[0] != 0xffu) || ((w[1] >> 2) != 0x3eu))
    {
        k = den_flac_find_sync(w, wlen, 1u);
        if (k >= wlen)
        {
            uint32_t hold = den_flac_trailing_hold(w, wlen);

            f->bad_bytes += (wlen - hold);
            if (f->bad_bytes > DEN_FLAC_MAX_RESYNC)
            {
                return DEN_FLAC_BAD;
            }
            *pos += (wlen - hold);
            return (f->finished != 0u) ? DEN_FLAC_DONE : DEN_FLAC_MORE;
        }
        f->bad_bytes += k;
        if (f->bad_bytes > DEN_FLAC_MAX_RESYNC)
        {
            return DEN_FLAC_BAD;
        }
        *pos += k;
        w += k;
        wlen -= k;
    }

    /* a sync candidate stands at w[0]: copy it with its window into the
     * padded frame buffer, and attempt one frame */
    {
        uint32_t copy = (wlen < DEN_FLAC_FRAME_BYTES) ? wlen
                                                      : DEN_FLAC_FRAME_BYTES;
        uint32_t i;
        int32_t result;
        uint32_t frame_bytes = 0u;

        for (i = 0u; i < copy; i++)
        {
            f->frame[i] = w[i];
        }
        for (i = 0u; i < DEN_FLAC_INPUT_PADDING; i++)
        {
            f->frame[copy + i] = 0u;
        }
        result = den_flac_try_frame(f, copy, &frame_bytes);

        if ((result == 0) && (frame_bytes > 0u) && (frame_bytes <= copy))
        {
            f->bad_bytes = 0u;
            f->has_frame = 1u;
            *pos += frame_bytes;
            return DEN_FLAC_OK;
        }

        /* not decodable as it stands. While the input can still grow and
         * the window is shorter than a whole frame's bound, this may be
         * truncation rather than damage, so it is waited for, not judged. */
        if ((f->finished == 0u) && (wlen < f->frame_bound))
        {
            return DEN_FLAC_MORE;
        }

        /* the window covers a full frame's bound, or the input is finished:
         * this frame is damaged. Skip it silently and count it (§11.14). */
        f->bad_frames += 1u;
        k = den_flac_find_sync(w, wlen, 1u);
        if (k < wlen)
        {
            f->bad_bytes += k;
            if (f->bad_bytes > DEN_FLAC_MAX_RESYNC)
            {
                return DEN_FLAC_BAD;
            }
            *pos += k;
            return DEN_FLAC_OK;
        }
        {
            uint32_t hold = den_flac_trailing_hold(w, wlen);

            f->bad_bytes += (wlen - hold);
            if (f->bad_bytes > DEN_FLAC_MAX_RESYNC)
            {
                return DEN_FLAC_BAD;
            }
            *pos += (wlen - hold);
            return (f->finished != 0u) ? DEN_FLAC_DONE : DEN_FLAC_MORE;
        }
    }
}

/* --- the public seam ---------------------------------------------------- */

void den_flac_init(den_flac *f)
{
    if (f == 0)
    {
        return;
    }
    f->sample_rate = 0u;
    f->total_samples = 0u;
    f->channels = 0u;
    f->bps = 0u;
    f->min_blocksize = 0u;
    f->max_blocksize = 0u;
    f->frame_bound = 0u;
    f->frame_first_sample = 0u;
    f->frame_samples = 0u;
    f->bad_frames = 0u;
    f->state = (uint8_t)DEN_FLAC_S_MAGIC;
    f->finished = 0u;
    f->has_frame = 0u;
    f->meta_last = 0u;
    f->meta_skip = 0u;
    f->bad_bytes = 0u;
    f->frame_offset = 0u;
    f->file_pos = 0u;
    f->first_frame_offset = 0u;
}

static int32_t den_flac_feed_inner(den_flac *f, const uint8_t *bytes,
                                   uint32_t len, uint32_t *consumed)
{
    uint32_t pos = 0u;

    if (consumed == 0)
    {
        return DEN_FLAC_BAD;
    }
    *consumed = 0u;
    if ((f == 0) || ((bytes == 0) && (len != 0u)))
    {
        return DEN_FLAC_BAD;
    }
    if (f->has_frame != 0u)
    {
        /* a frame is staged and not drained: the caller's bug, not the stream's
         * (den_decode.h's DEN_DEC_STAGED) */
        return DEN_FLAC_STAGED;
    }

    /* The O(1) steps — the magic and one metadata header — run until the block
     * body or the end of the window; a completed metadata block ends the call,
     * so a file with many small blocks cannot ask for unbounded work. A
     * metadata body is the one unit that may span calls: it is skipped in
     * slices, bounded by the window, so a pathological padding block never
     * demands a window as large as itself. */
    for (;;)
    {
        if (f->state == DEN_FLAC_S_MAGIC)
        {
            if ((len - pos) < 4u)
            {
                *consumed = pos;
                return (f->finished != 0u) ? DEN_FLAC_BAD : DEN_FLAC_MORE;
            }
            if ((bytes[pos] != 0x66u) || (bytes[pos + 1u] != 0x4cu) ||
                (bytes[pos + 2u] != 0x61u) || (bytes[pos + 3u] != 0x43u))
            {
                *consumed = pos;
                return DEN_FLAC_BAD; /* no 'fLaC' marker */
            }
            pos += 4u;
            f->state = (uint8_t)DEN_FLAC_S_META_HEADER;
            continue;
        }

        if (f->state == DEN_FLAC_S_META_HEADER)
        {
            uint32_t blocklength;
            uint32_t type;

            if ((len - pos) < 4u)
            {
                *consumed = pos;
                return (f->finished != 0u) ? DEN_FLAC_BAD : DEN_FLAC_MORE;
            }
            f->meta_last = ((bytes[pos] & 0x80u) != 0u) ? 1u : 0u;
            type = (uint32_t)(bytes[pos] & 0x7fu);
            blocklength = ((uint32_t)bytes[pos + 1u] << 16) |
                          ((uint32_t)bytes[pos + 2u] << 8) |
                          (uint32_t)bytes[pos + 3u];
            pos += 4u;

            if (type == 0u)
            {
                /* STREAMINFO. frame_bound is the field only STREAMINFO
                 * sets, so a second block is refused by it. */
                if (f->frame_bound != 0u)
                {
                    *consumed = pos;
                    return DEN_FLAC_BAD;
                }
                if (blocklength < 18u)
                {
                    *consumed = pos;
                    return DEN_FLAC_BAD;
                }
                f->meta_skip = blocklength - 18u;
                f->state = (uint8_t)DEN_FLAC_S_STREAMINFO;
                continue;
            }
            f->meta_skip = blocklength;
            f->state = (uint8_t)DEN_FLAC_S_META_SKIP;
            continue;
        }

        if (f->state == DEN_FLAC_S_STREAMINFO)
        {
            if ((len - pos) < 18u)
            {
                *consumed = pos;
                return (f->finished != 0u) ? DEN_FLAC_BAD : DEN_FLAC_MORE;
            }
            if (den_flac_take_streaminfo(f, bytes + pos) != DEN_FLAC_OK)
            {
                *consumed = pos;
                return DEN_FLAC_BAD;
            }
            pos += 18u;
            if (f->meta_skip != 0u)
            {
                f->state = (uint8_t)DEN_FLAC_S_META_SKIP;
                continue;
            }
            f->state = (f->meta_last != 0u) ? (uint8_t)DEN_FLAC_S_FRAME
                                            : (uint8_t)DEN_FLAC_S_META_HEADER;
            if (f->state == (uint8_t)DEN_FLAC_S_FRAME)
            {
                f->first_frame_offset = f->file_pos + (uint64_t)pos;
            }
            /* one metadata block per feed: the unit is done */
            *consumed = pos;
            return DEN_FLAC_OK;
        }

        if (f->state == DEN_FLAC_S_META_SKIP)
        {
            uint32_t avail = len - pos;
            uint32_t take = (avail < f->meta_skip) ? avail : f->meta_skip;

            pos += take;
            f->meta_skip -= take;
            if (f->meta_skip != 0u)
            {
                *consumed = pos;
                return (f->finished != 0u) ? DEN_FLAC_BAD : DEN_FLAC_MORE;
            }
            f->state = (f->meta_last != 0u) ? (uint8_t)DEN_FLAC_S_FRAME
                                            : (uint8_t)DEN_FLAC_S_META_HEADER;
            f->meta_last = 0u;
            if (f->state == (uint8_t)DEN_FLAC_S_FRAME)
            {
                f->first_frame_offset = f->file_pos + (uint64_t)pos;
            }
            /* one metadata block per feed: the unit is done */
            *consumed = pos;
            return DEN_FLAC_OK;
        }

        if (f->state == DEN_FLAC_S_FRAME)
        {
            int32_t result;

            if (f->frame_bound == 0u)
            {
                /* metadata ended without a STREAMINFO */
                *consumed = pos;
                return DEN_FLAC_BAD;
            }
            result = den_flac_feed_frame(f, bytes + pos, len - pos, &pos);
            *consumed = pos;
            return result;
        }

        *consumed = pos;
        return DEN_FLAC_BAD; /* a state no caller can reach */
    }
}

int32_t den_flac_feed(den_flac *f, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed)
{
    uint32_t used = 0u;
    int32_t st;

    if (consumed == 0)
    {
        return DEN_FLAC_BAD;
    }
    st = den_flac_feed_inner(f, bytes, len, &used);
    *consumed = used;
    if (f != 0)
    {
        f->file_pos += (uint64_t)used;
    }
    return st;
}

int32_t den_flac_seek_reset(den_flac *f)
{
    if ((f == 0) || (f->frame_bound == 0u) ||
        (f->state != (uint8_t)DEN_FLAC_S_FRAME))
    {
        return DEN_FLAC_BAD;
    }
    f->has_frame = 0u;
    f->finished = 0u;
    f->frame_offset = 0u;
    f->frame_samples = 0u;
    f->bad_bytes = 0u;
    return DEN_FLAC_OK;
}

void den_flac_finish(den_flac *f)
{
    if (f == 0)
    {
        return;
    }
    f->finished = 1u;
}

int32_t den_flac_pull(den_flac *f, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs)
{
    uint32_t remaining;
    uint32_t n;
    uint32_t i;

    if (pairs != 0)
    {
        *pairs = 0u;
    }
    if ((f == 0) || (f->has_frame == 0u) || (out == 0))
    {
        return 0;
    }

    remaining = f->frame_samples - f->frame_offset;
    n = (max_pairs < remaining) ? max_pairs : remaining;
    for (i = 0u; i < n; i++)
    {
        int32_t left = f->decoded[0][f->frame_offset + i] >>
                       DEN_FLAC_SHIFT_DOWN;
        int32_t right = (f->channels == 2u)
                            ? (f->decoded[1][f->frame_offset + i] >>
                               DEN_FLAC_SHIFT_DOWN)
                            : left;

        out[2u * i] = (int16_t)left;
        out[2u * i + 1u] = (int16_t)right;
    }
    f->frame_offset += n;
    if (f->frame_offset == f->frame_samples)
    {
        f->has_frame = 0u;
        f->frame_offset = 0u;
    }
    if (pairs != 0)
    {
        *pairs = n;
    }
    return (n != 0u) ? 1 : 0;
}
