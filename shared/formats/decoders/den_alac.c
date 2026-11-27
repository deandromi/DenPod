/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_alac.c — ALAC, ported from Rockbox's reverse-engineered decoder.
 *
 * Provenance (§12.5: the decoders are the one place Rockbox's code is
 * carried; this file records exactly what was carried and what was not):
 *
 *   Rockbox master be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf, whose head of
 *   lib/rbcodec/codecs/libalac is
 *   d65530a07581a1d97f3e17668597e5af0f87cd13 ("alac: ARM assembly for the
 *   adaptive predictor, orders 4 to 8"), on top of
 *   43704e06701eed76d9291af49a8d43d8cbfb0e10 ("alac: decode Rice codes
 *   from a bit cache in registers") and
 *   1c0d1f5cff8883711305368001a7ec1fc5338555 ("alac: count leading zeros
 *   over 32 bits in the Rice decoder"). The frame arithmetic is the
 *   reverse-engineered Apple decoder by David Hammerton, imported into
 *   Rockbox in 2005 and corrected in those commits.
 *
 *   libalac/alac.c     alac_set_info, the bit reader, entropy_decode_value,
 *                      entropy_rice_decode (the generic path, which upstream
 *                      keeps as the fallback), predictor_decompress_fir_adapt,
 *                      deinterlace_16, decode_frame_mono/stereo and the
 *                      frame header. Arithmetic kept as written; the ARM
 *                      assembly, the fast Rice cache and the unrolled order
 *                      4..8 predictors are not carried (see deviations).
 *   libalac/decomp.h   the cookie fields, the 4,096-sample block and the
 *                      29-bit output convention.
 *   libm4a/demux.c     the atom walk (moov/trak/mdia/minf/stbl/stsd, the
 *   libm4a/m4a.h       `alac` sample description, mdat) and the sample
 *                      tables (stts, stsc, stco/co64, stsz), rewritten as a
 *                      fed state machine with fixed-size tables. This is the
 *                      knowledge of how an .m4a carries ALAC, not its stream
 *                      API; Rockbox's qtmovie_read owns a file handle, and
 *                      §11.13 says this decoder owns no I/O.
 *   codecs/alac.c      the order of operations: set_info from the cookie,
 *                      then one alac_decode_frame per packet. Its seek,
 *                      elapsed-time and replaygain work belongs to the model
 *                      layer and is not here.
 *
 * Deviations, each of which is a decision this repository made rather than
 * a thing Rockbox did:
 *
 *   - 16-bit only, mono or stereo. The 20/24/32-bit paths, the uncompressed
 *     low-byte buffer and deinterlace_24 are not carried: §11.6 says 16-bit,
 *     and the sync converts the rest before the device sees it (§7.7).
 *   - No assembly. §13.4's list is closed. The generic predictor and the
 *     generic Rice decoder are what ships. The 29-bit shift up is kept, so
 *     pull is the same exact shift down as FLAC's.
 *   - No heap, no recursion. Rockbox's m4a demux allocates its lookup tables
 *     and walks the atom tree with a recursive helper; here the stack is an
 *     explicit array of eight container ends, the sample-size table is a
 *     fixed 65,536-entry array, and every table has a named refusal above
 *     its cap rather than an allocation.
 *   - moov before mdat only. A fed decoder cannot seek back to a table it
 *     has already passed, and guessing is worse than a refusal. CoreAudio's
 *     afconvert writes the optimized layout; the sync writes the same.
 *   - 32-bit chunk offsets only. A co64 table is refused with the same
 *     layout error rather than truncated; a single 16-bit track larger than
 *     4 GiB is six hours of audio.
 *   - iTunSMPB's valid sample count is honoured, and stts is the fallback.
 *     The final PARTIAL frame's own header is the other half of the gapless
 *     mechanism (§11.8): CoreAudio adds a whole padding packet when the
 *     track is an exact multiple of 4,096, and the tag is the only place
 *     that says so. Priming and edit lists are not applied, because
 *     CoreAudio writes zero priming for ALAC and inventing otherwise would
 *     shift a track nobody asked to shift.
 *   - A damaged frame is skipped by the container's stsz entry, not by a
 *     sync scan: ALAC has no sync word and no frame CRC, so the sample table
 *     is the only honest boundary. If a frame cannot be decoded, the next
 *     stsz entry is still known and playback continues.
 *
 * Constraints this port inherits from the design and answers in code:
 * integer samples throughout (§11.4: no float and no divide — the build
 * refuses the object if a helper for either appears), no recursion (§13.5),
 * no heap (§13.6: the caller owns the whole struct), fixed-width types at the
 * boundary (§13.7).
 */

#include "den_alac.h"

/* --- §12.2: the formats layer includes nothing but its own header. stdint.h
 * is the compiler's own freestanding header, on the build's include path. --- */

/* The depth upstream hands its DSP: 29 bits, one of them sign. Samples leave
 * this module at 16 bits, so the shift down is 13 and it is exact, because
 * the shift up lost nothing. */
#define DEN_ALAC_OUT_DEPTH 29
#define DEN_ALAC_SHIFT_DOWN (DEN_ALAC_OUT_DEPTH - 16)

/* The feed state machine. */
#define DEN_ALAC_S_HEADER 0u
#define DEN_ALAC_S_SKIP 1u
#define DEN_ALAC_S_COOKIE 2u
#define DEN_ALAC_S_STTS 3u
#define DEN_ALAC_S_STSC 4u
#define DEN_ALAC_S_STCO 5u
#define DEN_ALAC_S_STSZ 6u
#define DEN_ALAC_S_AUDIO 7u

/* The atom types this module reads. Four bytes, big endian, as an integer. */
#define DEN_ALAC_CC(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define DEN_ALAC_MOOV DEN_ALAC_CC('m', 'o', 'o', 'v')
#define DEN_ALAC_TRAK DEN_ALAC_CC('t', 'r', 'a', 'k')
#define DEN_ALAC_MDIA DEN_ALAC_CC('m', 'd', 'i', 'a')
#define DEN_ALAC_MINF DEN_ALAC_CC('m', 'i', 'n', 'f')
#define DEN_ALAC_STBL DEN_ALAC_CC('s', 't', 'b', 'l')
#define DEN_ALAC_STSD DEN_ALAC_CC('s', 't', 's', 'd')
#define DEN_ALAC_STTS DEN_ALAC_CC('s', 't', 't', 's')
#define DEN_ALAC_STSC DEN_ALAC_CC('s', 't', 's', 'c')
#define DEN_ALAC_STCO DEN_ALAC_CC('s', 't', 'c', 'o')
#define DEN_ALAC_CO64 DEN_ALAC_CC('c', 'o', '6', '4')
#define DEN_ALAC_STSZ DEN_ALAC_CC('s', 't', 's', 'z')
#define DEN_ALAC_ALAC DEN_ALAC_CC('a', 'l', 'a', 'c')
#define DEN_ALAC_MDAT DEN_ALAC_CC('m', 'd', 'a', 't')
#define DEN_ALAC_UDTA DEN_ALAC_CC('u', 'd', 't', 'a')
#define DEN_ALAC_META DEN_ALAC_CC('m', 'e', 't', 'a')
#define DEN_ALAC_ILST DEN_ALAC_CC('i', 'l', 's', 't')
#define DEN_ALAC_DASHES DEN_ALAC_CC('-', '-', '-', '-')
#define DEN_ALAC_NAME DEN_ALAC_CC('n', 'a', 'm', 'e')
#define DEN_ALAC_DATA DEN_ALAC_CC('d', 'a', 't', 'a')

/* The Rice prefix's escape threshold, from upstream. */
#define DEN_ALAC_RICE_THRESHOLD 8

/* Bounded table work per feed call. A slice is a yield point (§11.13), not a
 * limit on the file: the caller simply feeds the same window again. */
#define DEN_ALAC_STTS_SLICE 64u
#define DEN_ALAC_STSC_SLICE 16u
#define DEN_ALAC_STCO_SLICE 64u
#define DEN_ALAC_STSZ_SLICE 128u

/* --- big-endian reads, for the container only --------------------------- */

static uint16_t den_alac_be16(const uint8_t *p)
{
    return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static uint32_t den_alac_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t den_alac_be64(const uint8_t *p)
{
    return ((uint64_t)den_alac_be32(p) << 32) | (uint64_t)den_alac_be32(p + 4);
}

/* --- the bit reader: big endian, 1 to 32 bits, bounded ------------------
 * Upstream's reader has no end check because the codec buffer is sized for
 * the packet. This one decodes a copy of exactly the frame the container
 * says is there, so every read is checked against the frame's last bit; the
 * three-byte load may run into the copy's zero padding, never the caller's
 * window. */

typedef struct
{
    const uint8_t *buf;
    uint32_t size_bits;
    uint32_t bit;
    uint8_t bad;
} den_alac_bits;

static uint32_t den_alac_rb32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t den_alac_read16(den_alac_bits *b, int32_t n)
{
    uint32_t value;

    if ((n <= 0) || (b->bad != 0u) ||
        ((b->bit + (uint32_t)n) > b->size_bits))
    {
        b->bad = 1u;
        return 0u;
    }
    value = den_alac_rb32(b->buf + (b->bit >> 3));
    value = (value << (b->bit & 7u)) >> (32u - (uint32_t)n);
    b->bit += (uint32_t)n;
    return value;
}

static uint32_t den_alac_readbits(den_alac_bits *b, int32_t n)
{
    uint32_t value = 0u;

    if (n <= 0)
    {
        return 0u;
    }
    while (n > 16)
    {
        value = (value << 16) | den_alac_read16(b, 16);
        n -= 16;
    }
    return (value << n) | den_alac_read16(b, n);
}

static uint32_t den_alac_readbit(den_alac_bits *b)
{
    return den_alac_read16(b, 1);
}

static void den_alac_unreadbits(den_alac_bits *b, uint32_t n)
{
    if (b->bit >= n)
    {
        b->bit -= n;
    }
    else
    {
        b->bad = 1u;
    }
}

/* Count of leading zeros of a 32-bit value. Zero is 32, as upstream's table
 * answers (its bs_generic returns 32 for the 32-bit form). The core has CLZ
 * and the pinned compiler emits it. */
static int32_t den_alac_clz(uint32_t value)
{
    if (value == 0u)
    {
        return 32;
    }
    return __builtin_clz(value);
}

/* --- entropy: the Rice decoder, upstream's generic path ----------------- */

static int32_t den_alac_entropy_value(den_alac_bits *b, int32_t readsamplesize,
                                      int32_t k)
{
    int32_t x = 0;

    if ((k < 0) || (k > 31))
    {
        b->bad = 1u;
        return 0;
    }
    while ((x <= DEN_ALAC_RICE_THRESHOLD) && (den_alac_readbit(b) != 0u))
    {
        x += 1;
    }

    if (x > DEN_ALAC_RICE_THRESHOLD)
    {
        int32_t value = (int32_t)den_alac_readbits(b, readsamplesize);

        if (readsamplesize != 32)
        {
            value &= (int32_t)(0xffffffffu >> (32 - readsamplesize));
        }
        x = value;
    }
    else if (k != 1)
    {
        int32_t extra = (int32_t)den_alac_readbits(b, k);
        uint32_t folded = ((uint32_t)x << (uint32_t)k) - (uint32_t)x;

        x = (int32_t)folded;
        if (extra > 1)
        {
            x += extra - 1;
        }
        else
        {
            den_alac_unreadbits(b, 1u);
        }
    }
    return x;
}

static void den_alac_rice_decode(den_alac_bits *b, int32_t *out, uint32_t n,
                                 int32_t readsamplesize,
                                 int32_t rice_initialhistory,
                                 int32_t rice_kmodifier,
                                 int32_t rice_historymult,
                                 int32_t rice_kmodifier_mask,
                                 uint32_t *zero_runs)
{
    uint32_t count;
    int32_t history = rice_initialhistory;
    int32_t sign_modifier = 0;

    for (count = 0u; count < n; count++)
    {
        int32_t decoded_value;
        int32_t final_value;
        int32_t k;

        k = 31 - rice_kmodifier -
            den_alac_clz((uint32_t)((history >> 9) + 3));
        if (k < 0)
        {
            k += rice_kmodifier;
        }
        else
        {
            k = rice_kmodifier;
        }

        decoded_value = den_alac_entropy_value(b, readsamplesize, k);
        decoded_value += sign_modifier;
        /* (decoded_value + 1) / 2, negated when the low bit is the sign;
         * a shift rather than a divide, because §11.4 refuses a divide in a
         * decoder and the two are the same for every int32. */
        final_value = (decoded_value >> 1) ^ -(decoded_value & 1);
        out[count] = final_value;

        sign_modifier = 0;

        history += (decoded_value * rice_historymult) -
                   ((history * rice_historymult) >> 9);
        if (decoded_value > 0xFFFF)
        {
            history = 0xFFFF;
        }

        /* The compressed-block-of-zeros case. Upstream clamps the run to the
         * frame; so does this, which is the hardening 43704e06 relies on. */
        if ((history < 128) && ((count + 1u) < n))
        {
            int32_t block_size;

            sign_modifier = 1;
            k = den_alac_clz((uint32_t)history) + ((history + 16) / 64) - 24;
            block_size = den_alac_entropy_value(b, 16, k) &
                         rice_kmodifier_mask;
            if (block_size > 0xFFFF)
            {
                sign_modifier = 0;
            }
            if (block_size > (int32_t)(n - count - 1u))
            {
                block_size = (int32_t)(n - count - 1u);
            }
            if (block_size > 0)
            {
                int32_t i;

                *zero_runs += 1u;
                for (i = 0; i < block_size; i++)
                {
                    out[count + 1u + (uint32_t)i] = 0;
                }
                count += (uint32_t)block_size;
            }
            history = 0;
        }
    }
}

/* --- the adaptive FIR predictor, upstream's generic path ---------------- */

#define DEN_ALAC_SIGN_ONLY(v) \
    (((v) < 0) ? (-1) : (((v) > 0) ? 1 : 0))

static int32_t den_alac_sext(int32_t value, int32_t bits)
{
    if ((bits <= 0) || (bits >= 32))
    {
        return value;
    }
    return (value << (32 - bits)) >> (32 - bits);
}

static void den_alac_fir(int32_t *error_buffer, int32_t *buffer_out,
                         uint32_t output_size, int32_t readsamplesize,
                         int16_t *coef, int32_t coef_num,
                         int32_t quant)
{
    uint32_t i;

    /* first sample always copies */
    *buffer_out = *error_buffer;

    if (coef_num == 0)
    {
        for (i = 1u; i < output_size; i++)
        {
            buffer_out[i] = error_buffer[i];
        }
        return;
    }

    if (coef_num == 0x1f)
    {
        /* the error describes a small difference from the previous sample */
        for (i = 0u; (i + 1u) < output_size; i++)
        {
            buffer_out[i + 1u] = den_alac_sext(buffer_out[i] +
                                               error_buffer[i + 1u],
                                               readsamplesize);
        }
        return;
    }

    /* warm-up samples */
    for (i = 0u; (i < (uint32_t)coef_num) && ((i + 1u) < output_size); i++)
    {
        buffer_out[i + 1u] = den_alac_sext(buffer_out[i] +
                                           error_buffer[i + 1u],
                                           readsamplesize);
    }

    for (i = (uint32_t)coef_num + 1u; i < output_size; i++)
    {
        int32_t sum = 0;
        int32_t outval;
        int32_t error_val = error_buffer[i];
        int32_t j;

        for (j = 0; j < coef_num; j++)
        {
            sum += (buffer_out[(uint32_t)coef_num - (uint32_t)j] -
                    buffer_out[0]) *
                   (int32_t)coef[j];
        }

        outval = (1 << (quant - 1)) + sum;
        outval = outval >> quant;
        outval = outval + buffer_out[0] + error_val;
        buffer_out[(uint32_t)coef_num + 1u] = den_alac_sext(outval,
                                                            readsamplesize);

        if (error_val > 0)
        {
            int32_t pn = coef_num - 1;

            while ((pn >= 0) && (error_val > 0))
            {
                int32_t val = buffer_out[0] -
                              buffer_out[(uint32_t)coef_num - (uint32_t)pn];
                int32_t sign = DEN_ALAC_SIGN_ONLY(val);

                coef[pn] = (int16_t)(coef[pn] - sign);
                val *= sign;
                error_val -= ((val >> quant) * (coef_num - pn));
                pn -= 1;
            }
        }
        else if (error_val < 0)
        {
            int32_t pn = coef_num - 1;

            while ((pn >= 0) && (error_val < 0))
            {
                int32_t val = buffer_out[0] -
                              buffer_out[(uint32_t)coef_num - (uint32_t)pn];
                int32_t sign = -DEN_ALAC_SIGN_ONLY(val);

                coef[pn] = (int16_t)(coef[pn] - sign);
                val *= sign;
                error_val -= ((val >> quant) * (coef_num - pn));
                pn -= 1;
            }
        }
        buffer_out += 1;
    }
}

/* --- one ALAC frame ----------------------------------------------------- */

/* Reads one frame's header and samples from `frame` (exactly the packet the
 * container declared), writes the 29-bit channels to a->decoded, and sets
 * *used to the packet's byte count as upstream computes it. Returns the
 * sample count on success, a negative value on a refused frame. */
static int32_t den_alac_decode_frame(den_alac *a, const uint8_t *frame,
                                     uint32_t avail, uint32_t *used)
{
    den_alac_bits b;
    int32_t channels;
    int32_t hassize;
    int32_t uncompressed_bytes;
    int32_t isnotcompressed;
    int32_t outsamples;
    int32_t infosamplesize;
    int32_t readsamplesize;
    uint32_t i;

    b.buf = frame;
    b.size_bits = avail * 8u;
    b.bit = 0u;
    b.bad = 0u;

    channels = (int32_t)den_alac_readbits(&b, 3);
    den_alac_readbits(&b, 4);  /* element/instance, unused */
    den_alac_readbits(&b, 12); /* unused */
    hassize = (int32_t)den_alac_readbits(&b, 1);
    uncompressed_bytes = (int32_t)den_alac_readbits(&b, 2);
    isnotcompressed = (int32_t)den_alac_readbits(&b, 1);

    outsamples = (int32_t)a->frame_length;
    if (hassize != 0)
    {
        outsamples = (int32_t)den_alac_readbits(&b, 32);
    }
    if ((channels < 0) || (channels > 1) || (outsamples <= 0) ||
        ((uint32_t)outsamples > a->frame_length) ||
        ((uint32_t)outsamples > DEN_ALAC_MAX_BLOCK))
    {
        return -1;
    }
    if (uncompressed_bytes != 0)
    {
        /* The 16-bit scope has no uncompressed low bytes; a file that uses
         * them is a 20/24-bit stream in a 16-bit cookie, which the sync
         * should have converted. */
        return -2;
    }
    infosamplesize = (int32_t)a->bps;
    readsamplesize = infosamplesize + ((channels == 1) ? 1 : 0);
    if ((readsamplesize < 1) || (readsamplesize > 32))
    {
        return -3;
    }

    if (isnotcompressed == 0)
    {
        int32_t ptype;
        int32_t quant;
        int32_t ricemodifier;
        int32_t coef_num;

        if (channels == 0)
        {
            den_alac_readbits(&b, 8);
            den_alac_readbits(&b, 8);
            ptype = (int32_t)den_alac_readbits(&b, 4);
            quant = (int32_t)den_alac_readbits(&b, 4);
            ricemodifier = (int32_t)den_alac_readbits(&b, 3);
            coef_num = (int32_t)den_alac_readbits(&b, 5);
            if ((coef_num < 0) || (coef_num > 31) || (quant < 1) ||
                (quant > 24) || (ptype != 0))
            {
                return -4;
            }
            for (i = 0u; i < (uint32_t)coef_num; i++)
            {
                a->coef[0][i] = (int16_t)den_alac_readbits(&b, 16);
            }
            den_alac_rice_decode(&b, a->decoded[0], (uint32_t)outsamples,
                                 readsamplesize,
                                 (int32_t)a->rice_initialhistory,
                                 (int32_t)a->rice_kmodifier,
                                 (ricemodifier *
                                  (int32_t)a->rice_historymult) / 4,
                                 (int32_t)((1u << a->rice_kmodifier) - 1u),
                                 &a->zero_runs);
            den_alac_fir(a->decoded[0], a->decoded[0], (uint32_t)outsamples,
                         readsamplesize, a->coef[0], coef_num, quant);
            if (b.bad != 0u)
            {
                return -5;
            }
            for (i = 0u; i < (uint32_t)outsamples; i++)
            {
                int32_t sample = a->decoded[0][i] << DEN_ALAC_SHIFT_DOWN;

                a->decoded[0][i] = sample;
                a->decoded[1][i] = sample;
            }
        }
        else
        {
            int32_t shift;
            int32_t weight;
            int32_t ptype_a;
            int32_t quant_a;
            int32_t ricemod_a;
            int32_t coef_num_a;
            int32_t ptype_b;
            int32_t quant_b;
            int32_t ricemod_b;
            int32_t coef_num_b;

            shift = (int32_t)den_alac_readbits(&b, 8);
            weight = (int32_t)den_alac_readbits(&b, 8);
            if ((shift < 0) || (shift > 31) || (weight < 0) || (weight > 255))
            {
                return -6;
            }

            ptype_a = (int32_t)den_alac_readbits(&b, 4);
            quant_a = (int32_t)den_alac_readbits(&b, 4);
            ricemod_a = (int32_t)den_alac_readbits(&b, 3);
            coef_num_a = (int32_t)den_alac_readbits(&b, 5);
            if ((coef_num_a < 0) || (coef_num_a > 31) || (quant_a < 1) ||
                (quant_a > 24) || (ptype_a != 0))
            {
                return -7;
            }
            for (i = 0u; i < (uint32_t)coef_num_a; i++)
            {
                a->coef[0][i] = (int16_t)den_alac_readbits(&b, 16);
            }

            ptype_b = (int32_t)den_alac_readbits(&b, 4);
            quant_b = (int32_t)den_alac_readbits(&b, 4);
            ricemod_b = (int32_t)den_alac_readbits(&b, 3);
            coef_num_b = (int32_t)den_alac_readbits(&b, 5);
            if ((coef_num_b < 0) || (coef_num_b > 31) || (quant_b < 1) ||
                (quant_b > 24) || (ptype_b != 0))
            {
                return -8;
            }
            for (i = 0u; i < (uint32_t)coef_num_b; i++)
            {
                a->coef[1][i] = (int16_t)den_alac_readbits(&b, 16);
            }

            den_alac_rice_decode(&b, a->decoded[0], (uint32_t)outsamples,
                                 readsamplesize,
                                 (int32_t)a->rice_initialhistory,
                                 (int32_t)a->rice_kmodifier,
                                 (ricemod_a *
                                  (int32_t)a->rice_historymult) / 4,
                                 (int32_t)((1u << a->rice_kmodifier) - 1u),
                                 &a->zero_runs);
            den_alac_fir(a->decoded[0], a->decoded[0], (uint32_t)outsamples,
                         readsamplesize, a->coef[0], coef_num_a, quant_a);
            den_alac_rice_decode(&b, a->decoded[1], (uint32_t)outsamples,
                                 readsamplesize,
                                 (int32_t)a->rice_initialhistory,
                                 (int32_t)a->rice_kmodifier,
                                 (ricemod_b *
                                  (int32_t)a->rice_historymult) / 4,
                                 (int32_t)((1u << a->rice_kmodifier) - 1u),
                                 &a->zero_runs);
            den_alac_fir(a->decoded[1], a->decoded[1], (uint32_t)outsamples,
                         readsamplesize, a->coef[1], coef_num_b, quant_b);
            if (b.bad != 0u)
            {
                return -9;
            }

            if (weight != 0)
            {
                for (i = 0u; i < (uint32_t)outsamples; i++)
                {
                    int32_t midright = a->decoded[0][i];
                    int32_t difference = a->decoded[1][i];
                    int32_t predicted = midright -
                                        ((difference * weight) >> shift);

                    a->decoded[0][i] = (predicted + difference) <<
                                       DEN_ALAC_SHIFT_DOWN;
                    a->decoded[1][i] = predicted << DEN_ALAC_SHIFT_DOWN;
                }
                a->weighted_frames += 1u;
            }
            else
            {
                for (i = 0u; i < (uint32_t)outsamples; i++)
                {
                    a->decoded[0][i] <<= DEN_ALAC_SHIFT_DOWN;
                    a->decoded[1][i] <<= DEN_ALAC_SHIFT_DOWN;
                }
                a->independent_frames += 1u;
            }
        }
    }
    else
    {
        for (i = 0u; i < (uint32_t)outsamples; i++)
        {
            int32_t left = den_alac_sext(
                (int32_t)den_alac_readbits(&b, infosamplesize),
                infosamplesize);
            int32_t right = left;

            if (channels == 1)
            {
                right = den_alac_sext(
                    (int32_t)den_alac_readbits(&b, infosamplesize),
                    infosamplesize);
            }
            a->decoded[0][i] = left << DEN_ALAC_SHIFT_DOWN;
            a->decoded[1][i] = right << DEN_ALAC_SHIFT_DOWN;
        }
        if (b.bad != 0u)
        {
            return -10;
        }
    }

    if (channels == 0)
    {
        a->mono_frames += 1u;
    }
    if (isnotcompressed != 0)
    {
        a->uncompressed_frames += 1u;
    }

    /* Upstream's byte count: the last partial byte, and the two-byte read
     * ahead its reader may have done. Measured against CoreAudio's stsz on
     * every corpus file; a mismatch is counted, never used to move. */
    *used = (b.bit >> 3) +
            (((b.bit & 7u) > 5u) ? 2u : 1u);
    return outsamples;
}

/* --- the m4a reader ----------------------------------------------------- */

/* stsc is a run-length table: each entry says from this chunk (1-based)
 * onward, this many samples per chunk. Entries are checked sorted when they
 * are read. */
static uint32_t den_alac_stsc_samples(const den_alac *a, uint32_t chunk)
{
    uint32_t i;
    uint32_t samples = 0u;

    for (i = 0u; i < a->stsc_count; i++)
    {
        if (a->stsc_first[i] <= chunk)
        {
            samples = a->stsc_samples[i];
        }
        else
        {
            break;
        }
    }
    return samples;
}

/* Reads one atom header at the window position. Returns >0 with the header
 * length when it has one, 0 when the window is too short, -1 when the size
 * is impossible. */
static int32_t den_alac_atom_header(const uint8_t *w, uint32_t avail,
                                    uint64_t *size, uint32_t *type,
                                    uint32_t *header)
{
    uint32_t first;

    if (avail < 8u)
    {
        return 0;
    }
    first = den_alac_be32(w);
    *type = den_alac_be32(w + 4u);
    if (first == 1u)
    {
        if (avail < 16u)
        {
            return 0;
        }
        *size = den_alac_be64(w + 8u);
        *header = 16u;
    }
    else
    {
        *size = (uint64_t)first;
        *header = 8u;
    }
    if ((*size != 0u) && (*size < (uint64_t)*header))
    {
        return -1;
    }
    return 1;
}

/* Drops the containers the window position has reached. Returns 0 when the
 * stack is consistent, -1 when a position has run past a container's end. */
static int32_t den_alac_pop(den_alac *a, uint64_t abs)
{
    while (a->atom_depth > 0u)
    {
        uint64_t end = a->atom_end[a->atom_depth - 1u];

        if (abs == end)
        {
            a->atom_depth = (uint8_t)(a->atom_depth - 1u);
            continue;
        }
        if (abs > end)
        {
            return -1;
        }
        break;
    }
    return 0;
}

/* The audio state: one frame at a time, positioned by the chunk map. */
static int32_t den_alac_feed_audio(den_alac *a, const uint8_t *w, uint32_t len,
                                   uint32_t *pos)
{
    uint64_t here;
    uint64_t target;
    uint32_t fsize;
    uint32_t avail;
    int32_t got;
    uint32_t used;
    uint32_t remaining;

    for (;;)
    {
        if (a->samples_decoded >= a->total_samples)
        {
            return DEN_ALAC_DONE;
        }
        if (a->next_frame >= a->frames)
        {
            /* a clean file that runs out of frames before its stated sample
             * count is truncated; one that lost frames to damage has already
             * played everything the file still contained (§11.14). */
            return (a->bad_frames != 0u) ? DEN_ALAC_DONE : DEN_ALAC_BAD;
        }
        if (a->chunk_index >= a->chunk_count)
        {
            return DEN_ALAC_BAD; /* the chunk map does not reach the frames */
        }

        here = a->file_pos + (uint64_t)(*pos);
        target = a->chunk_offset[a->chunk_index];

        if (a->frame_in_chunk == 0u)
        {
            if ((target < a->mdat_body) ||
                ((a->mdat_end != 0u) && (target >= a->mdat_end)))
            {
                return DEN_ALAC_BAD_LAYOUT;
            }
            if (here < target)
            {
                uint64_t diff = target - here;
                uint32_t avail_now = len - *pos;
                uint32_t take = (diff < (uint64_t)avail_now)
                                    ? (uint32_t)diff
                                    : avail_now;

                *pos += take;
                if ((uint64_t)take == diff)
                {
                    continue;
                }
                return (a->finished != 0u) ? DEN_ALAC_BAD : DEN_ALAC_MORE;
            }
            if (here > target)
            {
                return DEN_ALAC_BAD;
            }

            a->samples_in_chunk = den_alac_stsc_samples(a,
                                                        a->chunk_index + 1u);
            if (a->samples_in_chunk > (a->frames - a->next_frame))
            {
                a->samples_in_chunk = a->frames - a->next_frame;
            }
            if (a->samples_in_chunk == 0u)
            {
                a->chunk_index += 1u;
                continue;
            }
        }

        fsize = (a->fixed_size != 0u) ? a->fixed_size
                                      : (uint32_t)a->frame_size[a->next_frame];
        if ((fsize == 0u) || (fsize > DEN_ALAC_MAX_FRAME))
        {
            return DEN_ALAC_BAD_FRAME;
        }
        avail = len - *pos;
        if (avail < fsize)
        {
            return (a->finished != 0u) ? DEN_ALAC_BAD : DEN_ALAC_MORE;
        }

        for (used = 0u; used < fsize; used++)
        {
            a->frame[used] = w[*pos + used];
        }
        for (used = 0u; used < DEN_ALAC_INPUT_PADDING; used++)
        {
            a->frame[fsize + used] = 0u;
        }

        got = den_alac_decode_frame(a, a->frame, fsize, &used);
        *pos += fsize;
        a->next_frame += 1u;
        a->frame_in_chunk += 1u;

        if (got < 0)
        {
            a->bad_frames += 1u;
            if (a->frame_in_chunk == a->samples_in_chunk)
            {
                a->chunk_index += 1u;
                a->frame_in_chunk = 0u;
            }
            return DEN_ALAC_OK;
        }
        if (used != fsize)
        {
            a->size_mismatches += 1u;
        }

        remaining = a->total_samples - a->samples_decoded;
        if ((uint32_t)got > remaining)
        {
            got = (int32_t)remaining;
        }

        a->frame_first_sample = (uint64_t)a->samples_decoded;
        a->frame_samples = (uint32_t)got;
        a->frame_offset = 0u;
        a->has_frame = 1u;
        a->samples_decoded += (uint32_t)got;

        if (a->frame_in_chunk == a->samples_in_chunk)
        {
            a->chunk_index += 1u;
            a->frame_in_chunk = 0u;
        }
        return DEN_ALAC_OK;
    }
}

/* Skips `n` bytes of the window, or as much as it holds. Returns 1 when the
 * whole skip is done, 0 when the window ended first. */
static int32_t den_alac_skip(den_alac *a, uint32_t len, uint32_t *pos,
                             uint64_t n)
{
    uint32_t avail = len - *pos;
    uint32_t take = (n < (uint64_t)avail) ? (uint32_t)n : avail;

    *pos += take;
    a->skip_left -= (uint64_t)take;
    return (a->skip_left == 0u) ? 1 : 0;
}

/* The iTunSMPB text is the gapless record CoreAudio writes: eight hex
 * digits of priming, eight more, eight of padding, sixteen of the valid
 * sample count, then more fields. Only the valid count is used; a file
 * without the tag falls back to stts, which is exact whenever the last
 * packet is partial. */
static int32_t den_alac_word_is(const uint8_t *text, uint32_t len,
                                const char *word)
{
    uint32_t i;

    for (i = 0u; (i < 8u) && (i < len); i++)
    {
        if (text[i] != (uint8_t)word[i])
        {
            return 0;
        }
    }
    return (i == 8u) ? 1 : 0;
}

static uint32_t den_alac_hex(const uint8_t *text, uint32_t len)
{
    uint32_t fields[4] = { 0u, 0u, 0u, 0u };
    uint32_t field = 0u;
    uint32_t i;
    uint32_t digits = 0u;

    for (i = 0u; (i < len) && (field < 4u); i++)
    {
        uint8_t c = text[i];

        if ((c == (uint8_t)' ') || (c == 0u))
        {
            if (digits != 0u)
            {
                field += 1u;
                digits = 0u;
            }
        }
        else if ((c >= (uint8_t)'0') && (c <= (uint8_t)'9'))
        {
            fields[field] = (fields[field] << 4) | (uint32_t)(c - (uint8_t)'0');
            digits += 1u;
        }
        else if ((c >= (uint8_t)'A') && (c <= (uint8_t)'F'))
        {
            fields[field] = (fields[field] << 4) |
                            ((uint32_t)(c - (uint8_t)'A') + 10u);
            digits += 1u;
        }
        else if ((c >= (uint8_t)'a') && (c <= (uint8_t)'f'))
        {
            fields[field] = (fields[field] << 4) |
                            ((uint32_t)(c - (uint8_t)'a') + 10u);
            digits += 1u;
        }
        else
        {
            break;
        }
    }
    return fields[3];
}

static int32_t den_alac_cookie(den_alac *a, const uint8_t *p)
{
    uint32_t frame_length;
    uint32_t channels;
    uint32_t bps;

    if (a->have_cookie != 0u)
    {
        return DEN_ALAC_BAD_LAYOUT;
    }
    frame_length = den_alac_be32(p + 4u);
    bps = (uint32_t)p[9];
    a->rice_historymult = (uint16_t)p[10];
    a->rice_initialhistory = (uint16_t)p[11];
    a->rice_kmodifier = (uint16_t)p[12];
    channels = (uint32_t)p[13];
    a->max_frame_bytes = den_alac_be32(p + 16u);
    a->sample_rate = den_alac_be32(p + 24u);

    if (bps != 16u)
    {
        return DEN_ALAC_BAD_DEPTH;
    }
    if ((channels != 1u) && (channels != 2u))
    {
        return DEN_ALAC_BAD_CHANNELS;
    }
    if ((frame_length == 0u) || (frame_length > DEN_ALAC_MAX_BLOCK))
    {
        return DEN_ALAC_BAD_BLOCK;
    }
    if ((a->max_frame_bytes == 0u) ||
        (a->max_frame_bytes > DEN_ALAC_MAX_FRAME))
    {
        return DEN_ALAC_BAD_FRAME;
    }
    if ((a->rice_kmodifier < 1u) || (a->rice_kmodifier > 25u) ||
        (a->sample_rate == 0u))
    {
        return DEN_ALAC_BAD;
    }

    a->frame_length = frame_length;
    a->channels = (uint16_t)channels;
    a->bps = (uint16_t)bps;
    a->have_cookie = 1u;
    return DEN_ALAC_OK;
}

/* The public seam ------------------------------------------------------- */

void den_alac_init(den_alac *a)
{
    if (a == 0)
    {
        return;
    }
    a->sample_rate = 0u;
    a->total_samples = 0u;
    a->frame_length = 0u;
    a->channels = 0u;
    a->bps = 0u;
    a->rice_historymult = 0u;
    a->rice_initialhistory = 0u;
    a->rice_kmodifier = 0u;
    a->max_frame_bytes = 0u;
    a->frames = 0u;
    a->samples_decoded = 0u;
    a->frame_first_sample = 0u;
    a->frame_samples = 0u;
    a->frame_offset = 0u;
    a->bad_frames = 0u;
    a->weighted_frames = 0u;
    a->independent_frames = 0u;
    a->mono_frames = 0u;
    a->uncompressed_frames = 0u;
    a->zero_runs = 0u;
    a->size_mismatches = 0u;
    a->state = (uint8_t)DEN_ALAC_S_HEADER;
    a->finished = 0u;
    a->has_frame = 0u;
    a->atom_depth = 0u;
    a->have_cookie = 0u;
    a->have_stts = 0u;
    a->have_stsc = 0u;
    a->have_stco = 0u;
    a->have_stsz = 0u;
    a->audio_started = 0u;
    a->seen_stbl = 0u;
    a->want_smpb = 0u;
    a->have_smpb = 0u;
    a->stts_total = 0u;
    a->smpb_valid = 0u;
    a->file_pos = 0u;
    a->mdat_body = 0u;
    a->mdat_end = 0u;
    a->skip_left = 0u;
    a->table_left = 0u;
    a->table_count = 0u;
    a->table_index = 0u;
    a->table_sum = 0u;
    a->atom_type = 0u;
    a->chunk_index = 0u;
    a->chunk_count = 0u;
    a->samples_in_chunk = 0u;
    a->frame_in_chunk = 0u;
    a->next_frame = 0u;
    a->fixed_size = 0u;
    a->stsc_count = 0u;
}

int32_t den_alac_feed(den_alac *a, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed)
{
    uint32_t pos = 0u;
    uint64_t abs;
    uint64_t size;
    uint32_t type;
    uint32_t header;

#define DEN_ALAC_LEAVE(status)        \
    do                                \
    {                                 \
        *consumed = pos;              \
        a->file_pos += (uint64_t)pos; \
        return (status);              \
    } while (0)

    if (consumed == 0)
    {
        return DEN_ALAC_BAD;
    }
    *consumed = 0u;
    if ((a == 0) || ((bytes == 0) && (len != 0u)))
    {
        return DEN_ALAC_BAD;
    }

    for (;;)
    {
        abs = a->file_pos + (uint64_t)pos;

        if (a->state == DEN_ALAC_S_AUDIO)
        {
            int32_t status = den_alac_feed_audio(a, bytes, len, &pos);

            DEN_ALAC_LEAVE(status);
        }

        if (a->state == DEN_ALAC_S_SKIP)
        {
            if (den_alac_skip(a, len, &pos, a->skip_left) == 0)
            {
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            a->state = (uint8_t)DEN_ALAC_S_HEADER;
            continue;
        }

        if (a->state == DEN_ALAC_S_COOKIE)
        {
            if ((len - pos) < 28u)
            {
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            {
                int32_t status = den_alac_cookie(a, bytes + pos);

                if (status != DEN_ALAC_OK)
                {
                    pos += 28u;
                    DEN_ALAC_LEAVE(status);
                }
            }
            pos += 28u;
            a->state = (uint8_t)DEN_ALAC_S_HEADER;
            continue;
        }

        if (a->state == DEN_ALAC_S_STTS)
        {
            uint32_t take;

            if (a->table_left == 0u)
            {
                if ((a->table_sum == 0u) || (a->table_sum > 0xffffffffu))
                {
                    DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                }
                a->stts_total = (uint32_t)a->table_sum;
                a->have_stts = 1u;
                a->state = (uint8_t)DEN_ALAC_S_HEADER;
                continue;
            }
            take = (len - pos) / 8u;
            if (take == 0u)
            {
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (take > DEN_ALAC_STTS_SLICE)
            {
                take = DEN_ALAC_STTS_SLICE;
            }
            if (take > a->table_left)
            {
                take = a->table_left;
            }
            {
                uint32_t i;

                for (i = 0u; i < take; i++)
                {
                    uint64_t samples = den_alac_be32(bytes + pos);
                    uint64_t duration = den_alac_be32(bytes + pos + 4u);
                    uint64_t sum = samples * duration;

                    a->table_sum += sum;
                    if (a->table_sum > 0xffffffffu)
                    {
                        pos += 8u * i;
                        DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                    }
                    pos += 8u;
                }
            }
            a->table_left -= take;
            if (a->table_left != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_OK);
            }
            continue;
        }

        if (a->state == DEN_ALAC_S_STSC)
        {
            uint32_t take;

            if (a->table_left == 0u)
            {
                if (a->stsc_count == 0u)
                {
                    DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                }
                a->have_stsc = 1u;
                a->state = (uint8_t)DEN_ALAC_S_HEADER;
                continue;
            }
            take = (len - pos) / 12u;
            if (take == 0u)
            {
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (take > DEN_ALAC_STSC_SLICE)
            {
                take = DEN_ALAC_STSC_SLICE;
            }
            if (take > a->table_left)
            {
                take = a->table_left;
            }
            {
                uint32_t i;

                for (i = 0u; i < take; i++)
                {
                    uint32_t first = den_alac_be32(bytes + pos);
                    uint32_t samples = den_alac_be32(bytes + pos + 4u);

                    if ((first == 0u) ||
                        ((a->stsc_count > 0u) &&
                         (first <= a->stsc_first[a->stsc_count - 1u])) ||
                        (samples == 0u))
                    {
                        pos += 12u * i;
                        DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                    }
                    a->stsc_first[a->stsc_count] = first;
                    a->stsc_samples[a->stsc_count] = samples;
                    a->stsc_count += 1u;
                    pos += 12u;
                }
            }
            a->table_left -= take;
            if (a->table_left != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_OK);
            }
            continue;
        }

        if ((a->state == DEN_ALAC_S_STCO) || (a->state == DEN_ALAC_S_STSZ))
        {
            uint32_t take;

            if (a->table_left == 0u)
            {
                if (a->state == DEN_ALAC_S_STCO)
                {
                    if (a->chunk_count == 0u)
                    {
                        DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                    }
                    a->have_stco = 1u;
                }
                else
                {
                    if (a->frames == 0u)
                    {
                        DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                    }
                    a->have_stsz = 1u;
                }
                a->state = (uint8_t)DEN_ALAC_S_HEADER;
                continue;
            }
            take = (len - pos) / 4u;
            if (take == 0u)
            {
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (take > ((a->state == DEN_ALAC_S_STCO) ? DEN_ALAC_STCO_SLICE
                                                      : DEN_ALAC_STSZ_SLICE))
            {
                take = (a->state == DEN_ALAC_S_STCO) ? DEN_ALAC_STCO_SLICE
                                                     : DEN_ALAC_STSZ_SLICE;
            }
            if (take > a->table_left)
            {
                take = a->table_left;
            }
            {
                uint32_t i;

                for (i = 0u; i < take; i++)
                {
                    if (a->state == DEN_ALAC_S_STCO)
                    {
                        a->chunk_offset[a->table_index] =
                            (uint64_t)den_alac_be32(bytes + pos);
                    }
                    else
                    {
                        uint32_t sample_size = den_alac_be32(bytes + pos);

                        if (sample_size > DEN_ALAC_MAX_FRAME)
                        {
                            pos += 4u * i;
                            DEN_ALAC_LEAVE(DEN_ALAC_BAD_FRAME);
                        }
                        a->frame_size[a->table_index] =
                            (uint16_t)sample_size;
                    }
                    a->table_index += 1u;
                    pos += 4u;
                }
            }
            a->table_left -= take;
            if (a->table_left != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_OK);
            }
            continue;
        }

        /* --- the atom header ------------------------------------------- */
        if (a->state != DEN_ALAC_S_HEADER)
        {
            DEN_ALAC_LEAVE(DEN_ALAC_BAD);
        }

        if (den_alac_pop(a, abs) != 0)
        {
            DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
        }
        abs = a->file_pos + (uint64_t)pos;
        if (a->atom_depth > 0u)
        {
            uint64_t end = a->atom_end[a->atom_depth - 1u];

            if ((end > abs) && ((end - abs) < 8u))
            {
                uint32_t take = (uint32_t)(end - abs);

                if ((len - pos) < take)
                {
                    DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                       : DEN_ALAC_MORE);
                }
                pos += take;
                continue; /* pop at the top of the loop */
            }
        }

        {
            int32_t got = den_alac_atom_header(bytes + pos, len - pos, &size,
                                               &type, &header);

            if (got == 0)
            {
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (got < 0)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
        }
        if (size == 0u)
        {
            if (a->atom_depth == 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            size = a->atom_end[a->atom_depth - 1u] - abs;
            if ((size == 0u) || (size < (uint64_t)header))
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
        }
        if ((a->atom_depth > 0u) &&
            ((abs + size) > a->atom_end[a->atom_depth - 1u]))
        {
            DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
        }

        pos += header;
        a->atom_type = type;

        if ((type == DEN_ALAC_MOOV) || (type == DEN_ALAC_TRAK) ||
            (type == DEN_ALAC_MDIA) || (type == DEN_ALAC_MINF) ||
            (type == DEN_ALAC_STBL) || (type == DEN_ALAC_UDTA) ||
            (type == DEN_ALAC_ILST) || (type == DEN_ALAC_DASHES))
        {
            if (a->atom_depth >= DEN_ALAC_MAX_DEPTH)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            if (type == DEN_ALAC_STBL)
            {
                if (a->seen_stbl != 0u)
                {
                    DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
                }
                a->seen_stbl = 1u;
            }
            a->atom_end[a->atom_depth] = abs + size;
            a->atom_depth = (uint8_t)(a->atom_depth + 1u);
            continue;
        }

        if (type == DEN_ALAC_META)
        {
            if (a->atom_depth >= DEN_ALAC_MAX_DEPTH)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->atom_end[a->atom_depth] = abs + size;
            a->atom_depth = (uint8_t)(a->atom_depth + 1u);
            a->skip_left = 4u; /* version/flags, then the item list */
            a->state = (uint8_t)DEN_ALAC_S_SKIP;
            continue;
        }

        if ((type == DEN_ALAC_NAME) || (type == DEN_ALAC_DATA))
        {
            uint64_t body64 = size - (uint64_t)header;
            uint32_t body;

            if (body64 > 512u)
            {
                if (type == DEN_ALAC_DATA)
                {
                    a->want_smpb = 0u;
                }
                a->skip_left = body64;
                a->state = (uint8_t)DEN_ALAC_S_SKIP;
                continue;
            }
            body = (uint32_t)body64;
            if ((len - pos) < body)
            {
                pos -= header;
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (type == DEN_ALAC_NAME)
            {
                a->want_smpb = (body >= 12u) &&
                               (den_alac_word_is(bytes + pos + 4u,
                                                 body - 4u, "iTunSMPB"));
            }
            else if (a->want_smpb != 0u)
            {
                if (body > 8u)
                {
                    uint32_t valid = den_alac_hex(bytes + pos + 8u,
                                                  body - 8u);

                    if (valid != 0u)
                    {
                        a->smpb_valid = valid;
                        a->have_smpb = 1u;
                    }
                }
                a->want_smpb = 0u;
            }
            pos += body;
            continue;
        }

        if (type == DEN_ALAC_STSD)
        {
            if (a->atom_depth >= DEN_ALAC_MAX_DEPTH)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->atom_end[a->atom_depth] = abs + size;
            a->atom_depth = (uint8_t)(a->atom_depth + 1u);
            a->skip_left = 8u; /* version/flags + entry count */
            a->state = (uint8_t)DEN_ALAC_S_SKIP;
            continue;
        }

        if (type == DEN_ALAC_ALAC)
        {
            if (size == 36u)
            {
                a->state = (uint8_t)DEN_ALAC_S_COOKIE;
                continue;
            }
            /* the sample entry: 28 bytes of AudioSampleEntry before the
             * nested cookie box. Version 1/2 add fields; refuse them rather
             * than walk into the wrong offset. */
            if ((size < 36u) || (a->atom_depth >= DEN_ALAC_MAX_DEPTH))
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            if ((len - pos) < 10u)
            {
                pos -= header;
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (den_alac_be16(bytes + pos + 8u) != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->atom_end[a->atom_depth] = abs + size;
            a->atom_depth = (uint8_t)(a->atom_depth + 1u);
            a->skip_left = 28u;
            a->state = (uint8_t)DEN_ALAC_S_SKIP;
            continue;
        }

        if (type == DEN_ALAC_STTS)
        {
            if ((len - pos) < 8u)
            {
                pos -= header;
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (a->have_stts != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->table_count = 0u;
            a->table_left = den_alac_be32(bytes + pos + 4u);
            a->table_index = 0u;
            a->table_sum = 0u;
            pos += 8u;
            if (a->table_left == 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->state = (uint8_t)DEN_ALAC_S_STTS;
            continue;
        }

        if (type == DEN_ALAC_STSC)
        {
            if ((len - pos) < 8u)
            {
                pos -= header;
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (a->have_stsc != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->stsc_count = 0u;
            a->table_left = den_alac_be32(bytes + pos + 4u);
            a->table_index = 0u;
            pos += 8u;
            if ((a->table_left == 0u) || (a->table_left > DEN_ALAC_MAX_STSC))
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->state = (uint8_t)DEN_ALAC_S_STSC;
            continue;
        }

        if ((type == DEN_ALAC_STCO) || (type == DEN_ALAC_CO64))
        {
            if ((len - pos) < 8u)
            {
                pos -= header;
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (a->have_stco != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->chunk_count = den_alac_be32(bytes + pos + 4u);
            a->table_left = a->chunk_count;
            a->table_index = 0u;
            a->chunk_index = 0u;
            pos += 8u;
            if ((a->chunk_count == 0u) || (a->chunk_count > DEN_ALAC_MAX_CHUNKS))
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            if (type == DEN_ALAC_CO64)
            {
                /* co64 entries are 8 bytes; the common path below reads 4.
                 * A 64-bit chunk offset is outside the 32-bit file positions
                 * this decoder carries, so the table is refused rather than
                 * truncated. */
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->state = (uint8_t)DEN_ALAC_S_STCO;
            continue;
        }

        if (type == DEN_ALAC_STSZ)
        {
            uint32_t fixed;
            uint32_t count;

            if ((len - pos) < 12u)
            {
                pos -= header;
                DEN_ALAC_LEAVE((a->finished != 0u) ? DEN_ALAC_BAD_LAYOUT
                                                   : DEN_ALAC_MORE);
            }
            if (a->have_stsz != 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            fixed = den_alac_be32(bytes + pos + 4u);
            count = den_alac_be32(bytes + pos + 8u);
            pos += 12u;
            if ((count == 0u) || (count > DEN_ALAC_MAX_FRAMES))
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_FRAMES);
            }
            a->frames = count;
            a->fixed_size = fixed;
            a->table_index = 0u;
            if (fixed != 0u)
            {
                if (fixed > DEN_ALAC_MAX_FRAME)
                {
                    DEN_ALAC_LEAVE(DEN_ALAC_BAD_FRAME);
                }
                a->table_left = 0u;
                a->have_stsz = 1u;
                a->state = (uint8_t)DEN_ALAC_S_HEADER;
            }
            else
            {
                a->table_left = count;
                a->state = (uint8_t)DEN_ALAC_S_STSZ;
            }
            continue;
        }

        if (type == DEN_ALAC_MDAT)
        {
            if ((a->have_cookie == 0u) || (a->have_stts == 0u) ||
                (a->have_stsc == 0u) || (a->have_stco == 0u) ||
                (a->have_stsz == 0u))
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->total_samples = a->stts_total;
            if ((a->have_smpb != 0u) && (a->smpb_valid != 0u) &&
                (a->smpb_valid <= a->stts_total))
            {
                a->total_samples = a->smpb_valid;
            }
            if (a->total_samples == 0u)
            {
                DEN_ALAC_LEAVE(DEN_ALAC_BAD_LAYOUT);
            }
            a->mdat_body = abs + (uint64_t)header;
            a->mdat_end = abs + size;
            a->audio_started = 1u;
            a->state = (uint8_t)DEN_ALAC_S_AUDIO;
            continue;
        }

        /* every other atom is skipped whole */
        if (size > (uint64_t)header)
        {
            a->skip_left = size - (uint64_t)header;
            a->state = (uint8_t)DEN_ALAC_S_SKIP;
        }
        continue;
    }

#undef DEN_ALAC_LEAVE
}

void den_alac_finish(den_alac *a)
{
    if (a == 0)
    {
        return;
    }
    a->finished = 1u;
}

int32_t den_alac_pull(den_alac *a, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs)
{
    uint32_t remaining;
    uint32_t n;
    uint32_t i;

    if (pairs != 0)
    {
        *pairs = 0u;
    }
    if ((a == 0) || (a->has_frame == 0u) || (out == 0))
    {
        return 0;
    }

    remaining = a->frame_samples - a->frame_offset;
    n = (max_pairs < remaining) ? max_pairs : remaining;
    for (i = 0u; i < n; i++)
    {
        int32_t left = a->decoded[0][a->frame_offset + i] >>
                       DEN_ALAC_SHIFT_DOWN;
        int32_t right = (a->channels == 2u)
                            ? (a->decoded[1][a->frame_offset + i] >>
                               DEN_ALAC_SHIFT_DOWN)
                            : left;

        out[2u * i] = (int16_t)left;
        out[2u * i + 1u] = (int16_t)right;
    }
    a->frame_offset += n;
    if (a->frame_offset == a->frame_samples)
    {
        a->has_frame = 0u;
        a->frame_offset = 0u;
    }
    if (pairs != 0)
    {
        *pairs = n;
    }
    return (n != 0u) ? 1 : 0;
}
