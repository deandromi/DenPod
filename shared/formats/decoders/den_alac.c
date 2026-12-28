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
 *   libm4a/demux.c     the atom walk and sample tables are carried by
 *   libm4a/m4a.h       den_m4a.c, one module shared with AAC-LC (§3.1.2);
 *                      this file keeps only the ALAC-specific cookie parse
 *                      and the frame decoder.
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
 *     and walks the atom tree with a recursive helper; den_m4a holds the
 *     one fed walk (an explicit array of eight container ends, fixed-size
 *     tables, a named refusal above every cap), and this file keeps no
 *     container state at all.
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
 *     stsz entry is still known and playback continues. The boundaries
 *     themselves live in den_m4a; this file counts the losses.
 *
 * Constraints this port inherits from the design and answers in code:
 * integer samples throughout (§11.4: no float and no divide — the build
 * refuses the object if a helper for either appears), no recursion (§13.5),
 * no heap (§13.6: the caller owns the whole struct), fixed-width types at the
 * boundary (§13.7).
 */
#include "den_alac.h"

/* The depth upstream hands its DSP: 29 bits, one of them sign. Samples leave
 * this module at 16 bits, so the shift down is 13 and it is exact, because
 * the shift up lost nothing. */
#define DEN_ALAC_OUT_DEPTH 29
#define DEN_ALAC_SHIFT_DOWN (DEN_ALAC_OUT_DEPTH - 16)

/* --- the ALAC frame decoder -------------------------------------------- */

/* The Rice prefix's escape threshold, from upstream. */
#define DEN_ALAC_RICE_THRESHOLD 8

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
    uint32_t shift;

    if ((bits <= 0) || (bits >= 32))
    {
        return value;
    }
    /* Sign-extend a `bits`-wide field: shift it to the top of the word and
     * back. The left shift of a negative int is undefined in C99; shifting
     * the unsigned copy is defined modulo 2^32, and casting those same bits
     * back before the arithmetic right shift leaves exactly the original
     * two's-complement value. */
    shift = (uint32_t)(32 - bits);
    return ((int32_t)((uint32_t)value << shift)) >> shift;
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
    /* The frame's own channel count must agree with the cookie's. pull
     * lays the output out by the cookie, so a frame that disagrees would
     * be heard wrong rather than refused: a mono cookie with a stereo
     * frame discards the real right channel, and a stereo cookie with a
     * mono frame plays dual mono. The cookie declares the stream, so the
     * disagreeing frame is the damaged one (§11.14's skip). */
    if ((a->have_cookie != 0u) &&
        ((uint32_t)channels != ((uint32_t)a->channels - 1u)))
    {
        return -11;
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
                /* The 13-bit shift up to 29 bits. A negative left shift is
                 * undefined in C99; the unsigned shift wraps modulo 2^32 and
                 * the cast restores the same two's-complement sample, which
                 * is the spelling den_flac.c already uses for its shift up. */
                int32_t sample = (int32_t)((uint32_t)a->decoded[0][i] <<
                                           (uint32_t)DEN_ALAC_SHIFT_DOWN);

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

                    /* Both shifts up to 29 bits: unsigned, so the bits are
                     * defined modulo 2^32, and the cast returns the same
                     * two's-complement sample the signed shift produced. */
                    a->decoded[0][i] =
                        (int32_t)((uint32_t)(predicted + difference) <<
                                  (uint32_t)DEN_ALAC_SHIFT_DOWN);
                    a->decoded[1][i] =
                        (int32_t)((uint32_t)predicted <<
                                  (uint32_t)DEN_ALAC_SHIFT_DOWN);
                }
                a->weighted_frames += 1u;
            }
            else
            {
                for (i = 0u; i < (uint32_t)outsamples; i++)
                {
                    /* Same 13-bit shift up, same two's-complement value:
                     * unsigned bits, then the signed cast. */
                    a->decoded[0][i] =
                        (int32_t)((uint32_t)a->decoded[0][i] <<
                                  (uint32_t)DEN_ALAC_SHIFT_DOWN);
                    a->decoded[1][i] =
                        (int32_t)((uint32_t)a->decoded[1][i] <<
                                  (uint32_t)DEN_ALAC_SHIFT_DOWN);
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
            /* The uncompressed path's shift up. The unsigned shift is
             * defined modulo 2^32 and the cast is the same
             * two's-complement sample; the signed shift was UB. */
            a->decoded[0][i] = (int32_t)((uint32_t)left <<
                                         (uint32_t)DEN_ALAC_SHIFT_DOWN);
            a->decoded[1][i] = (int32_t)((uint32_t)right <<
                                         (uint32_t)DEN_ALAC_SHIFT_DOWN);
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

/* --- the cookie, from den_m4a's 28-byte record ------------------------- */

static uint32_t den_alac_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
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

/* --- the public seam --------------------------------------------------- */

static int32_t den_alac_map(int32_t status, uint32_t bad_frames)
{
    switch (status)
    {
    case DEN_M4A_OK:
        return DEN_ALAC_OK;
    case DEN_M4A_MORE:
        return DEN_ALAC_MORE;
    case DEN_M4A_DONE:
        return (bad_frames != 0u) ? DEN_ALAC_DONE : DEN_ALAC_BAD;
    case DEN_M4A_BAD_LAYOUT:
        return DEN_ALAC_BAD_LAYOUT;
    case DEN_M4A_BAD_PACKETS:
        return DEN_ALAC_BAD_FRAMES;
    case DEN_M4A_BAD_PACKET:
        return DEN_ALAC_BAD_FRAME;
    case DEN_M4A_BAD_CONFIG:
        return DEN_ALAC_BAD_LAYOUT;
    default:
        return DEN_ALAC_BAD;
    }
}

void den_alac_init(den_alac *a)
{
    if (a == 0)
    {
        return;
    }
    den_m4a_init(&a->m4a);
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
    a->state = 0u;
    a->finished = 0u;
    a->has_frame = 0u;
    a->have_cookie = 0u;
}

int32_t den_alac_feed(den_alac *a, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed)
{
    int32_t status;

    if (consumed == 0)
    {
        return DEN_ALAC_BAD;
    }
    *consumed = 0u;
    if ((a == 0) || ((bytes == 0) && (len != 0u)))
    {
        return DEN_ALAC_BAD;
    }
    if (a->has_frame != 0u)
    {
        /* a frame is staged and not drained: the caller's bug, not the stream's
         * (den_decode.h's DEN_DEC_STAGED) */
        return DEN_ALAC_STAGED;
    }
    if ((a->total_samples != 0u) &&
        (a->samples_decoded >= a->total_samples))
    {
        return DEN_ALAC_DONE;
    }

    status = den_m4a_feed(&a->m4a, bytes, len, consumed);

    /* The container names the codec from the sample entry, before the
     * first packet exists. A non-ALAC .m4a is refused here: keeping the
     * check under have_cookie let an AAC file through, because AAC carries
     * an AudioSpecificConfig rather than a cookie — every packet then
     * failed the frame decoder against a zero frame length, counted as a
     * bad frame, and the container's end mapped to DONE, so the wrong
     * format looked like a clean finish. */
    if ((a->m4a.codec != DEN_M4A_CODEC_NONE) &&
        (a->m4a.codec != DEN_M4A_CODEC_ALAC))
    {
        return DEN_ALAC_BAD_LAYOUT;
    }

    if (a->m4a.have_cookie != 0u)
    {
        if (a->have_cookie == 0u)
        {
            int32_t cookie = den_alac_cookie(a, a->m4a.cookie);

            if (cookie != DEN_ALAC_OK)
            {
                return cookie;
            }
        }
    }

    if (a->m4a.packet_count != 0u)
    {
        a->frames = a->m4a.packet_count;
    }
    if (a->m4a.total_samples != 0u)
    {
        a->total_samples = a->m4a.total_samples;
    }

    if (a->m4a.packet_ready != 0u)
    {
        uint32_t used = 0u;
        int32_t got;
        uint32_t remaining;

        got = den_alac_decode_frame(a, a->m4a.packet, a->m4a.packet_bytes,
                                    &used);
        if (used != a->m4a.packet_bytes)
        {
            a->size_mismatches += 1u;
        }
        if (got < 0)
        {
            a->bad_frames += 1u;
            return DEN_ALAC_OK;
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
        return DEN_ALAC_OK;
    }

    return den_alac_map(status, a->bad_frames);
}

void den_alac_finish(den_alac *a)
{
    if (a == 0)
    {
        return;
    }
    a->finished = 1u;
    den_m4a_finish(&a->m4a);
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

static uint32_t den_alac_div_u32(uint32_t n, uint32_t d)
{
    uint32_t q = 0u;
    uint32_t r = 0u;
    int32_t bit;

    if ((d & (d - 1u)) == 0u)
    {
        uint32_t shift = 0u;
        uint32_t tmp = d;
        while (tmp > 1u)
        {
            tmp >>= 1;
            shift += 1u;
        }
        return n >> shift;
    }
    for (bit = 31; bit >= 0; bit--)
    {
        r = (r << 1) | ((n >> (uint32_t)bit) & 1u);
        if (r >= d)
        {
            r -= d;
            q |= 1u << (uint32_t)bit;
        }
    }
    return q;
}

int32_t den_alac_seek(den_alac *a, uint32_t target_sample,
                      uint64_t *out_file_offset, uint32_t *out_actual_sample)
{
    uint32_t packet;
    uint32_t actual;
    int32_t status;

    if ((a == 0) || (out_file_offset == 0) || (out_actual_sample == 0) ||
        (a->have_cookie == 0u) || (a->m4a.audio_started == 0u) ||
        (a->frame_length == 0u))
    {
        return DEN_ALAC_BAD_LAYOUT;
    }
    if ((a->total_samples != 0u) && (target_sample > a->total_samples))
    {
        target_sample = a->total_samples;
    }
    packet = den_alac_div_u32(target_sample, a->frame_length);
    if (packet > a->m4a.packet_count)
    {
        packet = a->m4a.packet_count;
    }
    status = den_m4a_seek_packet(&a->m4a, packet, out_file_offset);
    if (status != DEN_M4A_OK)
    {
        return den_alac_map(status, a->bad_frames);
    }

    actual = packet * a->frame_length;
    if ((a->total_samples != 0u) && (actual > a->total_samples))
    {
        actual = a->total_samples;
    }
    a->samples_decoded = actual;
    a->frame_first_sample = (uint64_t)actual;
    a->frame_samples = 0u;
    a->frame_offset = 0u;
    a->has_frame = 0u;
    a->finished = 0u;
    *out_actual_sample = actual;
    return DEN_ALAC_OK;
}
