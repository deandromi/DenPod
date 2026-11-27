/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_mp3.c — MP3 (MPEG-1 Layer III), ported from Rockbox's libmad.
 *
 * Provenance (§12.5: the decoders are the one place Rockbox's code is
 * carried; this file records exactly what was carried and what was not):
 *
 *   Rockbox master be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf, the same commit
 *   den_flac.c records. The MP3 path at that commit is
 *   lib/rbcodec/codecs/libmad/ (libmad 0.15.1b, imported 2005-02-15), driven
 *   by lib/rbcodec/codecs/mpa.c.
 *
 *   libmad/bit.c        the bit reader and the CRC-16 table.
 *   libmad/stream.c     the buffer and sync scan.
 *   libmad/frame.c      the header parse, the frame walk and the reservoir
 *                       bookkeeping.
 *   libmad/layer3.c     side info, scalefactors, Huffman, requantisation,
 *                       stereo, alias reduction, IMDCT, overlap-add.
 *   libmad/huffman.c    the Layer III Huffman tables.
 *   libmad/synth.c      the polyphase synthesis filterbank (the generic C
 *                       path, not the ARM assembly).
 *   libmad/rq_table.dat, imdct_s.dat, D.dat — the tables those files include.
 *
 *   Rockbox's mpa.c is the codec entry: the decode loop, the int16 handoff,
 *   and the gapless split (`lead_trim + 529` at the start, `tail_trim - 529`
 *   at the end). Its loop is what the seam below re-expresses as feed/pull;
 *   the 529 is `mpeg_latency[MAD_LAYER_III]`.
 *   Rockbox's lib/rbcodec/metadata/mp3data.c `get_xing_info()` is the Xing/
 *   Info and LAME-tag parser this port carries.
 *
 * The oracle this file is tested against is built by
 * tests/host/audio/mp3_corpus.py from the same commit: the upstream files
 * above, unchanged apart from one build-setting guard in global.h (recorded
 * there and in ref/PROVENANCE.txt), compiled with the same FPM_64BIT +
 * OPT_ACCURACY this file carries.
 *
 * Arithmetic configuration, which is part of the provenance because libmad's
 * output depends on it:
 *
 *   FPM_64BIT + OPT_ACCURACY. Upstream selects the fixed-point back end from
 *   the CPU; on this repository's target that is FPM_ARM, whose mad_f_mul is
 *   `smull` followed by a round at bit 27. FPM_64BIT with OPT_ACCURACY is the
 *   portable spelling of exactly that rounding — the ARM comment says so
 *   itself ("as accurate as FPM_64BIT") — so the portable path is what the
 *   port carries and what the host oracle is built with. Nothing here is
 *   OPT_SPEED or OPT_SSO: both trade accuracy for cycles, and the oracle is
 *   built with the same two macros this file is compiled with.
 *
 * Deviations, each of which is a decision this repository made rather than a
 * thing Rockbox did:
 *
 *   - No assembly. §13.4's list is closed, so the ARM synth, the ARM IMDCT
 *     and the Coldfire paths are not carried; the generic C paths are, and
 *     the host oracle is built with the same ones.
 *   - Layer III only. Layers I and II are refused by name (§11.3 names MP3,
 *     and the sync converts everything else, §7.7). layer12.c is therefore
 *     not carried, and frame.c's decoder table becomes a direct call.
 *   - Free-format bitrate is refused by name. Upstream discovers a frame
 *     length by scanning ahead and dividing; the length of a free-format
 *     frame cannot be bounded from its header, and §11.5 has no clock for
 *     rates outside the three families anyway.
 *   - The one runtime divide in the carried files (frame.c's
 *     `slots_per_frame * bitrate / samplerate`) becomes a switch over the
 *     three accepted rates, so each division is by a literal and the pinned
 *     compiler emits no `__aeabi_uidiv`. `free_bitrate()` is gone with free
 *     format, and the layer I branch of that formula with Layers I and II.
 *     §11.4's build gate checks the object, not this comment.
 *   - `betoh32()` becomes a shift-and-mask helper. It is the same swap, it
 *     needs no ARMv6 `rev`, and it keeps the object free of libgcc calls.
 *   - memcpy/memset/memmove become bounded static loops: the device build is
 *     freestanding and this module owns no libc.
 *   - The bit reader's `ptrdiff` arithmetic and the frame buffer live in the
 *     caller-owned struct; upstream's `malloc` paths are the `#if 0` branches
 *     Rockbox already disabled.
 *   - The seam (feed/finish/pull, the frame copy, the resync, the LAME
 *     holdback) is new: §11.13 wants a decoder that is fed in slices, not a
 *     codec that owns a file handle. The arithmetic, the tables and the
 *     state transitions inside one frame are libmad's.
 *   - The LAME tag is only honoured when its encoder string starts "LAME".
 *     Rockbox reads the delay/padding bytes unconditionally after a bounds
 *     check; a Xing header written by something that is not LAME would then
 *     have its TOC bytes read as timing. Requiring the string is the
 *     difference between carrying the encoder's own timing data and
 *     inventing one (§11.8).
 *   - `-Wconversion` casts are added where the port crosses libmad's `int`/
 *     `unsigned` boundaries; no arithmetic changes.
 *
 * Constraints this port inherits from the design and answers in code:
 * integer samples throughout (§11.4: there is no float and no divide — the
 * build refuses the object if a helper for either appears), no recursion
 * (§13.5), no heap (§13.6: the caller owns the whole struct), fixed-width
 * types at the boundary (§13.7).
 */

#include "den_mp3.h"

#include <stddef.h>

/* The pinned compiler is freestanding and its include directory has no
 * limits.h; these two are the values libmad's bit code assumes. */
#define CHAR_BIT 8
#ifndef INT_MAX
#define INT_MAX 0x7fffffff
#endif

/* --- §12.2: the formats layer includes nothing but its own header, and the
 * compiler's freestanding headers. --- */

/* The attributes Rockbox's codeclib.h provides. They are section placement on
 * a target with IRAM; this build has no linker script for that yet, and an
 * empty macro is the honest spelling of "not placed". */
#define MEM_ALIGN_ATTR
#define ICONST_ATTR
#define IBSS_ATTR
#define ICODE_ATTR
#define ICODE_ATTR_MPA_SYNTH
#define ICONST_ATTR_MPA_HUFFMAN

/* libmad's compile-time constants, from stream.h/frame.h. */
#define DENMAD_BUFFER_GUARD 8
#define DENMAD_BUFFER_MDLEN (511 + 2048 + DENMAD_BUFFER_GUARD)

#define DENMAD_OPTION_IGNORECRC 0x0001
#define DENMAD_RECOVERABLE(error) ((error) & 0xff00)

#define DENMAD_FLAG_NPRIVATE_III 0x0007
#define DENMAD_FLAG_INCOMPLETE 0x0008
#define DENMAD_FLAG_PROTECTION 0x0010
#define DENMAD_FLAG_COPYRIGHT 0x0020
#define DENMAD_FLAG_ORIGINAL 0x0040
#define DENMAD_FLAG_PADDING 0x0080
#define DENMAD_FLAG_I_STEREO 0x0100
#define DENMAD_FLAG_MS_STEREO 0x0200
#define DENMAD_FLAG_FREEFORMAT 0x0400
#define DENMAD_FLAG_LSF_EXT 0x1000
#define DENMAD_FLAG_MC_EXT 0x2000
#define DENMAD_FLAG_MPEG_2_5_EXT 0x4000

#define DENMAD_PRIVATE_HEADER 0x0100
#define DENMAD_PRIVATE_III 0x001f

#define DENMAD_NCHANNELS(header) ((header)->mode ? 2 : 1)
#define DENMAD_NSBSAMPLES(header) \
    (((header)->layer == DENMAD_LAYER_I) ? 12 : \
     ((((header)->layer == DENMAD_LAYER_III) && \
       ((header)->flags & DENMAD_FLAG_LSF_EXT)) ? 18 : 36))

/* --- fixed.h, with the FPM_64BIT + OPT_ACCURACY arithmetic --------------- */

#define DENMAD_F_FRACBITS 28

#define DENMAD_F(x) ((den_mad_fixed_t)(x##L))
#define DENMAD_F_MIN ((den_mad_fixed_t) - 0x80000000L)
#define DENMAD_F_MAX ((den_mad_fixed_t) + 0x7fffffffL)
#define DENMAD_F_ONE DENMAD_F(0x10000000)

#define den_mad_f_intpart(x) ((x) >> DENMAD_F_FRACBITS)
#define den_mad_f_fromint(x) ((x) << DENMAD_F_FRACBITS)
#define den_mad_f_add(x, y) ((x) + (y))
#define den_mad_f_sub(x, y) ((x) - (y))

#define DENMAD_F_SCALEBITS DENMAD_F_FRACBITS

/* The one arithmetic decision of the port. FPM_64BIT with OPT_ACCURACY:
 * a 64-bit product rounded at bit 27, which is what FPM_ARM's smull sequence
 * computes on the device. The shift of a negative value is arithmetic on
 * both compilers this repository builds with (§13.11) and is upstream's own
 * expression. */
#define den_mad_f_mul(x, y) \
    ((den_mad_fixed_t)((((den_mad_fixed64_t)(x) * (y)) + \
                        (1L << (DENMAD_F_SCALEBITS - 1))) >> DENMAD_F_SCALEBITS))

/* fixed.h's default accumulate macros, which are what FPM_64BIT selects:
 * every product is rounded to the scale in force and summed in 32 bits. */
#define DENMAD_F_ML0(hi, lo, x, y) ((lo) = den_mad_f_mul((x), (y)))
#define DENMAD_F_MLA(hi, lo, x, y) ((lo) += den_mad_f_mul((x), (y)))
#define DENMAD_F_MLN(hi, lo) ((lo) = -(lo))
#define DENMAD_F_MLZ(hi, lo) ((void)(hi), (den_mad_fixed_t)(lo))

/* --- huffman.h's table shapes ------------------------------------------- */

union den_mad_huffquad
{
    struct
    {
        unsigned short final : 1;
        unsigned short bits : 3;
        unsigned short offset : 12;
    } ptr;
    struct
    {
        unsigned short final : 1;
        unsigned short hlen : 3;
        unsigned short v : 1;
        unsigned short w : 1;
        unsigned short x : 1;
        unsigned short y : 1;
    } value;
    unsigned short final : 1;
};

union den_mad_huffpair
{
    struct
    {
        unsigned short final : 1;
        unsigned short bits : 3;
        unsigned short offset : 12;
    } ptr;
    struct
    {
        unsigned short final : 1;
        unsigned short hlen : 3;
        unsigned short x : 4;
        unsigned short y : 4;
    } value;
    unsigned short final : 1;
};

struct den_mad_hufftable
{
    union den_mad_huffpair const *table;
    unsigned short linbits;
    unsigned short startbits;
};

/* --- the bounded memory helpers (no libc, §13.6) ------------------------- */

static void den_mad_memcpy(void *dst, void const *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned char const *s = (unsigned char const *)src;
    size_t i;

    for (i = 0; i < n; ++i)
    {
        d[i] = s[i];
    }
}

static void den_mad_memmove(void *dst, void const *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned char const *s = (unsigned char const *)src;
    size_t i;

    if (d == s || n == 0u)
    {
        return;
    }
    if (d < s)
    {
        for (i = 0; i < n; ++i)
        {
            d[i] = s[i];
        }
    }
    else
    {
        for (i = n; i > 0u; --i)
        {
            d[i - 1u] = s[i - 1u];
        }
    }
}

static void den_mad_memset(void *dst, int value, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    size_t i;

    for (i = 0; i < n; ++i)
    {
        d[i] = (unsigned char)value;
    }
}

#define memcpy den_mad_memcpy
#define memmove den_mad_memmove
#define memset den_mad_memset

/* libmad is built with NDEBUG; the assert in layer3.c guards a buffer bound
 * the caller-owned main_data already satisfies by construction. */
#define assert(x) ((void)0)
#define den_mad_bit_finish(b) ((void)0)

/* --- the byte swap bit.c needs ------------------------------------------ */

static uint32_t den_mad_betoh32(uint32_t x)
{
    return ((x & 0x000000ffu) << 24) | ((x & 0x0000ff00u) << 8) |
           ((x & 0x00ff0000u) >> 8) | ((x & 0xff000000u) >> 24);
}

/* --- the frame length, without a runtime divide ------------------------- */

/* frame.c's `slots_per_frame * bitrate / samplerate`. Every accepted rate is a
 * literal here, so the pinned compiler's constant-division sequence replaces
 * `__aeabi_uidiv`; a rate outside the three was refused before this ran. */
static uint32_t den_mad_frame_bytes(uint32_t bitrate, uint32_t samplerate,
                                    unsigned int pad_slot)
{
    uint32_t slots = 144u * bitrate;

    switch (samplerate)
    {
    case 32000u:
        return (slots / 32000u) + pad_slot;
    case 44100u:
        return (slots / 44100u) + pad_slot;
    case 48000u:
        return (slots / 48000u) + pad_slot;
    default:
        return 0u;
    }
}

/* --- the carried library's cross-file prototypes ------------------------ */

static void den_mad_bit_init(struct den_mad_bitptr *, unsigned char const *);
static unsigned int den_mad_bit_length(struct den_mad_bitptr const *,
                                       struct den_mad_bitptr const *);
static unsigned char const *den_mad_bit_nextbyte(struct den_mad_bitptr const *);
static void den_mad_bit_skip(struct den_mad_bitptr *, unsigned int);
static uint32_t den_mad_bit_read(struct den_mad_bitptr *, unsigned int);
static unsigned short den_mad_bit_crc(struct den_mad_bitptr, unsigned int,
                                      unsigned short);

static void den_mad_stream_init(struct den_mad_stream *);
static void den_mad_stream_buffer(struct den_mad_stream *,
                                  unsigned char const *, unsigned long);
static int den_mad_stream_sync(struct den_mad_stream *);

static void den_mad_header_init(struct den_mad_header *);
static int den_mad_header_decode(struct den_mad_header *,
                                 struct den_mad_stream *);
static void den_mad_frame_init(struct den_mad_frame *);
static int den_mad_frame_decode(struct den_mad_frame *,
                                struct den_mad_stream *);
static void den_mad_frame_mute(struct den_mad_frame *);

static int den_mad_layer_III(struct den_mad_stream *, struct den_mad_frame *);

static void den_mad_synth_init(struct den_mad_synth *);
static void den_mad_synth_mute(struct den_mad_synth *);
static void den_mad_synth_frame(struct den_mad_synth *,
                                struct den_mad_frame const *);

/* The Huffman tables, defined in huffman.c below and consumed by layer3.c. */
static union den_mad_huffquad const *const den_mad_huff_quad_table[2];
static struct den_mad_hufftable const den_mad_huff_pair_table[32];


/* ===== bit.c, ported ===== */

/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

# ifdef HAVE_CONFIG_H
# endif


# ifdef HAVE_LIMITS_H
# else
#  undef  CHAR_BIT
#  define CHAR_BIT  8
# endif


/*
 * This is the lookup table for computing the CRC-check word.
 * As described in section 2.4.3.1 and depicted in Figure A.9
 * of ISO/IEC 11172-3, the generator polynomial is:
 *
 * G(X) = X^16 + X^15 + X^2 + 1
 */
static
unsigned short const crc_table[256] = {
  0x0000, 0x8005, 0x800f, 0x000a, 0x801b, 0x001e, 0x0014, 0x8011,
  0x8033, 0x0036, 0x003c, 0x8039, 0x0028, 0x802d, 0x8027, 0x0022,
  0x8063, 0x0066, 0x006c, 0x8069, 0x0078, 0x807d, 0x8077, 0x0072,
  0x0050, 0x8055, 0x805f, 0x005a, 0x804b, 0x004e, 0x0044, 0x8041,
  0x80c3, 0x00c6, 0x00cc, 0x80c9, 0x00d8, 0x80dd, 0x80d7, 0x00d2,
  0x00f0, 0x80f5, 0x80ff, 0x00fa, 0x80eb, 0x00ee, 0x00e4, 0x80e1,
  0x00a0, 0x80a5, 0x80af, 0x00aa, 0x80bb, 0x00be, 0x00b4, 0x80b1,
  0x8093, 0x0096, 0x009c, 0x8099, 0x0088, 0x808d, 0x8087, 0x0082,

  0x8183, 0x0186, 0x018c, 0x8189, 0x0198, 0x819d, 0x8197, 0x0192,
  0x01b0, 0x81b5, 0x81bf, 0x01ba, 0x81ab, 0x01ae, 0x01a4, 0x81a1,
  0x01e0, 0x81e5, 0x81ef, 0x01ea, 0x81fb, 0x01fe, 0x01f4, 0x81f1,
  0x81d3, 0x01d6, 0x01dc, 0x81d9, 0x01c8, 0x81cd, 0x81c7, 0x01c2,
  0x0140, 0x8145, 0x814f, 0x014a, 0x815b, 0x015e, 0x0154, 0x8151,
  0x8173, 0x0176, 0x017c, 0x8179, 0x0168, 0x816d, 0x8167, 0x0162,
  0x8123, 0x0126, 0x012c, 0x8129, 0x0138, 0x813d, 0x8137, 0x0132,
  0x0110, 0x8115, 0x811f, 0x011a, 0x810b, 0x010e, 0x0104, 0x8101,

  0x8303, 0x0306, 0x030c, 0x8309, 0x0318, 0x831d, 0x8317, 0x0312,
  0x0330, 0x8335, 0x833f, 0x033a, 0x832b, 0x032e, 0x0324, 0x8321,
  0x0360, 0x8365, 0x836f, 0x036a, 0x837b, 0x037e, 0x0374, 0x8371,
  0x8353, 0x0356, 0x035c, 0x8359, 0x0348, 0x834d, 0x8347, 0x0342,
  0x03c0, 0x83c5, 0x83cf, 0x03ca, 0x83db, 0x03de, 0x03d4, 0x83d1,
  0x83f3, 0x03f6, 0x03fc, 0x83f9, 0x03e8, 0x83ed, 0x83e7, 0x03e2,
  0x83a3, 0x03a6, 0x03ac, 0x83a9, 0x03b8, 0x83bd, 0x83b7, 0x03b2,
  0x0390, 0x8395, 0x839f, 0x039a, 0x838b, 0x038e, 0x0384, 0x8381,

  0x0280, 0x8285, 0x828f, 0x028a, 0x829b, 0x029e, 0x0294, 0x8291,
  0x82b3, 0x02b6, 0x02bc, 0x82b9, 0x02a8, 0x82ad, 0x82a7, 0x02a2,
  0x82e3, 0x02e6, 0x02ec, 0x82e9, 0x02f8, 0x82fd, 0x82f7, 0x02f2,
  0x02d0, 0x82d5, 0x82df, 0x02da, 0x82cb, 0x02ce, 0x02c4, 0x82c1,
  0x8243, 0x0246, 0x024c, 0x8249, 0x0258, 0x825d, 0x8257, 0x0252,
  0x0270, 0x8275, 0x827f, 0x027a, 0x826b, 0x026e, 0x0264, 0x8261,
  0x0220, 0x8225, 0x822f, 0x022a, 0x823b, 0x023e, 0x0234, 0x8231,
  0x8213, 0x0216, 0x021c, 0x8219, 0x0208, 0x820d, 0x8207, 0x0202
};

# define CRC_POLY  0x8005

#if INT_MAX != 0x7fffffff
#warning current libmad bit handling is optimized for architectures using 32 bit integers
#endif

/*
 * NAME:        bit->init()
 * DESCRIPTION: initialize bit pointer struct
 */
void den_mad_bit_init(struct den_mad_bitptr *bitptr, unsigned char const *byte)
{
  bitptr->ptr     = (uint32_t*)((uintptr_t)byte & ~(uintptr_t)3);
  bitptr->readbit = (uint32_t)(((uintptr_t)byte & 3u) << 3);
}

/*
 * NAME:        bit->length()
 * DESCRIPTION: return number of bits between start and end points
 */
unsigned int den_mad_bit_length(struct den_mad_bitptr const *begin,
                            struct den_mad_bitptr const *end)
{
  return end->readbit - begin->readbit;
}

/* rockbox: not used
unsigned char den_mad_bit_bitsleft(struct den_mad_bitptr const *bitptr)
{
  return 8 - (bitptr->readbit & 7);
}
*/

/*
 * NAME:        bit->nextbyte()
 * DESCRIPTION: return pointer to next unprocessed byte
 */
unsigned char const *den_mad_bit_nextbyte(struct den_mad_bitptr const *bitptr)
{
  return (unsigned char const*)bitptr->ptr + ((bitptr->readbit + 7) >> 3);
}

/*
 * NAME:        bit->skip()
 * DESCRIPTION: advance bit pointer
 */
void den_mad_bit_skip(struct den_mad_bitptr *bitptr, unsigned int len)
{
  bitptr->readbit += len;
}

/*
 * NAME:        bit->read()
 * DESCRIPTION: read an arbitrary number of bits and return their UIMSBF value
 */

uint32_t den_mad_bit_read(struct den_mad_bitptr *bitptr, unsigned int len) ICODE_ATTR;
uint32_t den_mad_bit_read(struct den_mad_bitptr *bitptr, unsigned int len)
{
  uint32_t *curr = &bitptr->ptr[bitptr->readbit>>5];

  if(len)
  {
    uint32_t r = den_mad_betoh32(curr[0]) << (bitptr->readbit & 31);

    if((bitptr->readbit & 31) + len > 32)
      r += den_mad_betoh32(curr[1]) >> (-bitptr->readbit & 31);

    bitptr->readbit += len;
    return r >> (32 - len);
  }

  return 0;
}

# if 0 /* rockbox: not used */
/*
 * NAME:        bit->write()
 * DESCRIPTION: write an arbitrary number of bits
 */
void den_mad_bit_write(struct den_mad_bitptr *bitptr, unsigned int len,
                   uint32_t value)
{
  unsigned char *ptr;

  ptr = (unsigned char *) bitptr->byte;

  /* ... */
}
# endif

/*
 * NAME:        bit->crc()
 * DESCRIPTION: compute CRC-check word
 */
unsigned short den_mad_bit_crc(struct den_mad_bitptr bitptr, unsigned int len,
                           unsigned short init)
{
  register unsigned int crc;

  for (crc = init; len >= 32; len -= 32) {
    register uint32_t data;

    data = den_mad_bit_read(&bitptr, 32);

    crc = (crc << 8) ^ crc_table[((crc >> 8) ^ (data >> 24)) & 0xff];
    crc = (crc << 8) ^ crc_table[((crc >> 8) ^ (data >> 16)) & 0xff];
    crc = (crc << 8) ^ crc_table[((crc >> 8) ^ (data >>  8)) & 0xff];
    crc = (crc << 8) ^ crc_table[((crc >> 8) ^ (data >>  0)) & 0xff];
  }

  switch (len / 8) {
  case 3: crc = (crc << 8) ^
            crc_table[((crc >> 8) ^ den_mad_bit_read(&bitptr, 8)) & 0xff];
    /* fall through */
  case 2: crc = (crc << 8) ^
            crc_table[((crc >> 8) ^ den_mad_bit_read(&bitptr, 8)) & 0xff];
    /* fall through */
  case 1: crc = (crc << 8) ^
            crc_table[((crc >> 8) ^ den_mad_bit_read(&bitptr, 8)) & 0xff];

  len %= 8;

  case 0: break;
  }

  while (len--) {
    register unsigned int msb;

    msb = den_mad_bit_read(&bitptr, 1) ^ (crc >> 15);

    crc <<= 1;
    if (msb & 1)
      crc ^= CRC_POLY;
  }

  return crc & 0xffff;
}


/* ===== huffman.c, ported ===== */

/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

# ifdef HAVE_CONFIG_H
# endif



/*
 * These are the Huffman code words for Layer III.
 * The data for these tables are derived from Table B.7 of ISO/IEC 11172-3.
 *
 * These tables support decoding up to 4 Huffman code bits at a time.
 */

# if defined(__GNUC__) ||  \
    (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901)
#  define PTR(offs, bits)       { .ptr   = { 0, bits, offs       } }
#  define V(v, w, x, y, hlen)   { .value = { 1, hlen, v, w, x, y } }
# else
#  define PTR(offs, bits)       { { 0, bits, offs } }
#  if defined(WORDS_BIGENDIAN)
#   define V(v, w, x, y, hlen)  { { 1, hlen, (v << 11) | (w << 10) |  \
                                             (x <<  9) | (y <<  8) } }
#  else
#   define V(v, w, x, y, hlen)  { { 1, hlen, (v <<  0) | (w <<  1) |  \
                                             (x <<  2) | (y <<  3) } }
#  endif
# endif

static
union den_mad_huffquad const hufftabA[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 2),
  /* 0001 */ PTR(20, 2),
  /* 0010 */ PTR(24, 1),
  /* 0011 */ PTR(26, 1),
  /* 0100 */ V(0, 0, 1, 0, 4),
  /* 0101 */ V(0, 0, 0, 1, 4),
  /* 0110 */ V(0, 1, 0, 0, 4),
  /* 0111 */ V(1, 0, 0, 0, 4),
  /* 1000 */ V(0, 0, 0, 0, 1),
  /* 1001 */ V(0, 0, 0, 0, 1),
  /* 1010 */ V(0, 0, 0, 0, 1),
  /* 1011 */ V(0, 0, 0, 0, 1),
  /* 1100 */ V(0, 0, 0, 0, 1),
  /* 1101 */ V(0, 0, 0, 0, 1),
  /* 1110 */ V(0, 0, 0, 0, 1),
  /* 1111 */ V(0, 0, 0, 0, 1),

  /* 0000 ... */
  /* 00   */ V(1, 0, 1, 1, 2),  /* 16 */
  /* 01   */ V(1, 1, 1, 1, 2),
  /* 10   */ V(1, 1, 0, 1, 2),
  /* 11   */ V(1, 1, 1, 0, 2),

  /* 0001 ... */
  /* 00   */ V(0, 1, 1, 1, 2),  /* 20 */
  /* 01   */ V(0, 1, 0, 1, 2),
  /* 10   */ V(1, 0, 0, 1, 1),
  /* 11   */ V(1, 0, 0, 1, 1),

  /* 0010 ... */
  /* 0    */ V(0, 1, 1, 0, 1),  /* 24 */
  /* 1    */ V(0, 0, 1, 1, 1),

  /* 0011 ... */
  /* 0    */ V(1, 0, 1, 0, 1),  /* 26 */
  /* 1    */ V(1, 1, 0, 0, 1)
};

static
union den_mad_huffquad const hufftabB[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ V(1, 1, 1, 1, 4),
  /* 0001 */ V(1, 1, 1, 0, 4),
  /* 0010 */ V(1, 1, 0, 1, 4),
  /* 0011 */ V(1, 1, 0, 0, 4),
  /* 0100 */ V(1, 0, 1, 1, 4),
  /* 0101 */ V(1, 0, 1, 0, 4),
  /* 0110 */ V(1, 0, 0, 1, 4),
  /* 0111 */ V(1, 0, 0, 0, 4),
  /* 1000 */ V(0, 1, 1, 1, 4),
  /* 1001 */ V(0, 1, 1, 0, 4),
  /* 1010 */ V(0, 1, 0, 1, 4),
  /* 1011 */ V(0, 1, 0, 0, 4),
  /* 1100 */ V(0, 0, 1, 1, 4),
  /* 1101 */ V(0, 0, 1, 0, 4),
  /* 1110 */ V(0, 0, 0, 1, 4),
  /* 1111 */ V(0, 0, 0, 0, 4)
};

# undef V
# undef PTR

# if defined(__GNUC__) ||  \
    (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901)
#  define PTR(offs, bits)       { .ptr   = { 0, bits, offs } }
#  define V(x, y, hlen)         { .value = { 1, hlen, x, y } }
# else
#  define PTR(offs, bits)       { { 0, bits, offs } }
#  if defined(WORDS_BIGENDIAN)
#   define V(x, y, hlen)        { { 1, hlen, (x << 8) | (y << 4) } }
#  else
#   define V(x, y, hlen)        { { 1, hlen, (x << 0) | (y << 4) } }
#  endif
# endif

static
union den_mad_huffpair const hufftab0[] ICONST_ATTR_MPA_HUFFMAN = {
  /*      */ V(0, 0, 0)
};

static
union den_mad_huffpair const hufftab1[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 000  */ V(1, 1, 3),
  /* 001  */ V(0, 1, 3),
  /* 010  */ V(1, 0, 2),
  /* 011  */ V(1, 0, 2),
  /* 100  */ V(0, 0, 1),
  /* 101  */ V(0, 0, 1),
  /* 110  */ V(0, 0, 1),
  /* 111  */ V(0, 0, 1)
};

static
union den_mad_huffpair const hufftab2[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 000  */ PTR(8, 3),
  /* 001  */ V(1, 1, 3),
  /* 010  */ V(0, 1, 3),
  /* 011  */ V(1, 0, 3),
  /* 100  */ V(0, 0, 1),
  /* 101  */ V(0, 0, 1),
  /* 110  */ V(0, 0, 1),
  /* 111  */ V(0, 0, 1),

  /* 000 ... */
  /* 000  */ V(2, 2, 3),        /* 8 */
  /* 001  */ V(0, 2, 3),
  /* 010  */ V(1, 2, 2),
  /* 011  */ V(1, 2, 2),
  /* 100  */ V(2, 1, 2),
  /* 101  */ V(2, 1, 2),
  /* 110  */ V(2, 0, 2),
  /* 111  */ V(2, 0, 2)
};

static
union den_mad_huffpair const hufftab3[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 000  */ PTR(8, 3),
  /* 001  */ V(1, 0, 3),
  /* 010  */ V(1, 1, 2),
  /* 011  */ V(1, 1, 2),
  /* 100  */ V(0, 1, 2),
  /* 101  */ V(0, 1, 2),
  /* 110  */ V(0, 0, 2),
  /* 111  */ V(0, 0, 2),

  /* 000 ... */
  /* 000  */ V(2, 2, 3),        /* 8 */
  /* 001  */ V(0, 2, 3),
  /* 010  */ V(1, 2, 2),
  /* 011  */ V(1, 2, 2),
  /* 100  */ V(2, 1, 2),
  /* 101  */ V(2, 1, 2),
  /* 110  */ V(2, 0, 2),
  /* 111  */ V(2, 0, 2)
};

static
union den_mad_huffpair const hufftab5[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 000  */ PTR(8, 4),
  /* 001  */ V(1, 1, 3),
  /* 010  */ V(0, 1, 3),
  /* 011  */ V(1, 0, 3),
  /* 100  */ V(0, 0, 1),
  /* 101  */ V(0, 0, 1),
  /* 110  */ V(0, 0, 1),
  /* 111  */ V(0, 0, 1),

  /* 000 ... */
  /* 0000 */ PTR(24, 1),        /* 8 */
  /* 0001 */ V(3, 2, 4),
  /* 0010 */ V(3, 1, 3),
  /* 0011 */ V(3, 1, 3),
  /* 0100 */ V(1, 3, 4),
  /* 0101 */ V(0, 3, 4),
  /* 0110 */ V(3, 0, 4),
  /* 0111 */ V(2, 2, 4),
  /* 1000 */ V(1, 2, 3),
  /* 1001 */ V(1, 2, 3),
  /* 1010 */ V(2, 1, 3),
  /* 1011 */ V(2, 1, 3),
  /* 1100 */ V(0, 2, 3),
  /* 1101 */ V(0, 2, 3),
  /* 1110 */ V(2, 0, 3),
  /* 1111 */ V(2, 0, 3),

  /* 000 0000 ... */
  /* 0    */ V(3, 3, 1),        /* 24 */
  /* 1    */ V(2, 3, 1)
};

static
union den_mad_huffpair const hufftab6[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 3),
  /* 0001 */ PTR(24, 1),
  /* 0010 */ PTR(26, 1),
  /* 0011 */ V(1, 2, 4),
  /* 0100 */ V(2, 1, 4),
  /* 0101 */ V(2, 0, 4),
  /* 0110 */ V(0, 1, 3),
  /* 0111 */ V(0, 1, 3),
  /* 1000 */ V(1, 1, 2),
  /* 1001 */ V(1, 1, 2),
  /* 1010 */ V(1, 1, 2),
  /* 1011 */ V(1, 1, 2),
  /* 1100 */ V(1, 0, 3),
  /* 1101 */ V(1, 0, 3),
  /* 1110 */ V(0, 0, 3),
  /* 1111 */ V(0, 0, 3),

  /* 0000 ... */
  /* 000  */ V(3, 3, 3),        /* 16 */
  /* 001  */ V(0, 3, 3),
  /* 010  */ V(2, 3, 2),
  /* 011  */ V(2, 3, 2),
  /* 100  */ V(3, 2, 2),
  /* 101  */ V(3, 2, 2),
  /* 110  */ V(3, 0, 2),
  /* 111  */ V(3, 0, 2),

  /* 0001 ... */
  /* 0    */ V(1, 3, 1),        /* 24 */
  /* 1    */ V(3, 1, 1),

  /* 0010 ... */
  /* 0    */ V(2, 2, 1),        /* 26 */
  /* 1    */ V(0, 2, 1)
};

static
union den_mad_huffpair const hufftab7[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 2),
  /* 0011 */ V(1, 1, 4),
  /* 0100 */ V(0, 1, 3),
  /* 0101 */ V(0, 1, 3),
  /* 0110 */ V(1, 0, 3),
  /* 0111 */ V(1, 0, 3),
  /* 1000 */ V(0, 0, 1),
  /* 1001 */ V(0, 0, 1),
  /* 1010 */ V(0, 0, 1),
  /* 1011 */ V(0, 0, 1),
  /* 1100 */ V(0, 0, 1),
  /* 1101 */ V(0, 0, 1),
  /* 1110 */ V(0, 0, 1),
  /* 1111 */ V(0, 0, 1),

  /* 0000 ... */
  /* 0000 */ PTR(52, 2),        /* 16 */
  /* 0001 */ PTR(56, 1),
  /* 0010 */ PTR(58, 1),
  /* 0011 */ V(1, 5, 4),
  /* 0100 */ V(5, 1, 4),
  /* 0101 */ PTR(60, 1),
  /* 0110 */ V(5, 0, 4),
  /* 0111 */ PTR(62, 1),
  /* 1000 */ V(2, 4, 4),
  /* 1001 */ V(4, 2, 4),
  /* 1010 */ V(1, 4, 3),
  /* 1011 */ V(1, 4, 3),
  /* 1100 */ V(4, 1, 3),
  /* 1101 */ V(4, 1, 3),
  /* 1110 */ V(4, 0, 3),
  /* 1111 */ V(4, 0, 3),

  /* 0001 ... */
  /* 0000 */ V(0, 4, 4),        /* 32 */
  /* 0001 */ V(2, 3, 4),
  /* 0010 */ V(3, 2, 4),
  /* 0011 */ V(0, 3, 4),
  /* 0100 */ V(1, 3, 3),
  /* 0101 */ V(1, 3, 3),
  /* 0110 */ V(3, 1, 3),
  /* 0111 */ V(3, 1, 3),
  /* 1000 */ V(3, 0, 3),
  /* 1001 */ V(3, 0, 3),
  /* 1010 */ V(2, 2, 3),
  /* 1011 */ V(2, 2, 3),
  /* 1100 */ V(1, 2, 2),
  /* 1101 */ V(1, 2, 2),
  /* 1110 */ V(1, 2, 2),
  /* 1111 */ V(1, 2, 2),

  /* 0010 ... */
  /* 00   */ V(2, 1, 1),        /* 48 */
  /* 01   */ V(2, 1, 1),
  /* 10   */ V(0, 2, 2),
  /* 11   */ V(2, 0, 2),

  /* 0000 0000 ... */
  /* 00   */ V(5, 5, 2),        /* 52 */
  /* 01   */ V(4, 5, 2),
  /* 10   */ V(5, 4, 2),
  /* 11   */ V(5, 3, 2),

  /* 0000 0001 ... */
  /* 0    */ V(3, 5, 1),        /* 56 */
  /* 1    */ V(4, 4, 1),

  /* 0000 0010 ... */
  /* 0    */ V(2, 5, 1),        /* 58 */
  /* 1    */ V(5, 2, 1),

  /* 0000 0101 ... */
  /* 0    */ V(0, 5, 1),        /* 60 */
  /* 1    */ V(3, 4, 1),

  /* 0000 0111 ... */
  /* 0    */ V(4, 3, 1),        /* 62 */
  /* 1    */ V(3, 3, 1)
};

# if 0
/* this version saves 8 entries (16 bytes) at the expense of
   an extra lookup in 4 out of 36 cases */
static
union den_mad_huffpair const hufftab8[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 2),
  /* 0010 */ V(1, 2, 4),
  /* 0011 */ V(2, 1, 4),
  /* 0100 */ V(1, 1, 2),
  /* 0101 */ V(1, 1, 2),
  /* 0110 */ V(1, 1, 2),
  /* 0111 */ V(1, 1, 2),
  /* 1000 */ V(0, 1, 3),
  /* 1001 */ V(0, 1, 3),
  /* 1010 */ V(1, 0, 3),
  /* 1011 */ V(1, 0, 3),
  /* 1100 */ V(0, 0, 2),
  /* 1101 */ V(0, 0, 2),
  /* 1110 */ V(0, 0, 2),
  /* 1111 */ V(0, 0, 2),

  /* 0000 ... */
  /* 0000 */ PTR(36, 3),        /* 16 */
  /* 0001 */ PTR(44, 2),
  /* 0010 */ PTR(48, 1),
  /* 0011 */ V(1, 5, 4),
  /* 0100 */ V(5, 1, 4),
  /* 0101 */ PTR(50, 1),
  /* 0110 */ PTR(52, 1),
  /* 0111 */ V(2, 4, 4),
  /* 1000 */ V(4, 2, 4),
  /* 1001 */ V(1, 4, 4),
  /* 1010 */ V(4, 1, 3),
  /* 1011 */ V(4, 1, 3),
  /* 1100 */ V(0, 4, 4),
  /* 1101 */ V(4, 0, 4),
  /* 1110 */ V(2, 3, 4),
  /* 1111 */ V(3, 2, 4),

  /* 0001 ... */
  /* 00   */ PTR(54, 2),        /* 32 */
  /* 01   */ V(2, 2, 2),
  /* 10   */ V(0, 2, 2),
  /* 11   */ V(2, 0, 2),

  /* 0000 0000 ... */
  /* 000  */ V(5, 5, 3),        /* 36 */
  /* 001  */ V(5, 4, 3),
  /* 010  */ V(4, 5, 2),
  /* 011  */ V(4, 5, 2),
  /* 100  */ V(5, 3, 1),
  /* 101  */ V(5, 3, 1),
  /* 110  */ V(5, 3, 1),
  /* 111  */ V(5, 3, 1),

  /* 0000 0001 ... */
  /* 00   */ V(3, 5, 2),        /* 44 */
  /* 01   */ V(4, 4, 2),
  /* 10   */ V(2, 5, 1),
  /* 11   */ V(2, 5, 1),

  /* 0000 0010 ... */
  /* 0    */ V(5, 2, 1),        /* 48 */
  /* 1    */ V(0, 5, 1),

  /* 0000 0101 ... */
  /* 0    */ V(3, 4, 1),        /* 50 */
  /* 1    */ V(4, 3, 1),

  /* 0000 0110 ... */
  /* 0    */ V(5, 0, 1),        /* 52 */
  /* 1    */ V(3, 3, 1),

  /* 0001 00 ... */
  /* 00   */ V(1, 3, 2),        /* 54 */
  /* 01   */ V(3, 1, 2),
  /* 10   */ V(0, 3, 2),
  /* 11   */ V(3, 0, 2),
};
# else
static
union den_mad_huffpair const hufftab8[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ V(1, 2, 4),
  /* 0011 */ V(2, 1, 4),
  /* 0100 */ V(1, 1, 2),
  /* 0101 */ V(1, 1, 2),
  /* 0110 */ V(1, 1, 2),
  /* 0111 */ V(1, 1, 2),
  /* 1000 */ V(0, 1, 3),
  /* 1001 */ V(0, 1, 3),
  /* 1010 */ V(1, 0, 3),
  /* 1011 */ V(1, 0, 3),
  /* 1100 */ V(0, 0, 2),
  /* 1101 */ V(0, 0, 2),
  /* 1110 */ V(0, 0, 2),
  /* 1111 */ V(0, 0, 2),

  /* 0000 ... */
  /* 0000 */ PTR(48, 3),        /* 16 */
  /* 0001 */ PTR(56, 2),
  /* 0010 */ PTR(60, 1),
  /* 0011 */ V(1, 5, 4),
  /* 0100 */ V(5, 1, 4),
  /* 0101 */ PTR(62, 1),
  /* 0110 */ PTR(64, 1),
  /* 0111 */ V(2, 4, 4),
  /* 1000 */ V(4, 2, 4),
  /* 1001 */ V(1, 4, 4),
  /* 1010 */ V(4, 1, 3),
  /* 1011 */ V(4, 1, 3),
  /* 1100 */ V(0, 4, 4),
  /* 1101 */ V(4, 0, 4),
  /* 1110 */ V(2, 3, 4),
  /* 1111 */ V(3, 2, 4),

  /* 0001 ... */
  /* 0000 */ V(1, 3, 4),        /* 32 */
  /* 0001 */ V(3, 1, 4),
  /* 0010 */ V(0, 3, 4),
  /* 0011 */ V(3, 0, 4),
  /* 0100 */ V(2, 2, 2),
  /* 0101 */ V(2, 2, 2),
  /* 0110 */ V(2, 2, 2),
  /* 0111 */ V(2, 2, 2),
  /* 1000 */ V(0, 2, 2),
  /* 1001 */ V(0, 2, 2),
  /* 1010 */ V(0, 2, 2),
  /* 1011 */ V(0, 2, 2),
  /* 1100 */ V(2, 0, 2),
  /* 1101 */ V(2, 0, 2),
  /* 1110 */ V(2, 0, 2),
  /* 1111 */ V(2, 0, 2),

  /* 0000 0000 ... */
  /* 000  */ V(5, 5, 3),        /* 48 */
  /* 001  */ V(5, 4, 3),
  /* 010  */ V(4, 5, 2),
  /* 011  */ V(4, 5, 2),
  /* 100  */ V(5, 3, 1),
  /* 101  */ V(5, 3, 1),
  /* 110  */ V(5, 3, 1),
  /* 111  */ V(5, 3, 1),

  /* 0000 0001 ... */
  /* 00   */ V(3, 5, 2),        /* 56 */
  /* 01   */ V(4, 4, 2),
  /* 10   */ V(2, 5, 1),
  /* 11   */ V(2, 5, 1),

  /* 0000 0010 ... */
  /* 0    */ V(5, 2, 1),        /* 60 */
  /* 1    */ V(0, 5, 1),

  /* 0000 0101 ... */
  /* 0    */ V(3, 4, 1),        /* 62 */
  /* 1    */ V(4, 3, 1),

  /* 0000 0110 ... */
  /* 0    */ V(5, 0, 1),        /* 64 */
  /* 1    */ V(3, 3, 1)
};
# endif

static
union den_mad_huffpair const hufftab9[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 3),
  /* 0010 */ PTR(40, 2),
  /* 0011 */ PTR(44, 2),
  /* 0100 */ PTR(48, 1),
  /* 0101 */ V(1, 2, 4),
  /* 0110 */ V(2, 1, 4),
  /* 0111 */ V(2, 0, 4),
  /* 1000 */ V(1, 1, 3),
  /* 1001 */ V(1, 1, 3),
  /* 1010 */ V(0, 1, 3),
  /* 1011 */ V(0, 1, 3),
  /* 1100 */ V(1, 0, 3),
  /* 1101 */ V(1, 0, 3),
  /* 1110 */ V(0, 0, 3),
  /* 1111 */ V(0, 0, 3),

  /* 0000 ... */
  /* 0000 */ PTR(50, 1),        /* 16 */
  /* 0001 */ V(3, 5, 4),
  /* 0010 */ V(5, 3, 4),
  /* 0011 */ PTR(52, 1),
  /* 0100 */ V(4, 4, 4),
  /* 0101 */ V(2, 5, 4),
  /* 0110 */ V(5, 2, 4),
  /* 0111 */ V(1, 5, 4),
  /* 1000 */ V(5, 1, 3),
  /* 1001 */ V(5, 1, 3),
  /* 1010 */ V(3, 4, 3),
  /* 1011 */ V(3, 4, 3),
  /* 1100 */ V(4, 3, 3),
  /* 1101 */ V(4, 3, 3),
  /* 1110 */ V(5, 0, 4),
  /* 1111 */ V(0, 4, 4),

  /* 0001 ... */
  /* 000  */ V(2, 4, 3),        /* 32 */
  /* 001  */ V(4, 2, 3),
  /* 010  */ V(3, 3, 3),
  /* 011  */ V(4, 0, 3),
  /* 100  */ V(1, 4, 2),
  /* 101  */ V(1, 4, 2),
  /* 110  */ V(4, 1, 2),
  /* 111  */ V(4, 1, 2),

  /* 0010 ... */
  /* 00   */ V(2, 3, 2),        /* 40 */
  /* 01   */ V(3, 2, 2),
  /* 10   */ V(1, 3, 1),
  /* 11   */ V(1, 3, 1),

  /* 0011 ... */
  /* 00   */ V(3, 1, 1),        /* 44 */
  /* 01   */ V(3, 1, 1),
  /* 10   */ V(0, 3, 2),
  /* 11   */ V(3, 0, 2),

  /* 0100 ... */
  /* 0    */ V(2, 2, 1),        /* 48 */
  /* 1    */ V(0, 2, 1),

  /* 0000 0000 ... */
  /* 0    */ V(5, 5, 1),        /* 50 */
  /* 1    */ V(4, 5, 1),

  /* 0000 0011 ... */
  /* 0    */ V(5, 4, 1),        /* 52 */
  /* 1    */ V(0, 5, 1)
};

static
union den_mad_huffpair const hufftab10[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 2),
  /* 0011 */ V(1, 1, 4),
  /* 0100 */ V(0, 1, 3),
  /* 0101 */ V(0, 1, 3),
  /* 0110 */ V(1, 0, 3),
  /* 0111 */ V(1, 0, 3),
  /* 1000 */ V(0, 0, 1),
  /* 1001 */ V(0, 0, 1),
  /* 1010 */ V(0, 0, 1),
  /* 1011 */ V(0, 0, 1),
  /* 1100 */ V(0, 0, 1),
  /* 1101 */ V(0, 0, 1),
  /* 1110 */ V(0, 0, 1),
  /* 1111 */ V(0, 0, 1),

  /* 0000 ... */
  /* 0000 */ PTR(52, 3),        /* 16 */
  /* 0001 */ PTR(60, 2),
  /* 0010 */ PTR(64, 3),
  /* 0011 */ PTR(72, 1),
  /* 0100 */ PTR(74, 2),
  /* 0101 */ PTR(78, 2),
  /* 0110 */ PTR(82, 2),
  /* 0111 */ V(1, 7, 4),
  /* 1000 */ V(7, 1, 4),
  /* 1001 */ PTR(86, 1),
  /* 1010 */ PTR(88, 2),
  /* 1011 */ PTR(92, 2),
  /* 1100 */ V(1, 6, 4),
  /* 1101 */ V(6, 1, 4),
  /* 1110 */ V(6, 0, 4),
  /* 1111 */ PTR(96, 1),

  /* 0001 ... */
  /* 0000 */ PTR(98, 1),        /* 32 */
  /* 0001 */ PTR(100, 1),
  /* 0010 */ V(1, 4, 4),
  /* 0011 */ V(4, 1, 4),
  /* 0100 */ V(4, 0, 4),
  /* 0101 */ V(2, 3, 4),
  /* 0110 */ V(3, 2, 4),
  /* 0111 */ V(0, 3, 4),
  /* 1000 */ V(1, 3, 3),
  /* 1001 */ V(1, 3, 3),
  /* 1010 */ V(3, 1, 3),
  /* 1011 */ V(3, 1, 3),
  /* 1100 */ V(3, 0, 3),
  /* 1101 */ V(3, 0, 3),
  /* 1110 */ V(2, 2, 3),
  /* 1111 */ V(2, 2, 3),

  /* 0010 ... */
  /* 00   */ V(1, 2, 2),        /* 48 */
  /* 01   */ V(2, 1, 2),
  /* 10   */ V(0, 2, 2),
  /* 11   */ V(2, 0, 2),

  /* 0000 0000 ... */
  /* 000  */ V(7, 7, 3),        /* 52 */
  /* 001  */ V(6, 7, 3),
  /* 010  */ V(7, 6, 3),
  /* 011  */ V(5, 7, 3),
  /* 100  */ V(7, 5, 3),
  /* 101  */ V(6, 6, 3),
  /* 110  */ V(4, 7, 2),
  /* 111  */ V(4, 7, 2),

  /* 0000 0001 ... */
  /* 00   */ V(7, 4, 2),        /* 60 */
  /* 01   */ V(5, 6, 2),
  /* 10   */ V(6, 5, 2),
  /* 11   */ V(3, 7, 2),

  /* 0000 0010 ... */
  /* 000  */ V(7, 3, 2),        /* 64 */
  /* 001  */ V(7, 3, 2),
  /* 010  */ V(4, 6, 2),
  /* 011  */ V(4, 6, 2),
  /* 100  */ V(5, 5, 3),
  /* 101  */ V(5, 4, 3),
  /* 110  */ V(6, 3, 2),
  /* 111  */ V(6, 3, 2),

  /* 0000 0011 ... */
  /* 0    */ V(2, 7, 1),        /* 72 */
  /* 1    */ V(7, 2, 1),

  /* 0000 0100 ... */
  /* 00   */ V(6, 4, 2),        /* 74 */
  /* 01   */ V(0, 7, 2),
  /* 10   */ V(7, 0, 1),
  /* 11   */ V(7, 0, 1),

  /* 0000 0101 ... */
  /* 00   */ V(6, 2, 1),        /* 78 */
  /* 01   */ V(6, 2, 1),
  /* 10   */ V(4, 5, 2),
  /* 11   */ V(3, 5, 2),

  /* 0000 0110 ... */
  /* 00   */ V(0, 6, 1),        /* 82 */
  /* 01   */ V(0, 6, 1),
  /* 10   */ V(5, 3, 2),
  /* 11   */ V(4, 4, 2),

  /* 0000 1001 ... */
  /* 0    */ V(3, 6, 1),        /* 86 */
  /* 1    */ V(2, 6, 1),

  /* 0000 1010 ... */
  /* 00   */ V(2, 5, 2),        /* 88 */
  /* 01   */ V(5, 2, 2),
  /* 10   */ V(1, 5, 1),
  /* 11   */ V(1, 5, 1),

  /* 0000 1011 ... */
  /* 00   */ V(5, 1, 1),        /* 92 */
  /* 01   */ V(5, 1, 1),
  /* 10   */ V(3, 4, 2),
  /* 11   */ V(4, 3, 2),

  /* 0000 1111 ... */
  /* 0    */ V(0, 5, 1),        /* 96 */
  /* 1    */ V(5, 0, 1),

  /* 0001 0000 ... */
  /* 0    */ V(2, 4, 1),        /* 98 */
  /* 1    */ V(4, 2, 1),

  /* 0001 0001 ... */
  /* 0    */ V(3, 3, 1),        /* 100 */
  /* 1    */ V(0, 4, 1)
};

static
union den_mad_huffpair const hufftab11[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 4),
  /* 0011 */ PTR(64, 3),
  /* 0100 */ V(1, 2, 4),
  /* 0101 */ PTR(72, 1),
  /* 0110 */ V(1, 1, 3),
  /* 0111 */ V(1, 1, 3),
  /* 1000 */ V(0, 1, 3),
  /* 1001 */ V(0, 1, 3),
  /* 1010 */ V(1, 0, 3),
  /* 1011 */ V(1, 0, 3),
  /* 1100 */ V(0, 0, 2),
  /* 1101 */ V(0, 0, 2),
  /* 1110 */ V(0, 0, 2),
  /* 1111 */ V(0, 0, 2),

  /* 0000 ... */
  /* 0000 */ PTR(74, 2),        /* 16 */
  /* 0001 */ PTR(78, 3),
  /* 0010 */ PTR(86, 2),
  /* 0011 */ PTR(90, 1),
  /* 0100 */ PTR(92, 2),
  /* 0101 */ V(2, 7, 4),
  /* 0110 */ V(7, 2, 4),
  /* 0111 */ PTR(96, 1),
  /* 1000 */ V(7, 1, 3),
  /* 1001 */ V(7, 1, 3),
  /* 1010 */ V(1, 7, 4),
  /* 1011 */ V(7, 0, 4),
  /* 1100 */ V(3, 6, 4),
  /* 1101 */ V(6, 3, 4),
  /* 1110 */ V(6, 0, 4),
  /* 1111 */ PTR(98, 1),

  /* 0001 ... */
  /* 0000 */ PTR(100, 1),       /* 32 */
  /* 0001 */ V(1, 5, 4),
  /* 0010 */ V(6, 2, 3),
  /* 0011 */ V(6, 2, 3),
  /* 0100 */ V(2, 6, 4),
  /* 0101 */ V(0, 6, 4),
  /* 0110 */ V(1, 6, 3),
  /* 0111 */ V(1, 6, 3),
  /* 1000 */ V(6, 1, 3),
  /* 1001 */ V(6, 1, 3),
  /* 1010 */ V(5, 1, 4),
  /* 1011 */ V(3, 4, 4),
  /* 1100 */ V(5, 0, 4),
  /* 1101 */ PTR(102, 1),
  /* 1110 */ V(2, 4, 4),
  /* 1111 */ V(4, 2, 4),

  /* 0010 ... */
  /* 0000 */ V(1, 4, 4),        /* 48 */
  /* 0001 */ V(4, 1, 4),
  /* 0010 */ V(0, 4, 4),
  /* 0011 */ V(4, 0, 4),
  /* 0100 */ V(2, 3, 3),
  /* 0101 */ V(2, 3, 3),
  /* 0110 */ V(3, 2, 3),
  /* 0111 */ V(3, 2, 3),
  /* 1000 */ V(1, 3, 2),
  /* 1001 */ V(1, 3, 2),
  /* 1010 */ V(1, 3, 2),
  /* 1011 */ V(1, 3, 2),
  /* 1100 */ V(3, 1, 2),
  /* 1101 */ V(3, 1, 2),
  /* 1110 */ V(3, 1, 2),
  /* 1111 */ V(3, 1, 2),

  /* 0011 ... */
  /* 000  */ V(0, 3, 3),        /* 64 */
  /* 001  */ V(3, 0, 3),
  /* 010  */ V(2, 2, 2),
  /* 011  */ V(2, 2, 2),
  /* 100  */ V(2, 1, 1),
  /* 101  */ V(2, 1, 1),
  /* 110  */ V(2, 1, 1),
  /* 111  */ V(2, 1, 1),

  /* 0101 ... */
  /* 0    */ V(0, 2, 1),        /* 72 */
  /* 1    */ V(2, 0, 1),

  /* 0000 0000 ... */
  /* 00   */ V(7, 7, 2),        /* 74 */
  /* 01   */ V(6, 7, 2),
  /* 10   */ V(7, 6, 2),
  /* 11   */ V(7, 5, 2),

  /* 0000 0001 ... */
  /* 000  */ V(6, 6, 2),        /* 78 */
  /* 001  */ V(6, 6, 2),
  /* 010  */ V(4, 7, 2),
  /* 011  */ V(4, 7, 2),
  /* 100  */ V(7, 4, 2),
  /* 101  */ V(7, 4, 2),
  /* 110  */ V(5, 7, 3),
  /* 111  */ V(5, 5, 3),

  /* 0000 0010 ... */
  /* 00   */ V(5, 6, 2),        /* 86 */
  /* 01   */ V(6, 5, 2),
  /* 10   */ V(3, 7, 1),
  /* 11   */ V(3, 7, 1),

  /* 0000 0011 ... */
  /* 0    */ V(7, 3, 1),        /* 90 */
  /* 1    */ V(4, 6, 1),

  /* 0000 0100 ... */
  /* 00   */ V(4, 5, 2),        /* 92 */
  /* 01   */ V(5, 4, 2),
  /* 10   */ V(3, 5, 2),
  /* 11   */ V(5, 3, 2),

  /* 0000 0111 ... */
  /* 0    */ V(6, 4, 1),        /* 96 */
  /* 1    */ V(0, 7, 1),

  /* 0000 1111 ... */
  /* 0    */ V(4, 4, 1),        /* 98 */
  /* 1    */ V(2, 5, 1),

  /* 0001 0000 ... */
  /* 0    */ V(5, 2, 1),        /* 100 */
  /* 1    */ V(0, 5, 1),

  /* 0001 1101 ... */
  /* 0    */ V(4, 3, 1),        /* 102 */
  /* 1    */ V(3, 3, 1)
};

static
union den_mad_huffpair const hufftab12[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 4),
  /* 0011 */ PTR(64, 2),
  /* 0100 */ PTR(68, 3),
  /* 0101 */ PTR(76, 1),
  /* 0110 */ V(1, 2, 4),
  /* 0111 */ V(2, 1, 4),
  /* 1000 */ PTR(78, 1),
  /* 1001 */ V(0, 0, 4),
  /* 1010 */ V(1, 1, 3),
  /* 1011 */ V(1, 1, 3),
  /* 1100 */ V(0, 1, 3),
  /* 1101 */ V(0, 1, 3),
  /* 1110 */ V(1, 0, 3),
  /* 1111 */ V(1, 0, 3),

  /* 0000 ... */
  /* 0000 */ PTR(80, 2),        /* 16 */
  /* 0001 */ PTR(84, 1),
  /* 0010 */ PTR(86, 1),
  /* 0011 */ PTR(88, 1),
  /* 0100 */ V(5, 6, 4),
  /* 0101 */ V(3, 7, 4),
  /* 0110 */ PTR(90, 1),
  /* 0111 */ V(2, 7, 4),
  /* 1000 */ V(7, 2, 4),
  /* 1001 */ V(4, 6, 4),
  /* 1010 */ V(6, 4, 4),
  /* 1011 */ V(1, 7, 4),
  /* 1100 */ V(7, 1, 4),
  /* 1101 */ PTR(92, 1),
  /* 1110 */ V(3, 6, 4),
  /* 1111 */ V(6, 3, 4),

  /* 0001 ... */
  /* 0000 */ V(4, 5, 4),        /* 32 */
  /* 0001 */ V(5, 4, 4),
  /* 0010 */ V(4, 4, 4),
  /* 0011 */ PTR(94, 1),
  /* 0100 */ V(2, 6, 3),
  /* 0101 */ V(2, 6, 3),
  /* 0110 */ V(6, 2, 3),
  /* 0111 */ V(6, 2, 3),
  /* 1000 */ V(6, 1, 3),
  /* 1001 */ V(6, 1, 3),
  /* 1010 */ V(1, 6, 4),
  /* 1011 */ V(6, 0, 4),
  /* 1100 */ V(3, 5, 4),
  /* 1101 */ V(5, 3, 4),
  /* 1110 */ V(2, 5, 4),
  /* 1111 */ V(5, 2, 4),

  /* 0010 ... */
  /* 0000 */ V(1, 5, 3),        /* 48 */
  /* 0001 */ V(1, 5, 3),
  /* 0010 */ V(5, 1, 3),
  /* 0011 */ V(5, 1, 3),
  /* 0100 */ V(3, 4, 3),
  /* 0101 */ V(3, 4, 3),
  /* 0110 */ V(4, 3, 3),
  /* 0111 */ V(4, 3, 3),
  /* 1000 */ V(5, 0, 4),
  /* 1001 */ V(0, 4, 4),
  /* 1010 */ V(2, 4, 3),
  /* 1011 */ V(2, 4, 3),
  /* 1100 */ V(4, 2, 3),
  /* 1101 */ V(4, 2, 3),
  /* 1110 */ V(1, 4, 3),
  /* 1111 */ V(1, 4, 3),

  /* 0011 ... */
  /* 00   */ V(3, 3, 2),        /* 64 */
  /* 01   */ V(4, 1, 2),
  /* 10   */ V(2, 3, 2),
  /* 11   */ V(3, 2, 2),

  /* 0100 ... */
  /* 000  */ V(4, 0, 3),        /* 68 */
  /* 001  */ V(0, 3, 3),
  /* 010  */ V(3, 0, 2),
  /* 011  */ V(3, 0, 2),
  /* 100  */ V(1, 3, 1),
  /* 101  */ V(1, 3, 1),
  /* 110  */ V(1, 3, 1),
  /* 111  */ V(1, 3, 1),

  /* 0101 ... */
  /* 0    */ V(3, 1, 1),        /* 76 */
  /* 1    */ V(2, 2, 1),

  /* 1000 ... */
  /* 0    */ V(0, 2, 1),        /* 78 */
  /* 1    */ V(2, 0, 1),

  /* 0000 0000 ... */
  /* 00   */ V(7, 7, 2),        /* 80 */
  /* 01   */ V(6, 7, 2),
  /* 10   */ V(7, 6, 1),
  /* 11   */ V(7, 6, 1),

  /* 0000 0001 ... */
  /* 0    */ V(5, 7, 1),        /* 84 */
  /* 1    */ V(7, 5, 1),

  /* 0000 0010 ... */
  /* 0    */ V(6, 6, 1),        /* 86 */
  /* 1    */ V(4, 7, 1),

  /* 0000 0011 ... */
  /* 0    */ V(7, 4, 1),        /* 88 */
  /* 1    */ V(6, 5, 1),

  /* 0000 0110 ... */
  /* 0    */ V(7, 3, 1),        /* 90 */
  /* 1    */ V(5, 5, 1),

  /* 0000 1101 ... */
  /* 0    */ V(0, 7, 1),        /* 92 */
  /* 1    */ V(7, 0, 1),

  /* 0001 0011 ... */
  /* 0    */ V(0, 6, 1),        /* 94 */
  /* 1    */ V(0, 5, 1)
};

static
union den_mad_huffpair const hufftab13[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 4),
  /* 0011 */ PTR(64, 2),
  /* 0100 */ V(1, 1, 4),
  /* 0101 */ V(0, 1, 4),
  /* 0110 */ V(1, 0, 3),
  /* 0111 */ V(1, 0, 3),
  /* 1000 */ V(0, 0, 1),
  /* 1001 */ V(0, 0, 1),
  /* 1010 */ V(0, 0, 1),
  /* 1011 */ V(0, 0, 1),
  /* 1100 */ V(0, 0, 1),
  /* 1101 */ V(0, 0, 1),
  /* 1110 */ V(0, 0, 1),
  /* 1111 */ V(0, 0, 1),

  /* 0000 ... */
  /* 0000 */ PTR(68, 4),        /* 16 */
  /* 0001 */ PTR(84, 4),
  /* 0010 */ PTR(100, 4),
  /* 0011 */ PTR(116, 4),
  /* 0100 */ PTR(132, 4),
  /* 0101 */ PTR(148, 4),
  /* 0110 */ PTR(164, 3),
  /* 0111 */ PTR(172, 3),
  /* 1000 */ PTR(180, 3),
  /* 1001 */ PTR(188, 3),
  /* 1010 */ PTR(196, 3),
  /* 1011 */ PTR(204, 3),
  /* 1100 */ PTR(212, 1),
  /* 1101 */ PTR(214, 2),
  /* 1110 */ PTR(218, 3),
  /* 1111 */ PTR(226, 1),

  /* 0001 ... */
  /* 0000 */ PTR(228, 2),       /* 32 */
  /* 0001 */ PTR(232, 2),
  /* 0010 */ PTR(236, 2),
  /* 0011 */ PTR(240, 2),
  /* 0100 */ V(8, 1, 4),
  /* 0101 */ PTR(244, 1),
  /* 0110 */ PTR(246, 1),
  /* 0111 */ PTR(248, 1),
  /* 1000 */ PTR(250, 2),
  /* 1001 */ PTR(254, 1),
  /* 1010 */ V(1, 5, 4),
  /* 1011 */ V(5, 1, 4),
  /* 1100 */ PTR(256, 1),
  /* 1101 */ PTR(258, 1),
  /* 1110 */ PTR(260, 1),
  /* 1111 */ V(1, 4, 4),

  /* 0010 ... */
  /* 0000 */ V(4, 1, 3),        /* 48 */
  /* 0001 */ V(4, 1, 3),
  /* 0010 */ V(0, 4, 4),
  /* 0011 */ V(4, 0, 4),
  /* 0100 */ V(2, 3, 4),
  /* 0101 */ V(3, 2, 4),
  /* 0110 */ V(1, 3, 3),
  /* 0111 */ V(1, 3, 3),
  /* 1000 */ V(3, 1, 3),
  /* 1001 */ V(3, 1, 3),
  /* 1010 */ V(0, 3, 3),
  /* 1011 */ V(0, 3, 3),
  /* 1100 */ V(3, 0, 3),
  /* 1101 */ V(3, 0, 3),
  /* 1110 */ V(2, 2, 3),
  /* 1111 */ V(2, 2, 3),

  /* 0011 ... */
  /* 00   */ V(1, 2, 2),        /* 64 */
  /* 01   */ V(2, 1, 2),
  /* 10   */ V(0, 2, 2),
  /* 11   */ V(2, 0, 2),

  /* 0000 0000 ... */
  /* 0000 */ PTR(262, 4),       /* 68 */
  /* 0001 */ PTR(278, 4),
  /* 0010 */ PTR(294, 4),
  /* 0011 */ PTR(310, 3),
  /* 0100 */ PTR(318, 2),
  /* 0101 */ PTR(322, 2),
  /* 0110 */ PTR(326, 3),
  /* 0111 */ PTR(334, 2),
  /* 1000 */ PTR(338, 1),
  /* 1001 */ PTR(340, 2),
  /* 1010 */ PTR(344, 2),
  /* 1011 */ PTR(348, 2),
  /* 1100 */ PTR(352, 2),
  /* 1101 */ PTR(356, 2),
  /* 1110 */ V(1, 15, 4),
  /* 1111 */ V(15, 1, 4),

  /* 0000 0001 ... */
  /* 0000 */ V(15, 0, 4),       /* 84 */
  /* 0001 */ PTR(360, 1),
  /* 0010 */ PTR(362, 1),
  /* 0011 */ PTR(364, 1),
  /* 0100 */ V(14, 2, 4),
  /* 0101 */ PTR(366, 1),
  /* 0110 */ V(1, 14, 4),
  /* 0111 */ V(14, 1, 4),
  /* 1000 */ PTR(368, 1),
  /* 1001 */ PTR(370, 1),
  /* 1010 */ PTR(372, 1),
  /* 1011 */ PTR(374, 1),
  /* 1100 */ PTR(376, 1),
  /* 1101 */ PTR(378, 1),
  /* 1110 */ V(12, 6, 4),
  /* 1111 */ V(3, 13, 4),

  /* 0000 0010 ... */
  /* 0000 */ PTR(380, 1),       /* 100 */
  /* 0001 */ V(2, 13, 4),
  /* 0010 */ V(13, 2, 4),
  /* 0011 */ V(1, 13, 4),
  /* 0100 */ V(11, 7, 4),
  /* 0101 */ PTR(382, 1),
  /* 0110 */ PTR(384, 1),
  /* 0111 */ V(12, 3, 4),
  /* 1000 */ PTR(386, 1),
  /* 1001 */ V(4, 11, 4),
  /* 1010 */ V(13, 1, 3),
  /* 1011 */ V(13, 1, 3),
  /* 1100 */ V(0, 13, 4),
  /* 1101 */ V(13, 0, 4),
  /* 1110 */ V(8, 10, 4),
  /* 1111 */ V(10, 8, 4),

  /* 0000 0011 ... */
  /* 0000 */ V(4, 12, 4),       /* 116 */
  /* 0001 */ V(12, 4, 4),
  /* 0010 */ V(6, 11, 4),
  /* 0011 */ V(11, 6, 4),
  /* 0100 */ V(3, 12, 3),
  /* 0101 */ V(3, 12, 3),
  /* 0110 */ V(2, 12, 3),
  /* 0111 */ V(2, 12, 3),
  /* 1000 */ V(12, 2, 3),
  /* 1001 */ V(12, 2, 3),
  /* 1010 */ V(5, 11, 3),
  /* 1011 */ V(5, 11, 3),
  /* 1100 */ V(11, 5, 4),
  /* 1101 */ V(8, 9, 4),
  /* 1110 */ V(1, 12, 3),
  /* 1111 */ V(1, 12, 3),

  /* 0000 0100 ... */
  /* 0000 */ V(12, 1, 3),       /* 132 */
  /* 0001 */ V(12, 1, 3),
  /* 0010 */ V(9, 8, 4),
  /* 0011 */ V(0, 12, 4),
  /* 0100 */ V(12, 0, 3),
  /* 0101 */ V(12, 0, 3),
  /* 0110 */ V(11, 4, 4),
  /* 0111 */ V(6, 10, 4),
  /* 1000 */ V(10, 6, 4),
  /* 1001 */ V(7, 9, 4),
  /* 1010 */ V(3, 11, 3),
  /* 1011 */ V(3, 11, 3),
  /* 1100 */ V(11, 3, 3),
  /* 1101 */ V(11, 3, 3),
  /* 1110 */ V(8, 8, 4),
  /* 1111 */ V(5, 10, 4),

  /* 0000 0101 ... */
  /* 0000 */ V(2, 11, 3),       /* 148 */
  /* 0001 */ V(2, 11, 3),
  /* 0010 */ V(10, 5, 4),
  /* 0011 */ V(6, 9, 4),
  /* 0100 */ V(10, 4, 3),
  /* 0101 */ V(10, 4, 3),
  /* 0110 */ V(7, 8, 4),
  /* 0111 */ V(8, 7, 4),
  /* 1000 */ V(9, 4, 3),
  /* 1001 */ V(9, 4, 3),
  /* 1010 */ V(7, 7, 4),
  /* 1011 */ V(7, 6, 4),
  /* 1100 */ V(11, 2, 2),
  /* 1101 */ V(11, 2, 2),
  /* 1110 */ V(11, 2, 2),
  /* 1111 */ V(11, 2, 2),

  /* 0000 0110 ... */
  /* 000  */ V(1, 11, 2),       /* 164 */
  /* 001  */ V(1, 11, 2),
  /* 010  */ V(11, 1, 2),
  /* 011  */ V(11, 1, 2),
  /* 100  */ V(0, 11, 3),
  /* 101  */ V(11, 0, 3),
  /* 110  */ V(9, 6, 3),
  /* 111  */ V(4, 10, 3),

  /* 0000 0111 ... */
  /* 000  */ V(3, 10, 3),       /* 172 */
  /* 001  */ V(10, 3, 3),
  /* 010  */ V(5, 9, 3),
  /* 011  */ V(9, 5, 3),
  /* 100  */ V(2, 10, 2),
  /* 101  */ V(2, 10, 2),
  /* 110  */ V(10, 2, 2),
  /* 111  */ V(10, 2, 2),

  /* 0000 1000 ... */
  /* 000  */ V(1, 10, 2),       /* 180 */
  /* 001  */ V(1, 10, 2),
  /* 010  */ V(10, 1, 2),
  /* 011  */ V(10, 1, 2),
  /* 100  */ V(0, 10, 3),
  /* 101  */ V(6, 8, 3),
  /* 110  */ V(10, 0, 2),
  /* 111  */ V(10, 0, 2),

  /* 0000 1001 ... */
  /* 000  */ V(8, 6, 3),        /* 188 */
  /* 001  */ V(4, 9, 3),
  /* 010  */ V(9, 3, 2),
  /* 011  */ V(9, 3, 2),
  /* 100  */ V(3, 9, 3),
  /* 101  */ V(5, 8, 3),
  /* 110  */ V(8, 5, 3),
  /* 111  */ V(6, 7, 3),

  /* 0000 1010 ... */
  /* 000  */ V(2, 9, 2),        /* 196 */
  /* 001  */ V(2, 9, 2),
  /* 010  */ V(9, 2, 2),
  /* 011  */ V(9, 2, 2),
  /* 100  */ V(5, 7, 3),
  /* 101  */ V(7, 5, 3),
  /* 110  */ V(3, 8, 2),
  /* 111  */ V(3, 8, 2),

  /* 0000 1011 ... */
  /* 000  */ V(8, 3, 2),        /* 204 */
  /* 001  */ V(8, 3, 2),
  /* 010  */ V(6, 6, 3),
  /* 011  */ V(4, 7, 3),
  /* 100  */ V(7, 4, 3),
  /* 101  */ V(5, 6, 3),
  /* 110  */ V(6, 5, 3),
  /* 111  */ V(7, 3, 3),

  /* 0000 1100 ... */
  /* 0    */ V(1, 9, 1),        /* 212 */
  /* 1    */ V(9, 1, 1),

  /* 0000 1101 ... */
  /* 00   */ V(0, 9, 2),        /* 214 */
  /* 01   */ V(9, 0, 2),
  /* 10   */ V(4, 8, 2),
  /* 11   */ V(8, 4, 2),

  /* 0000 1110 ... */
  /* 000  */ V(7, 2, 2),        /* 218 */
  /* 001  */ V(7, 2, 2),
  /* 010  */ V(4, 6, 3),
  /* 011  */ V(6, 4, 3),
  /* 100  */ V(2, 8, 1),
  /* 101  */ V(2, 8, 1),
  /* 110  */ V(2, 8, 1),
  /* 111  */ V(2, 8, 1),

  /* 0000 1111 ... */
  /* 0    */ V(8, 2, 1),        /* 226 */
  /* 1    */ V(1, 8, 1),

  /* 0001 0000 ... */
  /* 00   */ V(3, 7, 2),        /* 228 */
  /* 01   */ V(2, 7, 2),
  /* 10   */ V(1, 7, 1),
  /* 11   */ V(1, 7, 1),

  /* 0001 0001 ... */
  /* 00   */ V(7, 1, 1),        /* 232 */
  /* 01   */ V(7, 1, 1),
  /* 10   */ V(5, 5, 2),
  /* 11   */ V(0, 7, 2),

  /* 0001 0010 ... */
  /* 00   */ V(7, 0, 2),        /* 236 */
  /* 01   */ V(3, 6, 2),
  /* 10   */ V(6, 3, 2),
  /* 11   */ V(4, 5, 2),

  /* 0001 0011 ... */
  /* 00   */ V(5, 4, 2),        /* 240 */
  /* 01   */ V(2, 6, 2),
  /* 10   */ V(6, 2, 2),
  /* 11   */ V(3, 5, 2),

  /* 0001 0101 ... */
  /* 0    */ V(0, 8, 1),        /* 244 */
  /* 1    */ V(8, 0, 1),

  /* 0001 0110 ... */
  /* 0    */ V(1, 6, 1),        /* 246 */
  /* 1    */ V(6, 1, 1),

  /* 0001 0111 ... */
  /* 0    */ V(0, 6, 1),        /* 248 */
  /* 1    */ V(6, 0, 1),

  /* 0001 1000 ... */
  /* 00   */ V(5, 3, 2),        /* 250 */
  /* 01   */ V(4, 4, 2),
  /* 10   */ V(2, 5, 1),
  /* 11   */ V(2, 5, 1),

  /* 0001 1001 ... */
  /* 0    */ V(5, 2, 1),        /* 254 */
  /* 1    */ V(0, 5, 1),

  /* 0001 1100 ... */
  /* 0    */ V(3, 4, 1),        /* 256 */
  /* 1    */ V(4, 3, 1),

  /* 0001 1101 ... */
  /* 0    */ V(5, 0, 1),        /* 258 */
  /* 1    */ V(2, 4, 1),

  /* 0001 1110 ... */
  /* 0    */ V(4, 2, 1),        /* 260 */
  /* 1    */ V(3, 3, 1),

  /* 0000 0000 0000 ... */
  /* 0000 */ PTR(388, 3),       /* 262 */
  /* 0001 */ V(15, 15, 4),
  /* 0010 */ V(14, 15, 4),
  /* 0011 */ V(13, 15, 4),
  /* 0100 */ V(14, 14, 4),
  /* 0101 */ V(12, 15, 4),
  /* 0110 */ V(13, 14, 4),
  /* 0111 */ V(11, 15, 4),
  /* 1000 */ V(15, 11, 4),
  /* 1001 */ V(12, 14, 4),
  /* 1010 */ V(13, 12, 4),
  /* 1011 */ PTR(396, 1),
  /* 1100 */ V(14, 12, 3),
  /* 1101 */ V(14, 12, 3),
  /* 1110 */ V(13, 13, 3),
  /* 1111 */ V(13, 13, 3),

  /* 0000 0000 0001 ... */
  /* 0000 */ V(15, 10, 4),      /* 278 */
  /* 0001 */ V(12, 13, 4),
  /* 0010 */ V(11, 14, 3),
  /* 0011 */ V(11, 14, 3),
  /* 0100 */ V(14, 11, 3),
  /* 0101 */ V(14, 11, 3),
  /* 0110 */ V(9, 15, 3),
  /* 0111 */ V(9, 15, 3),
  /* 1000 */ V(15, 9, 3),
  /* 1001 */ V(15, 9, 3),
  /* 1010 */ V(14, 10, 3),
  /* 1011 */ V(14, 10, 3),
  /* 1100 */ V(11, 13, 3),
  /* 1101 */ V(11, 13, 3),
  /* 1110 */ V(13, 11, 3),
  /* 1111 */ V(13, 11, 3),

  /* 0000 0000 0010 ... */
  /* 0000 */ V(8, 15, 3),       /* 294 */
  /* 0001 */ V(8, 15, 3),
  /* 0010 */ V(15, 8, 3),
  /* 0011 */ V(15, 8, 3),
  /* 0100 */ V(12, 12, 3),
  /* 0101 */ V(12, 12, 3),
  /* 0110 */ V(10, 14, 4),
  /* 0111 */ V(9, 14, 4),
  /* 1000 */ V(8, 14, 3),
  /* 1001 */ V(8, 14, 3),
  /* 1010 */ V(7, 15, 4),
  /* 1011 */ V(7, 14, 4),
  /* 1100 */ V(15, 7, 2),
  /* 1101 */ V(15, 7, 2),
  /* 1110 */ V(15, 7, 2),
  /* 1111 */ V(15, 7, 2),

  /* 0000 0000 0011 ... */
  /* 000  */ V(13, 10, 2),      /* 310 */
  /* 001  */ V(13, 10, 2),
  /* 010  */ V(10, 13, 3),
  /* 011  */ V(11, 12, 3),
  /* 100  */ V(12, 11, 3),
  /* 101  */ V(15, 6, 3),
  /* 110  */ V(6, 15, 2),
  /* 111  */ V(6, 15, 2),

  /* 0000 0000 0100 ... */
  /* 00   */ V(14, 8, 2),       /* 318 */
  /* 01   */ V(5, 15, 2),
  /* 10   */ V(9, 13, 2),
  /* 11   */ V(13, 9, 2),

  /* 0000 0000 0101 ... */
  /* 00   */ V(15, 5, 2),       /* 322 */
  /* 01   */ V(14, 7, 2),
  /* 10   */ V(10, 12, 2),
  /* 11   */ V(11, 11, 2),

  /* 0000 0000 0110 ... */
  /* 000  */ V(4, 15, 2),       /* 326 */
  /* 001  */ V(4, 15, 2),
  /* 010  */ V(15, 4, 2),
  /* 011  */ V(15, 4, 2),
  /* 100  */ V(12, 10, 3),
  /* 101  */ V(14, 6, 3),
  /* 110  */ V(15, 3, 2),
  /* 111  */ V(15, 3, 2),

  /* 0000 0000 0111 ... */
  /* 00   */ V(3, 15, 1),       /* 334 */
  /* 01   */ V(3, 15, 1),
  /* 10   */ V(8, 13, 2),
  /* 11   */ V(13, 8, 2),

  /* 0000 0000 1000 ... */
  /* 0    */ V(2, 15, 1),       /* 338 */
  /* 1    */ V(15, 2, 1),

  /* 0000 0000 1001 ... */
  /* 00   */ V(6, 14, 2),       /* 340 */
  /* 01   */ V(9, 12, 2),
  /* 10   */ V(0, 15, 1),
  /* 11   */ V(0, 15, 1),

  /* 0000 0000 1010 ... */
  /* 00   */ V(12, 9, 2),       /* 344 */
  /* 01   */ V(5, 14, 2),
  /* 10   */ V(10, 11, 1),
  /* 11   */ V(10, 11, 1),

  /* 0000 0000 1011 ... */
  /* 00   */ V(7, 13, 2),       /* 348 */
  /* 01   */ V(13, 7, 2),
  /* 10   */ V(4, 14, 1),
  /* 11   */ V(4, 14, 1),

  /* 0000 0000 1100 ... */
  /* 00   */ V(12, 8, 2),       /* 352 */
  /* 01   */ V(13, 6, 2),
  /* 10   */ V(3, 14, 1),
  /* 11   */ V(3, 14, 1),

  /* 0000 0000 1101 ... */
  /* 00   */ V(11, 9, 1),       /* 356 */
  /* 01   */ V(11, 9, 1),
  /* 10   */ V(9, 11, 2),
  /* 11   */ V(10, 10, 2),

  /* 0000 0001 0001 ... */
  /* 0    */ V(11, 10, 1),      /* 360 */
  /* 1    */ V(14, 5, 1),

  /* 0000 0001 0010 ... */
  /* 0    */ V(14, 4, 1),       /* 362 */
  /* 1    */ V(8, 12, 1),

  /* 0000 0001 0011 ... */
  /* 0    */ V(6, 13, 1),       /* 364 */
  /* 1    */ V(14, 3, 1),

  /* 0000 0001 0101 ... */
  /* 0    */ V(2, 14, 1),       /* 366 */
  /* 1    */ V(0, 14, 1),

  /* 0000 0001 1000 ... */
  /* 0    */ V(14, 0, 1),       /* 368 */
  /* 1    */ V(5, 13, 1),

  /* 0000 0001 1001 ... */
  /* 0    */ V(13, 5, 1),       /* 370 */
  /* 1    */ V(7, 12, 1),

  /* 0000 0001 1010 ... */
  /* 0    */ V(12, 7, 1),       /* 372 */
  /* 1    */ V(4, 13, 1),

  /* 0000 0001 1011 ... */
  /* 0    */ V(8, 11, 1),       /* 374 */
  /* 1    */ V(11, 8, 1),

  /* 0000 0001 1100 ... */
  /* 0    */ V(13, 4, 1),       /* 376 */
  /* 1    */ V(9, 10, 1),

  /* 0000 0001 1101 ... */
  /* 0    */ V(10, 9, 1),       /* 378 */
  /* 1    */ V(6, 12, 1),

  /* 0000 0010 0000 ... */
  /* 0    */ V(13, 3, 1),       /* 380 */
  /* 1    */ V(7, 11, 1),

  /* 0000 0010 0101 ... */
  /* 0    */ V(5, 12, 1),       /* 382 */
  /* 1    */ V(12, 5, 1),

  /* 0000 0010 0110 ... */
  /* 0    */ V(9, 9, 1),        /* 384 */
  /* 1    */ V(7, 10, 1),

  /* 0000 0010 1000 ... */
  /* 0    */ V(10, 7, 1),       /* 386 */
  /* 1    */ V(9, 7, 1),

  /* 0000 0000 0000 0000 ... */
  /* 000  */ V(15, 14, 3),      /* 388 */
  /* 001  */ V(15, 12, 3),
  /* 010  */ V(15, 13, 2),
  /* 011  */ V(15, 13, 2),
  /* 100  */ V(14, 13, 1),
  /* 101  */ V(14, 13, 1),
  /* 110  */ V(14, 13, 1),
  /* 111  */ V(14, 13, 1),

  /* 0000 0000 0000 1011 ... */
  /* 0    */ V(10, 15, 1),      /* 396 */
  /* 1    */ V(14, 9, 1)
};

static
union den_mad_huffpair const hufftab15[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 4),
  /* 0011 */ PTR(64, 4),
  /* 0100 */ PTR(80, 4),
  /* 0101 */ PTR(96, 3),
  /* 0110 */ PTR(104, 3),
  /* 0111 */ PTR(112, 2),
  /* 1000 */ PTR(116, 1),
  /* 1001 */ PTR(118, 1),
  /* 1010 */ V(1, 1, 3),
  /* 1011 */ V(1, 1, 3),
  /* 1100 */ V(0, 1, 4),
  /* 1101 */ V(1, 0, 4),
  /* 1110 */ V(0, 0, 3),
  /* 1111 */ V(0, 0, 3),

  /* 0000 ... */
  /* 0000 */ PTR(120, 4),       /* 16 */
  /* 0001 */ PTR(136, 4),
  /* 0010 */ PTR(152, 4),
  /* 0011 */ PTR(168, 4),
  /* 0100 */ PTR(184, 4),
  /* 0101 */ PTR(200, 3),
  /* 0110 */ PTR(208, 3),
  /* 0111 */ PTR(216, 4),
  /* 1000 */ PTR(232, 3),
  /* 1001 */ PTR(240, 3),
  /* 1010 */ PTR(248, 3),
  /* 1011 */ PTR(256, 3),
  /* 1100 */ PTR(264, 2),
  /* 1101 */ PTR(268, 3),
  /* 1110 */ PTR(276, 3),
  /* 1111 */ PTR(284, 2),

  /* 0001 ... */
  /* 0000 */ PTR(288, 2),       /* 32 */
  /* 0001 */ PTR(292, 2),
  /* 0010 */ PTR(296, 2),
  /* 0011 */ PTR(300, 2),
  /* 0100 */ PTR(304, 2),
  /* 0101 */ PTR(308, 2),
  /* 0110 */ PTR(312, 2),
  /* 0111 */ PTR(316, 2),
  /* 1000 */ PTR(320, 1),
  /* 1001 */ PTR(322, 1),
  /* 1010 */ PTR(324, 1),
  /* 1011 */ PTR(326, 2),
  /* 1100 */ PTR(330, 1),
  /* 1101 */ PTR(332, 1),
  /* 1110 */ PTR(334, 2),
  /* 1111 */ PTR(338, 1),

  /* 0010 ... */
  /* 0000 */ PTR(340, 1),       /* 48 */
  /* 0001 */ PTR(342, 1),
  /* 0010 */ V(9, 1, 4),
  /* 0011 */ PTR(344, 1),
  /* 0100 */ PTR(346, 1),
  /* 0101 */ PTR(348, 1),
  /* 0110 */ PTR(350, 1),
  /* 0111 */ PTR(352, 1),
  /* 1000 */ V(2, 8, 4),
  /* 1001 */ V(8, 2, 4),
  /* 1010 */ V(1, 8, 4),
  /* 1011 */ V(8, 1, 4),
  /* 1100 */ PTR(354, 1),
  /* 1101 */ PTR(356, 1),
  /* 1110 */ PTR(358, 1),
  /* 1111 */ PTR(360, 1),

  /* 0011 ... */
  /* 0000 */ V(2, 7, 4),        /* 64 */
  /* 0001 */ V(7, 2, 4),
  /* 0010 */ V(6, 4, 4),
  /* 0011 */ V(1, 7, 4),
  /* 0100 */ V(5, 5, 4),
  /* 0101 */ V(7, 1, 4),
  /* 0110 */ PTR(362, 1),
  /* 0111 */ V(3, 6, 4),
  /* 1000 */ V(6, 3, 4),
  /* 1001 */ V(4, 5, 4),
  /* 1010 */ V(5, 4, 4),
  /* 1011 */ V(2, 6, 4),
  /* 1100 */ V(6, 2, 4),
  /* 1101 */ V(1, 6, 4),
  /* 1110 */ PTR(364, 1),
  /* 1111 */ V(3, 5, 4),

  /* 0100 ... */
  /* 0000 */ V(6, 1, 3),        /* 80 */
  /* 0001 */ V(6, 1, 3),
  /* 0010 */ V(5, 3, 4),
  /* 0011 */ V(4, 4, 4),
  /* 0100 */ V(2, 5, 3),
  /* 0101 */ V(2, 5, 3),
  /* 0110 */ V(5, 2, 3),
  /* 0111 */ V(5, 2, 3),
  /* 1000 */ V(1, 5, 3),
  /* 1001 */ V(1, 5, 3),
  /* 1010 */ V(5, 1, 3),
  /* 1011 */ V(5, 1, 3),
  /* 1100 */ V(0, 5, 4),
  /* 1101 */ V(5, 0, 4),
  /* 1110 */ V(3, 4, 3),
  /* 1111 */ V(3, 4, 3),

  /* 0101 ... */
  /* 000  */ V(4, 3, 3),        /* 96 */
  /* 001  */ V(2, 4, 3),
  /* 010  */ V(4, 2, 3),
  /* 011  */ V(3, 3, 3),
  /* 100  */ V(4, 1, 2),
  /* 101  */ V(4, 1, 2),
  /* 110  */ V(1, 4, 3),
  /* 111  */ V(0, 4, 3),

  /* 0110 ... */
  /* 000  */ V(2, 3, 2),        /* 104 */
  /* 001  */ V(2, 3, 2),
  /* 010  */ V(3, 2, 2),
  /* 011  */ V(3, 2, 2),
  /* 100  */ V(4, 0, 3),
  /* 101  */ V(0, 3, 3),
  /* 110  */ V(1, 3, 2),
  /* 111  */ V(1, 3, 2),

  /* 0111 ... */
  /* 00   */ V(3, 1, 2),        /* 112 */
  /* 01   */ V(3, 0, 2),
  /* 10   */ V(2, 2, 1),
  /* 11   */ V(2, 2, 1),

  /* 1000 ... */
  /* 0    */ V(1, 2, 1),        /* 116 */
  /* 1    */ V(2, 1, 1),

  /* 1001 ... */
  /* 0    */ V(0, 2, 1),        /* 118 */
  /* 1    */ V(2, 0, 1),

  /* 0000 0000 ... */
  /* 0000 */ PTR(366, 1),       /* 120 */
  /* 0001 */ PTR(368, 1),
  /* 0010 */ V(14, 14, 4),
  /* 0011 */ PTR(370, 1),
  /* 0100 */ PTR(372, 1),
  /* 0101 */ PTR(374, 1),
  /* 0110 */ V(15, 11, 4),
  /* 0111 */ PTR(376, 1),
  /* 1000 */ V(13, 13, 4),
  /* 1001 */ V(10, 15, 4),
  /* 1010 */ V(15, 10, 4),
  /* 1011 */ V(11, 14, 4),
  /* 1100 */ V(14, 11, 4),
  /* 1101 */ V(12, 13, 4),
  /* 1110 */ V(13, 12, 4),
  /* 1111 */ V(9, 15, 4),

  /* 0000 0001 ... */
  /* 0000 */ V(15, 9, 4),       /* 136 */
  /* 0001 */ V(14, 10, 4),
  /* 0010 */ V(11, 13, 4),
  /* 0011 */ V(13, 11, 4),
  /* 0100 */ V(8, 15, 4),
  /* 0101 */ V(15, 8, 4),
  /* 0110 */ V(12, 12, 4),
  /* 0111 */ V(9, 14, 4),
  /* 1000 */ V(14, 9, 4),
  /* 1001 */ V(7, 15, 4),
  /* 1010 */ V(15, 7, 4),
  /* 1011 */ V(10, 13, 4),
  /* 1100 */ V(13, 10, 4),
  /* 1101 */ V(11, 12, 4),
  /* 1110 */ V(6, 15, 4),
  /* 1111 */ PTR(378, 1),

  /* 0000 0010 ... */
  /* 0000 */ V(12, 11, 3),      /* 152 */
  /* 0001 */ V(12, 11, 3),
  /* 0010 */ V(15, 6, 3),
  /* 0011 */ V(15, 6, 3),
  /* 0100 */ V(8, 14, 4),
  /* 0101 */ V(14, 8, 4),
  /* 0110 */ V(5, 15, 4),
  /* 0111 */ V(9, 13, 4),
  /* 1000 */ V(15, 5, 3),
  /* 1001 */ V(15, 5, 3),
  /* 1010 */ V(7, 14, 3),
  /* 1011 */ V(7, 14, 3),
  /* 1100 */ V(14, 7, 3),
  /* 1101 */ V(14, 7, 3),
  /* 1110 */ V(10, 12, 3),
  /* 1111 */ V(10, 12, 3),

  /* 0000 0011 ... */
  /* 0000 */ V(12, 10, 3),      /* 168 */
  /* 0001 */ V(12, 10, 3),
  /* 0010 */ V(11, 11, 3),
  /* 0011 */ V(11, 11, 3),
  /* 0100 */ V(13, 9, 4),
  /* 0101 */ V(8, 13, 4),
  /* 0110 */ V(4, 15, 3),
  /* 0111 */ V(4, 15, 3),
  /* 1000 */ V(15, 4, 3),
  /* 1001 */ V(15, 4, 3),
  /* 1010 */ V(3, 15, 3),
  /* 1011 */ V(3, 15, 3),
  /* 1100 */ V(15, 3, 3),
  /* 1101 */ V(15, 3, 3),
  /* 1110 */ V(13, 8, 3),
  /* 1111 */ V(13, 8, 3),

  /* 0000 0100 ... */
  /* 0000 */ V(14, 6, 3),       /* 184 */
  /* 0001 */ V(14, 6, 3),
  /* 0010 */ V(2, 15, 3),
  /* 0011 */ V(2, 15, 3),
  /* 0100 */ V(15, 2, 3),
  /* 0101 */ V(15, 2, 3),
  /* 0110 */ V(6, 14, 4),
  /* 0111 */ V(15, 0, 4),
  /* 1000 */ V(1, 15, 3),
  /* 1001 */ V(1, 15, 3),
  /* 1010 */ V(15, 1, 3),
  /* 1011 */ V(15, 1, 3),
  /* 1100 */ V(9, 12, 3),
  /* 1101 */ V(9, 12, 3),
  /* 1110 */ V(12, 9, 3),
  /* 1111 */ V(12, 9, 3),

  /* 0000 0101 ... */
  /* 000  */ V(5, 14, 3),       /* 200 */
  /* 001  */ V(10, 11, 3),
  /* 010  */ V(11, 10, 3),
  /* 011  */ V(14, 5, 3),
  /* 100  */ V(7, 13, 3),
  /* 101  */ V(13, 7, 3),
  /* 110  */ V(4, 14, 3),
  /* 111  */ V(14, 4, 3),

  /* 0000 0110 ... */
  /* 000  */ V(8, 12, 3),       /* 208 */
  /* 001  */ V(12, 8, 3),
  /* 010  */ V(3, 14, 3),
  /* 011  */ V(6, 13, 3),
  /* 100  */ V(13, 6, 3),
  /* 101  */ V(14, 3, 3),
  /* 110  */ V(9, 11, 3),
  /* 111  */ V(11, 9, 3),

  /* 0000 0111 ... */
  /* 0000 */ V(2, 14, 3),       /* 216 */
  /* 0001 */ V(2, 14, 3),
  /* 0010 */ V(10, 10, 3),
  /* 0011 */ V(10, 10, 3),
  /* 0100 */ V(14, 2, 3),
  /* 0101 */ V(14, 2, 3),
  /* 0110 */ V(1, 14, 3),
  /* 0111 */ V(1, 14, 3),
  /* 1000 */ V(14, 1, 3),
  /* 1001 */ V(14, 1, 3),
  /* 1010 */ V(0, 14, 4),
  /* 1011 */ V(14, 0, 4),
  /* 1100 */ V(5, 13, 3),
  /* 1101 */ V(5, 13, 3),
  /* 1110 */ V(13, 5, 3),
  /* 1111 */ V(13, 5, 3),

  /* 0000 1000 ... */
  /* 000  */ V(7, 12, 3),       /* 232 */
  /* 001  */ V(12, 7, 3),
  /* 010  */ V(4, 13, 3),
  /* 011  */ V(8, 11, 3),
  /* 100  */ V(13, 4, 2),
  /* 101  */ V(13, 4, 2),
  /* 110  */ V(11, 8, 3),
  /* 111  */ V(9, 10, 3),

  /* 0000 1001 ... */
  /* 000  */ V(10, 9, 3),       /* 240 */
  /* 001  */ V(6, 12, 3),
  /* 010  */ V(12, 6, 3),
  /* 011  */ V(3, 13, 3),
  /* 100  */ V(13, 3, 2),
  /* 101  */ V(13, 3, 2),
  /* 110  */ V(13, 2, 2),
  /* 111  */ V(13, 2, 2),

  /* 0000 1010 ... */
  /* 000  */ V(2, 13, 3),       /* 248 */
  /* 001  */ V(0, 13, 3),
  /* 010  */ V(1, 13, 2),
  /* 011  */ V(1, 13, 2),
  /* 100  */ V(7, 11, 2),
  /* 101  */ V(7, 11, 2),
  /* 110  */ V(11, 7, 2),
  /* 111  */ V(11, 7, 2),

  /* 0000 1011 ... */
  /* 000  */ V(13, 1, 2),       /* 256 */
  /* 001  */ V(13, 1, 2),
  /* 010  */ V(5, 12, 3),
  /* 011  */ V(13, 0, 3),
  /* 100  */ V(12, 5, 2),
  /* 101  */ V(12, 5, 2),
  /* 110  */ V(8, 10, 2),
  /* 111  */ V(8, 10, 2),

  /* 0000 1100 ... */
  /* 00   */ V(10, 8, 2),       /* 264 */
  /* 01   */ V(4, 12, 2),
  /* 10   */ V(12, 4, 2),
  /* 11   */ V(6, 11, 2),

  /* 0000 1101 ... */
  /* 000  */ V(11, 6, 2),       /* 268 */
  /* 001  */ V(11, 6, 2),
  /* 010  */ V(9, 9, 3),
  /* 011  */ V(0, 12, 3),
  /* 100  */ V(3, 12, 2),
  /* 101  */ V(3, 12, 2),
  /* 110  */ V(12, 3, 2),
  /* 111  */ V(12, 3, 2),

  /* 0000 1110 ... */
  /* 000  */ V(7, 10, 2),       /* 276 */
  /* 001  */ V(7, 10, 2),
  /* 010  */ V(10, 7, 2),
  /* 011  */ V(10, 7, 2),
  /* 100  */ V(10, 6, 2),
  /* 101  */ V(10, 6, 2),
  /* 110  */ V(12, 0, 3),
  /* 111  */ V(0, 11, 3),

  /* 0000 1111 ... */
  /* 00   */ V(12, 2, 1),       /* 284 */
  /* 01   */ V(12, 2, 1),
  /* 10   */ V(2, 12, 2),
  /* 11   */ V(5, 11, 2),

  /* 0001 0000 ... */
  /* 00   */ V(11, 5, 2),       /* 288 */
  /* 01   */ V(1, 12, 2),
  /* 10   */ V(8, 9, 2),
  /* 11   */ V(9, 8, 2),

  /* 0001 0001 ... */
  /* 00   */ V(12, 1, 2),       /* 292 */
  /* 01   */ V(4, 11, 2),
  /* 10   */ V(11, 4, 2),
  /* 11   */ V(6, 10, 2),

  /* 0001 0010 ... */
  /* 00   */ V(3, 11, 2),       /* 296 */
  /* 01   */ V(7, 9, 2),
  /* 10   */ V(11, 3, 1),
  /* 11   */ V(11, 3, 1),

  /* 0001 0011 ... */
  /* 00   */ V(9, 7, 2),        /* 300 */
  /* 01   */ V(8, 8, 2),
  /* 10   */ V(2, 11, 2),
  /* 11   */ V(5, 10, 2),

  /* 0001 0100 ... */
  /* 00   */ V(11, 2, 1),       /* 304 */
  /* 01   */ V(11, 2, 1),
  /* 10   */ V(10, 5, 2),
  /* 11   */ V(1, 11, 2),

  /* 0001 0101 ... */
  /* 00   */ V(11, 1, 1),       /* 308 */
  /* 01   */ V(11, 1, 1),
  /* 10   */ V(11, 0, 2),
  /* 11   */ V(6, 9, 2),

  /* 0001 0110 ... */
  /* 00   */ V(9, 6, 2),        /* 312 */
  /* 01   */ V(4, 10, 2),
  /* 10   */ V(10, 4, 2),
  /* 11   */ V(7, 8, 2),

  /* 0001 0111 ... */
  /* 00   */ V(8, 7, 2),        /* 316 */
  /* 01   */ V(3, 10, 2),
  /* 10   */ V(10, 3, 1),
  /* 11   */ V(10, 3, 1),

  /* 0001 1000 ... */
  /* 0    */ V(5, 9, 1),        /* 320 */
  /* 1    */ V(9, 5, 1),

  /* 0001 1001 ... */
  /* 0    */ V(2, 10, 1),       /* 322 */
  /* 1    */ V(10, 2, 1),

  /* 0001 1010 ... */
  /* 0    */ V(1, 10, 1),       /* 324 */
  /* 1    */ V(10, 1, 1),

  /* 0001 1011 ... */
  /* 00   */ V(0, 10, 2),       /* 326 */
  /* 01   */ V(10, 0, 2),
  /* 10   */ V(6, 8, 1),
  /* 11   */ V(6, 8, 1),

  /* 0001 1100 ... */
  /* 0    */ V(8, 6, 1),        /* 330 */
  /* 1    */ V(4, 9, 1),

  /* 0001 1101 ... */
  /* 0    */ V(9, 4, 1),        /* 332 */
  /* 1    */ V(3, 9, 1),

  /* 0001 1110 ... */
  /* 00   */ V(9, 3, 1),        /* 334 */
  /* 01   */ V(9, 3, 1),
  /* 10   */ V(7, 7, 2),
  /* 11   */ V(0, 9, 2),

  /* 0001 1111 ... */
  /* 0    */ V(5, 8, 1),        /* 338 */
  /* 1    */ V(8, 5, 1),

  /* 0010 0000 ... */
  /* 0    */ V(2, 9, 1),        /* 340 */
  /* 1    */ V(6, 7, 1),

  /* 0010 0001 ... */
  /* 0    */ V(7, 6, 1),        /* 342 */
  /* 1    */ V(9, 2, 1),

  /* 0010 0011 ... */
  /* 0    */ V(1, 9, 1),        /* 344 */
  /* 1    */ V(9, 0, 1),

  /* 0010 0100 ... */
  /* 0    */ V(4, 8, 1),        /* 346 */
  /* 1    */ V(8, 4, 1),

  /* 0010 0101 ... */
  /* 0    */ V(5, 7, 1),        /* 348 */
  /* 1    */ V(7, 5, 1),

  /* 0010 0110 ... */
  /* 0    */ V(3, 8, 1),        /* 350 */
  /* 1    */ V(8, 3, 1),

  /* 0010 0111 ... */
  /* 0    */ V(6, 6, 1),        /* 352 */
  /* 1    */ V(4, 7, 1),

  /* 0010 1100 ... */
  /* 0    */ V(7, 4, 1),        /* 354 */
  /* 1    */ V(0, 8, 1),

  /* 0010 1101 ... */
  /* 0    */ V(8, 0, 1),        /* 356 */
  /* 1    */ V(5, 6, 1),

  /* 0010 1110 ... */
  /* 0    */ V(6, 5, 1),        /* 358 */
  /* 1    */ V(3, 7, 1),

  /* 0010 1111 ... */
  /* 0    */ V(7, 3, 1),        /* 360 */
  /* 1    */ V(4, 6, 1),

  /* 0011 0110 ... */
  /* 0    */ V(0, 7, 1),        /* 362 */
  /* 1    */ V(7, 0, 1),

  /* 0011 1110 ... */
  /* 0    */ V(0, 6, 1),        /* 364 */
  /* 1    */ V(6, 0, 1),

  /* 0000 0000 0000 ... */
  /* 0    */ V(15, 15, 1),      /* 366 */
  /* 1    */ V(14, 15, 1),

  /* 0000 0000 0001 ... */
  /* 0    */ V(15, 14, 1),      /* 368 */
  /* 1    */ V(13, 15, 1),

  /* 0000 0000 0011 ... */
  /* 0    */ V(15, 13, 1),      /* 370 */
  /* 1    */ V(12, 15, 1),

  /* 0000 0000 0100 ... */
  /* 0    */ V(15, 12, 1),      /* 372 */
  /* 1    */ V(13, 14, 1),

  /* 0000 0000 0101 ... */
  /* 0    */ V(14, 13, 1),      /* 374 */
  /* 1    */ V(11, 15, 1),

  /* 0000 0000 0111 ... */
  /* 0    */ V(12, 14, 1),      /* 376 */
  /* 1    */ V(14, 12, 1),

  /* 0000 0001 1111 ... */
  /* 0    */ V(10, 14, 1),      /* 378 */
  /* 1    */ V(0, 15, 1)
};

static
union den_mad_huffpair const hufftab16[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 4),
  /* 0011 */ PTR(64, 2),
  /* 0100 */ V(1, 1, 4),
  /* 0101 */ V(0, 1, 4),
  /* 0110 */ V(1, 0, 3),
  /* 0111 */ V(1, 0, 3),
  /* 1000 */ V(0, 0, 1),
  /* 1001 */ V(0, 0, 1),
  /* 1010 */ V(0, 0, 1),
  /* 1011 */ V(0, 0, 1),
  /* 1100 */ V(0, 0, 1),
  /* 1101 */ V(0, 0, 1),
  /* 1110 */ V(0, 0, 1),
  /* 1111 */ V(0, 0, 1),

  /* 0000 ... */
  /* 0000 */ PTR(68, 3),        /* 16 */
  /* 0001 */ PTR(76, 3),
  /* 0010 */ PTR(84, 2),
  /* 0011 */ V(15, 15, 4),
  /* 0100 */ PTR(88, 2),
  /* 0101 */ PTR(92, 1),
  /* 0110 */ PTR(94, 4),
  /* 0111 */ V(15, 2, 4),
  /* 1000 */ PTR(110, 1),
  /* 1001 */ V(1, 15, 4),
  /* 1010 */ V(15, 1, 4),
  /* 1011 */ PTR(112, 4),
  /* 1100 */ PTR(128, 4),
  /* 1101 */ PTR(144, 4),
  /* 1110 */ PTR(160, 4),
  /* 1111 */ PTR(176, 4),

  /* 0001 ... */
  /* 0000 */ PTR(192, 4),       /* 32 */
  /* 0001 */ PTR(208, 3),
  /* 0010 */ PTR(216, 3),
  /* 0011 */ PTR(224, 3),
  /* 0100 */ PTR(232, 3),
  /* 0101 */ PTR(240, 3),
  /* 0110 */ PTR(248, 3),
  /* 0111 */ PTR(256, 3),
  /* 1000 */ PTR(264, 2),
  /* 1001 */ PTR(268, 2),
  /* 1010 */ PTR(272, 1),
  /* 1011 */ PTR(274, 2),
  /* 1100 */ PTR(278, 2),
  /* 1101 */ PTR(282, 1),
  /* 1110 */ V(5, 1, 4),
  /* 1111 */ PTR(284, 1),

  /* 0010 ... */
  /* 0000 */ PTR(286, 1),       /* 48 */
  /* 0001 */ PTR(288, 1),
  /* 0010 */ PTR(290, 1),
  /* 0011 */ V(1, 4, 4),
  /* 0100 */ V(4, 1, 4),
  /* 0101 */ PTR(292, 1),
  /* 0110 */ V(2, 3, 4),
  /* 0111 */ V(3, 2, 4),
  /* 1000 */ V(1, 3, 3),
  /* 1001 */ V(1, 3, 3),
  /* 1010 */ V(3, 1, 3),
  /* 1011 */ V(3, 1, 3),
  /* 1100 */ V(0, 3, 4),
  /* 1101 */ V(3, 0, 4),
  /* 1110 */ V(2, 2, 3),
  /* 1111 */ V(2, 2, 3),

  /* 0011 ... */
  /* 00   */ V(1, 2, 2),        /* 64 */
  /* 01   */ V(2, 1, 2),
  /* 10   */ V(0, 2, 2),
  /* 11   */ V(2, 0, 2),

  /* 0000 0000 ... */
  /* 000  */ V(14, 15, 3),      /* 68 */
  /* 001  */ V(15, 14, 3),
  /* 010  */ V(13, 15, 3),
  /* 011  */ V(15, 13, 3),
  /* 100  */ V(12, 15, 3),
  /* 101  */ V(15, 12, 3),
  /* 110  */ V(11, 15, 3),
  /* 111  */ V(15, 11, 3),

  /* 0000 0001 ... */
  /* 000  */ V(10, 15, 2),      /* 76 */
  /* 001  */ V(10, 15, 2),
  /* 010  */ V(15, 10, 3),
  /* 011  */ V(9, 15, 3),
  /* 100  */ V(15, 9, 3),
  /* 101  */ V(15, 8, 3),
  /* 110  */ V(8, 15, 2),
  /* 111  */ V(8, 15, 2),

  /* 0000 0010 ... */
  /* 00   */ V(7, 15, 2),       /* 84 */
  /* 01   */ V(15, 7, 2),
  /* 10   */ V(6, 15, 2),
  /* 11   */ V(15, 6, 2),

  /* 0000 0100 ... */
  /* 00   */ V(5, 15, 2),       /* 88 */
  /* 01   */ V(15, 5, 2),
  /* 10   */ V(4, 15, 1),
  /* 11   */ V(4, 15, 1),

  /* 0000 0101 ... */
  /* 0    */ V(15, 4, 1),       /* 92 */
  /* 1    */ V(15, 3, 1),

  /* 0000 0110 ... */
  /* 0000 */ V(15, 0, 1),       /* 94 */
  /* 0001 */ V(15, 0, 1),
  /* 0010 */ V(15, 0, 1),
  /* 0011 */ V(15, 0, 1),
  /* 0100 */ V(15, 0, 1),
  /* 0101 */ V(15, 0, 1),
  /* 0110 */ V(15, 0, 1),
  /* 0111 */ V(15, 0, 1),
  /* 1000 */ V(3, 15, 2),
  /* 1001 */ V(3, 15, 2),
  /* 1010 */ V(3, 15, 2),
  /* 1011 */ V(3, 15, 2),
  /* 1100 */ PTR(294, 4),
  /* 1101 */ PTR(310, 3),
  /* 1110 */ PTR(318, 3),
  /* 1111 */ PTR(326, 3),

  /* 0000 1000 ... */
  /* 0    */ V(2, 15, 1),       /* 110 */
  /* 1    */ V(0, 15, 1),

  /* 0000 1011 ... */
  /* 0000 */ PTR(334, 2),       /* 112 */
  /* 0001 */ PTR(338, 2),
  /* 0010 */ PTR(342, 2),
  /* 0011 */ PTR(346, 1),
  /* 0100 */ PTR(348, 2),
  /* 0101 */ PTR(352, 2),
  /* 0110 */ PTR(356, 1),
  /* 0111 */ PTR(358, 2),
  /* 1000 */ PTR(362, 2),
  /* 1001 */ PTR(366, 2),
  /* 1010 */ PTR(370, 2),
  /* 1011 */ V(14, 3, 4),
  /* 1100 */ PTR(374, 1),
  /* 1101 */ PTR(376, 1),
  /* 1110 */ PTR(378, 1),
  /* 1111 */ PTR(380, 1),

  /* 0000 1100 ... */
  /* 0000 */ PTR(382, 1),       /* 128 */
  /* 0001 */ PTR(384, 1),
  /* 0010 */ PTR(386, 1),
  /* 0011 */ V(0, 13, 4),
  /* 0100 */ PTR(388, 1),
  /* 0101 */ PTR(390, 1),
  /* 0110 */ PTR(392, 1),
  /* 0111 */ V(3, 12, 4),
  /* 1000 */ PTR(394, 1),
  /* 1001 */ V(1, 12, 4),
  /* 1010 */ V(12, 0, 4),
  /* 1011 */ PTR(396, 1),
  /* 1100 */ V(14, 2, 3),
  /* 1101 */ V(14, 2, 3),
  /* 1110 */ V(2, 14, 4),
  /* 1111 */ V(1, 14, 4),

  /* 0000 1101 ... */
  /* 0000 */ V(13, 3, 4),       /* 144 */
  /* 0001 */ V(2, 13, 4),
  /* 0010 */ V(13, 2, 4),
  /* 0011 */ V(13, 1, 4),
  /* 0100 */ V(3, 11, 4),
  /* 0101 */ PTR(398, 1),
  /* 0110 */ V(1, 13, 3),
  /* 0111 */ V(1, 13, 3),
  /* 1000 */ V(12, 4, 4),
  /* 1001 */ V(6, 11, 4),
  /* 1010 */ V(12, 3, 4),
  /* 1011 */ V(10, 7, 4),
  /* 1100 */ V(2, 12, 3),
  /* 1101 */ V(2, 12, 3),
  /* 1110 */ V(12, 2, 4),
  /* 1111 */ V(11, 5, 4),

  /* 0000 1110 ... */
  /* 0000 */ V(12, 1, 4),       /* 160 */
  /* 0001 */ V(0, 12, 4),
  /* 0010 */ V(4, 11, 4),
  /* 0011 */ V(11, 4, 4),
  /* 0100 */ V(6, 10, 4),
  /* 0101 */ V(10, 6, 4),
  /* 0110 */ V(11, 3, 3),
  /* 0111 */ V(11, 3, 3),
  /* 1000 */ V(5, 10, 4),
  /* 1001 */ V(10, 5, 4),
  /* 1010 */ V(2, 11, 3),
  /* 1011 */ V(2, 11, 3),
  /* 1100 */ V(11, 2, 3),
  /* 1101 */ V(11, 2, 3),
  /* 1110 */ V(1, 11, 3),
  /* 1111 */ V(1, 11, 3),

  /* 0000 1111 ... */
  /* 0000 */ V(11, 1, 3),       /* 176 */
  /* 0001 */ V(11, 1, 3),
  /* 0010 */ V(0, 11, 4),
  /* 0011 */ V(11, 0, 4),
  /* 0100 */ V(6, 9, 4),
  /* 0101 */ V(9, 6, 4),
  /* 0110 */ V(4, 10, 4),
  /* 0111 */ V(10, 4, 4),
  /* 1000 */ V(7, 8, 4),
  /* 1001 */ V(8, 7, 4),
  /* 1010 */ V(10, 3, 3),
  /* 1011 */ V(10, 3, 3),
  /* 1100 */ V(3, 10, 4),
  /* 1101 */ V(5, 9, 4),
  /* 1110 */ V(2, 10, 3),
  /* 1111 */ V(2, 10, 3),

  /* 0001 0000 ... */
  /* 0000 */ V(9, 5, 4),        /* 192 */
  /* 0001 */ V(6, 8, 4),
  /* 0010 */ V(10, 1, 3),
  /* 0011 */ V(10, 1, 3),
  /* 0100 */ V(8, 6, 4),
  /* 0101 */ V(7, 7, 4),
  /* 0110 */ V(9, 4, 3),
  /* 0111 */ V(9, 4, 3),
  /* 1000 */ V(4, 9, 4),
  /* 1001 */ V(5, 7, 4),
  /* 1010 */ V(6, 7, 3),
  /* 1011 */ V(6, 7, 3),
  /* 1100 */ V(10, 2, 2),
  /* 1101 */ V(10, 2, 2),
  /* 1110 */ V(10, 2, 2),
  /* 1111 */ V(10, 2, 2),

  /* 0001 0001 ... */
  /* 000  */ V(1, 10, 2),       /* 208 */
  /* 001  */ V(1, 10, 2),
  /* 010  */ V(0, 10, 3),
  /* 011  */ V(10, 0, 3),
  /* 100  */ V(3, 9, 3),
  /* 101  */ V(9, 3, 3),
  /* 110  */ V(5, 8, 3),
  /* 111  */ V(8, 5, 3),

  /* 0001 0010 ... */
  /* 000  */ V(2, 9, 2),        /* 216 */
  /* 001  */ V(2, 9, 2),
  /* 010  */ V(9, 2, 2),
  /* 011  */ V(9, 2, 2),
  /* 100  */ V(7, 6, 3),
  /* 101  */ V(0, 9, 3),
  /* 110  */ V(1, 9, 2),
  /* 111  */ V(1, 9, 2),

  /* 0001 0011 ... */
  /* 000  */ V(9, 1, 2),        /* 224 */
  /* 001  */ V(9, 1, 2),
  /* 010  */ V(9, 0, 3),
  /* 011  */ V(4, 8, 3),
  /* 100  */ V(8, 4, 3),
  /* 101  */ V(7, 5, 3),
  /* 110  */ V(3, 8, 3),
  /* 111  */ V(8, 3, 3),

  /* 0001 0100 ... */
  /* 000  */ V(6, 6, 3),        /* 232 */
  /* 001  */ V(2, 8, 3),
  /* 010  */ V(8, 2, 2),
  /* 011  */ V(8, 2, 2),
  /* 100  */ V(4, 7, 3),
  /* 101  */ V(7, 4, 3),
  /* 110  */ V(1, 8, 2),
  /* 111  */ V(1, 8, 2),

  /* 0001 0101 ... */
  /* 000  */ V(8, 1, 2),        /* 240 */
  /* 001  */ V(8, 1, 2),
  /* 010  */ V(8, 0, 2),
  /* 011  */ V(8, 0, 2),
  /* 100  */ V(0, 8, 3),
  /* 101  */ V(5, 6, 3),
  /* 110  */ V(3, 7, 2),
  /* 111  */ V(3, 7, 2),

  /* 0001 0110 ... */
  /* 000  */ V(7, 3, 2),        /* 248 */
  /* 001  */ V(7, 3, 2),
  /* 010  */ V(6, 5, 3),
  /* 011  */ V(4, 6, 3),
  /* 100  */ V(2, 7, 2),
  /* 101  */ V(2, 7, 2),
  /* 110  */ V(7, 2, 2),
  /* 111  */ V(7, 2, 2),

  /* 0001 0111 ... */
  /* 000  */ V(6, 4, 3),        /* 256 */
  /* 001  */ V(5, 5, 3),
  /* 010  */ V(0, 7, 2),
  /* 011  */ V(0, 7, 2),
  /* 100  */ V(1, 7, 1),
  /* 101  */ V(1, 7, 1),
  /* 110  */ V(1, 7, 1),
  /* 111  */ V(1, 7, 1),

  /* 0001 1000 ... */
  /* 00   */ V(7, 1, 1),        /* 264  */
  /* 01   */ V(7, 1, 1),
  /* 10   */ V(7, 0, 2),
  /* 11   */ V(3, 6, 2),

  /* 0001 1001 ... */
  /* 00   */ V(6, 3, 2),        /* 268 */
  /* 01   */ V(4, 5, 2),
  /* 10   */ V(5, 4, 2),
  /* 11   */ V(2, 6, 2),

  /* 0001 1010 ... */
  /* 0    */ V(6, 2, 1),        /* 272 */
  /* 1    */ V(1, 6, 1),

  /* 0001 1011 ... */
  /* 00   */ V(6, 1, 1),        /* 274 */
  /* 01   */ V(6, 1, 1),
  /* 10   */ V(0, 6, 2),
  /* 11   */ V(6, 0, 2),

  /* 0001 1100 ... */
  /* 00   */ V(5, 3, 1),        /* 278 */
  /* 01   */ V(5, 3, 1),
  /* 10   */ V(3, 5, 2),
  /* 11   */ V(4, 4, 2),

  /* 0001 1101 ... */
  /* 0    */ V(2, 5, 1),        /* 282 */
  /* 1    */ V(5, 2, 1),

  /* 0001 1111 ... */
  /* 0    */ V(1, 5, 1),        /* 284 */
  /* 1    */ V(0, 5, 1),

  /* 0010 0000 ... */
  /* 0    */ V(3, 4, 1),        /* 286 */
  /* 1    */ V(4, 3, 1),

  /* 0010 0001 ... */
  /* 0    */ V(5, 0, 1),        /* 288 */
  /* 1    */ V(2, 4, 1),

  /* 0010 0010 ... */
  /* 0    */ V(4, 2, 1),        /* 290 */
  /* 1    */ V(3, 3, 1),

  /* 0010 0101 ... */
  /* 0    */ V(0, 4, 1),        /* 292 */
  /* 1    */ V(4, 0, 1),

  /* 0000 0110 1100 ... */
  /* 0000 */ V(12, 14, 4),      /* 294 */
  /* 0001 */ PTR(400, 1),
  /* 0010 */ V(13, 14, 3),
  /* 0011 */ V(13, 14, 3),
  /* 0100 */ V(14, 9, 3),
  /* 0101 */ V(14, 9, 3),
  /* 0110 */ V(14, 10, 4),
  /* 0111 */ V(13, 9, 4),
  /* 1000 */ V(14, 14, 2),
  /* 1001 */ V(14, 14, 2),
  /* 1010 */ V(14, 14, 2),
  /* 1011 */ V(14, 14, 2),
  /* 1100 */ V(14, 13, 3),
  /* 1101 */ V(14, 13, 3),
  /* 1110 */ V(14, 11, 3),
  /* 1111 */ V(14, 11, 3),

  /* 0000 0110 1101 ... */
  /* 000  */ V(11, 14, 2),      /* 310 */
  /* 001  */ V(11, 14, 2),
  /* 010  */ V(12, 13, 2),
  /* 011  */ V(12, 13, 2),
  /* 100  */ V(13, 12, 3),
  /* 101  */ V(13, 11, 3),
  /* 110  */ V(10, 14, 2),
  /* 111  */ V(10, 14, 2),

  /* 0000 0110 1110 ... */
  /* 000  */ V(12, 12, 2),      /* 318 */
  /* 001  */ V(12, 12, 2),
  /* 010  */ V(10, 13, 3),
  /* 011  */ V(13, 10, 3),
  /* 100  */ V(7, 14, 3),
  /* 101  */ V(10, 12, 3),
  /* 110  */ V(12, 10, 2),
  /* 111  */ V(12, 10, 2),

  /* 0000 0110 1111 ... */
  /* 000  */ V(12, 9, 3),       /* 326 */
  /* 001  */ V(7, 13, 3),
  /* 010  */ V(5, 14, 2),
  /* 011  */ V(5, 14, 2),
  /* 100  */ V(11, 13, 1),
  /* 101  */ V(11, 13, 1),
  /* 110  */ V(11, 13, 1),
  /* 111  */ V(11, 13, 1),

  /* 0000 1011 0000 ... */
  /* 00   */ V(9, 14, 1),       /* 334 */
  /* 01   */ V(9, 14, 1),
  /* 10   */ V(11, 12, 2),
  /* 11   */ V(12, 11, 2),

  /* 0000 1011 0001 ... */
  /* 00   */ V(8, 14, 2),       /* 338 */
  /* 01   */ V(14, 8, 2),
  /* 10   */ V(9, 13, 2),
  /* 11   */ V(14, 7, 2),

  /* 0000 1011 0010 ... */
  /* 00   */ V(11, 11, 2),      /* 342 */
  /* 01   */ V(8, 13, 2),
  /* 10   */ V(13, 8, 2),
  /* 11   */ V(6, 14, 2),

  /* 0000 1011 0011 ... */
  /* 0    */ V(14, 6, 1),       /* 346 */
  /* 1    */ V(9, 12, 1),

  /* 0000 1011 0100 ... */
  /* 00   */ V(10, 11, 2),      /* 348 */
  /* 01   */ V(11, 10, 2),
  /* 10   */ V(14, 5, 2),
  /* 11   */ V(13, 7, 2),

  /* 0000 1011 0101 ... */
  /* 00   */ V(4, 14, 1),       /* 352 */
  /* 01   */ V(4, 14, 1),
  /* 10   */ V(14, 4, 2),
  /* 11   */ V(8, 12, 2),

  /* 0000 1011 0110 ... */
  /* 0    */ V(12, 8, 1),       /* 356 */
  /* 1    */ V(3, 14, 1),

  /* 0000 1011 0111 ... */
  /* 00   */ V(6, 13, 1),       /* 358 */
  /* 01   */ V(6, 13, 1),
  /* 10   */ V(13, 6, 2),
  /* 11   */ V(9, 11, 2),

  /* 0000 1011 1000 ... */
  /* 00   */ V(11, 9, 2),       /* 362 */
  /* 01   */ V(10, 10, 2),
  /* 10   */ V(14, 1, 1),
  /* 11   */ V(14, 1, 1),

  /* 0000 1011 1001 ... */
  /* 00   */ V(13, 4, 1),       /* 366 */
  /* 01   */ V(13, 4, 1),
  /* 10   */ V(11, 8, 2),
  /* 11   */ V(10, 9, 2),

  /* 0000 1011 1010 ... */
  /* 00   */ V(7, 11, 1),       /* 370 */
  /* 01   */ V(7, 11, 1),
  /* 10   */ V(11, 7, 2),
  /* 11   */ V(13, 0, 2),

  /* 0000 1011 1100 ... */
  /* 0    */ V(0, 14, 1),       /* 374 */
  /* 1    */ V(14, 0, 1),

  /* 0000 1011 1101 ... */
  /* 0    */ V(5, 13, 1),       /* 376 */
  /* 1    */ V(13, 5, 1),

  /* 0000 1011 1110 ... */
  /* 0    */ V(7, 12, 1),       /* 378 */
  /* 1    */ V(12, 7, 1),

  /* 0000 1011 1111 ... */
  /* 0    */ V(4, 13, 1),       /* 380 */
  /* 1    */ V(8, 11, 1),

  /* 0000 1100 0000 ... */
  /* 0    */ V(9, 10, 1),       /* 382 */
  /* 1    */ V(6, 12, 1),

  /* 0000 1100 0001 ... */
  /* 0    */ V(12, 6, 1),       /* 384 */
  /* 1    */ V(3, 13, 1),

  /* 0000 1100 0010 ... */
  /* 0    */ V(5, 12, 1),       /* 386 */
  /* 1    */ V(12, 5, 1),

  /* 0000 1100 0100 ... */
  /* 0    */ V(8, 10, 1),       /* 388 */
  /* 1    */ V(10, 8, 1),

  /* 0000 1100 0101 ... */
  /* 0    */ V(9, 9, 1),        /* 390 */
  /* 1    */ V(4, 12, 1),

  /* 0000 1100 0110 ... */
  /* 0    */ V(11, 6, 1),       /* 392 */
  /* 1    */ V(7, 10, 1),

  /* 0000 1100 1000 ... */
  /* 0    */ V(5, 11, 1),       /* 394 */
  /* 1    */ V(8, 9, 1),

  /* 0000 1100 1011 ... */
  /* 0    */ V(9, 8, 1),        /* 396 */
  /* 1    */ V(7, 9, 1),

  /* 0000 1101 0101 ... */
  /* 0    */ V(9, 7, 1),        /* 398 */
  /* 1    */ V(8, 8, 1),

  /* 0000 0110 1100 0001 ... */
  /* 0    */ V(14, 12, 1),      /* 400 */
  /* 1    */ V(13, 13, 1)
};

static
union den_mad_huffpair const hufftab24[] ICONST_ATTR_MPA_HUFFMAN = {
  /* 0000 */ PTR(16, 4),
  /* 0001 */ PTR(32, 4),
  /* 0010 */ PTR(48, 4),
  /* 0011 */ V(15, 15, 4),
  /* 0100 */ PTR(64, 4),
  /* 0101 */ PTR(80, 4),
  /* 0110 */ PTR(96, 4),
  /* 0111 */ PTR(112, 4),
  /* 1000 */ PTR(128, 4),
  /* 1001 */ PTR(144, 4),
  /* 1010 */ PTR(160, 3),
  /* 1011 */ PTR(168, 2),
  /* 1100 */ V(1, 1, 4),
  /* 1101 */ V(0, 1, 4),
  /* 1110 */ V(1, 0, 4),
  /* 1111 */ V(0, 0, 4),

  /* 0000 ... */
  /* 0000 */ V(14, 15, 4),      /* 16 */
  /* 0001 */ V(15, 14, 4),
  /* 0010 */ V(13, 15, 4),
  /* 0011 */ V(15, 13, 4),
  /* 0100 */ V(12, 15, 4),
  /* 0101 */ V(15, 12, 4),
  /* 0110 */ V(11, 15, 4),
  /* 0111 */ V(15, 11, 4),
  /* 1000 */ V(15, 10, 3),
  /* 1001 */ V(15, 10, 3),
  /* 1010 */ V(10, 15, 4),
  /* 1011 */ V(9, 15, 4),
  /* 1100 */ V(15, 9, 3),
  /* 1101 */ V(15, 9, 3),
  /* 1110 */ V(15, 8, 3),
  /* 1111 */ V(15, 8, 3),

  /* 0001 ... */
  /* 0000 */ V(8, 15, 4),       /* 32 */
  /* 0001 */ V(7, 15, 4),
  /* 0010 */ V(15, 7, 3),
  /* 0011 */ V(15, 7, 3),
  /* 0100 */ V(6, 15, 3),
  /* 0101 */ V(6, 15, 3),
  /* 0110 */ V(15, 6, 3),
  /* 0111 */ V(15, 6, 3),
  /* 1000 */ V(5, 15, 3),
  /* 1001 */ V(5, 15, 3),
  /* 1010 */ V(15, 5, 3),
  /* 1011 */ V(15, 5, 3),
  /* 1100 */ V(4, 15, 3),
  /* 1101 */ V(4, 15, 3),
  /* 1110 */ V(15, 4, 3),
  /* 1111 */ V(15, 4, 3),

  /* 0010 ... */
  /* 0000 */ V(3, 15, 3),       /* 48 */
  /* 0001 */ V(3, 15, 3),
  /* 0010 */ V(15, 3, 3),
  /* 0011 */ V(15, 3, 3),
  /* 0100 */ V(2, 15, 3),
  /* 0101 */ V(2, 15, 3),
  /* 0110 */ V(15, 2, 3),
  /* 0111 */ V(15, 2, 3),
  /* 1000 */ V(15, 1, 3),
  /* 1001 */ V(15, 1, 3),
  /* 1010 */ V(1, 15, 4),
  /* 1011 */ V(15, 0, 4),
  /* 1100 */ PTR(172, 3),
  /* 1101 */ PTR(180, 3),
  /* 1110 */ PTR(188, 3),
  /* 1111 */ PTR(196, 3),

  /* 0100 ... */
  /* 0000 */ PTR(204, 4),       /* 64 */
  /* 0001 */ PTR(220, 3),
  /* 0010 */ PTR(228, 3),
  /* 0011 */ PTR(236, 3),
  /* 0100 */ PTR(244, 2),
  /* 0101 */ PTR(248, 2),
  /* 0110 */ PTR(252, 2),
  /* 0111 */ PTR(256, 2),
  /* 1000 */ PTR(260, 2),
  /* 1001 */ PTR(264, 2),
  /* 1010 */ PTR(268, 2),
  /* 1011 */ PTR(272, 2),
  /* 1100 */ PTR(276, 2),
  /* 1101 */ PTR(280, 3),
  /* 1110 */ PTR(288, 2),
  /* 1111 */ PTR(292, 2),

  /* 0101 ... */
  /* 0000 */ PTR(296, 2),       /* 80 */
  /* 0001 */ PTR(300, 3),
  /* 0010 */ PTR(308, 2),
  /* 0011 */ PTR(312, 3),
  /* 0100 */ PTR(320, 1),
  /* 0101 */ PTR(322, 2),
  /* 0110 */ PTR(326, 2),
  /* 0111 */ PTR(330, 1),
  /* 1000 */ PTR(332, 2),
  /* 1001 */ PTR(336, 1),
  /* 1010 */ PTR(338, 1),
  /* 1011 */ PTR(340, 1),
  /* 1100 */ PTR(342, 1),
  /* 1101 */ PTR(344, 1),
  /* 1110 */ PTR(346, 1),
  /* 1111 */ PTR(348, 1),

  /* 0110 ... */
  /* 0000 */ PTR(350, 1),       /* 96 */
  /* 0001 */ PTR(352, 1),
  /* 0010 */ PTR(354, 1),
  /* 0011 */ PTR(356, 1),
  /* 0100 */ PTR(358, 1),
  /* 0101 */ PTR(360, 1),
  /* 0110 */ PTR(362, 1),
  /* 0111 */ PTR(364, 1),
  /* 1000 */ PTR(366, 1),
  /* 1001 */ PTR(368, 1),
  /* 1010 */ PTR(370, 2),
  /* 1011 */ PTR(374, 1),
  /* 1100 */ PTR(376, 2),
  /* 1101 */ V(7, 3, 4),
  /* 1110 */ PTR(380, 1),
  /* 1111 */ V(7, 2, 4),

  /* 0111 ... */
  /* 0000 */ V(4, 6, 4),        /* 112 */
  /* 0001 */ V(6, 4, 4),
  /* 0010 */ V(5, 5, 4),
  /* 0011 */ V(7, 1, 4),
  /* 0100 */ V(3, 6, 4),
  /* 0101 */ V(6, 3, 4),
  /* 0110 */ V(4, 5, 4),
  /* 0111 */ V(5, 4, 4),
  /* 1000 */ V(2, 6, 4),
  /* 1001 */ V(6, 2, 4),
  /* 1010 */ V(1, 6, 4),
  /* 1011 */ V(6, 1, 4),
  /* 1100 */ PTR(382, 1),
  /* 1101 */ V(3, 5, 4),
  /* 1110 */ V(5, 3, 4),
  /* 1111 */ V(4, 4, 4),

  /* 1000 ... */
  /* 0000 */ V(2, 5, 4),        /* 128 */
  /* 0001 */ V(5, 2, 4),
  /* 0010 */ V(1, 5, 4),
  /* 0011 */ PTR(384, 1),
  /* 0100 */ V(5, 1, 3),
  /* 0101 */ V(5, 1, 3),
  /* 0110 */ V(3, 4, 4),
  /* 0111 */ V(4, 3, 4),
  /* 1000 */ V(2, 4, 3),
  /* 1001 */ V(2, 4, 3),
  /* 1010 */ V(4, 2, 3),
  /* 1011 */ V(4, 2, 3),
  /* 1100 */ V(3, 3, 3),
  /* 1101 */ V(3, 3, 3),
  /* 1110 */ V(1, 4, 3),
  /* 1111 */ V(1, 4, 3),

  /* 1001 ... */
  /* 0000 */ V(4, 1, 3),        /* 144 */
  /* 0001 */ V(4, 1, 3),
  /* 0010 */ V(0, 4, 4),
  /* 0011 */ V(4, 0, 4),
  /* 0100 */ V(2, 3, 3),
  /* 0101 */ V(2, 3, 3),
  /* 0110 */ V(3, 2, 3),
  /* 0111 */ V(3, 2, 3),
  /* 1000 */ V(1, 3, 2),
  /* 1001 */ V(1, 3, 2),
  /* 1010 */ V(1, 3, 2),
  /* 1011 */ V(1, 3, 2),
  /* 1100 */ V(3, 1, 2),
  /* 1101 */ V(3, 1, 2),
  /* 1110 */ V(3, 1, 2),
  /* 1111 */ V(3, 1, 2),

  /* 1010 ... */
  /* 000  */ V(0, 3, 3),        /* 160 */
  /* 001  */ V(3, 0, 3),
  /* 010  */ V(2, 2, 2),
  /* 011  */ V(2, 2, 2),
  /* 100  */ V(1, 2, 1),
  /* 101  */ V(1, 2, 1),
  /* 110  */ V(1, 2, 1),
  /* 111  */ V(1, 2, 1),

  /* 1011 ... */
  /* 00   */ V(2, 1, 1),        /* 168 */
  /* 01   */ V(2, 1, 1),
  /* 10   */ V(0, 2, 2),
  /* 11   */ V(2, 0, 2),

  /* 0010 1100 ... */
  /* 000  */ V(0, 15, 1),       /* 172 */
  /* 001  */ V(0, 15, 1),
  /* 010  */ V(0, 15, 1),
  /* 011  */ V(0, 15, 1),
  /* 100  */ V(14, 14, 3),
  /* 101  */ V(13, 14, 3),
  /* 110  */ V(14, 13, 3),
  /* 111  */ V(12, 14, 3),

  /* 0010 1101 ... */
  /* 000  */ V(14, 12, 3),      /* 180 */
  /* 001  */ V(13, 13, 3),
  /* 010  */ V(11, 14, 3),
  /* 011  */ V(14, 11, 3),
  /* 100  */ V(12, 13, 3),
  /* 101  */ V(13, 12, 3),
  /* 110  */ V(10, 14, 3),
  /* 111  */ V(14, 10, 3),

  /* 0010 1110 ... */
  /* 000  */ V(11, 13, 3),      /* 188 */
  /* 001  */ V(13, 11, 3),
  /* 010  */ V(12, 12, 3),
  /* 011  */ V(9, 14, 3),
  /* 100  */ V(14, 9, 3),
  /* 101  */ V(10, 13, 3),
  /* 110  */ V(13, 10, 3),
  /* 111  */ V(11, 12, 3),

  /* 0010 1111 ... */
  /* 000  */ V(12, 11, 3),      /* 196 */
  /* 001  */ V(8, 14, 3),
  /* 010  */ V(14, 8, 3),
  /* 011  */ V(9, 13, 3),
  /* 100  */ V(13, 9, 3),
  /* 101  */ V(7, 14, 3),
  /* 110  */ V(14, 7, 3),
  /* 111  */ V(10, 12, 3),

  /* 0100 0000 ... */
  /* 0000 */ V(12, 10, 3),      /* 204 */
  /* 0001 */ V(12, 10, 3),
  /* 0010 */ V(11, 11, 3),
  /* 0011 */ V(11, 11, 3),
  /* 0100 */ V(8, 13, 3),
  /* 0101 */ V(8, 13, 3),
  /* 0110 */ V(13, 8, 3),
  /* 0111 */ V(13, 8, 3),
  /* 1000 */ V(0, 14, 4),
  /* 1001 */ V(14, 0, 4),
  /* 1010 */ V(0, 13, 3),
  /* 1011 */ V(0, 13, 3),
  /* 1100 */ V(14, 6, 2),
  /* 1101 */ V(14, 6, 2),
  /* 1110 */ V(14, 6, 2),
  /* 1111 */ V(14, 6, 2),

  /* 0100 0001 ... */
  /* 000  */ V(6, 14, 3),       /* 220 */
  /* 001  */ V(9, 12, 3),
  /* 010  */ V(12, 9, 2),
  /* 011  */ V(12, 9, 2),
  /* 100  */ V(5, 14, 2),
  /* 101  */ V(5, 14, 2),
  /* 110  */ V(11, 10, 2),
  /* 111  */ V(11, 10, 2),

  /* 0100 0010 ... */
  /* 000  */ V(14, 5, 2),       /* 228 */
  /* 001  */ V(14, 5, 2),
  /* 010  */ V(10, 11, 3),
  /* 011  */ V(7, 13, 3),
  /* 100  */ V(13, 7, 2),
  /* 101  */ V(13, 7, 2),
  /* 110  */ V(14, 4, 2),
  /* 111  */ V(14, 4, 2),

  /* 0100 0011 ... */
  /* 000  */ V(8, 12, 2),       /* 236 */
  /* 001  */ V(8, 12, 2),
  /* 010  */ V(12, 8, 2),
  /* 011  */ V(12, 8, 2),
  /* 100  */ V(4, 14, 3),
  /* 101  */ V(2, 14, 3),
  /* 110  */ V(3, 14, 2),
  /* 111  */ V(3, 14, 2),

  /* 0100 0100 ... */
  /* 00   */ V(6, 13, 2),       /* 244 */
  /* 01   */ V(13, 6, 2),
  /* 10   */ V(14, 3, 2),
  /* 11   */ V(9, 11, 2),

  /* 0100 0101 ... */
  /* 00   */ V(11, 9, 2),       /* 248 */
  /* 01   */ V(10, 10, 2),
  /* 10   */ V(14, 2, 2),
  /* 11   */ V(1, 14, 2),

  /* 0100 0110 ... */
  /* 00   */ V(14, 1, 2),       /* 252 */
  /* 01   */ V(5, 13, 2),
  /* 10   */ V(13, 5, 2),
  /* 11   */ V(7, 12, 2),

  /* 0100 0111 ... */
  /* 00   */ V(12, 7, 2),       /* 256 */
  /* 01   */ V(4, 13, 2),
  /* 10   */ V(8, 11, 2),
  /* 11   */ V(11, 8, 2),

  /* 0100 1000 ... */
  /* 00   */ V(13, 4, 2),       /* 260 */
  /* 01   */ V(9, 10, 2),
  /* 10   */ V(10, 9, 2),
  /* 11   */ V(6, 12, 2),

  /* 0100 1001 ... */
  /* 00   */ V(12, 6, 2),       /* 264 */
  /* 01   */ V(3, 13, 2),
  /* 10   */ V(13, 3, 2),
  /* 11   */ V(2, 13, 2),

  /* 0100 1010 ... */
  /* 00   */ V(13, 2, 2),       /* 268 */
  /* 01   */ V(1, 13, 2),
  /* 10   */ V(7, 11, 2),
  /* 11   */ V(11, 7, 2),

  /* 0100 1011 ... */
  /* 00   */ V(13, 1, 2),       /* 272 */
  /* 01   */ V(5, 12, 2),
  /* 10   */ V(12, 5, 2),
  /* 11   */ V(8, 10, 2),

  /* 0100 1100 ... */
  /* 00   */ V(10, 8, 2),       /* 276 */
  /* 01   */ V(9, 9, 2),
  /* 10   */ V(4, 12, 2),
  /* 11   */ V(12, 4, 2),

  /* 0100 1101 ... */
  /* 000  */ V(6, 11, 2),       /* 280 */
  /* 001  */ V(6, 11, 2),
  /* 010  */ V(11, 6, 2),
  /* 011  */ V(11, 6, 2),
  /* 100  */ V(13, 0, 3),
  /* 101  */ V(0, 12, 3),
  /* 110  */ V(3, 12, 2),
  /* 111  */ V(3, 12, 2),

  /* 0100 1110 ... */
  /* 00   */ V(12, 3, 2),       /* 288 */
  /* 01   */ V(7, 10, 2),
  /* 10   */ V(10, 7, 2),
  /* 11   */ V(2, 12, 2),

  /* 0100 1111 ... */
  /* 00   */ V(12, 2, 2),       /* 292 */
  /* 01   */ V(5, 11, 2),
  /* 10   */ V(11, 5, 2),
  /* 11   */ V(1, 12, 2),

  /* 0101 0000 ... */
  /* 00   */ V(8, 9, 2),        /* 296 */
  /* 01   */ V(9, 8, 2),
  /* 10   */ V(12, 1, 2),
  /* 11   */ V(4, 11, 2),

  /* 0101 0001 ... */
  /* 000  */ V(12, 0, 3),       /* 300 */
  /* 001  */ V(0, 11, 3),
  /* 010  */ V(3, 11, 2),
  /* 011  */ V(3, 11, 2),
  /* 100  */ V(11, 0, 3),
  /* 101  */ V(0, 10, 3),
  /* 110  */ V(1, 10, 2),
  /* 111  */ V(1, 10, 2),

  /* 0101 0010 ... */
  /* 00   */ V(11, 4, 1),       /* 308 */
  /* 01   */ V(11, 4, 1),
  /* 10   */ V(6, 10, 2),
  /* 11   */ V(10, 6, 2),

  /* 0101 0011 ... */
  /* 000  */ V(7, 9, 2),        /* 312 */
  /* 001  */ V(7, 9, 2),
  /* 010  */ V(9, 7, 2),
  /* 011  */ V(9, 7, 2),
  /* 100  */ V(10, 0, 3),
  /* 101  */ V(0, 9, 3),
  /* 110  */ V(9, 0, 2),
  /* 111  */ V(9, 0, 2),

  /* 0101 0100 ... */
  /* 0    */ V(11, 3, 1),       /* 320 */
  /* 1    */ V(8, 8, 1),

  /* 0101 0101 ... */
  /* 00   */ V(2, 11, 2),       /* 322 */
  /* 01   */ V(5, 10, 2),
  /* 10   */ V(11, 2, 1),
  /* 11   */ V(11, 2, 1),

  /* 0101 0110 ... */
  /* 00   */ V(10, 5, 2),       /* 326 */
  /* 01   */ V(1, 11, 2),
  /* 10   */ V(11, 1, 2),
  /* 11   */ V(6, 9, 2),

  /* 0101 0111 ... */
  /* 0    */ V(9, 6, 1),        /* 330 */
  /* 1    */ V(10, 4, 1),

  /* 0101 1000 ... */
  /* 00   */ V(4, 10, 2),       /* 332 */
  /* 01   */ V(7, 8, 2),
  /* 10   */ V(8, 7, 1),
  /* 11   */ V(8, 7, 1),

  /* 0101 1001 ... */
  /* 0    */ V(3, 10, 1),       /* 336 */
  /* 1    */ V(10, 3, 1),

  /* 0101 1010 ... */
  /* 0    */ V(5, 9, 1),        /* 338 */
  /* 1    */ V(9, 5, 1),

  /* 0101 1011 ... */
  /* 0    */ V(2, 10, 1),       /* 340 */
  /* 1    */ V(10, 2, 1),

  /* 0101 1100 ... */
  /* 0    */ V(10, 1, 1),       /* 342 */
  /* 1    */ V(6, 8, 1),

  /* 0101 1101 ... */
  /* 0    */ V(8, 6, 1),        /* 344 */
  /* 1    */ V(7, 7, 1),

  /* 0101 1110 ... */
  /* 0    */ V(4, 9, 1),        /* 346 */
  /* 1    */ V(9, 4, 1),

  /* 0101 1111 ... */
  /* 0    */ V(3, 9, 1),        /* 348 */
  /* 1    */ V(9, 3, 1),

  /* 0110 0000 ... */
  /* 0    */ V(5, 8, 1),        /* 350 */
  /* 1    */ V(8, 5, 1),

  /* 0110 0001 ... */
  /* 0    */ V(2, 9, 1),        /* 352 */
  /* 1    */ V(6, 7, 1),

  /* 0110 0010 ... */
  /* 0    */ V(7, 6, 1),        /* 354 */
  /* 1    */ V(9, 2, 1),

  /* 0110 0011 ... */
  /* 0    */ V(1, 9, 1),        /* 356 */
  /* 1    */ V(9, 1, 1),

  /* 0110 0100 ... */
  /* 0    */ V(4, 8, 1),        /* 358 */
  /* 1    */ V(8, 4, 1),

  /* 0110 0101 ... */
  /* 0    */ V(5, 7, 1),        /* 360 */
  /* 1    */ V(7, 5, 1),

  /* 0110 0110 ... */
  /* 0    */ V(3, 8, 1),        /* 362 */
  /* 1    */ V(8, 3, 1),

  /* 0110 0111 ... */
  /* 0    */ V(6, 6, 1),        /* 364 */
  /* 1    */ V(2, 8, 1),

  /* 0110 1000 ... */
  /* 0    */ V(8, 2, 1),        /* 366 */
  /* 1    */ V(1, 8, 1),

  /* 0110 1001 ... */
  /* 0    */ V(4, 7, 1),        /* 368 */
  /* 1    */ V(7, 4, 1),

  /* 0110 1010 ... */
  /* 00   */ V(8, 1, 1),        /* 370 */
  /* 01   */ V(8, 1, 1),
  /* 10   */ V(0, 8, 2),
  /* 11   */ V(8, 0, 2),

  /* 0110 1011 ... */
  /* 0    */ V(5, 6, 1),        /* 374 */
  /* 1    */ V(6, 5, 1),

  /* 0110 1100 ... */
  /* 00   */ V(1, 7, 1),        /* 376 */
  /* 01   */ V(1, 7, 1),
  /* 10   */ V(0, 7, 2),
  /* 11   */ V(7, 0, 2),

  /* 0110 1110 ... */
  /* 0    */ V(3, 7, 1),        /* 380  */
  /* 1    */ V(2, 7, 1),

  /* 0111 1100 ... */
  /* 0    */ V(0, 6, 1),        /* 382 */
  /* 1    */ V(6, 0, 1),

  /* 1000 0011 ... */
  /* 0    */ V(0, 5, 1),        /* 384 */
  /* 1    */ V(5, 0, 1)
};

# undef V
# undef PTR

/* external tables */

static union den_mad_huffquad const *const den_mad_huff_quad_table[2] = { hufftabA, hufftabB };

static struct den_mad_hufftable const den_mad_huff_pair_table[32] = {
  /*  0 */ { hufftab0,   0, 0 },
  /*  1 */ { hufftab1,   0, 3 },
  /*  2 */ { hufftab2,   0, 3 },
  /*  3 */ { hufftab3,   0, 3 },
  /*  4 */ { hufftab0,   0, 0 }, /* not used */
  /*  5 */ { hufftab5,   0, 3 },
  /*  6 */ { hufftab6,   0, 4 },
  /*  7 */ { hufftab7,   0, 4 },
  /*  8 */ { hufftab8,   0, 4 },
  /*  9 */ { hufftab9,   0, 4 },
  /* 10 */ { hufftab10,  0, 4 },
  /* 11 */ { hufftab11,  0, 4 },
  /* 12 */ { hufftab12,  0, 4 },
  /* 13 */ { hufftab13,  0, 4 },
  /* 14 */ { hufftab0,   0, 0 }, /* not used */
  /* 15 */ { hufftab15,  0, 4 },
  /* 16 */ { hufftab16,  1, 4 },
  /* 17 */ { hufftab16,  2, 4 },
  /* 18 */ { hufftab16,  3, 4 },
  /* 19 */ { hufftab16,  4, 4 },
  /* 20 */ { hufftab16,  6, 4 },
  /* 21 */ { hufftab16,  8, 4 },
  /* 22 */ { hufftab16, 10, 4 },
  /* 23 */ { hufftab16, 13, 4 },
  /* 24 */ { hufftab24,  4, 4 },
  /* 25 */ { hufftab24,  5, 4 },
  /* 26 */ { hufftab24,  6, 4 },
  /* 27 */ { hufftab24,  7, 4 },
  /* 28 */ { hufftab24,  8, 4 },
  /* 29 */ { hufftab24,  9, 4 },
  /* 30 */ { hufftab24, 11, 4 },
  /* 31 */ { hufftab24, 13, 4 }
};


/* ===== stream.c, ported ===== */

/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

# ifdef HAVE_CONFIG_H
# endif



/*
 * NAME:        stream->init()
 * DESCRIPTION: initialize stream struct
 */
void den_mad_stream_init(struct den_mad_stream *stream)
{
  stream->buffer     = 0;
  stream->bufend     = 0;
  /* rockbox: not used
  stream->skiplen    = 0; */

  stream->sync       = 0;
  stream->freerate   = 0;

  stream->this_frame = 0;
  stream->next_frame = 0;
  den_mad_bit_init(&stream->ptr, 0);

  den_mad_bit_init(&stream->anc_ptr, 0);
  stream->anc_bitlen = 0;

/* rockbox: comment this to avoid allocation in following code. main_data is
 * linked to an array in ../mpa.c before calling this.
  stream->main_data  = 0;
*/
  stream->md_len     = 0;

  stream->options    = 0;
  stream->error      = DENMAD_ERROR_NONE;
}

/*
 * NAME:        stream->finish()
 * DESCRIPTION: deallocate any dynamic memory associated with stream
 */
/* rockbox: not used
void den_mad_stream_finish(struct den_mad_stream *stream)
{
  if (stream->main_data) {
    free(stream->main_data);
    stream->main_data = 0;
  }

  den_mad_bit_finish(&stream->anc_ptr);
  den_mad_bit_finish(&stream->ptr);
} */

/*
 * NAME:        stream->buffer()
 * DESCRIPTION: set stream buffer pointers
 */
void den_mad_stream_buffer(struct den_mad_stream *stream,
                       unsigned char const *buffer, unsigned long length)
{
  stream->buffer = buffer;
  stream->bufend = buffer + length;

  stream->this_frame = buffer;
  stream->next_frame = buffer;

  stream->sync = 1;

  den_mad_bit_init(&stream->ptr, buffer);
}

/*
 * NAME:        stream->skip()
 * DESCRIPTION: arrange to skip bytes before the next frame
 */
/* rockbox: not used
void den_mad_stream_skip(struct den_mad_stream *stream, unsigned long length)
{
  stream->skiplen += length;
} */

/*
 * NAME:        stream->sync()
 * DESCRIPTION: locate the next stream sync word
 */
int den_mad_stream_sync(struct den_mad_stream *stream)
{
  register unsigned char const *ptr, *end;

  ptr = den_mad_bit_nextbyte(&stream->ptr);
  end = stream->bufend;

  while (ptr < end - 1 &&
         !(ptr[0] == 0xff && (ptr[1] & 0xe0) == 0xe0))
    ++ptr;

  if (end - ptr < DENMAD_BUFFER_GUARD)
    return -1;

  den_mad_bit_init(&stream->ptr, ptr);

  return 0;
}


/* ===== frame.c, ported ===== */

/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

# ifdef HAVE_CONFIG_H
# endif



static
unsigned long const bitrate_table[5][15] = {
  /* MPEG-1 */
  { 0,  32000,  64000,  96000, 128000, 160000, 192000, 224000,  /* Layer I   */
       256000, 288000, 320000, 352000, 384000, 416000, 448000 },
  { 0,  32000,  48000,  56000,  64000,  80000,  96000, 112000,  /* Layer II  */
       128000, 160000, 192000, 224000, 256000, 320000, 384000 },
  { 0,  32000,  40000,  48000,  56000,  64000,  80000,  96000,  /* Layer III */
       112000, 128000, 160000, 192000, 224000, 256000, 320000 },

  /* MPEG-2 LSF */
  { 0,  32000,  48000,  56000,  64000,  80000,  96000, 112000,  /* Layer I   */
       128000, 144000, 160000, 176000, 192000, 224000, 256000 },
  { 0,   8000,  16000,  24000,  32000,  40000,  48000,  56000,  /* Layers    */
        64000,  80000,  96000, 112000, 128000, 144000, 160000 } /* II & III  */
};

static
unsigned int const samplerate_table[3] = { 44100, 48000, 32000 };


/*
 * NAME:        header->init()
 * DESCRIPTION: initialize header struct
 */
void den_mad_header_init(struct den_mad_header *header)
{
  header->layer          = 0;
  header->mode           = 0;
  header->mode_extension = 0;
  header->emphasis       = 0;

  header->bitrate        = 0;
  header->samplerate     = 0;

  header->crc_check      = 0;
  header->crc_target     = 0;

  header->flags          = 0;
  header->private_bits   = 0;
/* rockbox: not used
  header->duration       = den_mad_timer_zero;
*/
}

/*
 * NAME:        frame->init()
 * DESCRIPTION: initialize frame struct
 */
void den_mad_frame_init(struct den_mad_frame *frame)
{
  den_mad_header_init(&frame->header);

  frame->options = 0;
/* rockbox: comment this to proper zero this array in den_mad_frame_mute(). overlap
 * is linked to an array in ../mpa.c before calling this.
  frame->overlap = 0;
*/
  den_mad_frame_mute(frame);
}

/*
 * NAME:        frame->finish()
 * DESCRIPTION: deallocate any dynamic memory associated with frame
 */
/* rockbox: unused
void den_mad_frame_finish(struct den_mad_frame *frame)
{
  den_mad_header_finish(&frame->header);

  if (frame->overlap) {
    free(frame->overlap);
    frame->overlap = 0;
  }
}
*/

/*
 * NAME:        decode_header()
 * DESCRIPTION: read header data and following CRC word
 */
static
int decode_header(struct den_mad_header *header, struct den_mad_stream *stream)
{
  unsigned int index;

  header->flags        = 0;
  header->private_bits = 0;

  /* header() */

  /* syncword */
  den_mad_bit_skip(&stream->ptr, 11);

  /* MPEG 2.5 indicator (really part of syncword) */
  if (den_mad_bit_read(&stream->ptr, 1) == 0)
    header->flags |= DENMAD_FLAG_MPEG_2_5_EXT;

  /* ID */
  if (den_mad_bit_read(&stream->ptr, 1) == 0)
    header->flags |= DENMAD_FLAG_LSF_EXT;
  else if (header->flags & DENMAD_FLAG_MPEG_2_5_EXT) {
    stream->error = DENMAD_ERROR_LOSTSYNC;
    return -1;
  }

  /* layer */
  header->layer = (den_mad_layer)(4 - (int)den_mad_bit_read(&stream->ptr, 2));

  if (header->layer == 4) {
    stream->error = DENMAD_ERROR_BADLAYER;
    return -1;
  }

  /* protection_bit */
  if (den_mad_bit_read(&stream->ptr, 1) == 0) {
    header->flags    |= DENMAD_FLAG_PROTECTION;
    header->crc_check = den_mad_bit_crc(stream->ptr, 16, 0xffff);
  }

  /* bitrate_index */
  index = den_mad_bit_read(&stream->ptr, 4);

  if (index == 15) {
    stream->error = DENMAD_ERROR_BADBITRATE;
    return -1;
  }
  if (index == 0) { /* free format: no bounded frame length, refused */
    stream->error = DENMAD_ERROR_BADBITRATE;
    return -1;
  }

  if (header->flags & DENMAD_FLAG_LSF_EXT)
    header->bitrate = bitrate_table[3 + (header->layer >> 1)][index];
  else
    header->bitrate = bitrate_table[header->layer - 1][index];

  /* sampling_frequency */
  index = den_mad_bit_read(&stream->ptr, 2);

  if (index == 3) {
    stream->error = DENMAD_ERROR_BADSAMPLERATE;
    return -1;
  }

  header->samplerate = samplerate_table[index];

  if (header->flags & DENMAD_FLAG_LSF_EXT) {
    header->samplerate /= 2;

    if (header->flags & DENMAD_FLAG_MPEG_2_5_EXT)
      header->samplerate /= 2;
  }

  /* padding_bit */
  if (den_mad_bit_read(&stream->ptr, 1))
    header->flags |= DENMAD_FLAG_PADDING;

  /* private_bit */
  if (den_mad_bit_read(&stream->ptr, 1))
    header->private_bits |= DENMAD_PRIVATE_HEADER;

  /* mode */
  header->mode = (den_mad_mode)(3 - (int)den_mad_bit_read(&stream->ptr, 2));

  /* mode_extension */
  header->mode_extension = den_mad_bit_read(&stream->ptr, 2);

  /* copyright */
  if (den_mad_bit_read(&stream->ptr, 1))
    header->flags |= DENMAD_FLAG_COPYRIGHT;

  /* original/copy */
  if (den_mad_bit_read(&stream->ptr, 1))
    header->flags |= DENMAD_FLAG_ORIGINAL;

  /* emphasis */
  header->emphasis = (den_mad_emphasis)den_mad_bit_read(&stream->ptr, 2);

# if defined(OPT_STRICT)
  /*
   * ISO/IEC 11172-3 says this is a reserved emphasis value, but
   * streams exist which use it anyway. Since the value is not important
   * to the decoder proper, we allow it unless OPT_STRICT is defined.
   */
  if (header->emphasis == DENMAD_EMPHASIS_RESERVED) {
    stream->error = DENMAD_ERROR_BADEMPHASIS;
    return -1;
  }
# endif

  /* error_check() */

  /* crc_check */
  if (header->flags & DENMAD_FLAG_PROTECTION)
    header->crc_target = (unsigned short)den_mad_bit_read(&stream->ptr, 16);

  return 0;
}

/*
 * NAME:        header->decode()
 * DESCRIPTION: read the next frame header from the stream
 */
int den_mad_header_decode(struct den_mad_header *header, struct den_mad_stream *stream)
{
  register unsigned char const *ptr, *end;
  unsigned int pad_slot, N;

  ptr = stream->next_frame;
  end = stream->bufend;

  if (ptr == 0) {
    stream->error = DENMAD_ERROR_BUFPTR;
    goto fail;
  }

  /* stream skip */
  /* rockbox: not used
  if (stream->skiplen) {
    if (!stream->sync)
      ptr = stream->this_frame;

    if (end - ptr < (long) stream->skiplen) {
      stream->skiplen   -= end - ptr;
      stream->next_frame = end;

      stream->error = DENMAD_ERROR_BUFLEN;
      goto fail;
    }

    ptr += stream->skiplen;
    stream->skiplen = 0;

    stream->sync = 1;
  }
  */

 sync:
  /* synchronize */
  if (stream->sync) {
    if (end - ptr < DENMAD_BUFFER_GUARD) {
      stream->next_frame = ptr;

      stream->error = DENMAD_ERROR_BUFLEN;
      goto fail;
    }
    else if (!(ptr[0] == 0xff && (ptr[1] & 0xe0) == 0xe0)) {
      /* mark point where frame sync word was expected */
      stream->this_frame = ptr;
      stream->next_frame = ptr + 1;

      stream->error = DENMAD_ERROR_LOSTSYNC;
      goto fail;
    }
  }
  else {
    den_mad_bit_init(&stream->ptr, ptr);

    if (den_mad_stream_sync(stream) == -1) {
      if (end - stream->next_frame >= DENMAD_BUFFER_GUARD)
        stream->next_frame = end - DENMAD_BUFFER_GUARD;

      stream->error = DENMAD_ERROR_BUFLEN;
      goto fail;
    }

    ptr = den_mad_bit_nextbyte(&stream->ptr);
  }

  /* begin processing */
  stream->this_frame = ptr;
  stream->next_frame = ptr + 1;  /* possibly bogus sync word */

  den_mad_bit_init(&stream->ptr, stream->this_frame);

  if (decode_header(header, stream) == -1)
    goto fail;

  /* calculate frame duration */
  /* rockbox: not used
  den_mad_timer_set(&header->duration, 0,
                32 * DENMAD_NSBSAMPLES(header), header->samplerate);
  */
    

  /* calculate beginning of next frame */
  pad_slot = (header->flags & DENMAD_FLAG_PADDING) ? 1 : 0;

  N = (unsigned int)den_mad_frame_bytes((uint32_t)header->bitrate,
                                        header->samplerate, pad_slot);

  /* verify there is enough data left in buffer to decode this frame */
  if ((long)(N + DENMAD_BUFFER_GUARD) > end - stream->this_frame) {
    stream->next_frame = stream->this_frame;

    stream->error = DENMAD_ERROR_BUFLEN;
    goto fail;
  }

  stream->next_frame = stream->this_frame + N;

  if (!stream->sync) {
    /* check that a valid frame header follows this frame */

    ptr = stream->next_frame;
    if (!(ptr[0] == 0xff && (ptr[1] & 0xe0) == 0xe0)) {
      ptr = stream->next_frame = stream->this_frame + 1;
      goto sync;
    }

    stream->sync = 1;
  }

  header->flags |= DENMAD_FLAG_INCOMPLETE;

  return 0;

 fail:
  stream->sync = 0;

  return -1;
}

/*
 * NAME:        frame->decode()
 * DESCRIPTION: decode a single frame from a bitstream
 */
int den_mad_frame_decode(struct den_mad_frame *frame, struct den_mad_stream *stream)
{
  frame->options = stream->options;

  /* header() */
  /* error_check() */

  if (!(frame->header.flags & DENMAD_FLAG_INCOMPLETE) &&
      den_mad_header_decode(&frame->header, stream) == -1)
    goto fail;

  /* audio_data() */

  frame->header.flags &= ~DENMAD_FLAG_INCOMPLETE;

  if (den_mad_layer_III(stream, frame) == -1) {
    if (!DENMAD_RECOVERABLE(stream->error))
      stream->next_frame = stream->this_frame;

    goto fail;
  }

  /* ancillary_data() */

  if (frame->header.layer != DENMAD_LAYER_III) {
    struct den_mad_bitptr next_frame;

    den_mad_bit_init(&next_frame, stream->next_frame);

    stream->anc_ptr    = stream->ptr;
    stream->anc_bitlen = den_mad_bit_length(&stream->ptr, &next_frame);

    den_mad_bit_finish(&next_frame);
  }
    
 
    
  return 0;

 fail:
  stream->anc_bitlen = 0;
  return -1;
}

/*
 * NAME:        frame->mute()
 * DESCRIPTION: zero all subband values so the frame becomes silent
 */
void den_mad_frame_mute(struct den_mad_frame *frame)
{
  memset((*frame->sbsample_prev), 0, sizeof(*frame->sbsample_prev));
  memset((*frame->sbsample)     , 0, sizeof(*frame->sbsample));
  memset((*frame->overlap)      , 0, sizeof(*frame->overlap));
}


/* ===== layer3.c, ported ===== */

/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

# ifdef HAVE_CONFIG_H
# endif
     


# ifdef HAVE_ASSERT_H
# endif

# ifdef HAVE_LIMITS_H
# else
#  undef  CHAR_BIT
#  define CHAR_BIT  8
# endif


/* depending on the cpu "leftshift32" may be supported or not */
# if defined(CPU_COLDFIRE)
#define MAXLSHIFT 32
#else
#define MAXLSHIFT 31
#endif

/* --- Layer III ----------------------------------------------------------- */

enum {
  count1table_select = 0x01,
  scalefac_scale     = 0x02,
  preflag            = 0x04,
  mixed_block_flag   = 0x08
};

enum {
  I_STEREO  = 0x1,
  MS_STEREO = 0x2
};

struct den_mad_sideinfo {
  unsigned int main_data_begin;
  unsigned int private_bits;

  unsigned int scfsi[2];

  struct den_mad_granule {
    struct den_mad_channel {
      /* from side info */
      unsigned int part2_3_length;
      unsigned int big_values;
      unsigned int global_gain;
      unsigned int scalefac_compress;

      unsigned int flags;
      unsigned int block_type;
      unsigned int table_select[3];
      unsigned int subblock_gain[3];
      unsigned int region0_count;
      unsigned int region1_count;

      /* from main_data */
      unsigned int scalefac[39];       /* scalefac_l and/or scalefac_s */
    } ch[2];
  } gr[2];
};

/*
 * scalefactor bit lengths
 * derived from section 2.4.2.7 of ISO/IEC 11172-3
 */
static
struct {
  unsigned char slen1;
  unsigned char slen2;
} const sflen_table[16] = {
  { 0, 0 }, { 0, 1 }, { 0, 2 }, { 0, 3 },
  { 3, 0 }, { 1, 1 }, { 1, 2 }, { 1, 3 },
  { 2, 1 }, { 2, 2 }, { 2, 3 }, { 3, 1 },
  { 3, 2 }, { 3, 3 }, { 4, 2 }, { 4, 3 }
};

/*
 * number of LSF scalefactor band values
 * derived from section 2.4.3.2 of ISO/IEC 13818-3
 */
static
unsigned char const nsfb_table[6][3][4] = {
  { {  6,  5,  5, 5 },
    {  9,  9,  9, 9 },
    {  6,  9,  9, 9 } },

  { {  6,  5,  7, 3 },
    {  9,  9, 12, 6 },
    {  6,  9, 12, 6 } },

  { { 11, 10,  0, 0 },
    { 18, 18,  0, 0 },
    { 15, 18,  0, 0 } },

  { {  7,  7,  7, 0 },
    { 12, 12, 12, 0 },
    {  6, 15, 12, 0 } },

  { {  6,  6,  6, 3 },
    { 12,  9,  9, 6 },
    {  6, 12,  9, 6 } },

  { {  8,  8,  5, 0 },
    { 15, 12,  9, 0 },
    {  6, 18,  9, 0 } }
};

/*
 * MPEG-1 scalefactor band widths
 * derived from Table B.8 of ISO/IEC 11172-3
 */
static
unsigned char const sfb_48000_long[] = {
   4,  4,  4,  4,  4,  4,  6,  6,  6,   8,  10,
  12, 16, 18, 22, 28, 34, 40, 46, 54,  54, 192
};

static
unsigned char const sfb_44100_long[] = {
   4,  4,  4,  4,  4,  4,  6,  6,  8,   8,  10,
  12, 16, 20, 24, 28, 34, 42, 50, 54,  76, 158
};

static
unsigned char const sfb_32000_long[] = {
   4,  4,  4,  4,  4,  4,  6,  6,  8,  10,  12,
  16, 20, 24, 30, 38, 46, 56, 68, 84, 102,  26
};

static
unsigned char const sfb_48000_short[] = {
   4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  6,
   6,  6,  6,  6,  6, 10, 10, 10, 12, 12, 12, 14, 14,
  14, 16, 16, 16, 20, 20, 20, 26, 26, 26, 66, 66, 66
};

static
unsigned char const sfb_44100_short[] = {
   4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  6,
   6,  6,  8,  8,  8, 10, 10, 10, 12, 12, 12, 14, 14,
  14, 18, 18, 18, 22, 22, 22, 30, 30, 30, 56, 56, 56
};

static
unsigned char const sfb_32000_short[] = {
   4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  4,  6,
   6,  6,  8,  8,  8, 12, 12, 12, 16, 16, 16, 20, 20,
  20, 26, 26, 26, 34, 34, 34, 42, 42, 42, 12, 12, 12
};

static
unsigned char const sfb_48000_mixed[] = {
  /* long */   4,  4,  4,  4,  4,  4,  6,  6,
  /* short */  4,  4,  4,  6,  6,  6,  6,  6,  6, 10,
              10, 10, 12, 12, 12, 14, 14, 14, 16, 16,
              16, 20, 20, 20, 26, 26, 26, 66, 66, 66
};

static
unsigned char const sfb_44100_mixed[] = {
  /* long */   4,  4,  4,  4,  4,  4,  6,  6,
  /* short */  4,  4,  4,  6,  6,  6,  8,  8,  8, 10,
              10, 10, 12, 12, 12, 14, 14, 14, 18, 18,
              18, 22, 22, 22, 30, 30, 30, 56, 56, 56
};

static
unsigned char const sfb_32000_mixed[] = {
  /* long */   4,  4,  4,  4,  4,  4,  6,  6,
  /* short */  4,  4,  4,  6,  6,  6,  8,  8,  8, 12,
              12, 12, 16, 16, 16, 20, 20, 20, 26, 26,
              26, 34, 34, 34, 42, 42, 42, 12, 12, 12
};

/*
 * MPEG-2 scalefactor band widths
 * derived from Table B.2 of ISO/IEC 13818-3
 */
static
unsigned char const sfb_24000_long[] = {
   6,  6,  6,  6,  6,  6,  8, 10, 12,  14,  16,
  18, 22, 26, 32, 38, 46, 54, 62, 70,  76,  36
};

static
unsigned char const sfb_22050_long[] = {
   6,  6,  6,  6,  6,  6,  8, 10, 12,  14,  16,
  20, 24, 28, 32, 38, 46, 52, 60, 68,  58,  54
};

# define sfb_16000_long  sfb_22050_long

static
unsigned char const sfb_24000_short[] = {
   4,  4,  4,  4,  4,  4,  4,  4,  4,  6,  6,  6,  8,
   8,  8, 10, 10, 10, 12, 12, 12, 14, 14, 14, 18, 18,
  18, 24, 24, 24, 32, 32, 32, 44, 44, 44, 12, 12, 12
};

static
unsigned char const sfb_22050_short[] = {
   4,  4,  4,  4,  4,  4,  4,  4,  4,  6,  6,  6,  6,
   6,  6,  8,  8,  8, 10, 10, 10, 14, 14, 14, 18, 18,
  18, 26, 26, 26, 32, 32, 32, 42, 42, 42, 18, 18, 18
};

static
unsigned char const sfb_16000_short[] = {
   4,  4,  4,  4,  4,  4,  4,  4,  4,  6,  6,  6,  8,
   8,  8, 10, 10, 10, 12, 12, 12, 14, 14, 14, 18, 18,
  18, 24, 24, 24, 30, 30, 30, 40, 40, 40, 18, 18, 18
};

static
unsigned char const sfb_24000_mixed[] = {
  /* long */   6,  6,  6,  6,  6,  6,
  /* short */  6,  6,  6,  8,  8,  8, 10, 10, 10, 12,
              12, 12, 14, 14, 14, 18, 18, 18, 24, 24,
              24, 32, 32, 32, 44, 44, 44, 12, 12, 12
};

static
unsigned char const sfb_22050_mixed[] = {
  /* long */   6,  6,  6,  6,  6,  6,
  /* short */  6,  6,  6,  6,  6,  6,  8,  8,  8, 10,
              10, 10, 14, 14, 14, 18, 18, 18, 26, 26,
              26, 32, 32, 32, 42, 42, 42, 18, 18, 18
};

static
unsigned char const sfb_16000_mixed[] = {
  /* long */   6,  6,  6,  6,  6,  6,
  /* short */  6,  6,  6,  8,  8,  8, 10, 10, 10, 12,
              12, 12, 14, 14, 14, 18, 18, 18, 24, 24,
              24, 30, 30, 30, 40, 40, 40, 18, 18, 18
};

/*
 * MPEG 2.5 scalefactor band widths
 * derived from public sources
 */
# define sfb_12000_long  sfb_16000_long
# define sfb_11025_long  sfb_12000_long

static
unsigned char const sfb_8000_long[] = {
  12, 12, 12, 12, 12, 12, 16, 20, 24,  28,  32,
  40, 48, 56, 64, 76, 90,  2,  2,  2,   2,   2
};

# define sfb_12000_short  sfb_16000_short
# define sfb_11025_short  sfb_12000_short

static
unsigned char const sfb_8000_short[] = {
   8,  8,  8,  8,  8,  8,  8,  8,  8, 12, 12, 12, 16,
  16, 16, 20, 20, 20, 24, 24, 24, 28, 28, 28, 36, 36,
  36,  2,  2,  2,  2,  2,  2,  2,  2,  2, 26, 26, 26
};

# define sfb_12000_mixed  sfb_16000_mixed
# define sfb_11025_mixed  sfb_12000_mixed

/* the 8000 Hz short block scalefactor bands do not break after
   the first 36 frequency lines, so this is probably wrong */
static
unsigned char const sfb_8000_mixed[] = {
  /* long */  12, 12, 12,
  /* short */  4,  4,  4,  8,  8,  8, 12, 12, 12, 16, 16, 16,
              20, 20, 20, 24, 24, 24, 28, 28, 28, 36, 36, 36,
               2,  2,  2,  2,  2,  2,  2,  2,  2, 26, 26, 26
};

static
struct {
  unsigned char const *l;
  unsigned char const *s;
  unsigned char const *m;
} const sfbwidth_table[9] = {
  { sfb_48000_long, sfb_48000_short, sfb_48000_mixed },
  { sfb_44100_long, sfb_44100_short, sfb_44100_mixed },
  { sfb_32000_long, sfb_32000_short, sfb_32000_mixed },
  { sfb_24000_long, sfb_24000_short, sfb_24000_mixed },
  { sfb_22050_long, sfb_22050_short, sfb_22050_mixed },
  { sfb_16000_long, sfb_16000_short, sfb_16000_mixed },
  { sfb_12000_long, sfb_12000_short, sfb_12000_mixed },
  { sfb_11025_long, sfb_11025_short, sfb_11025_mixed },
  {  sfb_8000_long,  sfb_8000_short,  sfb_8000_mixed }
};

/*
 * scalefactor band preemphasis (used only when preflag is set)
 * derived from Table B.6 of ISO/IEC 11172-3
 */
static
unsigned char const pretab[22] = {
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0
};

/*
 * table for requantization
 *
 * rq_table[x].mantissa * 2^(rq_table[x].exponent) = x^(4/3)
 *
 * format rq_table: bit31-27=exponent bit26-0=mantissa
 */
static
uint32_t const rq_table[8207] = {
/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

/*
 * This is the lookup table used to compute x^(4/3) for Layer III
 * requantization. To maintain the best possible accuracy, the value is
 * stored as a normalized mantissa with exponent. The requantization
 * algorithm recombines these parts with appropriate scaling.
 */

  /*    0 */ ((uint32_t)0x00000000 | ((uint32_t)(0) << 27)) /* 0.000000000 */,
  /*    1 */ ((uint32_t)0x04000000 | ((uint32_t)(2) << 27)) /* 0.250000000 */,
  /*    2 */ ((uint32_t)0x050a28be | ((uint32_t)(3) << 27)) /* 0.314980262 */,
  /*    3 */ ((uint32_t)0x0453a5cd | ((uint32_t)(4) << 27)) /* 0.270421794 */,
  /*    4 */ ((uint32_t)0x06597fa9 | ((uint32_t)(4) << 27)) /* 0.396850263 */,
  /*    5 */ ((uint32_t)0x04466275 | ((uint32_t)(5) << 27)) /* 0.267183742 */,
  /*    6 */ ((uint32_t)0x05738c72 | ((uint32_t)(5) << 27)) /* 0.340710111 */,
  /*    7 */ ((uint32_t)0x06b1fc81 | ((uint32_t)(5) << 27)) /* 0.418453696 */,
  /*    8 */ ((uint32_t)0x04000000 | ((uint32_t)(6) << 27)) /* 0.250000000 */,
  /*    9 */ ((uint32_t)0x04ae20d7 | ((uint32_t)(6) << 27)) /* 0.292511788 */,
  /*   10 */ ((uint32_t)0x0562d694 | ((uint32_t)(6) << 27)) /* 0.336630420 */,
  /*   11 */ ((uint32_t)0x061dae96 | ((uint32_t)(6) << 27)) /* 0.382246578 */,
  /*   12 */ ((uint32_t)0x06de47f4 | ((uint32_t)(6) << 27)) /* 0.429267841 */,
  /*   13 */ ((uint32_t)0x07a44f7a | ((uint32_t)(6) << 27)) /* 0.477614858 */,
  /*   14 */ ((uint32_t)0x0437be65 | ((uint32_t)(7) << 27)) /* 0.263609310 */,
  /*   15 */ ((uint32_t)0x049fc824 | ((uint32_t)(7) << 27)) /* 0.289009227 */,

  /*   16 */ ((uint32_t)0x050a28be | ((uint32_t)(7) << 27)) /* 0.314980262 */,
  /*   17 */ ((uint32_t)0x0576c6f5 | ((uint32_t)(7) << 27)) /* 0.341498336 */,
  /*   18 */ ((uint32_t)0x05e58c0b | ((uint32_t)(7) << 27)) /* 0.368541759 */,
  /*   19 */ ((uint32_t)0x06566361 | ((uint32_t)(7) << 27)) /* 0.396090870 */,
  /*   20 */ ((uint32_t)0x06c93a2e | ((uint32_t)(7) << 27)) /* 0.424127753 */,
  /*   21 */ ((uint32_t)0x073dff3e | ((uint32_t)(7) << 27)) /* 0.452635998 */,
  /*   22 */ ((uint32_t)0x07b4a2bc | ((uint32_t)(7) << 27)) /* 0.481600510 */,
  /*   23 */ ((uint32_t)0x04168b05 | ((uint32_t)(8) << 27)) /* 0.255503674 */,
  /*   24 */ ((uint32_t)0x0453a5cd | ((uint32_t)(8) << 27)) /* 0.270421794 */,
  /*   25 */ ((uint32_t)0x04919b6a | ((uint32_t)(8) << 27)) /* 0.285548607 */,
  /*   26 */ ((uint32_t)0x04d065fb | ((uint32_t)(8) << 27)) /* 0.300878507 */,
  /*   27 */ ((uint32_t)0x05100000 | ((uint32_t)(8) << 27)) /* 0.316406250 */,
  /*   28 */ ((uint32_t)0x05506451 | ((uint32_t)(8) << 27)) /* 0.332126919 */,
  /*   29 */ ((uint32_t)0x05918e15 | ((uint32_t)(8) << 27)) /* 0.348035890 */,
  /*   30 */ ((uint32_t)0x05d378bb | ((uint32_t)(8) << 27)) /* 0.364128809 */,
  /*   31 */ ((uint32_t)0x06161ff3 | ((uint32_t)(8) << 27)) /* 0.380401563 */,

  /*   32 */ ((uint32_t)0x06597fa9 | ((uint32_t)(8) << 27)) /* 0.396850263 */,
  /*   33 */ ((uint32_t)0x069d9400 | ((uint32_t)(8) << 27)) /* 0.413471222 */,
  /*   34 */ ((uint32_t)0x06e2594c | ((uint32_t)(8) << 27)) /* 0.430260942 */,
  /*   35 */ ((uint32_t)0x0727cc11 | ((uint32_t)(8) << 27)) /* 0.447216097 */,
  /*   36 */ ((uint32_t)0x076de8fc | ((uint32_t)(8) << 27)) /* 0.464333519 */,
  /*   37 */ ((uint32_t)0x07b4ace3 | ((uint32_t)(8) << 27)) /* 0.481610189 */,
  /*   38 */ ((uint32_t)0x07fc14bf | ((uint32_t)(8) << 27)) /* 0.499043224 */,
  /*   39 */ ((uint32_t)0x04220ed7 | ((uint32_t)(9) << 27)) /* 0.258314934 */,
  /*   40 */ ((uint32_t)0x04466275 | ((uint32_t)(9) << 27)) /* 0.267183742 */,
  /*   41 */ ((uint32_t)0x046b03e7 | ((uint32_t)(9) << 27)) /* 0.276126771 */,
  /*   42 */ ((uint32_t)0x048ff1e8 | ((uint32_t)(9) << 27)) /* 0.285142811 */,
  /*   43 */ ((uint32_t)0x04b52b3f | ((uint32_t)(9) << 27)) /* 0.294230696 */,
  /*   44 */ ((uint32_t)0x04daaec0 | ((uint32_t)(9) << 27)) /* 0.303389310 */,
  /*   45 */ ((uint32_t)0x05007b49 | ((uint32_t)(9) << 27)) /* 0.312617576 */,
  /*   46 */ ((uint32_t)0x05268fc6 | ((uint32_t)(9) << 27)) /* 0.321914457 */,
  /*   47 */ ((uint32_t)0x054ceb2a | ((uint32_t)(9) << 27)) /* 0.331278957 */,

  /*   48 */ ((uint32_t)0x05738c72 | ((uint32_t)(9) << 27)) /* 0.340710111 */,
  /*   49 */ ((uint32_t)0x059a72a5 | ((uint32_t)(9) << 27)) /* 0.350206992 */,
  /*   50 */ ((uint32_t)0x05c19cd3 | ((uint32_t)(9) << 27)) /* 0.359768701 */,
  /*   51 */ ((uint32_t)0x05e90a12 | ((uint32_t)(9) << 27)) /* 0.369394372 */,
  /*   52 */ ((uint32_t)0x0610b982 | ((uint32_t)(9) << 27)) /* 0.379083164 */,
  /*   53 */ ((uint32_t)0x0638aa48 | ((uint32_t)(9) << 27)) /* 0.388834268 */,
  /*   54 */ ((uint32_t)0x0660db91 | ((uint32_t)(9) << 27)) /* 0.398646895 */,
  /*   55 */ ((uint32_t)0x06894c90 | ((uint32_t)(9) << 27)) /* 0.408520284 */,
  /*   56 */ ((uint32_t)0x06b1fc81 | ((uint32_t)(9) << 27)) /* 0.418453696 */,
  /*   57 */ ((uint32_t)0x06daeaa1 | ((uint32_t)(9) << 27)) /* 0.428446415 */,
  /*   58 */ ((uint32_t)0x07041636 | ((uint32_t)(9) << 27)) /* 0.438497744 */,
  /*   59 */ ((uint32_t)0x072d7e8b | ((uint32_t)(9) << 27)) /* 0.448607009 */,
  /*   60 */ ((uint32_t)0x075722ef | ((uint32_t)(9) << 27)) /* 0.458773552 */,
  /*   61 */ ((uint32_t)0x078102b8 | ((uint32_t)(9) << 27)) /* 0.468996735 */,
  /*   62 */ ((uint32_t)0x07ab1d3e | ((uint32_t)(9) << 27)) /* 0.479275937 */,
  /*   63 */ ((uint32_t)0x07d571e0 | ((uint32_t)(9) << 27)) /* 0.489610555 */,

  /*   64 */ ((uint32_t)0x04000000 | ((uint32_t)(10) << 27)) /* 0.250000000 */,
  /*   65 */ ((uint32_t)0x04156381 | ((uint32_t)(10) << 27)) /* 0.255221850 */,
  /*   66 */ ((uint32_t)0x042ae32a | ((uint32_t)(10) << 27)) /* 0.260470548 */,
  /*   67 */ ((uint32_t)0x04407eb1 | ((uint32_t)(10) << 27)) /* 0.265745823 */,
  /*   68 */ ((uint32_t)0x045635cf | ((uint32_t)(10) << 27)) /* 0.271047409 */,
  /*   69 */ ((uint32_t)0x046c083e | ((uint32_t)(10) << 27)) /* 0.276375048 */,
  /*   70 */ ((uint32_t)0x0481f5bb | ((uint32_t)(10) << 27)) /* 0.281728487 */,
  /*   71 */ ((uint32_t)0x0497fe03 | ((uint32_t)(10) << 27)) /* 0.287107481 */,
  /*   72 */ ((uint32_t)0x04ae20d7 | ((uint32_t)(10) << 27)) /* 0.292511788 */,
  /*   73 */ ((uint32_t)0x04c45df6 | ((uint32_t)(10) << 27)) /* 0.297941173 */,
  /*   74 */ ((uint32_t)0x04dab524 | ((uint32_t)(10) << 27)) /* 0.303395408 */,
  /*   75 */ ((uint32_t)0x04f12624 | ((uint32_t)(10) << 27)) /* 0.308874267 */,
  /*   76 */ ((uint32_t)0x0507b0bc | ((uint32_t)(10) << 27)) /* 0.314377532 */,
  /*   77 */ ((uint32_t)0x051e54b1 | ((uint32_t)(10) << 27)) /* 0.319904987 */,
  /*   78 */ ((uint32_t)0x053511cb | ((uint32_t)(10) << 27)) /* 0.325456423 */,
  /*   79 */ ((uint32_t)0x054be7d4 | ((uint32_t)(10) << 27)) /* 0.331031635 */,

  /*   80 */ ((uint32_t)0x0562d694 | ((uint32_t)(10) << 27)) /* 0.336630420 */,
  /*   81 */ ((uint32_t)0x0579ddd8 | ((uint32_t)(10) << 27)) /* 0.342252584 */,
  /*   82 */ ((uint32_t)0x0590fd6c | ((uint32_t)(10) << 27)) /* 0.347897931 */,
  /*   83 */ ((uint32_t)0x05a8351c | ((uint32_t)(10) << 27)) /* 0.353566275 */,
  /*   84 */ ((uint32_t)0x05bf84b8 | ((uint32_t)(10) << 27)) /* 0.359257429 */,
  /*   85 */ ((uint32_t)0x05d6ec0e | ((uint32_t)(10) << 27)) /* 0.364971213 */,
  /*   86 */ ((uint32_t)0x05ee6aef | ((uint32_t)(10) << 27)) /* 0.370707448 */,
  /*   87 */ ((uint32_t)0x0606012b | ((uint32_t)(10) << 27)) /* 0.376465960 */,
  /*   88 */ ((uint32_t)0x061dae96 | ((uint32_t)(10) << 27)) /* 0.382246578 */,
  /*   89 */ ((uint32_t)0x06357302 | ((uint32_t)(10) << 27)) /* 0.388049134 */,
  /*   90 */ ((uint32_t)0x064d4e43 | ((uint32_t)(10) << 27)) /* 0.393873464 */,
  /*   91 */ ((uint32_t)0x0665402d | ((uint32_t)(10) << 27)) /* 0.399719406 */,
  /*   92 */ ((uint32_t)0x067d4896 | ((uint32_t)(10) << 27)) /* 0.405586801 */,
  /*   93 */ ((uint32_t)0x06956753 | ((uint32_t)(10) << 27)) /* 0.411475493 */,
  /*   94 */ ((uint32_t)0x06ad9c3d | ((uint32_t)(10) << 27)) /* 0.417385331 */,
  /*   95 */ ((uint32_t)0x06c5e72b | ((uint32_t)(10) << 27)) /* 0.423316162 */,

  /*   96 */ ((uint32_t)0x06de47f4 | ((uint32_t)(10) << 27)) /* 0.429267841 */,
  /*   97 */ ((uint32_t)0x06f6be73 | ((uint32_t)(10) << 27)) /* 0.435240221 */,
  /*   98 */ ((uint32_t)0x070f4a80 | ((uint32_t)(10) << 27)) /* 0.441233161 */,
  /*   99 */ ((uint32_t)0x0727ebf7 | ((uint32_t)(10) << 27)) /* 0.447246519 */,
  /*  100 */ ((uint32_t)0x0740a2b2 | ((uint32_t)(10) << 27)) /* 0.453280160 */,
  /*  101 */ ((uint32_t)0x07596e8d | ((uint32_t)(10) << 27)) /* 0.459333946 */,
  /*  102 */ ((uint32_t)0x07724f64 | ((uint32_t)(10) << 27)) /* 0.465407744 */,
  /*  103 */ ((uint32_t)0x078b4514 | ((uint32_t)(10) << 27)) /* 0.471501425 */,
  /*  104 */ ((uint32_t)0x07a44f7a | ((uint32_t)(10) << 27)) /* 0.477614858 */,
  /*  105 */ ((uint32_t)0x07bd6e75 | ((uint32_t)(10) << 27)) /* 0.483747918 */,
  /*  106 */ ((uint32_t)0x07d6a1e2 | ((uint32_t)(10) << 27)) /* 0.489900479 */,
  /*  107 */ ((uint32_t)0x07efe9a1 | ((uint32_t)(10) << 27)) /* 0.496072418 */,
  /*  108 */ ((uint32_t)0x0404a2c9 | ((uint32_t)(11) << 27)) /* 0.251131807 */,
  /*  109 */ ((uint32_t)0x04115aca | ((uint32_t)(11) << 27)) /* 0.254236974 */,
  /*  110 */ ((uint32_t)0x041e1cc4 | ((uint32_t)(11) << 27)) /* 0.257351652 */,
  /*  111 */ ((uint32_t)0x042ae8a7 | ((uint32_t)(11) << 27)) /* 0.260475783 */,

  /*  112 */ ((uint32_t)0x0437be65 | ((uint32_t)(11) << 27)) /* 0.263609310 */,
  /*  113 */ ((uint32_t)0x04449dee | ((uint32_t)(11) << 27)) /* 0.266752177 */,
  /*  114 */ ((uint32_t)0x04518733 | ((uint32_t)(11) << 27)) /* 0.269904329 */,
  /*  115 */ ((uint32_t)0x045e7a26 | ((uint32_t)(11) << 27)) /* 0.273065710 */,
  /*  116 */ ((uint32_t)0x046b76b9 | ((uint32_t)(11) << 27)) /* 0.276236269 */,
  /*  117 */ ((uint32_t)0x04787cdc | ((uint32_t)(11) << 27)) /* 0.279415952 */,
  /*  118 */ ((uint32_t)0x04858c83 | ((uint32_t)(11) << 27)) /* 0.282604707 */,
  /*  119 */ ((uint32_t)0x0492a59f | ((uint32_t)(11) << 27)) /* 0.285802482 */,
  /*  120 */ ((uint32_t)0x049fc824 | ((uint32_t)(11) << 27)) /* 0.289009227 */,
  /*  121 */ ((uint32_t)0x04acf402 | ((uint32_t)(11) << 27)) /* 0.292224893 */,
  /*  122 */ ((uint32_t)0x04ba292e | ((uint32_t)(11) << 27)) /* 0.295449429 */,
  /*  123 */ ((uint32_t)0x04c7679a | ((uint32_t)(11) << 27)) /* 0.298682788 */,
  /*  124 */ ((uint32_t)0x04d4af3a | ((uint32_t)(11) << 27)) /* 0.301924921 */,
  /*  125 */ ((uint32_t)0x04e20000 | ((uint32_t)(11) << 27)) /* 0.305175781 */,
  /*  126 */ ((uint32_t)0x04ef59e0 | ((uint32_t)(11) << 27)) /* 0.308435322 */,
  /*  127 */ ((uint32_t)0x04fcbcce | ((uint32_t)(11) << 27)) /* 0.311703498 */,

  /*  128 */ ((uint32_t)0x050a28be | ((uint32_t)(11) << 27)) /* 0.314980262 */,
  /*  129 */ ((uint32_t)0x05179da4 | ((uint32_t)(11) << 27)) /* 0.318265572 */,
  /*  130 */ ((uint32_t)0x05251b73 | ((uint32_t)(11) << 27)) /* 0.321559381 */,
  /*  131 */ ((uint32_t)0x0532a220 | ((uint32_t)(11) << 27)) /* 0.324861647 */,
  /*  132 */ ((uint32_t)0x054031a0 | ((uint32_t)(11) << 27)) /* 0.328172327 */,
  /*  133 */ ((uint32_t)0x054dc9e7 | ((uint32_t)(11) << 27)) /* 0.331491377 */,
  /*  134 */ ((uint32_t)0x055b6ae9 | ((uint32_t)(11) << 27)) /* 0.334818756 */,
  /*  135 */ ((uint32_t)0x0569149c | ((uint32_t)(11) << 27)) /* 0.338154423 */,
  /*  136 */ ((uint32_t)0x0576c6f5 | ((uint32_t)(11) << 27)) /* 0.341498336 */,
  /*  137 */ ((uint32_t)0x058481e9 | ((uint32_t)(11) << 27)) /* 0.344850455 */,
  /*  138 */ ((uint32_t)0x0592456d | ((uint32_t)(11) << 27)) /* 0.348210741 */,
  /*  139 */ ((uint32_t)0x05a01176 | ((uint32_t)(11) << 27)) /* 0.351579152 */,
  /*  140 */ ((uint32_t)0x05ade5fa | ((uint32_t)(11) << 27)) /* 0.354955651 */,
  /*  141 */ ((uint32_t)0x05bbc2ef | ((uint32_t)(11) << 27)) /* 0.358340200 */,
  /*  142 */ ((uint32_t)0x05c9a84a | ((uint32_t)(11) << 27)) /* 0.361732758 */,
  /*  143 */ ((uint32_t)0x05d79601 | ((uint32_t)(11) << 27)) /* 0.365133291 */,

  /*  144 */ ((uint32_t)0x05e58c0b | ((uint32_t)(11) << 27)) /* 0.368541759 */,
  /*  145 */ ((uint32_t)0x05f38a5d | ((uint32_t)(11) << 27)) /* 0.371958126 */,
  /*  146 */ ((uint32_t)0x060190ee | ((uint32_t)(11) << 27)) /* 0.375382356 */,
  /*  147 */ ((uint32_t)0x060f9fb3 | ((uint32_t)(11) << 27)) /* 0.378814413 */,
  /*  148 */ ((uint32_t)0x061db6a5 | ((uint32_t)(11) << 27)) /* 0.382254261 */,
  /*  149 */ ((uint32_t)0x062bd5b8 | ((uint32_t)(11) << 27)) /* 0.385701865 */,
  /*  150 */ ((uint32_t)0x0639fce4 | ((uint32_t)(11) << 27)) /* 0.389157191 */,
  /*  151 */ ((uint32_t)0x06482c1f | ((uint32_t)(11) << 27)) /* 0.392620204 */,
  /*  152 */ ((uint32_t)0x06566361 | ((uint32_t)(11) << 27)) /* 0.396090870 */,
  /*  153 */ ((uint32_t)0x0664a2a0 | ((uint32_t)(11) << 27)) /* 0.399569155 */,
  /*  154 */ ((uint32_t)0x0672e9d4 | ((uint32_t)(11) << 27)) /* 0.403055027 */,
  /*  155 */ ((uint32_t)0x068138f3 | ((uint32_t)(11) << 27)) /* 0.406548452 */,
  /*  156 */ ((uint32_t)0x068f8ff5 | ((uint32_t)(11) << 27)) /* 0.410049398 */,
  /*  157 */ ((uint32_t)0x069deed1 | ((uint32_t)(11) << 27)) /* 0.413557833 */,
  /*  158 */ ((uint32_t)0x06ac557f | ((uint32_t)(11) << 27)) /* 0.417073724 */,
  /*  159 */ ((uint32_t)0x06bac3f6 | ((uint32_t)(11) << 27)) /* 0.420597041 */,

  /*  160 */ ((uint32_t)0x06c93a2e | ((uint32_t)(11) << 27)) /* 0.424127753 */,
  /*  161 */ ((uint32_t)0x06d7b81f | ((uint32_t)(11) << 27)) /* 0.427665827 */,
  /*  162 */ ((uint32_t)0x06e63dc0 | ((uint32_t)(11) << 27)) /* 0.431211234 */,
  /*  163 */ ((uint32_t)0x06f4cb09 | ((uint32_t)(11) << 27)) /* 0.434763944 */,
  /*  164 */ ((uint32_t)0x07035ff3 | ((uint32_t)(11) << 27)) /* 0.438323927 */,
  /*  165 */ ((uint32_t)0x0711fc75 | ((uint32_t)(11) << 27)) /* 0.441891153 */,
  /*  166 */ ((uint32_t)0x0720a087 | ((uint32_t)(11) << 27)) /* 0.445465593 */,
  /*  167 */ ((uint32_t)0x072f4c22 | ((uint32_t)(11) << 27)) /* 0.449047217 */,
  /*  168 */ ((uint32_t)0x073dff3e | ((uint32_t)(11) << 27)) /* 0.452635998 */,
  /*  169 */ ((uint32_t)0x074cb9d3 | ((uint32_t)(11) << 27)) /* 0.456231906 */,
  /*  170 */ ((uint32_t)0x075b7bdb | ((uint32_t)(11) << 27)) /* 0.459834914 */,
  /*  171 */ ((uint32_t)0x076a454c | ((uint32_t)(11) << 27)) /* 0.463444993 */,
  /*  172 */ ((uint32_t)0x07791620 | ((uint32_t)(11) << 27)) /* 0.467062117 */,
  /*  173 */ ((uint32_t)0x0787ee50 | ((uint32_t)(11) << 27)) /* 0.470686258 */,
  /*  174 */ ((uint32_t)0x0796cdd4 | ((uint32_t)(11) << 27)) /* 0.474317388 */,
  /*  175 */ ((uint32_t)0x07a5b4a5 | ((uint32_t)(11) << 27)) /* 0.477955481 */,

  /*  176 */ ((uint32_t)0x07b4a2bc | ((uint32_t)(11) << 27)) /* 0.481600510 */,
  /*  177 */ ((uint32_t)0x07c39812 | ((uint32_t)(11) << 27)) /* 0.485252449 */,
  /*  178 */ ((uint32_t)0x07d294a0 | ((uint32_t)(11) << 27)) /* 0.488911273 */,
  /*  179 */ ((uint32_t)0x07e1985f | ((uint32_t)(11) << 27)) /* 0.492576954 */,
  /*  180 */ ((uint32_t)0x07f0a348 | ((uint32_t)(11) << 27)) /* 0.496249468 */,
  /*  181 */ ((uint32_t)0x07ffb554 | ((uint32_t)(11) << 27)) /* 0.499928790 */,
  /*  182 */ ((uint32_t)0x0407673f | ((uint32_t)(12) << 27)) /* 0.251807447 */,
  /*  183 */ ((uint32_t)0x040ef75e | ((uint32_t)(12) << 27)) /* 0.253653877 */,
  /*  184 */ ((uint32_t)0x04168b05 | ((uint32_t)(12) << 27)) /* 0.255503674 */,
  /*  185 */ ((uint32_t)0x041e2230 | ((uint32_t)(12) << 27)) /* 0.257356825 */,
  /*  186 */ ((uint32_t)0x0425bcdd | ((uint32_t)(12) << 27)) /* 0.259213318 */,
  /*  187 */ ((uint32_t)0x042d5b07 | ((uint32_t)(12) << 27)) /* 0.261073141 */,
  /*  188 */ ((uint32_t)0x0434fcad | ((uint32_t)(12) << 27)) /* 0.262936282 */,
  /*  189 */ ((uint32_t)0x043ca1c9 | ((uint32_t)(12) << 27)) /* 0.264802730 */,
  /*  190 */ ((uint32_t)0x04444a5a | ((uint32_t)(12) << 27)) /* 0.266672472 */,
  /*  191 */ ((uint32_t)0x044bf65d | ((uint32_t)(12) << 27)) /* 0.268545497 */,

  /*  192 */ ((uint32_t)0x0453a5cd | ((uint32_t)(12) << 27)) /* 0.270421794 */,
  /*  193 */ ((uint32_t)0x045b58a9 | ((uint32_t)(12) << 27)) /* 0.272301352 */,
  /*  194 */ ((uint32_t)0x04630eed | ((uint32_t)(12) << 27)) /* 0.274184158 */,
  /*  195 */ ((uint32_t)0x046ac896 | ((uint32_t)(12) << 27)) /* 0.276070203 */,
  /*  196 */ ((uint32_t)0x047285a2 | ((uint32_t)(12) << 27)) /* 0.277959474 */,
  /*  197 */ ((uint32_t)0x047a460c | ((uint32_t)(12) << 27)) /* 0.279851960 */,
  /*  198 */ ((uint32_t)0x048209d3 | ((uint32_t)(12) << 27)) /* 0.281747652 */,
  /*  199 */ ((uint32_t)0x0489d0f4 | ((uint32_t)(12) << 27)) /* 0.283646538 */,
  /*  200 */ ((uint32_t)0x04919b6a | ((uint32_t)(12) << 27)) /* 0.285548607 */,
  /*  201 */ ((uint32_t)0x04996935 | ((uint32_t)(12) << 27)) /* 0.287453849 */,
  /*  202 */ ((uint32_t)0x04a13a50 | ((uint32_t)(12) << 27)) /* 0.289362253 */,
  /*  203 */ ((uint32_t)0x04a90eba | ((uint32_t)(12) << 27)) /* 0.291273810 */,
  /*  204 */ ((uint32_t)0x04b0e66e | ((uint32_t)(12) << 27)) /* 0.293188507 */,
  /*  205 */ ((uint32_t)0x04b8c16c | ((uint32_t)(12) << 27)) /* 0.295106336 */,
  /*  206 */ ((uint32_t)0x04c09faf | ((uint32_t)(12) << 27)) /* 0.297027285 */,
  /*  207 */ ((uint32_t)0x04c88135 | ((uint32_t)(12) << 27)) /* 0.298951346 */,

  /*  208 */ ((uint32_t)0x04d065fb | ((uint32_t)(12) << 27)) /* 0.300878507 */,
  /*  209 */ ((uint32_t)0x04d84dff | ((uint32_t)(12) << 27)) /* 0.302808759 */,
  /*  210 */ ((uint32_t)0x04e0393e | ((uint32_t)(12) << 27)) /* 0.304742092 */,
  /*  211 */ ((uint32_t)0x04e827b6 | ((uint32_t)(12) << 27)) /* 0.306678497 */,
  /*  212 */ ((uint32_t)0x04f01963 | ((uint32_t)(12) << 27)) /* 0.308617963 */,
  /*  213 */ ((uint32_t)0x04f80e44 | ((uint32_t)(12) << 27)) /* 0.310560480 */,
  /*  214 */ ((uint32_t)0x05000655 | ((uint32_t)(12) << 27)) /* 0.312506041 */,
  /*  215 */ ((uint32_t)0x05080195 | ((uint32_t)(12) << 27)) /* 0.314454634 */,
  /*  216 */ ((uint32_t)0x05100000 | ((uint32_t)(12) << 27)) /* 0.316406250 */,
  /*  217 */ ((uint32_t)0x05180194 | ((uint32_t)(12) << 27)) /* 0.318360880 */,
  /*  218 */ ((uint32_t)0x0520064f | ((uint32_t)(12) << 27)) /* 0.320318516 */,
  /*  219 */ ((uint32_t)0x05280e2d | ((uint32_t)(12) << 27)) /* 0.322279147 */,
  /*  220 */ ((uint32_t)0x0530192e | ((uint32_t)(12) << 27)) /* 0.324242764 */,
  /*  221 */ ((uint32_t)0x0538274e | ((uint32_t)(12) << 27)) /* 0.326209359 */,
  /*  222 */ ((uint32_t)0x0540388a | ((uint32_t)(12) << 27)) /* 0.328178922 */,
  /*  223 */ ((uint32_t)0x05484ce2 | ((uint32_t)(12) << 27)) /* 0.330151445 */,

  /*  224 */ ((uint32_t)0x05506451 | ((uint32_t)(12) << 27)) /* 0.332126919 */,
  /*  225 */ ((uint32_t)0x05587ed5 | ((uint32_t)(12) << 27)) /* 0.334105334 */,
  /*  226 */ ((uint32_t)0x05609c6e | ((uint32_t)(12) << 27)) /* 0.336086683 */,
  /*  227 */ ((uint32_t)0x0568bd17 | ((uint32_t)(12) << 27)) /* 0.338070956 */,
  /*  228 */ ((uint32_t)0x0570e0cf | ((uint32_t)(12) << 27)) /* 0.340058145 */,
  /*  229 */ ((uint32_t)0x05790793 | ((uint32_t)(12) << 27)) /* 0.342048241 */,
  /*  230 */ ((uint32_t)0x05813162 | ((uint32_t)(12) << 27)) /* 0.344041237 */,
  /*  231 */ ((uint32_t)0x05895e39 | ((uint32_t)(12) << 27)) /* 0.346037122 */,
  /*  232 */ ((uint32_t)0x05918e15 | ((uint32_t)(12) << 27)) /* 0.348035890 */,
  /*  233 */ ((uint32_t)0x0599c0f4 | ((uint32_t)(12) << 27)) /* 0.350037532 */,
  /*  234 */ ((uint32_t)0x05a1f6d5 | ((uint32_t)(12) << 27)) /* 0.352042040 */,
  /*  235 */ ((uint32_t)0x05aa2fb5 | ((uint32_t)(12) << 27)) /* 0.354049405 */,
  /*  236 */ ((uint32_t)0x05b26b92 | ((uint32_t)(12) << 27)) /* 0.356059619 */,
  /*  237 */ ((uint32_t)0x05baaa69 | ((uint32_t)(12) << 27)) /* 0.358072674 */,
  /*  238 */ ((uint32_t)0x05c2ec39 | ((uint32_t)(12) << 27)) /* 0.360088563 */,
  /*  239 */ ((uint32_t)0x05cb3100 | ((uint32_t)(12) << 27)) /* 0.362107278 */,

  /*  240 */ ((uint32_t)0x05d378bb | ((uint32_t)(12) << 27)) /* 0.364128809 */,
  /*  241 */ ((uint32_t)0x05dbc368 | ((uint32_t)(12) << 27)) /* 0.366153151 */,
  /*  242 */ ((uint32_t)0x05e41105 | ((uint32_t)(12) << 27)) /* 0.368180294 */,
  /*  243 */ ((uint32_t)0x05ec6190 | ((uint32_t)(12) << 27)) /* 0.370210231 */,
  /*  244 */ ((uint32_t)0x05f4b507 | ((uint32_t)(12) << 27)) /* 0.372242955 */,
  /*  245 */ ((uint32_t)0x05fd0b68 | ((uint32_t)(12) << 27)) /* 0.374278458 */,
  /*  246 */ ((uint32_t)0x060564b1 | ((uint32_t)(12) << 27)) /* 0.376316732 */,
  /*  247 */ ((uint32_t)0x060dc0e0 | ((uint32_t)(12) << 27)) /* 0.378357769 */,
  /*  248 */ ((uint32_t)0x06161ff3 | ((uint32_t)(12) << 27)) /* 0.380401563 */,
  /*  249 */ ((uint32_t)0x061e81e8 | ((uint32_t)(12) << 27)) /* 0.382448106 */,
  /*  250 */ ((uint32_t)0x0626e6bc | ((uint32_t)(12) << 27)) /* 0.384497391 */,
  /*  251 */ ((uint32_t)0x062f4e6f | ((uint32_t)(12) << 27)) /* 0.386549409 */,
  /*  252 */ ((uint32_t)0x0637b8fd | ((uint32_t)(12) << 27)) /* 0.388604155 */,
  /*  253 */ ((uint32_t)0x06402666 | ((uint32_t)(12) << 27)) /* 0.390661620 */,
  /*  254 */ ((uint32_t)0x064896a7 | ((uint32_t)(12) << 27)) /* 0.392721798 */,
  /*  255 */ ((uint32_t)0x065109be | ((uint32_t)(12) << 27)) /* 0.394784681 */,

  /*  256 */ ((uint32_t)0x06597fa9 | ((uint32_t)(12) << 27)) /* 0.396850263 */,
  /*  257 */ ((uint32_t)0x0661f867 | ((uint32_t)(12) << 27)) /* 0.398918536 */,
  /*  258 */ ((uint32_t)0x066a73f5 | ((uint32_t)(12) << 27)) /* 0.400989493 */,
  /*  259 */ ((uint32_t)0x0672f252 | ((uint32_t)(12) << 27)) /* 0.403063128 */,
  /*  260 */ ((uint32_t)0x067b737c | ((uint32_t)(12) << 27)) /* 0.405139433 */,
  /*  261 */ ((uint32_t)0x0683f771 | ((uint32_t)(12) << 27)) /* 0.407218402 */,
  /*  262 */ ((uint32_t)0x068c7e2f | ((uint32_t)(12) << 27)) /* 0.409300027 */,
  /*  263 */ ((uint32_t)0x069507b5 | ((uint32_t)(12) << 27)) /* 0.411384303 */,
  /*  264 */ ((uint32_t)0x069d9400 | ((uint32_t)(12) << 27)) /* 0.413471222 */,
  /*  265 */ ((uint32_t)0x06a6230f | ((uint32_t)(12) << 27)) /* 0.415560778 */,
  /*  266 */ ((uint32_t)0x06aeb4e0 | ((uint32_t)(12) << 27)) /* 0.417652964 */,
  /*  267 */ ((uint32_t)0x06b74971 | ((uint32_t)(12) << 27)) /* 0.419747773 */,
  /*  268 */ ((uint32_t)0x06bfe0c0 | ((uint32_t)(12) << 27)) /* 0.421845199 */,
  /*  269 */ ((uint32_t)0x06c87acc | ((uint32_t)(12) << 27)) /* 0.423945235 */,
  /*  270 */ ((uint32_t)0x06d11794 | ((uint32_t)(12) << 27)) /* 0.426047876 */,
  /*  271 */ ((uint32_t)0x06d9b714 | ((uint32_t)(12) << 27)) /* 0.428153114 */,

  /*  272 */ ((uint32_t)0x06e2594c | ((uint32_t)(12) << 27)) /* 0.430260942 */,
  /*  273 */ ((uint32_t)0x06eafe3a | ((uint32_t)(12) << 27)) /* 0.432371356 */,
  /*  274 */ ((uint32_t)0x06f3a5dc | ((uint32_t)(12) << 27)) /* 0.434484348 */,
  /*  275 */ ((uint32_t)0x06fc5030 | ((uint32_t)(12) << 27)) /* 0.436599912 */,
  /*  276 */ ((uint32_t)0x0704fd35 | ((uint32_t)(12) << 27)) /* 0.438718042 */,
  /*  277 */ ((uint32_t)0x070dacea | ((uint32_t)(12) << 27)) /* 0.440838732 */,
  /*  278 */ ((uint32_t)0x07165f4b | ((uint32_t)(12) << 27)) /* 0.442961975 */,
  /*  279 */ ((uint32_t)0x071f1459 | ((uint32_t)(12) << 27)) /* 0.445087765 */,
  /*  280 */ ((uint32_t)0x0727cc11 | ((uint32_t)(12) << 27)) /* 0.447216097 */,
  /*  281 */ ((uint32_t)0x07308671 | ((uint32_t)(12) << 27)) /* 0.449346964 */,
  /*  282 */ ((uint32_t)0x07394378 | ((uint32_t)(12) << 27)) /* 0.451480360 */,
  /*  283 */ ((uint32_t)0x07420325 | ((uint32_t)(12) << 27)) /* 0.453616280 */,
  /*  284 */ ((uint32_t)0x074ac575 | ((uint32_t)(12) << 27)) /* 0.455754717 */,
  /*  285 */ ((uint32_t)0x07538a67 | ((uint32_t)(12) << 27)) /* 0.457895665 */,
  /*  286 */ ((uint32_t)0x075c51fa | ((uint32_t)(12) << 27)) /* 0.460039119 */,
  /*  287 */ ((uint32_t)0x07651c2c | ((uint32_t)(12) << 27)) /* 0.462185072 */,

  /*  288 */ ((uint32_t)0x076de8fc | ((uint32_t)(12) << 27)) /* 0.464333519 */,
  /*  289 */ ((uint32_t)0x0776b867 | ((uint32_t)(12) << 27)) /* 0.466484455 */,
  /*  290 */ ((uint32_t)0x077f8a6d | ((uint32_t)(12) << 27)) /* 0.468637872 */,
  /*  291 */ ((uint32_t)0x07885f0b | ((uint32_t)(12) << 27)) /* 0.470793767 */,
  /*  292 */ ((uint32_t)0x07913641 | ((uint32_t)(12) << 27)) /* 0.472952132 */,
  /*  293 */ ((uint32_t)0x079a100c | ((uint32_t)(12) << 27)) /* 0.475112962 */,
  /*  294 */ ((uint32_t)0x07a2ec6c | ((uint32_t)(12) << 27)) /* 0.477276252 */,
  /*  295 */ ((uint32_t)0x07abcb5f | ((uint32_t)(12) << 27)) /* 0.479441997 */,
  /*  296 */ ((uint32_t)0x07b4ace3 | ((uint32_t)(12) << 27)) /* 0.481610189 */,
  /*  297 */ ((uint32_t)0x07bd90f6 | ((uint32_t)(12) << 27)) /* 0.483780825 */,
  /*  298 */ ((uint32_t)0x07c67798 | ((uint32_t)(12) << 27)) /* 0.485953899 */,
  /*  299 */ ((uint32_t)0x07cf60c7 | ((uint32_t)(12) << 27)) /* 0.488129404 */,
  /*  300 */ ((uint32_t)0x07d84c81 | ((uint32_t)(12) << 27)) /* 0.490307336 */,
  /*  301 */ ((uint32_t)0x07e13ac5 | ((uint32_t)(12) << 27)) /* 0.492487690 */,
  /*  302 */ ((uint32_t)0x07ea2b92 | ((uint32_t)(12) << 27)) /* 0.494670459 */,
  /*  303 */ ((uint32_t)0x07f31ee6 | ((uint32_t)(12) << 27)) /* 0.496855639 */,

  /*  304 */ ((uint32_t)0x07fc14bf | ((uint32_t)(12) << 27)) /* 0.499043224 */,
  /*  305 */ ((uint32_t)0x0402868e | ((uint32_t)(13) << 27)) /* 0.250616605 */,
  /*  306 */ ((uint32_t)0x040703ff | ((uint32_t)(13) << 27)) /* 0.251712795 */,
  /*  307 */ ((uint32_t)0x040b82b0 | ((uint32_t)(13) << 27)) /* 0.252810180 */,
  /*  308 */ ((uint32_t)0x041002a1 | ((uint32_t)(13) << 27)) /* 0.253908756 */,
  /*  309 */ ((uint32_t)0x041483d1 | ((uint32_t)(13) << 27)) /* 0.255008523 */,
  /*  310 */ ((uint32_t)0x04190640 | ((uint32_t)(13) << 27)) /* 0.256109476 */,
  /*  311 */ ((uint32_t)0x041d89ed | ((uint32_t)(13) << 27)) /* 0.257211614 */,
  /*  312 */ ((uint32_t)0x04220ed7 | ((uint32_t)(13) << 27)) /* 0.258314934 */,
  /*  313 */ ((uint32_t)0x042694fe | ((uint32_t)(13) << 27)) /* 0.259419433 */,
  /*  314 */ ((uint32_t)0x042b1c60 | ((uint32_t)(13) << 27)) /* 0.260525110 */,
  /*  315 */ ((uint32_t)0x042fa4fe | ((uint32_t)(13) << 27)) /* 0.261631960 */,
  /*  316 */ ((uint32_t)0x04342ed7 | ((uint32_t)(13) << 27)) /* 0.262739982 */,
  /*  317 */ ((uint32_t)0x0438b9e9 | ((uint32_t)(13) << 27)) /* 0.263849174 */,
  /*  318 */ ((uint32_t)0x043d4635 | ((uint32_t)(13) << 27)) /* 0.264959533 */,
  /*  319 */ ((uint32_t)0x0441d3b9 | ((uint32_t)(13) << 27)) /* 0.266071056 */,

  /*  320 */ ((uint32_t)0x04466275 | ((uint32_t)(13) << 27)) /* 0.267183742 */,
  /*  321 */ ((uint32_t)0x044af269 | ((uint32_t)(13) << 27)) /* 0.268297587 */,
  /*  322 */ ((uint32_t)0x044f8393 | ((uint32_t)(13) << 27)) /* 0.269412589 */,
  /*  323 */ ((uint32_t)0x045415f3 | ((uint32_t)(13) << 27)) /* 0.270528746 */,
  /*  324 */ ((uint32_t)0x0458a989 | ((uint32_t)(13) << 27)) /* 0.271646056 */,
  /*  325 */ ((uint32_t)0x045d3e53 | ((uint32_t)(13) << 27)) /* 0.272764515 */,
  /*  326 */ ((uint32_t)0x0461d451 | ((uint32_t)(13) << 27)) /* 0.273884123 */,
  /*  327 */ ((uint32_t)0x04666b83 | ((uint32_t)(13) << 27)) /* 0.275004875 */,
  /*  328 */ ((uint32_t)0x046b03e7 | ((uint32_t)(13) << 27)) /* 0.276126771 */,
  /*  329 */ ((uint32_t)0x046f9d7e | ((uint32_t)(13) << 27)) /* 0.277249808 */,
  /*  330 */ ((uint32_t)0x04743847 | ((uint32_t)(13) << 27)) /* 0.278373983 */,
  /*  331 */ ((uint32_t)0x0478d440 | ((uint32_t)(13) << 27)) /* 0.279499294 */,
  /*  332 */ ((uint32_t)0x047d716a | ((uint32_t)(13) << 27)) /* 0.280625739 */,
  /*  333 */ ((uint32_t)0x04820fc3 | ((uint32_t)(13) << 27)) /* 0.281753315 */,
  /*  334 */ ((uint32_t)0x0486af4c | ((uint32_t)(13) << 27)) /* 0.282882021 */,
  /*  335 */ ((uint32_t)0x048b5003 | ((uint32_t)(13) << 27)) /* 0.284011853 */,

  /*  336 */ ((uint32_t)0x048ff1e8 | ((uint32_t)(13) << 27)) /* 0.285142811 */,
  /*  337 */ ((uint32_t)0x049494fb | ((uint32_t)(13) << 27)) /* 0.286274891 */,
  /*  338 */ ((uint32_t)0x0499393a | ((uint32_t)(13) << 27)) /* 0.287408091 */,
  /*  339 */ ((uint32_t)0x049ddea5 | ((uint32_t)(13) << 27)) /* 0.288542409 */,
  /*  340 */ ((uint32_t)0x04a2853c | ((uint32_t)(13) << 27)) /* 0.289677844 */,
  /*  341 */ ((uint32_t)0x04a72cfe | ((uint32_t)(13) << 27)) /* 0.290814392 */,
  /*  342 */ ((uint32_t)0x04abd5ea | ((uint32_t)(13) << 27)) /* 0.291952051 */,
  /*  343 */ ((uint32_t)0x04b08000 | ((uint32_t)(13) << 27)) /* 0.293090820 */,
  /*  344 */ ((uint32_t)0x04b52b3f | ((uint32_t)(13) << 27)) /* 0.294230696 */,
  /*  345 */ ((uint32_t)0x04b9d7a7 | ((uint32_t)(13) << 27)) /* 0.295371678 */,
  /*  346 */ ((uint32_t)0x04be8537 | ((uint32_t)(13) << 27)) /* 0.296513762 */,
  /*  347 */ ((uint32_t)0x04c333ee | ((uint32_t)(13) << 27)) /* 0.297656947 */,
  /*  348 */ ((uint32_t)0x04c7e3cc | ((uint32_t)(13) << 27)) /* 0.298801231 */,
  /*  349 */ ((uint32_t)0x04cc94d1 | ((uint32_t)(13) << 27)) /* 0.299946611 */,
  /*  350 */ ((uint32_t)0x04d146fb | ((uint32_t)(13) << 27)) /* 0.301093085 */,
  /*  351 */ ((uint32_t)0x04d5fa4b | ((uint32_t)(13) << 27)) /* 0.302240653 */,

  /*  352 */ ((uint32_t)0x04daaec0 | ((uint32_t)(13) << 27)) /* 0.303389310 */,
  /*  353 */ ((uint32_t)0x04df6458 | ((uint32_t)(13) << 27)) /* 0.304539056 */,
  /*  354 */ ((uint32_t)0x04e41b14 | ((uint32_t)(13) << 27)) /* 0.305689888 */,
  /*  355 */ ((uint32_t)0x04e8d2f3 | ((uint32_t)(13) << 27)) /* 0.306841804 */,
  /*  356 */ ((uint32_t)0x04ed8bf5 | ((uint32_t)(13) << 27)) /* 0.307994802 */,
  /*  357 */ ((uint32_t)0x04f24618 | ((uint32_t)(13) << 27)) /* 0.309148880 */,
  /*  358 */ ((uint32_t)0x04f7015d | ((uint32_t)(13) << 27)) /* 0.310304037 */,
  /*  359 */ ((uint32_t)0x04fbbdc3 | ((uint32_t)(13) << 27)) /* 0.311460269 */,
  /*  360 */ ((uint32_t)0x05007b49 | ((uint32_t)(13) << 27)) /* 0.312617576 */,
  /*  361 */ ((uint32_t)0x050539ef | ((uint32_t)(13) << 27)) /* 0.313775954 */,
  /*  362 */ ((uint32_t)0x0509f9b4 | ((uint32_t)(13) << 27)) /* 0.314935403 */,
  /*  363 */ ((uint32_t)0x050eba98 | ((uint32_t)(13) << 27)) /* 0.316095920 */,
  /*  364 */ ((uint32_t)0x05137c9a | ((uint32_t)(13) << 27)) /* 0.317257503 */,
  /*  365 */ ((uint32_t)0x05183fba | ((uint32_t)(13) << 27)) /* 0.318420150 */,
  /*  366 */ ((uint32_t)0x051d03f7 | ((uint32_t)(13) << 27)) /* 0.319583859 */,
  /*  367 */ ((uint32_t)0x0521c950 | ((uint32_t)(13) << 27)) /* 0.320748629 */,

  /*  368 */ ((uint32_t)0x05268fc6 | ((uint32_t)(13) << 27)) /* 0.321914457 */,
  /*  369 */ ((uint32_t)0x052b5757 | ((uint32_t)(13) << 27)) /* 0.323081342 */,
  /*  370 */ ((uint32_t)0x05302003 | ((uint32_t)(13) << 27)) /* 0.324249281 */,
  /*  371 */ ((uint32_t)0x0534e9ca | ((uint32_t)(13) << 27)) /* 0.325418273 */,
  /*  372 */ ((uint32_t)0x0539b4ab | ((uint32_t)(13) << 27)) /* 0.326588316 */,
  /*  373 */ ((uint32_t)0x053e80a6 | ((uint32_t)(13) << 27)) /* 0.327759407 */,
  /*  374 */ ((uint32_t)0x05434db9 | ((uint32_t)(13) << 27)) /* 0.328931546 */,
  /*  375 */ ((uint32_t)0x05481be5 | ((uint32_t)(13) << 27)) /* 0.330104730 */,
  /*  376 */ ((uint32_t)0x054ceb2a | ((uint32_t)(13) << 27)) /* 0.331278957 */,
  /*  377 */ ((uint32_t)0x0551bb85 | ((uint32_t)(13) << 27)) /* 0.332454225 */,
  /*  378 */ ((uint32_t)0x05568cf8 | ((uint32_t)(13) << 27)) /* 0.333630533 */,
  /*  379 */ ((uint32_t)0x055b5f81 | ((uint32_t)(13) << 27)) /* 0.334807879 */,
  /*  380 */ ((uint32_t)0x05603321 | ((uint32_t)(13) << 27)) /* 0.335986261 */,
  /*  381 */ ((uint32_t)0x056507d6 | ((uint32_t)(13) << 27)) /* 0.337165677 */,
  /*  382 */ ((uint32_t)0x0569dda0 | ((uint32_t)(13) << 27)) /* 0.338346125 */,
  /*  383 */ ((uint32_t)0x056eb47f | ((uint32_t)(13) << 27)) /* 0.339527604 */,

  /*  384 */ ((uint32_t)0x05738c72 | ((uint32_t)(13) << 27)) /* 0.340710111 */,
  /*  385 */ ((uint32_t)0x05786578 | ((uint32_t)(13) << 27)) /* 0.341893646 */,
  /*  386 */ ((uint32_t)0x057d3f92 | ((uint32_t)(13) << 27)) /* 0.343078205 */,
  /*  387 */ ((uint32_t)0x05821abf | ((uint32_t)(13) << 27)) /* 0.344263788 */,
  /*  388 */ ((uint32_t)0x0586f6fd | ((uint32_t)(13) << 27)) /* 0.345450393 */,
  /*  389 */ ((uint32_t)0x058bd44e | ((uint32_t)(13) << 27)) /* 0.346638017 */,
  /*  390 */ ((uint32_t)0x0590b2b0 | ((uint32_t)(13) << 27)) /* 0.347826659 */,
  /*  391 */ ((uint32_t)0x05959222 | ((uint32_t)(13) << 27)) /* 0.349016318 */,
  /*  392 */ ((uint32_t)0x059a72a5 | ((uint32_t)(13) << 27)) /* 0.350206992 */,
  /*  393 */ ((uint32_t)0x059f5438 | ((uint32_t)(13) << 27)) /* 0.351398678 */,
  /*  394 */ ((uint32_t)0x05a436da | ((uint32_t)(13) << 27)) /* 0.352591376 */,
  /*  395 */ ((uint32_t)0x05a91a8c | ((uint32_t)(13) << 27)) /* 0.353785083 */,
  /*  396 */ ((uint32_t)0x05adff4c | ((uint32_t)(13) << 27)) /* 0.354979798 */,
  /*  397 */ ((uint32_t)0x05b2e51a | ((uint32_t)(13) << 27)) /* 0.356175519 */,
  /*  398 */ ((uint32_t)0x05b7cbf5 | ((uint32_t)(13) << 27)) /* 0.357372244 */,
  /*  399 */ ((uint32_t)0x05bcb3de | ((uint32_t)(13) << 27)) /* 0.358569972 */,

  /*  400 */ ((uint32_t)0x05c19cd3 | ((uint32_t)(13) << 27)) /* 0.359768701 */,
  /*  401 */ ((uint32_t)0x05c686d5 | ((uint32_t)(13) << 27)) /* 0.360968429 */,
  /*  402 */ ((uint32_t)0x05cb71e2 | ((uint32_t)(13) << 27)) /* 0.362169156 */,
  /*  403 */ ((uint32_t)0x05d05dfb | ((uint32_t)(13) << 27)) /* 0.363370878 */,
  /*  404 */ ((uint32_t)0x05d54b1f | ((uint32_t)(13) << 27)) /* 0.364573594 */,
  /*  405 */ ((uint32_t)0x05da394d | ((uint32_t)(13) << 27)) /* 0.365777304 */,
  /*  406 */ ((uint32_t)0x05df2885 | ((uint32_t)(13) << 27)) /* 0.366982004 */,
  /*  407 */ ((uint32_t)0x05e418c7 | ((uint32_t)(13) << 27)) /* 0.368187694 */,
  /*  408 */ ((uint32_t)0x05e90a12 | ((uint32_t)(13) << 27)) /* 0.369394372 */,
  /*  409 */ ((uint32_t)0x05edfc66 | ((uint32_t)(13) << 27)) /* 0.370602036 */,
  /*  410 */ ((uint32_t)0x05f2efc2 | ((uint32_t)(13) << 27)) /* 0.371810684 */,
  /*  411 */ ((uint32_t)0x05f7e426 | ((uint32_t)(13) << 27)) /* 0.373020316 */,
  /*  412 */ ((uint32_t)0x05fcd992 | ((uint32_t)(13) << 27)) /* 0.374230929 */,
  /*  413 */ ((uint32_t)0x0601d004 | ((uint32_t)(13) << 27)) /* 0.375442522 */,
  /*  414 */ ((uint32_t)0x0606c77d | ((uint32_t)(13) << 27)) /* 0.376655093 */,
  /*  415 */ ((uint32_t)0x060bbffd | ((uint32_t)(13) << 27)) /* 0.377868641 */,

  /*  416 */ ((uint32_t)0x0610b982 | ((uint32_t)(13) << 27)) /* 0.379083164 */,
  /*  417 */ ((uint32_t)0x0615b40c | ((uint32_t)(13) << 27)) /* 0.380298661 */,
  /*  418 */ ((uint32_t)0x061aaf9c | ((uint32_t)(13) << 27)) /* 0.381515130 */,
  /*  419 */ ((uint32_t)0x061fac2f | ((uint32_t)(13) << 27)) /* 0.382732569 */,
  /*  420 */ ((uint32_t)0x0624a9c7 | ((uint32_t)(13) << 27)) /* 0.383950977 */,
  /*  421 */ ((uint32_t)0x0629a863 | ((uint32_t)(13) << 27)) /* 0.385170352 */,
  /*  422 */ ((uint32_t)0x062ea802 | ((uint32_t)(13) << 27)) /* 0.386390694 */,
  /*  423 */ ((uint32_t)0x0633a8a3 | ((uint32_t)(13) << 27)) /* 0.387611999 */,
  /*  424 */ ((uint32_t)0x0638aa48 | ((uint32_t)(13) << 27)) /* 0.388834268 */,
  /*  425 */ ((uint32_t)0x063dacee | ((uint32_t)(13) << 27)) /* 0.390057497 */,
  /*  426 */ ((uint32_t)0x0642b096 | ((uint32_t)(13) << 27)) /* 0.391281687 */,
  /*  427 */ ((uint32_t)0x0647b53f | ((uint32_t)(13) << 27)) /* 0.392506834 */,
  /*  428 */ ((uint32_t)0x064cbae9 | ((uint32_t)(13) << 27)) /* 0.393732939 */,
  /*  429 */ ((uint32_t)0x0651c193 | ((uint32_t)(13) << 27)) /* 0.394959999 */,
  /*  430 */ ((uint32_t)0x0656c93d | ((uint32_t)(13) << 27)) /* 0.396188012 */,
  /*  431 */ ((uint32_t)0x065bd1e7 | ((uint32_t)(13) << 27)) /* 0.397416978 */,

  /*  432 */ ((uint32_t)0x0660db91 | ((uint32_t)(13) << 27)) /* 0.398646895 */,
  /*  433 */ ((uint32_t)0x0665e639 | ((uint32_t)(13) << 27)) /* 0.399877761 */,
  /*  434 */ ((uint32_t)0x066af1df | ((uint32_t)(13) << 27)) /* 0.401109575 */,
  /*  435 */ ((uint32_t)0x066ffe84 | ((uint32_t)(13) << 27)) /* 0.402342335 */,
  /*  436 */ ((uint32_t)0x06750c26 | ((uint32_t)(13) << 27)) /* 0.403576041 */,
  /*  437 */ ((uint32_t)0x067a1ac6 | ((uint32_t)(13) << 27)) /* 0.404810690 */,
  /*  438 */ ((uint32_t)0x067f2a62 | ((uint32_t)(13) << 27)) /* 0.406046281 */,
  /*  439 */ ((uint32_t)0x06843afb | ((uint32_t)(13) << 27)) /* 0.407282813 */,
  /*  440 */ ((uint32_t)0x06894c90 | ((uint32_t)(13) << 27)) /* 0.408520284 */,
  /*  441 */ ((uint32_t)0x068e5f21 | ((uint32_t)(13) << 27)) /* 0.409758693 */,
  /*  442 */ ((uint32_t)0x069372ae | ((uint32_t)(13) << 27)) /* 0.410998038 */,
  /*  443 */ ((uint32_t)0x06988735 | ((uint32_t)(13) << 27)) /* 0.412238319 */,
  /*  444 */ ((uint32_t)0x069d9cb7 | ((uint32_t)(13) << 27)) /* 0.413479532 */,
  /*  445 */ ((uint32_t)0x06a2b333 | ((uint32_t)(13) << 27)) /* 0.414721679 */,
  /*  446 */ ((uint32_t)0x06a7caa9 | ((uint32_t)(13) << 27)) /* 0.415964756 */,
  /*  447 */ ((uint32_t)0x06ace318 | ((uint32_t)(13) << 27)) /* 0.417208762 */,

  /*  448 */ ((uint32_t)0x06b1fc81 | ((uint32_t)(13) << 27)) /* 0.418453696 */,
  /*  449 */ ((uint32_t)0x06b716e2 | ((uint32_t)(13) << 27)) /* 0.419699557 */,
  /*  450 */ ((uint32_t)0x06bc323b | ((uint32_t)(13) << 27)) /* 0.420946343 */,
  /*  451 */ ((uint32_t)0x06c14e8d | ((uint32_t)(13) << 27)) /* 0.422194054 */,
  /*  452 */ ((uint32_t)0x06c66bd6 | ((uint32_t)(13) << 27)) /* 0.423442686 */,
  /*  453 */ ((uint32_t)0x06cb8a17 | ((uint32_t)(13) << 27)) /* 0.424692240 */,
  /*  454 */ ((uint32_t)0x06d0a94e | ((uint32_t)(13) << 27)) /* 0.425942714 */,
  /*  455 */ ((uint32_t)0x06d5c97c | ((uint32_t)(13) << 27)) /* 0.427194106 */,
  /*  456 */ ((uint32_t)0x06daeaa1 | ((uint32_t)(13) << 27)) /* 0.428446415 */,
  /*  457 */ ((uint32_t)0x06e00cbb | ((uint32_t)(13) << 27)) /* 0.429699640 */,
  /*  458 */ ((uint32_t)0x06e52fca | ((uint32_t)(13) << 27)) /* 0.430953779 */,
  /*  459 */ ((uint32_t)0x06ea53cf | ((uint32_t)(13) << 27)) /* 0.432208832 */,
  /*  460 */ ((uint32_t)0x06ef78c8 | ((uint32_t)(13) << 27)) /* 0.433464796 */,
  /*  461 */ ((uint32_t)0x06f49eb6 | ((uint32_t)(13) << 27)) /* 0.434721671 */,
  /*  462 */ ((uint32_t)0x06f9c597 | ((uint32_t)(13) << 27)) /* 0.435979455 */,
  /*  463 */ ((uint32_t)0x06feed6d | ((uint32_t)(13) << 27)) /* 0.437238146 */,

  /*  464 */ ((uint32_t)0x07041636 | ((uint32_t)(13) << 27)) /* 0.438497744 */,
  /*  465 */ ((uint32_t)0x07093ff2 | ((uint32_t)(13) << 27)) /* 0.439758248 */,
  /*  466 */ ((uint32_t)0x070e6aa0 | ((uint32_t)(13) << 27)) /* 0.441019655 */,
  /*  467 */ ((uint32_t)0x07139641 | ((uint32_t)(13) << 27)) /* 0.442281965 */,
  /*  468 */ ((uint32_t)0x0718c2d3 | ((uint32_t)(13) << 27)) /* 0.443545176 */,
  /*  469 */ ((uint32_t)0x071df058 | ((uint32_t)(13) << 27)) /* 0.444809288 */,
  /*  470 */ ((uint32_t)0x07231ecd | ((uint32_t)(13) << 27)) /* 0.446074298 */,
  /*  471 */ ((uint32_t)0x07284e34 | ((uint32_t)(13) << 27)) /* 0.447340205 */,
  /*  472 */ ((uint32_t)0x072d7e8b | ((uint32_t)(13) << 27)) /* 0.448607009 */,
  /*  473 */ ((uint32_t)0x0732afd2 | ((uint32_t)(13) << 27)) /* 0.449874708 */,
  /*  474 */ ((uint32_t)0x0737e209 | ((uint32_t)(13) << 27)) /* 0.451143300 */,
  /*  475 */ ((uint32_t)0x073d1530 | ((uint32_t)(13) << 27)) /* 0.452412785 */,
  /*  476 */ ((uint32_t)0x07424946 | ((uint32_t)(13) << 27)) /* 0.453683161 */,
  /*  477 */ ((uint32_t)0x07477e4b | ((uint32_t)(13) << 27)) /* 0.454954427 */,
  /*  478 */ ((uint32_t)0x074cb43e | ((uint32_t)(13) << 27)) /* 0.456226581 */,
  /*  479 */ ((uint32_t)0x0751eb20 | ((uint32_t)(13) << 27)) /* 0.457499623 */,

  /*  480 */ ((uint32_t)0x075722ef | ((uint32_t)(13) << 27)) /* 0.458773552 */,
  /*  481 */ ((uint32_t)0x075c5bac | ((uint32_t)(13) << 27)) /* 0.460048365 */,
  /*  482 */ ((uint32_t)0x07619557 | ((uint32_t)(13) << 27)) /* 0.461324062 */,
  /*  483 */ ((uint32_t)0x0766cfee | ((uint32_t)(13) << 27)) /* 0.462600642 */,
  /*  484 */ ((uint32_t)0x076c0b72 | ((uint32_t)(13) << 27)) /* 0.463878102 */,
  /*  485 */ ((uint32_t)0x077147e2 | ((uint32_t)(13) << 27)) /* 0.465156443 */,
  /*  486 */ ((uint32_t)0x0776853e | ((uint32_t)(13) << 27)) /* 0.466435663 */,
  /*  487 */ ((uint32_t)0x077bc385 | ((uint32_t)(13) << 27)) /* 0.467715761 */,
  /*  488 */ ((uint32_t)0x078102b8 | ((uint32_t)(13) << 27)) /* 0.468996735 */,
  /*  489 */ ((uint32_t)0x078642d6 | ((uint32_t)(13) << 27)) /* 0.470278584 */,
  /*  490 */ ((uint32_t)0x078b83de | ((uint32_t)(13) << 27)) /* 0.471561307 */,
  /*  491 */ ((uint32_t)0x0790c5d1 | ((uint32_t)(13) << 27)) /* 0.472844904 */,
  /*  492 */ ((uint32_t)0x079608ae | ((uint32_t)(13) << 27)) /* 0.474129372 */,
  /*  493 */ ((uint32_t)0x079b4c74 | ((uint32_t)(13) << 27)) /* 0.475414710 */,
  /*  494 */ ((uint32_t)0x07a09124 | ((uint32_t)(13) << 27)) /* 0.476700918 */,
  /*  495 */ ((uint32_t)0x07a5d6bd | ((uint32_t)(13) << 27)) /* 0.477987994 */,

  /*  496 */ ((uint32_t)0x07ab1d3e | ((uint32_t)(13) << 27)) /* 0.479275937 */,
  /*  497 */ ((uint32_t)0x07b064a8 | ((uint32_t)(13) << 27)) /* 0.480564746 */,
  /*  498 */ ((uint32_t)0x07b5acfb | ((uint32_t)(13) << 27)) /* 0.481854420 */,
  /*  499 */ ((uint32_t)0x07baf635 | ((uint32_t)(13) << 27)) /* 0.483144957 */,
  /*  500 */ ((uint32_t)0x07c04056 | ((uint32_t)(13) << 27)) /* 0.484436356 */,
  /*  501 */ ((uint32_t)0x07c58b5f | ((uint32_t)(13) << 27)) /* 0.485728617 */,
  /*  502 */ ((uint32_t)0x07cad74e | ((uint32_t)(13) << 27)) /* 0.487021738 */,
  /*  503 */ ((uint32_t)0x07d02424 | ((uint32_t)(13) << 27)) /* 0.488315717 */,
  /*  504 */ ((uint32_t)0x07d571e0 | ((uint32_t)(13) << 27)) /* 0.489610555 */,
  /*  505 */ ((uint32_t)0x07dac083 | ((uint32_t)(13) << 27)) /* 0.490906249 */,
  /*  506 */ ((uint32_t)0x07e0100a | ((uint32_t)(13) << 27)) /* 0.492202799 */,
  /*  507 */ ((uint32_t)0x07e56078 | ((uint32_t)(13) << 27)) /* 0.493500203 */,
  /*  508 */ ((uint32_t)0x07eab1ca | ((uint32_t)(13) << 27)) /* 0.494798460 */,
  /*  509 */ ((uint32_t)0x07f00401 | ((uint32_t)(13) << 27)) /* 0.496097570 */,
  /*  510 */ ((uint32_t)0x07f5571d | ((uint32_t)(13) << 27)) /* 0.497397530 */,
  /*  511 */ ((uint32_t)0x07faab1c | ((uint32_t)(13) << 27)) /* 0.498698341 */,

  /*  512 */ ((uint32_t)0x04000000 | ((uint32_t)(14) << 27)) /* 0.250000000 */,
  /*  513 */ ((uint32_t)0x0402aae3 | ((uint32_t)(14) << 27)) /* 0.250651254 */,
  /*  514 */ ((uint32_t)0x04055638 | ((uint32_t)(14) << 27)) /* 0.251302930 */,
  /*  515 */ ((uint32_t)0x040801ff | ((uint32_t)(14) << 27)) /* 0.251955030 */,
  /*  516 */ ((uint32_t)0x040aae37 | ((uint32_t)(14) << 27)) /* 0.252607552 */,
  /*  517 */ ((uint32_t)0x040d5ae0 | ((uint32_t)(14) << 27)) /* 0.253260495 */,
  /*  518 */ ((uint32_t)0x041007fa | ((uint32_t)(14) << 27)) /* 0.253913860 */,
  /*  519 */ ((uint32_t)0x0412b586 | ((uint32_t)(14) << 27)) /* 0.254567645 */,
  /*  520 */ ((uint32_t)0x04156381 | ((uint32_t)(14) << 27)) /* 0.255221850 */,
  /*  521 */ ((uint32_t)0x041811ee | ((uint32_t)(14) << 27)) /* 0.255876475 */,
  /*  522 */ ((uint32_t)0x041ac0cb | ((uint32_t)(14) << 27)) /* 0.256531518 */,
  /*  523 */ ((uint32_t)0x041d7018 | ((uint32_t)(14) << 27)) /* 0.257186980 */,
  /*  524 */ ((uint32_t)0x04201fd5 | ((uint32_t)(14) << 27)) /* 0.257842860 */,
  /*  525 */ ((uint32_t)0x0422d003 | ((uint32_t)(14) << 27)) /* 0.258499157 */,
  /*  526 */ ((uint32_t)0x042580a0 | ((uint32_t)(14) << 27)) /* 0.259155872 */,
  /*  527 */ ((uint32_t)0x042831ad | ((uint32_t)(14) << 27)) /* 0.259813002 */,

  /*  528 */ ((uint32_t)0x042ae32a | ((uint32_t)(14) << 27)) /* 0.260470548 */,
  /*  529 */ ((uint32_t)0x042d9516 | ((uint32_t)(14) << 27)) /* 0.261128510 */,
  /*  530 */ ((uint32_t)0x04304772 | ((uint32_t)(14) << 27)) /* 0.261786886 */,
  /*  531 */ ((uint32_t)0x0432fa3d | ((uint32_t)(14) << 27)) /* 0.262445676 */,
  /*  532 */ ((uint32_t)0x0435ad76 | ((uint32_t)(14) << 27)) /* 0.263104880 */,
  /*  533 */ ((uint32_t)0x0438611f | ((uint32_t)(14) << 27)) /* 0.263764497 */,
  /*  534 */ ((uint32_t)0x043b1536 | ((uint32_t)(14) << 27)) /* 0.264424527 */,
  /*  535 */ ((uint32_t)0x043dc9bc | ((uint32_t)(14) << 27)) /* 0.265084969 */,
  /*  536 */ ((uint32_t)0x04407eb1 | ((uint32_t)(14) << 27)) /* 0.265745823 */,
  /*  537 */ ((uint32_t)0x04433414 | ((uint32_t)(14) << 27)) /* 0.266407088 */,
  /*  538 */ ((uint32_t)0x0445e9e5 | ((uint32_t)(14) << 27)) /* 0.267068763 */,
  /*  539 */ ((uint32_t)0x0448a024 | ((uint32_t)(14) << 27)) /* 0.267730848 */,
  /*  540 */ ((uint32_t)0x044b56d1 | ((uint32_t)(14) << 27)) /* 0.268393343 */,
  /*  541 */ ((uint32_t)0x044e0dec | ((uint32_t)(14) << 27)) /* 0.269056248 */,
  /*  542 */ ((uint32_t)0x0450c575 | ((uint32_t)(14) << 27)) /* 0.269719560 */,
  /*  543 */ ((uint32_t)0x04537d6b | ((uint32_t)(14) << 27)) /* 0.270383281 */,

  /*  544 */ ((uint32_t)0x045635cf | ((uint32_t)(14) << 27)) /* 0.271047409 */,
  /*  545 */ ((uint32_t)0x0458ee9f | ((uint32_t)(14) << 27)) /* 0.271711944 */,
  /*  546 */ ((uint32_t)0x045ba7dd | ((uint32_t)(14) << 27)) /* 0.272376886 */,
  /*  547 */ ((uint32_t)0x045e6188 | ((uint32_t)(14) << 27)) /* 0.273042234 */,
  /*  548 */ ((uint32_t)0x04611ba0 | ((uint32_t)(14) << 27)) /* 0.273707988 */,
  /*  549 */ ((uint32_t)0x0463d625 | ((uint32_t)(14) << 27)) /* 0.274374147 */,
  /*  550 */ ((uint32_t)0x04669116 | ((uint32_t)(14) << 27)) /* 0.275040710 */,
  /*  551 */ ((uint32_t)0x04694c74 | ((uint32_t)(14) << 27)) /* 0.275707677 */,
  /*  552 */ ((uint32_t)0x046c083e | ((uint32_t)(14) << 27)) /* 0.276375048 */,
  /*  553 */ ((uint32_t)0x046ec474 | ((uint32_t)(14) << 27)) /* 0.277042822 */,
  /*  554 */ ((uint32_t)0x04718116 | ((uint32_t)(14) << 27)) /* 0.277710999 */,
  /*  555 */ ((uint32_t)0x04743e25 | ((uint32_t)(14) << 27)) /* 0.278379578 */,
  /*  556 */ ((uint32_t)0x0476fb9f | ((uint32_t)(14) << 27)) /* 0.279048558 */,
  /*  557 */ ((uint32_t)0x0479b984 | ((uint32_t)(14) << 27)) /* 0.279717940 */,
  /*  558 */ ((uint32_t)0x047c77d6 | ((uint32_t)(14) << 27)) /* 0.280387722 */,
  /*  559 */ ((uint32_t)0x047f3693 | ((uint32_t)(14) << 27)) /* 0.281057905 */,

  /*  560 */ ((uint32_t)0x0481f5bb | ((uint32_t)(14) << 27)) /* 0.281728487 */,
  /*  561 */ ((uint32_t)0x0484b54e | ((uint32_t)(14) << 27)) /* 0.282399469 */,
  /*  562 */ ((uint32_t)0x0487754c | ((uint32_t)(14) << 27)) /* 0.283070849 */,
  /*  563 */ ((uint32_t)0x048a35b6 | ((uint32_t)(14) << 27)) /* 0.283742628 */,
  /*  564 */ ((uint32_t)0x048cf68a | ((uint32_t)(14) << 27)) /* 0.284414805 */,
  /*  565 */ ((uint32_t)0x048fb7c8 | ((uint32_t)(14) << 27)) /* 0.285087379 */,
  /*  566 */ ((uint32_t)0x04927972 | ((uint32_t)(14) << 27)) /* 0.285760350 */,
  /*  567 */ ((uint32_t)0x04953b85 | ((uint32_t)(14) << 27)) /* 0.286433717 */,
  /*  568 */ ((uint32_t)0x0497fe03 | ((uint32_t)(14) << 27)) /* 0.287107481 */,
  /*  569 */ ((uint32_t)0x049ac0eb | ((uint32_t)(14) << 27)) /* 0.287781640 */,
  /*  570 */ ((uint32_t)0x049d843e | ((uint32_t)(14) << 27)) /* 0.288456194 */,
  /*  571 */ ((uint32_t)0x04a047fa | ((uint32_t)(14) << 27)) /* 0.289131142 */,
  /*  572 */ ((uint32_t)0x04a30c20 | ((uint32_t)(14) << 27)) /* 0.289806485 */,
  /*  573 */ ((uint32_t)0x04a5d0af | ((uint32_t)(14) << 27)) /* 0.290482221 */,
  /*  574 */ ((uint32_t)0x04a895a8 | ((uint32_t)(14) << 27)) /* 0.291158351 */,
  /*  575 */ ((uint32_t)0x04ab5b0b | ((uint32_t)(14) << 27)) /* 0.291834873 */,

  /*  576 */ ((uint32_t)0x04ae20d7 | ((uint32_t)(14) << 27)) /* 0.292511788 */,
  /*  577 */ ((uint32_t)0x04b0e70c | ((uint32_t)(14) << 27)) /* 0.293189094 */,
  /*  578 */ ((uint32_t)0x04b3adaa | ((uint32_t)(14) << 27)) /* 0.293866792 */,
  /*  579 */ ((uint32_t)0x04b674b1 | ((uint32_t)(14) << 27)) /* 0.294544881 */,
  /*  580 */ ((uint32_t)0x04b93c21 | ((uint32_t)(14) << 27)) /* 0.295223360 */,
  /*  581 */ ((uint32_t)0x04bc03fa | ((uint32_t)(14) << 27)) /* 0.295902229 */,
  /*  582 */ ((uint32_t)0x04becc3b | ((uint32_t)(14) << 27)) /* 0.296581488 */,
  /*  583 */ ((uint32_t)0x04c194e4 | ((uint32_t)(14) << 27)) /* 0.297261136 */,
  /*  584 */ ((uint32_t)0x04c45df6 | ((uint32_t)(14) << 27)) /* 0.297941173 */,
  /*  585 */ ((uint32_t)0x04c72771 | ((uint32_t)(14) << 27)) /* 0.298621598 */,
  /*  586 */ ((uint32_t)0x04c9f153 | ((uint32_t)(14) << 27)) /* 0.299302411 */,
  /*  587 */ ((uint32_t)0x04ccbb9d | ((uint32_t)(14) << 27)) /* 0.299983611 */,
  /*  588 */ ((uint32_t)0x04cf864f | ((uint32_t)(14) << 27)) /* 0.300665198 */,
  /*  589 */ ((uint32_t)0x04d25169 | ((uint32_t)(14) << 27)) /* 0.301347172 */,
  /*  590 */ ((uint32_t)0x04d51ceb | ((uint32_t)(14) << 27)) /* 0.302029532 */,
  /*  591 */ ((uint32_t)0x04d7e8d4 | ((uint32_t)(14) << 27)) /* 0.302712277 */,

  /*  592 */ ((uint32_t)0x04dab524 | ((uint32_t)(14) << 27)) /* 0.303395408 */,
  /*  593 */ ((uint32_t)0x04dd81dc | ((uint32_t)(14) << 27)) /* 0.304078923 */,
  /*  594 */ ((uint32_t)0x04e04efb | ((uint32_t)(14) << 27)) /* 0.304762823 */,
  /*  595 */ ((uint32_t)0x04e31c81 | ((uint32_t)(14) << 27)) /* 0.305447106 */,
  /*  596 */ ((uint32_t)0x04e5ea6e | ((uint32_t)(14) << 27)) /* 0.306131773 */,
  /*  597 */ ((uint32_t)0x04e8b8c2 | ((uint32_t)(14) << 27)) /* 0.306816823 */,
  /*  598 */ ((uint32_t)0x04eb877c | ((uint32_t)(14) << 27)) /* 0.307502256 */,
  /*  599 */ ((uint32_t)0x04ee569d | ((uint32_t)(14) << 27)) /* 0.308188071 */,
  /*  600 */ ((uint32_t)0x04f12624 | ((uint32_t)(14) << 27)) /* 0.308874267 */,
  /*  601 */ ((uint32_t)0x04f3f612 | ((uint32_t)(14) << 27)) /* 0.309560845 */,
  /*  602 */ ((uint32_t)0x04f6c666 | ((uint32_t)(14) << 27)) /* 0.310247804 */,
  /*  603 */ ((uint32_t)0x04f99721 | ((uint32_t)(14) << 27)) /* 0.310935143 */,
  /*  604 */ ((uint32_t)0x04fc6841 | ((uint32_t)(14) << 27)) /* 0.311622862 */,
  /*  605 */ ((uint32_t)0x04ff39c7 | ((uint32_t)(14) << 27)) /* 0.312310961 */,
  /*  606 */ ((uint32_t)0x05020bb3 | ((uint32_t)(14) << 27)) /* 0.312999439 */,
  /*  607 */ ((uint32_t)0x0504de05 | ((uint32_t)(14) << 27)) /* 0.313688296 */,

  /*  608 */ ((uint32_t)0x0507b0bc | ((uint32_t)(14) << 27)) /* 0.314377532 */,
  /*  609 */ ((uint32_t)0x050a83d8 | ((uint32_t)(14) << 27)) /* 0.315067145 */,
  /*  610 */ ((uint32_t)0x050d575b | ((uint32_t)(14) << 27)) /* 0.315757136 */,
  /*  611 */ ((uint32_t)0x05102b42 | ((uint32_t)(14) << 27)) /* 0.316447504 */,
  /*  612 */ ((uint32_t)0x0512ff8e | ((uint32_t)(14) << 27)) /* 0.317138249 */,
  /*  613 */ ((uint32_t)0x0515d440 | ((uint32_t)(14) << 27)) /* 0.317829370 */,
  /*  614 */ ((uint32_t)0x0518a956 | ((uint32_t)(14) << 27)) /* 0.318520867 */,
  /*  615 */ ((uint32_t)0x051b7ed1 | ((uint32_t)(14) << 27)) /* 0.319212739 */,
  /*  616 */ ((uint32_t)0x051e54b1 | ((uint32_t)(14) << 27)) /* 0.319904987 */,
  /*  617 */ ((uint32_t)0x05212af5 | ((uint32_t)(14) << 27)) /* 0.320597609 */,
  /*  618 */ ((uint32_t)0x0524019e | ((uint32_t)(14) << 27)) /* 0.321290606 */,
  /*  619 */ ((uint32_t)0x0526d8ab | ((uint32_t)(14) << 27)) /* 0.321983976 */,
  /*  620 */ ((uint32_t)0x0529b01d | ((uint32_t)(14) << 27)) /* 0.322677720 */,
  /*  621 */ ((uint32_t)0x052c87f2 | ((uint32_t)(14) << 27)) /* 0.323371837 */,
  /*  622 */ ((uint32_t)0x052f602c | ((uint32_t)(14) << 27)) /* 0.324066327 */,
  /*  623 */ ((uint32_t)0x053238ca | ((uint32_t)(14) << 27)) /* 0.324761189 */,

  /*  624 */ ((uint32_t)0x053511cb | ((uint32_t)(14) << 27)) /* 0.325456423 */,
  /*  625 */ ((uint32_t)0x0537eb30 | ((uint32_t)(14) << 27)) /* 0.326152028 */,
  /*  626 */ ((uint32_t)0x053ac4f9 | ((uint32_t)(14) << 27)) /* 0.326848005 */,
  /*  627 */ ((uint32_t)0x053d9f25 | ((uint32_t)(14) << 27)) /* 0.327544352 */,
  /*  628 */ ((uint32_t)0x054079b5 | ((uint32_t)(14) << 27)) /* 0.328241070 */,
  /*  629 */ ((uint32_t)0x054354a8 | ((uint32_t)(14) << 27)) /* 0.328938157 */,
  /*  630 */ ((uint32_t)0x05462ffe | ((uint32_t)(14) << 27)) /* 0.329635614 */,
  /*  631 */ ((uint32_t)0x05490bb7 | ((uint32_t)(14) << 27)) /* 0.330333440 */,
  /*  632 */ ((uint32_t)0x054be7d4 | ((uint32_t)(14) << 27)) /* 0.331031635 */,
  /*  633 */ ((uint32_t)0x054ec453 | ((uint32_t)(14) << 27)) /* 0.331730198 */,
  /*  634 */ ((uint32_t)0x0551a134 | ((uint32_t)(14) << 27)) /* 0.332429129 */,
  /*  635 */ ((uint32_t)0x05547e79 | ((uint32_t)(14) << 27)) /* 0.333128427 */,
  /*  636 */ ((uint32_t)0x05575c20 | ((uint32_t)(14) << 27)) /* 0.333828093 */,
  /*  637 */ ((uint32_t)0x055a3a2a | ((uint32_t)(14) << 27)) /* 0.334528126 */,
  /*  638 */ ((uint32_t)0x055d1896 | ((uint32_t)(14) << 27)) /* 0.335228525 */,
  /*  639 */ ((uint32_t)0x055ff764 | ((uint32_t)(14) << 27)) /* 0.335929290 */,

  /*  640 */ ((uint32_t)0x0562d694 | ((uint32_t)(14) << 27)) /* 0.336630420 */,
  /*  641 */ ((uint32_t)0x0565b627 | ((uint32_t)(14) << 27)) /* 0.337331916 */,
  /*  642 */ ((uint32_t)0x0568961b | ((uint32_t)(14) << 27)) /* 0.338033777 */,
  /*  643 */ ((uint32_t)0x056b7671 | ((uint32_t)(14) << 27)) /* 0.338736002 */,
  /*  644 */ ((uint32_t)0x056e5729 | ((uint32_t)(14) << 27)) /* 0.339438592 */,
  /*  645 */ ((uint32_t)0x05713843 | ((uint32_t)(14) << 27)) /* 0.340141545 */,
  /*  646 */ ((uint32_t)0x057419be | ((uint32_t)(14) << 27)) /* 0.340844862 */,
  /*  647 */ ((uint32_t)0x0576fb9a | ((uint32_t)(14) << 27)) /* 0.341548541 */,
  /*  648 */ ((uint32_t)0x0579ddd8 | ((uint32_t)(14) << 27)) /* 0.342252584 */,
  /*  649 */ ((uint32_t)0x057cc077 | ((uint32_t)(14) << 27)) /* 0.342956988 */,
  /*  650 */ ((uint32_t)0x057fa378 | ((uint32_t)(14) << 27)) /* 0.343661754 */,
  /*  651 */ ((uint32_t)0x058286d9 | ((uint32_t)(14) << 27)) /* 0.344366882 */,
  /*  652 */ ((uint32_t)0x05856a9b | ((uint32_t)(14) << 27)) /* 0.345072371 */,
  /*  653 */ ((uint32_t)0x05884ebe | ((uint32_t)(14) << 27)) /* 0.345778221 */,
  /*  654 */ ((uint32_t)0x058b3342 | ((uint32_t)(14) << 27)) /* 0.346484431 */,
  /*  655 */ ((uint32_t)0x058e1827 | ((uint32_t)(14) << 27)) /* 0.347191002 */,

  /*  656 */ ((uint32_t)0x0590fd6c | ((uint32_t)(14) << 27)) /* 0.347897931 */,
  /*  657 */ ((uint32_t)0x0593e311 | ((uint32_t)(14) << 27)) /* 0.348605221 */,
  /*  658 */ ((uint32_t)0x0596c917 | ((uint32_t)(14) << 27)) /* 0.349312869 */,
  /*  659 */ ((uint32_t)0x0599af7d | ((uint32_t)(14) << 27)) /* 0.350020876 */,
  /*  660 */ ((uint32_t)0x059c9643 | ((uint32_t)(14) << 27)) /* 0.350729240 */,
  /*  661 */ ((uint32_t)0x059f7d6a | ((uint32_t)(14) << 27)) /* 0.351437963 */,
  /*  662 */ ((uint32_t)0x05a264f0 | ((uint32_t)(14) << 27)) /* 0.352147044 */,
  /*  663 */ ((uint32_t)0x05a54cd6 | ((uint32_t)(14) << 27)) /* 0.352856481 */,
  /*  664 */ ((uint32_t)0x05a8351c | ((uint32_t)(14) << 27)) /* 0.353566275 */,
  /*  665 */ ((uint32_t)0x05ab1dc2 | ((uint32_t)(14) << 27)) /* 0.354276426 */,
  /*  666 */ ((uint32_t)0x05ae06c7 | ((uint32_t)(14) << 27)) /* 0.354986932 */,
  /*  667 */ ((uint32_t)0x05b0f02b | ((uint32_t)(14) << 27)) /* 0.355697795 */,
  /*  668 */ ((uint32_t)0x05b3d9f0 | ((uint32_t)(14) << 27)) /* 0.356409012 */,
  /*  669 */ ((uint32_t)0x05b6c413 | ((uint32_t)(14) << 27)) /* 0.357120585 */,
  /*  670 */ ((uint32_t)0x05b9ae95 | ((uint32_t)(14) << 27)) /* 0.357832512 */,
  /*  671 */ ((uint32_t)0x05bc9977 | ((uint32_t)(14) << 27)) /* 0.358544794 */,

  /*  672 */ ((uint32_t)0x05bf84b8 | ((uint32_t)(14) << 27)) /* 0.359257429 */,
  /*  673 */ ((uint32_t)0x05c27057 | ((uint32_t)(14) << 27)) /* 0.359970419 */,
  /*  674 */ ((uint32_t)0x05c55c56 | ((uint32_t)(14) << 27)) /* 0.360683761 */,
  /*  675 */ ((uint32_t)0x05c848b3 | ((uint32_t)(14) << 27)) /* 0.361397456 */,
  /*  676 */ ((uint32_t)0x05cb356e | ((uint32_t)(14) << 27)) /* 0.362111504 */,
  /*  677 */ ((uint32_t)0x05ce2289 | ((uint32_t)(14) << 27)) /* 0.362825904 */,
  /*  678 */ ((uint32_t)0x05d11001 | ((uint32_t)(14) << 27)) /* 0.363540655 */,
  /*  679 */ ((uint32_t)0x05d3fdd8 | ((uint32_t)(14) << 27)) /* 0.364255759 */,
  /*  680 */ ((uint32_t)0x05d6ec0e | ((uint32_t)(14) << 27)) /* 0.364971213 */,
  /*  681 */ ((uint32_t)0x05d9daa1 | ((uint32_t)(14) << 27)) /* 0.365687018 */,
  /*  682 */ ((uint32_t)0x05dcc993 | ((uint32_t)(14) << 27)) /* 0.366403174 */,
  /*  683 */ ((uint32_t)0x05dfb8e2 | ((uint32_t)(14) << 27)) /* 0.367119680 */,
  /*  684 */ ((uint32_t)0x05e2a890 | ((uint32_t)(14) << 27)) /* 0.367836535 */,
  /*  685 */ ((uint32_t)0x05e5989b | ((uint32_t)(14) << 27)) /* 0.368553740 */,
  /*  686 */ ((uint32_t)0x05e88904 | ((uint32_t)(14) << 27)) /* 0.369271294 */,
  /*  687 */ ((uint32_t)0x05eb79cb | ((uint32_t)(14) << 27)) /* 0.369989197 */,

  /*  688 */ ((uint32_t)0x05ee6aef | ((uint32_t)(14) << 27)) /* 0.370707448 */,
  /*  689 */ ((uint32_t)0x05f15c70 | ((uint32_t)(14) << 27)) /* 0.371426047 */,
  /*  690 */ ((uint32_t)0x05f44e4f | ((uint32_t)(14) << 27)) /* 0.372144994 */,
  /*  691 */ ((uint32_t)0x05f7408b | ((uint32_t)(14) << 27)) /* 0.372864289 */,
  /*  692 */ ((uint32_t)0x05fa3324 | ((uint32_t)(14) << 27)) /* 0.373583930 */,
  /*  693 */ ((uint32_t)0x05fd261b | ((uint32_t)(14) << 27)) /* 0.374303918 */,
  /*  694 */ ((uint32_t)0x0600196e | ((uint32_t)(14) << 27)) /* 0.375024253 */,
  /*  695 */ ((uint32_t)0x06030d1e | ((uint32_t)(14) << 27)) /* 0.375744934 */,
  /*  696 */ ((uint32_t)0x0606012b | ((uint32_t)(14) << 27)) /* 0.376465960 */,
  /*  697 */ ((uint32_t)0x0608f595 | ((uint32_t)(14) << 27)) /* 0.377187332 */,
  /*  698 */ ((uint32_t)0x060bea5c | ((uint32_t)(14) << 27)) /* 0.377909049 */,
  /*  699 */ ((uint32_t)0x060edf7f | ((uint32_t)(14) << 27)) /* 0.378631110 */,
  /*  700 */ ((uint32_t)0x0611d4fe | ((uint32_t)(14) << 27)) /* 0.379353516 */,
  /*  701 */ ((uint32_t)0x0614cada | ((uint32_t)(14) << 27)) /* 0.380076266 */,
  /*  702 */ ((uint32_t)0x0617c112 | ((uint32_t)(14) << 27)) /* 0.380799360 */,
  /*  703 */ ((uint32_t)0x061ab7a6 | ((uint32_t)(14) << 27)) /* 0.381522798 */,

  /*  704 */ ((uint32_t)0x061dae96 | ((uint32_t)(14) << 27)) /* 0.382246578 */,
  /*  705 */ ((uint32_t)0x0620a5e3 | ((uint32_t)(14) << 27)) /* 0.382970701 */,
  /*  706 */ ((uint32_t)0x06239d8b | ((uint32_t)(14) << 27)) /* 0.383695167 */,
  /*  707 */ ((uint32_t)0x0626958f | ((uint32_t)(14) << 27)) /* 0.384419975 */,
  /*  708 */ ((uint32_t)0x06298def | ((uint32_t)(14) << 27)) /* 0.385145124 */,
  /*  709 */ ((uint32_t)0x062c86aa | ((uint32_t)(14) << 27)) /* 0.385870615 */,
  /*  710 */ ((uint32_t)0x062f7fc1 | ((uint32_t)(14) << 27)) /* 0.386596448 */,
  /*  711 */ ((uint32_t)0x06327934 | ((uint32_t)(14) << 27)) /* 0.387322621 */,
  /*  712 */ ((uint32_t)0x06357302 | ((uint32_t)(14) << 27)) /* 0.388049134 */,
  /*  713 */ ((uint32_t)0x06386d2b | ((uint32_t)(14) << 27)) /* 0.388775988 */,
  /*  714 */ ((uint32_t)0x063b67b0 | ((uint32_t)(14) << 27)) /* 0.389503182 */,
  /*  715 */ ((uint32_t)0x063e6290 | ((uint32_t)(14) << 27)) /* 0.390230715 */,
  /*  716 */ ((uint32_t)0x06415dcb | ((uint32_t)(14) << 27)) /* 0.390958588 */,
  /*  717 */ ((uint32_t)0x06445960 | ((uint32_t)(14) << 27)) /* 0.391686799 */,
  /*  718 */ ((uint32_t)0x06475551 | ((uint32_t)(14) << 27)) /* 0.392415349 */,
  /*  719 */ ((uint32_t)0x064a519c | ((uint32_t)(14) << 27)) /* 0.393144238 */,

  /*  720 */ ((uint32_t)0x064d4e43 | ((uint32_t)(14) << 27)) /* 0.393873464 */,
  /*  721 */ ((uint32_t)0x06504b44 | ((uint32_t)(14) << 27)) /* 0.394603028 */,
  /*  722 */ ((uint32_t)0x0653489f | ((uint32_t)(14) << 27)) /* 0.395332930 */,
  /*  723 */ ((uint32_t)0x06564655 | ((uint32_t)(14) << 27)) /* 0.396063168 */,
  /*  724 */ ((uint32_t)0x06594465 | ((uint32_t)(14) << 27)) /* 0.396793743 */,
  /*  725 */ ((uint32_t)0x065c42d0 | ((uint32_t)(14) << 27)) /* 0.397524655 */,
  /*  726 */ ((uint32_t)0x065f4195 | ((uint32_t)(14) << 27)) /* 0.398255903 */,
  /*  727 */ ((uint32_t)0x066240b4 | ((uint32_t)(14) << 27)) /* 0.398987487 */,
  /*  728 */ ((uint32_t)0x0665402d | ((uint32_t)(14) << 27)) /* 0.399719406 */,
  /*  729 */ ((uint32_t)0x06684000 | ((uint32_t)(14) << 27)) /* 0.400451660 */,
  /*  730 */ ((uint32_t)0x066b402d | ((uint32_t)(14) << 27)) /* 0.401184249 */,
  /*  731 */ ((uint32_t)0x066e40b3 | ((uint32_t)(14) << 27)) /* 0.401917173 */,
  /*  732 */ ((uint32_t)0x06714194 | ((uint32_t)(14) << 27)) /* 0.402650431 */,
  /*  733 */ ((uint32_t)0x067442ce | ((uint32_t)(14) << 27)) /* 0.403384024 */,
  /*  734 */ ((uint32_t)0x06774462 | ((uint32_t)(14) << 27)) /* 0.404117949 */,
  /*  735 */ ((uint32_t)0x067a464f | ((uint32_t)(14) << 27)) /* 0.404852209 */,

  /*  736 */ ((uint32_t)0x067d4896 | ((uint32_t)(14) << 27)) /* 0.405586801 */,
  /*  737 */ ((uint32_t)0x06804b36 | ((uint32_t)(14) << 27)) /* 0.406321726 */,
  /*  738 */ ((uint32_t)0x06834e2f | ((uint32_t)(14) << 27)) /* 0.407056983 */,
  /*  739 */ ((uint32_t)0x06865181 | ((uint32_t)(14) << 27)) /* 0.407792573 */,
  /*  740 */ ((uint32_t)0x0689552c | ((uint32_t)(14) << 27)) /* 0.408528495 */,
  /*  741 */ ((uint32_t)0x068c5931 | ((uint32_t)(14) << 27)) /* 0.409264748 */,
  /*  742 */ ((uint32_t)0x068f5d8e | ((uint32_t)(14) << 27)) /* 0.410001332 */,
  /*  743 */ ((uint32_t)0x06926245 | ((uint32_t)(14) << 27)) /* 0.410738247 */,
  /*  744 */ ((uint32_t)0x06956753 | ((uint32_t)(14) << 27)) /* 0.411475493 */,
  /*  745 */ ((uint32_t)0x06986cbb | ((uint32_t)(14) << 27)) /* 0.412213070 */,
  /*  746 */ ((uint32_t)0x069b727b | ((uint32_t)(14) << 27)) /* 0.412950976 */,
  /*  747 */ ((uint32_t)0x069e7894 | ((uint32_t)(14) << 27)) /* 0.413689213 */,
  /*  748 */ ((uint32_t)0x06a17f05 | ((uint32_t)(14) << 27)) /* 0.414427779 */,
  /*  749 */ ((uint32_t)0x06a485cf | ((uint32_t)(14) << 27)) /* 0.415166674 */,
  /*  750 */ ((uint32_t)0x06a78cf1 | ((uint32_t)(14) << 27)) /* 0.415905897 */,
  /*  751 */ ((uint32_t)0x06aa946b | ((uint32_t)(14) << 27)) /* 0.416645450 */,

  /*  752 */ ((uint32_t)0x06ad9c3d | ((uint32_t)(14) << 27)) /* 0.417385331 */,
  /*  753 */ ((uint32_t)0x06b0a468 | ((uint32_t)(14) << 27)) /* 0.418125540 */,
  /*  754 */ ((uint32_t)0x06b3acea | ((uint32_t)(14) << 27)) /* 0.418866076 */,
  /*  755 */ ((uint32_t)0x06b6b5c4 | ((uint32_t)(14) << 27)) /* 0.419606940 */,
  /*  756 */ ((uint32_t)0x06b9bef6 | ((uint32_t)(14) << 27)) /* 0.420348132 */,
  /*  757 */ ((uint32_t)0x06bcc880 | ((uint32_t)(14) << 27)) /* 0.421089650 */,
  /*  758 */ ((uint32_t)0x06bfd261 | ((uint32_t)(14) << 27)) /* 0.421831494 */,
  /*  759 */ ((uint32_t)0x06c2dc9a | ((uint32_t)(14) << 27)) /* 0.422573665 */,
  /*  760 */ ((uint32_t)0x06c5e72b | ((uint32_t)(14) << 27)) /* 0.423316162 */,
  /*  761 */ ((uint32_t)0x06c8f213 | ((uint32_t)(14) << 27)) /* 0.424058985 */,
  /*  762 */ ((uint32_t)0x06cbfd52 | ((uint32_t)(14) << 27)) /* 0.424802133 */,
  /*  763 */ ((uint32_t)0x06cf08e9 | ((uint32_t)(14) << 27)) /* 0.425545607 */,
  /*  764 */ ((uint32_t)0x06d214d7 | ((uint32_t)(14) << 27)) /* 0.426289405 */,
  /*  765 */ ((uint32_t)0x06d5211c | ((uint32_t)(14) << 27)) /* 0.427033528 */,
  /*  766 */ ((uint32_t)0x06d82db8 | ((uint32_t)(14) << 27)) /* 0.427777975 */,
  /*  767 */ ((uint32_t)0x06db3aaa | ((uint32_t)(14) << 27)) /* 0.428522746 */,

  /*  768 */ ((uint32_t)0x06de47f4 | ((uint32_t)(14) << 27)) /* 0.429267841 */,
  /*  769 */ ((uint32_t)0x06e15595 | ((uint32_t)(14) << 27)) /* 0.430013259 */,
  /*  770 */ ((uint32_t)0x06e4638d | ((uint32_t)(14) << 27)) /* 0.430759001 */,
  /*  771 */ ((uint32_t)0x06e771db | ((uint32_t)(14) << 27)) /* 0.431505065 */,
  /*  772 */ ((uint32_t)0x06ea807f | ((uint32_t)(14) << 27)) /* 0.432251452 */,
  /*  773 */ ((uint32_t)0x06ed8f7b | ((uint32_t)(14) << 27)) /* 0.432998162 */,
  /*  774 */ ((uint32_t)0x06f09ecc | ((uint32_t)(14) << 27)) /* 0.433745193 */,
  /*  775 */ ((uint32_t)0x06f3ae75 | ((uint32_t)(14) << 27)) /* 0.434492546 */,
  /*  776 */ ((uint32_t)0x06f6be73 | ((uint32_t)(14) << 27)) /* 0.435240221 */,
  /*  777 */ ((uint32_t)0x06f9cec8 | ((uint32_t)(14) << 27)) /* 0.435988217 */,
  /*  778 */ ((uint32_t)0x06fcdf72 | ((uint32_t)(14) << 27)) /* 0.436736534 */,
  /*  779 */ ((uint32_t)0x06fff073 | ((uint32_t)(14) << 27)) /* 0.437485172 */,
  /*  780 */ ((uint32_t)0x070301ca | ((uint32_t)(14) << 27)) /* 0.438234130 */,
  /*  781 */ ((uint32_t)0x07061377 | ((uint32_t)(14) << 27)) /* 0.438983408 */,
  /*  782 */ ((uint32_t)0x0709257a | ((uint32_t)(14) << 27)) /* 0.439733006 */,
  /*  783 */ ((uint32_t)0x070c37d2 | ((uint32_t)(14) << 27)) /* 0.440482924 */,

  /*  784 */ ((uint32_t)0x070f4a80 | ((uint32_t)(14) << 27)) /* 0.441233161 */,
  /*  785 */ ((uint32_t)0x07125d84 | ((uint32_t)(14) << 27)) /* 0.441983717 */,
  /*  786 */ ((uint32_t)0x071570de | ((uint32_t)(14) << 27)) /* 0.442734592 */,
  /*  787 */ ((uint32_t)0x0718848d | ((uint32_t)(14) << 27)) /* 0.443485785 */,
  /*  788 */ ((uint32_t)0x071b9891 | ((uint32_t)(14) << 27)) /* 0.444237296 */,
  /*  789 */ ((uint32_t)0x071eaceb | ((uint32_t)(14) << 27)) /* 0.444989126 */,
  /*  790 */ ((uint32_t)0x0721c19a | ((uint32_t)(14) << 27)) /* 0.445741273 */,
  /*  791 */ ((uint32_t)0x0724d69e | ((uint32_t)(14) << 27)) /* 0.446493738 */,
  /*  792 */ ((uint32_t)0x0727ebf7 | ((uint32_t)(14) << 27)) /* 0.447246519 */,
  /*  793 */ ((uint32_t)0x072b01a6 | ((uint32_t)(14) << 27)) /* 0.447999618 */,
  /*  794 */ ((uint32_t)0x072e17a9 | ((uint32_t)(14) << 27)) /* 0.448753033 */,
  /*  795 */ ((uint32_t)0x07312e01 | ((uint32_t)(14) << 27)) /* 0.449506765 */,
  /*  796 */ ((uint32_t)0x073444ae | ((uint32_t)(14) << 27)) /* 0.450260813 */,
  /*  797 */ ((uint32_t)0x07375bb0 | ((uint32_t)(14) << 27)) /* 0.451015176 */,
  /*  798 */ ((uint32_t)0x073a7307 | ((uint32_t)(14) << 27)) /* 0.451769856 */,
  /*  799 */ ((uint32_t)0x073d8ab2 | ((uint32_t)(14) << 27)) /* 0.452524850 */,

  /*  800 */ ((uint32_t)0x0740a2b2 | ((uint32_t)(14) << 27)) /* 0.453280160 */,
  /*  801 */ ((uint32_t)0x0743bb06 | ((uint32_t)(14) << 27)) /* 0.454035784 */,
  /*  802 */ ((uint32_t)0x0746d3af | ((uint32_t)(14) << 27)) /* 0.454791723 */,
  /*  803 */ ((uint32_t)0x0749ecac | ((uint32_t)(14) << 27)) /* 0.455547976 */,
  /*  804 */ ((uint32_t)0x074d05fe | ((uint32_t)(14) << 27)) /* 0.456304543 */,
  /*  805 */ ((uint32_t)0x07501fa3 | ((uint32_t)(14) << 27)) /* 0.457061423 */,
  /*  806 */ ((uint32_t)0x0753399d | ((uint32_t)(14) << 27)) /* 0.457818618 */,
  /*  807 */ ((uint32_t)0x075653eb | ((uint32_t)(14) << 27)) /* 0.458576125 */,
  /*  808 */ ((uint32_t)0x07596e8d | ((uint32_t)(14) << 27)) /* 0.459333946 */,
  /*  809 */ ((uint32_t)0x075c8983 | ((uint32_t)(14) << 27)) /* 0.460092079 */,
  /*  810 */ ((uint32_t)0x075fa4cc | ((uint32_t)(14) << 27)) /* 0.460850524 */,
  /*  811 */ ((uint32_t)0x0762c06a | ((uint32_t)(14) << 27)) /* 0.461609282 */,
  /*  812 */ ((uint32_t)0x0765dc5b | ((uint32_t)(14) << 27)) /* 0.462368352 */,
  /*  813 */ ((uint32_t)0x0768f8a0 | ((uint32_t)(14) << 27)) /* 0.463127733 */,
  /*  814 */ ((uint32_t)0x076c1538 | ((uint32_t)(14) << 27)) /* 0.463887426 */,
  /*  815 */ ((uint32_t)0x076f3224 | ((uint32_t)(14) << 27)) /* 0.464647430 */,

  /*  816 */ ((uint32_t)0x07724f64 | ((uint32_t)(14) << 27)) /* 0.465407744 */,
  /*  817 */ ((uint32_t)0x07756cf7 | ((uint32_t)(14) << 27)) /* 0.466168370 */,
  /*  818 */ ((uint32_t)0x07788add | ((uint32_t)(14) << 27)) /* 0.466929306 */,
  /*  819 */ ((uint32_t)0x077ba916 | ((uint32_t)(14) << 27)) /* 0.467690552 */,
  /*  820 */ ((uint32_t)0x077ec7a3 | ((uint32_t)(14) << 27)) /* 0.468452108 */,
  /*  821 */ ((uint32_t)0x0781e683 | ((uint32_t)(14) << 27)) /* 0.469213973 */,
  /*  822 */ ((uint32_t)0x078505b5 | ((uint32_t)(14) << 27)) /* 0.469976148 */,
  /*  823 */ ((uint32_t)0x0788253b | ((uint32_t)(14) << 27)) /* 0.470738632 */,
  /*  824 */ ((uint32_t)0x078b4514 | ((uint32_t)(14) << 27)) /* 0.471501425 */,
  /*  825 */ ((uint32_t)0x078e653f | ((uint32_t)(14) << 27)) /* 0.472264527 */,
  /*  826 */ ((uint32_t)0x079185be | ((uint32_t)(14) << 27)) /* 0.473027937 */,
  /*  827 */ ((uint32_t)0x0794a68f | ((uint32_t)(14) << 27)) /* 0.473791655 */,
  /*  828 */ ((uint32_t)0x0797c7b2 | ((uint32_t)(14) << 27)) /* 0.474555681 */,
  /*  829 */ ((uint32_t)0x079ae929 | ((uint32_t)(14) << 27)) /* 0.475320014 */,
  /*  830 */ ((uint32_t)0x079e0af1 | ((uint32_t)(14) << 27)) /* 0.476084655 */,
  /*  831 */ ((uint32_t)0x07a12d0c | ((uint32_t)(14) << 27)) /* 0.476849603 */,

  /*  832 */ ((uint32_t)0x07a44f7a | ((uint32_t)(14) << 27)) /* 0.477614858 */,
  /*  833 */ ((uint32_t)0x07a7723a | ((uint32_t)(14) << 27)) /* 0.478380420 */,
  /*  834 */ ((uint32_t)0x07aa954c | ((uint32_t)(14) << 27)) /* 0.479146288 */,
  /*  835 */ ((uint32_t)0x07adb8b0 | ((uint32_t)(14) << 27)) /* 0.479912463 */,
  /*  836 */ ((uint32_t)0x07b0dc67 | ((uint32_t)(14) << 27)) /* 0.480678943 */,
  /*  837 */ ((uint32_t)0x07b4006f | ((uint32_t)(14) << 27)) /* 0.481445729 */,
  /*  838 */ ((uint32_t)0x07b724ca | ((uint32_t)(14) << 27)) /* 0.482212820 */,
  /*  839 */ ((uint32_t)0x07ba4976 | ((uint32_t)(14) << 27)) /* 0.482980216 */,
  /*  840 */ ((uint32_t)0x07bd6e75 | ((uint32_t)(14) << 27)) /* 0.483747918 */,
  /*  841 */ ((uint32_t)0x07c093c5 | ((uint32_t)(14) << 27)) /* 0.484515924 */,
  /*  842 */ ((uint32_t)0x07c3b967 | ((uint32_t)(14) << 27)) /* 0.485284235 */,
  /*  843 */ ((uint32_t)0x07c6df5a | ((uint32_t)(14) << 27)) /* 0.486052849 */,
  /*  844 */ ((uint32_t)0x07ca059f | ((uint32_t)(14) << 27)) /* 0.486821768 */,
  /*  845 */ ((uint32_t)0x07cd2c36 | ((uint32_t)(14) << 27)) /* 0.487590991 */,
  /*  846 */ ((uint32_t)0x07d0531e | ((uint32_t)(14) << 27)) /* 0.488360517 */,
  /*  847 */ ((uint32_t)0x07d37a57 | ((uint32_t)(14) << 27)) /* 0.489130346 */,

  /*  848 */ ((uint32_t)0x07d6a1e2 | ((uint32_t)(14) << 27)) /* 0.489900479 */,
  /*  849 */ ((uint32_t)0x07d9c9be | ((uint32_t)(14) << 27)) /* 0.490670914 */,
  /*  850 */ ((uint32_t)0x07dcf1ec | ((uint32_t)(14) << 27)) /* 0.491441651 */,
  /*  851 */ ((uint32_t)0x07e01a6a | ((uint32_t)(14) << 27)) /* 0.492212691 */,
  /*  852 */ ((uint32_t)0x07e3433a | ((uint32_t)(14) << 27)) /* 0.492984033 */,
  /*  853 */ ((uint32_t)0x07e66c5a | ((uint32_t)(14) << 27)) /* 0.493755677 */,
  /*  854 */ ((uint32_t)0x07e995cc | ((uint32_t)(14) << 27)) /* 0.494527623 */,
  /*  855 */ ((uint32_t)0x07ecbf8e | ((uint32_t)(14) << 27)) /* 0.495299870 */,
  /*  856 */ ((uint32_t)0x07efe9a1 | ((uint32_t)(14) << 27)) /* 0.496072418 */,
  /*  857 */ ((uint32_t)0x07f31405 | ((uint32_t)(14) << 27)) /* 0.496845266 */,
  /*  858 */ ((uint32_t)0x07f63eba | ((uint32_t)(14) << 27)) /* 0.497618416 */,
  /*  859 */ ((uint32_t)0x07f969c0 | ((uint32_t)(14) << 27)) /* 0.498391866 */,
  /*  860 */ ((uint32_t)0x07fc9516 | ((uint32_t)(14) << 27)) /* 0.499165616 */,
  /*  861 */ ((uint32_t)0x07ffc0bc | ((uint32_t)(14) << 27)) /* 0.499939666 */,
  /*  862 */ ((uint32_t)0x04017659 | ((uint32_t)(15) << 27)) /* 0.250357008 */,
  /*  863 */ ((uint32_t)0x04030c7d | ((uint32_t)(15) << 27)) /* 0.250744333 */,

  /*  864 */ ((uint32_t)0x0404a2c9 | ((uint32_t)(15) << 27)) /* 0.251131807 */,
  /*  865 */ ((uint32_t)0x0406393d | ((uint32_t)(15) << 27)) /* 0.251519431 */,
  /*  866 */ ((uint32_t)0x0407cfd9 | ((uint32_t)(15) << 27)) /* 0.251907204 */,
  /*  867 */ ((uint32_t)0x0409669d | ((uint32_t)(15) << 27)) /* 0.252295127 */,
  /*  868 */ ((uint32_t)0x040afd89 | ((uint32_t)(15) << 27)) /* 0.252683198 */,
  /*  869 */ ((uint32_t)0x040c949e | ((uint32_t)(15) << 27)) /* 0.253071419 */,
  /*  870 */ ((uint32_t)0x040e2bda | ((uint32_t)(15) << 27)) /* 0.253459789 */,
  /*  871 */ ((uint32_t)0x040fc33e | ((uint32_t)(15) << 27)) /* 0.253848307 */,
  /*  872 */ ((uint32_t)0x04115aca | ((uint32_t)(15) << 27)) /* 0.254236974 */,
  /*  873 */ ((uint32_t)0x0412f27e | ((uint32_t)(15) << 27)) /* 0.254625790 */,
  /*  874 */ ((uint32_t)0x04148a5a | ((uint32_t)(15) << 27)) /* 0.255014755 */,
  /*  875 */ ((uint32_t)0x0416225d | ((uint32_t)(15) << 27)) /* 0.255403867 */,
  /*  876 */ ((uint32_t)0x0417ba89 | ((uint32_t)(15) << 27)) /* 0.255793128 */,
  /*  877 */ ((uint32_t)0x041952dc | ((uint32_t)(15) << 27)) /* 0.256182537 */,
  /*  878 */ ((uint32_t)0x041aeb57 | ((uint32_t)(15) << 27)) /* 0.256572095 */,
  /*  879 */ ((uint32_t)0x041c83fa | ((uint32_t)(15) << 27)) /* 0.256961800 */,

  /*  880 */ ((uint32_t)0x041e1cc4 | ((uint32_t)(15) << 27)) /* 0.257351652 */,
  /*  881 */ ((uint32_t)0x041fb5b6 | ((uint32_t)(15) << 27)) /* 0.257741653 */,
  /*  882 */ ((uint32_t)0x04214ed0 | ((uint32_t)(15) << 27)) /* 0.258131801 */,
  /*  883 */ ((uint32_t)0x0422e811 | ((uint32_t)(15) << 27)) /* 0.258522097 */,
  /*  884 */ ((uint32_t)0x04248179 | ((uint32_t)(15) << 27)) /* 0.258912540 */,
  /*  885 */ ((uint32_t)0x04261b0a | ((uint32_t)(15) << 27)) /* 0.259303130 */,
  /*  886 */ ((uint32_t)0x0427b4c2 | ((uint32_t)(15) << 27)) /* 0.259693868 */,
  /*  887 */ ((uint32_t)0x04294ea1 | ((uint32_t)(15) << 27)) /* 0.260084752 */,
  /*  888 */ ((uint32_t)0x042ae8a7 | ((uint32_t)(15) << 27)) /* 0.260475783 */,
  /*  889 */ ((uint32_t)0x042c82d6 | ((uint32_t)(15) << 27)) /* 0.260866961 */,
  /*  890 */ ((uint32_t)0x042e1d2b | ((uint32_t)(15) << 27)) /* 0.261258286 */,
  /*  891 */ ((uint32_t)0x042fb7a8 | ((uint32_t)(15) << 27)) /* 0.261649758 */,
  /*  892 */ ((uint32_t)0x0431524c | ((uint32_t)(15) << 27)) /* 0.262041376 */,
  /*  893 */ ((uint32_t)0x0432ed17 | ((uint32_t)(15) << 27)) /* 0.262433140 */,
  /*  894 */ ((uint32_t)0x0434880a | ((uint32_t)(15) << 27)) /* 0.262825051 */,
  /*  895 */ ((uint32_t)0x04362324 | ((uint32_t)(15) << 27)) /* 0.263217107 */,

  /*  896 */ ((uint32_t)0x0437be65 | ((uint32_t)(15) << 27)) /* 0.263609310 */,
  /*  897 */ ((uint32_t)0x043959cd | ((uint32_t)(15) << 27)) /* 0.264001659 */,
  /*  898 */ ((uint32_t)0x043af55d | ((uint32_t)(15) << 27)) /* 0.264394153 */,
  /*  899 */ ((uint32_t)0x043c9113 | ((uint32_t)(15) << 27)) /* 0.264786794 */,
  /*  900 */ ((uint32_t)0x043e2cf1 | ((uint32_t)(15) << 27)) /* 0.265179580 */,
  /*  901 */ ((uint32_t)0x043fc8f6 | ((uint32_t)(15) << 27)) /* 0.265572511 */,
  /*  902 */ ((uint32_t)0x04416522 | ((uint32_t)(15) << 27)) /* 0.265965588 */,
  /*  903 */ ((uint32_t)0x04430174 | ((uint32_t)(15) << 27)) /* 0.266358810 */,
  /*  904 */ ((uint32_t)0x04449dee | ((uint32_t)(15) << 27)) /* 0.266752177 */,
  /*  905 */ ((uint32_t)0x04463a8f | ((uint32_t)(15) << 27)) /* 0.267145689 */,
  /*  906 */ ((uint32_t)0x0447d756 | ((uint32_t)(15) << 27)) /* 0.267539347 */,
  /*  907 */ ((uint32_t)0x04497445 | ((uint32_t)(15) << 27)) /* 0.267933149 */,
  /*  908 */ ((uint32_t)0x044b115a | ((uint32_t)(15) << 27)) /* 0.268327096 */,
  /*  909 */ ((uint32_t)0x044cae96 | ((uint32_t)(15) << 27)) /* 0.268721187 */,
  /*  910 */ ((uint32_t)0x044e4bf9 | ((uint32_t)(15) << 27)) /* 0.269115423 */,
  /*  911 */ ((uint32_t)0x044fe983 | ((uint32_t)(15) << 27)) /* 0.269509804 */,

  /*  912 */ ((uint32_t)0x04518733 | ((uint32_t)(15) << 27)) /* 0.269904329 */,
  /*  913 */ ((uint32_t)0x0453250a | ((uint32_t)(15) << 27)) /* 0.270298998 */,
  /*  914 */ ((uint32_t)0x0454c308 | ((uint32_t)(15) << 27)) /* 0.270693811 */,
  /*  915 */ ((uint32_t)0x0456612d | ((uint32_t)(15) << 27)) /* 0.271088768 */,
  /*  916 */ ((uint32_t)0x0457ff78 | ((uint32_t)(15) << 27)) /* 0.271483869 */,
  /*  917 */ ((uint32_t)0x04599dea | ((uint32_t)(15) << 27)) /* 0.271879114 */,
  /*  918 */ ((uint32_t)0x045b3c82 | ((uint32_t)(15) << 27)) /* 0.272274503 */,
  /*  919 */ ((uint32_t)0x045cdb41 | ((uint32_t)(15) << 27)) /* 0.272670035 */,
  /*  920 */ ((uint32_t)0x045e7a26 | ((uint32_t)(15) << 27)) /* 0.273065710 */,
  /*  921 */ ((uint32_t)0x04601932 | ((uint32_t)(15) << 27)) /* 0.273461530 */,
  /*  922 */ ((uint32_t)0x0461b864 | ((uint32_t)(15) << 27)) /* 0.273857492 */,
  /*  923 */ ((uint32_t)0x046357bd | ((uint32_t)(15) << 27)) /* 0.274253597 */,
  /*  924 */ ((uint32_t)0x0464f73c | ((uint32_t)(15) << 27)) /* 0.274649846 */,
  /*  925 */ ((uint32_t)0x046696e2 | ((uint32_t)(15) << 27)) /* 0.275046238 */,
  /*  926 */ ((uint32_t)0x046836ae | ((uint32_t)(15) << 27)) /* 0.275442772 */,
  /*  927 */ ((uint32_t)0x0469d6a0 | ((uint32_t)(15) << 27)) /* 0.275839449 */,

  /*  928 */ ((uint32_t)0x046b76b9 | ((uint32_t)(15) << 27)) /* 0.276236269 */,
  /*  929 */ ((uint32_t)0x046d16f7 | ((uint32_t)(15) << 27)) /* 0.276633232 */,
  /*  930 */ ((uint32_t)0x046eb75c | ((uint32_t)(15) << 27)) /* 0.277030337 */,
  /*  931 */ ((uint32_t)0x047057e8 | ((uint32_t)(15) << 27)) /* 0.277427584 */,
  /*  932 */ ((uint32_t)0x0471f899 | ((uint32_t)(15) << 27)) /* 0.277824973 */,
  /*  933 */ ((uint32_t)0x04739971 | ((uint32_t)(15) << 27)) /* 0.278222505 */,
  /*  934 */ ((uint32_t)0x04753a6f | ((uint32_t)(15) << 27)) /* 0.278620179 */,
  /*  935 */ ((uint32_t)0x0476db92 | ((uint32_t)(15) << 27)) /* 0.279017995 */,
  /*  936 */ ((uint32_t)0x04787cdc | ((uint32_t)(15) << 27)) /* 0.279415952 */,
  /*  937 */ ((uint32_t)0x047a1e4c | ((uint32_t)(15) << 27)) /* 0.279814051 */,
  /*  938 */ ((uint32_t)0x047bbfe2 | ((uint32_t)(15) << 27)) /* 0.280212292 */,
  /*  939 */ ((uint32_t)0x047d619e | ((uint32_t)(15) << 27)) /* 0.280610675 */,
  /*  940 */ ((uint32_t)0x047f0380 | ((uint32_t)(15) << 27)) /* 0.281009199 */,
  /*  941 */ ((uint32_t)0x0480a588 | ((uint32_t)(15) << 27)) /* 0.281407864 */,
  /*  942 */ ((uint32_t)0x048247b6 | ((uint32_t)(15) << 27)) /* 0.281806670 */,
  /*  943 */ ((uint32_t)0x0483ea0a | ((uint32_t)(15) << 27)) /* 0.282205618 */,

  /*  944 */ ((uint32_t)0x04858c83 | ((uint32_t)(15) << 27)) /* 0.282604707 */,
  /*  945 */ ((uint32_t)0x04872f22 | ((uint32_t)(15) << 27)) /* 0.283003936 */,
  /*  946 */ ((uint32_t)0x0488d1e8 | ((uint32_t)(15) << 27)) /* 0.283403307 */,
  /*  947 */ ((uint32_t)0x048a74d3 | ((uint32_t)(15) << 27)) /* 0.283802818 */,
  /*  948 */ ((uint32_t)0x048c17e3 | ((uint32_t)(15) << 27)) /* 0.284202470 */,
  /*  949 */ ((uint32_t)0x048dbb1a | ((uint32_t)(15) << 27)) /* 0.284602263 */,
  /*  950 */ ((uint32_t)0x048f5e76 | ((uint32_t)(15) << 27)) /* 0.285002195 */,
  /*  951 */ ((uint32_t)0x049101f8 | ((uint32_t)(15) << 27)) /* 0.285402269 */,
  /*  952 */ ((uint32_t)0x0492a59f | ((uint32_t)(15) << 27)) /* 0.285802482 */,
  /*  953 */ ((uint32_t)0x0494496c | ((uint32_t)(15) << 27)) /* 0.286202836 */,
  /*  954 */ ((uint32_t)0x0495ed5f | ((uint32_t)(15) << 27)) /* 0.286603329 */,
  /*  955 */ ((uint32_t)0x04979177 | ((uint32_t)(15) << 27)) /* 0.287003963 */,
  /*  956 */ ((uint32_t)0x049935b5 | ((uint32_t)(15) << 27)) /* 0.287404737 */,
  /*  957 */ ((uint32_t)0x049ada19 | ((uint32_t)(15) << 27)) /* 0.287805650 */,
  /*  958 */ ((uint32_t)0x049c7ea1 | ((uint32_t)(15) << 27)) /* 0.288206703 */,
  /*  959 */ ((uint32_t)0x049e2350 | ((uint32_t)(15) << 27)) /* 0.288607895 */,

  /*  960 */ ((uint32_t)0x049fc824 | ((uint32_t)(15) << 27)) /* 0.289009227 */,
  /*  961 */ ((uint32_t)0x04a16d1d | ((uint32_t)(15) << 27)) /* 0.289410699 */,
  /*  962 */ ((uint32_t)0x04a3123b | ((uint32_t)(15) << 27)) /* 0.289812309 */,
  /*  963 */ ((uint32_t)0x04a4b77f | ((uint32_t)(15) << 27)) /* 0.290214059 */,
  /*  964 */ ((uint32_t)0x04a65ce8 | ((uint32_t)(15) << 27)) /* 0.290615948 */,
  /*  965 */ ((uint32_t)0x04a80277 | ((uint32_t)(15) << 27)) /* 0.291017976 */,
  /*  966 */ ((uint32_t)0x04a9a82b | ((uint32_t)(15) << 27)) /* 0.291420143 */,
  /*  967 */ ((uint32_t)0x04ab4e04 | ((uint32_t)(15) << 27)) /* 0.291822449 */,
  /*  968 */ ((uint32_t)0x04acf402 | ((uint32_t)(15) << 27)) /* 0.292224893 */,
  /*  969 */ ((uint32_t)0x04ae9a26 | ((uint32_t)(15) << 27)) /* 0.292627476 */,
  /*  970 */ ((uint32_t)0x04b0406e | ((uint32_t)(15) << 27)) /* 0.293030197 */,
  /*  971 */ ((uint32_t)0x04b1e6dc | ((uint32_t)(15) << 27)) /* 0.293433057 */,
  /*  972 */ ((uint32_t)0x04b38d6f | ((uint32_t)(15) << 27)) /* 0.293836055 */,
  /*  973 */ ((uint32_t)0x04b53427 | ((uint32_t)(15) << 27)) /* 0.294239192 */,
  /*  974 */ ((uint32_t)0x04b6db05 | ((uint32_t)(15) << 27)) /* 0.294642466 */,
  /*  975 */ ((uint32_t)0x04b88207 | ((uint32_t)(15) << 27)) /* 0.295045879 */,

  /*  976 */ ((uint32_t)0x04ba292e | ((uint32_t)(15) << 27)) /* 0.295449429 */,
  /*  977 */ ((uint32_t)0x04bbd07a | ((uint32_t)(15) << 27)) /* 0.295853118 */,
  /*  978 */ ((uint32_t)0x04bd77ec | ((uint32_t)(15) << 27)) /* 0.296256944 */,
  /*  979 */ ((uint32_t)0x04bf1f82 | ((uint32_t)(15) << 27)) /* 0.296660907 */,
  /*  980 */ ((uint32_t)0x04c0c73d | ((uint32_t)(15) << 27)) /* 0.297065009 */,
  /*  981 */ ((uint32_t)0x04c26f1d | ((uint32_t)(15) << 27)) /* 0.297469248 */,
  /*  982 */ ((uint32_t)0x04c41722 | ((uint32_t)(15) << 27)) /* 0.297873624 */,
  /*  983 */ ((uint32_t)0x04c5bf4c | ((uint32_t)(15) << 27)) /* 0.298278137 */,
  /*  984 */ ((uint32_t)0x04c7679a | ((uint32_t)(15) << 27)) /* 0.298682788 */,
  /*  985 */ ((uint32_t)0x04c9100d | ((uint32_t)(15) << 27)) /* 0.299087576 */,
  /*  986 */ ((uint32_t)0x04cab8a6 | ((uint32_t)(15) << 27)) /* 0.299492500 */,
  /*  987 */ ((uint32_t)0x04cc6163 | ((uint32_t)(15) << 27)) /* 0.299897562 */,
  /*  988 */ ((uint32_t)0x04ce0a44 | ((uint32_t)(15) << 27)) /* 0.300302761 */,
  /*  989 */ ((uint32_t)0x04cfb34b | ((uint32_t)(15) << 27)) /* 0.300708096 */,
  /*  990 */ ((uint32_t)0x04d15c76 | ((uint32_t)(15) << 27)) /* 0.301113568 */,
  /*  991 */ ((uint32_t)0x04d305c5 | ((uint32_t)(15) << 27)) /* 0.301519176 */,

  /*  992 */ ((uint32_t)0x04d4af3a | ((uint32_t)(15) << 27)) /* 0.301924921 */,
  /*  993 */ ((uint32_t)0x04d658d2 | ((uint32_t)(15) << 27)) /* 0.302330802 */,
  /*  994 */ ((uint32_t)0x04d80290 | ((uint32_t)(15) << 27)) /* 0.302736820 */,
  /*  995 */ ((uint32_t)0x04d9ac72 | ((uint32_t)(15) << 27)) /* 0.303142973 */,
  /*  996 */ ((uint32_t)0x04db5679 | ((uint32_t)(15) << 27)) /* 0.303549263 */,
  /*  997 */ ((uint32_t)0x04dd00a4 | ((uint32_t)(15) << 27)) /* 0.303955689 */,
  /*  998 */ ((uint32_t)0x04deaaf3 | ((uint32_t)(15) << 27)) /* 0.304362251 */,
  /*  999 */ ((uint32_t)0x04e05567 | ((uint32_t)(15) << 27)) /* 0.304768948 */,
  /* 1000 */ ((uint32_t)0x04e20000 | ((uint32_t)(15) << 27)) /* 0.305175781 */,
  /* 1001 */ ((uint32_t)0x04e3aabd | ((uint32_t)(15) << 27)) /* 0.305582750 */,
  /* 1002 */ ((uint32_t)0x04e5559e | ((uint32_t)(15) << 27)) /* 0.305989854 */,
  /* 1003 */ ((uint32_t)0x04e700a3 | ((uint32_t)(15) << 27)) /* 0.306397094 */,
  /* 1004 */ ((uint32_t)0x04e8abcd | ((uint32_t)(15) << 27)) /* 0.306804470 */,
  /* 1005 */ ((uint32_t)0x04ea571c | ((uint32_t)(15) << 27)) /* 0.307211980 */,
  /* 1006 */ ((uint32_t)0x04ec028e | ((uint32_t)(15) << 27)) /* 0.307619626 */,
  /* 1007 */ ((uint32_t)0x04edae25 | ((uint32_t)(15) << 27)) /* 0.308027406 */,

  /* 1008 */ ((uint32_t)0x04ef59e0 | ((uint32_t)(15) << 27)) /* 0.308435322 */,
  /* 1009 */ ((uint32_t)0x04f105bf | ((uint32_t)(15) << 27)) /* 0.308843373 */,
  /* 1010 */ ((uint32_t)0x04f2b1c3 | ((uint32_t)(15) << 27)) /* 0.309251558 */,
  /* 1011 */ ((uint32_t)0x04f45dea | ((uint32_t)(15) << 27)) /* 0.309659879 */,
  /* 1012 */ ((uint32_t)0x04f60a36 | ((uint32_t)(15) << 27)) /* 0.310068333 */,
  /* 1013 */ ((uint32_t)0x04f7b6a6 | ((uint32_t)(15) << 27)) /* 0.310476923 */,
  /* 1014 */ ((uint32_t)0x04f9633a | ((uint32_t)(15) << 27)) /* 0.310885647 */,
  /* 1015 */ ((uint32_t)0x04fb0ff2 | ((uint32_t)(15) << 27)) /* 0.311294505 */,
  /* 1016 */ ((uint32_t)0x04fcbcce | ((uint32_t)(15) << 27)) /* 0.311703498 */,
  /* 1017 */ ((uint32_t)0x04fe69ce | ((uint32_t)(15) << 27)) /* 0.312112625 */,
  /* 1018 */ ((uint32_t)0x050016f3 | ((uint32_t)(15) << 27)) /* 0.312521885 */,
  /* 1019 */ ((uint32_t)0x0501c43b | ((uint32_t)(15) << 27)) /* 0.312931280 */,
  /* 1020 */ ((uint32_t)0x050371a7 | ((uint32_t)(15) << 27)) /* 0.313340809 */,
  /* 1021 */ ((uint32_t)0x05051f37 | ((uint32_t)(15) << 27)) /* 0.313750472 */,
  /* 1022 */ ((uint32_t)0x0506cceb | ((uint32_t)(15) << 27)) /* 0.314160269 */,
  /* 1023 */ ((uint32_t)0x05087ac2 | ((uint32_t)(15) << 27)) /* 0.314570199 */,

  /* 1024 */ ((uint32_t)0x050a28be | ((uint32_t)(15) << 27)) /* 0.314980262 */,
  /* 1025 */ ((uint32_t)0x050bd6de | ((uint32_t)(15) << 27)) /* 0.315390460 */,
  /* 1026 */ ((uint32_t)0x050d8521 | ((uint32_t)(15) << 27)) /* 0.315800790 */,
  /* 1027 */ ((uint32_t)0x050f3388 | ((uint32_t)(15) << 27)) /* 0.316211255 */,
  /* 1028 */ ((uint32_t)0x0510e213 | ((uint32_t)(15) << 27)) /* 0.316621852 */,
  /* 1029 */ ((uint32_t)0x051290c2 | ((uint32_t)(15) << 27)) /* 0.317032582 */,
  /* 1030 */ ((uint32_t)0x05143f94 | ((uint32_t)(15) << 27)) /* 0.317443446 */,
  /* 1031 */ ((uint32_t)0x0515ee8a | ((uint32_t)(15) << 27)) /* 0.317854442 */,
  /* 1032 */ ((uint32_t)0x05179da4 | ((uint32_t)(15) << 27)) /* 0.318265572 */,
  /* 1033 */ ((uint32_t)0x05194ce1 | ((uint32_t)(15) << 27)) /* 0.318676834 */,
  /* 1034 */ ((uint32_t)0x051afc42 | ((uint32_t)(15) << 27)) /* 0.319088229 */,
  /* 1035 */ ((uint32_t)0x051cabc7 | ((uint32_t)(15) << 27)) /* 0.319499756 */,
  /* 1036 */ ((uint32_t)0x051e5b6f | ((uint32_t)(15) << 27)) /* 0.319911417 */,
  /* 1037 */ ((uint32_t)0x05200b3a | ((uint32_t)(15) << 27)) /* 0.320323209 */,
  /* 1038 */ ((uint32_t)0x0521bb2a | ((uint32_t)(15) << 27)) /* 0.320735134 */,
  /* 1039 */ ((uint32_t)0x05236b3d | ((uint32_t)(15) << 27)) /* 0.321147192 */,

  /* 1040 */ ((uint32_t)0x05251b73 | ((uint32_t)(15) << 27)) /* 0.321559381 */,
  /* 1041 */ ((uint32_t)0x0526cbcd | ((uint32_t)(15) << 27)) /* 0.321971703 */,
  /* 1042 */ ((uint32_t)0x05287c4a | ((uint32_t)(15) << 27)) /* 0.322384156 */,
  /* 1043 */ ((uint32_t)0x052a2cea | ((uint32_t)(15) << 27)) /* 0.322796742 */,
  /* 1044 */ ((uint32_t)0x052bddae | ((uint32_t)(15) << 27)) /* 0.323209460 */,
  /* 1045 */ ((uint32_t)0x052d8e96 | ((uint32_t)(15) << 27)) /* 0.323622309 */,
  /* 1046 */ ((uint32_t)0x052f3fa1 | ((uint32_t)(15) << 27)) /* 0.324035290 */,
  /* 1047 */ ((uint32_t)0x0530f0cf | ((uint32_t)(15) << 27)) /* 0.324448403 */,
  /* 1048 */ ((uint32_t)0x0532a220 | ((uint32_t)(15) << 27)) /* 0.324861647 */,
  /* 1049 */ ((uint32_t)0x05345395 | ((uint32_t)(15) << 27)) /* 0.325275023 */,
  /* 1050 */ ((uint32_t)0x0536052d | ((uint32_t)(15) << 27)) /* 0.325688530 */,
  /* 1051 */ ((uint32_t)0x0537b6e8 | ((uint32_t)(15) << 27)) /* 0.326102168 */,
  /* 1052 */ ((uint32_t)0x053968c6 | ((uint32_t)(15) << 27)) /* 0.326515938 */,
  /* 1053 */ ((uint32_t)0x053b1ac8 | ((uint32_t)(15) << 27)) /* 0.326929839 */,
  /* 1054 */ ((uint32_t)0x053ccced | ((uint32_t)(15) << 27)) /* 0.327343870 */,
  /* 1055 */ ((uint32_t)0x053e7f35 | ((uint32_t)(15) << 27)) /* 0.327758033 */,

  /* 1056 */ ((uint32_t)0x054031a0 | ((uint32_t)(15) << 27)) /* 0.328172327 */,
  /* 1057 */ ((uint32_t)0x0541e42e | ((uint32_t)(15) << 27)) /* 0.328586751 */,
  /* 1058 */ ((uint32_t)0x054396df | ((uint32_t)(15) << 27)) /* 0.329001306 */,
  /* 1059 */ ((uint32_t)0x054549b4 | ((uint32_t)(15) << 27)) /* 0.329415992 */,
  /* 1060 */ ((uint32_t)0x0546fcab | ((uint32_t)(15) << 27)) /* 0.329830808 */,
  /* 1061 */ ((uint32_t)0x0548afc6 | ((uint32_t)(15) << 27)) /* 0.330245755 */,
  /* 1062 */ ((uint32_t)0x054a6303 | ((uint32_t)(15) << 27)) /* 0.330660832 */,
  /* 1063 */ ((uint32_t)0x054c1663 | ((uint32_t)(15) << 27)) /* 0.331076039 */,
  /* 1064 */ ((uint32_t)0x054dc9e7 | ((uint32_t)(15) << 27)) /* 0.331491377 */,
  /* 1065 */ ((uint32_t)0x054f7d8d | ((uint32_t)(15) << 27)) /* 0.331906845 */,
  /* 1066 */ ((uint32_t)0x05513156 | ((uint32_t)(15) << 27)) /* 0.332322443 */,
  /* 1067 */ ((uint32_t)0x0552e542 | ((uint32_t)(15) << 27)) /* 0.332738170 */,
  /* 1068 */ ((uint32_t)0x05549951 | ((uint32_t)(15) << 27)) /* 0.333154028 */,
  /* 1069 */ ((uint32_t)0x05564d83 | ((uint32_t)(15) << 27)) /* 0.333570016 */,
  /* 1070 */ ((uint32_t)0x055801d8 | ((uint32_t)(15) << 27)) /* 0.333986133 */,
  /* 1071 */ ((uint32_t)0x0559b64f | ((uint32_t)(15) << 27)) /* 0.334402380 */,

  /* 1072 */ ((uint32_t)0x055b6ae9 | ((uint32_t)(15) << 27)) /* 0.334818756 */,
  /* 1073 */ ((uint32_t)0x055d1fa6 | ((uint32_t)(15) << 27)) /* 0.335235262 */,
  /* 1074 */ ((uint32_t)0x055ed486 | ((uint32_t)(15) << 27)) /* 0.335651898 */,
  /* 1075 */ ((uint32_t)0x05608988 | ((uint32_t)(15) << 27)) /* 0.336068662 */,
  /* 1076 */ ((uint32_t)0x05623ead | ((uint32_t)(15) << 27)) /* 0.336485556 */,
  /* 1077 */ ((uint32_t)0x0563f3f5 | ((uint32_t)(15) << 27)) /* 0.336902579 */,
  /* 1078 */ ((uint32_t)0x0565a960 | ((uint32_t)(15) << 27)) /* 0.337319732 */,
  /* 1079 */ ((uint32_t)0x05675eed | ((uint32_t)(15) << 27)) /* 0.337737013 */,
  /* 1080 */ ((uint32_t)0x0569149c | ((uint32_t)(15) << 27)) /* 0.338154423 */,
  /* 1081 */ ((uint32_t)0x056aca6f | ((uint32_t)(15) << 27)) /* 0.338571962 */,
  /* 1082 */ ((uint32_t)0x056c8064 | ((uint32_t)(15) << 27)) /* 0.338989630 */,
  /* 1083 */ ((uint32_t)0x056e367b | ((uint32_t)(15) << 27)) /* 0.339407426 */,
  /* 1084 */ ((uint32_t)0x056fecb5 | ((uint32_t)(15) << 27)) /* 0.339825351 */,
  /* 1085 */ ((uint32_t)0x0571a311 | ((uint32_t)(15) << 27)) /* 0.340243405 */,
  /* 1086 */ ((uint32_t)0x05735990 | ((uint32_t)(15) << 27)) /* 0.340661587 */,
  /* 1087 */ ((uint32_t)0x05751032 | ((uint32_t)(15) << 27)) /* 0.341079898 */,

  /* 1088 */ ((uint32_t)0x0576c6f5 | ((uint32_t)(15) << 27)) /* 0.341498336 */,
  /* 1089 */ ((uint32_t)0x05787ddc | ((uint32_t)(15) << 27)) /* 0.341916903 */,
  /* 1090 */ ((uint32_t)0x057a34e4 | ((uint32_t)(15) << 27)) /* 0.342335598 */,
  /* 1091 */ ((uint32_t)0x057bec0f | ((uint32_t)(15) << 27)) /* 0.342754421 */,
  /* 1092 */ ((uint32_t)0x057da35d | ((uint32_t)(15) << 27)) /* 0.343173373 */,
  /* 1093 */ ((uint32_t)0x057f5acc | ((uint32_t)(15) << 27)) /* 0.343592452 */,
  /* 1094 */ ((uint32_t)0x0581125e | ((uint32_t)(15) << 27)) /* 0.344011659 */,
  /* 1095 */ ((uint32_t)0x0582ca12 | ((uint32_t)(15) << 27)) /* 0.344430993 */,
  /* 1096 */ ((uint32_t)0x058481e9 | ((uint32_t)(15) << 27)) /* 0.344850455 */,
  /* 1097 */ ((uint32_t)0x058639e2 | ((uint32_t)(15) << 27)) /* 0.345270045 */,
  /* 1098 */ ((uint32_t)0x0587f1fd | ((uint32_t)(15) << 27)) /* 0.345689763 */,
  /* 1099 */ ((uint32_t)0x0589aa3a | ((uint32_t)(15) << 27)) /* 0.346109608 */,
  /* 1100 */ ((uint32_t)0x058b629a | ((uint32_t)(15) << 27)) /* 0.346529580 */,
  /* 1101 */ ((uint32_t)0x058d1b1b | ((uint32_t)(15) << 27)) /* 0.346949679 */,
  /* 1102 */ ((uint32_t)0x058ed3bf | ((uint32_t)(15) << 27)) /* 0.347369906 */,
  /* 1103 */ ((uint32_t)0x05908c85 | ((uint32_t)(15) << 27)) /* 0.347790260 */,

  /* 1104 */ ((uint32_t)0x0592456d | ((uint32_t)(15) << 27)) /* 0.348210741 */,
  /* 1105 */ ((uint32_t)0x0593fe77 | ((uint32_t)(15) << 27)) /* 0.348631348 */,
  /* 1106 */ ((uint32_t)0x0595b7a3 | ((uint32_t)(15) << 27)) /* 0.349052083 */,
  /* 1107 */ ((uint32_t)0x059770f1 | ((uint32_t)(15) << 27)) /* 0.349472945 */,
  /* 1108 */ ((uint32_t)0x05992a61 | ((uint32_t)(15) << 27)) /* 0.349893933 */,
  /* 1109 */ ((uint32_t)0x059ae3f3 | ((uint32_t)(15) << 27)) /* 0.350315048 */,
  /* 1110 */ ((uint32_t)0x059c9da8 | ((uint32_t)(15) << 27)) /* 0.350736290 */,
  /* 1111 */ ((uint32_t)0x059e577e | ((uint32_t)(15) << 27)) /* 0.351157658 */,
  /* 1112 */ ((uint32_t)0x05a01176 | ((uint32_t)(15) << 27)) /* 0.351579152 */,
  /* 1113 */ ((uint32_t)0x05a1cb90 | ((uint32_t)(15) << 27)) /* 0.352000773 */,
  /* 1114 */ ((uint32_t)0x05a385cc | ((uint32_t)(15) << 27)) /* 0.352422520 */,
  /* 1115 */ ((uint32_t)0x05a5402a | ((uint32_t)(15) << 27)) /* 0.352844394 */,
  /* 1116 */ ((uint32_t)0x05a6faa9 | ((uint32_t)(15) << 27)) /* 0.353266393 */,
  /* 1117 */ ((uint32_t)0x05a8b54b | ((uint32_t)(15) << 27)) /* 0.353688519 */,
  /* 1118 */ ((uint32_t)0x05aa700e | ((uint32_t)(15) << 27)) /* 0.354110771 */,
  /* 1119 */ ((uint32_t)0x05ac2af3 | ((uint32_t)(15) << 27)) /* 0.354533148 */,

  /* 1120 */ ((uint32_t)0x05ade5fa | ((uint32_t)(15) << 27)) /* 0.354955651 */,
  /* 1121 */ ((uint32_t)0x05afa123 | ((uint32_t)(15) << 27)) /* 0.355378281 */,
  /* 1122 */ ((uint32_t)0x05b15c6d | ((uint32_t)(15) << 27)) /* 0.355801035 */,
  /* 1123 */ ((uint32_t)0x05b317d9 | ((uint32_t)(15) << 27)) /* 0.356223916 */,
  /* 1124 */ ((uint32_t)0x05b4d367 | ((uint32_t)(15) << 27)) /* 0.356646922 */,
  /* 1125 */ ((uint32_t)0x05b68f16 | ((uint32_t)(15) << 27)) /* 0.357070053 */,
  /* 1126 */ ((uint32_t)0x05b84ae7 | ((uint32_t)(15) << 27)) /* 0.357493310 */,
  /* 1127 */ ((uint32_t)0x05ba06da | ((uint32_t)(15) << 27)) /* 0.357916692 */,
  /* 1128 */ ((uint32_t)0x05bbc2ef | ((uint32_t)(15) << 27)) /* 0.358340200 */,
  /* 1129 */ ((uint32_t)0x05bd7f25 | ((uint32_t)(15) << 27)) /* 0.358763832 */,
  /* 1130 */ ((uint32_t)0x05bf3b7c | ((uint32_t)(15) << 27)) /* 0.359187590 */,
  /* 1131 */ ((uint32_t)0x05c0f7f5 | ((uint32_t)(15) << 27)) /* 0.359611472 */,
  /* 1132 */ ((uint32_t)0x05c2b490 | ((uint32_t)(15) << 27)) /* 0.360035480 */,
  /* 1133 */ ((uint32_t)0x05c4714c | ((uint32_t)(15) << 27)) /* 0.360459613 */,
  /* 1134 */ ((uint32_t)0x05c62e2a | ((uint32_t)(15) << 27)) /* 0.360883870 */,
  /* 1135 */ ((uint32_t)0x05c7eb29 | ((uint32_t)(15) << 27)) /* 0.361308252 */,

  /* 1136 */ ((uint32_t)0x05c9a84a | ((uint32_t)(15) << 27)) /* 0.361732758 */,
  /* 1137 */ ((uint32_t)0x05cb658c | ((uint32_t)(15) << 27)) /* 0.362157390 */,
  /* 1138 */ ((uint32_t)0x05cd22ef | ((uint32_t)(15) << 27)) /* 0.362582145 */,
  /* 1139 */ ((uint32_t)0x05cee074 | ((uint32_t)(15) << 27)) /* 0.363007026 */,
  /* 1140 */ ((uint32_t)0x05d09e1b | ((uint32_t)(15) << 27)) /* 0.363432030 */,
  /* 1141 */ ((uint32_t)0x05d25be2 | ((uint32_t)(15) << 27)) /* 0.363857159 */,
  /* 1142 */ ((uint32_t)0x05d419cb | ((uint32_t)(15) << 27)) /* 0.364282412 */,
  /* 1143 */ ((uint32_t)0x05d5d7d5 | ((uint32_t)(15) << 27)) /* 0.364707789 */,
  /* 1144 */ ((uint32_t)0x05d79601 | ((uint32_t)(15) << 27)) /* 0.365133291 */,
  /* 1145 */ ((uint32_t)0x05d9544e | ((uint32_t)(15) << 27)) /* 0.365558916 */,
  /* 1146 */ ((uint32_t)0x05db12bc | ((uint32_t)(15) << 27)) /* 0.365984665 */,
  /* 1147 */ ((uint32_t)0x05dcd14c | ((uint32_t)(15) << 27)) /* 0.366410538 */,
  /* 1148 */ ((uint32_t)0x05de8ffc | ((uint32_t)(15) << 27)) /* 0.366836535 */,
  /* 1149 */ ((uint32_t)0x05e04ece | ((uint32_t)(15) << 27)) /* 0.367262655 */,
  /* 1150 */ ((uint32_t)0x05e20dc1 | ((uint32_t)(15) << 27)) /* 0.367688900 */,
  /* 1151 */ ((uint32_t)0x05e3ccd5 | ((uint32_t)(15) << 27)) /* 0.368115267 */,

  /* 1152 */ ((uint32_t)0x05e58c0b | ((uint32_t)(15) << 27)) /* 0.368541759 */,
  /* 1153 */ ((uint32_t)0x05e74b61 | ((uint32_t)(15) << 27)) /* 0.368968373 */,
  /* 1154 */ ((uint32_t)0x05e90ad9 | ((uint32_t)(15) << 27)) /* 0.369395111 */,
  /* 1155 */ ((uint32_t)0x05eaca72 | ((uint32_t)(15) << 27)) /* 0.369821973 */,
  /* 1156 */ ((uint32_t)0x05ec8a2b | ((uint32_t)(15) << 27)) /* 0.370248957 */,
  /* 1157 */ ((uint32_t)0x05ee4a06 | ((uint32_t)(15) << 27)) /* 0.370676065 */,
  /* 1158 */ ((uint32_t)0x05f00a02 | ((uint32_t)(15) << 27)) /* 0.371103295 */,
  /* 1159 */ ((uint32_t)0x05f1ca1f | ((uint32_t)(15) << 27)) /* 0.371530649 */,
  /* 1160 */ ((uint32_t)0x05f38a5d | ((uint32_t)(15) << 27)) /* 0.371958126 */,
  /* 1161 */ ((uint32_t)0x05f54abc | ((uint32_t)(15) << 27)) /* 0.372385725 */,
  /* 1162 */ ((uint32_t)0x05f70b3c | ((uint32_t)(15) << 27)) /* 0.372813448 */,
  /* 1163 */ ((uint32_t)0x05f8cbdc | ((uint32_t)(15) << 27)) /* 0.373241292 */,
  /* 1164 */ ((uint32_t)0x05fa8c9e | ((uint32_t)(15) << 27)) /* 0.373669260 */,
  /* 1165 */ ((uint32_t)0x05fc4d81 | ((uint32_t)(15) << 27)) /* 0.374097350 */,
  /* 1166 */ ((uint32_t)0x05fe0e84 | ((uint32_t)(15) << 27)) /* 0.374525563 */,
  /* 1167 */ ((uint32_t)0x05ffcfa8 | ((uint32_t)(15) << 27)) /* 0.374953898 */,

  /* 1168 */ ((uint32_t)0x060190ee | ((uint32_t)(15) << 27)) /* 0.375382356 */,
  /* 1169 */ ((uint32_t)0x06035254 | ((uint32_t)(15) << 27)) /* 0.375810936 */,
  /* 1170 */ ((uint32_t)0x060513da | ((uint32_t)(15) << 27)) /* 0.376239638 */,
  /* 1171 */ ((uint32_t)0x0606d582 | ((uint32_t)(15) << 27)) /* 0.376668462 */,
  /* 1172 */ ((uint32_t)0x0608974a | ((uint32_t)(15) << 27)) /* 0.377097408 */,
  /* 1173 */ ((uint32_t)0x060a5934 | ((uint32_t)(15) << 27)) /* 0.377526476 */,
  /* 1174 */ ((uint32_t)0x060c1b3d | ((uint32_t)(15) << 27)) /* 0.377955667 */,
  /* 1175 */ ((uint32_t)0x060ddd68 | ((uint32_t)(15) << 27)) /* 0.378384979 */,
  /* 1176 */ ((uint32_t)0x060f9fb3 | ((uint32_t)(15) << 27)) /* 0.378814413 */,
  /* 1177 */ ((uint32_t)0x0611621f | ((uint32_t)(15) << 27)) /* 0.379243968 */,
  /* 1178 */ ((uint32_t)0x061324ac | ((uint32_t)(15) << 27)) /* 0.379673646 */,
  /* 1179 */ ((uint32_t)0x0614e759 | ((uint32_t)(15) << 27)) /* 0.380103444 */,
  /* 1180 */ ((uint32_t)0x0616aa27 | ((uint32_t)(15) << 27)) /* 0.380533365 */,
  /* 1181 */ ((uint32_t)0x06186d16 | ((uint32_t)(15) << 27)) /* 0.380963407 */,
  /* 1182 */ ((uint32_t)0x061a3025 | ((uint32_t)(15) << 27)) /* 0.381393570 */,
  /* 1183 */ ((uint32_t)0x061bf354 | ((uint32_t)(15) << 27)) /* 0.381823855 */,

  /* 1184 */ ((uint32_t)0x061db6a5 | ((uint32_t)(15) << 27)) /* 0.382254261 */,
  /* 1185 */ ((uint32_t)0x061f7a15 | ((uint32_t)(15) << 27)) /* 0.382684788 */,
  /* 1186 */ ((uint32_t)0x06213da7 | ((uint32_t)(15) << 27)) /* 0.383115436 */,
  /* 1187 */ ((uint32_t)0x06230158 | ((uint32_t)(15) << 27)) /* 0.383546205 */,
  /* 1188 */ ((uint32_t)0x0624c52a | ((uint32_t)(15) << 27)) /* 0.383977096 */,
  /* 1189 */ ((uint32_t)0x0626891d | ((uint32_t)(15) << 27)) /* 0.384408107 */,
  /* 1190 */ ((uint32_t)0x06284d30 | ((uint32_t)(15) << 27)) /* 0.384839239 */,
  /* 1191 */ ((uint32_t)0x062a1164 | ((uint32_t)(15) << 27)) /* 0.385270492 */,
  /* 1192 */ ((uint32_t)0x062bd5b8 | ((uint32_t)(15) << 27)) /* 0.385701865 */,
  /* 1193 */ ((uint32_t)0x062d9a2c | ((uint32_t)(15) << 27)) /* 0.386133359 */,
  /* 1194 */ ((uint32_t)0x062f5ec1 | ((uint32_t)(15) << 27)) /* 0.386564974 */,
  /* 1195 */ ((uint32_t)0x06312376 | ((uint32_t)(15) << 27)) /* 0.386996709 */,
  /* 1196 */ ((uint32_t)0x0632e84b | ((uint32_t)(15) << 27)) /* 0.387428565 */,
  /* 1197 */ ((uint32_t)0x0634ad41 | ((uint32_t)(15) << 27)) /* 0.387860541 */,
  /* 1198 */ ((uint32_t)0x06367257 | ((uint32_t)(15) << 27)) /* 0.388292637 */,
  /* 1199 */ ((uint32_t)0x0638378d | ((uint32_t)(15) << 27)) /* 0.388724854 */,

  /* 1200 */ ((uint32_t)0x0639fce4 | ((uint32_t)(15) << 27)) /* 0.389157191 */,
  /* 1201 */ ((uint32_t)0x063bc25b | ((uint32_t)(15) << 27)) /* 0.389589648 */,
  /* 1202 */ ((uint32_t)0x063d87f2 | ((uint32_t)(15) << 27)) /* 0.390022225 */,
  /* 1203 */ ((uint32_t)0x063f4da9 | ((uint32_t)(15) << 27)) /* 0.390454922 */,
  /* 1204 */ ((uint32_t)0x06411380 | ((uint32_t)(15) << 27)) /* 0.390887739 */,
  /* 1205 */ ((uint32_t)0x0642d978 | ((uint32_t)(15) << 27)) /* 0.391320675 */,
  /* 1206 */ ((uint32_t)0x06449f8f | ((uint32_t)(15) << 27)) /* 0.391753732 */,
  /* 1207 */ ((uint32_t)0x064665c7 | ((uint32_t)(15) << 27)) /* 0.392186908 */,
  /* 1208 */ ((uint32_t)0x06482c1f | ((uint32_t)(15) << 27)) /* 0.392620204 */,
  /* 1209 */ ((uint32_t)0x0649f297 | ((uint32_t)(15) << 27)) /* 0.393053619 */,
  /* 1210 */ ((uint32_t)0x064bb92f | ((uint32_t)(15) << 27)) /* 0.393487154 */,
  /* 1211 */ ((uint32_t)0x064d7fe8 | ((uint32_t)(15) << 27)) /* 0.393920808 */,
  /* 1212 */ ((uint32_t)0x064f46c0 | ((uint32_t)(15) << 27)) /* 0.394354582 */,
  /* 1213 */ ((uint32_t)0x06510db8 | ((uint32_t)(15) << 27)) /* 0.394788475 */,
  /* 1214 */ ((uint32_t)0x0652d4d0 | ((uint32_t)(15) << 27)) /* 0.395222488 */,
  /* 1215 */ ((uint32_t)0x06549c09 | ((uint32_t)(15) << 27)) /* 0.395656619 */,

  /* 1216 */ ((uint32_t)0x06566361 | ((uint32_t)(15) << 27)) /* 0.396090870 */,
  /* 1217 */ ((uint32_t)0x06582ad9 | ((uint32_t)(15) << 27)) /* 0.396525239 */,
  /* 1218 */ ((uint32_t)0x0659f271 | ((uint32_t)(15) << 27)) /* 0.396959728 */,
  /* 1219 */ ((uint32_t)0x065bba29 | ((uint32_t)(15) << 27)) /* 0.397394336 */,
  /* 1220 */ ((uint32_t)0x065d8201 | ((uint32_t)(15) << 27)) /* 0.397829062 */,
  /* 1221 */ ((uint32_t)0x065f49f9 | ((uint32_t)(15) << 27)) /* 0.398263907 */,
  /* 1222 */ ((uint32_t)0x06611211 | ((uint32_t)(15) << 27)) /* 0.398698871 */,
  /* 1223 */ ((uint32_t)0x0662da49 | ((uint32_t)(15) << 27)) /* 0.399133954 */,
  /* 1224 */ ((uint32_t)0x0664a2a0 | ((uint32_t)(15) << 27)) /* 0.399569155 */,
  /* 1225 */ ((uint32_t)0x06666b17 | ((uint32_t)(15) << 27)) /* 0.400004475 */,
  /* 1226 */ ((uint32_t)0x066833ae | ((uint32_t)(15) << 27)) /* 0.400439913 */,
  /* 1227 */ ((uint32_t)0x0669fc65 | ((uint32_t)(15) << 27)) /* 0.400875470 */,
  /* 1228 */ ((uint32_t)0x066bc53c | ((uint32_t)(15) << 27)) /* 0.401311145 */,
  /* 1229 */ ((uint32_t)0x066d8e32 | ((uint32_t)(15) << 27)) /* 0.401746938 */,
  /* 1230 */ ((uint32_t)0x066f5748 | ((uint32_t)(15) << 27)) /* 0.402182850 */,
  /* 1231 */ ((uint32_t)0x0671207e | ((uint32_t)(15) << 27)) /* 0.402618879 */,

  /* 1232 */ ((uint32_t)0x0672e9d4 | ((uint32_t)(15) << 27)) /* 0.403055027 */,
  /* 1233 */ ((uint32_t)0x0674b349 | ((uint32_t)(15) << 27)) /* 0.403491293 */,
  /* 1234 */ ((uint32_t)0x06767cde | ((uint32_t)(15) << 27)) /* 0.403927676 */,
  /* 1235 */ ((uint32_t)0x06784692 | ((uint32_t)(15) << 27)) /* 0.404364178 */,
  /* 1236 */ ((uint32_t)0x067a1066 | ((uint32_t)(15) << 27)) /* 0.404800797 */,
  /* 1237 */ ((uint32_t)0x067bda5a | ((uint32_t)(15) << 27)) /* 0.405237535 */,
  /* 1238 */ ((uint32_t)0x067da46d | ((uint32_t)(15) << 27)) /* 0.405674390 */,
  /* 1239 */ ((uint32_t)0x067f6ea0 | ((uint32_t)(15) << 27)) /* 0.406111362 */,
  /* 1240 */ ((uint32_t)0x068138f3 | ((uint32_t)(15) << 27)) /* 0.406548452 */,
  /* 1241 */ ((uint32_t)0x06830365 | ((uint32_t)(15) << 27)) /* 0.406985660 */,
  /* 1242 */ ((uint32_t)0x0684cdf6 | ((uint32_t)(15) << 27)) /* 0.407422985 */,
  /* 1243 */ ((uint32_t)0x068698a8 | ((uint32_t)(15) << 27)) /* 0.407860427 */,
  /* 1244 */ ((uint32_t)0x06886378 | ((uint32_t)(15) << 27)) /* 0.408297987 */,
  /* 1245 */ ((uint32_t)0x068a2e68 | ((uint32_t)(15) << 27)) /* 0.408735664 */,
  /* 1246 */ ((uint32_t)0x068bf978 | ((uint32_t)(15) << 27)) /* 0.409173458 */,
  /* 1247 */ ((uint32_t)0x068dc4a7 | ((uint32_t)(15) << 27)) /* 0.409611370 */,

  /* 1248 */ ((uint32_t)0x068f8ff5 | ((uint32_t)(15) << 27)) /* 0.410049398 */,
  /* 1249 */ ((uint32_t)0x06915b63 | ((uint32_t)(15) << 27)) /* 0.410487544 */,
  /* 1250 */ ((uint32_t)0x069326f0 | ((uint32_t)(15) << 27)) /* 0.410925806 */,
  /* 1251 */ ((uint32_t)0x0694f29c | ((uint32_t)(15) << 27)) /* 0.411364185 */,
  /* 1252 */ ((uint32_t)0x0696be68 | ((uint32_t)(15) << 27)) /* 0.411802681 */,
  /* 1253 */ ((uint32_t)0x06988a54 | ((uint32_t)(15) << 27)) /* 0.412241294 */,
  /* 1254 */ ((uint32_t)0x069a565e | ((uint32_t)(15) << 27)) /* 0.412680024 */,
  /* 1255 */ ((uint32_t)0x069c2288 | ((uint32_t)(15) << 27)) /* 0.413118870 */,
  /* 1256 */ ((uint32_t)0x069deed1 | ((uint32_t)(15) << 27)) /* 0.413557833 */,
  /* 1257 */ ((uint32_t)0x069fbb3a | ((uint32_t)(15) << 27)) /* 0.413996912 */,
  /* 1258 */ ((uint32_t)0x06a187c1 | ((uint32_t)(15) << 27)) /* 0.414436108 */,
  /* 1259 */ ((uint32_t)0x06a35468 | ((uint32_t)(15) << 27)) /* 0.414875420 */,
  /* 1260 */ ((uint32_t)0x06a5212f | ((uint32_t)(15) << 27)) /* 0.415314849 */,
  /* 1261 */ ((uint32_t)0x06a6ee14 | ((uint32_t)(15) << 27)) /* 0.415754393 */,
  /* 1262 */ ((uint32_t)0x06a8bb18 | ((uint32_t)(15) << 27)) /* 0.416194054 */,
  /* 1263 */ ((uint32_t)0x06aa883c | ((uint32_t)(15) << 27)) /* 0.416633831 */,

  /* 1264 */ ((uint32_t)0x06ac557f | ((uint32_t)(15) << 27)) /* 0.417073724 */,
  /* 1265 */ ((uint32_t)0x06ae22e1 | ((uint32_t)(15) << 27)) /* 0.417513734 */,
  /* 1266 */ ((uint32_t)0x06aff062 | ((uint32_t)(15) << 27)) /* 0.417953859 */,
  /* 1267 */ ((uint32_t)0x06b1be03 | ((uint32_t)(15) << 27)) /* 0.418394100 */,
  /* 1268 */ ((uint32_t)0x06b38bc2 | ((uint32_t)(15) << 27)) /* 0.418834457 */,
  /* 1269 */ ((uint32_t)0x06b559a1 | ((uint32_t)(15) << 27)) /* 0.419274929 */,
  /* 1270 */ ((uint32_t)0x06b7279e | ((uint32_t)(15) << 27)) /* 0.419715518 */,
  /* 1271 */ ((uint32_t)0x06b8f5bb | ((uint32_t)(15) << 27)) /* 0.420156222 */,
  /* 1272 */ ((uint32_t)0x06bac3f6 | ((uint32_t)(15) << 27)) /* 0.420597041 */,
  /* 1273 */ ((uint32_t)0x06bc9251 | ((uint32_t)(15) << 27)) /* 0.421037977 */,
  /* 1274 */ ((uint32_t)0x06be60cb | ((uint32_t)(15) << 27)) /* 0.421479027 */,
  /* 1275 */ ((uint32_t)0x06c02f63 | ((uint32_t)(15) << 27)) /* 0.421920193 */,
  /* 1276 */ ((uint32_t)0x06c1fe1b | ((uint32_t)(15) << 27)) /* 0.422361475 */,
  /* 1277 */ ((uint32_t)0x06c3ccf1 | ((uint32_t)(15) << 27)) /* 0.422802871 */,
  /* 1278 */ ((uint32_t)0x06c59be7 | ((uint32_t)(15) << 27)) /* 0.423244383 */,
  /* 1279 */ ((uint32_t)0x06c76afb | ((uint32_t)(15) << 27)) /* 0.423686010 */,

  /* 1280 */ ((uint32_t)0x06c93a2e | ((uint32_t)(15) << 27)) /* 0.424127753 */,
  /* 1281 */ ((uint32_t)0x06cb0981 | ((uint32_t)(15) << 27)) /* 0.424569610 */,
  /* 1282 */ ((uint32_t)0x06ccd8f2 | ((uint32_t)(15) << 27)) /* 0.425011582 */,
  /* 1283 */ ((uint32_t)0x06cea881 | ((uint32_t)(15) << 27)) /* 0.425453669 */,
  /* 1284 */ ((uint32_t)0x06d07830 | ((uint32_t)(15) << 27)) /* 0.425895871 */,
  /* 1285 */ ((uint32_t)0x06d247fe | ((uint32_t)(15) << 27)) /* 0.426338188 */,
  /* 1286 */ ((uint32_t)0x06d417ea | ((uint32_t)(15) << 27)) /* 0.426780620 */,
  /* 1287 */ ((uint32_t)0x06d5e7f5 | ((uint32_t)(15) << 27)) /* 0.427223166 */,
  /* 1288 */ ((uint32_t)0x06d7b81f | ((uint32_t)(15) << 27)) /* 0.427665827 */,
  /* 1289 */ ((uint32_t)0x06d98868 | ((uint32_t)(15) << 27)) /* 0.428108603 */,
  /* 1290 */ ((uint32_t)0x06db58cf | ((uint32_t)(15) << 27)) /* 0.428551493 */,
  /* 1291 */ ((uint32_t)0x06dd2955 | ((uint32_t)(15) << 27)) /* 0.428994497 */,
  /* 1292 */ ((uint32_t)0x06def9fa | ((uint32_t)(15) << 27)) /* 0.429437616 */,
  /* 1293 */ ((uint32_t)0x06e0cabe | ((uint32_t)(15) << 27)) /* 0.429880849 */,
  /* 1294 */ ((uint32_t)0x06e29ba0 | ((uint32_t)(15) << 27)) /* 0.430324197 */,
  /* 1295 */ ((uint32_t)0x06e46ca1 | ((uint32_t)(15) << 27)) /* 0.430767659 */,

  /* 1296 */ ((uint32_t)0x06e63dc0 | ((uint32_t)(15) << 27)) /* 0.431211234 */,
  /* 1297 */ ((uint32_t)0x06e80efe | ((uint32_t)(15) << 27)) /* 0.431654924 */,
  /* 1298 */ ((uint32_t)0x06e9e05b | ((uint32_t)(15) << 27)) /* 0.432098728 */,
  /* 1299 */ ((uint32_t)0x06ebb1d6 | ((uint32_t)(15) << 27)) /* 0.432542647 */,
  /* 1300 */ ((uint32_t)0x06ed8370 | ((uint32_t)(15) << 27)) /* 0.432986678 */,
  /* 1301 */ ((uint32_t)0x06ef5529 | ((uint32_t)(15) << 27)) /* 0.433430824 */,
  /* 1302 */ ((uint32_t)0x06f12700 | ((uint32_t)(15) << 27)) /* 0.433875084 */,
  /* 1303 */ ((uint32_t)0x06f2f8f5 | ((uint32_t)(15) << 27)) /* 0.434319457 */,
  /* 1304 */ ((uint32_t)0x06f4cb09 | ((uint32_t)(15) << 27)) /* 0.434763944 */,
  /* 1305 */ ((uint32_t)0x06f69d3c | ((uint32_t)(15) << 27)) /* 0.435208545 */,
  /* 1306 */ ((uint32_t)0x06f86f8d | ((uint32_t)(15) << 27)) /* 0.435653259 */,
  /* 1307 */ ((uint32_t)0x06fa41fd | ((uint32_t)(15) << 27)) /* 0.436098087 */,
  /* 1308 */ ((uint32_t)0x06fc148b | ((uint32_t)(15) << 27)) /* 0.436543029 */,
  /* 1309 */ ((uint32_t)0x06fde737 | ((uint32_t)(15) << 27)) /* 0.436988083 */,
  /* 1310 */ ((uint32_t)0x06ffba02 | ((uint32_t)(15) << 27)) /* 0.437433251 */,
  /* 1311 */ ((uint32_t)0x07018ceb | ((uint32_t)(15) << 27)) /* 0.437878533 */,

  /* 1312 */ ((uint32_t)0x07035ff3 | ((uint32_t)(15) << 27)) /* 0.438323927 */,
  /* 1313 */ ((uint32_t)0x07053319 | ((uint32_t)(15) << 27)) /* 0.438769435 */,
  /* 1314 */ ((uint32_t)0x0707065d | ((uint32_t)(15) << 27)) /* 0.439215056 */,
  /* 1315 */ ((uint32_t)0x0708d9c0 | ((uint32_t)(15) << 27)) /* 0.439660790 */,
  /* 1316 */ ((uint32_t)0x070aad41 | ((uint32_t)(15) << 27)) /* 0.440106636 */,
  /* 1317 */ ((uint32_t)0x070c80e1 | ((uint32_t)(15) << 27)) /* 0.440552596 */,
  /* 1318 */ ((uint32_t)0x070e549f | ((uint32_t)(15) << 27)) /* 0.440998669 */,
  /* 1319 */ ((uint32_t)0x0710287b | ((uint32_t)(15) << 27)) /* 0.441444855 */,
  /* 1320 */ ((uint32_t)0x0711fc75 | ((uint32_t)(15) << 27)) /* 0.441891153 */,
  /* 1321 */ ((uint32_t)0x0713d08d | ((uint32_t)(15) << 27)) /* 0.442337564 */,
  /* 1322 */ ((uint32_t)0x0715a4c4 | ((uint32_t)(15) << 27)) /* 0.442784088 */,
  /* 1323 */ ((uint32_t)0x07177919 | ((uint32_t)(15) << 27)) /* 0.443230724 */,
  /* 1324 */ ((uint32_t)0x07194d8c | ((uint32_t)(15) << 27)) /* 0.443677473 */,
  /* 1325 */ ((uint32_t)0x071b221e | ((uint32_t)(15) << 27)) /* 0.444124334 */,
  /* 1326 */ ((uint32_t)0x071cf6ce | ((uint32_t)(15) << 27)) /* 0.444571308 */,
  /* 1327 */ ((uint32_t)0x071ecb9b | ((uint32_t)(15) << 27)) /* 0.445018394 */,

  /* 1328 */ ((uint32_t)0x0720a087 | ((uint32_t)(15) << 27)) /* 0.445465593 */,
  /* 1329 */ ((uint32_t)0x07227591 | ((uint32_t)(15) << 27)) /* 0.445912903 */,
  /* 1330 */ ((uint32_t)0x07244ab9 | ((uint32_t)(15) << 27)) /* 0.446360326 */,
  /* 1331 */ ((uint32_t)0x07262000 | ((uint32_t)(15) << 27)) /* 0.446807861 */,
  /* 1332 */ ((uint32_t)0x0727f564 | ((uint32_t)(15) << 27)) /* 0.447255509 */,
  /* 1333 */ ((uint32_t)0x0729cae7 | ((uint32_t)(15) << 27)) /* 0.447703268 */,
  /* 1334 */ ((uint32_t)0x072ba087 | ((uint32_t)(15) << 27)) /* 0.448151139 */,
  /* 1335 */ ((uint32_t)0x072d7646 | ((uint32_t)(15) << 27)) /* 0.448599122 */,
  /* 1336 */ ((uint32_t)0x072f4c22 | ((uint32_t)(15) << 27)) /* 0.449047217 */,
  /* 1337 */ ((uint32_t)0x0731221d | ((uint32_t)(15) << 27)) /* 0.449495424 */,
  /* 1338 */ ((uint32_t)0x0732f835 | ((uint32_t)(15) << 27)) /* 0.449943742 */,
  /* 1339 */ ((uint32_t)0x0734ce6c | ((uint32_t)(15) << 27)) /* 0.450392173 */,
  /* 1340 */ ((uint32_t)0x0736a4c1 | ((uint32_t)(15) << 27)) /* 0.450840715 */,
  /* 1341 */ ((uint32_t)0x07387b33 | ((uint32_t)(15) << 27)) /* 0.451289368 */,
  /* 1342 */ ((uint32_t)0x073a51c4 | ((uint32_t)(15) << 27)) /* 0.451738133 */,
  /* 1343 */ ((uint32_t)0x073c2872 | ((uint32_t)(15) << 27)) /* 0.452187010 */,

  /* 1344 */ ((uint32_t)0x073dff3e | ((uint32_t)(15) << 27)) /* 0.452635998 */,
  /* 1345 */ ((uint32_t)0x073fd628 | ((uint32_t)(15) << 27)) /* 0.453085097 */,
  /* 1346 */ ((uint32_t)0x0741ad30 | ((uint32_t)(15) << 27)) /* 0.453534308 */,
  /* 1347 */ ((uint32_t)0x07438456 | ((uint32_t)(15) << 27)) /* 0.453983630 */,
  /* 1348 */ ((uint32_t)0x07455b9a | ((uint32_t)(15) << 27)) /* 0.454433063 */,
  /* 1349 */ ((uint32_t)0x074732fc | ((uint32_t)(15) << 27)) /* 0.454882607 */,
  /* 1350 */ ((uint32_t)0x07490a7b | ((uint32_t)(15) << 27)) /* 0.455332262 */,
  /* 1351 */ ((uint32_t)0x074ae218 | ((uint32_t)(15) << 27)) /* 0.455782029 */,
  /* 1352 */ ((uint32_t)0x074cb9d3 | ((uint32_t)(15) << 27)) /* 0.456231906 */,
  /* 1353 */ ((uint32_t)0x074e91ac | ((uint32_t)(15) << 27)) /* 0.456681894 */,
  /* 1354 */ ((uint32_t)0x075069a3 | ((uint32_t)(15) << 27)) /* 0.457131993 */,
  /* 1355 */ ((uint32_t)0x075241b7 | ((uint32_t)(15) << 27)) /* 0.457582203 */,
  /* 1356 */ ((uint32_t)0x075419e9 | ((uint32_t)(15) << 27)) /* 0.458032524 */,
  /* 1357 */ ((uint32_t)0x0755f239 | ((uint32_t)(15) << 27)) /* 0.458482956 */,
  /* 1358 */ ((uint32_t)0x0757caa7 | ((uint32_t)(15) << 27)) /* 0.458933498 */,
  /* 1359 */ ((uint32_t)0x0759a332 | ((uint32_t)(15) << 27)) /* 0.459384151 */,

  /* 1360 */ ((uint32_t)0x075b7bdb | ((uint32_t)(15) << 27)) /* 0.459834914 */,
  /* 1361 */ ((uint32_t)0x075d54a1 | ((uint32_t)(15) << 27)) /* 0.460285788 */,
  /* 1362 */ ((uint32_t)0x075f2d85 | ((uint32_t)(15) << 27)) /* 0.460736772 */,
  /* 1363 */ ((uint32_t)0x07610687 | ((uint32_t)(15) << 27)) /* 0.461187867 */,
  /* 1364 */ ((uint32_t)0x0762dfa6 | ((uint32_t)(15) << 27)) /* 0.461639071 */,
  /* 1365 */ ((uint32_t)0x0764b8e3 | ((uint32_t)(15) << 27)) /* 0.462090387 */,
  /* 1366 */ ((uint32_t)0x0766923e | ((uint32_t)(15) << 27)) /* 0.462541812 */,
  /* 1367 */ ((uint32_t)0x07686bb6 | ((uint32_t)(15) << 27)) /* 0.462993348 */,
  /* 1368 */ ((uint32_t)0x076a454c | ((uint32_t)(15) << 27)) /* 0.463444993 */,
  /* 1369 */ ((uint32_t)0x076c1eff | ((uint32_t)(15) << 27)) /* 0.463896749 */,
  /* 1370 */ ((uint32_t)0x076df8d0 | ((uint32_t)(15) << 27)) /* 0.464348615 */,
  /* 1371 */ ((uint32_t)0x076fd2be | ((uint32_t)(15) << 27)) /* 0.464800591 */,
  /* 1372 */ ((uint32_t)0x0771acca | ((uint32_t)(15) << 27)) /* 0.465252676 */,
  /* 1373 */ ((uint32_t)0x077386f3 | ((uint32_t)(15) << 27)) /* 0.465704872 */,
  /* 1374 */ ((uint32_t)0x0775613a | ((uint32_t)(15) << 27)) /* 0.466157177 */,
  /* 1375 */ ((uint32_t)0x07773b9e | ((uint32_t)(15) << 27)) /* 0.466609592 */,

  /* 1376 */ ((uint32_t)0x07791620 | ((uint32_t)(15) << 27)) /* 0.467062117 */,
  /* 1377 */ ((uint32_t)0x077af0bf | ((uint32_t)(15) << 27)) /* 0.467514751 */,
  /* 1378 */ ((uint32_t)0x077ccb7c | ((uint32_t)(15) << 27)) /* 0.467967495 */,
  /* 1379 */ ((uint32_t)0x077ea656 | ((uint32_t)(15) << 27)) /* 0.468420349 */,
  /* 1380 */ ((uint32_t)0x0780814d | ((uint32_t)(15) << 27)) /* 0.468873312 */,
  /* 1381 */ ((uint32_t)0x07825c62 | ((uint32_t)(15) << 27)) /* 0.469326384 */,
  /* 1382 */ ((uint32_t)0x07843794 | ((uint32_t)(15) << 27)) /* 0.469779566 */,
  /* 1383 */ ((uint32_t)0x078612e3 | ((uint32_t)(15) << 27)) /* 0.470232857 */,
  /* 1384 */ ((uint32_t)0x0787ee50 | ((uint32_t)(15) << 27)) /* 0.470686258 */,
  /* 1385 */ ((uint32_t)0x0789c9da | ((uint32_t)(15) << 27)) /* 0.471139767 */,
  /* 1386 */ ((uint32_t)0x078ba581 | ((uint32_t)(15) << 27)) /* 0.471593386 */,
  /* 1387 */ ((uint32_t)0x078d8146 | ((uint32_t)(15) << 27)) /* 0.472047114 */,
  /* 1388 */ ((uint32_t)0x078f5d28 | ((uint32_t)(15) << 27)) /* 0.472500951 */,
  /* 1389 */ ((uint32_t)0x07913927 | ((uint32_t)(15) << 27)) /* 0.472954896 */,
  /* 1390 */ ((uint32_t)0x07931543 | ((uint32_t)(15) << 27)) /* 0.473408951 */,
  /* 1391 */ ((uint32_t)0x0794f17d | ((uint32_t)(15) << 27)) /* 0.473863115 */,

  /* 1392 */ ((uint32_t)0x0796cdd4 | ((uint32_t)(15) << 27)) /* 0.474317388 */,
  /* 1393 */ ((uint32_t)0x0798aa48 | ((uint32_t)(15) << 27)) /* 0.474771769 */,
  /* 1394 */ ((uint32_t)0x079a86d9 | ((uint32_t)(15) << 27)) /* 0.475226259 */,
  /* 1395 */ ((uint32_t)0x079c6388 | ((uint32_t)(15) << 27)) /* 0.475680858 */,
  /* 1396 */ ((uint32_t)0x079e4053 | ((uint32_t)(15) << 27)) /* 0.476135565 */,
  /* 1397 */ ((uint32_t)0x07a01d3c | ((uint32_t)(15) << 27)) /* 0.476590381 */,
  /* 1398 */ ((uint32_t)0x07a1fa42 | ((uint32_t)(15) << 27)) /* 0.477045306 */,
  /* 1399 */ ((uint32_t)0x07a3d765 | ((uint32_t)(15) << 27)) /* 0.477500339 */,
  /* 1400 */ ((uint32_t)0x07a5b4a5 | ((uint32_t)(15) << 27)) /* 0.477955481 */,
  /* 1401 */ ((uint32_t)0x07a79202 | ((uint32_t)(15) << 27)) /* 0.478410731 */,
  /* 1402 */ ((uint32_t)0x07a96f7d | ((uint32_t)(15) << 27)) /* 0.478866089 */,
  /* 1403 */ ((uint32_t)0x07ab4d14 | ((uint32_t)(15) << 27)) /* 0.479321555 */,
  /* 1404 */ ((uint32_t)0x07ad2ac8 | ((uint32_t)(15) << 27)) /* 0.479777130 */,
  /* 1405 */ ((uint32_t)0x07af089a | ((uint32_t)(15) << 27)) /* 0.480232813 */,
  /* 1406 */ ((uint32_t)0x07b0e688 | ((uint32_t)(15) << 27)) /* 0.480688604 */,
  /* 1407 */ ((uint32_t)0x07b2c494 | ((uint32_t)(15) << 27)) /* 0.481144503 */,

  /* 1408 */ ((uint32_t)0x07b4a2bc | ((uint32_t)(15) << 27)) /* 0.481600510 */,
  /* 1409 */ ((uint32_t)0x07b68102 | ((uint32_t)(15) << 27)) /* 0.482056625 */,
  /* 1410 */ ((uint32_t)0x07b85f64 | ((uint32_t)(15) << 27)) /* 0.482512848 */,
  /* 1411 */ ((uint32_t)0x07ba3de4 | ((uint32_t)(15) << 27)) /* 0.482969179 */,
  /* 1412 */ ((uint32_t)0x07bc1c80 | ((uint32_t)(15) << 27)) /* 0.483425618 */,
  /* 1413 */ ((uint32_t)0x07bdfb39 | ((uint32_t)(15) << 27)) /* 0.483882164 */,
  /* 1414 */ ((uint32_t)0x07bfda0f | ((uint32_t)(15) << 27)) /* 0.484338818 */,
  /* 1415 */ ((uint32_t)0x07c1b902 | ((uint32_t)(15) << 27)) /* 0.484795580 */,
  /* 1416 */ ((uint32_t)0x07c39812 | ((uint32_t)(15) << 27)) /* 0.485252449 */,
  /* 1417 */ ((uint32_t)0x07c5773f | ((uint32_t)(15) << 27)) /* 0.485709426 */,
  /* 1418 */ ((uint32_t)0x07c75689 | ((uint32_t)(15) << 27)) /* 0.486166511 */,
  /* 1419 */ ((uint32_t)0x07c935ef | ((uint32_t)(15) << 27)) /* 0.486623703 */,
  /* 1420 */ ((uint32_t)0x07cb1573 | ((uint32_t)(15) << 27)) /* 0.487081002 */,
  /* 1421 */ ((uint32_t)0x07ccf513 | ((uint32_t)(15) << 27)) /* 0.487538409 */,
  /* 1422 */ ((uint32_t)0x07ced4d0 | ((uint32_t)(15) << 27)) /* 0.487995923 */,
  /* 1423 */ ((uint32_t)0x07d0b4aa | ((uint32_t)(15) << 27)) /* 0.488453544 */,

  /* 1424 */ ((uint32_t)0x07d294a0 | ((uint32_t)(15) << 27)) /* 0.488911273 */,
  /* 1425 */ ((uint32_t)0x07d474b3 | ((uint32_t)(15) << 27)) /* 0.489369108 */,
  /* 1426 */ ((uint32_t)0x07d654e4 | ((uint32_t)(15) << 27)) /* 0.489827051 */,
  /* 1427 */ ((uint32_t)0x07d83530 | ((uint32_t)(15) << 27)) /* 0.490285101 */,
  /* 1428 */ ((uint32_t)0x07da159a | ((uint32_t)(15) << 27)) /* 0.490743258 */,
  /* 1429 */ ((uint32_t)0x07dbf620 | ((uint32_t)(15) << 27)) /* 0.491201522 */,
  /* 1430 */ ((uint32_t)0x07ddd6c3 | ((uint32_t)(15) << 27)) /* 0.491659892 */,
  /* 1431 */ ((uint32_t)0x07dfb783 | ((uint32_t)(15) << 27)) /* 0.492118370 */,
  /* 1432 */ ((uint32_t)0x07e1985f | ((uint32_t)(15) << 27)) /* 0.492576954 */,
  /* 1433 */ ((uint32_t)0x07e37958 | ((uint32_t)(15) << 27)) /* 0.493035645 */,
  /* 1434 */ ((uint32_t)0x07e55a6e | ((uint32_t)(15) << 27)) /* 0.493494443 */,
  /* 1435 */ ((uint32_t)0x07e73ba0 | ((uint32_t)(15) << 27)) /* 0.493953348 */,
  /* 1436 */ ((uint32_t)0x07e91cef | ((uint32_t)(15) << 27)) /* 0.494412359 */,
  /* 1437 */ ((uint32_t)0x07eafe5a | ((uint32_t)(15) << 27)) /* 0.494871476 */,
  /* 1438 */ ((uint32_t)0x07ecdfe2 | ((uint32_t)(15) << 27)) /* 0.495330701 */,
  /* 1439 */ ((uint32_t)0x07eec187 | ((uint32_t)(15) << 27)) /* 0.495790031 */,

  /* 1440 */ ((uint32_t)0x07f0a348 | ((uint32_t)(15) << 27)) /* 0.496249468 */,
  /* 1441 */ ((uint32_t)0x07f28526 | ((uint32_t)(15) << 27)) /* 0.496709012 */,
  /* 1442 */ ((uint32_t)0x07f46720 | ((uint32_t)(15) << 27)) /* 0.497168662 */,
  /* 1443 */ ((uint32_t)0x07f64937 | ((uint32_t)(15) << 27)) /* 0.497628418 */,
  /* 1444 */ ((uint32_t)0x07f82b6a | ((uint32_t)(15) << 27)) /* 0.498088280 */,
  /* 1445 */ ((uint32_t)0x07fa0dba | ((uint32_t)(15) << 27)) /* 0.498548248 */,
  /* 1446 */ ((uint32_t)0x07fbf026 | ((uint32_t)(15) << 27)) /* 0.499008323 */,
  /* 1447 */ ((uint32_t)0x07fdd2af | ((uint32_t)(15) << 27)) /* 0.499468503 */,
  /* 1448 */ ((uint32_t)0x07ffb554 | ((uint32_t)(15) << 27)) /* 0.499928790 */,
  /* 1449 */ ((uint32_t)0x0400cc0b | ((uint32_t)(16) << 27)) /* 0.250194591 */,
  /* 1450 */ ((uint32_t)0x0401bd7a | ((uint32_t)(16) << 27)) /* 0.250424840 */,
  /* 1451 */ ((uint32_t)0x0402aef7 | ((uint32_t)(16) << 27)) /* 0.250655143 */,
  /* 1452 */ ((uint32_t)0x0403a083 | ((uint32_t)(16) << 27)) /* 0.250885498 */,
  /* 1453 */ ((uint32_t)0x0404921c | ((uint32_t)(16) << 27)) /* 0.251115906 */,
  /* 1454 */ ((uint32_t)0x040583c4 | ((uint32_t)(16) << 27)) /* 0.251346367 */,
  /* 1455 */ ((uint32_t)0x0406757a | ((uint32_t)(16) << 27)) /* 0.251576880 */,

  /* 1456 */ ((uint32_t)0x0407673f | ((uint32_t)(16) << 27)) /* 0.251807447 */,
  /* 1457 */ ((uint32_t)0x04085911 | ((uint32_t)(16) << 27)) /* 0.252038066 */,
  /* 1458 */ ((uint32_t)0x04094af1 | ((uint32_t)(16) << 27)) /* 0.252268738 */,
  /* 1459 */ ((uint32_t)0x040a3ce0 | ((uint32_t)(16) << 27)) /* 0.252499463 */,
  /* 1460 */ ((uint32_t)0x040b2edd | ((uint32_t)(16) << 27)) /* 0.252730240 */,
  /* 1461 */ ((uint32_t)0x040c20e8 | ((uint32_t)(16) << 27)) /* 0.252961071 */,
  /* 1462 */ ((uint32_t)0x040d1301 | ((uint32_t)(16) << 27)) /* 0.253191953 */,
  /* 1463 */ ((uint32_t)0x040e0529 | ((uint32_t)(16) << 27)) /* 0.253422889 */,
  /* 1464 */ ((uint32_t)0x040ef75e | ((uint32_t)(16) << 27)) /* 0.253653877 */,
  /* 1465 */ ((uint32_t)0x040fe9a1 | ((uint32_t)(16) << 27)) /* 0.253884918 */,
  /* 1466 */ ((uint32_t)0x0410dbf3 | ((uint32_t)(16) << 27)) /* 0.254116011 */,
  /* 1467 */ ((uint32_t)0x0411ce53 | ((uint32_t)(16) << 27)) /* 0.254347157 */,
  /* 1468 */ ((uint32_t)0x0412c0c1 | ((uint32_t)(16) << 27)) /* 0.254578356 */,
  /* 1469 */ ((uint32_t)0x0413b33d | ((uint32_t)(16) << 27)) /* 0.254809606 */,
  /* 1470 */ ((uint32_t)0x0414a5c7 | ((uint32_t)(16) << 27)) /* 0.255040910 */,
  /* 1471 */ ((uint32_t)0x0415985f | ((uint32_t)(16) << 27)) /* 0.255272266 */,

  /* 1472 */ ((uint32_t)0x04168b05 | ((uint32_t)(16) << 27)) /* 0.255503674 */,
  /* 1473 */ ((uint32_t)0x04177db9 | ((uint32_t)(16) << 27)) /* 0.255735135 */,
  /* 1474 */ ((uint32_t)0x0418707c | ((uint32_t)(16) << 27)) /* 0.255966648 */,
  /* 1475 */ ((uint32_t)0x0419634c | ((uint32_t)(16) << 27)) /* 0.256198213 */,
  /* 1476 */ ((uint32_t)0x041a562a | ((uint32_t)(16) << 27)) /* 0.256429831 */,
  /* 1477 */ ((uint32_t)0x041b4917 | ((uint32_t)(16) << 27)) /* 0.256661501 */,
  /* 1478 */ ((uint32_t)0x041c3c11 | ((uint32_t)(16) << 27)) /* 0.256893223 */,
  /* 1479 */ ((uint32_t)0x041d2f1a | ((uint32_t)(16) << 27)) /* 0.257124998 */,
  /* 1480 */ ((uint32_t)0x041e2230 | ((uint32_t)(16) << 27)) /* 0.257356825 */,
  /* 1481 */ ((uint32_t)0x041f1555 | ((uint32_t)(16) << 27)) /* 0.257588704 */,
  /* 1482 */ ((uint32_t)0x04200888 | ((uint32_t)(16) << 27)) /* 0.257820635 */,
  /* 1483 */ ((uint32_t)0x0420fbc8 | ((uint32_t)(16) << 27)) /* 0.258052619 */,
  /* 1484 */ ((uint32_t)0x0421ef17 | ((uint32_t)(16) << 27)) /* 0.258284654 */,
  /* 1485 */ ((uint32_t)0x0422e273 | ((uint32_t)(16) << 27)) /* 0.258516742 */,
  /* 1486 */ ((uint32_t)0x0423d5de | ((uint32_t)(16) << 27)) /* 0.258748882 */,
  /* 1487 */ ((uint32_t)0x0424c956 | ((uint32_t)(16) << 27)) /* 0.258981074 */,

  /* 1488 */ ((uint32_t)0x0425bcdd | ((uint32_t)(16) << 27)) /* 0.259213318 */,
  /* 1489 */ ((uint32_t)0x0426b071 | ((uint32_t)(16) << 27)) /* 0.259445614 */,
  /* 1490 */ ((uint32_t)0x0427a414 | ((uint32_t)(16) << 27)) /* 0.259677962 */,
  /* 1491 */ ((uint32_t)0x042897c4 | ((uint32_t)(16) << 27)) /* 0.259910362 */,
  /* 1492 */ ((uint32_t)0x04298b83 | ((uint32_t)(16) << 27)) /* 0.260142814 */,
  /* 1493 */ ((uint32_t)0x042a7f4f | ((uint32_t)(16) << 27)) /* 0.260375318 */,
  /* 1494 */ ((uint32_t)0x042b7329 | ((uint32_t)(16) << 27)) /* 0.260607874 */,
  /* 1495 */ ((uint32_t)0x042c6711 | ((uint32_t)(16) << 27)) /* 0.260840481 */,
  /* 1496 */ ((uint32_t)0x042d5b07 | ((uint32_t)(16) << 27)) /* 0.261073141 */,
  /* 1497 */ ((uint32_t)0x042e4f0b | ((uint32_t)(16) << 27)) /* 0.261305852 */,
  /* 1498 */ ((uint32_t)0x042f431d | ((uint32_t)(16) << 27)) /* 0.261538616 */,
  /* 1499 */ ((uint32_t)0x0430373d | ((uint32_t)(16) << 27)) /* 0.261771431 */,
  /* 1500 */ ((uint32_t)0x04312b6b | ((uint32_t)(16) << 27)) /* 0.262004297 */,
  /* 1501 */ ((uint32_t)0x04321fa6 | ((uint32_t)(16) << 27)) /* 0.262237216 */,
  /* 1502 */ ((uint32_t)0x043313f0 | ((uint32_t)(16) << 27)) /* 0.262470186 */,
  /* 1503 */ ((uint32_t)0x04340847 | ((uint32_t)(16) << 27)) /* 0.262703208 */,

  /* 1504 */ ((uint32_t)0x0434fcad | ((uint32_t)(16) << 27)) /* 0.262936282 */,
  /* 1505 */ ((uint32_t)0x0435f120 | ((uint32_t)(16) << 27)) /* 0.263169407 */,
  /* 1506 */ ((uint32_t)0x0436e5a1 | ((uint32_t)(16) << 27)) /* 0.263402584 */,
  /* 1507 */ ((uint32_t)0x0437da2f | ((uint32_t)(16) << 27)) /* 0.263635813 */,
  /* 1508 */ ((uint32_t)0x0438cecc | ((uint32_t)(16) << 27)) /* 0.263869093 */,
  /* 1509 */ ((uint32_t)0x0439c377 | ((uint32_t)(16) << 27)) /* 0.264102425 */,
  /* 1510 */ ((uint32_t)0x043ab82f | ((uint32_t)(16) << 27)) /* 0.264335808 */,
  /* 1511 */ ((uint32_t)0x043bacf5 | ((uint32_t)(16) << 27)) /* 0.264569243 */,
  /* 1512 */ ((uint32_t)0x043ca1c9 | ((uint32_t)(16) << 27)) /* 0.264802730 */,
  /* 1513 */ ((uint32_t)0x043d96ab | ((uint32_t)(16) << 27)) /* 0.265036267 */,
  /* 1514 */ ((uint32_t)0x043e8b9b | ((uint32_t)(16) << 27)) /* 0.265269857 */,
  /* 1515 */ ((uint32_t)0x043f8098 | ((uint32_t)(16) << 27)) /* 0.265503498 */,
  /* 1516 */ ((uint32_t)0x044075a3 | ((uint32_t)(16) << 27)) /* 0.265737190 */,
  /* 1517 */ ((uint32_t)0x04416abc | ((uint32_t)(16) << 27)) /* 0.265970933 */,
  /* 1518 */ ((uint32_t)0x04425fe3 | ((uint32_t)(16) << 27)) /* 0.266204728 */,
  /* 1519 */ ((uint32_t)0x04435518 | ((uint32_t)(16) << 27)) /* 0.266438574 */,

  /* 1520 */ ((uint32_t)0x04444a5a | ((uint32_t)(16) << 27)) /* 0.266672472 */,
  /* 1521 */ ((uint32_t)0x04453fab | ((uint32_t)(16) << 27)) /* 0.266906421 */,
  /* 1522 */ ((uint32_t)0x04463508 | ((uint32_t)(16) << 27)) /* 0.267140421 */,
  /* 1523 */ ((uint32_t)0x04472a74 | ((uint32_t)(16) << 27)) /* 0.267374472 */,
  /* 1524 */ ((uint32_t)0x04481fee | ((uint32_t)(16) << 27)) /* 0.267608575 */,
  /* 1525 */ ((uint32_t)0x04491575 | ((uint32_t)(16) << 27)) /* 0.267842729 */,
  /* 1526 */ ((uint32_t)0x044a0b0a | ((uint32_t)(16) << 27)) /* 0.268076934 */,
  /* 1527 */ ((uint32_t)0x044b00ac | ((uint32_t)(16) << 27)) /* 0.268311190 */,
  /* 1528 */ ((uint32_t)0x044bf65d | ((uint32_t)(16) << 27)) /* 0.268545497 */,
  /* 1529 */ ((uint32_t)0x044cec1b | ((uint32_t)(16) << 27)) /* 0.268779856 */,
  /* 1530 */ ((uint32_t)0x044de1e7 | ((uint32_t)(16) << 27)) /* 0.269014265 */,
  /* 1531 */ ((uint32_t)0x044ed7c0 | ((uint32_t)(16) << 27)) /* 0.269248726 */,
  /* 1532 */ ((uint32_t)0x044fcda8 | ((uint32_t)(16) << 27)) /* 0.269483238 */,
  /* 1533 */ ((uint32_t)0x0450c39c | ((uint32_t)(16) << 27)) /* 0.269717800 */,
  /* 1534 */ ((uint32_t)0x0451b99f | ((uint32_t)(16) << 27)) /* 0.269952414 */,
  /* 1535 */ ((uint32_t)0x0452afaf | ((uint32_t)(16) << 27)) /* 0.270187079 */,

  /* 1536 */ ((uint32_t)0x0453a5cd | ((uint32_t)(16) << 27)) /* 0.270421794 */,
  /* 1537 */ ((uint32_t)0x04549bf9 | ((uint32_t)(16) << 27)) /* 0.270656561 */,
  /* 1538 */ ((uint32_t)0x04559232 | ((uint32_t)(16) << 27)) /* 0.270891379 */,
  /* 1539 */ ((uint32_t)0x04568879 | ((uint32_t)(16) << 27)) /* 0.271126247 */,
  /* 1540 */ ((uint32_t)0x04577ece | ((uint32_t)(16) << 27)) /* 0.271361166 */,
  /* 1541 */ ((uint32_t)0x04587530 | ((uint32_t)(16) << 27)) /* 0.271596136 */,
  /* 1542 */ ((uint32_t)0x04596ba0 | ((uint32_t)(16) << 27)) /* 0.271831157 */,
  /* 1543 */ ((uint32_t)0x045a621e | ((uint32_t)(16) << 27)) /* 0.272066229 */,
  /* 1544 */ ((uint32_t)0x045b58a9 | ((uint32_t)(16) << 27)) /* 0.272301352 */,
  /* 1545 */ ((uint32_t)0x045c4f42 | ((uint32_t)(16) << 27)) /* 0.272536525 */,
  /* 1546 */ ((uint32_t)0x045d45e9 | ((uint32_t)(16) << 27)) /* 0.272771749 */,
  /* 1547 */ ((uint32_t)0x045e3c9d | ((uint32_t)(16) << 27)) /* 0.273007024 */,
  /* 1548 */ ((uint32_t)0x045f335e | ((uint32_t)(16) << 27)) /* 0.273242350 */,
  /* 1549 */ ((uint32_t)0x04602a2e | ((uint32_t)(16) << 27)) /* 0.273477726 */,
  /* 1550 */ ((uint32_t)0x0461210b | ((uint32_t)(16) << 27)) /* 0.273713153 */,
  /* 1551 */ ((uint32_t)0x046217f5 | ((uint32_t)(16) << 27)) /* 0.273948630 */,

  /* 1552 */ ((uint32_t)0x04630eed | ((uint32_t)(16) << 27)) /* 0.274184158 */,
  /* 1553 */ ((uint32_t)0x046405f3 | ((uint32_t)(16) << 27)) /* 0.274419737 */,
  /* 1554 */ ((uint32_t)0x0464fd06 | ((uint32_t)(16) << 27)) /* 0.274655366 */,
  /* 1555 */ ((uint32_t)0x0465f427 | ((uint32_t)(16) << 27)) /* 0.274891046 */,
  /* 1556 */ ((uint32_t)0x0466eb55 | ((uint32_t)(16) << 27)) /* 0.275126776 */,
  /* 1557 */ ((uint32_t)0x0467e291 | ((uint32_t)(16) << 27)) /* 0.275362557 */,
  /* 1558 */ ((uint32_t)0x0468d9db | ((uint32_t)(16) << 27)) /* 0.275598389 */,
  /* 1559 */ ((uint32_t)0x0469d132 | ((uint32_t)(16) << 27)) /* 0.275834270 */,
  /* 1560 */ ((uint32_t)0x046ac896 | ((uint32_t)(16) << 27)) /* 0.276070203 */,
  /* 1561 */ ((uint32_t)0x046bc009 | ((uint32_t)(16) << 27)) /* 0.276306185 */,
  /* 1562 */ ((uint32_t)0x046cb788 | ((uint32_t)(16) << 27)) /* 0.276542218 */,
  /* 1563 */ ((uint32_t)0x046daf15 | ((uint32_t)(16) << 27)) /* 0.276778302 */,
  /* 1564 */ ((uint32_t)0x046ea6b0 | ((uint32_t)(16) << 27)) /* 0.277014435 */,
  /* 1565 */ ((uint32_t)0x046f9e58 | ((uint32_t)(16) << 27)) /* 0.277250619 */,
  /* 1566 */ ((uint32_t)0x0470960e | ((uint32_t)(16) << 27)) /* 0.277486854 */,
  /* 1567 */ ((uint32_t)0x04718dd1 | ((uint32_t)(16) << 27)) /* 0.277723139 */,

  /* 1568 */ ((uint32_t)0x047285a2 | ((uint32_t)(16) << 27)) /* 0.277959474 */,
  /* 1569 */ ((uint32_t)0x04737d80 | ((uint32_t)(16) << 27)) /* 0.278195859 */,
  /* 1570 */ ((uint32_t)0x0474756c | ((uint32_t)(16) << 27)) /* 0.278432294 */,
  /* 1571 */ ((uint32_t)0x04756d65 | ((uint32_t)(16) << 27)) /* 0.278668780 */,
  /* 1572 */ ((uint32_t)0x0476656b | ((uint32_t)(16) << 27)) /* 0.278905316 */,
  /* 1573 */ ((uint32_t)0x04775d7f | ((uint32_t)(16) << 27)) /* 0.279141902 */,
  /* 1574 */ ((uint32_t)0x047855a1 | ((uint32_t)(16) << 27)) /* 0.279378538 */,
  /* 1575 */ ((uint32_t)0x04794dd0 | ((uint32_t)(16) << 27)) /* 0.279615224 */,
  /* 1576 */ ((uint32_t)0x047a460c | ((uint32_t)(16) << 27)) /* 0.279851960 */,
  /* 1577 */ ((uint32_t)0x047b3e56 | ((uint32_t)(16) << 27)) /* 0.280088747 */,
  /* 1578 */ ((uint32_t)0x047c36ae | ((uint32_t)(16) << 27)) /* 0.280325583 */,
  /* 1579 */ ((uint32_t)0x047d2f12 | ((uint32_t)(16) << 27)) /* 0.280562470 */,
  /* 1580 */ ((uint32_t)0x047e2784 | ((uint32_t)(16) << 27)) /* 0.280799406 */,
  /* 1581 */ ((uint32_t)0x047f2004 | ((uint32_t)(16) << 27)) /* 0.281036393 */,
  /* 1582 */ ((uint32_t)0x04801891 | ((uint32_t)(16) << 27)) /* 0.281273429 */,
  /* 1583 */ ((uint32_t)0x0481112b | ((uint32_t)(16) << 27)) /* 0.281510516 */,

  /* 1584 */ ((uint32_t)0x048209d3 | ((uint32_t)(16) << 27)) /* 0.281747652 */,
  /* 1585 */ ((uint32_t)0x04830288 | ((uint32_t)(16) << 27)) /* 0.281984838 */,
  /* 1586 */ ((uint32_t)0x0483fb4b | ((uint32_t)(16) << 27)) /* 0.282222075 */,
  /* 1587 */ ((uint32_t)0x0484f41b | ((uint32_t)(16) << 27)) /* 0.282459361 */,
  /* 1588 */ ((uint32_t)0x0485ecf8 | ((uint32_t)(16) << 27)) /* 0.282696697 */,
  /* 1589 */ ((uint32_t)0x0486e5e3 | ((uint32_t)(16) << 27)) /* 0.282934082 */,
  /* 1590 */ ((uint32_t)0x0487dedb | ((uint32_t)(16) << 27)) /* 0.283171518 */,
  /* 1591 */ ((uint32_t)0x0488d7e1 | ((uint32_t)(16) << 27)) /* 0.283409003 */,
  /* 1592 */ ((uint32_t)0x0489d0f4 | ((uint32_t)(16) << 27)) /* 0.283646538 */,
  /* 1593 */ ((uint32_t)0x048aca14 | ((uint32_t)(16) << 27)) /* 0.283884123 */,
  /* 1594 */ ((uint32_t)0x048bc341 | ((uint32_t)(16) << 27)) /* 0.284121757 */,
  /* 1595 */ ((uint32_t)0x048cbc7c | ((uint32_t)(16) << 27)) /* 0.284359441 */,
  /* 1596 */ ((uint32_t)0x048db5c4 | ((uint32_t)(16) << 27)) /* 0.284597175 */,
  /* 1597 */ ((uint32_t)0x048eaf1a | ((uint32_t)(16) << 27)) /* 0.284834959 */,
  /* 1598 */ ((uint32_t)0x048fa87d | ((uint32_t)(16) << 27)) /* 0.285072792 */,
  /* 1599 */ ((uint32_t)0x0490a1ed | ((uint32_t)(16) << 27)) /* 0.285310675 */,

  /* 1600 */ ((uint32_t)0x04919b6a | ((uint32_t)(16) << 27)) /* 0.285548607 */,
  /* 1601 */ ((uint32_t)0x049294f5 | ((uint32_t)(16) << 27)) /* 0.285786589 */,
  /* 1602 */ ((uint32_t)0x04938e8d | ((uint32_t)(16) << 27)) /* 0.286024621 */,
  /* 1603 */ ((uint32_t)0x04948833 | ((uint32_t)(16) << 27)) /* 0.286262702 */,
  /* 1604 */ ((uint32_t)0x049581e5 | ((uint32_t)(16) << 27)) /* 0.286500832 */,
  /* 1605 */ ((uint32_t)0x04967ba5 | ((uint32_t)(16) << 27)) /* 0.286739012 */,
  /* 1606 */ ((uint32_t)0x04977573 | ((uint32_t)(16) << 27)) /* 0.286977242 */,
  /* 1607 */ ((uint32_t)0x04986f4d | ((uint32_t)(16) << 27)) /* 0.287215521 */,
  /* 1608 */ ((uint32_t)0x04996935 | ((uint32_t)(16) << 27)) /* 0.287453849 */,
  /* 1609 */ ((uint32_t)0x049a632a | ((uint32_t)(16) << 27)) /* 0.287692227 */,
  /* 1610 */ ((uint32_t)0x049b5d2c | ((uint32_t)(16) << 27)) /* 0.287930654 */,
  /* 1611 */ ((uint32_t)0x049c573c | ((uint32_t)(16) << 27)) /* 0.288169131 */,
  /* 1612 */ ((uint32_t)0x049d5159 | ((uint32_t)(16) << 27)) /* 0.288407657 */,
  /* 1613 */ ((uint32_t)0x049e4b83 | ((uint32_t)(16) << 27)) /* 0.288646232 */,
  /* 1614 */ ((uint32_t)0x049f45ba | ((uint32_t)(16) << 27)) /* 0.288884857 */,
  /* 1615 */ ((uint32_t)0x04a03ffe | ((uint32_t)(16) << 27)) /* 0.289123530 */,

  /* 1616 */ ((uint32_t)0x04a13a50 | ((uint32_t)(16) << 27)) /* 0.289362253 */,
  /* 1617 */ ((uint32_t)0x04a234af | ((uint32_t)(16) << 27)) /* 0.289601026 */,
  /* 1618 */ ((uint32_t)0x04a32f1b | ((uint32_t)(16) << 27)) /* 0.289839847 */,
  /* 1619 */ ((uint32_t)0x04a42995 | ((uint32_t)(16) << 27)) /* 0.290078718 */,
  /* 1620 */ ((uint32_t)0x04a5241b | ((uint32_t)(16) << 27)) /* 0.290317638 */,
  /* 1621 */ ((uint32_t)0x04a61eaf | ((uint32_t)(16) << 27)) /* 0.290556607 */,
  /* 1622 */ ((uint32_t)0x04a71950 | ((uint32_t)(16) << 27)) /* 0.290795626 */,
  /* 1623 */ ((uint32_t)0x04a813fe | ((uint32_t)(16) << 27)) /* 0.291034693 */,
  /* 1624 */ ((uint32_t)0x04a90eba | ((uint32_t)(16) << 27)) /* 0.291273810 */,
  /* 1625 */ ((uint32_t)0x04aa0982 | ((uint32_t)(16) << 27)) /* 0.291512975 */,
  /* 1626 */ ((uint32_t)0x04ab0458 | ((uint32_t)(16) << 27)) /* 0.291752190 */,
  /* 1627 */ ((uint32_t)0x04abff3b | ((uint32_t)(16) << 27)) /* 0.291991453 */,
  /* 1628 */ ((uint32_t)0x04acfa2b | ((uint32_t)(16) << 27)) /* 0.292230766 */,
  /* 1629 */ ((uint32_t)0x04adf528 | ((uint32_t)(16) << 27)) /* 0.292470128 */,
  /* 1630 */ ((uint32_t)0x04aef032 | ((uint32_t)(16) << 27)) /* 0.292709539 */,
  /* 1631 */ ((uint32_t)0x04afeb4a | ((uint32_t)(16) << 27)) /* 0.292948998 */,

  /* 1632 */ ((uint32_t)0x04b0e66e | ((uint32_t)(16) << 27)) /* 0.293188507 */,
  /* 1633 */ ((uint32_t)0x04b1e1a0 | ((uint32_t)(16) << 27)) /* 0.293428065 */,
  /* 1634 */ ((uint32_t)0x04b2dcdf | ((uint32_t)(16) << 27)) /* 0.293667671 */,
  /* 1635 */ ((uint32_t)0x04b3d82b | ((uint32_t)(16) << 27)) /* 0.293907326 */,
  /* 1636 */ ((uint32_t)0x04b4d384 | ((uint32_t)(16) << 27)) /* 0.294147031 */,
  /* 1637 */ ((uint32_t)0x04b5ceea | ((uint32_t)(16) << 27)) /* 0.294386784 */,
  /* 1638 */ ((uint32_t)0x04b6ca5e | ((uint32_t)(16) << 27)) /* 0.294626585 */,
  /* 1639 */ ((uint32_t)0x04b7c5de | ((uint32_t)(16) << 27)) /* 0.294866436 */,
  /* 1640 */ ((uint32_t)0x04b8c16c | ((uint32_t)(16) << 27)) /* 0.295106336 */,
  /* 1641 */ ((uint32_t)0x04b9bd06 | ((uint32_t)(16) << 27)) /* 0.295346284 */,
  /* 1642 */ ((uint32_t)0x04bab8ae | ((uint32_t)(16) << 27)) /* 0.295586281 */,
  /* 1643 */ ((uint32_t)0x04bbb463 | ((uint32_t)(16) << 27)) /* 0.295826327 */,
  /* 1644 */ ((uint32_t)0x04bcb024 | ((uint32_t)(16) << 27)) /* 0.296066421 */,
  /* 1645 */ ((uint32_t)0x04bdabf3 | ((uint32_t)(16) << 27)) /* 0.296306564 */,
  /* 1646 */ ((uint32_t)0x04bea7cf | ((uint32_t)(16) << 27)) /* 0.296546756 */,
  /* 1647 */ ((uint32_t)0x04bfa3b8 | ((uint32_t)(16) << 27)) /* 0.296786996 */,

  /* 1648 */ ((uint32_t)0x04c09faf | ((uint32_t)(16) << 27)) /* 0.297027285 */,
  /* 1649 */ ((uint32_t)0x04c19bb2 | ((uint32_t)(16) << 27)) /* 0.297267623 */,
  /* 1650 */ ((uint32_t)0x04c297c2 | ((uint32_t)(16) << 27)) /* 0.297508009 */,
  /* 1651 */ ((uint32_t)0x04c393df | ((uint32_t)(16) << 27)) /* 0.297748444 */,
  /* 1652 */ ((uint32_t)0x04c49009 | ((uint32_t)(16) << 27)) /* 0.297988927 */,
  /* 1653 */ ((uint32_t)0x04c58c41 | ((uint32_t)(16) << 27)) /* 0.298229459 */,
  /* 1654 */ ((uint32_t)0x04c68885 | ((uint32_t)(16) << 27)) /* 0.298470039 */,
  /* 1655 */ ((uint32_t)0x04c784d6 | ((uint32_t)(16) << 27)) /* 0.298710668 */,
  /* 1656 */ ((uint32_t)0x04c88135 | ((uint32_t)(16) << 27)) /* 0.298951346 */,
  /* 1657 */ ((uint32_t)0x04c97da0 | ((uint32_t)(16) << 27)) /* 0.299192071 */,
  /* 1658 */ ((uint32_t)0x04ca7a18 | ((uint32_t)(16) << 27)) /* 0.299432846 */,
  /* 1659 */ ((uint32_t)0x04cb769e | ((uint32_t)(16) << 27)) /* 0.299673668 */,
  /* 1660 */ ((uint32_t)0x04cc7330 | ((uint32_t)(16) << 27)) /* 0.299914539 */,
  /* 1661 */ ((uint32_t)0x04cd6fcf | ((uint32_t)(16) << 27)) /* 0.300155459 */,
  /* 1662 */ ((uint32_t)0x04ce6c7b | ((uint32_t)(16) << 27)) /* 0.300396426 */,
  /* 1663 */ ((uint32_t)0x04cf6935 | ((uint32_t)(16) << 27)) /* 0.300637443 */,

  /* 1664 */ ((uint32_t)0x04d065fb | ((uint32_t)(16) << 27)) /* 0.300878507 */,
  /* 1665 */ ((uint32_t)0x04d162ce | ((uint32_t)(16) << 27)) /* 0.301119620 */,
  /* 1666 */ ((uint32_t)0x04d25fae | ((uint32_t)(16) << 27)) /* 0.301360781 */,
  /* 1667 */ ((uint32_t)0x04d35c9b | ((uint32_t)(16) << 27)) /* 0.301601990 */,
  /* 1668 */ ((uint32_t)0x04d45995 | ((uint32_t)(16) << 27)) /* 0.301843247 */,
  /* 1669 */ ((uint32_t)0x04d5569c | ((uint32_t)(16) << 27)) /* 0.302084553 */,
  /* 1670 */ ((uint32_t)0x04d653b0 | ((uint32_t)(16) << 27)) /* 0.302325907 */,
  /* 1671 */ ((uint32_t)0x04d750d1 | ((uint32_t)(16) << 27)) /* 0.302567309 */,
  /* 1672 */ ((uint32_t)0x04d84dff | ((uint32_t)(16) << 27)) /* 0.302808759 */,
  /* 1673 */ ((uint32_t)0x04d94b3a | ((uint32_t)(16) << 27)) /* 0.303050257 */,
  /* 1674 */ ((uint32_t)0x04da4881 | ((uint32_t)(16) << 27)) /* 0.303291804 */,
  /* 1675 */ ((uint32_t)0x04db45d6 | ((uint32_t)(16) << 27)) /* 0.303533399 */,
  /* 1676 */ ((uint32_t)0x04dc4337 | ((uint32_t)(16) << 27)) /* 0.303775041 */,
  /* 1677 */ ((uint32_t)0x04dd40a6 | ((uint32_t)(16) << 27)) /* 0.304016732 */,
  /* 1678 */ ((uint32_t)0x04de3e21 | ((uint32_t)(16) << 27)) /* 0.304258471 */,
  /* 1679 */ ((uint32_t)0x04df3ba9 | ((uint32_t)(16) << 27)) /* 0.304500257 */,

  /* 1680 */ ((uint32_t)0x04e0393e | ((uint32_t)(16) << 27)) /* 0.304742092 */,
  /* 1681 */ ((uint32_t)0x04e136e0 | ((uint32_t)(16) << 27)) /* 0.304983975 */,
  /* 1682 */ ((uint32_t)0x04e2348f | ((uint32_t)(16) << 27)) /* 0.305225906 */,
  /* 1683 */ ((uint32_t)0x04e3324b | ((uint32_t)(16) << 27)) /* 0.305467885 */,
  /* 1684 */ ((uint32_t)0x04e43013 | ((uint32_t)(16) << 27)) /* 0.305709911 */,
  /* 1685 */ ((uint32_t)0x04e52de9 | ((uint32_t)(16) << 27)) /* 0.305951986 */,
  /* 1686 */ ((uint32_t)0x04e62bcb | ((uint32_t)(16) << 27)) /* 0.306194108 */,
  /* 1687 */ ((uint32_t)0x04e729ba | ((uint32_t)(16) << 27)) /* 0.306436279 */,
  /* 1688 */ ((uint32_t)0x04e827b6 | ((uint32_t)(16) << 27)) /* 0.306678497 */,
  /* 1689 */ ((uint32_t)0x04e925bf | ((uint32_t)(16) << 27)) /* 0.306920763 */,
  /* 1690 */ ((uint32_t)0x04ea23d4 | ((uint32_t)(16) << 27)) /* 0.307163077 */,
  /* 1691 */ ((uint32_t)0x04eb21f7 | ((uint32_t)(16) << 27)) /* 0.307405438 */,
  /* 1692 */ ((uint32_t)0x04ec2026 | ((uint32_t)(16) << 27)) /* 0.307647848 */,
  /* 1693 */ ((uint32_t)0x04ed1e62 | ((uint32_t)(16) << 27)) /* 0.307890305 */,
  /* 1694 */ ((uint32_t)0x04ee1cab | ((uint32_t)(16) << 27)) /* 0.308132810 */,
  /* 1695 */ ((uint32_t)0x04ef1b01 | ((uint32_t)(16) << 27)) /* 0.308375362 */,

  /* 1696 */ ((uint32_t)0x04f01963 | ((uint32_t)(16) << 27)) /* 0.308617963 */,
  /* 1697 */ ((uint32_t)0x04f117d3 | ((uint32_t)(16) << 27)) /* 0.308860611 */,
  /* 1698 */ ((uint32_t)0x04f2164f | ((uint32_t)(16) << 27)) /* 0.309103306 */,
  /* 1699 */ ((uint32_t)0x04f314d8 | ((uint32_t)(16) << 27)) /* 0.309346050 */,
  /* 1700 */ ((uint32_t)0x04f4136d | ((uint32_t)(16) << 27)) /* 0.309588841 */,
  /* 1701 */ ((uint32_t)0x04f51210 | ((uint32_t)(16) << 27)) /* 0.309831679 */,
  /* 1702 */ ((uint32_t)0x04f610bf | ((uint32_t)(16) << 27)) /* 0.310074565 */,
  /* 1703 */ ((uint32_t)0x04f70f7b | ((uint32_t)(16) << 27)) /* 0.310317499 */,
  /* 1704 */ ((uint32_t)0x04f80e44 | ((uint32_t)(16) << 27)) /* 0.310560480 */,
  /* 1705 */ ((uint32_t)0x04f90d19 | ((uint32_t)(16) << 27)) /* 0.310803509 */,
  /* 1706 */ ((uint32_t)0x04fa0bfc | ((uint32_t)(16) << 27)) /* 0.311046586 */,
  /* 1707 */ ((uint32_t)0x04fb0aeb | ((uint32_t)(16) << 27)) /* 0.311289710 */,
  /* 1708 */ ((uint32_t)0x04fc09e7 | ((uint32_t)(16) << 27)) /* 0.311532881 */,
  /* 1709 */ ((uint32_t)0x04fd08ef | ((uint32_t)(16) << 27)) /* 0.311776100 */,
  /* 1710 */ ((uint32_t)0x04fe0805 | ((uint32_t)(16) << 27)) /* 0.312019366 */,
  /* 1711 */ ((uint32_t)0x04ff0727 | ((uint32_t)(16) << 27)) /* 0.312262680 */,

  /* 1712 */ ((uint32_t)0x05000655 | ((uint32_t)(16) << 27)) /* 0.312506041 */,
  /* 1713 */ ((uint32_t)0x05010591 | ((uint32_t)(16) << 27)) /* 0.312749449 */,
  /* 1714 */ ((uint32_t)0x050204d9 | ((uint32_t)(16) << 27)) /* 0.312992905 */,
  /* 1715 */ ((uint32_t)0x0503042e | ((uint32_t)(16) << 27)) /* 0.313236408 */,
  /* 1716 */ ((uint32_t)0x0504038f | ((uint32_t)(16) << 27)) /* 0.313479959 */,
  /* 1717 */ ((uint32_t)0x050502fe | ((uint32_t)(16) << 27)) /* 0.313723556 */,
  /* 1718 */ ((uint32_t)0x05060279 | ((uint32_t)(16) << 27)) /* 0.313967202 */,
  /* 1719 */ ((uint32_t)0x05070200 | ((uint32_t)(16) << 27)) /* 0.314210894 */,
  /* 1720 */ ((uint32_t)0x05080195 | ((uint32_t)(16) << 27)) /* 0.314454634 */,
  /* 1721 */ ((uint32_t)0x05090136 | ((uint32_t)(16) << 27)) /* 0.314698420 */,
  /* 1722 */ ((uint32_t)0x050a00e3 | ((uint32_t)(16) << 27)) /* 0.314942255 */,
  /* 1723 */ ((uint32_t)0x050b009e | ((uint32_t)(16) << 27)) /* 0.315186136 */,
  /* 1724 */ ((uint32_t)0x050c0065 | ((uint32_t)(16) << 27)) /* 0.315430064 */,
  /* 1725 */ ((uint32_t)0x050d0039 | ((uint32_t)(16) << 27)) /* 0.315674040 */,
  /* 1726 */ ((uint32_t)0x050e0019 | ((uint32_t)(16) << 27)) /* 0.315918063 */,
  /* 1727 */ ((uint32_t)0x050f0006 | ((uint32_t)(16) << 27)) /* 0.316162133 */,

  /* 1728 */ ((uint32_t)0x05100000 | ((uint32_t)(16) << 27)) /* 0.316406250 */,
  /* 1729 */ ((uint32_t)0x05110006 | ((uint32_t)(16) << 27)) /* 0.316650414 */,
  /* 1730 */ ((uint32_t)0x05120019 | ((uint32_t)(16) << 27)) /* 0.316894625 */,
  /* 1731 */ ((uint32_t)0x05130039 | ((uint32_t)(16) << 27)) /* 0.317138884 */,
  /* 1732 */ ((uint32_t)0x05140065 | ((uint32_t)(16) << 27)) /* 0.317383189 */,
  /* 1733 */ ((uint32_t)0x0515009e | ((uint32_t)(16) << 27)) /* 0.317627541 */,
  /* 1734 */ ((uint32_t)0x051600e3 | ((uint32_t)(16) << 27)) /* 0.317871941 */,
  /* 1735 */ ((uint32_t)0x05170135 | ((uint32_t)(16) << 27)) /* 0.318116387 */,
  /* 1736 */ ((uint32_t)0x05180194 | ((uint32_t)(16) << 27)) /* 0.318360880 */,
  /* 1737 */ ((uint32_t)0x051901ff | ((uint32_t)(16) << 27)) /* 0.318605421 */,
  /* 1738 */ ((uint32_t)0x051a0277 | ((uint32_t)(16) << 27)) /* 0.318850008 */,
  /* 1739 */ ((uint32_t)0x051b02fc | ((uint32_t)(16) << 27)) /* 0.319094642 */,
  /* 1740 */ ((uint32_t)0x051c038d | ((uint32_t)(16) << 27)) /* 0.319339323 */,
  /* 1741 */ ((uint32_t)0x051d042a | ((uint32_t)(16) << 27)) /* 0.319584051 */,
  /* 1742 */ ((uint32_t)0x051e04d4 | ((uint32_t)(16) << 27)) /* 0.319828826 */,
  /* 1743 */ ((uint32_t)0x051f058b | ((uint32_t)(16) << 27)) /* 0.320073647 */,

  /* 1744 */ ((uint32_t)0x0520064f | ((uint32_t)(16) << 27)) /* 0.320318516 */,
  /* 1745 */ ((uint32_t)0x0521071f | ((uint32_t)(16) << 27)) /* 0.320563431 */,
  /* 1746 */ ((uint32_t)0x052207fb | ((uint32_t)(16) << 27)) /* 0.320808393 */,
  /* 1747 */ ((uint32_t)0x052308e4 | ((uint32_t)(16) << 27)) /* 0.321053402 */,
  /* 1748 */ ((uint32_t)0x052409da | ((uint32_t)(16) << 27)) /* 0.321298457 */,
  /* 1749 */ ((uint32_t)0x05250adc | ((uint32_t)(16) << 27)) /* 0.321543560 */,
  /* 1750 */ ((uint32_t)0x05260bea | ((uint32_t)(16) << 27)) /* 0.321788709 */,
  /* 1751 */ ((uint32_t)0x05270d06 | ((uint32_t)(16) << 27)) /* 0.322033904 */,
  /* 1752 */ ((uint32_t)0x05280e2d | ((uint32_t)(16) << 27)) /* 0.322279147 */,
  /* 1753 */ ((uint32_t)0x05290f62 | ((uint32_t)(16) << 27)) /* 0.322524436 */,
  /* 1754 */ ((uint32_t)0x052a10a3 | ((uint32_t)(16) << 27)) /* 0.322769771 */,
  /* 1755 */ ((uint32_t)0x052b11f0 | ((uint32_t)(16) << 27)) /* 0.323015154 */,
  /* 1756 */ ((uint32_t)0x052c134a | ((uint32_t)(16) << 27)) /* 0.323260583 */,
  /* 1757 */ ((uint32_t)0x052d14b0 | ((uint32_t)(16) << 27)) /* 0.323506058 */,
  /* 1758 */ ((uint32_t)0x052e1623 | ((uint32_t)(16) << 27)) /* 0.323751580 */,
  /* 1759 */ ((uint32_t)0x052f17a2 | ((uint32_t)(16) << 27)) /* 0.323997149 */,

  /* 1760 */ ((uint32_t)0x0530192e | ((uint32_t)(16) << 27)) /* 0.324242764 */,
  /* 1761 */ ((uint32_t)0x05311ac6 | ((uint32_t)(16) << 27)) /* 0.324488426 */,
  /* 1762 */ ((uint32_t)0x05321c6b | ((uint32_t)(16) << 27)) /* 0.324734134 */,
  /* 1763 */ ((uint32_t)0x05331e1c | ((uint32_t)(16) << 27)) /* 0.324979889 */,
  /* 1764 */ ((uint32_t)0x05341fda | ((uint32_t)(16) << 27)) /* 0.325225690 */,
  /* 1765 */ ((uint32_t)0x053521a4 | ((uint32_t)(16) << 27)) /* 0.325471538 */,
  /* 1766 */ ((uint32_t)0x0536237b | ((uint32_t)(16) << 27)) /* 0.325717432 */,
  /* 1767 */ ((uint32_t)0x0537255e | ((uint32_t)(16) << 27)) /* 0.325963372 */,
  /* 1768 */ ((uint32_t)0x0538274e | ((uint32_t)(16) << 27)) /* 0.326209359 */,
  /* 1769 */ ((uint32_t)0x0539294a | ((uint32_t)(16) << 27)) /* 0.326455392 */,
  /* 1770 */ ((uint32_t)0x053a2b52 | ((uint32_t)(16) << 27)) /* 0.326701472 */,
  /* 1771 */ ((uint32_t)0x053b2d67 | ((uint32_t)(16) << 27)) /* 0.326947598 */,
  /* 1772 */ ((uint32_t)0x053c2f89 | ((uint32_t)(16) << 27)) /* 0.327193770 */,
  /* 1773 */ ((uint32_t)0x053d31b6 | ((uint32_t)(16) << 27)) /* 0.327439989 */,
  /* 1774 */ ((uint32_t)0x053e33f1 | ((uint32_t)(16) << 27)) /* 0.327686254 */,
  /* 1775 */ ((uint32_t)0x053f3637 | ((uint32_t)(16) << 27)) /* 0.327932565 */,

  /* 1776 */ ((uint32_t)0x0540388a | ((uint32_t)(16) << 27)) /* 0.328178922 */,
  /* 1777 */ ((uint32_t)0x05413aea | ((uint32_t)(16) << 27)) /* 0.328425326 */,
  /* 1778 */ ((uint32_t)0x05423d56 | ((uint32_t)(16) << 27)) /* 0.328671776 */,
  /* 1779 */ ((uint32_t)0x05433fce | ((uint32_t)(16) << 27)) /* 0.328918272 */,
  /* 1780 */ ((uint32_t)0x05444253 | ((uint32_t)(16) << 27)) /* 0.329164814 */,
  /* 1781 */ ((uint32_t)0x054544e4 | ((uint32_t)(16) << 27)) /* 0.329411403 */,
  /* 1782 */ ((uint32_t)0x05464781 | ((uint32_t)(16) << 27)) /* 0.329658038 */,
  /* 1783 */ ((uint32_t)0x05474a2b | ((uint32_t)(16) << 27)) /* 0.329904718 */,
  /* 1784 */ ((uint32_t)0x05484ce2 | ((uint32_t)(16) << 27)) /* 0.330151445 */,
  /* 1785 */ ((uint32_t)0x05494fa4 | ((uint32_t)(16) << 27)) /* 0.330398218 */,
  /* 1786 */ ((uint32_t)0x054a5273 | ((uint32_t)(16) << 27)) /* 0.330645037 */,
  /* 1787 */ ((uint32_t)0x054b554e | ((uint32_t)(16) << 27)) /* 0.330891903 */,
  /* 1788 */ ((uint32_t)0x054c5836 | ((uint32_t)(16) << 27)) /* 0.331138814 */,
  /* 1789 */ ((uint32_t)0x054d5b2a | ((uint32_t)(16) << 27)) /* 0.331385771 */,
  /* 1790 */ ((uint32_t)0x054e5e2b | ((uint32_t)(16) << 27)) /* 0.331632774 */,
  /* 1791 */ ((uint32_t)0x054f6138 | ((uint32_t)(16) << 27)) /* 0.331879824 */,

  /* 1792 */ ((uint32_t)0x05506451 | ((uint32_t)(16) << 27)) /* 0.332126919 */,
  /* 1793 */ ((uint32_t)0x05516776 | ((uint32_t)(16) << 27)) /* 0.332374060 */,
  /* 1794 */ ((uint32_t)0x05526aa8 | ((uint32_t)(16) << 27)) /* 0.332621247 */,
  /* 1795 */ ((uint32_t)0x05536de6 | ((uint32_t)(16) << 27)) /* 0.332868480 */,
  /* 1796 */ ((uint32_t)0x05547131 | ((uint32_t)(16) << 27)) /* 0.333115759 */,
  /* 1797 */ ((uint32_t)0x05557487 | ((uint32_t)(16) << 27)) /* 0.333363084 */,
  /* 1798 */ ((uint32_t)0x055677ea | ((uint32_t)(16) << 27)) /* 0.333610455 */,
  /* 1799 */ ((uint32_t)0x05577b5a | ((uint32_t)(16) << 27)) /* 0.333857872 */,
  /* 1800 */ ((uint32_t)0x05587ed5 | ((uint32_t)(16) << 27)) /* 0.334105334 */,
  /* 1801 */ ((uint32_t)0x0559825e | ((uint32_t)(16) << 27)) /* 0.334352843 */,
  /* 1802 */ ((uint32_t)0x055a85f2 | ((uint32_t)(16) << 27)) /* 0.334600397 */,
  /* 1803 */ ((uint32_t)0x055b8992 | ((uint32_t)(16) << 27)) /* 0.334847997 */,
  /* 1804 */ ((uint32_t)0x055c8d3f | ((uint32_t)(16) << 27)) /* 0.335095642 */,
  /* 1805 */ ((uint32_t)0x055d90f9 | ((uint32_t)(16) << 27)) /* 0.335343334 */,
  /* 1806 */ ((uint32_t)0x055e94be | ((uint32_t)(16) << 27)) /* 0.335591071 */,
  /* 1807 */ ((uint32_t)0x055f9890 | ((uint32_t)(16) << 27)) /* 0.335838854 */,

  /* 1808 */ ((uint32_t)0x05609c6e | ((uint32_t)(16) << 27)) /* 0.336086683 */,
  /* 1809 */ ((uint32_t)0x0561a058 | ((uint32_t)(16) << 27)) /* 0.336334557 */,
  /* 1810 */ ((uint32_t)0x0562a44f | ((uint32_t)(16) << 27)) /* 0.336582477 */,
  /* 1811 */ ((uint32_t)0x0563a851 | ((uint32_t)(16) << 27)) /* 0.336830443 */,
  /* 1812 */ ((uint32_t)0x0564ac60 | ((uint32_t)(16) << 27)) /* 0.337078454 */,
  /* 1813 */ ((uint32_t)0x0565b07c | ((uint32_t)(16) << 27)) /* 0.337326511 */,
  /* 1814 */ ((uint32_t)0x0566b4a3 | ((uint32_t)(16) << 27)) /* 0.337574614 */,
  /* 1815 */ ((uint32_t)0x0567b8d7 | ((uint32_t)(16) << 27)) /* 0.337822762 */,
  /* 1816 */ ((uint32_t)0x0568bd17 | ((uint32_t)(16) << 27)) /* 0.338070956 */,
  /* 1817 */ ((uint32_t)0x0569c163 | ((uint32_t)(16) << 27)) /* 0.338319195 */,
  /* 1818 */ ((uint32_t)0x056ac5bc | ((uint32_t)(16) << 27)) /* 0.338567480 */,
  /* 1819 */ ((uint32_t)0x056bca20 | ((uint32_t)(16) << 27)) /* 0.338815811 */,
  /* 1820 */ ((uint32_t)0x056cce91 | ((uint32_t)(16) << 27)) /* 0.339064186 */,
  /* 1821 */ ((uint32_t)0x056dd30e | ((uint32_t)(16) << 27)) /* 0.339312608 */,
  /* 1822 */ ((uint32_t)0x056ed798 | ((uint32_t)(16) << 27)) /* 0.339561075 */,
  /* 1823 */ ((uint32_t)0x056fdc2d | ((uint32_t)(16) << 27)) /* 0.339809587 */,

  /* 1824 */ ((uint32_t)0x0570e0cf | ((uint32_t)(16) << 27)) /* 0.340058145 */,
  /* 1825 */ ((uint32_t)0x0571e57d | ((uint32_t)(16) << 27)) /* 0.340306748 */,
  /* 1826 */ ((uint32_t)0x0572ea37 | ((uint32_t)(16) << 27)) /* 0.340555397 */,
  /* 1827 */ ((uint32_t)0x0573eefd | ((uint32_t)(16) << 27)) /* 0.340804091 */,
  /* 1828 */ ((uint32_t)0x0574f3d0 | ((uint32_t)(16) << 27)) /* 0.341052830 */,
  /* 1829 */ ((uint32_t)0x0575f8ae | ((uint32_t)(16) << 27)) /* 0.341301615 */,
  /* 1830 */ ((uint32_t)0x0576fd99 | ((uint32_t)(16) << 27)) /* 0.341550445 */,
  /* 1831 */ ((uint32_t)0x05780290 | ((uint32_t)(16) << 27)) /* 0.341799321 */,
  /* 1832 */ ((uint32_t)0x05790793 | ((uint32_t)(16) << 27)) /* 0.342048241 */,
  /* 1833 */ ((uint32_t)0x057a0ca3 | ((uint32_t)(16) << 27)) /* 0.342297207 */,
  /* 1834 */ ((uint32_t)0x057b11be | ((uint32_t)(16) << 27)) /* 0.342546219 */,
  /* 1835 */ ((uint32_t)0x057c16e6 | ((uint32_t)(16) << 27)) /* 0.342795275 */,
  /* 1836 */ ((uint32_t)0x057d1c1a | ((uint32_t)(16) << 27)) /* 0.343044377 */,
  /* 1837 */ ((uint32_t)0x057e2159 | ((uint32_t)(16) << 27)) /* 0.343293524 */,
  /* 1838 */ ((uint32_t)0x057f26a6 | ((uint32_t)(16) << 27)) /* 0.343542717 */,
  /* 1839 */ ((uint32_t)0x05802bfe | ((uint32_t)(16) << 27)) /* 0.343791954 */,

  /* 1840 */ ((uint32_t)0x05813162 | ((uint32_t)(16) << 27)) /* 0.344041237 */,
  /* 1841 */ ((uint32_t)0x058236d2 | ((uint32_t)(16) << 27)) /* 0.344290564 */,
  /* 1842 */ ((uint32_t)0x05833c4f | ((uint32_t)(16) << 27)) /* 0.344539937 */,
  /* 1843 */ ((uint32_t)0x058441d8 | ((uint32_t)(16) << 27)) /* 0.344789356 */,
  /* 1844 */ ((uint32_t)0x0585476c | ((uint32_t)(16) << 27)) /* 0.345038819 */,
  /* 1845 */ ((uint32_t)0x05864d0d | ((uint32_t)(16) << 27)) /* 0.345288327 */,
  /* 1846 */ ((uint32_t)0x058752ba | ((uint32_t)(16) << 27)) /* 0.345537880 */,
  /* 1847 */ ((uint32_t)0x05885873 | ((uint32_t)(16) << 27)) /* 0.345787479 */,
  /* 1848 */ ((uint32_t)0x05895e39 | ((uint32_t)(16) << 27)) /* 0.346037122 */,
  /* 1849 */ ((uint32_t)0x058a640a | ((uint32_t)(16) << 27)) /* 0.346286811 */,
  /* 1850 */ ((uint32_t)0x058b69e7 | ((uint32_t)(16) << 27)) /* 0.346536545 */,
  /* 1851 */ ((uint32_t)0x058c6fd1 | ((uint32_t)(16) << 27)) /* 0.346786323 */,
  /* 1852 */ ((uint32_t)0x058d75c6 | ((uint32_t)(16) << 27)) /* 0.347036147 */,
  /* 1853 */ ((uint32_t)0x058e7bc8 | ((uint32_t)(16) << 27)) /* 0.347286015 */,
  /* 1854 */ ((uint32_t)0x058f81d5 | ((uint32_t)(16) << 27)) /* 0.347535929 */,
  /* 1855 */ ((uint32_t)0x059087ef | ((uint32_t)(16) << 27)) /* 0.347785887 */,

  /* 1856 */ ((uint32_t)0x05918e15 | ((uint32_t)(16) << 27)) /* 0.348035890 */,
  /* 1857 */ ((uint32_t)0x05929447 | ((uint32_t)(16) << 27)) /* 0.348285939 */,
  /* 1858 */ ((uint32_t)0x05939a84 | ((uint32_t)(16) << 27)) /* 0.348536032 */,
  /* 1859 */ ((uint32_t)0x0594a0ce | ((uint32_t)(16) << 27)) /* 0.348786170 */,
  /* 1860 */ ((uint32_t)0x0595a724 | ((uint32_t)(16) << 27)) /* 0.349036353 */,
  /* 1861 */ ((uint32_t)0x0596ad86 | ((uint32_t)(16) << 27)) /* 0.349286580 */,
  /* 1862 */ ((uint32_t)0x0597b3f4 | ((uint32_t)(16) << 27)) /* 0.349536853 */,
  /* 1863 */ ((uint32_t)0x0598ba6e | ((uint32_t)(16) << 27)) /* 0.349787170 */,
  /* 1864 */ ((uint32_t)0x0599c0f4 | ((uint32_t)(16) << 27)) /* 0.350037532 */,
  /* 1865 */ ((uint32_t)0x059ac786 | ((uint32_t)(16) << 27)) /* 0.350287939 */,
  /* 1866 */ ((uint32_t)0x059bce25 | ((uint32_t)(16) << 27)) /* 0.350538391 */,
  /* 1867 */ ((uint32_t)0x059cd4cf | ((uint32_t)(16) << 27)) /* 0.350788887 */,
  /* 1868 */ ((uint32_t)0x059ddb85 | ((uint32_t)(16) << 27)) /* 0.351039428 */,
  /* 1869 */ ((uint32_t)0x059ee247 | ((uint32_t)(16) << 27)) /* 0.351290014 */,
  /* 1870 */ ((uint32_t)0x059fe915 | ((uint32_t)(16) << 27)) /* 0.351540645 */,
  /* 1871 */ ((uint32_t)0x05a0efef | ((uint32_t)(16) << 27)) /* 0.351791320 */,

  /* 1872 */ ((uint32_t)0x05a1f6d5 | ((uint32_t)(16) << 27)) /* 0.352042040 */,
  /* 1873 */ ((uint32_t)0x05a2fdc7 | ((uint32_t)(16) << 27)) /* 0.352292804 */,
  /* 1874 */ ((uint32_t)0x05a404c5 | ((uint32_t)(16) << 27)) /* 0.352543613 */,
  /* 1875 */ ((uint32_t)0x05a50bcf | ((uint32_t)(16) << 27)) /* 0.352794467 */,
  /* 1876 */ ((uint32_t)0x05a612e5 | ((uint32_t)(16) << 27)) /* 0.353045365 */,
  /* 1877 */ ((uint32_t)0x05a71a07 | ((uint32_t)(16) << 27)) /* 0.353296308 */,
  /* 1878 */ ((uint32_t)0x05a82135 | ((uint32_t)(16) << 27)) /* 0.353547296 */,
  /* 1879 */ ((uint32_t)0x05a9286f | ((uint32_t)(16) << 27)) /* 0.353798328 */,
  /* 1880 */ ((uint32_t)0x05aa2fb5 | ((uint32_t)(16) << 27)) /* 0.354049405 */,
  /* 1881 */ ((uint32_t)0x05ab3707 | ((uint32_t)(16) << 27)) /* 0.354300526 */,
  /* 1882 */ ((uint32_t)0x05ac3e65 | ((uint32_t)(16) << 27)) /* 0.354551691 */,
  /* 1883 */ ((uint32_t)0x05ad45ce | ((uint32_t)(16) << 27)) /* 0.354802901 */,
  /* 1884 */ ((uint32_t)0x05ae4d44 | ((uint32_t)(16) << 27)) /* 0.355054156 */,
  /* 1885 */ ((uint32_t)0x05af54c6 | ((uint32_t)(16) << 27)) /* 0.355305455 */,
  /* 1886 */ ((uint32_t)0x05b05c53 | ((uint32_t)(16) << 27)) /* 0.355556799 */,
  /* 1887 */ ((uint32_t)0x05b163ed | ((uint32_t)(16) << 27)) /* 0.355808187 */,

  /* 1888 */ ((uint32_t)0x05b26b92 | ((uint32_t)(16) << 27)) /* 0.356059619 */,
  /* 1889 */ ((uint32_t)0x05b37343 | ((uint32_t)(16) << 27)) /* 0.356311096 */,
  /* 1890 */ ((uint32_t)0x05b47b00 | ((uint32_t)(16) << 27)) /* 0.356562617 */,
  /* 1891 */ ((uint32_t)0x05b582c9 | ((uint32_t)(16) << 27)) /* 0.356814182 */,
  /* 1892 */ ((uint32_t)0x05b68a9e | ((uint32_t)(16) << 27)) /* 0.357065792 */,
  /* 1893 */ ((uint32_t)0x05b7927f | ((uint32_t)(16) << 27)) /* 0.357317446 */,
  /* 1894 */ ((uint32_t)0x05b89a6c | ((uint32_t)(16) << 27)) /* 0.357569145 */,
  /* 1895 */ ((uint32_t)0x05b9a265 | ((uint32_t)(16) << 27)) /* 0.357820887 */,
  /* 1896 */ ((uint32_t)0x05baaa69 | ((uint32_t)(16) << 27)) /* 0.358072674 */,
  /* 1897 */ ((uint32_t)0x05bbb27a | ((uint32_t)(16) << 27)) /* 0.358324506 */,
  /* 1898 */ ((uint32_t)0x05bcba96 | ((uint32_t)(16) << 27)) /* 0.358576381 */,
  /* 1899 */ ((uint32_t)0x05bdc2be | ((uint32_t)(16) << 27)) /* 0.358828301 */,
  /* 1900 */ ((uint32_t)0x05becaf2 | ((uint32_t)(16) << 27)) /* 0.359080265 */,
  /* 1901 */ ((uint32_t)0x05bfd332 | ((uint32_t)(16) << 27)) /* 0.359332273 */,
  /* 1902 */ ((uint32_t)0x05c0db7e | ((uint32_t)(16) << 27)) /* 0.359584326 */,
  /* 1903 */ ((uint32_t)0x05c1e3d6 | ((uint32_t)(16) << 27)) /* 0.359836423 */,

  /* 1904 */ ((uint32_t)0x05c2ec39 | ((uint32_t)(16) << 27)) /* 0.360088563 */,
  /* 1905 */ ((uint32_t)0x05c3f4a9 | ((uint32_t)(16) << 27)) /* 0.360340748 */,
  /* 1906 */ ((uint32_t)0x05c4fd24 | ((uint32_t)(16) << 27)) /* 0.360592977 */,
  /* 1907 */ ((uint32_t)0x05c605ab | ((uint32_t)(16) << 27)) /* 0.360845251 */,
  /* 1908 */ ((uint32_t)0x05c70e3e | ((uint32_t)(16) << 27)) /* 0.361097568 */,
  /* 1909 */ ((uint32_t)0x05c816dd | ((uint32_t)(16) << 27)) /* 0.361349929 */,
  /* 1910 */ ((uint32_t)0x05c91f87 | ((uint32_t)(16) << 27)) /* 0.361602335 */,
  /* 1911 */ ((uint32_t)0x05ca283e | ((uint32_t)(16) << 27)) /* 0.361854784 */,
  /* 1912 */ ((uint32_t)0x05cb3100 | ((uint32_t)(16) << 27)) /* 0.362107278 */,
  /* 1913 */ ((uint32_t)0x05cc39ce | ((uint32_t)(16) << 27)) /* 0.362359815 */,
  /* 1914 */ ((uint32_t)0x05cd42a8 | ((uint32_t)(16) << 27)) /* 0.362612397 */,
  /* 1915 */ ((uint32_t)0x05ce4b8d | ((uint32_t)(16) << 27)) /* 0.362865022 */,
  /* 1916 */ ((uint32_t)0x05cf547f | ((uint32_t)(16) << 27)) /* 0.363117692 */,
  /* 1917 */ ((uint32_t)0x05d05d7c | ((uint32_t)(16) << 27)) /* 0.363370405 */,
  /* 1918 */ ((uint32_t)0x05d16685 | ((uint32_t)(16) << 27)) /* 0.363623163 */,
  /* 1919 */ ((uint32_t)0x05d26f9a | ((uint32_t)(16) << 27)) /* 0.363875964 */,

  /* 1920 */ ((uint32_t)0x05d378bb | ((uint32_t)(16) << 27)) /* 0.364128809 */,
  /* 1921 */ ((uint32_t)0x05d481e7 | ((uint32_t)(16) << 27)) /* 0.364381698 */,
  /* 1922 */ ((uint32_t)0x05d58b1f | ((uint32_t)(16) << 27)) /* 0.364634632 */,
  /* 1923 */ ((uint32_t)0x05d69463 | ((uint32_t)(16) << 27)) /* 0.364887608 */,
  /* 1924 */ ((uint32_t)0x05d79db3 | ((uint32_t)(16) << 27)) /* 0.365140629 */,
  /* 1925 */ ((uint32_t)0x05d8a70f | ((uint32_t)(16) << 27)) /* 0.365393694 */,
  /* 1926 */ ((uint32_t)0x05d9b076 | ((uint32_t)(16) << 27)) /* 0.365646802 */,
  /* 1927 */ ((uint32_t)0x05dab9e9 | ((uint32_t)(16) << 27)) /* 0.365899955 */,
  /* 1928 */ ((uint32_t)0x05dbc368 | ((uint32_t)(16) << 27)) /* 0.366153151 */,
  /* 1929 */ ((uint32_t)0x05dcccf2 | ((uint32_t)(16) << 27)) /* 0.366406390 */,
  /* 1930 */ ((uint32_t)0x05ddd689 | ((uint32_t)(16) << 27)) /* 0.366659674 */,
  /* 1931 */ ((uint32_t)0x05dee02b | ((uint32_t)(16) << 27)) /* 0.366913001 */,
  /* 1932 */ ((uint32_t)0x05dfe9d8 | ((uint32_t)(16) << 27)) /* 0.367166372 */,
  /* 1933 */ ((uint32_t)0x05e0f392 | ((uint32_t)(16) << 27)) /* 0.367419787 */,
  /* 1934 */ ((uint32_t)0x05e1fd57 | ((uint32_t)(16) << 27)) /* 0.367673246 */,
  /* 1935 */ ((uint32_t)0x05e30728 | ((uint32_t)(16) << 27)) /* 0.367926748 */,

  /* 1936 */ ((uint32_t)0x05e41105 | ((uint32_t)(16) << 27)) /* 0.368180294 */,
  /* 1937 */ ((uint32_t)0x05e51aed | ((uint32_t)(16) << 27)) /* 0.368433883 */,
  /* 1938 */ ((uint32_t)0x05e624e1 | ((uint32_t)(16) << 27)) /* 0.368687517 */,
  /* 1939 */ ((uint32_t)0x05e72ee1 | ((uint32_t)(16) << 27)) /* 0.368941193 */,
  /* 1940 */ ((uint32_t)0x05e838ed | ((uint32_t)(16) << 27)) /* 0.369194914 */,
  /* 1941 */ ((uint32_t)0x05e94304 | ((uint32_t)(16) << 27)) /* 0.369448678 */,
  /* 1942 */ ((uint32_t)0x05ea4d27 | ((uint32_t)(16) << 27)) /* 0.369702485 */,
  /* 1943 */ ((uint32_t)0x05eb5756 | ((uint32_t)(16) << 27)) /* 0.369956336 */,
  /* 1944 */ ((uint32_t)0x05ec6190 | ((uint32_t)(16) << 27)) /* 0.370210231 */,
  /* 1945 */ ((uint32_t)0x05ed6bd6 | ((uint32_t)(16) << 27)) /* 0.370464169 */,
  /* 1946 */ ((uint32_t)0x05ee7628 | ((uint32_t)(16) << 27)) /* 0.370718151 */,
  /* 1947 */ ((uint32_t)0x05ef8085 | ((uint32_t)(16) << 27)) /* 0.370972177 */,
  /* 1948 */ ((uint32_t)0x05f08aee | ((uint32_t)(16) << 27)) /* 0.371226245 */,
  /* 1949 */ ((uint32_t)0x05f19563 | ((uint32_t)(16) << 27)) /* 0.371480358 */,
  /* 1950 */ ((uint32_t)0x05f29fe3 | ((uint32_t)(16) << 27)) /* 0.371734513 */,
  /* 1951 */ ((uint32_t)0x05f3aa6f | ((uint32_t)(16) << 27)) /* 0.371988712 */,

  /* 1952 */ ((uint32_t)0x05f4b507 | ((uint32_t)(16) << 27)) /* 0.372242955 */,
  /* 1953 */ ((uint32_t)0x05f5bfab | ((uint32_t)(16) << 27)) /* 0.372497241 */,
  /* 1954 */ ((uint32_t)0x05f6ca5a | ((uint32_t)(16) << 27)) /* 0.372751570 */,
  /* 1955 */ ((uint32_t)0x05f7d514 | ((uint32_t)(16) << 27)) /* 0.373005943 */,
  /* 1956 */ ((uint32_t)0x05f8dfdb | ((uint32_t)(16) << 27)) /* 0.373260359 */,
  /* 1957 */ ((uint32_t)0x05f9eaad | ((uint32_t)(16) << 27)) /* 0.373514819 */,
  /* 1958 */ ((uint32_t)0x05faf58a | ((uint32_t)(16) << 27)) /* 0.373769322 */,
  /* 1959 */ ((uint32_t)0x05fc0073 | ((uint32_t)(16) << 27)) /* 0.374023868 */,
  /* 1960 */ ((uint32_t)0x05fd0b68 | ((uint32_t)(16) << 27)) /* 0.374278458 */,
  /* 1961 */ ((uint32_t)0x05fe1669 | ((uint32_t)(16) << 27)) /* 0.374533091 */,
  /* 1962 */ ((uint32_t)0x05ff2175 | ((uint32_t)(16) << 27)) /* 0.374787767 */,
  /* 1963 */ ((uint32_t)0x06002c8d | ((uint32_t)(16) << 27)) /* 0.375042486 */,
  /* 1964 */ ((uint32_t)0x060137b0 | ((uint32_t)(16) << 27)) /* 0.375297249 */,
  /* 1965 */ ((uint32_t)0x060242df | ((uint32_t)(16) << 27)) /* 0.375552055 */,
  /* 1966 */ ((uint32_t)0x06034e19 | ((uint32_t)(16) << 27)) /* 0.375806904 */,
  /* 1967 */ ((uint32_t)0x0604595f | ((uint32_t)(16) << 27)) /* 0.376061796 */,

  /* 1968 */ ((uint32_t)0x060564b1 | ((uint32_t)(16) << 27)) /* 0.376316732 */,
  /* 1969 */ ((uint32_t)0x0606700f | ((uint32_t)(16) << 27)) /* 0.376571710 */,
  /* 1970 */ ((uint32_t)0x06077b77 | ((uint32_t)(16) << 27)) /* 0.376826732 */,
  /* 1971 */ ((uint32_t)0x060886ec | ((uint32_t)(16) << 27)) /* 0.377081797 */,
  /* 1972 */ ((uint32_t)0x0609926c | ((uint32_t)(16) << 27)) /* 0.377336905 */,
  /* 1973 */ ((uint32_t)0x060a9df8 | ((uint32_t)(16) << 27)) /* 0.377592057 */,
  /* 1974 */ ((uint32_t)0x060ba98f | ((uint32_t)(16) << 27)) /* 0.377847251 */,
  /* 1975 */ ((uint32_t)0x060cb532 | ((uint32_t)(16) << 27)) /* 0.378102489 */,
  /* 1976 */ ((uint32_t)0x060dc0e0 | ((uint32_t)(16) << 27)) /* 0.378357769 */,
  /* 1977 */ ((uint32_t)0x060ecc9a | ((uint32_t)(16) << 27)) /* 0.378613093 */,
  /* 1978 */ ((uint32_t)0x060fd860 | ((uint32_t)(16) << 27)) /* 0.378868460 */,
  /* 1979 */ ((uint32_t)0x0610e431 | ((uint32_t)(16) << 27)) /* 0.379123870 */,
  /* 1980 */ ((uint32_t)0x0611f00d | ((uint32_t)(16) << 27)) /* 0.379379322 */,
  /* 1981 */ ((uint32_t)0x0612fbf5 | ((uint32_t)(16) << 27)) /* 0.379634818 */,
  /* 1982 */ ((uint32_t)0x061407e9 | ((uint32_t)(16) << 27)) /* 0.379890357 */,
  /* 1983 */ ((uint32_t)0x061513e8 | ((uint32_t)(16) << 27)) /* 0.380145939 */,

  /* 1984 */ ((uint32_t)0x06161ff3 | ((uint32_t)(16) << 27)) /* 0.380401563 */,
  /* 1985 */ ((uint32_t)0x06172c09 | ((uint32_t)(16) << 27)) /* 0.380657231 */,
  /* 1986 */ ((uint32_t)0x0618382b | ((uint32_t)(16) << 27)) /* 0.380912942 */,
  /* 1987 */ ((uint32_t)0x06194458 | ((uint32_t)(16) << 27)) /* 0.381168695 */,
  /* 1988 */ ((uint32_t)0x061a5091 | ((uint32_t)(16) << 27)) /* 0.381424492 */,
  /* 1989 */ ((uint32_t)0x061b5cd5 | ((uint32_t)(16) << 27)) /* 0.381680331 */,
  /* 1990 */ ((uint32_t)0x061c6925 | ((uint32_t)(16) << 27)) /* 0.381936213 */,
  /* 1991 */ ((uint32_t)0x061d7581 | ((uint32_t)(16) << 27)) /* 0.382192138 */,
  /* 1992 */ ((uint32_t)0x061e81e8 | ((uint32_t)(16) << 27)) /* 0.382448106 */,
  /* 1993 */ ((uint32_t)0x061f8e5a | ((uint32_t)(16) << 27)) /* 0.382704117 */,
  /* 1994 */ ((uint32_t)0x06209ad8 | ((uint32_t)(16) << 27)) /* 0.382960171 */,
  /* 1995 */ ((uint32_t)0x0621a761 | ((uint32_t)(16) << 27)) /* 0.383216267 */,
  /* 1996 */ ((uint32_t)0x0622b3f6 | ((uint32_t)(16) << 27)) /* 0.383472406 */,
  /* 1997 */ ((uint32_t)0x0623c096 | ((uint32_t)(16) << 27)) /* 0.383728588 */,
  /* 1998 */ ((uint32_t)0x0624cd42 | ((uint32_t)(16) << 27)) /* 0.383984813 */,
  /* 1999 */ ((uint32_t)0x0625d9f9 | ((uint32_t)(16) << 27)) /* 0.384241080 */,

  /* 2000 */ ((uint32_t)0x0626e6bc | ((uint32_t)(16) << 27)) /* 0.384497391 */,
  /* 2001 */ ((uint32_t)0x0627f38a | ((uint32_t)(16) << 27)) /* 0.384753744 */,
  /* 2002 */ ((uint32_t)0x06290064 | ((uint32_t)(16) << 27)) /* 0.385010139 */,
  /* 2003 */ ((uint32_t)0x062a0d49 | ((uint32_t)(16) << 27)) /* 0.385266578 */,
  /* 2004 */ ((uint32_t)0x062b1a3a | ((uint32_t)(16) << 27)) /* 0.385523059 */,
  /* 2005 */ ((uint32_t)0x062c2736 | ((uint32_t)(16) << 27)) /* 0.385779582 */,
  /* 2006 */ ((uint32_t)0x062d343d | ((uint32_t)(16) << 27)) /* 0.386036149 */,
  /* 2007 */ ((uint32_t)0x062e4150 | ((uint32_t)(16) << 27)) /* 0.386292758 */,
  /* 2008 */ ((uint32_t)0x062f4e6f | ((uint32_t)(16) << 27)) /* 0.386549409 */,
  /* 2009 */ ((uint32_t)0x06305b99 | ((uint32_t)(16) << 27)) /* 0.386806104 */,
  /* 2010 */ ((uint32_t)0x063168ce | ((uint32_t)(16) << 27)) /* 0.387062840 */,
  /* 2011 */ ((uint32_t)0x0632760f | ((uint32_t)(16) << 27)) /* 0.387319620 */,
  /* 2012 */ ((uint32_t)0x0633835b | ((uint32_t)(16) << 27)) /* 0.387576442 */,
  /* 2013 */ ((uint32_t)0x063490b2 | ((uint32_t)(16) << 27)) /* 0.387833306 */,
  /* 2014 */ ((uint32_t)0x06359e15 | ((uint32_t)(16) << 27)) /* 0.388090213 */,
  /* 2015 */ ((uint32_t)0x0636ab83 | ((uint32_t)(16) << 27)) /* 0.388347163 */,

  /* 2016 */ ((uint32_t)0x0637b8fd | ((uint32_t)(16) << 27)) /* 0.388604155 */,
  /* 2017 */ ((uint32_t)0x0638c682 | ((uint32_t)(16) << 27)) /* 0.388861190 */,
  /* 2018 */ ((uint32_t)0x0639d413 | ((uint32_t)(16) << 27)) /* 0.389118267 */,
  /* 2019 */ ((uint32_t)0x063ae1af | ((uint32_t)(16) << 27)) /* 0.389375386 */,
  /* 2020 */ ((uint32_t)0x063bef56 | ((uint32_t)(16) << 27)) /* 0.389632548 */,
  /* 2021 */ ((uint32_t)0x063cfd09 | ((uint32_t)(16) << 27)) /* 0.389889752 */,
  /* 2022 */ ((uint32_t)0x063e0ac7 | ((uint32_t)(16) << 27)) /* 0.390146999 */,
  /* 2023 */ ((uint32_t)0x063f1891 | ((uint32_t)(16) << 27)) /* 0.390404289 */,
  /* 2024 */ ((uint32_t)0x06402666 | ((uint32_t)(16) << 27)) /* 0.390661620 */,
  /* 2025 */ ((uint32_t)0x06413446 | ((uint32_t)(16) << 27)) /* 0.390918994 */,
  /* 2026 */ ((uint32_t)0x06424232 | ((uint32_t)(16) << 27)) /* 0.391176411 */,
  /* 2027 */ ((uint32_t)0x06435029 | ((uint32_t)(16) << 27)) /* 0.391433869 */,
  /* 2028 */ ((uint32_t)0x06445e2b | ((uint32_t)(16) << 27)) /* 0.391691371 */,
  /* 2029 */ ((uint32_t)0x06456c39 | ((uint32_t)(16) << 27)) /* 0.391948914 */,
  /* 2030 */ ((uint32_t)0x06467a52 | ((uint32_t)(16) << 27)) /* 0.392206500 */,
  /* 2031 */ ((uint32_t)0x06478877 | ((uint32_t)(16) << 27)) /* 0.392464128 */,

  /* 2032 */ ((uint32_t)0x064896a7 | ((uint32_t)(16) << 27)) /* 0.392721798 */,
  /* 2033 */ ((uint32_t)0x0649a4e2 | ((uint32_t)(16) << 27)) /* 0.392979511 */,
  /* 2034 */ ((uint32_t)0x064ab328 | ((uint32_t)(16) << 27)) /* 0.393237266 */,
  /* 2035 */ ((uint32_t)0x064bc17a | ((uint32_t)(16) << 27)) /* 0.393495063 */,
  /* 2036 */ ((uint32_t)0x064ccfd8 | ((uint32_t)(16) << 27)) /* 0.393752902 */,
  /* 2037 */ ((uint32_t)0x064dde40 | ((uint32_t)(16) << 27)) /* 0.394010784 */,
  /* 2038 */ ((uint32_t)0x064eecb4 | ((uint32_t)(16) << 27)) /* 0.394268707 */,
  /* 2039 */ ((uint32_t)0x064ffb33 | ((uint32_t)(16) << 27)) /* 0.394526673 */,
  /* 2040 */ ((uint32_t)0x065109be | ((uint32_t)(16) << 27)) /* 0.394784681 */,
  /* 2041 */ ((uint32_t)0x06521854 | ((uint32_t)(16) << 27)) /* 0.395042732 */,
  /* 2042 */ ((uint32_t)0x065326f5 | ((uint32_t)(16) << 27)) /* 0.395300824 */,
  /* 2043 */ ((uint32_t)0x065435a1 | ((uint32_t)(16) << 27)) /* 0.395558959 */,
  /* 2044 */ ((uint32_t)0x06554459 | ((uint32_t)(16) << 27)) /* 0.395817135 */,
  /* 2045 */ ((uint32_t)0x0656531c | ((uint32_t)(16) << 27)) /* 0.396075354 */,
  /* 2046 */ ((uint32_t)0x065761ea | ((uint32_t)(16) << 27)) /* 0.396333615 */,
  /* 2047 */ ((uint32_t)0x065870c4 | ((uint32_t)(16) << 27)) /* 0.396591918 */,

  /* 2048 */ ((uint32_t)0x06597fa9 | ((uint32_t)(16) << 27)) /* 0.396850263 */,
  /* 2049 */ ((uint32_t)0x065a8e99 | ((uint32_t)(16) << 27)) /* 0.397108650 */,
  /* 2050 */ ((uint32_t)0x065b9d95 | ((uint32_t)(16) << 27)) /* 0.397367079 */,
  /* 2051 */ ((uint32_t)0x065cac9c | ((uint32_t)(16) << 27)) /* 0.397625550 */,
  /* 2052 */ ((uint32_t)0x065dbbae | ((uint32_t)(16) << 27)) /* 0.397884063 */,
  /* 2053 */ ((uint32_t)0x065ecacb | ((uint32_t)(16) << 27)) /* 0.398142619 */,
  /* 2054 */ ((uint32_t)0x065fd9f4 | ((uint32_t)(16) << 27)) /* 0.398401216 */,
  /* 2055 */ ((uint32_t)0x0660e928 | ((uint32_t)(16) << 27)) /* 0.398659855 */,
  /* 2056 */ ((uint32_t)0x0661f867 | ((uint32_t)(16) << 27)) /* 0.398918536 */,
  /* 2057 */ ((uint32_t)0x066307b1 | ((uint32_t)(16) << 27)) /* 0.399177259 */,
  /* 2058 */ ((uint32_t)0x06641707 | ((uint32_t)(16) << 27)) /* 0.399436024 */,
  /* 2059 */ ((uint32_t)0x06652668 | ((uint32_t)(16) << 27)) /* 0.399694831 */,
  /* 2060 */ ((uint32_t)0x066635d4 | ((uint32_t)(16) << 27)) /* 0.399953679 */,
  /* 2061 */ ((uint32_t)0x0667454c | ((uint32_t)(16) << 27)) /* 0.400212570 */,
  /* 2062 */ ((uint32_t)0x066854ce | ((uint32_t)(16) << 27)) /* 0.400471503 */,
  /* 2063 */ ((uint32_t)0x0669645c | ((uint32_t)(16) << 27)) /* 0.400730477 */,

  /* 2064 */ ((uint32_t)0x066a73f5 | ((uint32_t)(16) << 27)) /* 0.400989493 */,
  /* 2065 */ ((uint32_t)0x066b839a | ((uint32_t)(16) << 27)) /* 0.401248551 */,
  /* 2066 */ ((uint32_t)0x066c9349 | ((uint32_t)(16) << 27)) /* 0.401507651 */,
  /* 2067 */ ((uint32_t)0x066da304 | ((uint32_t)(16) << 27)) /* 0.401766793 */,
  /* 2068 */ ((uint32_t)0x066eb2ca | ((uint32_t)(16) << 27)) /* 0.402025976 */,
  /* 2069 */ ((uint32_t)0x066fc29b | ((uint32_t)(16) << 27)) /* 0.402285202 */,
  /* 2070 */ ((uint32_t)0x0670d278 | ((uint32_t)(16) << 27)) /* 0.402544469 */,
  /* 2071 */ ((uint32_t)0x0671e25f | ((uint32_t)(16) << 27)) /* 0.402803777 */,
  /* 2072 */ ((uint32_t)0x0672f252 | ((uint32_t)(16) << 27)) /* 0.403063128 */,
  /* 2073 */ ((uint32_t)0x06740250 | ((uint32_t)(16) << 27)) /* 0.403322520 */,
  /* 2074 */ ((uint32_t)0x0675125a | ((uint32_t)(16) << 27)) /* 0.403581954 */,
  /* 2075 */ ((uint32_t)0x0676226e | ((uint32_t)(16) << 27)) /* 0.403841430 */,
  /* 2076 */ ((uint32_t)0x0677328e | ((uint32_t)(16) << 27)) /* 0.404100947 */,
  /* 2077 */ ((uint32_t)0x067842b9 | ((uint32_t)(16) << 27)) /* 0.404360506 */,
  /* 2078 */ ((uint32_t)0x067952ef | ((uint32_t)(16) << 27)) /* 0.404620107 */,
  /* 2079 */ ((uint32_t)0x067a6330 | ((uint32_t)(16) << 27)) /* 0.404879749 */,

  /* 2080 */ ((uint32_t)0x067b737c | ((uint32_t)(16) << 27)) /* 0.405139433 */,
  /* 2081 */ ((uint32_t)0x067c83d4 | ((uint32_t)(16) << 27)) /* 0.405399159 */,
  /* 2082 */ ((uint32_t)0x067d9436 | ((uint32_t)(16) << 27)) /* 0.405658926 */,
  /* 2083 */ ((uint32_t)0x067ea4a4 | ((uint32_t)(16) << 27)) /* 0.405918735 */,
  /* 2084 */ ((uint32_t)0x067fb51d | ((uint32_t)(16) << 27)) /* 0.406178585 */,
  /* 2085 */ ((uint32_t)0x0680c5a2 | ((uint32_t)(16) << 27)) /* 0.406438477 */,
  /* 2086 */ ((uint32_t)0x0681d631 | ((uint32_t)(16) << 27)) /* 0.406698410 */,
  /* 2087 */ ((uint32_t)0x0682e6cb | ((uint32_t)(16) << 27)) /* 0.406958385 */,
  /* 2088 */ ((uint32_t)0x0683f771 | ((uint32_t)(16) << 27)) /* 0.407218402 */,
  /* 2089 */ ((uint32_t)0x06850822 | ((uint32_t)(16) << 27)) /* 0.407478460 */,
  /* 2090 */ ((uint32_t)0x068618de | ((uint32_t)(16) << 27)) /* 0.407738559 */,
  /* 2091 */ ((uint32_t)0x068729a5 | ((uint32_t)(16) << 27)) /* 0.407998700 */,
  /* 2092 */ ((uint32_t)0x06883a77 | ((uint32_t)(16) << 27)) /* 0.408258883 */,
  /* 2093 */ ((uint32_t)0x06894b55 | ((uint32_t)(16) << 27)) /* 0.408519107 */,
  /* 2094 */ ((uint32_t)0x068a5c3d | ((uint32_t)(16) << 27)) /* 0.408779372 */,
  /* 2095 */ ((uint32_t)0x068b6d31 | ((uint32_t)(16) << 27)) /* 0.409039679 */,

  /* 2096 */ ((uint32_t)0x068c7e2f | ((uint32_t)(16) << 27)) /* 0.409300027 */,
  /* 2097 */ ((uint32_t)0x068d8f39 | ((uint32_t)(16) << 27)) /* 0.409560417 */,
  /* 2098 */ ((uint32_t)0x068ea04e | ((uint32_t)(16) << 27)) /* 0.409820848 */,
  /* 2099 */ ((uint32_t)0x068fb16e | ((uint32_t)(16) << 27)) /* 0.410081321 */,
  /* 2100 */ ((uint32_t)0x0690c299 | ((uint32_t)(16) << 27)) /* 0.410341834 */,
  /* 2101 */ ((uint32_t)0x0691d3cf | ((uint32_t)(16) << 27)) /* 0.410602390 */,
  /* 2102 */ ((uint32_t)0x0692e511 | ((uint32_t)(16) << 27)) /* 0.410862986 */,
  /* 2103 */ ((uint32_t)0x0693f65d | ((uint32_t)(16) << 27)) /* 0.411123624 */,
  /* 2104 */ ((uint32_t)0x069507b5 | ((uint32_t)(16) << 27)) /* 0.411384303 */,
  /* 2105 */ ((uint32_t)0x06961917 | ((uint32_t)(16) << 27)) /* 0.411645024 */,
  /* 2106 */ ((uint32_t)0x06972a85 | ((uint32_t)(16) << 27)) /* 0.411905785 */,
  /* 2107 */ ((uint32_t)0x06983bfe | ((uint32_t)(16) << 27)) /* 0.412166588 */,
  /* 2108 */ ((uint32_t)0x06994d82 | ((uint32_t)(16) << 27)) /* 0.412427433 */,
  /* 2109 */ ((uint32_t)0x069a5f11 | ((uint32_t)(16) << 27)) /* 0.412688318 */,
  /* 2110 */ ((uint32_t)0x069b70ab | ((uint32_t)(16) << 27)) /* 0.412949245 */,
  /* 2111 */ ((uint32_t)0x069c8250 | ((uint32_t)(16) << 27)) /* 0.413210213 */,

  /* 2112 */ ((uint32_t)0x069d9400 | ((uint32_t)(16) << 27)) /* 0.413471222 */,
  /* 2113 */ ((uint32_t)0x069ea5bb | ((uint32_t)(16) << 27)) /* 0.413732273 */,
  /* 2114 */ ((uint32_t)0x069fb781 | ((uint32_t)(16) << 27)) /* 0.413993364 */,
  /* 2115 */ ((uint32_t)0x06a0c953 | ((uint32_t)(16) << 27)) /* 0.414254497 */,
  /* 2116 */ ((uint32_t)0x06a1db2f | ((uint32_t)(16) << 27)) /* 0.414515671 */,
  /* 2117 */ ((uint32_t)0x06a2ed16 | ((uint32_t)(16) << 27)) /* 0.414776886 */,
  /* 2118 */ ((uint32_t)0x06a3ff09 | ((uint32_t)(16) << 27)) /* 0.415038142 */,
  /* 2119 */ ((uint32_t)0x06a51106 | ((uint32_t)(16) << 27)) /* 0.415299440 */,
  /* 2120 */ ((uint32_t)0x06a6230f | ((uint32_t)(16) << 27)) /* 0.415560778 */,
  /* 2121 */ ((uint32_t)0x06a73522 | ((uint32_t)(16) << 27)) /* 0.415822157 */,
  /* 2122 */ ((uint32_t)0x06a84741 | ((uint32_t)(16) << 27)) /* 0.416083578 */,
  /* 2123 */ ((uint32_t)0x06a9596a | ((uint32_t)(16) << 27)) /* 0.416345040 */,
  /* 2124 */ ((uint32_t)0x06aa6b9f | ((uint32_t)(16) << 27)) /* 0.416606542 */,
  /* 2125 */ ((uint32_t)0x06ab7ddf | ((uint32_t)(16) << 27)) /* 0.416868086 */,
  /* 2126 */ ((uint32_t)0x06ac9029 | ((uint32_t)(16) << 27)) /* 0.417129671 */,
  /* 2127 */ ((uint32_t)0x06ada27f | ((uint32_t)(16) << 27)) /* 0.417391297 */,

  /* 2128 */ ((uint32_t)0x06aeb4e0 | ((uint32_t)(16) << 27)) /* 0.417652964 */,
  /* 2129 */ ((uint32_t)0x06afc74b | ((uint32_t)(16) << 27)) /* 0.417914672 */,
  /* 2130 */ ((uint32_t)0x06b0d9c2 | ((uint32_t)(16) << 27)) /* 0.418176420 */,
  /* 2131 */ ((uint32_t)0x06b1ec43 | ((uint32_t)(16) << 27)) /* 0.418438210 */,
  /* 2132 */ ((uint32_t)0x06b2fed0 | ((uint32_t)(16) << 27)) /* 0.418700041 */,
  /* 2133 */ ((uint32_t)0x06b41168 | ((uint32_t)(16) << 27)) /* 0.418961912 */,
  /* 2134 */ ((uint32_t)0x06b5240a | ((uint32_t)(16) << 27)) /* 0.419223825 */,
  /* 2135 */ ((uint32_t)0x06b636b8 | ((uint32_t)(16) << 27)) /* 0.419485778 */,
  /* 2136 */ ((uint32_t)0x06b74971 | ((uint32_t)(16) << 27)) /* 0.419747773 */,
  /* 2137 */ ((uint32_t)0x06b85c34 | ((uint32_t)(16) << 27)) /* 0.420009808 */,
  /* 2138 */ ((uint32_t)0x06b96f03 | ((uint32_t)(16) << 27)) /* 0.420271884 */,
  /* 2139 */ ((uint32_t)0x06ba81dc | ((uint32_t)(16) << 27)) /* 0.420534001 */,
  /* 2140 */ ((uint32_t)0x06bb94c1 | ((uint32_t)(16) << 27)) /* 0.420796159 */,
  /* 2141 */ ((uint32_t)0x06bca7b0 | ((uint32_t)(16) << 27)) /* 0.421058358 */,
  /* 2142 */ ((uint32_t)0x06bdbaaa | ((uint32_t)(16) << 27)) /* 0.421320597 */,
  /* 2143 */ ((uint32_t)0x06becdb0 | ((uint32_t)(16) << 27)) /* 0.421582878 */,

  /* 2144 */ ((uint32_t)0x06bfe0c0 | ((uint32_t)(16) << 27)) /* 0.421845199 */,
  /* 2145 */ ((uint32_t)0x06c0f3db | ((uint32_t)(16) << 27)) /* 0.422107561 */,
  /* 2146 */ ((uint32_t)0x06c20702 | ((uint32_t)(16) << 27)) /* 0.422369964 */,
  /* 2147 */ ((uint32_t)0x06c31a33 | ((uint32_t)(16) << 27)) /* 0.422632407 */,
  /* 2148 */ ((uint32_t)0x06c42d6f | ((uint32_t)(16) << 27)) /* 0.422894891 */,
  /* 2149 */ ((uint32_t)0x06c540b6 | ((uint32_t)(16) << 27)) /* 0.423157416 */,
  /* 2150 */ ((uint32_t)0x06c65408 | ((uint32_t)(16) << 27)) /* 0.423419982 */,
  /* 2151 */ ((uint32_t)0x06c76765 | ((uint32_t)(16) << 27)) /* 0.423682588 */,
  /* 2152 */ ((uint32_t)0x06c87acc | ((uint32_t)(16) << 27)) /* 0.423945235 */,
  /* 2153 */ ((uint32_t)0x06c98e3f | ((uint32_t)(16) << 27)) /* 0.424207923 */,
  /* 2154 */ ((uint32_t)0x06caa1bd | ((uint32_t)(16) << 27)) /* 0.424470652 */,
  /* 2155 */ ((uint32_t)0x06cbb545 | ((uint32_t)(16) << 27)) /* 0.424733421 */,
  /* 2156 */ ((uint32_t)0x06ccc8d9 | ((uint32_t)(16) << 27)) /* 0.424996230 */,
  /* 2157 */ ((uint32_t)0x06cddc77 | ((uint32_t)(16) << 27)) /* 0.425259081 */,
  /* 2158 */ ((uint32_t)0x06cef020 | ((uint32_t)(16) << 27)) /* 0.425521972 */,
  /* 2159 */ ((uint32_t)0x06d003d4 | ((uint32_t)(16) << 27)) /* 0.425784903 */,

  /* 2160 */ ((uint32_t)0x06d11794 | ((uint32_t)(16) << 27)) /* 0.426047876 */,
  /* 2161 */ ((uint32_t)0x06d22b5e | ((uint32_t)(16) << 27)) /* 0.426310889 */,
  /* 2162 */ ((uint32_t)0x06d33f32 | ((uint32_t)(16) << 27)) /* 0.426573942 */,
  /* 2163 */ ((uint32_t)0x06d45312 | ((uint32_t)(16) << 27)) /* 0.426837036 */,
  /* 2164 */ ((uint32_t)0x06d566fd | ((uint32_t)(16) << 27)) /* 0.427100170 */,
  /* 2165 */ ((uint32_t)0x06d67af2 | ((uint32_t)(16) << 27)) /* 0.427363345 */,
  /* 2166 */ ((uint32_t)0x06d78ef3 | ((uint32_t)(16) << 27)) /* 0.427626561 */,
  /* 2167 */ ((uint32_t)0x06d8a2fe | ((uint32_t)(16) << 27)) /* 0.427889817 */,
  /* 2168 */ ((uint32_t)0x06d9b714 | ((uint32_t)(16) << 27)) /* 0.428153114 */,
  /* 2169 */ ((uint32_t)0x06dacb35 | ((uint32_t)(16) << 27)) /* 0.428416451 */,
  /* 2170 */ ((uint32_t)0x06dbdf61 | ((uint32_t)(16) << 27)) /* 0.428679828 */,
  /* 2171 */ ((uint32_t)0x06dcf398 | ((uint32_t)(16) << 27)) /* 0.428943246 */,
  /* 2172 */ ((uint32_t)0x06de07d9 | ((uint32_t)(16) << 27)) /* 0.429206704 */,
  /* 2173 */ ((uint32_t)0x06df1c26 | ((uint32_t)(16) << 27)) /* 0.429470203 */,
  /* 2174 */ ((uint32_t)0x06e0307d | ((uint32_t)(16) << 27)) /* 0.429733743 */,
  /* 2175 */ ((uint32_t)0x06e144df | ((uint32_t)(16) << 27)) /* 0.429997322 */,

  /* 2176 */ ((uint32_t)0x06e2594c | ((uint32_t)(16) << 27)) /* 0.430260942 */,
  /* 2177 */ ((uint32_t)0x06e36dc4 | ((uint32_t)(16) << 27)) /* 0.430524603 */,
  /* 2178 */ ((uint32_t)0x06e48246 | ((uint32_t)(16) << 27)) /* 0.430788304 */,
  /* 2179 */ ((uint32_t)0x06e596d4 | ((uint32_t)(16) << 27)) /* 0.431052045 */,
  /* 2180 */ ((uint32_t)0x06e6ab6c | ((uint32_t)(16) << 27)) /* 0.431315826 */,
  /* 2181 */ ((uint32_t)0x06e7c00f | ((uint32_t)(16) << 27)) /* 0.431579648 */,
  /* 2182 */ ((uint32_t)0x06e8d4bd | ((uint32_t)(16) << 27)) /* 0.431843511 */,
  /* 2183 */ ((uint32_t)0x06e9e976 | ((uint32_t)(16) << 27)) /* 0.432107413 */,
  /* 2184 */ ((uint32_t)0x06eafe3a | ((uint32_t)(16) << 27)) /* 0.432371356 */,
  /* 2185 */ ((uint32_t)0x06ec1308 | ((uint32_t)(16) << 27)) /* 0.432635339 */,
  /* 2186 */ ((uint32_t)0x06ed27e2 | ((uint32_t)(16) << 27)) /* 0.432899362 */,
  /* 2187 */ ((uint32_t)0x06ee3cc6 | ((uint32_t)(16) << 27)) /* 0.433163426 */,
  /* 2188 */ ((uint32_t)0x06ef51b4 | ((uint32_t)(16) << 27)) /* 0.433427530 */,
  /* 2189 */ ((uint32_t)0x06f066ae | ((uint32_t)(16) << 27)) /* 0.433691674 */,
  /* 2190 */ ((uint32_t)0x06f17bb3 | ((uint32_t)(16) << 27)) /* 0.433955859 */,
  /* 2191 */ ((uint32_t)0x06f290c2 | ((uint32_t)(16) << 27)) /* 0.434220083 */,

  /* 2192 */ ((uint32_t)0x06f3a5dc | ((uint32_t)(16) << 27)) /* 0.434484348 */,
  /* 2193 */ ((uint32_t)0x06f4bb01 | ((uint32_t)(16) << 27)) /* 0.434748653 */,
  /* 2194 */ ((uint32_t)0x06f5d030 | ((uint32_t)(16) << 27)) /* 0.435012998 */,
  /* 2195 */ ((uint32_t)0x06f6e56b | ((uint32_t)(16) << 27)) /* 0.435277383 */,
  /* 2196 */ ((uint32_t)0x06f7fab0 | ((uint32_t)(16) << 27)) /* 0.435541809 */,
  /* 2197 */ ((uint32_t)0x06f91000 | ((uint32_t)(16) << 27)) /* 0.435806274 */,
  /* 2198 */ ((uint32_t)0x06fa255a | ((uint32_t)(16) << 27)) /* 0.436070780 */,
  /* 2199 */ ((uint32_t)0x06fb3ac0 | ((uint32_t)(16) << 27)) /* 0.436335326 */,
  /* 2200 */ ((uint32_t)0x06fc5030 | ((uint32_t)(16) << 27)) /* 0.436599912 */,
  /* 2201 */ ((uint32_t)0x06fd65ab | ((uint32_t)(16) << 27)) /* 0.436864538 */,
  /* 2202 */ ((uint32_t)0x06fe7b31 | ((uint32_t)(16) << 27)) /* 0.437129204 */,
  /* 2203 */ ((uint32_t)0x06ff90c2 | ((uint32_t)(16) << 27)) /* 0.437393910 */,
  /* 2204 */ ((uint32_t)0x0700a65d | ((uint32_t)(16) << 27)) /* 0.437658657 */,
  /* 2205 */ ((uint32_t)0x0701bc03 | ((uint32_t)(16) << 27)) /* 0.437923443 */,
  /* 2206 */ ((uint32_t)0x0702d1b4 | ((uint32_t)(16) << 27)) /* 0.438188269 */,
  /* 2207 */ ((uint32_t)0x0703e76f | ((uint32_t)(16) << 27)) /* 0.438453136 */,

  /* 2208 */ ((uint32_t)0x0704fd35 | ((uint32_t)(16) << 27)) /* 0.438718042 */,
  /* 2209 */ ((uint32_t)0x07061306 | ((uint32_t)(16) << 27)) /* 0.438982988 */,
  /* 2210 */ ((uint32_t)0x070728e2 | ((uint32_t)(16) << 27)) /* 0.439247975 */,
  /* 2211 */ ((uint32_t)0x07083ec9 | ((uint32_t)(16) << 27)) /* 0.439513001 */,
  /* 2212 */ ((uint32_t)0x070954ba | ((uint32_t)(16) << 27)) /* 0.439778067 */,
  /* 2213 */ ((uint32_t)0x070a6ab6 | ((uint32_t)(16) << 27)) /* 0.440043173 */,
  /* 2214 */ ((uint32_t)0x070b80bc | ((uint32_t)(16) << 27)) /* 0.440308320 */,
  /* 2215 */ ((uint32_t)0x070c96ce | ((uint32_t)(16) << 27)) /* 0.440573506 */,
  /* 2216 */ ((uint32_t)0x070dacea | ((uint32_t)(16) << 27)) /* 0.440838732 */,
  /* 2217 */ ((uint32_t)0x070ec310 | ((uint32_t)(16) << 27)) /* 0.441103997 */,
  /* 2218 */ ((uint32_t)0x070fd942 | ((uint32_t)(16) << 27)) /* 0.441369303 */,
  /* 2219 */ ((uint32_t)0x0710ef7e | ((uint32_t)(16) << 27)) /* 0.441634649 */,
  /* 2220 */ ((uint32_t)0x071205c5 | ((uint32_t)(16) << 27)) /* 0.441900034 */,
  /* 2221 */ ((uint32_t)0x07131c17 | ((uint32_t)(16) << 27)) /* 0.442165460 */,
  /* 2222 */ ((uint32_t)0x07143273 | ((uint32_t)(16) << 27)) /* 0.442430925 */,
  /* 2223 */ ((uint32_t)0x071548da | ((uint32_t)(16) << 27)) /* 0.442696430 */,

  /* 2224 */ ((uint32_t)0x07165f4b | ((uint32_t)(16) << 27)) /* 0.442961975 */,
  /* 2225 */ ((uint32_t)0x071775c8 | ((uint32_t)(16) << 27)) /* 0.443227559 */,
  /* 2226 */ ((uint32_t)0x07188c4f | ((uint32_t)(16) << 27)) /* 0.443493184 */,
  /* 2227 */ ((uint32_t)0x0719a2e0 | ((uint32_t)(16) << 27)) /* 0.443758848 */,
  /* 2228 */ ((uint32_t)0x071ab97d | ((uint32_t)(16) << 27)) /* 0.444024552 */,
  /* 2229 */ ((uint32_t)0x071bd024 | ((uint32_t)(16) << 27)) /* 0.444290296 */,
  /* 2230 */ ((uint32_t)0x071ce6d6 | ((uint32_t)(16) << 27)) /* 0.444556079 */,
  /* 2231 */ ((uint32_t)0x071dfd92 | ((uint32_t)(16) << 27)) /* 0.444821902 */,
  /* 2232 */ ((uint32_t)0x071f1459 | ((uint32_t)(16) << 27)) /* 0.445087765 */,
  /* 2233 */ ((uint32_t)0x07202b2b | ((uint32_t)(16) << 27)) /* 0.445353668 */,
  /* 2234 */ ((uint32_t)0x07214207 | ((uint32_t)(16) << 27)) /* 0.445619610 */,
  /* 2235 */ ((uint32_t)0x072258ee | ((uint32_t)(16) << 27)) /* 0.445885592 */,
  /* 2236 */ ((uint32_t)0x07236fe0 | ((uint32_t)(16) << 27)) /* 0.446151614 */,
  /* 2237 */ ((uint32_t)0x072486dc | ((uint32_t)(16) << 27)) /* 0.446417675 */,
  /* 2238 */ ((uint32_t)0x07259de3 | ((uint32_t)(16) << 27)) /* 0.446683776 */,
  /* 2239 */ ((uint32_t)0x0726b4f4 | ((uint32_t)(16) << 27)) /* 0.446949917 */,

  /* 2240 */ ((uint32_t)0x0727cc11 | ((uint32_t)(16) << 27)) /* 0.447216097 */,
  /* 2241 */ ((uint32_t)0x0728e338 | ((uint32_t)(16) << 27)) /* 0.447482317 */,
  /* 2242 */ ((uint32_t)0x0729fa69 | ((uint32_t)(16) << 27)) /* 0.447748576 */,
  /* 2243 */ ((uint32_t)0x072b11a5 | ((uint32_t)(16) << 27)) /* 0.448014875 */,
  /* 2244 */ ((uint32_t)0x072c28ec | ((uint32_t)(16) << 27)) /* 0.448281214 */,
  /* 2245 */ ((uint32_t)0x072d403d | ((uint32_t)(16) << 27)) /* 0.448547592 */,
  /* 2246 */ ((uint32_t)0x072e5799 | ((uint32_t)(16) << 27)) /* 0.448814010 */,
  /* 2247 */ ((uint32_t)0x072f6f00 | ((uint32_t)(16) << 27)) /* 0.449080467 */,
  /* 2248 */ ((uint32_t)0x07308671 | ((uint32_t)(16) << 27)) /* 0.449346964 */,
  /* 2249 */ ((uint32_t)0x07319ded | ((uint32_t)(16) << 27)) /* 0.449613501 */,
  /* 2250 */ ((uint32_t)0x0732b573 | ((uint32_t)(16) << 27)) /* 0.449880076 */,
  /* 2251 */ ((uint32_t)0x0733cd04 | ((uint32_t)(16) << 27)) /* 0.450146692 */,
  /* 2252 */ ((uint32_t)0x0734e4a0 | ((uint32_t)(16) << 27)) /* 0.450413347 */,
  /* 2253 */ ((uint32_t)0x0735fc46 | ((uint32_t)(16) << 27)) /* 0.450680041 */,
  /* 2254 */ ((uint32_t)0x073713f7 | ((uint32_t)(16) << 27)) /* 0.450946775 */,
  /* 2255 */ ((uint32_t)0x07382bb2 | ((uint32_t)(16) << 27)) /* 0.451213548 */,

  /* 2256 */ ((uint32_t)0x07394378 | ((uint32_t)(16) << 27)) /* 0.451480360 */,
  /* 2257 */ ((uint32_t)0x073a5b49 | ((uint32_t)(16) << 27)) /* 0.451747213 */,
  /* 2258 */ ((uint32_t)0x073b7324 | ((uint32_t)(16) << 27)) /* 0.452014104 */,
  /* 2259 */ ((uint32_t)0x073c8b0a | ((uint32_t)(16) << 27)) /* 0.452281035 */,
  /* 2260 */ ((uint32_t)0x073da2fa | ((uint32_t)(16) << 27)) /* 0.452548005 */,
  /* 2261 */ ((uint32_t)0x073ebaf5 | ((uint32_t)(16) << 27)) /* 0.452815015 */,
  /* 2262 */ ((uint32_t)0x073fd2fa | ((uint32_t)(16) << 27)) /* 0.453082064 */,
  /* 2263 */ ((uint32_t)0x0740eb0a | ((uint32_t)(16) << 27)) /* 0.453349152 */,
  /* 2264 */ ((uint32_t)0x07420325 | ((uint32_t)(16) << 27)) /* 0.453616280 */,
  /* 2265 */ ((uint32_t)0x07431b4a | ((uint32_t)(16) << 27)) /* 0.453883447 */,
  /* 2266 */ ((uint32_t)0x0744337a | ((uint32_t)(16) << 27)) /* 0.454150653 */,
  /* 2267 */ ((uint32_t)0x07454bb4 | ((uint32_t)(16) << 27)) /* 0.454417899 */,
  /* 2268 */ ((uint32_t)0x074663f8 | ((uint32_t)(16) << 27)) /* 0.454685184 */,
  /* 2269 */ ((uint32_t)0x07477c48 | ((uint32_t)(16) << 27)) /* 0.454952508 */,
  /* 2270 */ ((uint32_t)0x074894a2 | ((uint32_t)(16) << 27)) /* 0.455219872 */,
  /* 2271 */ ((uint32_t)0x0749ad06 | ((uint32_t)(16) << 27)) /* 0.455487275 */,

  /* 2272 */ ((uint32_t)0x074ac575 | ((uint32_t)(16) << 27)) /* 0.455754717 */,
  /* 2273 */ ((uint32_t)0x074bddee | ((uint32_t)(16) << 27)) /* 0.456022198 */,
  /* 2274 */ ((uint32_t)0x074cf672 | ((uint32_t)(16) << 27)) /* 0.456289719 */,
  /* 2275 */ ((uint32_t)0x074e0f01 | ((uint32_t)(16) << 27)) /* 0.456557278 */,
  /* 2276 */ ((uint32_t)0x074f279a | ((uint32_t)(16) << 27)) /* 0.456824877 */,
  /* 2277 */ ((uint32_t)0x0750403e | ((uint32_t)(16) << 27)) /* 0.457092516 */,
  /* 2278 */ ((uint32_t)0x075158ec | ((uint32_t)(16) << 27)) /* 0.457360193 */,
  /* 2279 */ ((uint32_t)0x075271a4 | ((uint32_t)(16) << 27)) /* 0.457627909 */,
  /* 2280 */ ((uint32_t)0x07538a67 | ((uint32_t)(16) << 27)) /* 0.457895665 */,
  /* 2281 */ ((uint32_t)0x0754a335 | ((uint32_t)(16) << 27)) /* 0.458163460 */,
  /* 2282 */ ((uint32_t)0x0755bc0d | ((uint32_t)(16) << 27)) /* 0.458431294 */,
  /* 2283 */ ((uint32_t)0x0756d4f0 | ((uint32_t)(16) << 27)) /* 0.458699167 */,
  /* 2284 */ ((uint32_t)0x0757eddd | ((uint32_t)(16) << 27)) /* 0.458967079 */,
  /* 2285 */ ((uint32_t)0x075906d5 | ((uint32_t)(16) << 27)) /* 0.459235030 */,
  /* 2286 */ ((uint32_t)0x075a1fd7 | ((uint32_t)(16) << 27)) /* 0.459503021 */,
  /* 2287 */ ((uint32_t)0x075b38e3 | ((uint32_t)(16) << 27)) /* 0.459771050 */,

  /* 2288 */ ((uint32_t)0x075c51fa | ((uint32_t)(16) << 27)) /* 0.460039119 */,
  /* 2289 */ ((uint32_t)0x075d6b1c | ((uint32_t)(16) << 27)) /* 0.460307226 */,
  /* 2290 */ ((uint32_t)0x075e8448 | ((uint32_t)(16) << 27)) /* 0.460575373 */,
  /* 2291 */ ((uint32_t)0x075f9d7f | ((uint32_t)(16) << 27)) /* 0.460843559 */,
  /* 2292 */ ((uint32_t)0x0760b6c0 | ((uint32_t)(16) << 27)) /* 0.461111783 */,
  /* 2293 */ ((uint32_t)0x0761d00b | ((uint32_t)(16) << 27)) /* 0.461380047 */,
  /* 2294 */ ((uint32_t)0x0762e961 | ((uint32_t)(16) << 27)) /* 0.461648350 */,
  /* 2295 */ ((uint32_t)0x076402c1 | ((uint32_t)(16) << 27)) /* 0.461916691 */,
  /* 2296 */ ((uint32_t)0x07651c2c | ((uint32_t)(16) << 27)) /* 0.462185072 */,
  /* 2297 */ ((uint32_t)0x076635a2 | ((uint32_t)(16) << 27)) /* 0.462453492 */,
  /* 2298 */ ((uint32_t)0x07674f22 | ((uint32_t)(16) << 27)) /* 0.462721950 */,
  /* 2299 */ ((uint32_t)0x076868ac | ((uint32_t)(16) << 27)) /* 0.462990448 */,
  /* 2300 */ ((uint32_t)0x07698240 | ((uint32_t)(16) << 27)) /* 0.463258984 */,
  /* 2301 */ ((uint32_t)0x076a9be0 | ((uint32_t)(16) << 27)) /* 0.463527560 */,
  /* 2302 */ ((uint32_t)0x076bb589 | ((uint32_t)(16) << 27)) /* 0.463796174 */,
  /* 2303 */ ((uint32_t)0x076ccf3d | ((uint32_t)(16) << 27)) /* 0.464064827 */,

  /* 2304 */ ((uint32_t)0x076de8fc | ((uint32_t)(16) << 27)) /* 0.464333519 */,
  /* 2305 */ ((uint32_t)0x076f02c5 | ((uint32_t)(16) << 27)) /* 0.464602250 */,
  /* 2306 */ ((uint32_t)0x07701c98 | ((uint32_t)(16) << 27)) /* 0.464871020 */,
  /* 2307 */ ((uint32_t)0x07713676 | ((uint32_t)(16) << 27)) /* 0.465139829 */,
  /* 2308 */ ((uint32_t)0x0772505e | ((uint32_t)(16) << 27)) /* 0.465408676 */,
  /* 2309 */ ((uint32_t)0x07736a51 | ((uint32_t)(16) << 27)) /* 0.465677563 */,
  /* 2310 */ ((uint32_t)0x0774844e | ((uint32_t)(16) << 27)) /* 0.465946488 */,
  /* 2311 */ ((uint32_t)0x07759e55 | ((uint32_t)(16) << 27)) /* 0.466215452 */,
  /* 2312 */ ((uint32_t)0x0776b867 | ((uint32_t)(16) << 27)) /* 0.466484455 */,
  /* 2313 */ ((uint32_t)0x0777d283 | ((uint32_t)(16) << 27)) /* 0.466753496 */,
  /* 2314 */ ((uint32_t)0x0778ecaa | ((uint32_t)(16) << 27)) /* 0.467022577 */,
  /* 2315 */ ((uint32_t)0x077a06db | ((uint32_t)(16) << 27)) /* 0.467291696 */,
  /* 2316 */ ((uint32_t)0x077b2117 | ((uint32_t)(16) << 27)) /* 0.467560854 */,
  /* 2317 */ ((uint32_t)0x077c3b5d | ((uint32_t)(16) << 27)) /* 0.467830050 */,
  /* 2318 */ ((uint32_t)0x077d55ad | ((uint32_t)(16) << 27)) /* 0.468099285 */,
  /* 2319 */ ((uint32_t)0x077e7008 | ((uint32_t)(16) << 27)) /* 0.468368560 */,

  /* 2320 */ ((uint32_t)0x077f8a6d | ((uint32_t)(16) << 27)) /* 0.468637872 */,
  /* 2321 */ ((uint32_t)0x0780a4dc | ((uint32_t)(16) << 27)) /* 0.468907224 */,
  /* 2322 */ ((uint32_t)0x0781bf56 | ((uint32_t)(16) << 27)) /* 0.469176614 */,
  /* 2323 */ ((uint32_t)0x0782d9da | ((uint32_t)(16) << 27)) /* 0.469446043 */,
  /* 2324 */ ((uint32_t)0x0783f469 | ((uint32_t)(16) << 27)) /* 0.469715510 */,
  /* 2325 */ ((uint32_t)0x07850f02 | ((uint32_t)(16) << 27)) /* 0.469985016 */,
  /* 2326 */ ((uint32_t)0x078629a5 | ((uint32_t)(16) << 27)) /* 0.470254561 */,
  /* 2327 */ ((uint32_t)0x07874453 | ((uint32_t)(16) << 27)) /* 0.470524145 */,
  /* 2328 */ ((uint32_t)0x07885f0b | ((uint32_t)(16) << 27)) /* 0.470793767 */,
  /* 2329 */ ((uint32_t)0x078979ce | ((uint32_t)(16) << 27)) /* 0.471063427 */,
  /* 2330 */ ((uint32_t)0x078a949a | ((uint32_t)(16) << 27)) /* 0.471333126 */,
  /* 2331 */ ((uint32_t)0x078baf72 | ((uint32_t)(16) << 27)) /* 0.471602864 */,
  /* 2332 */ ((uint32_t)0x078cca53 | ((uint32_t)(16) << 27)) /* 0.471872641 */,
  /* 2333 */ ((uint32_t)0x078de53f | ((uint32_t)(16) << 27)) /* 0.472142456 */,
  /* 2334 */ ((uint32_t)0x078f0035 | ((uint32_t)(16) << 27)) /* 0.472412309 */,
  /* 2335 */ ((uint32_t)0x07901b36 | ((uint32_t)(16) << 27)) /* 0.472682201 */,

  /* 2336 */ ((uint32_t)0x07913641 | ((uint32_t)(16) << 27)) /* 0.472952132 */,
  /* 2337 */ ((uint32_t)0x07925156 | ((uint32_t)(16) << 27)) /* 0.473222101 */,
  /* 2338 */ ((uint32_t)0x07936c76 | ((uint32_t)(16) << 27)) /* 0.473492108 */,
  /* 2339 */ ((uint32_t)0x079487a0 | ((uint32_t)(16) << 27)) /* 0.473762155 */,
  /* 2340 */ ((uint32_t)0x0795a2d4 | ((uint32_t)(16) << 27)) /* 0.474032239 */,
  /* 2341 */ ((uint32_t)0x0796be13 | ((uint32_t)(16) << 27)) /* 0.474302362 */,
  /* 2342 */ ((uint32_t)0x0797d95c | ((uint32_t)(16) << 27)) /* 0.474572524 */,
  /* 2343 */ ((uint32_t)0x0798f4af | ((uint32_t)(16) << 27)) /* 0.474842724 */,
  /* 2344 */ ((uint32_t)0x079a100c | ((uint32_t)(16) << 27)) /* 0.475112962 */,
  /* 2345 */ ((uint32_t)0x079b2b74 | ((uint32_t)(16) << 27)) /* 0.475383239 */,
  /* 2346 */ ((uint32_t)0x079c46e7 | ((uint32_t)(16) << 27)) /* 0.475653554 */,
  /* 2347 */ ((uint32_t)0x079d6263 | ((uint32_t)(16) << 27)) /* 0.475923908 */,
  /* 2348 */ ((uint32_t)0x079e7dea | ((uint32_t)(16) << 27)) /* 0.476194300 */,
  /* 2349 */ ((uint32_t)0x079f997b | ((uint32_t)(16) << 27)) /* 0.476464731 */,
  /* 2350 */ ((uint32_t)0x07a0b516 | ((uint32_t)(16) << 27)) /* 0.476735200 */,
  /* 2351 */ ((uint32_t)0x07a1d0bc | ((uint32_t)(16) << 27)) /* 0.477005707 */,

  /* 2352 */ ((uint32_t)0x07a2ec6c | ((uint32_t)(16) << 27)) /* 0.477276252 */,
  /* 2353 */ ((uint32_t)0x07a40827 | ((uint32_t)(16) << 27)) /* 0.477546836 */,
  /* 2354 */ ((uint32_t)0x07a523eb | ((uint32_t)(16) << 27)) /* 0.477817459 */,
  /* 2355 */ ((uint32_t)0x07a63fba | ((uint32_t)(16) << 27)) /* 0.478088119 */,
  /* 2356 */ ((uint32_t)0x07a75b93 | ((uint32_t)(16) << 27)) /* 0.478358818 */,
  /* 2357 */ ((uint32_t)0x07a87777 | ((uint32_t)(16) << 27)) /* 0.478629555 */,
  /* 2358 */ ((uint32_t)0x07a99364 | ((uint32_t)(16) << 27)) /* 0.478900331 */,
  /* 2359 */ ((uint32_t)0x07aaaf5c | ((uint32_t)(16) << 27)) /* 0.479171145 */,
  /* 2360 */ ((uint32_t)0x07abcb5f | ((uint32_t)(16) << 27)) /* 0.479441997 */,
  /* 2361 */ ((uint32_t)0x07ace76b | ((uint32_t)(16) << 27)) /* 0.479712887 */,
  /* 2362 */ ((uint32_t)0x07ae0382 | ((uint32_t)(16) << 27)) /* 0.479983816 */,
  /* 2363 */ ((uint32_t)0x07af1fa3 | ((uint32_t)(16) << 27)) /* 0.480254782 */,
  /* 2364 */ ((uint32_t)0x07b03bcf | ((uint32_t)(16) << 27)) /* 0.480525787 */,
  /* 2365 */ ((uint32_t)0x07b15804 | ((uint32_t)(16) << 27)) /* 0.480796831 */,
  /* 2366 */ ((uint32_t)0x07b27444 | ((uint32_t)(16) << 27)) /* 0.481067912 */,
  /* 2367 */ ((uint32_t)0x07b3908e | ((uint32_t)(16) << 27)) /* 0.481339032 */,

  /* 2368 */ ((uint32_t)0x07b4ace3 | ((uint32_t)(16) << 27)) /* 0.481610189 */,
  /* 2369 */ ((uint32_t)0x07b5c941 | ((uint32_t)(16) << 27)) /* 0.481881385 */,
  /* 2370 */ ((uint32_t)0x07b6e5aa | ((uint32_t)(16) << 27)) /* 0.482152620 */,
  /* 2371 */ ((uint32_t)0x07b8021d | ((uint32_t)(16) << 27)) /* 0.482423892 */,
  /* 2372 */ ((uint32_t)0x07b91e9b | ((uint32_t)(16) << 27)) /* 0.482695202 */,
  /* 2373 */ ((uint32_t)0x07ba3b22 | ((uint32_t)(16) << 27)) /* 0.482966551 */,
  /* 2374 */ ((uint32_t)0x07bb57b4 | ((uint32_t)(16) << 27)) /* 0.483237938 */,
  /* 2375 */ ((uint32_t)0x07bc7450 | ((uint32_t)(16) << 27)) /* 0.483509362 */,
  /* 2376 */ ((uint32_t)0x07bd90f6 | ((uint32_t)(16) << 27)) /* 0.483780825 */,
  /* 2377 */ ((uint32_t)0x07beada7 | ((uint32_t)(16) << 27)) /* 0.484052326 */,
  /* 2378 */ ((uint32_t)0x07bfca61 | ((uint32_t)(16) << 27)) /* 0.484323865 */,
  /* 2379 */ ((uint32_t)0x07c0e726 | ((uint32_t)(16) << 27)) /* 0.484595443 */,
  /* 2380 */ ((uint32_t)0x07c203f5 | ((uint32_t)(16) << 27)) /* 0.484867058 */,
  /* 2381 */ ((uint32_t)0x07c320cf | ((uint32_t)(16) << 27)) /* 0.485138711 */,
  /* 2382 */ ((uint32_t)0x07c43db2 | ((uint32_t)(16) << 27)) /* 0.485410402 */,
  /* 2383 */ ((uint32_t)0x07c55aa0 | ((uint32_t)(16) << 27)) /* 0.485682131 */,

  /* 2384 */ ((uint32_t)0x07c67798 | ((uint32_t)(16) << 27)) /* 0.485953899 */,
  /* 2385 */ ((uint32_t)0x07c7949a | ((uint32_t)(16) << 27)) /* 0.486225704 */,
  /* 2386 */ ((uint32_t)0x07c8b1a7 | ((uint32_t)(16) << 27)) /* 0.486497547 */,
  /* 2387 */ ((uint32_t)0x07c9cebd | ((uint32_t)(16) << 27)) /* 0.486769429 */,
  /* 2388 */ ((uint32_t)0x07caebde | ((uint32_t)(16) << 27)) /* 0.487041348 */,
  /* 2389 */ ((uint32_t)0x07cc0909 | ((uint32_t)(16) << 27)) /* 0.487313305 */,
  /* 2390 */ ((uint32_t)0x07cd263e | ((uint32_t)(16) << 27)) /* 0.487585300 */,
  /* 2391 */ ((uint32_t)0x07ce437d | ((uint32_t)(16) << 27)) /* 0.487857333 */,
  /* 2392 */ ((uint32_t)0x07cf60c7 | ((uint32_t)(16) << 27)) /* 0.488129404 */,
  /* 2393 */ ((uint32_t)0x07d07e1b | ((uint32_t)(16) << 27)) /* 0.488401513 */,
  /* 2394 */ ((uint32_t)0x07d19b79 | ((uint32_t)(16) << 27)) /* 0.488673660 */,
  /* 2395 */ ((uint32_t)0x07d2b8e1 | ((uint32_t)(16) << 27)) /* 0.488945845 */,
  /* 2396 */ ((uint32_t)0x07d3d653 | ((uint32_t)(16) << 27)) /* 0.489218067 */,
  /* 2397 */ ((uint32_t)0x07d4f3cf | ((uint32_t)(16) << 27)) /* 0.489490328 */,
  /* 2398 */ ((uint32_t)0x07d61156 | ((uint32_t)(16) << 27)) /* 0.489762626 */,
  /* 2399 */ ((uint32_t)0x07d72ee6 | ((uint32_t)(16) << 27)) /* 0.490034962 */,

  /* 2400 */ ((uint32_t)0x07d84c81 | ((uint32_t)(16) << 27)) /* 0.490307336 */,
  /* 2401 */ ((uint32_t)0x07d96a26 | ((uint32_t)(16) << 27)) /* 0.490579748 */,
  /* 2402 */ ((uint32_t)0x07da87d5 | ((uint32_t)(16) << 27)) /* 0.490852198 */,
  /* 2403 */ ((uint32_t)0x07dba58f | ((uint32_t)(16) << 27)) /* 0.491124686 */,
  /* 2404 */ ((uint32_t)0x07dcc352 | ((uint32_t)(16) << 27)) /* 0.491397211 */,
  /* 2405 */ ((uint32_t)0x07dde120 | ((uint32_t)(16) << 27)) /* 0.491669774 */,
  /* 2406 */ ((uint32_t)0x07defef7 | ((uint32_t)(16) << 27)) /* 0.491942375 */,
  /* 2407 */ ((uint32_t)0x07e01cd9 | ((uint32_t)(16) << 27)) /* 0.492215014 */,
  /* 2408 */ ((uint32_t)0x07e13ac5 | ((uint32_t)(16) << 27)) /* 0.492487690 */,
  /* 2409 */ ((uint32_t)0x07e258bc | ((uint32_t)(16) << 27)) /* 0.492760404 */,
  /* 2410 */ ((uint32_t)0x07e376bc | ((uint32_t)(16) << 27)) /* 0.493033156 */,
  /* 2411 */ ((uint32_t)0x07e494c6 | ((uint32_t)(16) << 27)) /* 0.493305946 */,
  /* 2412 */ ((uint32_t)0x07e5b2db | ((uint32_t)(16) << 27)) /* 0.493578773 */,
  /* 2413 */ ((uint32_t)0x07e6d0f9 | ((uint32_t)(16) << 27)) /* 0.493851638 */,
  /* 2414 */ ((uint32_t)0x07e7ef22 | ((uint32_t)(16) << 27)) /* 0.494124541 */,
  /* 2415 */ ((uint32_t)0x07e90d55 | ((uint32_t)(16) << 27)) /* 0.494397481 */,

  /* 2416 */ ((uint32_t)0x07ea2b92 | ((uint32_t)(16) << 27)) /* 0.494670459 */,
  /* 2417 */ ((uint32_t)0x07eb49d9 | ((uint32_t)(16) << 27)) /* 0.494943475 */,
  /* 2418 */ ((uint32_t)0x07ec682a | ((uint32_t)(16) << 27)) /* 0.495216529 */,
  /* 2419 */ ((uint32_t)0x07ed8686 | ((uint32_t)(16) << 27)) /* 0.495489620 */,
  /* 2420 */ ((uint32_t)0x07eea4eb | ((uint32_t)(16) << 27)) /* 0.495762748 */,
  /* 2421 */ ((uint32_t)0x07efc35b | ((uint32_t)(16) << 27)) /* 0.496035915 */,
  /* 2422 */ ((uint32_t)0x07f0e1d4 | ((uint32_t)(16) << 27)) /* 0.496309119 */,
  /* 2423 */ ((uint32_t)0x07f20058 | ((uint32_t)(16) << 27)) /* 0.496582360 */,
  /* 2424 */ ((uint32_t)0x07f31ee6 | ((uint32_t)(16) << 27)) /* 0.496855639 */,
  /* 2425 */ ((uint32_t)0x07f43d7e | ((uint32_t)(16) << 27)) /* 0.497128956 */,
  /* 2426 */ ((uint32_t)0x07f55c20 | ((uint32_t)(16) << 27)) /* 0.497402310 */,
  /* 2427 */ ((uint32_t)0x07f67acc | ((uint32_t)(16) << 27)) /* 0.497675702 */,
  /* 2428 */ ((uint32_t)0x07f79982 | ((uint32_t)(16) << 27)) /* 0.497949132 */,
  /* 2429 */ ((uint32_t)0x07f8b842 | ((uint32_t)(16) << 27)) /* 0.498222598 */,
  /* 2430 */ ((uint32_t)0x07f9d70c | ((uint32_t)(16) << 27)) /* 0.498496103 */,
  /* 2431 */ ((uint32_t)0x07faf5e1 | ((uint32_t)(16) << 27)) /* 0.498769645 */,

  /* 2432 */ ((uint32_t)0x07fc14bf | ((uint32_t)(16) << 27)) /* 0.499043224 */,
  /* 2433 */ ((uint32_t)0x07fd33a8 | ((uint32_t)(16) << 27)) /* 0.499316841 */,
  /* 2434 */ ((uint32_t)0x07fe529a | ((uint32_t)(16) << 27)) /* 0.499590496 */,
  /* 2435 */ ((uint32_t)0x07ff7197 | ((uint32_t)(16) << 27)) /* 0.499864188 */,
  /* 2436 */ ((uint32_t)0x0400484f | ((uint32_t)(17) << 27)) /* 0.250068959 */,
  /* 2437 */ ((uint32_t)0x0400d7d7 | ((uint32_t)(17) << 27)) /* 0.250205842 */,
  /* 2438 */ ((uint32_t)0x04016764 | ((uint32_t)(17) << 27)) /* 0.250342744 */,
  /* 2439 */ ((uint32_t)0x0401f6f7 | ((uint32_t)(17) << 27)) /* 0.250479665 */,
  /* 2440 */ ((uint32_t)0x0402868e | ((uint32_t)(17) << 27)) /* 0.250616605 */,
  /* 2441 */ ((uint32_t)0x0403162b | ((uint32_t)(17) << 27)) /* 0.250753563 */,
  /* 2442 */ ((uint32_t)0x0403a5cc | ((uint32_t)(17) << 27)) /* 0.250890540 */,
  /* 2443 */ ((uint32_t)0x04043573 | ((uint32_t)(17) << 27)) /* 0.251027536 */,
  /* 2444 */ ((uint32_t)0x0404c51e | ((uint32_t)(17) << 27)) /* 0.251164550 */,
  /* 2445 */ ((uint32_t)0x040554cf | ((uint32_t)(17) << 27)) /* 0.251301583 */,
  /* 2446 */ ((uint32_t)0x0405e484 | ((uint32_t)(17) << 27)) /* 0.251438635 */,
  /* 2447 */ ((uint32_t)0x0406743f | ((uint32_t)(17) << 27)) /* 0.251575706 */,

  /* 2448 */ ((uint32_t)0x040703ff | ((uint32_t)(17) << 27)) /* 0.251712795 */,
  /* 2449 */ ((uint32_t)0x040793c3 | ((uint32_t)(17) << 27)) /* 0.251849903 */,
  /* 2450 */ ((uint32_t)0x0408238d | ((uint32_t)(17) << 27)) /* 0.251987029 */,
  /* 2451 */ ((uint32_t)0x0408b35b | ((uint32_t)(17) << 27)) /* 0.252124174 */,
  /* 2452 */ ((uint32_t)0x0409432f | ((uint32_t)(17) << 27)) /* 0.252261338 */,
  /* 2453 */ ((uint32_t)0x0409d308 | ((uint32_t)(17) << 27)) /* 0.252398520 */,
  /* 2454 */ ((uint32_t)0x040a62e5 | ((uint32_t)(17) << 27)) /* 0.252535721 */,
  /* 2455 */ ((uint32_t)0x040af2c8 | ((uint32_t)(17) << 27)) /* 0.252672941 */,
  /* 2456 */ ((uint32_t)0x040b82b0 | ((uint32_t)(17) << 27)) /* 0.252810180 */,
  /* 2457 */ ((uint32_t)0x040c129c | ((uint32_t)(17) << 27)) /* 0.252947436 */,
  /* 2458 */ ((uint32_t)0x040ca28e | ((uint32_t)(17) << 27)) /* 0.253084712 */,
  /* 2459 */ ((uint32_t)0x040d3284 | ((uint32_t)(17) << 27)) /* 0.253222006 */,
  /* 2460 */ ((uint32_t)0x040dc280 | ((uint32_t)(17) << 27)) /* 0.253359319 */,
  /* 2461 */ ((uint32_t)0x040e5281 | ((uint32_t)(17) << 27)) /* 0.253496651 */,
  /* 2462 */ ((uint32_t)0x040ee286 | ((uint32_t)(17) << 27)) /* 0.253634001 */,
  /* 2463 */ ((uint32_t)0x040f7291 | ((uint32_t)(17) << 27)) /* 0.253771369 */,

  /* 2464 */ ((uint32_t)0x041002a1 | ((uint32_t)(17) << 27)) /* 0.253908756 */,
  /* 2465 */ ((uint32_t)0x041092b5 | ((uint32_t)(17) << 27)) /* 0.254046162 */,
  /* 2466 */ ((uint32_t)0x041122cf | ((uint32_t)(17) << 27)) /* 0.254183587 */,
  /* 2467 */ ((uint32_t)0x0411b2ed | ((uint32_t)(17) << 27)) /* 0.254321030 */,
  /* 2468 */ ((uint32_t)0x04124311 | ((uint32_t)(17) << 27)) /* 0.254458491 */,
  /* 2469 */ ((uint32_t)0x0412d339 | ((uint32_t)(17) << 27)) /* 0.254595971 */,
  /* 2470 */ ((uint32_t)0x04136367 | ((uint32_t)(17) << 27)) /* 0.254733470 */,
  /* 2471 */ ((uint32_t)0x0413f399 | ((uint32_t)(17) << 27)) /* 0.254870987 */,
  /* 2472 */ ((uint32_t)0x041483d1 | ((uint32_t)(17) << 27)) /* 0.255008523 */,
  /* 2473 */ ((uint32_t)0x0415140d | ((uint32_t)(17) << 27)) /* 0.255146077 */,
  /* 2474 */ ((uint32_t)0x0415a44f | ((uint32_t)(17) << 27)) /* 0.255283650 */,
  /* 2475 */ ((uint32_t)0x04163495 | ((uint32_t)(17) << 27)) /* 0.255421241 */,
  /* 2476 */ ((uint32_t)0x0416c4e1 | ((uint32_t)(17) << 27)) /* 0.255558851 */,
  /* 2477 */ ((uint32_t)0x04175531 | ((uint32_t)(17) << 27)) /* 0.255696480 */,
  /* 2478 */ ((uint32_t)0x0417e586 | ((uint32_t)(17) << 27)) /* 0.255834127 */,
  /* 2479 */ ((uint32_t)0x041875e1 | ((uint32_t)(17) << 27)) /* 0.255971792 */,

  /* 2480 */ ((uint32_t)0x04190640 | ((uint32_t)(17) << 27)) /* 0.256109476 */,
  /* 2481 */ ((uint32_t)0x041996a4 | ((uint32_t)(17) << 27)) /* 0.256247179 */,
  /* 2482 */ ((uint32_t)0x041a270d | ((uint32_t)(17) << 27)) /* 0.256384900 */,
  /* 2483 */ ((uint32_t)0x041ab77b | ((uint32_t)(17) << 27)) /* 0.256522639 */,
  /* 2484 */ ((uint32_t)0x041b47ef | ((uint32_t)(17) << 27)) /* 0.256660397 */,
  /* 2485 */ ((uint32_t)0x041bd867 | ((uint32_t)(17) << 27)) /* 0.256798174 */,
  /* 2486 */ ((uint32_t)0x041c68e4 | ((uint32_t)(17) << 27)) /* 0.256935969 */,
  /* 2487 */ ((uint32_t)0x041cf966 | ((uint32_t)(17) << 27)) /* 0.257073782 */,
  /* 2488 */ ((uint32_t)0x041d89ed | ((uint32_t)(17) << 27)) /* 0.257211614 */,
  /* 2489 */ ((uint32_t)0x041e1a79 | ((uint32_t)(17) << 27)) /* 0.257349465 */,
  /* 2490 */ ((uint32_t)0x041eab0a | ((uint32_t)(17) << 27)) /* 0.257487334 */,
  /* 2491 */ ((uint32_t)0x041f3b9f | ((uint32_t)(17) << 27)) /* 0.257625221 */,
  /* 2492 */ ((uint32_t)0x041fcc3a | ((uint32_t)(17) << 27)) /* 0.257763127 */,
  /* 2493 */ ((uint32_t)0x04205cda | ((uint32_t)(17) << 27)) /* 0.257901051 */,
  /* 2494 */ ((uint32_t)0x0420ed7f | ((uint32_t)(17) << 27)) /* 0.258038994 */,
  /* 2495 */ ((uint32_t)0x04217e28 | ((uint32_t)(17) << 27)) /* 0.258176955 */,

  /* 2496 */ ((uint32_t)0x04220ed7 | ((uint32_t)(17) << 27)) /* 0.258314934 */,
  /* 2497 */ ((uint32_t)0x04229f8a | ((uint32_t)(17) << 27)) /* 0.258452932 */,
  /* 2498 */ ((uint32_t)0x04233043 | ((uint32_t)(17) << 27)) /* 0.258590948 */,
  /* 2499 */ ((uint32_t)0x0423c100 | ((uint32_t)(17) << 27)) /* 0.258728983 */,
  /* 2500 */ ((uint32_t)0x042451c3 | ((uint32_t)(17) << 27)) /* 0.258867036 */,
  /* 2501 */ ((uint32_t)0x0424e28a | ((uint32_t)(17) << 27)) /* 0.259005108 */,
  /* 2502 */ ((uint32_t)0x04257356 | ((uint32_t)(17) << 27)) /* 0.259143198 */,
  /* 2503 */ ((uint32_t)0x04260428 | ((uint32_t)(17) << 27)) /* 0.259281307 */,
  /* 2504 */ ((uint32_t)0x042694fe | ((uint32_t)(17) << 27)) /* 0.259419433 */,
  /* 2505 */ ((uint32_t)0x042725d9 | ((uint32_t)(17) << 27)) /* 0.259557579 */,
  /* 2506 */ ((uint32_t)0x0427b6b9 | ((uint32_t)(17) << 27)) /* 0.259695742 */,
  /* 2507 */ ((uint32_t)0x0428479e | ((uint32_t)(17) << 27)) /* 0.259833924 */,
  /* 2508 */ ((uint32_t)0x0428d888 | ((uint32_t)(17) << 27)) /* 0.259972124 */,
  /* 2509 */ ((uint32_t)0x04296976 | ((uint32_t)(17) << 27)) /* 0.260110343 */,
  /* 2510 */ ((uint32_t)0x0429fa6a | ((uint32_t)(17) << 27)) /* 0.260248580 */,
  /* 2511 */ ((uint32_t)0x042a8b63 | ((uint32_t)(17) << 27)) /* 0.260386836 */,

  /* 2512 */ ((uint32_t)0x042b1c60 | ((uint32_t)(17) << 27)) /* 0.260525110 */,
  /* 2513 */ ((uint32_t)0x042bad63 | ((uint32_t)(17) << 27)) /* 0.260663402 */,
  /* 2514 */ ((uint32_t)0x042c3e6a | ((uint32_t)(17) << 27)) /* 0.260801712 */,
  /* 2515 */ ((uint32_t)0x042ccf77 | ((uint32_t)(17) << 27)) /* 0.260940041 */,
  /* 2516 */ ((uint32_t)0x042d6088 | ((uint32_t)(17) << 27)) /* 0.261078388 */,
  /* 2517 */ ((uint32_t)0x042df19e | ((uint32_t)(17) << 27)) /* 0.261216754 */,
  /* 2518 */ ((uint32_t)0x042e82b9 | ((uint32_t)(17) << 27)) /* 0.261355137 */,
  /* 2519 */ ((uint32_t)0x042f13d9 | ((uint32_t)(17) << 27)) /* 0.261493540 */,
  /* 2520 */ ((uint32_t)0x042fa4fe | ((uint32_t)(17) << 27)) /* 0.261631960 */,
  /* 2521 */ ((uint32_t)0x04303628 | ((uint32_t)(17) << 27)) /* 0.261770399 */,
  /* 2522 */ ((uint32_t)0x0430c757 | ((uint32_t)(17) << 27)) /* 0.261908856 */,
  /* 2523 */ ((uint32_t)0x0431588b | ((uint32_t)(17) << 27)) /* 0.262047331 */,
  /* 2524 */ ((uint32_t)0x0431e9c3 | ((uint32_t)(17) << 27)) /* 0.262185825 */,
  /* 2525 */ ((uint32_t)0x04327b01 | ((uint32_t)(17) << 27)) /* 0.262324337 */,
  /* 2526 */ ((uint32_t)0x04330c43 | ((uint32_t)(17) << 27)) /* 0.262462867 */,
  /* 2527 */ ((uint32_t)0x04339d8a | ((uint32_t)(17) << 27)) /* 0.262601416 */,

  /* 2528 */ ((uint32_t)0x04342ed7 | ((uint32_t)(17) << 27)) /* 0.262739982 */,
  /* 2529 */ ((uint32_t)0x0434c028 | ((uint32_t)(17) << 27)) /* 0.262878568 */,
  /* 2530 */ ((uint32_t)0x0435517e | ((uint32_t)(17) << 27)) /* 0.263017171 */,
  /* 2531 */ ((uint32_t)0x0435e2d9 | ((uint32_t)(17) << 27)) /* 0.263155792 */,
  /* 2532 */ ((uint32_t)0x04367439 | ((uint32_t)(17) << 27)) /* 0.263294432 */,
  /* 2533 */ ((uint32_t)0x0437059e | ((uint32_t)(17) << 27)) /* 0.263433090 */,
  /* 2534 */ ((uint32_t)0x04379707 | ((uint32_t)(17) << 27)) /* 0.263571767 */,
  /* 2535 */ ((uint32_t)0x04382876 | ((uint32_t)(17) << 27)) /* 0.263710461 */,
  /* 2536 */ ((uint32_t)0x0438b9e9 | ((uint32_t)(17) << 27)) /* 0.263849174 */,
  /* 2537 */ ((uint32_t)0x04394b61 | ((uint32_t)(17) << 27)) /* 0.263987905 */,
  /* 2538 */ ((uint32_t)0x0439dcdf | ((uint32_t)(17) << 27)) /* 0.264126655 */,
  /* 2539 */ ((uint32_t)0x043a6e61 | ((uint32_t)(17) << 27)) /* 0.264265422 */,
  /* 2540 */ ((uint32_t)0x043affe8 | ((uint32_t)(17) << 27)) /* 0.264404208 */,
  /* 2541 */ ((uint32_t)0x043b9174 | ((uint32_t)(17) << 27)) /* 0.264543012 */,
  /* 2542 */ ((uint32_t)0x043c2305 | ((uint32_t)(17) << 27)) /* 0.264681834 */,
  /* 2543 */ ((uint32_t)0x043cb49a | ((uint32_t)(17) << 27)) /* 0.264820674 */,

  /* 2544 */ ((uint32_t)0x043d4635 | ((uint32_t)(17) << 27)) /* 0.264959533 */,
  /* 2545 */ ((uint32_t)0x043dd7d4 | ((uint32_t)(17) << 27)) /* 0.265098410 */,
  /* 2546 */ ((uint32_t)0x043e6979 | ((uint32_t)(17) << 27)) /* 0.265237305 */,
  /* 2547 */ ((uint32_t)0x043efb22 | ((uint32_t)(17) << 27)) /* 0.265376218 */,
  /* 2548 */ ((uint32_t)0x043f8cd0 | ((uint32_t)(17) << 27)) /* 0.265515149 */,
  /* 2549 */ ((uint32_t)0x04401e83 | ((uint32_t)(17) << 27)) /* 0.265654099 */,
  /* 2550 */ ((uint32_t)0x0440b03b | ((uint32_t)(17) << 27)) /* 0.265793066 */,
  /* 2551 */ ((uint32_t)0x044141f7 | ((uint32_t)(17) << 27)) /* 0.265932052 */,
  /* 2552 */ ((uint32_t)0x0441d3b9 | ((uint32_t)(17) << 27)) /* 0.266071056 */,
  /* 2553 */ ((uint32_t)0x04426580 | ((uint32_t)(17) << 27)) /* 0.266210078 */,
  /* 2554 */ ((uint32_t)0x0442f74b | ((uint32_t)(17) << 27)) /* 0.266349119 */,
  /* 2555 */ ((uint32_t)0x0443891b | ((uint32_t)(17) << 27)) /* 0.266488177 */,
  /* 2556 */ ((uint32_t)0x04441af0 | ((uint32_t)(17) << 27)) /* 0.266627254 */,
  /* 2557 */ ((uint32_t)0x0444acca | ((uint32_t)(17) << 27)) /* 0.266766349 */,
  /* 2558 */ ((uint32_t)0x04453ea9 | ((uint32_t)(17) << 27)) /* 0.266905462 */,
  /* 2559 */ ((uint32_t)0x0445d08d | ((uint32_t)(17) << 27)) /* 0.267044593 */,

  /* 2560 */ ((uint32_t)0x04466275 | ((uint32_t)(17) << 27)) /* 0.267183742 */,
  /* 2561 */ ((uint32_t)0x0446f463 | ((uint32_t)(17) << 27)) /* 0.267322909 */,
  /* 2562 */ ((uint32_t)0x04478655 | ((uint32_t)(17) << 27)) /* 0.267462094 */,
  /* 2563 */ ((uint32_t)0x0448184c | ((uint32_t)(17) << 27)) /* 0.267601298 */,
  /* 2564 */ ((uint32_t)0x0448aa48 | ((uint32_t)(17) << 27)) /* 0.267740519 */,
  /* 2565 */ ((uint32_t)0x04493c49 | ((uint32_t)(17) << 27)) /* 0.267879759 */,
  /* 2566 */ ((uint32_t)0x0449ce4f | ((uint32_t)(17) << 27)) /* 0.268019017 */,
  /* 2567 */ ((uint32_t)0x044a6059 | ((uint32_t)(17) << 27)) /* 0.268158293 */,
  /* 2568 */ ((uint32_t)0x044af269 | ((uint32_t)(17) << 27)) /* 0.268297587 */,
  /* 2569 */ ((uint32_t)0x044b847d | ((uint32_t)(17) << 27)) /* 0.268436899 */,
  /* 2570 */ ((uint32_t)0x044c1696 | ((uint32_t)(17) << 27)) /* 0.268576229 */,
  /* 2571 */ ((uint32_t)0x044ca8b4 | ((uint32_t)(17) << 27)) /* 0.268715577 */,
  /* 2572 */ ((uint32_t)0x044d3ad7 | ((uint32_t)(17) << 27)) /* 0.268854943 */,
  /* 2573 */ ((uint32_t)0x044dccff | ((uint32_t)(17) << 27)) /* 0.268994328 */,
  /* 2574 */ ((uint32_t)0x044e5f2b | ((uint32_t)(17) << 27)) /* 0.269133730 */,
  /* 2575 */ ((uint32_t)0x044ef15d | ((uint32_t)(17) << 27)) /* 0.269273150 */,

  /* 2576 */ ((uint32_t)0x044f8393 | ((uint32_t)(17) << 27)) /* 0.269412589 */,
  /* 2577 */ ((uint32_t)0x045015ce | ((uint32_t)(17) << 27)) /* 0.269552045 */,
  /* 2578 */ ((uint32_t)0x0450a80e | ((uint32_t)(17) << 27)) /* 0.269691520 */,
  /* 2579 */ ((uint32_t)0x04513a53 | ((uint32_t)(17) << 27)) /* 0.269831013 */,
  /* 2580 */ ((uint32_t)0x0451cc9c | ((uint32_t)(17) << 27)) /* 0.269970523 */,
  /* 2581 */ ((uint32_t)0x04525eeb | ((uint32_t)(17) << 27)) /* 0.270110052 */,
  /* 2582 */ ((uint32_t)0x0452f13e | ((uint32_t)(17) << 27)) /* 0.270249599 */,
  /* 2583 */ ((uint32_t)0x04538396 | ((uint32_t)(17) << 27)) /* 0.270389163 */,
  /* 2584 */ ((uint32_t)0x045415f3 | ((uint32_t)(17) << 27)) /* 0.270528746 */,
  /* 2585 */ ((uint32_t)0x0454a855 | ((uint32_t)(17) << 27)) /* 0.270668347 */,
  /* 2586 */ ((uint32_t)0x04553abb | ((uint32_t)(17) << 27)) /* 0.270807965 */,
  /* 2587 */ ((uint32_t)0x0455cd27 | ((uint32_t)(17) << 27)) /* 0.270947602 */,
  /* 2588 */ ((uint32_t)0x04565f97 | ((uint32_t)(17) << 27)) /* 0.271087257 */,
  /* 2589 */ ((uint32_t)0x0456f20c | ((uint32_t)(17) << 27)) /* 0.271226930 */,
  /* 2590 */ ((uint32_t)0x04578486 | ((uint32_t)(17) << 27)) /* 0.271366620 */,
  /* 2591 */ ((uint32_t)0x04581705 | ((uint32_t)(17) << 27)) /* 0.271506329 */,

  /* 2592 */ ((uint32_t)0x0458a989 | ((uint32_t)(17) << 27)) /* 0.271646056 */,
  /* 2593 */ ((uint32_t)0x04593c11 | ((uint32_t)(17) << 27)) /* 0.271785800 */,
  /* 2594 */ ((uint32_t)0x0459ce9e | ((uint32_t)(17) << 27)) /* 0.271925563 */,
  /* 2595 */ ((uint32_t)0x045a6130 | ((uint32_t)(17) << 27)) /* 0.272065343 */,
  /* 2596 */ ((uint32_t)0x045af3c7 | ((uint32_t)(17) << 27)) /* 0.272205142 */,
  /* 2597 */ ((uint32_t)0x045b8663 | ((uint32_t)(17) << 27)) /* 0.272344958 */,
  /* 2598 */ ((uint32_t)0x045c1903 | ((uint32_t)(17) << 27)) /* 0.272484793 */,
  /* 2599 */ ((uint32_t)0x045caba9 | ((uint32_t)(17) << 27)) /* 0.272624645 */,
  /* 2600 */ ((uint32_t)0x045d3e53 | ((uint32_t)(17) << 27)) /* 0.272764515 */,
  /* 2601 */ ((uint32_t)0x045dd102 | ((uint32_t)(17) << 27)) /* 0.272904403 */,
  /* 2602 */ ((uint32_t)0x045e63b6 | ((uint32_t)(17) << 27)) /* 0.273044310 */,
  /* 2603 */ ((uint32_t)0x045ef66e | ((uint32_t)(17) << 27)) /* 0.273184234 */,
  /* 2604 */ ((uint32_t)0x045f892b | ((uint32_t)(17) << 27)) /* 0.273324176 */,
  /* 2605 */ ((uint32_t)0x04601bee | ((uint32_t)(17) << 27)) /* 0.273464136 */,
  /* 2606 */ ((uint32_t)0x0460aeb5 | ((uint32_t)(17) << 27)) /* 0.273604113 */,
  /* 2607 */ ((uint32_t)0x04614180 | ((uint32_t)(17) << 27)) /* 0.273744109 */,

  /* 2608 */ ((uint32_t)0x0461d451 | ((uint32_t)(17) << 27)) /* 0.273884123 */,
  /* 2609 */ ((uint32_t)0x04626727 | ((uint32_t)(17) << 27)) /* 0.274024154 */,
  /* 2610 */ ((uint32_t)0x0462fa01 | ((uint32_t)(17) << 27)) /* 0.274164204 */,
  /* 2611 */ ((uint32_t)0x04638ce0 | ((uint32_t)(17) << 27)) /* 0.274304271 */,
  /* 2612 */ ((uint32_t)0x04641fc4 | ((uint32_t)(17) << 27)) /* 0.274444356 */,
  /* 2613 */ ((uint32_t)0x0464b2ac | ((uint32_t)(17) << 27)) /* 0.274584459 */,
  /* 2614 */ ((uint32_t)0x0465459a | ((uint32_t)(17) << 27)) /* 0.274724580 */,
  /* 2615 */ ((uint32_t)0x0465d88c | ((uint32_t)(17) << 27)) /* 0.274864719 */,
  /* 2616 */ ((uint32_t)0x04666b83 | ((uint32_t)(17) << 27)) /* 0.275004875 */,
  /* 2617 */ ((uint32_t)0x0466fe7f | ((uint32_t)(17) << 27)) /* 0.275145050 */,
  /* 2618 */ ((uint32_t)0x0467917f | ((uint32_t)(17) << 27)) /* 0.275285242 */,
  /* 2619 */ ((uint32_t)0x04682485 | ((uint32_t)(17) << 27)) /* 0.275425452 */,
  /* 2620 */ ((uint32_t)0x0468b78f | ((uint32_t)(17) << 27)) /* 0.275565681 */,
  /* 2621 */ ((uint32_t)0x04694a9e | ((uint32_t)(17) << 27)) /* 0.275705926 */,
  /* 2622 */ ((uint32_t)0x0469ddb2 | ((uint32_t)(17) << 27)) /* 0.275846190 */,
  /* 2623 */ ((uint32_t)0x046a70ca | ((uint32_t)(17) << 27)) /* 0.275986472 */,

  /* 2624 */ ((uint32_t)0x046b03e7 | ((uint32_t)(17) << 27)) /* 0.276126771 */,
  /* 2625 */ ((uint32_t)0x046b970a | ((uint32_t)(17) << 27)) /* 0.276267088 */,
  /* 2626 */ ((uint32_t)0x046c2a31 | ((uint32_t)(17) << 27)) /* 0.276407423 */,
  /* 2627 */ ((uint32_t)0x046cbd5c | ((uint32_t)(17) << 27)) /* 0.276547776 */,
  /* 2628 */ ((uint32_t)0x046d508d | ((uint32_t)(17) << 27)) /* 0.276688147 */,
  /* 2629 */ ((uint32_t)0x046de3c2 | ((uint32_t)(17) << 27)) /* 0.276828535 */,
  /* 2630 */ ((uint32_t)0x046e76fc | ((uint32_t)(17) << 27)) /* 0.276968942 */,
  /* 2631 */ ((uint32_t)0x046f0a3b | ((uint32_t)(17) << 27)) /* 0.277109366 */,
  /* 2632 */ ((uint32_t)0x046f9d7e | ((uint32_t)(17) << 27)) /* 0.277249808 */,
  /* 2633 */ ((uint32_t)0x047030c7 | ((uint32_t)(17) << 27)) /* 0.277390267 */,
  /* 2634 */ ((uint32_t)0x0470c414 | ((uint32_t)(17) << 27)) /* 0.277530745 */,
  /* 2635 */ ((uint32_t)0x04715766 | ((uint32_t)(17) << 27)) /* 0.277671240 */,
  /* 2636 */ ((uint32_t)0x0471eabc | ((uint32_t)(17) << 27)) /* 0.277811753 */,
  /* 2637 */ ((uint32_t)0x04727e18 | ((uint32_t)(17) << 27)) /* 0.277952284 */,
  /* 2638 */ ((uint32_t)0x04731178 | ((uint32_t)(17) << 27)) /* 0.278092832 */,
  /* 2639 */ ((uint32_t)0x0473a4dd | ((uint32_t)(17) << 27)) /* 0.278233399 */,

  /* 2640 */ ((uint32_t)0x04743847 | ((uint32_t)(17) << 27)) /* 0.278373983 */,
  /* 2641 */ ((uint32_t)0x0474cbb5 | ((uint32_t)(17) << 27)) /* 0.278514584 */,
  /* 2642 */ ((uint32_t)0x04755f29 | ((uint32_t)(17) << 27)) /* 0.278655204 */,
  /* 2643 */ ((uint32_t)0x0475f2a1 | ((uint32_t)(17) << 27)) /* 0.278795841 */,
  /* 2644 */ ((uint32_t)0x0476861d | ((uint32_t)(17) << 27)) /* 0.278936496 */,
  /* 2645 */ ((uint32_t)0x0477199f | ((uint32_t)(17) << 27)) /* 0.279077169 */,
  /* 2646 */ ((uint32_t)0x0477ad25 | ((uint32_t)(17) << 27)) /* 0.279217860 */,
  /* 2647 */ ((uint32_t)0x047840b0 | ((uint32_t)(17) << 27)) /* 0.279358568 */,
  /* 2648 */ ((uint32_t)0x0478d440 | ((uint32_t)(17) << 27)) /* 0.279499294 */,
  /* 2649 */ ((uint32_t)0x047967d5 | ((uint32_t)(17) << 27)) /* 0.279640037 */,
  /* 2650 */ ((uint32_t)0x0479fb6e | ((uint32_t)(17) << 27)) /* 0.279780799 */,
  /* 2651 */ ((uint32_t)0x047a8f0c | ((uint32_t)(17) << 27)) /* 0.279921578 */,
  /* 2652 */ ((uint32_t)0x047b22af | ((uint32_t)(17) << 27)) /* 0.280062375 */,
  /* 2653 */ ((uint32_t)0x047bb657 | ((uint32_t)(17) << 27)) /* 0.280203189 */,
  /* 2654 */ ((uint32_t)0x047c4a03 | ((uint32_t)(17) << 27)) /* 0.280344021 */,
  /* 2655 */ ((uint32_t)0x047cddb4 | ((uint32_t)(17) << 27)) /* 0.280484871 */,

  /* 2656 */ ((uint32_t)0x047d716a | ((uint32_t)(17) << 27)) /* 0.280625739 */,
  /* 2657 */ ((uint32_t)0x047e0524 | ((uint32_t)(17) << 27)) /* 0.280766624 */,
  /* 2658 */ ((uint32_t)0x047e98e4 | ((uint32_t)(17) << 27)) /* 0.280907527 */,
  /* 2659 */ ((uint32_t)0x047f2ca8 | ((uint32_t)(17) << 27)) /* 0.281048447 */,
  /* 2660 */ ((uint32_t)0x047fc071 | ((uint32_t)(17) << 27)) /* 0.281189385 */,
  /* 2661 */ ((uint32_t)0x0480543e | ((uint32_t)(17) << 27)) /* 0.281330341 */,
  /* 2662 */ ((uint32_t)0x0480e811 | ((uint32_t)(17) << 27)) /* 0.281471315 */,
  /* 2663 */ ((uint32_t)0x04817be8 | ((uint32_t)(17) << 27)) /* 0.281612306 */,
  /* 2664 */ ((uint32_t)0x04820fc3 | ((uint32_t)(17) << 27)) /* 0.281753315 */,
  /* 2665 */ ((uint32_t)0x0482a3a4 | ((uint32_t)(17) << 27)) /* 0.281894341 */,
  /* 2666 */ ((uint32_t)0x04833789 | ((uint32_t)(17) << 27)) /* 0.282035386 */,
  /* 2667 */ ((uint32_t)0x0483cb73 | ((uint32_t)(17) << 27)) /* 0.282176447 */,
  /* 2668 */ ((uint32_t)0x04845f62 | ((uint32_t)(17) << 27)) /* 0.282317527 */,
  /* 2669 */ ((uint32_t)0x0484f355 | ((uint32_t)(17) << 27)) /* 0.282458624 */,
  /* 2670 */ ((uint32_t)0x0485874d | ((uint32_t)(17) << 27)) /* 0.282599738 */,
  /* 2671 */ ((uint32_t)0x04861b4a | ((uint32_t)(17) << 27)) /* 0.282740871 */,

  /* 2672 */ ((uint32_t)0x0486af4c | ((uint32_t)(17) << 27)) /* 0.282882021 */,
  /* 2673 */ ((uint32_t)0x04874352 | ((uint32_t)(17) << 27)) /* 0.283023188 */,
  /* 2674 */ ((uint32_t)0x0487d75d | ((uint32_t)(17) << 27)) /* 0.283164373 */,
  /* 2675 */ ((uint32_t)0x04886b6d | ((uint32_t)(17) << 27)) /* 0.283305576 */,
  /* 2676 */ ((uint32_t)0x0488ff82 | ((uint32_t)(17) << 27)) /* 0.283446796 */,
  /* 2677 */ ((uint32_t)0x0489939b | ((uint32_t)(17) << 27)) /* 0.283588034 */,
  /* 2678 */ ((uint32_t)0x048a27b9 | ((uint32_t)(17) << 27)) /* 0.283729290 */,
  /* 2679 */ ((uint32_t)0x048abbdc | ((uint32_t)(17) << 27)) /* 0.283870563 */,
  /* 2680 */ ((uint32_t)0x048b5003 | ((uint32_t)(17) << 27)) /* 0.284011853 */,
  /* 2681 */ ((uint32_t)0x048be42f | ((uint32_t)(17) << 27)) /* 0.284153161 */,
  /* 2682 */ ((uint32_t)0x048c7860 | ((uint32_t)(17) << 27)) /* 0.284294487 */,
  /* 2683 */ ((uint32_t)0x048d0c96 | ((uint32_t)(17) << 27)) /* 0.284435831 */,
  /* 2684 */ ((uint32_t)0x048da0d0 | ((uint32_t)(17) << 27)) /* 0.284577192 */,
  /* 2685 */ ((uint32_t)0x048e350f | ((uint32_t)(17) << 27)) /* 0.284718570 */,
  /* 2686 */ ((uint32_t)0x048ec953 | ((uint32_t)(17) << 27)) /* 0.284859966 */,
  /* 2687 */ ((uint32_t)0x048f5d9b | ((uint32_t)(17) << 27)) /* 0.285001380 */,

  /* 2688 */ ((uint32_t)0x048ff1e8 | ((uint32_t)(17) << 27)) /* 0.285142811 */,
  /* 2689 */ ((uint32_t)0x0490863a | ((uint32_t)(17) << 27)) /* 0.285284259 */,
  /* 2690 */ ((uint32_t)0x04911a91 | ((uint32_t)(17) << 27)) /* 0.285425726 */,
  /* 2691 */ ((uint32_t)0x0491aeec | ((uint32_t)(17) << 27)) /* 0.285567209 */,
  /* 2692 */ ((uint32_t)0x0492434c | ((uint32_t)(17) << 27)) /* 0.285708711 */,
  /* 2693 */ ((uint32_t)0x0492d7b0 | ((uint32_t)(17) << 27)) /* 0.285850229 */,
  /* 2694 */ ((uint32_t)0x04936c1a | ((uint32_t)(17) << 27)) /* 0.285991766 */,
  /* 2695 */ ((uint32_t)0x04940088 | ((uint32_t)(17) << 27)) /* 0.286133319 */,
  /* 2696 */ ((uint32_t)0x049494fb | ((uint32_t)(17) << 27)) /* 0.286274891 */,
  /* 2697 */ ((uint32_t)0x04952972 | ((uint32_t)(17) << 27)) /* 0.286416480 */,
  /* 2698 */ ((uint32_t)0x0495bdee | ((uint32_t)(17) << 27)) /* 0.286558086 */,
  /* 2699 */ ((uint32_t)0x0496526f | ((uint32_t)(17) << 27)) /* 0.286699710 */,
  /* 2700 */ ((uint32_t)0x0496e6f5 | ((uint32_t)(17) << 27)) /* 0.286841351 */,
  /* 2701 */ ((uint32_t)0x04977b7f | ((uint32_t)(17) << 27)) /* 0.286983010 */,
  /* 2702 */ ((uint32_t)0x0498100e | ((uint32_t)(17) << 27)) /* 0.287124686 */,
  /* 2703 */ ((uint32_t)0x0498a4a1 | ((uint32_t)(17) << 27)) /* 0.287266380 */,

  /* 2704 */ ((uint32_t)0x0499393a | ((uint32_t)(17) << 27)) /* 0.287408091 */,
  /* 2705 */ ((uint32_t)0x0499cdd7 | ((uint32_t)(17) << 27)) /* 0.287549820 */,
  /* 2706 */ ((uint32_t)0x049a6278 | ((uint32_t)(17) << 27)) /* 0.287691566 */,
  /* 2707 */ ((uint32_t)0x049af71f | ((uint32_t)(17) << 27)) /* 0.287833330 */,
  /* 2708 */ ((uint32_t)0x049b8bca | ((uint32_t)(17) << 27)) /* 0.287975111 */,
  /* 2709 */ ((uint32_t)0x049c207a | ((uint32_t)(17) << 27)) /* 0.288116909 */,
  /* 2710 */ ((uint32_t)0x049cb52e | ((uint32_t)(17) << 27)) /* 0.288258725 */,
  /* 2711 */ ((uint32_t)0x049d49e7 | ((uint32_t)(17) << 27)) /* 0.288400559 */,
  /* 2712 */ ((uint32_t)0x049ddea5 | ((uint32_t)(17) << 27)) /* 0.288542409 */,
  /* 2713 */ ((uint32_t)0x049e7367 | ((uint32_t)(17) << 27)) /* 0.288684278 */,
  /* 2714 */ ((uint32_t)0x049f082f | ((uint32_t)(17) << 27)) /* 0.288826163 */,
  /* 2715 */ ((uint32_t)0x049f9cfa | ((uint32_t)(17) << 27)) /* 0.288968067 */,
  /* 2716 */ ((uint32_t)0x04a031cb | ((uint32_t)(17) << 27)) /* 0.289109987 */,
  /* 2717 */ ((uint32_t)0x04a0c6a0 | ((uint32_t)(17) << 27)) /* 0.289251925 */,
  /* 2718 */ ((uint32_t)0x04a15b7a | ((uint32_t)(17) << 27)) /* 0.289393881 */,
  /* 2719 */ ((uint32_t)0x04a1f059 | ((uint32_t)(17) << 27)) /* 0.289535854 */,

  /* 2720 */ ((uint32_t)0x04a2853c | ((uint32_t)(17) << 27)) /* 0.289677844 */,
  /* 2721 */ ((uint32_t)0x04a31a24 | ((uint32_t)(17) << 27)) /* 0.289819851 */,
  /* 2722 */ ((uint32_t)0x04a3af10 | ((uint32_t)(17) << 27)) /* 0.289961876 */,
  /* 2723 */ ((uint32_t)0x04a44401 | ((uint32_t)(17) << 27)) /* 0.290103919 */,
  /* 2724 */ ((uint32_t)0x04a4d8f7 | ((uint32_t)(17) << 27)) /* 0.290245979 */,
  /* 2725 */ ((uint32_t)0x04a56df2 | ((uint32_t)(17) << 27)) /* 0.290388056 */,
  /* 2726 */ ((uint32_t)0x04a602f1 | ((uint32_t)(17) << 27)) /* 0.290530150 */,
  /* 2727 */ ((uint32_t)0x04a697f5 | ((uint32_t)(17) << 27)) /* 0.290672262 */,
  /* 2728 */ ((uint32_t)0x04a72cfe | ((uint32_t)(17) << 27)) /* 0.290814392 */,
  /* 2729 */ ((uint32_t)0x04a7c20b | ((uint32_t)(17) << 27)) /* 0.290956538 */,
  /* 2730 */ ((uint32_t)0x04a8571d | ((uint32_t)(17) << 27)) /* 0.291098703 */,
  /* 2731 */ ((uint32_t)0x04a8ec33 | ((uint32_t)(17) << 27)) /* 0.291240884 */,
  /* 2732 */ ((uint32_t)0x04a9814e | ((uint32_t)(17) << 27)) /* 0.291383083 */,
  /* 2733 */ ((uint32_t)0x04aa166e | ((uint32_t)(17) << 27)) /* 0.291525299 */,
  /* 2734 */ ((uint32_t)0x04aaab93 | ((uint32_t)(17) << 27)) /* 0.291667532 */,
  /* 2735 */ ((uint32_t)0x04ab40bc | ((uint32_t)(17) << 27)) /* 0.291809783 */,

  /* 2736 */ ((uint32_t)0x04abd5ea | ((uint32_t)(17) << 27)) /* 0.291952051 */,
  /* 2737 */ ((uint32_t)0x04ac6b1c | ((uint32_t)(17) << 27)) /* 0.292094337 */,
  /* 2738 */ ((uint32_t)0x04ad0053 | ((uint32_t)(17) << 27)) /* 0.292236640 */,
  /* 2739 */ ((uint32_t)0x04ad958f | ((uint32_t)(17) << 27)) /* 0.292378960 */,
  /* 2740 */ ((uint32_t)0x04ae2ad0 | ((uint32_t)(17) << 27)) /* 0.292521297 */,
  /* 2741 */ ((uint32_t)0x04aec015 | ((uint32_t)(17) << 27)) /* 0.292663652 */,
  /* 2742 */ ((uint32_t)0x04af555e | ((uint32_t)(17) << 27)) /* 0.292806024 */,
  /* 2743 */ ((uint32_t)0x04afeaad | ((uint32_t)(17) << 27)) /* 0.292948414 */,
  /* 2744 */ ((uint32_t)0x04b08000 | ((uint32_t)(17) << 27)) /* 0.293090820 */,
  /* 2745 */ ((uint32_t)0x04b11557 | ((uint32_t)(17) << 27)) /* 0.293233244 */,
  /* 2746 */ ((uint32_t)0x04b1aab4 | ((uint32_t)(17) << 27)) /* 0.293375686 */,
  /* 2747 */ ((uint32_t)0x04b24015 | ((uint32_t)(17) << 27)) /* 0.293518144 */,
  /* 2748 */ ((uint32_t)0x04b2d57a | ((uint32_t)(17) << 27)) /* 0.293660620 */,
  /* 2749 */ ((uint32_t)0x04b36ae4 | ((uint32_t)(17) << 27)) /* 0.293803113 */,
  /* 2750 */ ((uint32_t)0x04b40053 | ((uint32_t)(17) << 27)) /* 0.293945624 */,
  /* 2751 */ ((uint32_t)0x04b495c7 | ((uint32_t)(17) << 27)) /* 0.294088151 */,

  /* 2752 */ ((uint32_t)0x04b52b3f | ((uint32_t)(17) << 27)) /* 0.294230696 */,
  /* 2753 */ ((uint32_t)0x04b5c0bc | ((uint32_t)(17) << 27)) /* 0.294373259 */,
  /* 2754 */ ((uint32_t)0x04b6563d | ((uint32_t)(17) << 27)) /* 0.294515838 */,
  /* 2755 */ ((uint32_t)0x04b6ebc3 | ((uint32_t)(17) << 27)) /* 0.294658435 */,
  /* 2756 */ ((uint32_t)0x04b7814e | ((uint32_t)(17) << 27)) /* 0.294801049 */,
  /* 2757 */ ((uint32_t)0x04b816dd | ((uint32_t)(17) << 27)) /* 0.294943680 */,
  /* 2758 */ ((uint32_t)0x04b8ac71 | ((uint32_t)(17) << 27)) /* 0.295086329 */,
  /* 2759 */ ((uint32_t)0x04b9420a | ((uint32_t)(17) << 27)) /* 0.295228995 */,
  /* 2760 */ ((uint32_t)0x04b9d7a7 | ((uint32_t)(17) << 27)) /* 0.295371678 */,
  /* 2761 */ ((uint32_t)0x04ba6d49 | ((uint32_t)(17) << 27)) /* 0.295514378 */,
  /* 2762 */ ((uint32_t)0x04bb02ef | ((uint32_t)(17) << 27)) /* 0.295657095 */,
  /* 2763 */ ((uint32_t)0x04bb989a | ((uint32_t)(17) << 27)) /* 0.295799830 */,
  /* 2764 */ ((uint32_t)0x04bc2e4a | ((uint32_t)(17) << 27)) /* 0.295942582 */,
  /* 2765 */ ((uint32_t)0x04bcc3fe | ((uint32_t)(17) << 27)) /* 0.296085351 */,
  /* 2766 */ ((uint32_t)0x04bd59b7 | ((uint32_t)(17) << 27)) /* 0.296228138 */,
  /* 2767 */ ((uint32_t)0x04bdef74 | ((uint32_t)(17) << 27)) /* 0.296370941 */,

  /* 2768 */ ((uint32_t)0x04be8537 | ((uint32_t)(17) << 27)) /* 0.296513762 */,
  /* 2769 */ ((uint32_t)0x04bf1afd | ((uint32_t)(17) << 27)) /* 0.296656600 */,
  /* 2770 */ ((uint32_t)0x04bfb0c9 | ((uint32_t)(17) << 27)) /* 0.296799455 */,
  /* 2771 */ ((uint32_t)0x04c04699 | ((uint32_t)(17) << 27)) /* 0.296942327 */,
  /* 2772 */ ((uint32_t)0x04c0dc6d | ((uint32_t)(17) << 27)) /* 0.297085217 */,
  /* 2773 */ ((uint32_t)0x04c17247 | ((uint32_t)(17) << 27)) /* 0.297228124 */,
  /* 2774 */ ((uint32_t)0x04c20824 | ((uint32_t)(17) << 27)) /* 0.297371048 */,
  /* 2775 */ ((uint32_t)0x04c29e07 | ((uint32_t)(17) << 27)) /* 0.297513989 */,
  /* 2776 */ ((uint32_t)0x04c333ee | ((uint32_t)(17) << 27)) /* 0.297656947 */,
  /* 2777 */ ((uint32_t)0x04c3c9da | ((uint32_t)(17) << 27)) /* 0.297799922 */,
  /* 2778 */ ((uint32_t)0x04c45fca | ((uint32_t)(17) << 27)) /* 0.297942915 */,
  /* 2779 */ ((uint32_t)0x04c4f5bf | ((uint32_t)(17) << 27)) /* 0.298085925 */,
  /* 2780 */ ((uint32_t)0x04c58bb8 | ((uint32_t)(17) << 27)) /* 0.298228951 */,
  /* 2781 */ ((uint32_t)0x04c621b6 | ((uint32_t)(17) << 27)) /* 0.298371996 */,
  /* 2782 */ ((uint32_t)0x04c6b7b9 | ((uint32_t)(17) << 27)) /* 0.298515057 */,
  /* 2783 */ ((uint32_t)0x04c74dc0 | ((uint32_t)(17) << 27)) /* 0.298658135 */,

  /* 2784 */ ((uint32_t)0x04c7e3cc | ((uint32_t)(17) << 27)) /* 0.298801231 */,
  /* 2785 */ ((uint32_t)0x04c879dd | ((uint32_t)(17) << 27)) /* 0.298944343 */,
  /* 2786 */ ((uint32_t)0x04c90ff2 | ((uint32_t)(17) << 27)) /* 0.299087473 */,
  /* 2787 */ ((uint32_t)0x04c9a60c | ((uint32_t)(17) << 27)) /* 0.299230620 */,
  /* 2788 */ ((uint32_t)0x04ca3c2a | ((uint32_t)(17) << 27)) /* 0.299373784 */,
  /* 2789 */ ((uint32_t)0x04cad24d | ((uint32_t)(17) << 27)) /* 0.299516965 */,
  /* 2790 */ ((uint32_t)0x04cb6874 | ((uint32_t)(17) << 27)) /* 0.299660163 */,
  /* 2791 */ ((uint32_t)0x04cbfea0 | ((uint32_t)(17) << 27)) /* 0.299803378 */,
  /* 2792 */ ((uint32_t)0x04cc94d1 | ((uint32_t)(17) << 27)) /* 0.299946611 */,
  /* 2793 */ ((uint32_t)0x04cd2b06 | ((uint32_t)(17) << 27)) /* 0.300089860 */,
  /* 2794 */ ((uint32_t)0x04cdc140 | ((uint32_t)(17) << 27)) /* 0.300233127 */,
  /* 2795 */ ((uint32_t)0x04ce577f | ((uint32_t)(17) << 27)) /* 0.300376411 */,
  /* 2796 */ ((uint32_t)0x04ceedc2 | ((uint32_t)(17) << 27)) /* 0.300519711 */,
  /* 2797 */ ((uint32_t)0x04cf8409 | ((uint32_t)(17) << 27)) /* 0.300663029 */,
  /* 2798 */ ((uint32_t)0x04d01a55 | ((uint32_t)(17) << 27)) /* 0.300806364 */,
  /* 2799 */ ((uint32_t)0x04d0b0a6 | ((uint32_t)(17) << 27)) /* 0.300949716 */,

  /* 2800 */ ((uint32_t)0x04d146fb | ((uint32_t)(17) << 27)) /* 0.301093085 */,
  /* 2801 */ ((uint32_t)0x04d1dd55 | ((uint32_t)(17) << 27)) /* 0.301236472 */,
  /* 2802 */ ((uint32_t)0x04d273b4 | ((uint32_t)(17) << 27)) /* 0.301379875 */,
  /* 2803 */ ((uint32_t)0x04d30a17 | ((uint32_t)(17) << 27)) /* 0.301523295 */,
  /* 2804 */ ((uint32_t)0x04d3a07f | ((uint32_t)(17) << 27)) /* 0.301666733 */,
  /* 2805 */ ((uint32_t)0x04d436eb | ((uint32_t)(17) << 27)) /* 0.301810187 */,
  /* 2806 */ ((uint32_t)0x04d4cd5c | ((uint32_t)(17) << 27)) /* 0.301953659 */,
  /* 2807 */ ((uint32_t)0x04d563d1 | ((uint32_t)(17) << 27)) /* 0.302097147 */,
  /* 2808 */ ((uint32_t)0x04d5fa4b | ((uint32_t)(17) << 27)) /* 0.302240653 */,
  /* 2809 */ ((uint32_t)0x04d690ca | ((uint32_t)(17) << 27)) /* 0.302384175 */,
  /* 2810 */ ((uint32_t)0x04d7274d | ((uint32_t)(17) << 27)) /* 0.302527715 */,
  /* 2811 */ ((uint32_t)0x04d7bdd5 | ((uint32_t)(17) << 27)) /* 0.302671271 */,
  /* 2812 */ ((uint32_t)0x04d85461 | ((uint32_t)(17) << 27)) /* 0.302814845 */,
  /* 2813 */ ((uint32_t)0x04d8eaf2 | ((uint32_t)(17) << 27)) /* 0.302958436 */,
  /* 2814 */ ((uint32_t)0x04d98187 | ((uint32_t)(17) << 27)) /* 0.303102044 */,
  /* 2815 */ ((uint32_t)0x04da1821 | ((uint32_t)(17) << 27)) /* 0.303245668 */,

  /* 2816 */ ((uint32_t)0x04daaec0 | ((uint32_t)(17) << 27)) /* 0.303389310 */,
  /* 2817 */ ((uint32_t)0x04db4563 | ((uint32_t)(17) << 27)) /* 0.303532969 */,
  /* 2818 */ ((uint32_t)0x04dbdc0a | ((uint32_t)(17) << 27)) /* 0.303676645 */,
  /* 2819 */ ((uint32_t)0x04dc72b7 | ((uint32_t)(17) << 27)) /* 0.303820337 */,
  /* 2820 */ ((uint32_t)0x04dd0967 | ((uint32_t)(17) << 27)) /* 0.303964047 */,
  /* 2821 */ ((uint32_t)0x04dda01d | ((uint32_t)(17) << 27)) /* 0.304107774 */,
  /* 2822 */ ((uint32_t)0x04de36d7 | ((uint32_t)(17) << 27)) /* 0.304251517 */,
  /* 2823 */ ((uint32_t)0x04decd95 | ((uint32_t)(17) << 27)) /* 0.304395278 */,
  /* 2824 */ ((uint32_t)0x04df6458 | ((uint32_t)(17) << 27)) /* 0.304539056 */,
  /* 2825 */ ((uint32_t)0x04dffb20 | ((uint32_t)(17) << 27)) /* 0.304682850 */,
  /* 2826 */ ((uint32_t)0x04e091ec | ((uint32_t)(17) << 27)) /* 0.304826662 */,
  /* 2827 */ ((uint32_t)0x04e128bc | ((uint32_t)(17) << 27)) /* 0.304970491 */,
  /* 2828 */ ((uint32_t)0x04e1bf92 | ((uint32_t)(17) << 27)) /* 0.305114336 */,
  /* 2829 */ ((uint32_t)0x04e2566b | ((uint32_t)(17) << 27)) /* 0.305258199 */,
  /* 2830 */ ((uint32_t)0x04e2ed4a | ((uint32_t)(17) << 27)) /* 0.305402078 */,
  /* 2831 */ ((uint32_t)0x04e3842d | ((uint32_t)(17) << 27)) /* 0.305545974 */,

  /* 2832 */ ((uint32_t)0x04e41b14 | ((uint32_t)(17) << 27)) /* 0.305689888 */,
  /* 2833 */ ((uint32_t)0x04e4b200 | ((uint32_t)(17) << 27)) /* 0.305833818 */,
  /* 2834 */ ((uint32_t)0x04e548f1 | ((uint32_t)(17) << 27)) /* 0.305977765 */,
  /* 2835 */ ((uint32_t)0x04e5dfe6 | ((uint32_t)(17) << 27)) /* 0.306121729 */,
  /* 2836 */ ((uint32_t)0x04e676df | ((uint32_t)(17) << 27)) /* 0.306265710 */,
  /* 2837 */ ((uint32_t)0x04e70dde | ((uint32_t)(17) << 27)) /* 0.306409708 */,
  /* 2838 */ ((uint32_t)0x04e7a4e0 | ((uint32_t)(17) << 27)) /* 0.306553723 */,
  /* 2839 */ ((uint32_t)0x04e83be7 | ((uint32_t)(17) << 27)) /* 0.306697755 */,
  /* 2840 */ ((uint32_t)0x04e8d2f3 | ((uint32_t)(17) << 27)) /* 0.306841804 */,
  /* 2841 */ ((uint32_t)0x04e96a04 | ((uint32_t)(17) << 27)) /* 0.306985869 */,
  /* 2842 */ ((uint32_t)0x04ea0118 | ((uint32_t)(17) << 27)) /* 0.307129952 */,
  /* 2843 */ ((uint32_t)0x04ea9832 | ((uint32_t)(17) << 27)) /* 0.307274051 */,
  /* 2844 */ ((uint32_t)0x04eb2f50 | ((uint32_t)(17) << 27)) /* 0.307418168 */,
  /* 2845 */ ((uint32_t)0x04ebc672 | ((uint32_t)(17) << 27)) /* 0.307562301 */,
  /* 2846 */ ((uint32_t)0x04ec5d99 | ((uint32_t)(17) << 27)) /* 0.307706451 */,
  /* 2847 */ ((uint32_t)0x04ecf4c5 | ((uint32_t)(17) << 27)) /* 0.307850618 */,

  /* 2848 */ ((uint32_t)0x04ed8bf5 | ((uint32_t)(17) << 27)) /* 0.307994802 */,
  /* 2849 */ ((uint32_t)0x04ee2329 | ((uint32_t)(17) << 27)) /* 0.308139003 */,
  /* 2850 */ ((uint32_t)0x04eeba63 | ((uint32_t)(17) << 27)) /* 0.308283220 */,
  /* 2851 */ ((uint32_t)0x04ef51a0 | ((uint32_t)(17) << 27)) /* 0.308427455 */,
  /* 2852 */ ((uint32_t)0x04efe8e2 | ((uint32_t)(17) << 27)) /* 0.308571706 */,
  /* 2853 */ ((uint32_t)0x04f08029 | ((uint32_t)(17) << 27)) /* 0.308715974 */,
  /* 2854 */ ((uint32_t)0x04f11774 | ((uint32_t)(17) << 27)) /* 0.308860260 */,
  /* 2855 */ ((uint32_t)0x04f1aec4 | ((uint32_t)(17) << 27)) /* 0.309004561 */,
  /* 2856 */ ((uint32_t)0x04f24618 | ((uint32_t)(17) << 27)) /* 0.309148880 */,
  /* 2857 */ ((uint32_t)0x04f2dd71 | ((uint32_t)(17) << 27)) /* 0.309293216 */,
  /* 2858 */ ((uint32_t)0x04f374cf | ((uint32_t)(17) << 27)) /* 0.309437568 */,
  /* 2859 */ ((uint32_t)0x04f40c30 | ((uint32_t)(17) << 27)) /* 0.309581938 */,
  /* 2860 */ ((uint32_t)0x04f4a397 | ((uint32_t)(17) << 27)) /* 0.309726324 */,
  /* 2861 */ ((uint32_t)0x04f53b02 | ((uint32_t)(17) << 27)) /* 0.309870727 */,
  /* 2862 */ ((uint32_t)0x04f5d271 | ((uint32_t)(17) << 27)) /* 0.310015147 */,
  /* 2863 */ ((uint32_t)0x04f669e5 | ((uint32_t)(17) << 27)) /* 0.310159583 */,

  /* 2864 */ ((uint32_t)0x04f7015d | ((uint32_t)(17) << 27)) /* 0.310304037 */,
  /* 2865 */ ((uint32_t)0x04f798da | ((uint32_t)(17) << 27)) /* 0.310448507 */,
  /* 2866 */ ((uint32_t)0x04f8305c | ((uint32_t)(17) << 27)) /* 0.310592994 */,
  /* 2867 */ ((uint32_t)0x04f8c7e2 | ((uint32_t)(17) << 27)) /* 0.310737498 */,
  /* 2868 */ ((uint32_t)0x04f95f6c | ((uint32_t)(17) << 27)) /* 0.310882018 */,
  /* 2869 */ ((uint32_t)0x04f9f6fb | ((uint32_t)(17) << 27)) /* 0.311026556 */,
  /* 2870 */ ((uint32_t)0x04fa8e8f | ((uint32_t)(17) << 27)) /* 0.311171110 */,
  /* 2871 */ ((uint32_t)0x04fb2627 | ((uint32_t)(17) << 27)) /* 0.311315681 */,
  /* 2872 */ ((uint32_t)0x04fbbdc3 | ((uint32_t)(17) << 27)) /* 0.311460269 */,
  /* 2873 */ ((uint32_t)0x04fc5564 | ((uint32_t)(17) << 27)) /* 0.311604874 */,
  /* 2874 */ ((uint32_t)0x04fced0a | ((uint32_t)(17) << 27)) /* 0.311749495 */,
  /* 2875 */ ((uint32_t)0x04fd84b4 | ((uint32_t)(17) << 27)) /* 0.311894133 */,
  /* 2876 */ ((uint32_t)0x04fe1c62 | ((uint32_t)(17) << 27)) /* 0.312038788 */,
  /* 2877 */ ((uint32_t)0x04feb415 | ((uint32_t)(17) << 27)) /* 0.312183460 */,
  /* 2878 */ ((uint32_t)0x04ff4bcd | ((uint32_t)(17) << 27)) /* 0.312328148 */,
  /* 2879 */ ((uint32_t)0x04ffe389 | ((uint32_t)(17) << 27)) /* 0.312472854 */,

  /* 2880 */ ((uint32_t)0x05007b49 | ((uint32_t)(17) << 27)) /* 0.312617576 */,
  /* 2881 */ ((uint32_t)0x0501130e | ((uint32_t)(17) << 27)) /* 0.312762314 */,
  /* 2882 */ ((uint32_t)0x0501aad8 | ((uint32_t)(17) << 27)) /* 0.312907070 */,
  /* 2883 */ ((uint32_t)0x050242a6 | ((uint32_t)(17) << 27)) /* 0.313051842 */,
  /* 2884 */ ((uint32_t)0x0502da78 | ((uint32_t)(17) << 27)) /* 0.313196631 */,
  /* 2885 */ ((uint32_t)0x0503724f | ((uint32_t)(17) << 27)) /* 0.313341437 */,
  /* 2886 */ ((uint32_t)0x05040a2b | ((uint32_t)(17) << 27)) /* 0.313486259 */,
  /* 2887 */ ((uint32_t)0x0504a20b | ((uint32_t)(17) << 27)) /* 0.313631098 */,
  /* 2888 */ ((uint32_t)0x050539ef | ((uint32_t)(17) << 27)) /* 0.313775954 */,
  /* 2889 */ ((uint32_t)0x0505d1d8 | ((uint32_t)(17) << 27)) /* 0.313920827 */,
  /* 2890 */ ((uint32_t)0x050669c5 | ((uint32_t)(17) << 27)) /* 0.314065716 */,
  /* 2891 */ ((uint32_t)0x050701b7 | ((uint32_t)(17) << 27)) /* 0.314210622 */,
  /* 2892 */ ((uint32_t)0x050799ae | ((uint32_t)(17) << 27)) /* 0.314355545 */,
  /* 2893 */ ((uint32_t)0x050831a9 | ((uint32_t)(17) << 27)) /* 0.314500484 */,
  /* 2894 */ ((uint32_t)0x0508c9a8 | ((uint32_t)(17) << 27)) /* 0.314645440 */,
  /* 2895 */ ((uint32_t)0x050961ac | ((uint32_t)(17) << 27)) /* 0.314790413 */,

  /* 2896 */ ((uint32_t)0x0509f9b4 | ((uint32_t)(17) << 27)) /* 0.314935403 */,
  /* 2897 */ ((uint32_t)0x050a91c1 | ((uint32_t)(17) << 27)) /* 0.315080409 */,
  /* 2898 */ ((uint32_t)0x050b29d2 | ((uint32_t)(17) << 27)) /* 0.315225432 */,
  /* 2899 */ ((uint32_t)0x050bc1e8 | ((uint32_t)(17) << 27)) /* 0.315370472 */,
  /* 2900 */ ((uint32_t)0x050c5a02 | ((uint32_t)(17) << 27)) /* 0.315515528 */,
  /* 2901 */ ((uint32_t)0x050cf221 | ((uint32_t)(17) << 27)) /* 0.315660601 */,
  /* 2902 */ ((uint32_t)0x050d8a44 | ((uint32_t)(17) << 27)) /* 0.315805690 */,
  /* 2903 */ ((uint32_t)0x050e226c | ((uint32_t)(17) << 27)) /* 0.315950797 */,
  /* 2904 */ ((uint32_t)0x050eba98 | ((uint32_t)(17) << 27)) /* 0.316095920 */,
  /* 2905 */ ((uint32_t)0x050f52c9 | ((uint32_t)(17) << 27)) /* 0.316241059 */,
  /* 2906 */ ((uint32_t)0x050feafe | ((uint32_t)(17) << 27)) /* 0.316386216 */,
  /* 2907 */ ((uint32_t)0x05108337 | ((uint32_t)(17) << 27)) /* 0.316531388 */,
  /* 2908 */ ((uint32_t)0x05111b75 | ((uint32_t)(17) << 27)) /* 0.316676578 */,
  /* 2909 */ ((uint32_t)0x0511b3b8 | ((uint32_t)(17) << 27)) /* 0.316821784 */,
  /* 2910 */ ((uint32_t)0x05124bff | ((uint32_t)(17) << 27)) /* 0.316967007 */,
  /* 2911 */ ((uint32_t)0x0512e44a | ((uint32_t)(17) << 27)) /* 0.317112247 */,

  /* 2912 */ ((uint32_t)0x05137c9a | ((uint32_t)(17) << 27)) /* 0.317257503 */,
  /* 2913 */ ((uint32_t)0x051414ee | ((uint32_t)(17) << 27)) /* 0.317402775 */,
  /* 2914 */ ((uint32_t)0x0514ad47 | ((uint32_t)(17) << 27)) /* 0.317548065 */,
  /* 2915 */ ((uint32_t)0x051545a5 | ((uint32_t)(17) << 27)) /* 0.317693371 */,
  /* 2916 */ ((uint32_t)0x0515de06 | ((uint32_t)(17) << 27)) /* 0.317838693 */,
  /* 2917 */ ((uint32_t)0x0516766d | ((uint32_t)(17) << 27)) /* 0.317984033 */,
  /* 2918 */ ((uint32_t)0x05170ed7 | ((uint32_t)(17) << 27)) /* 0.318129388 */,
  /* 2919 */ ((uint32_t)0x0517a746 | ((uint32_t)(17) << 27)) /* 0.318274761 */,
  /* 2920 */ ((uint32_t)0x05183fba | ((uint32_t)(17) << 27)) /* 0.318420150 */,
  /* 2921 */ ((uint32_t)0x0518d832 | ((uint32_t)(17) << 27)) /* 0.318565555 */,
  /* 2922 */ ((uint32_t)0x051970ae | ((uint32_t)(17) << 27)) /* 0.318710978 */,
  /* 2923 */ ((uint32_t)0x051a092f | ((uint32_t)(17) << 27)) /* 0.318856416 */,
  /* 2924 */ ((uint32_t)0x051aa1b5 | ((uint32_t)(17) << 27)) /* 0.319001872 */,
  /* 2925 */ ((uint32_t)0x051b3a3f | ((uint32_t)(17) << 27)) /* 0.319147344 */,
  /* 2926 */ ((uint32_t)0x051bd2cd | ((uint32_t)(17) << 27)) /* 0.319292832 */,
  /* 2927 */ ((uint32_t)0x051c6b60 | ((uint32_t)(17) << 27)) /* 0.319438338 */,

  /* 2928 */ ((uint32_t)0x051d03f7 | ((uint32_t)(17) << 27)) /* 0.319583859 */,
  /* 2929 */ ((uint32_t)0x051d9c92 | ((uint32_t)(17) << 27)) /* 0.319729398 */,
  /* 2930 */ ((uint32_t)0x051e3532 | ((uint32_t)(17) << 27)) /* 0.319874952 */,
  /* 2931 */ ((uint32_t)0x051ecdd7 | ((uint32_t)(17) << 27)) /* 0.320020524 */,
  /* 2932 */ ((uint32_t)0x051f6680 | ((uint32_t)(17) << 27)) /* 0.320166112 */,
  /* 2933 */ ((uint32_t)0x051fff2d | ((uint32_t)(17) << 27)) /* 0.320311716 */,
  /* 2934 */ ((uint32_t)0x052097df | ((uint32_t)(17) << 27)) /* 0.320457337 */,
  /* 2935 */ ((uint32_t)0x05213095 | ((uint32_t)(17) << 27)) /* 0.320602975 */,
  /* 2936 */ ((uint32_t)0x0521c950 | ((uint32_t)(17) << 27)) /* 0.320748629 */,
  /* 2937 */ ((uint32_t)0x0522620f | ((uint32_t)(17) << 27)) /* 0.320894300 */,
  /* 2938 */ ((uint32_t)0x0522fad3 | ((uint32_t)(17) << 27)) /* 0.321039987 */,
  /* 2939 */ ((uint32_t)0x0523939b | ((uint32_t)(17) << 27)) /* 0.321185691 */,
  /* 2940 */ ((uint32_t)0x05242c68 | ((uint32_t)(17) << 27)) /* 0.321331411 */,
  /* 2941 */ ((uint32_t)0x0524c538 | ((uint32_t)(17) << 27)) /* 0.321477148 */,
  /* 2942 */ ((uint32_t)0x05255e0e | ((uint32_t)(17) << 27)) /* 0.321622901 */,
  /* 2943 */ ((uint32_t)0x0525f6e8 | ((uint32_t)(17) << 27)) /* 0.321768671 */,

  /* 2944 */ ((uint32_t)0x05268fc6 | ((uint32_t)(17) << 27)) /* 0.321914457 */,
  /* 2945 */ ((uint32_t)0x052728a9 | ((uint32_t)(17) << 27)) /* 0.322060260 */,
  /* 2946 */ ((uint32_t)0x0527c190 | ((uint32_t)(17) << 27)) /* 0.322206079 */,
  /* 2947 */ ((uint32_t)0x05285a7b | ((uint32_t)(17) << 27)) /* 0.322351915 */,
  /* 2948 */ ((uint32_t)0x0528f36b | ((uint32_t)(17) << 27)) /* 0.322497768 */,
  /* 2949 */ ((uint32_t)0x05298c5f | ((uint32_t)(17) << 27)) /* 0.322643636 */,
  /* 2950 */ ((uint32_t)0x052a2558 | ((uint32_t)(17) << 27)) /* 0.322789522 */,
  /* 2951 */ ((uint32_t)0x052abe55 | ((uint32_t)(17) << 27)) /* 0.322935424 */,
  /* 2952 */ ((uint32_t)0x052b5757 | ((uint32_t)(17) << 27)) /* 0.323081342 */,
  /* 2953 */ ((uint32_t)0x052bf05d | ((uint32_t)(17) << 27)) /* 0.323227277 */,
  /* 2954 */ ((uint32_t)0x052c8968 | ((uint32_t)(17) << 27)) /* 0.323373228 */,
  /* 2955 */ ((uint32_t)0x052d2277 | ((uint32_t)(17) << 27)) /* 0.323519196 */,
  /* 2956 */ ((uint32_t)0x052dbb8a | ((uint32_t)(17) << 27)) /* 0.323665180 */,
  /* 2957 */ ((uint32_t)0x052e54a2 | ((uint32_t)(17) << 27)) /* 0.323811180 */,
  /* 2958 */ ((uint32_t)0x052eedbe | ((uint32_t)(17) << 27)) /* 0.323957197 */,
  /* 2959 */ ((uint32_t)0x052f86de | ((uint32_t)(17) << 27)) /* 0.324103231 */,

  /* 2960 */ ((uint32_t)0x05302003 | ((uint32_t)(17) << 27)) /* 0.324249281 */,
  /* 2961 */ ((uint32_t)0x0530b92d | ((uint32_t)(17) << 27)) /* 0.324395347 */,
  /* 2962 */ ((uint32_t)0x0531525b | ((uint32_t)(17) << 27)) /* 0.324541430 */,
  /* 2963 */ ((uint32_t)0x0531eb8d | ((uint32_t)(17) << 27)) /* 0.324687530 */,
  /* 2964 */ ((uint32_t)0x053284c4 | ((uint32_t)(17) << 27)) /* 0.324833646 */,
  /* 2965 */ ((uint32_t)0x05331dff | ((uint32_t)(17) << 27)) /* 0.324979778 */,
  /* 2966 */ ((uint32_t)0x0533b73e | ((uint32_t)(17) << 27)) /* 0.325125926 */,
  /* 2967 */ ((uint32_t)0x05345082 | ((uint32_t)(17) << 27)) /* 0.325272091 */,
  /* 2968 */ ((uint32_t)0x0534e9ca | ((uint32_t)(17) << 27)) /* 0.325418273 */,
  /* 2969 */ ((uint32_t)0x05358317 | ((uint32_t)(17) << 27)) /* 0.325564471 */,
  /* 2970 */ ((uint32_t)0x05361c68 | ((uint32_t)(17) << 27)) /* 0.325710685 */,
  /* 2971 */ ((uint32_t)0x0536b5be | ((uint32_t)(17) << 27)) /* 0.325856916 */,
  /* 2972 */ ((uint32_t)0x05374f17 | ((uint32_t)(17) << 27)) /* 0.326003163 */,
  /* 2973 */ ((uint32_t)0x0537e876 | ((uint32_t)(17) << 27)) /* 0.326149427 */,
  /* 2974 */ ((uint32_t)0x053881d9 | ((uint32_t)(17) << 27)) /* 0.326295707 */,
  /* 2975 */ ((uint32_t)0x05391b40 | ((uint32_t)(17) << 27)) /* 0.326442003 */,

  /* 2976 */ ((uint32_t)0x0539b4ab | ((uint32_t)(17) << 27)) /* 0.326588316 */,
  /* 2977 */ ((uint32_t)0x053a4e1b | ((uint32_t)(17) << 27)) /* 0.326734645 */,
  /* 2978 */ ((uint32_t)0x053ae78f | ((uint32_t)(17) << 27)) /* 0.326880990 */,
  /* 2979 */ ((uint32_t)0x053b8108 | ((uint32_t)(17) << 27)) /* 0.327027352 */,
  /* 2980 */ ((uint32_t)0x053c1a85 | ((uint32_t)(17) << 27)) /* 0.327173730 */,
  /* 2981 */ ((uint32_t)0x053cb407 | ((uint32_t)(17) << 27)) /* 0.327320125 */,
  /* 2982 */ ((uint32_t)0x053d4d8d | ((uint32_t)(17) << 27)) /* 0.327466536 */,
  /* 2983 */ ((uint32_t)0x053de717 | ((uint32_t)(17) << 27)) /* 0.327612963 */,
  /* 2984 */ ((uint32_t)0x053e80a6 | ((uint32_t)(17) << 27)) /* 0.327759407 */,
  /* 2985 */ ((uint32_t)0x053f1a39 | ((uint32_t)(17) << 27)) /* 0.327905867 */,
  /* 2986 */ ((uint32_t)0x053fb3d0 | ((uint32_t)(17) << 27)) /* 0.328052344 */,
  /* 2987 */ ((uint32_t)0x05404d6c | ((uint32_t)(17) << 27)) /* 0.328198837 */,
  /* 2988 */ ((uint32_t)0x0540e70c | ((uint32_t)(17) << 27)) /* 0.328345346 */,
  /* 2989 */ ((uint32_t)0x054180b1 | ((uint32_t)(17) << 27)) /* 0.328491871 */,
  /* 2990 */ ((uint32_t)0x05421a5a | ((uint32_t)(17) << 27)) /* 0.328638413 */,
  /* 2991 */ ((uint32_t)0x0542b407 | ((uint32_t)(17) << 27)) /* 0.328784971 */,

  /* 2992 */ ((uint32_t)0x05434db9 | ((uint32_t)(17) << 27)) /* 0.328931546 */,
  /* 2993 */ ((uint32_t)0x0543e76f | ((uint32_t)(17) << 27)) /* 0.329078137 */,
  /* 2994 */ ((uint32_t)0x0544812a | ((uint32_t)(17) << 27)) /* 0.329224744 */,
  /* 2995 */ ((uint32_t)0x05451ae9 | ((uint32_t)(17) << 27)) /* 0.329371367 */,
  /* 2996 */ ((uint32_t)0x0545b4ac | ((uint32_t)(17) << 27)) /* 0.329518007 */,
  /* 2997 */ ((uint32_t)0x05464e74 | ((uint32_t)(17) << 27)) /* 0.329664663 */,
  /* 2998 */ ((uint32_t)0x0546e840 | ((uint32_t)(17) << 27)) /* 0.329811336 */,
  /* 2999 */ ((uint32_t)0x05478211 | ((uint32_t)(17) << 27)) /* 0.329958024 */,
  /* 3000 */ ((uint32_t)0x05481be5 | ((uint32_t)(17) << 27)) /* 0.330104730 */,
  /* 3001 */ ((uint32_t)0x0548b5bf | ((uint32_t)(17) << 27)) /* 0.330251451 */,
  /* 3002 */ ((uint32_t)0x05494f9c | ((uint32_t)(17) << 27)) /* 0.330398189 */,
  /* 3003 */ ((uint32_t)0x0549e97e | ((uint32_t)(17) << 27)) /* 0.330544943 */,
  /* 3004 */ ((uint32_t)0x054a8364 | ((uint32_t)(17) << 27)) /* 0.330691713 */,
  /* 3005 */ ((uint32_t)0x054b1d4f | ((uint32_t)(17) << 27)) /* 0.330838499 */,
  /* 3006 */ ((uint32_t)0x054bb73e | ((uint32_t)(17) << 27)) /* 0.330985302 */,
  /* 3007 */ ((uint32_t)0x054c5132 | ((uint32_t)(17) << 27)) /* 0.331132121 */,

  /* 3008 */ ((uint32_t)0x054ceb2a | ((uint32_t)(17) << 27)) /* 0.331278957 */,
  /* 3009 */ ((uint32_t)0x054d8526 | ((uint32_t)(17) << 27)) /* 0.331425808 */,
  /* 3010 */ ((uint32_t)0x054e1f26 | ((uint32_t)(17) << 27)) /* 0.331572676 */,
  /* 3011 */ ((uint32_t)0x054eb92b | ((uint32_t)(17) << 27)) /* 0.331719560 */,
  /* 3012 */ ((uint32_t)0x054f5334 | ((uint32_t)(17) << 27)) /* 0.331866461 */,
  /* 3013 */ ((uint32_t)0x054fed42 | ((uint32_t)(17) << 27)) /* 0.332013377 */,
  /* 3014 */ ((uint32_t)0x05508754 | ((uint32_t)(17) << 27)) /* 0.332160310 */,
  /* 3015 */ ((uint32_t)0x0551216b | ((uint32_t)(17) << 27)) /* 0.332307260 */,
  /* 3016 */ ((uint32_t)0x0551bb85 | ((uint32_t)(17) << 27)) /* 0.332454225 */,
  /* 3017 */ ((uint32_t)0x055255a4 | ((uint32_t)(17) << 27)) /* 0.332601207 */,
  /* 3018 */ ((uint32_t)0x0552efc8 | ((uint32_t)(17) << 27)) /* 0.332748205 */,
  /* 3019 */ ((uint32_t)0x055389f0 | ((uint32_t)(17) << 27)) /* 0.332895219 */,
  /* 3020 */ ((uint32_t)0x0554241c | ((uint32_t)(17) << 27)) /* 0.333042249 */,
  /* 3021 */ ((uint32_t)0x0554be4c | ((uint32_t)(17) << 27)) /* 0.333189296 */,
  /* 3022 */ ((uint32_t)0x05555881 | ((uint32_t)(17) << 27)) /* 0.333336359 */,
  /* 3023 */ ((uint32_t)0x0555f2ba | ((uint32_t)(17) << 27)) /* 0.333483438 */,

  /* 3024 */ ((uint32_t)0x05568cf8 | ((uint32_t)(17) << 27)) /* 0.333630533 */,
  /* 3025 */ ((uint32_t)0x0557273a | ((uint32_t)(17) << 27)) /* 0.333777645 */,
  /* 3026 */ ((uint32_t)0x0557c180 | ((uint32_t)(17) << 27)) /* 0.333924772 */,
  /* 3027 */ ((uint32_t)0x05585bcb | ((uint32_t)(17) << 27)) /* 0.334071916 */,
  /* 3028 */ ((uint32_t)0x0558f61a | ((uint32_t)(17) << 27)) /* 0.334219076 */,
  /* 3029 */ ((uint32_t)0x0559906d | ((uint32_t)(17) << 27)) /* 0.334366253 */,
  /* 3030 */ ((uint32_t)0x055a2ac5 | ((uint32_t)(17) << 27)) /* 0.334513445 */,
  /* 3031 */ ((uint32_t)0x055ac521 | ((uint32_t)(17) << 27)) /* 0.334660654 */,
  /* 3032 */ ((uint32_t)0x055b5f81 | ((uint32_t)(17) << 27)) /* 0.334807879 */,
  /* 3033 */ ((uint32_t)0x055bf9e6 | ((uint32_t)(17) << 27)) /* 0.334955120 */,
  /* 3034 */ ((uint32_t)0x055c944f | ((uint32_t)(17) << 27)) /* 0.335102377 */,
  /* 3035 */ ((uint32_t)0x055d2ebd | ((uint32_t)(17) << 27)) /* 0.335249651 */,
  /* 3036 */ ((uint32_t)0x055dc92e | ((uint32_t)(17) << 27)) /* 0.335396941 */,
  /* 3037 */ ((uint32_t)0x055e63a5 | ((uint32_t)(17) << 27)) /* 0.335544246 */,
  /* 3038 */ ((uint32_t)0x055efe1f | ((uint32_t)(17) << 27)) /* 0.335691568 */,
  /* 3039 */ ((uint32_t)0x055f989e | ((uint32_t)(17) << 27)) /* 0.335838906 */,

  /* 3040 */ ((uint32_t)0x05603321 | ((uint32_t)(17) << 27)) /* 0.335986261 */,
  /* 3041 */ ((uint32_t)0x0560cda8 | ((uint32_t)(17) << 27)) /* 0.336133631 */,
  /* 3042 */ ((uint32_t)0x05616834 | ((uint32_t)(17) << 27)) /* 0.336281018 */,
  /* 3043 */ ((uint32_t)0x056202c4 | ((uint32_t)(17) << 27)) /* 0.336428421 */,
  /* 3044 */ ((uint32_t)0x05629d59 | ((uint32_t)(17) << 27)) /* 0.336575840 */,
  /* 3045 */ ((uint32_t)0x056337f2 | ((uint32_t)(17) << 27)) /* 0.336723275 */,
  /* 3046 */ ((uint32_t)0x0563d28f | ((uint32_t)(17) << 27)) /* 0.336870726 */,
  /* 3047 */ ((uint32_t)0x05646d30 | ((uint32_t)(17) << 27)) /* 0.337018193 */,
  /* 3048 */ ((uint32_t)0x056507d6 | ((uint32_t)(17) << 27)) /* 0.337165677 */,
  /* 3049 */ ((uint32_t)0x0565a280 | ((uint32_t)(17) << 27)) /* 0.337313176 */,
  /* 3050 */ ((uint32_t)0x05663d2f | ((uint32_t)(17) << 27)) /* 0.337460692 */,
  /* 3051 */ ((uint32_t)0x0566d7e1 | ((uint32_t)(17) << 27)) /* 0.337608224 */,
  /* 3052 */ ((uint32_t)0x05677298 | ((uint32_t)(17) << 27)) /* 0.337755772 */,
  /* 3053 */ ((uint32_t)0x05680d54 | ((uint32_t)(17) << 27)) /* 0.337903336 */,
  /* 3054 */ ((uint32_t)0x0568a814 | ((uint32_t)(17) << 27)) /* 0.338050916 */,
  /* 3055 */ ((uint32_t)0x056942d8 | ((uint32_t)(17) << 27)) /* 0.338198513 */,

  /* 3056 */ ((uint32_t)0x0569dda0 | ((uint32_t)(17) << 27)) /* 0.338346125 */,
  /* 3057 */ ((uint32_t)0x056a786d | ((uint32_t)(17) << 27)) /* 0.338493753 */,
  /* 3058 */ ((uint32_t)0x056b133e | ((uint32_t)(17) << 27)) /* 0.338641398 */,
  /* 3059 */ ((uint32_t)0x056bae13 | ((uint32_t)(17) << 27)) /* 0.338789059 */,
  /* 3060 */ ((uint32_t)0x056c48ed | ((uint32_t)(17) << 27)) /* 0.338936736 */,
  /* 3061 */ ((uint32_t)0x056ce3cb | ((uint32_t)(17) << 27)) /* 0.339084429 */,
  /* 3062 */ ((uint32_t)0x056d7ead | ((uint32_t)(17) << 27)) /* 0.339232138 */,
  /* 3063 */ ((uint32_t)0x056e1994 | ((uint32_t)(17) << 27)) /* 0.339379863 */,
  /* 3064 */ ((uint32_t)0x056eb47f | ((uint32_t)(17) << 27)) /* 0.339527604 */,
  /* 3065 */ ((uint32_t)0x056f4f6e | ((uint32_t)(17) << 27)) /* 0.339675361 */,
  /* 3066 */ ((uint32_t)0x056fea62 | ((uint32_t)(17) << 27)) /* 0.339823134 */,
  /* 3067 */ ((uint32_t)0x0570855a | ((uint32_t)(17) << 27)) /* 0.339970924 */,
  /* 3068 */ ((uint32_t)0x05712056 | ((uint32_t)(17) << 27)) /* 0.340118729 */,
  /* 3069 */ ((uint32_t)0x0571bb56 | ((uint32_t)(17) << 27)) /* 0.340266550 */,
  /* 3070 */ ((uint32_t)0x0572565b | ((uint32_t)(17) << 27)) /* 0.340414388 */,
  /* 3071 */ ((uint32_t)0x0572f164 | ((uint32_t)(17) << 27)) /* 0.340562242 */,

  /* 3072 */ ((uint32_t)0x05738c72 | ((uint32_t)(17) << 27)) /* 0.340710111 */,
  /* 3073 */ ((uint32_t)0x05742784 | ((uint32_t)(17) << 27)) /* 0.340857997 */,
  /* 3074 */ ((uint32_t)0x0574c29a | ((uint32_t)(17) << 27)) /* 0.341005899 */,
  /* 3075 */ ((uint32_t)0x05755db4 | ((uint32_t)(17) << 27)) /* 0.341153816 */,
  /* 3076 */ ((uint32_t)0x0575f8d3 | ((uint32_t)(17) << 27)) /* 0.341301750 */,
  /* 3077 */ ((uint32_t)0x057693f6 | ((uint32_t)(17) << 27)) /* 0.341449700 */,
  /* 3078 */ ((uint32_t)0x05772f1d | ((uint32_t)(17) << 27)) /* 0.341597666 */,
  /* 3079 */ ((uint32_t)0x0577ca49 | ((uint32_t)(17) << 27)) /* 0.341745648 */,
  /* 3080 */ ((uint32_t)0x05786578 | ((uint32_t)(17) << 27)) /* 0.341893646 */,
  /* 3081 */ ((uint32_t)0x057900ad | ((uint32_t)(17) << 27)) /* 0.342041659 */,
  /* 3082 */ ((uint32_t)0x05799be5 | ((uint32_t)(17) << 27)) /* 0.342189689 */,
  /* 3083 */ ((uint32_t)0x057a3722 | ((uint32_t)(17) << 27)) /* 0.342337735 */,
  /* 3084 */ ((uint32_t)0x057ad263 | ((uint32_t)(17) << 27)) /* 0.342485797 */,
  /* 3085 */ ((uint32_t)0x057b6da8 | ((uint32_t)(17) << 27)) /* 0.342633875 */,
  /* 3086 */ ((uint32_t)0x057c08f2 | ((uint32_t)(17) << 27)) /* 0.342781969 */,
  /* 3087 */ ((uint32_t)0x057ca440 | ((uint32_t)(17) << 27)) /* 0.342930079 */,

  /* 3088 */ ((uint32_t)0x057d3f92 | ((uint32_t)(17) << 27)) /* 0.343078205 */,
  /* 3089 */ ((uint32_t)0x057ddae9 | ((uint32_t)(17) << 27)) /* 0.343226347 */,
  /* 3090 */ ((uint32_t)0x057e7644 | ((uint32_t)(17) << 27)) /* 0.343374505 */,
  /* 3091 */ ((uint32_t)0x057f11a3 | ((uint32_t)(17) << 27)) /* 0.343522679 */,
  /* 3092 */ ((uint32_t)0x057fad06 | ((uint32_t)(17) << 27)) /* 0.343670869 */,
  /* 3093 */ ((uint32_t)0x0580486e | ((uint32_t)(17) << 27)) /* 0.343819075 */,
  /* 3094 */ ((uint32_t)0x0580e3da | ((uint32_t)(17) << 27)) /* 0.343967296 */,
  /* 3095 */ ((uint32_t)0x05817f4a | ((uint32_t)(17) << 27)) /* 0.344115534 */,
  /* 3096 */ ((uint32_t)0x05821abf | ((uint32_t)(17) << 27)) /* 0.344263788 */,
  /* 3097 */ ((uint32_t)0x0582b638 | ((uint32_t)(17) << 27)) /* 0.344412058 */,
  /* 3098 */ ((uint32_t)0x058351b5 | ((uint32_t)(17) << 27)) /* 0.344560343 */,
  /* 3099 */ ((uint32_t)0x0583ed36 | ((uint32_t)(17) << 27)) /* 0.344708645 */,
  /* 3100 */ ((uint32_t)0x058488bc | ((uint32_t)(17) << 27)) /* 0.344856963 */,
  /* 3101 */ ((uint32_t)0x05852446 | ((uint32_t)(17) << 27)) /* 0.345005296 */,
  /* 3102 */ ((uint32_t)0x0585bfd4 | ((uint32_t)(17) << 27)) /* 0.345153646 */,
  /* 3103 */ ((uint32_t)0x05865b67 | ((uint32_t)(17) << 27)) /* 0.345302011 */,

  /* 3104 */ ((uint32_t)0x0586f6fd | ((uint32_t)(17) << 27)) /* 0.345450393 */,
  /* 3105 */ ((uint32_t)0x05879298 | ((uint32_t)(17) << 27)) /* 0.345598790 */,
  /* 3106 */ ((uint32_t)0x05882e38 | ((uint32_t)(17) << 27)) /* 0.345747203 */,
  /* 3107 */ ((uint32_t)0x0588c9dc | ((uint32_t)(17) << 27)) /* 0.345895632 */,
  /* 3108 */ ((uint32_t)0x05896583 | ((uint32_t)(17) << 27)) /* 0.346044077 */,
  /* 3109 */ ((uint32_t)0x058a0130 | ((uint32_t)(17) << 27)) /* 0.346192538 */,
  /* 3110 */ ((uint32_t)0x058a9ce0 | ((uint32_t)(17) << 27)) /* 0.346341015 */,
  /* 3111 */ ((uint32_t)0x058b3895 | ((uint32_t)(17) << 27)) /* 0.346489508 */,
  /* 3112 */ ((uint32_t)0x058bd44e | ((uint32_t)(17) << 27)) /* 0.346638017 */,
  /* 3113 */ ((uint32_t)0x058c700b | ((uint32_t)(17) << 27)) /* 0.346786542 */,
  /* 3114 */ ((uint32_t)0x058d0bcd | ((uint32_t)(17) << 27)) /* 0.346935082 */,
  /* 3115 */ ((uint32_t)0x058da793 | ((uint32_t)(17) << 27)) /* 0.347083639 */,
  /* 3116 */ ((uint32_t)0x058e435d | ((uint32_t)(17) << 27)) /* 0.347232211 */,
  /* 3117 */ ((uint32_t)0x058edf2b | ((uint32_t)(17) << 27)) /* 0.347380799 */,
  /* 3118 */ ((uint32_t)0x058f7afe | ((uint32_t)(17) << 27)) /* 0.347529403 */,
  /* 3119 */ ((uint32_t)0x059016d5 | ((uint32_t)(17) << 27)) /* 0.347678023 */,

  /* 3120 */ ((uint32_t)0x0590b2b0 | ((uint32_t)(17) << 27)) /* 0.347826659 */,
  /* 3121 */ ((uint32_t)0x05914e8f | ((uint32_t)(17) << 27)) /* 0.347975311 */,
  /* 3122 */ ((uint32_t)0x0591ea73 | ((uint32_t)(17) << 27)) /* 0.348123979 */,
  /* 3123 */ ((uint32_t)0x0592865b | ((uint32_t)(17) << 27)) /* 0.348272662 */,
  /* 3124 */ ((uint32_t)0x05932247 | ((uint32_t)(17) << 27)) /* 0.348421362 */,
  /* 3125 */ ((uint32_t)0x0593be37 | ((uint32_t)(17) << 27)) /* 0.348570077 */,
  /* 3126 */ ((uint32_t)0x05945a2c | ((uint32_t)(17) << 27)) /* 0.348718808 */,
  /* 3127 */ ((uint32_t)0x0594f625 | ((uint32_t)(17) << 27)) /* 0.348867555 */,
  /* 3128 */ ((uint32_t)0x05959222 | ((uint32_t)(17) << 27)) /* 0.349016318 */,
  /* 3129 */ ((uint32_t)0x05962e24 | ((uint32_t)(17) << 27)) /* 0.349165097 */,
  /* 3130 */ ((uint32_t)0x0596ca2a | ((uint32_t)(17) << 27)) /* 0.349313892 */,
  /* 3131 */ ((uint32_t)0x05976634 | ((uint32_t)(17) << 27)) /* 0.349462702 */,
  /* 3132 */ ((uint32_t)0x05980242 | ((uint32_t)(17) << 27)) /* 0.349611528 */,
  /* 3133 */ ((uint32_t)0x05989e54 | ((uint32_t)(17) << 27)) /* 0.349760370 */,
  /* 3134 */ ((uint32_t)0x05993a6b | ((uint32_t)(17) << 27)) /* 0.349909228 */,
  /* 3135 */ ((uint32_t)0x0599d686 | ((uint32_t)(17) << 27)) /* 0.350058102 */,

  /* 3136 */ ((uint32_t)0x059a72a5 | ((uint32_t)(17) << 27)) /* 0.350206992 */,
  /* 3137 */ ((uint32_t)0x059b0ec9 | ((uint32_t)(17) << 27)) /* 0.350355897 */,
  /* 3138 */ ((uint32_t)0x059baaf1 | ((uint32_t)(17) << 27)) /* 0.350504818 */,
  /* 3139 */ ((uint32_t)0x059c471d | ((uint32_t)(17) << 27)) /* 0.350653756 */,
  /* 3140 */ ((uint32_t)0x059ce34d | ((uint32_t)(17) << 27)) /* 0.350802708 */,
  /* 3141 */ ((uint32_t)0x059d7f81 | ((uint32_t)(17) << 27)) /* 0.350951677 */,
  /* 3142 */ ((uint32_t)0x059e1bba | ((uint32_t)(17) << 27)) /* 0.351100662 */,
  /* 3143 */ ((uint32_t)0x059eb7f7 | ((uint32_t)(17) << 27)) /* 0.351249662 */,
  /* 3144 */ ((uint32_t)0x059f5438 | ((uint32_t)(17) << 27)) /* 0.351398678 */,
  /* 3145 */ ((uint32_t)0x059ff07e | ((uint32_t)(17) << 27)) /* 0.351547710 */,
  /* 3146 */ ((uint32_t)0x05a08cc7 | ((uint32_t)(17) << 27)) /* 0.351696758 */,
  /* 3147 */ ((uint32_t)0x05a12915 | ((uint32_t)(17) << 27)) /* 0.351845821 */,
  /* 3148 */ ((uint32_t)0x05a1c567 | ((uint32_t)(17) << 27)) /* 0.351994901 */,
  /* 3149 */ ((uint32_t)0x05a261be | ((uint32_t)(17) << 27)) /* 0.352143996 */,
  /* 3150 */ ((uint32_t)0x05a2fe18 | ((uint32_t)(17) << 27)) /* 0.352293107 */,
  /* 3151 */ ((uint32_t)0x05a39a77 | ((uint32_t)(17) << 27)) /* 0.352442233 */,

  /* 3152 */ ((uint32_t)0x05a436da | ((uint32_t)(17) << 27)) /* 0.352591376 */,
  /* 3153 */ ((uint32_t)0x05a4d342 | ((uint32_t)(17) << 27)) /* 0.352740534 */,
  /* 3154 */ ((uint32_t)0x05a56fad | ((uint32_t)(17) << 27)) /* 0.352889708 */,
  /* 3155 */ ((uint32_t)0x05a60c1d | ((uint32_t)(17) << 27)) /* 0.353038898 */,
  /* 3156 */ ((uint32_t)0x05a6a891 | ((uint32_t)(17) << 27)) /* 0.353188103 */,
  /* 3157 */ ((uint32_t)0x05a7450a | ((uint32_t)(17) << 27)) /* 0.353337325 */,
  /* 3158 */ ((uint32_t)0x05a7e186 | ((uint32_t)(17) << 27)) /* 0.353486562 */,
  /* 3159 */ ((uint32_t)0x05a87e07 | ((uint32_t)(17) << 27)) /* 0.353635814 */,
  /* 3160 */ ((uint32_t)0x05a91a8c | ((uint32_t)(17) << 27)) /* 0.353785083 */,
  /* 3161 */ ((uint32_t)0x05a9b715 | ((uint32_t)(17) << 27)) /* 0.353934367 */,
  /* 3162 */ ((uint32_t)0x05aa53a2 | ((uint32_t)(17) << 27)) /* 0.354083667 */,
  /* 3163 */ ((uint32_t)0x05aaf034 | ((uint32_t)(17) << 27)) /* 0.354232983 */,
  /* 3164 */ ((uint32_t)0x05ab8cca | ((uint32_t)(17) << 27)) /* 0.354382314 */,
  /* 3165 */ ((uint32_t)0x05ac2964 | ((uint32_t)(17) << 27)) /* 0.354531662 */,
  /* 3166 */ ((uint32_t)0x05acc602 | ((uint32_t)(17) << 27)) /* 0.354681025 */,
  /* 3167 */ ((uint32_t)0x05ad62a5 | ((uint32_t)(17) << 27)) /* 0.354830403 */,

  /* 3168 */ ((uint32_t)0x05adff4c | ((uint32_t)(17) << 27)) /* 0.354979798 */,
  /* 3169 */ ((uint32_t)0x05ae9bf7 | ((uint32_t)(17) << 27)) /* 0.355129208 */,
  /* 3170 */ ((uint32_t)0x05af38a6 | ((uint32_t)(17) << 27)) /* 0.355278634 */,
  /* 3171 */ ((uint32_t)0x05afd559 | ((uint32_t)(17) << 27)) /* 0.355428075 */,
  /* 3172 */ ((uint32_t)0x05b07211 | ((uint32_t)(17) << 27)) /* 0.355577533 */,
  /* 3173 */ ((uint32_t)0x05b10ecd | ((uint32_t)(17) << 27)) /* 0.355727006 */,
  /* 3174 */ ((uint32_t)0x05b1ab8d | ((uint32_t)(17) << 27)) /* 0.355876494 */,
  /* 3175 */ ((uint32_t)0x05b24851 | ((uint32_t)(17) << 27)) /* 0.356025999 */,
  /* 3176 */ ((uint32_t)0x05b2e51a | ((uint32_t)(17) << 27)) /* 0.356175519 */,
  /* 3177 */ ((uint32_t)0x05b381e6 | ((uint32_t)(17) << 27)) /* 0.356325054 */,
  /* 3178 */ ((uint32_t)0x05b41eb7 | ((uint32_t)(17) << 27)) /* 0.356474606 */,
  /* 3179 */ ((uint32_t)0x05b4bb8c | ((uint32_t)(17) << 27)) /* 0.356624173 */,
  /* 3180 */ ((uint32_t)0x05b55866 | ((uint32_t)(17) << 27)) /* 0.356773756 */,
  /* 3181 */ ((uint32_t)0x05b5f543 | ((uint32_t)(17) << 27)) /* 0.356923354 */,
  /* 3182 */ ((uint32_t)0x05b69225 | ((uint32_t)(17) << 27)) /* 0.357072969 */,
  /* 3183 */ ((uint32_t)0x05b72f0b | ((uint32_t)(17) << 27)) /* 0.357222598 */,

  /* 3184 */ ((uint32_t)0x05b7cbf5 | ((uint32_t)(17) << 27)) /* 0.357372244 */,
  /* 3185 */ ((uint32_t)0x05b868e3 | ((uint32_t)(17) << 27)) /* 0.357521905 */,
  /* 3186 */ ((uint32_t)0x05b905d6 | ((uint32_t)(17) << 27)) /* 0.357671582 */,
  /* 3187 */ ((uint32_t)0x05b9a2cd | ((uint32_t)(17) << 27)) /* 0.357821275 */,
  /* 3188 */ ((uint32_t)0x05ba3fc8 | ((uint32_t)(17) << 27)) /* 0.357970983 */,
  /* 3189 */ ((uint32_t)0x05badcc7 | ((uint32_t)(17) << 27)) /* 0.358120707 */,
  /* 3190 */ ((uint32_t)0x05bb79ca | ((uint32_t)(17) << 27)) /* 0.358270446 */,
  /* 3191 */ ((uint32_t)0x05bc16d2 | ((uint32_t)(17) << 27)) /* 0.358420201 */,
  /* 3192 */ ((uint32_t)0x05bcb3de | ((uint32_t)(17) << 27)) /* 0.358569972 */,
  /* 3193 */ ((uint32_t)0x05bd50ee | ((uint32_t)(17) << 27)) /* 0.358719758 */,
  /* 3194 */ ((uint32_t)0x05bdee02 | ((uint32_t)(17) << 27)) /* 0.358869560 */,
  /* 3195 */ ((uint32_t)0x05be8b1a | ((uint32_t)(17) << 27)) /* 0.359019378 */,
  /* 3196 */ ((uint32_t)0x05bf2837 | ((uint32_t)(17) << 27)) /* 0.359169211 */,
  /* 3197 */ ((uint32_t)0x05bfc558 | ((uint32_t)(17) << 27)) /* 0.359319060 */,
  /* 3198 */ ((uint32_t)0x05c0627d | ((uint32_t)(17) << 27)) /* 0.359468925 */,
  /* 3199 */ ((uint32_t)0x05c0ffa6 | ((uint32_t)(17) << 27)) /* 0.359618805 */,

  /* 3200 */ ((uint32_t)0x05c19cd3 | ((uint32_t)(17) << 27)) /* 0.359768701 */,
  /* 3201 */ ((uint32_t)0x05c23a05 | ((uint32_t)(17) << 27)) /* 0.359918612 */,
  /* 3202 */ ((uint32_t)0x05c2d73a | ((uint32_t)(17) << 27)) /* 0.360068540 */,
  /* 3203 */ ((uint32_t)0x05c37474 | ((uint32_t)(17) << 27)) /* 0.360218482 */,
  /* 3204 */ ((uint32_t)0x05c411b2 | ((uint32_t)(17) << 27)) /* 0.360368440 */,
  /* 3205 */ ((uint32_t)0x05c4aef5 | ((uint32_t)(17) << 27)) /* 0.360518414 */,
  /* 3206 */ ((uint32_t)0x05c54c3b | ((uint32_t)(17) << 27)) /* 0.360668404 */,
  /* 3207 */ ((uint32_t)0x05c5e986 | ((uint32_t)(17) << 27)) /* 0.360818409 */,
  /* 3208 */ ((uint32_t)0x05c686d5 | ((uint32_t)(17) << 27)) /* 0.360968429 */,
  /* 3209 */ ((uint32_t)0x05c72428 | ((uint32_t)(17) << 27)) /* 0.361118466 */,
  /* 3210 */ ((uint32_t)0x05c7c17f | ((uint32_t)(17) << 27)) /* 0.361268517 */,
  /* 3211 */ ((uint32_t)0x05c85eda | ((uint32_t)(17) << 27)) /* 0.361418585 */,
  /* 3212 */ ((uint32_t)0x05c8fc3a | ((uint32_t)(17) << 27)) /* 0.361568668 */,
  /* 3213 */ ((uint32_t)0x05c9999e | ((uint32_t)(17) << 27)) /* 0.361718766 */,
  /* 3214 */ ((uint32_t)0x05ca3706 | ((uint32_t)(17) << 27)) /* 0.361868881 */,
  /* 3215 */ ((uint32_t)0x05cad472 | ((uint32_t)(17) << 27)) /* 0.362019010 */,

  /* 3216 */ ((uint32_t)0x05cb71e2 | ((uint32_t)(17) << 27)) /* 0.362169156 */,
  /* 3217 */ ((uint32_t)0x05cc0f57 | ((uint32_t)(17) << 27)) /* 0.362319316 */,
  /* 3218 */ ((uint32_t)0x05ccaccf | ((uint32_t)(17) << 27)) /* 0.362469493 */,
  /* 3219 */ ((uint32_t)0x05cd4a4c | ((uint32_t)(17) << 27)) /* 0.362619685 */,
  /* 3220 */ ((uint32_t)0x05cde7cd | ((uint32_t)(17) << 27)) /* 0.362769892 */,
  /* 3221 */ ((uint32_t)0x05ce8552 | ((uint32_t)(17) << 27)) /* 0.362920115 */,
  /* 3222 */ ((uint32_t)0x05cf22dc | ((uint32_t)(17) << 27)) /* 0.363070354 */,
  /* 3223 */ ((uint32_t)0x05cfc069 | ((uint32_t)(17) << 27)) /* 0.363220608 */,
  /* 3224 */ ((uint32_t)0x05d05dfb | ((uint32_t)(17) << 27)) /* 0.363370878 */,
  /* 3225 */ ((uint32_t)0x05d0fb91 | ((uint32_t)(17) << 27)) /* 0.363521163 */,
  /* 3226 */ ((uint32_t)0x05d1992b | ((uint32_t)(17) << 27)) /* 0.363671464 */,
  /* 3227 */ ((uint32_t)0x05d236c9 | ((uint32_t)(17) << 27)) /* 0.363821780 */,
  /* 3228 */ ((uint32_t)0x05d2d46c | ((uint32_t)(17) << 27)) /* 0.363972112 */,
  /* 3229 */ ((uint32_t)0x05d37212 | ((uint32_t)(17) << 27)) /* 0.364122459 */,
  /* 3230 */ ((uint32_t)0x05d40fbd | ((uint32_t)(17) << 27)) /* 0.364272822 */,
  /* 3231 */ ((uint32_t)0x05d4ad6c | ((uint32_t)(17) << 27)) /* 0.364423200 */,

  /* 3232 */ ((uint32_t)0x05d54b1f | ((uint32_t)(17) << 27)) /* 0.364573594 */,
  /* 3233 */ ((uint32_t)0x05d5e8d6 | ((uint32_t)(17) << 27)) /* 0.364724004 */,
  /* 3234 */ ((uint32_t)0x05d68691 | ((uint32_t)(17) << 27)) /* 0.364874429 */,
  /* 3235 */ ((uint32_t)0x05d72451 | ((uint32_t)(17) << 27)) /* 0.365024869 */,
  /* 3236 */ ((uint32_t)0x05d7c215 | ((uint32_t)(17) << 27)) /* 0.365175325 */,
  /* 3237 */ ((uint32_t)0x05d85fdc | ((uint32_t)(17) << 27)) /* 0.365325796 */,
  /* 3238 */ ((uint32_t)0x05d8fda8 | ((uint32_t)(17) << 27)) /* 0.365476283 */,
  /* 3239 */ ((uint32_t)0x05d99b79 | ((uint32_t)(17) << 27)) /* 0.365626786 */,
  /* 3240 */ ((uint32_t)0x05da394d | ((uint32_t)(17) << 27)) /* 0.365777304 */,
  /* 3241 */ ((uint32_t)0x05dad726 | ((uint32_t)(17) << 27)) /* 0.365927837 */,
  /* 3242 */ ((uint32_t)0x05db7502 | ((uint32_t)(17) << 27)) /* 0.366078386 */,
  /* 3243 */ ((uint32_t)0x05dc12e3 | ((uint32_t)(17) << 27)) /* 0.366228950 */,
  /* 3244 */ ((uint32_t)0x05dcb0c8 | ((uint32_t)(17) << 27)) /* 0.366379530 */,
  /* 3245 */ ((uint32_t)0x05dd4eb1 | ((uint32_t)(17) << 27)) /* 0.366530125 */,
  /* 3246 */ ((uint32_t)0x05ddec9e | ((uint32_t)(17) << 27)) /* 0.366680736 */,
  /* 3247 */ ((uint32_t)0x05de8a90 | ((uint32_t)(17) << 27)) /* 0.366831362 */,

  /* 3248 */ ((uint32_t)0x05df2885 | ((uint32_t)(17) << 27)) /* 0.366982004 */,
  /* 3249 */ ((uint32_t)0x05dfc67f | ((uint32_t)(17) << 27)) /* 0.367132661 */,
  /* 3250 */ ((uint32_t)0x05e0647d | ((uint32_t)(17) << 27)) /* 0.367283334 */,
  /* 3251 */ ((uint32_t)0x05e1027f | ((uint32_t)(17) << 27)) /* 0.367434022 */,
  /* 3252 */ ((uint32_t)0x05e1a085 | ((uint32_t)(17) << 27)) /* 0.367584725 */,
  /* 3253 */ ((uint32_t)0x05e23e8f | ((uint32_t)(17) << 27)) /* 0.367735444 */,
  /* 3254 */ ((uint32_t)0x05e2dc9e | ((uint32_t)(17) << 27)) /* 0.367886179 */,
  /* 3255 */ ((uint32_t)0x05e37ab0 | ((uint32_t)(17) << 27)) /* 0.368036929 */,
  /* 3256 */ ((uint32_t)0x05e418c7 | ((uint32_t)(17) << 27)) /* 0.368187694 */,
  /* 3257 */ ((uint32_t)0x05e4b6e2 | ((uint32_t)(17) << 27)) /* 0.368338475 */,
  /* 3258 */ ((uint32_t)0x05e55501 | ((uint32_t)(17) << 27)) /* 0.368489271 */,
  /* 3259 */ ((uint32_t)0x05e5f324 | ((uint32_t)(17) << 27)) /* 0.368640082 */,
  /* 3260 */ ((uint32_t)0x05e6914c | ((uint32_t)(17) << 27)) /* 0.368790909 */,
  /* 3261 */ ((uint32_t)0x05e72f77 | ((uint32_t)(17) << 27)) /* 0.368941752 */,
  /* 3262 */ ((uint32_t)0x05e7cda7 | ((uint32_t)(17) << 27)) /* 0.369092610 */,
  /* 3263 */ ((uint32_t)0x05e86bda | ((uint32_t)(17) << 27)) /* 0.369243483 */,

  /* 3264 */ ((uint32_t)0x05e90a12 | ((uint32_t)(17) << 27)) /* 0.369394372 */,
  /* 3265 */ ((uint32_t)0x05e9a84e | ((uint32_t)(17) << 27)) /* 0.369545276 */,
  /* 3266 */ ((uint32_t)0x05ea468e | ((uint32_t)(17) << 27)) /* 0.369696195 */,
  /* 3267 */ ((uint32_t)0x05eae4d3 | ((uint32_t)(17) << 27)) /* 0.369847130 */,
  /* 3268 */ ((uint32_t)0x05eb831b | ((uint32_t)(17) << 27)) /* 0.369998080 */,
  /* 3269 */ ((uint32_t)0x05ec2168 | ((uint32_t)(17) << 27)) /* 0.370149046 */,
  /* 3270 */ ((uint32_t)0x05ecbfb8 | ((uint32_t)(17) << 27)) /* 0.370300027 */,
  /* 3271 */ ((uint32_t)0x05ed5e0d | ((uint32_t)(17) << 27)) /* 0.370451024 */,
  /* 3272 */ ((uint32_t)0x05edfc66 | ((uint32_t)(17) << 27)) /* 0.370602036 */,
  /* 3273 */ ((uint32_t)0x05ee9ac3 | ((uint32_t)(17) << 27)) /* 0.370753063 */,
  /* 3274 */ ((uint32_t)0x05ef3924 | ((uint32_t)(17) << 27)) /* 0.370904105 */,
  /* 3275 */ ((uint32_t)0x05efd78a | ((uint32_t)(17) << 27)) /* 0.371055163 */,
  /* 3276 */ ((uint32_t)0x05f075f3 | ((uint32_t)(17) << 27)) /* 0.371206237 */,
  /* 3277 */ ((uint32_t)0x05f11461 | ((uint32_t)(17) << 27)) /* 0.371357326 */,
  /* 3278 */ ((uint32_t)0x05f1b2d3 | ((uint32_t)(17) << 27)) /* 0.371508430 */,
  /* 3279 */ ((uint32_t)0x05f25148 | ((uint32_t)(17) << 27)) /* 0.371659549 */,

  /* 3280 */ ((uint32_t)0x05f2efc2 | ((uint32_t)(17) << 27)) /* 0.371810684 */,
  /* 3281 */ ((uint32_t)0x05f38e40 | ((uint32_t)(17) << 27)) /* 0.371961834 */,
  /* 3282 */ ((uint32_t)0x05f42cc3 | ((uint32_t)(17) << 27)) /* 0.372113000 */,
  /* 3283 */ ((uint32_t)0x05f4cb49 | ((uint32_t)(17) << 27)) /* 0.372264181 */,
  /* 3284 */ ((uint32_t)0x05f569d3 | ((uint32_t)(17) << 27)) /* 0.372415377 */,
  /* 3285 */ ((uint32_t)0x05f60862 | ((uint32_t)(17) << 27)) /* 0.372566589 */,
  /* 3286 */ ((uint32_t)0x05f6a6f5 | ((uint32_t)(17) << 27)) /* 0.372717816 */,
  /* 3287 */ ((uint32_t)0x05f7458b | ((uint32_t)(17) << 27)) /* 0.372869058 */,
  /* 3288 */ ((uint32_t)0x05f7e426 | ((uint32_t)(17) << 27)) /* 0.373020316 */,
  /* 3289 */ ((uint32_t)0x05f882c5 | ((uint32_t)(17) << 27)) /* 0.373171589 */,
  /* 3290 */ ((uint32_t)0x05f92169 | ((uint32_t)(17) << 27)) /* 0.373322877 */,
  /* 3291 */ ((uint32_t)0x05f9c010 | ((uint32_t)(17) << 27)) /* 0.373474181 */,
  /* 3292 */ ((uint32_t)0x05fa5ebb | ((uint32_t)(17) << 27)) /* 0.373625500 */,
  /* 3293 */ ((uint32_t)0x05fafd6b | ((uint32_t)(17) << 27)) /* 0.373776834 */,
  /* 3294 */ ((uint32_t)0x05fb9c1e | ((uint32_t)(17) << 27)) /* 0.373928184 */,
  /* 3295 */ ((uint32_t)0x05fc3ad6 | ((uint32_t)(17) << 27)) /* 0.374079549 */,

  /* 3296 */ ((uint32_t)0x05fcd992 | ((uint32_t)(17) << 27)) /* 0.374230929 */,
  /* 3297 */ ((uint32_t)0x05fd7852 | ((uint32_t)(17) << 27)) /* 0.374382325 */,
  /* 3298 */ ((uint32_t)0x05fe1716 | ((uint32_t)(17) << 27)) /* 0.374533735 */,
  /* 3299 */ ((uint32_t)0x05feb5de | ((uint32_t)(17) << 27)) /* 0.374685162 */,
  /* 3300 */ ((uint32_t)0x05ff54aa | ((uint32_t)(17) << 27)) /* 0.374836603 */,
  /* 3301 */ ((uint32_t)0x05fff37b | ((uint32_t)(17) << 27)) /* 0.374988060 */,
  /* 3302 */ ((uint32_t)0x0600924f | ((uint32_t)(17) << 27)) /* 0.375139532 */,
  /* 3303 */ ((uint32_t)0x06013128 | ((uint32_t)(17) << 27)) /* 0.375291019 */,
  /* 3304 */ ((uint32_t)0x0601d004 | ((uint32_t)(17) << 27)) /* 0.375442522 */,
  /* 3305 */ ((uint32_t)0x06026ee5 | ((uint32_t)(17) << 27)) /* 0.375594040 */,
  /* 3306 */ ((uint32_t)0x06030dca | ((uint32_t)(17) << 27)) /* 0.375745573 */,
  /* 3307 */ ((uint32_t)0x0603acb3 | ((uint32_t)(17) << 27)) /* 0.375897122 */,
  /* 3308 */ ((uint32_t)0x06044ba0 | ((uint32_t)(17) << 27)) /* 0.376048685 */,
  /* 3309 */ ((uint32_t)0x0604ea91 | ((uint32_t)(17) << 27)) /* 0.376200265 */,
  /* 3310 */ ((uint32_t)0x06058987 | ((uint32_t)(17) << 27)) /* 0.376351859 */,
  /* 3311 */ ((uint32_t)0x06062880 | ((uint32_t)(17) << 27)) /* 0.376503468 */,

  /* 3312 */ ((uint32_t)0x0606c77d | ((uint32_t)(17) << 27)) /* 0.376655093 */,
  /* 3313 */ ((uint32_t)0x0607667f | ((uint32_t)(17) << 27)) /* 0.376806733 */,
  /* 3314 */ ((uint32_t)0x06080585 | ((uint32_t)(17) << 27)) /* 0.376958389 */,
  /* 3315 */ ((uint32_t)0x0608a48f | ((uint32_t)(17) << 27)) /* 0.377110059 */,
  /* 3316 */ ((uint32_t)0x0609439c | ((uint32_t)(17) << 27)) /* 0.377261745 */,
  /* 3317 */ ((uint32_t)0x0609e2ae | ((uint32_t)(17) << 27)) /* 0.377413446 */,
  /* 3318 */ ((uint32_t)0x060a81c4 | ((uint32_t)(17) << 27)) /* 0.377565163 */,
  /* 3319 */ ((uint32_t)0x060b20df | ((uint32_t)(17) << 27)) /* 0.377716894 */,
  /* 3320 */ ((uint32_t)0x060bbffd | ((uint32_t)(17) << 27)) /* 0.377868641 */,
  /* 3321 */ ((uint32_t)0x060c5f1f | ((uint32_t)(17) << 27)) /* 0.378020403 */,
  /* 3322 */ ((uint32_t)0x060cfe46 | ((uint32_t)(17) << 27)) /* 0.378172181 */,
  /* 3323 */ ((uint32_t)0x060d9d70 | ((uint32_t)(17) << 27)) /* 0.378323973 */,
  /* 3324 */ ((uint32_t)0x060e3c9f | ((uint32_t)(17) << 27)) /* 0.378475781 */,
  /* 3325 */ ((uint32_t)0x060edbd1 | ((uint32_t)(17) << 27)) /* 0.378627604 */,
  /* 3326 */ ((uint32_t)0x060f7b08 | ((uint32_t)(17) << 27)) /* 0.378779442 */,
  /* 3327 */ ((uint32_t)0x06101a43 | ((uint32_t)(17) << 27)) /* 0.378931296 */,

  /* 3328 */ ((uint32_t)0x0610b982 | ((uint32_t)(17) << 27)) /* 0.379083164 */,
  /* 3329 */ ((uint32_t)0x061158c5 | ((uint32_t)(17) << 27)) /* 0.379235048 */,
  /* 3330 */ ((uint32_t)0x0611f80c | ((uint32_t)(17) << 27)) /* 0.379386947 */,
  /* 3331 */ ((uint32_t)0x06129757 | ((uint32_t)(17) << 27)) /* 0.379538862 */,
  /* 3332 */ ((uint32_t)0x061336a6 | ((uint32_t)(17) << 27)) /* 0.379690791 */,
  /* 3333 */ ((uint32_t)0x0613d5fa | ((uint32_t)(17) << 27)) /* 0.379842736 */,
  /* 3334 */ ((uint32_t)0x06147551 | ((uint32_t)(17) << 27)) /* 0.379994696 */,
  /* 3335 */ ((uint32_t)0x061514ad | ((uint32_t)(17) << 27)) /* 0.380146671 */,
  /* 3336 */ ((uint32_t)0x0615b40c | ((uint32_t)(17) << 27)) /* 0.380298661 */,
  /* 3337 */ ((uint32_t)0x06165370 | ((uint32_t)(17) << 27)) /* 0.380450666 */,
  /* 3338 */ ((uint32_t)0x0616f2d8 | ((uint32_t)(17) << 27)) /* 0.380602687 */,
  /* 3339 */ ((uint32_t)0x06179243 | ((uint32_t)(17) << 27)) /* 0.380754723 */,
  /* 3340 */ ((uint32_t)0x061831b3 | ((uint32_t)(17) << 27)) /* 0.380906774 */,
  /* 3341 */ ((uint32_t)0x0618d127 | ((uint32_t)(17) << 27)) /* 0.381058840 */,
  /* 3342 */ ((uint32_t)0x0619709f | ((uint32_t)(17) << 27)) /* 0.381210921 */,
  /* 3343 */ ((uint32_t)0x061a101b | ((uint32_t)(17) << 27)) /* 0.381363018 */,

  /* 3344 */ ((uint32_t)0x061aaf9c | ((uint32_t)(17) << 27)) /* 0.381515130 */,
  /* 3345 */ ((uint32_t)0x061b4f20 | ((uint32_t)(17) << 27)) /* 0.381667257 */,
  /* 3346 */ ((uint32_t)0x061beea8 | ((uint32_t)(17) << 27)) /* 0.381819399 */,
  /* 3347 */ ((uint32_t)0x061c8e34 | ((uint32_t)(17) << 27)) /* 0.381971556 */,
  /* 3348 */ ((uint32_t)0x061d2dc5 | ((uint32_t)(17) << 27)) /* 0.382123728 */,
  /* 3349 */ ((uint32_t)0x061dcd59 | ((uint32_t)(17) << 27)) /* 0.382275916 */,
  /* 3350 */ ((uint32_t)0x061e6cf2 | ((uint32_t)(17) << 27)) /* 0.382428118 */,
  /* 3351 */ ((uint32_t)0x061f0c8f | ((uint32_t)(17) << 27)) /* 0.382580336 */,
  /* 3352 */ ((uint32_t)0x061fac2f | ((uint32_t)(17) << 27)) /* 0.382732569 */,
  /* 3353 */ ((uint32_t)0x06204bd4 | ((uint32_t)(17) << 27)) /* 0.382884817 */,
  /* 3354 */ ((uint32_t)0x0620eb7d | ((uint32_t)(17) << 27)) /* 0.383037080 */,
  /* 3355 */ ((uint32_t)0x06218b2a | ((uint32_t)(17) << 27)) /* 0.383189358 */,
  /* 3356 */ ((uint32_t)0x06222adb | ((uint32_t)(17) << 27)) /* 0.383341652 */,
  /* 3357 */ ((uint32_t)0x0622ca90 | ((uint32_t)(17) << 27)) /* 0.383493960 */,
  /* 3358 */ ((uint32_t)0x06236a49 | ((uint32_t)(17) << 27)) /* 0.383646284 */,
  /* 3359 */ ((uint32_t)0x06240a06 | ((uint32_t)(17) << 27)) /* 0.383798623 */,

  /* 3360 */ ((uint32_t)0x0624a9c7 | ((uint32_t)(17) << 27)) /* 0.383950977 */,
  /* 3361 */ ((uint32_t)0x0625498d | ((uint32_t)(17) << 27)) /* 0.384103346 */,
  /* 3362 */ ((uint32_t)0x0625e956 | ((uint32_t)(17) << 27)) /* 0.384255730 */,
  /* 3363 */ ((uint32_t)0x06268923 | ((uint32_t)(17) << 27)) /* 0.384408129 */,
  /* 3364 */ ((uint32_t)0x062728f5 | ((uint32_t)(17) << 27)) /* 0.384560544 */,
  /* 3365 */ ((uint32_t)0x0627c8ca | ((uint32_t)(17) << 27)) /* 0.384712973 */,
  /* 3366 */ ((uint32_t)0x062868a4 | ((uint32_t)(17) << 27)) /* 0.384865418 */,
  /* 3367 */ ((uint32_t)0x06290881 | ((uint32_t)(17) << 27)) /* 0.385017878 */,
  /* 3368 */ ((uint32_t)0x0629a863 | ((uint32_t)(17) << 27)) /* 0.385170352 */,
  /* 3369 */ ((uint32_t)0x062a4849 | ((uint32_t)(17) << 27)) /* 0.385322842 */,
  /* 3370 */ ((uint32_t)0x062ae832 | ((uint32_t)(17) << 27)) /* 0.385475347 */,
  /* 3371 */ ((uint32_t)0x062b8820 | ((uint32_t)(17) << 27)) /* 0.385627867 */,
  /* 3372 */ ((uint32_t)0x062c2812 | ((uint32_t)(17) << 27)) /* 0.385780402 */,
  /* 3373 */ ((uint32_t)0x062cc808 | ((uint32_t)(17) << 27)) /* 0.385932953 */,
  /* 3374 */ ((uint32_t)0x062d6802 | ((uint32_t)(17) << 27)) /* 0.386085518 */,
  /* 3375 */ ((uint32_t)0x062e0800 | ((uint32_t)(17) << 27)) /* 0.386238098 */,

  /* 3376 */ ((uint32_t)0x062ea802 | ((uint32_t)(17) << 27)) /* 0.386390694 */,
  /* 3377 */ ((uint32_t)0x062f4808 | ((uint32_t)(17) << 27)) /* 0.386543304 */,
  /* 3378 */ ((uint32_t)0x062fe812 | ((uint32_t)(17) << 27)) /* 0.386695930 */,
  /* 3379 */ ((uint32_t)0x06308820 | ((uint32_t)(17) << 27)) /* 0.386848570 */,
  /* 3380 */ ((uint32_t)0x06312832 | ((uint32_t)(17) << 27)) /* 0.387001226 */,
  /* 3381 */ ((uint32_t)0x0631c849 | ((uint32_t)(17) << 27)) /* 0.387153897 */,
  /* 3382 */ ((uint32_t)0x06326863 | ((uint32_t)(17) << 27)) /* 0.387306582 */,
  /* 3383 */ ((uint32_t)0x06330881 | ((uint32_t)(17) << 27)) /* 0.387459283 */,
  /* 3384 */ ((uint32_t)0x0633a8a3 | ((uint32_t)(17) << 27)) /* 0.387611999 */,
  /* 3385 */ ((uint32_t)0x063448ca | ((uint32_t)(17) << 27)) /* 0.387764730 */,
  /* 3386 */ ((uint32_t)0x0634e8f4 | ((uint32_t)(17) << 27)) /* 0.387917476 */,
  /* 3387 */ ((uint32_t)0x06358923 | ((uint32_t)(17) << 27)) /* 0.388070237 */,
  /* 3388 */ ((uint32_t)0x06362955 | ((uint32_t)(17) << 27)) /* 0.388223013 */,
  /* 3389 */ ((uint32_t)0x0636c98c | ((uint32_t)(17) << 27)) /* 0.388375804 */,
  /* 3390 */ ((uint32_t)0x063769c6 | ((uint32_t)(17) << 27)) /* 0.388528610 */,
  /* 3391 */ ((uint32_t)0x06380a05 | ((uint32_t)(17) << 27)) /* 0.388681431 */,

  /* 3392 */ ((uint32_t)0x0638aa48 | ((uint32_t)(17) << 27)) /* 0.388834268 */,
  /* 3393 */ ((uint32_t)0x06394a8e | ((uint32_t)(17) << 27)) /* 0.388987119 */,
  /* 3394 */ ((uint32_t)0x0639ead9 | ((uint32_t)(17) << 27)) /* 0.389139985 */,
  /* 3395 */ ((uint32_t)0x063a8b28 | ((uint32_t)(17) << 27)) /* 0.389292866 */,
  /* 3396 */ ((uint32_t)0x063b2b7b | ((uint32_t)(17) << 27)) /* 0.389445762 */,
  /* 3397 */ ((uint32_t)0x063bcbd1 | ((uint32_t)(17) << 27)) /* 0.389598674 */,
  /* 3398 */ ((uint32_t)0x063c6c2c | ((uint32_t)(17) << 27)) /* 0.389751600 */,
  /* 3399 */ ((uint32_t)0x063d0c8b | ((uint32_t)(17) << 27)) /* 0.389904541 */,
  /* 3400 */ ((uint32_t)0x063dacee | ((uint32_t)(17) << 27)) /* 0.390057497 */,
  /* 3401 */ ((uint32_t)0x063e4d55 | ((uint32_t)(17) << 27)) /* 0.390210468 */,
  /* 3402 */ ((uint32_t)0x063eedc0 | ((uint32_t)(17) << 27)) /* 0.390363455 */,
  /* 3403 */ ((uint32_t)0x063f8e2f | ((uint32_t)(17) << 27)) /* 0.390516456 */,
  /* 3404 */ ((uint32_t)0x06402ea2 | ((uint32_t)(17) << 27)) /* 0.390669472 */,
  /* 3405 */ ((uint32_t)0x0640cf19 | ((uint32_t)(17) << 27)) /* 0.390822503 */,
  /* 3406 */ ((uint32_t)0x06416f94 | ((uint32_t)(17) << 27)) /* 0.390975549 */,
  /* 3407 */ ((uint32_t)0x06421013 | ((uint32_t)(17) << 27)) /* 0.391128611 */,

  /* 3408 */ ((uint32_t)0x0642b096 | ((uint32_t)(17) << 27)) /* 0.391281687 */,
  /* 3409 */ ((uint32_t)0x0643511d | ((uint32_t)(17) << 27)) /* 0.391434778 */,
  /* 3410 */ ((uint32_t)0x0643f1a8 | ((uint32_t)(17) << 27)) /* 0.391587884 */,
  /* 3411 */ ((uint32_t)0x06449237 | ((uint32_t)(17) << 27)) /* 0.391741005 */,
  /* 3412 */ ((uint32_t)0x064532ca | ((uint32_t)(17) << 27)) /* 0.391894141 */,
  /* 3413 */ ((uint32_t)0x0645d361 | ((uint32_t)(17) << 27)) /* 0.392047292 */,
  /* 3414 */ ((uint32_t)0x064673fc | ((uint32_t)(17) << 27)) /* 0.392200458 */,
  /* 3415 */ ((uint32_t)0x0647149c | ((uint32_t)(17) << 27)) /* 0.392353638 */,
  /* 3416 */ ((uint32_t)0x0647b53f | ((uint32_t)(17) << 27)) /* 0.392506834 */,
  /* 3417 */ ((uint32_t)0x064855e6 | ((uint32_t)(17) << 27)) /* 0.392660045 */,
  /* 3418 */ ((uint32_t)0x0648f691 | ((uint32_t)(17) << 27)) /* 0.392813271 */,
  /* 3419 */ ((uint32_t)0x06499740 | ((uint32_t)(17) << 27)) /* 0.392966511 */,
  /* 3420 */ ((uint32_t)0x064a37f4 | ((uint32_t)(17) << 27)) /* 0.393119767 */,
  /* 3421 */ ((uint32_t)0x064ad8ab | ((uint32_t)(17) << 27)) /* 0.393273038 */,
  /* 3422 */ ((uint32_t)0x064b7966 | ((uint32_t)(17) << 27)) /* 0.393426323 */,
  /* 3423 */ ((uint32_t)0x064c1a25 | ((uint32_t)(17) << 27)) /* 0.393579623 */,

  /* 3424 */ ((uint32_t)0x064cbae9 | ((uint32_t)(17) << 27)) /* 0.393732939 */,
  /* 3425 */ ((uint32_t)0x064d5bb0 | ((uint32_t)(17) << 27)) /* 0.393886269 */,
  /* 3426 */ ((uint32_t)0x064dfc7b | ((uint32_t)(17) << 27)) /* 0.394039614 */,
  /* 3427 */ ((uint32_t)0x064e9d4b | ((uint32_t)(17) << 27)) /* 0.394192974 */,
  /* 3428 */ ((uint32_t)0x064f3e1e | ((uint32_t)(17) << 27)) /* 0.394346349 */,
  /* 3429 */ ((uint32_t)0x064fdef5 | ((uint32_t)(17) << 27)) /* 0.394499739 */,
  /* 3430 */ ((uint32_t)0x06507fd0 | ((uint32_t)(17) << 27)) /* 0.394653144 */,
  /* 3431 */ ((uint32_t)0x065120b0 | ((uint32_t)(17) << 27)) /* 0.394806564 */,
  /* 3432 */ ((uint32_t)0x0651c193 | ((uint32_t)(17) << 27)) /* 0.394959999 */,
  /* 3433 */ ((uint32_t)0x0652627a | ((uint32_t)(17) << 27)) /* 0.395113448 */,
  /* 3434 */ ((uint32_t)0x06530366 | ((uint32_t)(17) << 27)) /* 0.395266913 */,
  /* 3435 */ ((uint32_t)0x0653a455 | ((uint32_t)(17) << 27)) /* 0.395420392 */,
  /* 3436 */ ((uint32_t)0x06544548 | ((uint32_t)(17) << 27)) /* 0.395573886 */,
  /* 3437 */ ((uint32_t)0x0654e640 | ((uint32_t)(17) << 27)) /* 0.395727395 */,
  /* 3438 */ ((uint32_t)0x0655873b | ((uint32_t)(17) << 27)) /* 0.395880919 */,
  /* 3439 */ ((uint32_t)0x0656283a | ((uint32_t)(17) << 27)) /* 0.396034458 */,

  /* 3440 */ ((uint32_t)0x0656c93d | ((uint32_t)(17) << 27)) /* 0.396188012 */,
  /* 3441 */ ((uint32_t)0x06576a45 | ((uint32_t)(17) << 27)) /* 0.396341581 */,
  /* 3442 */ ((uint32_t)0x06580b50 | ((uint32_t)(17) << 27)) /* 0.396495164 */,
  /* 3443 */ ((uint32_t)0x0658ac5f | ((uint32_t)(17) << 27)) /* 0.396648763 */,
  /* 3444 */ ((uint32_t)0x06594d73 | ((uint32_t)(17) << 27)) /* 0.396802376 */,
  /* 3445 */ ((uint32_t)0x0659ee8a | ((uint32_t)(17) << 27)) /* 0.396956004 */,
  /* 3446 */ ((uint32_t)0x065a8fa5 | ((uint32_t)(17) << 27)) /* 0.397109647 */,
  /* 3447 */ ((uint32_t)0x065b30c4 | ((uint32_t)(17) << 27)) /* 0.397263305 */,
  /* 3448 */ ((uint32_t)0x065bd1e7 | ((uint32_t)(17) << 27)) /* 0.397416978 */,
  /* 3449 */ ((uint32_t)0x065c730f | ((uint32_t)(17) << 27)) /* 0.397570666 */,
  /* 3450 */ ((uint32_t)0x065d143a | ((uint32_t)(17) << 27)) /* 0.397724368 */,
  /* 3451 */ ((uint32_t)0x065db569 | ((uint32_t)(17) << 27)) /* 0.397878085 */,
  /* 3452 */ ((uint32_t)0x065e569c | ((uint32_t)(17) << 27)) /* 0.398031818 */,
  /* 3453 */ ((uint32_t)0x065ef7d3 | ((uint32_t)(17) << 27)) /* 0.398185565 */,
  /* 3454 */ ((uint32_t)0x065f990e | ((uint32_t)(17) << 27)) /* 0.398339326 */,
  /* 3455 */ ((uint32_t)0x06603a4e | ((uint32_t)(17) << 27)) /* 0.398493103 */,

  /* 3456 */ ((uint32_t)0x0660db91 | ((uint32_t)(17) << 27)) /* 0.398646895 */,
  /* 3457 */ ((uint32_t)0x06617cd8 | ((uint32_t)(17) << 27)) /* 0.398800701 */,
  /* 3458 */ ((uint32_t)0x06621e23 | ((uint32_t)(17) << 27)) /* 0.398954522 */,
  /* 3459 */ ((uint32_t)0x0662bf72 | ((uint32_t)(17) << 27)) /* 0.399108358 */,
  /* 3460 */ ((uint32_t)0x066360c5 | ((uint32_t)(17) << 27)) /* 0.399262209 */,
  /* 3461 */ ((uint32_t)0x0664021c | ((uint32_t)(17) << 27)) /* 0.399416075 */,
  /* 3462 */ ((uint32_t)0x0664a377 | ((uint32_t)(17) << 27)) /* 0.399569955 */,
  /* 3463 */ ((uint32_t)0x066544d6 | ((uint32_t)(17) << 27)) /* 0.399723851 */,
  /* 3464 */ ((uint32_t)0x0665e639 | ((uint32_t)(17) << 27)) /* 0.399877761 */,
  /* 3465 */ ((uint32_t)0x066687a0 | ((uint32_t)(17) << 27)) /* 0.400031686 */,
  /* 3466 */ ((uint32_t)0x0667290b | ((uint32_t)(17) << 27)) /* 0.400185625 */,
  /* 3467 */ ((uint32_t)0x0667ca79 | ((uint32_t)(17) << 27)) /* 0.400339580 */,
  /* 3468 */ ((uint32_t)0x06686bec | ((uint32_t)(17) << 27)) /* 0.400493549 */,
  /* 3469 */ ((uint32_t)0x06690d63 | ((uint32_t)(17) << 27)) /* 0.400647534 */,
  /* 3470 */ ((uint32_t)0x0669aede | ((uint32_t)(17) << 27)) /* 0.400801533 */,
  /* 3471 */ ((uint32_t)0x066a505d | ((uint32_t)(17) << 27)) /* 0.400955546 */,

  /* 3472 */ ((uint32_t)0x066af1df | ((uint32_t)(17) << 27)) /* 0.401109575 */,
  /* 3473 */ ((uint32_t)0x066b9366 | ((uint32_t)(17) << 27)) /* 0.401263618 */,
  /* 3474 */ ((uint32_t)0x066c34f1 | ((uint32_t)(17) << 27)) /* 0.401417676 */,
  /* 3475 */ ((uint32_t)0x066cd67f | ((uint32_t)(17) << 27)) /* 0.401571749 */,
  /* 3476 */ ((uint32_t)0x066d7812 | ((uint32_t)(17) << 27)) /* 0.401725837 */,
  /* 3477 */ ((uint32_t)0x066e19a9 | ((uint32_t)(17) << 27)) /* 0.401879939 */,
  /* 3478 */ ((uint32_t)0x066ebb43 | ((uint32_t)(17) << 27)) /* 0.402034056 */,
  /* 3479 */ ((uint32_t)0x066f5ce2 | ((uint32_t)(17) << 27)) /* 0.402188188 */,
  /* 3480 */ ((uint32_t)0x066ffe84 | ((uint32_t)(17) << 27)) /* 0.402342335 */,
  /* 3481 */ ((uint32_t)0x0670a02a | ((uint32_t)(17) << 27)) /* 0.402496497 */,
  /* 3482 */ ((uint32_t)0x067141d5 | ((uint32_t)(17) << 27)) /* 0.402650673 */,
  /* 3483 */ ((uint32_t)0x0671e383 | ((uint32_t)(17) << 27)) /* 0.402804864 */,
  /* 3484 */ ((uint32_t)0x06728535 | ((uint32_t)(17) << 27)) /* 0.402959070 */,
  /* 3485 */ ((uint32_t)0x067326ec | ((uint32_t)(17) << 27)) /* 0.403113291 */,
  /* 3486 */ ((uint32_t)0x0673c8a6 | ((uint32_t)(17) << 27)) /* 0.403267526 */,
  /* 3487 */ ((uint32_t)0x06746a64 | ((uint32_t)(17) << 27)) /* 0.403421776 */,

  /* 3488 */ ((uint32_t)0x06750c26 | ((uint32_t)(17) << 27)) /* 0.403576041 */,
  /* 3489 */ ((uint32_t)0x0675adec | ((uint32_t)(17) << 27)) /* 0.403730320 */,
  /* 3490 */ ((uint32_t)0x06764fb6 | ((uint32_t)(17) << 27)) /* 0.403884615 */,
  /* 3491 */ ((uint32_t)0x0676f184 | ((uint32_t)(17) << 27)) /* 0.404038924 */,
  /* 3492 */ ((uint32_t)0x06779356 | ((uint32_t)(17) << 27)) /* 0.404193247 */,
  /* 3493 */ ((uint32_t)0x0678352c | ((uint32_t)(17) << 27)) /* 0.404347586 */,
  /* 3494 */ ((uint32_t)0x0678d706 | ((uint32_t)(17) << 27)) /* 0.404501939 */,
  /* 3495 */ ((uint32_t)0x067978e4 | ((uint32_t)(17) << 27)) /* 0.404656307 */,
  /* 3496 */ ((uint32_t)0x067a1ac6 | ((uint32_t)(17) << 27)) /* 0.404810690 */,
  /* 3497 */ ((uint32_t)0x067abcac | ((uint32_t)(17) << 27)) /* 0.404965087 */,
  /* 3498 */ ((uint32_t)0x067b5e95 | ((uint32_t)(17) << 27)) /* 0.405119499 */,
  /* 3499 */ ((uint32_t)0x067c0083 | ((uint32_t)(17) << 27)) /* 0.405273926 */,
  /* 3500 */ ((uint32_t)0x067ca275 | ((uint32_t)(17) << 27)) /* 0.405428368 */,
  /* 3501 */ ((uint32_t)0x067d446a | ((uint32_t)(17) << 27)) /* 0.405582824 */,
  /* 3502 */ ((uint32_t)0x067de664 | ((uint32_t)(17) << 27)) /* 0.405737295 */,
  /* 3503 */ ((uint32_t)0x067e8861 | ((uint32_t)(17) << 27)) /* 0.405891781 */,

  /* 3504 */ ((uint32_t)0x067f2a62 | ((uint32_t)(17) << 27)) /* 0.406046281 */,
  /* 3505 */ ((uint32_t)0x067fcc68 | ((uint32_t)(17) << 27)) /* 0.406200796 */,
  /* 3506 */ ((uint32_t)0x06806e71 | ((uint32_t)(17) << 27)) /* 0.406355326 */,
  /* 3507 */ ((uint32_t)0x0681107e | ((uint32_t)(17) << 27)) /* 0.406509870 */,
  /* 3508 */ ((uint32_t)0x0681b28f | ((uint32_t)(17) << 27)) /* 0.406664429 */,
  /* 3509 */ ((uint32_t)0x068254a4 | ((uint32_t)(17) << 27)) /* 0.406819003 */,
  /* 3510 */ ((uint32_t)0x0682f6bd | ((uint32_t)(17) << 27)) /* 0.406973592 */,
  /* 3511 */ ((uint32_t)0x068398da | ((uint32_t)(17) << 27)) /* 0.407128195 */,
  /* 3512 */ ((uint32_t)0x06843afb | ((uint32_t)(17) << 27)) /* 0.407282813 */,
  /* 3513 */ ((uint32_t)0x0684dd20 | ((uint32_t)(17) << 27)) /* 0.407437445 */,
  /* 3514 */ ((uint32_t)0x06857f49 | ((uint32_t)(17) << 27)) /* 0.407592093 */,
  /* 3515 */ ((uint32_t)0x06862176 | ((uint32_t)(17) << 27)) /* 0.407746754 */,
  /* 3516 */ ((uint32_t)0x0686c3a6 | ((uint32_t)(17) << 27)) /* 0.407901431 */,
  /* 3517 */ ((uint32_t)0x068765db | ((uint32_t)(17) << 27)) /* 0.408056122 */,
  /* 3518 */ ((uint32_t)0x06880814 | ((uint32_t)(17) << 27)) /* 0.408210828 */,
  /* 3519 */ ((uint32_t)0x0688aa50 | ((uint32_t)(17) << 27)) /* 0.408365549 */,

  /* 3520 */ ((uint32_t)0x06894c90 | ((uint32_t)(17) << 27)) /* 0.408520284 */,
  /* 3521 */ ((uint32_t)0x0689eed5 | ((uint32_t)(17) << 27)) /* 0.408675034 */,
  /* 3522 */ ((uint32_t)0x068a911d | ((uint32_t)(17) << 27)) /* 0.408829798 */,
  /* 3523 */ ((uint32_t)0x068b3369 | ((uint32_t)(17) << 27)) /* 0.408984577 */,
  /* 3524 */ ((uint32_t)0x068bd5b9 | ((uint32_t)(17) << 27)) /* 0.409139371 */,
  /* 3525 */ ((uint32_t)0x068c780e | ((uint32_t)(17) << 27)) /* 0.409294180 */,
  /* 3526 */ ((uint32_t)0x068d1a66 | ((uint32_t)(17) << 27)) /* 0.409449003 */,
  /* 3527 */ ((uint32_t)0x068dbcc1 | ((uint32_t)(17) << 27)) /* 0.409603840 */,
  /* 3528 */ ((uint32_t)0x068e5f21 | ((uint32_t)(17) << 27)) /* 0.409758693 */,
  /* 3529 */ ((uint32_t)0x068f0185 | ((uint32_t)(17) << 27)) /* 0.409913560 */,
  /* 3530 */ ((uint32_t)0x068fa3ed | ((uint32_t)(17) << 27)) /* 0.410068441 */,
  /* 3531 */ ((uint32_t)0x06904658 | ((uint32_t)(17) << 27)) /* 0.410223338 */,
  /* 3532 */ ((uint32_t)0x0690e8c8 | ((uint32_t)(17) << 27)) /* 0.410378249 */,
  /* 3533 */ ((uint32_t)0x06918b3c | ((uint32_t)(17) << 27)) /* 0.410533174 */,
  /* 3534 */ ((uint32_t)0x06922db3 | ((uint32_t)(17) << 27)) /* 0.410688114 */,
  /* 3535 */ ((uint32_t)0x0692d02e | ((uint32_t)(17) << 27)) /* 0.410843069 */,

  /* 3536 */ ((uint32_t)0x069372ae | ((uint32_t)(17) << 27)) /* 0.410998038 */,
  /* 3537 */ ((uint32_t)0x06941531 | ((uint32_t)(17) << 27)) /* 0.411153022 */,
  /* 3538 */ ((uint32_t)0x0694b7b8 | ((uint32_t)(17) << 27)) /* 0.411308021 */,
  /* 3539 */ ((uint32_t)0x06955a43 | ((uint32_t)(17) << 27)) /* 0.411463034 */,
  /* 3540 */ ((uint32_t)0x0695fcd2 | ((uint32_t)(17) << 27)) /* 0.411618062 */,
  /* 3541 */ ((uint32_t)0x06969f65 | ((uint32_t)(17) << 27)) /* 0.411773104 */,
  /* 3542 */ ((uint32_t)0x069741fb | ((uint32_t)(17) << 27)) /* 0.411928161 */,
  /* 3543 */ ((uint32_t)0x0697e496 | ((uint32_t)(17) << 27)) /* 0.412083232 */,
  /* 3544 */ ((uint32_t)0x06988735 | ((uint32_t)(17) << 27)) /* 0.412238319 */,
  /* 3545 */ ((uint32_t)0x069929d7 | ((uint32_t)(17) << 27)) /* 0.412393419 */,
  /* 3546 */ ((uint32_t)0x0699cc7e | ((uint32_t)(17) << 27)) /* 0.412548535 */,
  /* 3547 */ ((uint32_t)0x069a6f28 | ((uint32_t)(17) << 27)) /* 0.412703664 */,
  /* 3548 */ ((uint32_t)0x069b11d6 | ((uint32_t)(17) << 27)) /* 0.412858809 */,
  /* 3549 */ ((uint32_t)0x069bb489 | ((uint32_t)(17) << 27)) /* 0.413013968 */,
  /* 3550 */ ((uint32_t)0x069c573f | ((uint32_t)(17) << 27)) /* 0.413169142 */,
  /* 3551 */ ((uint32_t)0x069cf9f9 | ((uint32_t)(17) << 27)) /* 0.413324330 */,

  /* 3552 */ ((uint32_t)0x069d9cb7 | ((uint32_t)(17) << 27)) /* 0.413479532 */,
  /* 3553 */ ((uint32_t)0x069e3f78 | ((uint32_t)(17) << 27)) /* 0.413634750 */,
  /* 3554 */ ((uint32_t)0x069ee23e | ((uint32_t)(17) << 27)) /* 0.413789982 */,
  /* 3555 */ ((uint32_t)0x069f8508 | ((uint32_t)(17) << 27)) /* 0.413945228 */,
  /* 3556 */ ((uint32_t)0x06a027d5 | ((uint32_t)(17) << 27)) /* 0.414100489 */,
  /* 3557 */ ((uint32_t)0x06a0caa7 | ((uint32_t)(17) << 27)) /* 0.414255765 */,
  /* 3558 */ ((uint32_t)0x06a16d7c | ((uint32_t)(17) << 27)) /* 0.414411055 */,
  /* 3559 */ ((uint32_t)0x06a21055 | ((uint32_t)(17) << 27)) /* 0.414566359 */,
  /* 3560 */ ((uint32_t)0x06a2b333 | ((uint32_t)(17) << 27)) /* 0.414721679 */,
  /* 3561 */ ((uint32_t)0x06a35614 | ((uint32_t)(17) << 27)) /* 0.414877012 */,
  /* 3562 */ ((uint32_t)0x06a3f8f9 | ((uint32_t)(17) << 27)) /* 0.415032361 */,
  /* 3563 */ ((uint32_t)0x06a49be2 | ((uint32_t)(17) << 27)) /* 0.415187723 */,
  /* 3564 */ ((uint32_t)0x06a53ece | ((uint32_t)(17) << 27)) /* 0.415343101 */,
  /* 3565 */ ((uint32_t)0x06a5e1bf | ((uint32_t)(17) << 27)) /* 0.415498493 */,
  /* 3566 */ ((uint32_t)0x06a684b4 | ((uint32_t)(17) << 27)) /* 0.415653899 */,
  /* 3567 */ ((uint32_t)0x06a727ac | ((uint32_t)(17) << 27)) /* 0.415809320 */,

  /* 3568 */ ((uint32_t)0x06a7caa9 | ((uint32_t)(17) << 27)) /* 0.415964756 */,
  /* 3569 */ ((uint32_t)0x06a86da9 | ((uint32_t)(17) << 27)) /* 0.416120206 */,
  /* 3570 */ ((uint32_t)0x06a910ad | ((uint32_t)(17) << 27)) /* 0.416275670 */,
  /* 3571 */ ((uint32_t)0x06a9b3b5 | ((uint32_t)(17) << 27)) /* 0.416431149 */,
  /* 3572 */ ((uint32_t)0x06aa56c1 | ((uint32_t)(17) << 27)) /* 0.416586643 */,
  /* 3573 */ ((uint32_t)0x06aaf9d1 | ((uint32_t)(17) << 27)) /* 0.416742151 */,
  /* 3574 */ ((uint32_t)0x06ab9ce5 | ((uint32_t)(17) << 27)) /* 0.416897673 */,
  /* 3575 */ ((uint32_t)0x06ac3ffc | ((uint32_t)(17) << 27)) /* 0.417053210 */,
  /* 3576 */ ((uint32_t)0x06ace318 | ((uint32_t)(17) << 27)) /* 0.417208762 */,
  /* 3577 */ ((uint32_t)0x06ad8637 | ((uint32_t)(17) << 27)) /* 0.417364328 */,
  /* 3578 */ ((uint32_t)0x06ae295b | ((uint32_t)(17) << 27)) /* 0.417519909 */,
  /* 3579 */ ((uint32_t)0x06aecc82 | ((uint32_t)(17) << 27)) /* 0.417675504 */,
  /* 3580 */ ((uint32_t)0x06af6fad | ((uint32_t)(17) << 27)) /* 0.417831113 */,
  /* 3581 */ ((uint32_t)0x06b012dc | ((uint32_t)(17) << 27)) /* 0.417986737 */,
  /* 3582 */ ((uint32_t)0x06b0b60f | ((uint32_t)(17) << 27)) /* 0.418142376 */,
  /* 3583 */ ((uint32_t)0x06b15946 | ((uint32_t)(17) << 27)) /* 0.418298029 */,

  /* 3584 */ ((uint32_t)0x06b1fc81 | ((uint32_t)(17) << 27)) /* 0.418453696 */,
  /* 3585 */ ((uint32_t)0x06b29fbf | ((uint32_t)(17) << 27)) /* 0.418609378 */,
  /* 3586 */ ((uint32_t)0x06b34302 | ((uint32_t)(17) << 27)) /* 0.418765075 */,
  /* 3587 */ ((uint32_t)0x06b3e648 | ((uint32_t)(17) << 27)) /* 0.418920786 */,
  /* 3588 */ ((uint32_t)0x06b48992 | ((uint32_t)(17) << 27)) /* 0.419076511 */,
  /* 3589 */ ((uint32_t)0x06b52ce0 | ((uint32_t)(17) << 27)) /* 0.419232251 */,
  /* 3590 */ ((uint32_t)0x06b5d032 | ((uint32_t)(17) << 27)) /* 0.419388005 */,
  /* 3591 */ ((uint32_t)0x06b67388 | ((uint32_t)(17) << 27)) /* 0.419543774 */,
  /* 3592 */ ((uint32_t)0x06b716e2 | ((uint32_t)(17) << 27)) /* 0.419699557 */,
  /* 3593 */ ((uint32_t)0x06b7ba3f | ((uint32_t)(17) << 27)) /* 0.419855355 */,
  /* 3594 */ ((uint32_t)0x06b85da1 | ((uint32_t)(17) << 27)) /* 0.420011167 */,
  /* 3595 */ ((uint32_t)0x06b90106 | ((uint32_t)(17) << 27)) /* 0.420166994 */,
  /* 3596 */ ((uint32_t)0x06b9a470 | ((uint32_t)(17) << 27)) /* 0.420322835 */,
  /* 3597 */ ((uint32_t)0x06ba47dd | ((uint32_t)(17) << 27)) /* 0.420478690 */,
  /* 3598 */ ((uint32_t)0x06baeb4e | ((uint32_t)(17) << 27)) /* 0.420634560 */,
  /* 3599 */ ((uint32_t)0x06bb8ec3 | ((uint32_t)(17) << 27)) /* 0.420790445 */,

  /* 3600 */ ((uint32_t)0x06bc323b | ((uint32_t)(17) << 27)) /* 0.420946343 */,
  /* 3601 */ ((uint32_t)0x06bcd5b8 | ((uint32_t)(17) << 27)) /* 0.421102257 */,
  /* 3602 */ ((uint32_t)0x06bd7939 | ((uint32_t)(17) << 27)) /* 0.421258184 */,
  /* 3603 */ ((uint32_t)0x06be1cbd | ((uint32_t)(17) << 27)) /* 0.421414127 */,
  /* 3604 */ ((uint32_t)0x06bec045 | ((uint32_t)(17) << 27)) /* 0.421570083 */,
  /* 3605 */ ((uint32_t)0x06bf63d1 | ((uint32_t)(17) << 27)) /* 0.421726054 */,
  /* 3606 */ ((uint32_t)0x06c00761 | ((uint32_t)(17) << 27)) /* 0.421882040 */,
  /* 3607 */ ((uint32_t)0x06c0aaf5 | ((uint32_t)(17) << 27)) /* 0.422038039 */,
  /* 3608 */ ((uint32_t)0x06c14e8d | ((uint32_t)(17) << 27)) /* 0.422194054 */,
  /* 3609 */ ((uint32_t)0x06c1f229 | ((uint32_t)(17) << 27)) /* 0.422350082 */,
  /* 3610 */ ((uint32_t)0x06c295c8 | ((uint32_t)(17) << 27)) /* 0.422506125 */,
  /* 3611 */ ((uint32_t)0x06c3396c | ((uint32_t)(17) << 27)) /* 0.422662183 */,
  /* 3612 */ ((uint32_t)0x06c3dd13 | ((uint32_t)(17) << 27)) /* 0.422818255 */,
  /* 3613 */ ((uint32_t)0x06c480be | ((uint32_t)(17) << 27)) /* 0.422974341 */,
  /* 3614 */ ((uint32_t)0x06c5246d | ((uint32_t)(17) << 27)) /* 0.423130442 */,
  /* 3615 */ ((uint32_t)0x06c5c820 | ((uint32_t)(17) << 27)) /* 0.423286557 */,

  /* 3616 */ ((uint32_t)0x06c66bd6 | ((uint32_t)(17) << 27)) /* 0.423442686 */,
  /* 3617 */ ((uint32_t)0x06c70f91 | ((uint32_t)(17) << 27)) /* 0.423598830 */,
  /* 3618 */ ((uint32_t)0x06c7b34f | ((uint32_t)(17) << 27)) /* 0.423754988 */,
  /* 3619 */ ((uint32_t)0x06c85712 | ((uint32_t)(17) << 27)) /* 0.423911161 */,
  /* 3620 */ ((uint32_t)0x06c8fad8 | ((uint32_t)(17) << 27)) /* 0.424067348 */,
  /* 3621 */ ((uint32_t)0x06c99ea2 | ((uint32_t)(17) << 27)) /* 0.424223550 */,
  /* 3622 */ ((uint32_t)0x06ca4270 | ((uint32_t)(17) << 27)) /* 0.424379765 */,
  /* 3623 */ ((uint32_t)0x06cae641 | ((uint32_t)(17) << 27)) /* 0.424535996 */,
  /* 3624 */ ((uint32_t)0x06cb8a17 | ((uint32_t)(17) << 27)) /* 0.424692240 */,
  /* 3625 */ ((uint32_t)0x06cc2df0 | ((uint32_t)(17) << 27)) /* 0.424848499 */,
  /* 3626 */ ((uint32_t)0x06ccd1ce | ((uint32_t)(17) << 27)) /* 0.425004772 */,
  /* 3627 */ ((uint32_t)0x06cd75af | ((uint32_t)(17) << 27)) /* 0.425161060 */,
  /* 3628 */ ((uint32_t)0x06ce1994 | ((uint32_t)(17) << 27)) /* 0.425317362 */,
  /* 3629 */ ((uint32_t)0x06cebd7d | ((uint32_t)(17) << 27)) /* 0.425473678 */,
  /* 3630 */ ((uint32_t)0x06cf6169 | ((uint32_t)(17) << 27)) /* 0.425630009 */,
  /* 3631 */ ((uint32_t)0x06d0055a | ((uint32_t)(17) << 27)) /* 0.425786354 */,

  /* 3632 */ ((uint32_t)0x06d0a94e | ((uint32_t)(17) << 27)) /* 0.425942714 */,
  /* 3633 */ ((uint32_t)0x06d14d47 | ((uint32_t)(17) << 27)) /* 0.426099088 */,
  /* 3634 */ ((uint32_t)0x06d1f143 | ((uint32_t)(17) << 27)) /* 0.426255476 */,
  /* 3635 */ ((uint32_t)0x06d29543 | ((uint32_t)(17) << 27)) /* 0.426411878 */,
  /* 3636 */ ((uint32_t)0x06d33947 | ((uint32_t)(17) << 27)) /* 0.426568295 */,
  /* 3637 */ ((uint32_t)0x06d3dd4e | ((uint32_t)(17) << 27)) /* 0.426724726 */,
  /* 3638 */ ((uint32_t)0x06d4815a | ((uint32_t)(17) << 27)) /* 0.426881172 */,
  /* 3639 */ ((uint32_t)0x06d52569 | ((uint32_t)(17) << 27)) /* 0.427037632 */,
  /* 3640 */ ((uint32_t)0x06d5c97c | ((uint32_t)(17) << 27)) /* 0.427194106 */,
  /* 3641 */ ((uint32_t)0x06d66d93 | ((uint32_t)(17) << 27)) /* 0.427350594 */,
  /* 3642 */ ((uint32_t)0x06d711ae | ((uint32_t)(17) << 27)) /* 0.427507097 */,
  /* 3643 */ ((uint32_t)0x06d7b5cd | ((uint32_t)(17) << 27)) /* 0.427663614 */,
  /* 3644 */ ((uint32_t)0x06d859f0 | ((uint32_t)(17) << 27)) /* 0.427820146 */,
  /* 3645 */ ((uint32_t)0x06d8fe16 | ((uint32_t)(17) << 27)) /* 0.427976692 */,
  /* 3646 */ ((uint32_t)0x06d9a240 | ((uint32_t)(17) << 27)) /* 0.428133252 */,
  /* 3647 */ ((uint32_t)0x06da466f | ((uint32_t)(17) << 27)) /* 0.428289826 */,

  /* 3648 */ ((uint32_t)0x06daeaa1 | ((uint32_t)(17) << 27)) /* 0.428446415 */,
  /* 3649 */ ((uint32_t)0x06db8ed6 | ((uint32_t)(17) << 27)) /* 0.428603018 */,
  /* 3650 */ ((uint32_t)0x06dc3310 | ((uint32_t)(17) << 27)) /* 0.428759635 */,
  /* 3651 */ ((uint32_t)0x06dcd74d | ((uint32_t)(17) << 27)) /* 0.428916267 */,
  /* 3652 */ ((uint32_t)0x06dd7b8f | ((uint32_t)(17) << 27)) /* 0.429072913 */,
  /* 3653 */ ((uint32_t)0x06de1fd4 | ((uint32_t)(17) << 27)) /* 0.429229573 */,
  /* 3654 */ ((uint32_t)0x06dec41d | ((uint32_t)(17) << 27)) /* 0.429386248 */,
  /* 3655 */ ((uint32_t)0x06df686a | ((uint32_t)(17) << 27)) /* 0.429542937 */,
  /* 3656 */ ((uint32_t)0x06e00cbb | ((uint32_t)(17) << 27)) /* 0.429699640 */,
  /* 3657 */ ((uint32_t)0x06e0b10f | ((uint32_t)(17) << 27)) /* 0.429856357 */,
  /* 3658 */ ((uint32_t)0x06e15567 | ((uint32_t)(17) << 27)) /* 0.430013089 */,
  /* 3659 */ ((uint32_t)0x06e1f9c4 | ((uint32_t)(17) << 27)) /* 0.430169835 */,
  /* 3660 */ ((uint32_t)0x06e29e24 | ((uint32_t)(17) << 27)) /* 0.430326595 */,
  /* 3661 */ ((uint32_t)0x06e34287 | ((uint32_t)(17) << 27)) /* 0.430483370 */,
  /* 3662 */ ((uint32_t)0x06e3e6ef | ((uint32_t)(17) << 27)) /* 0.430640159 */,
  /* 3663 */ ((uint32_t)0x06e48b5b | ((uint32_t)(17) << 27)) /* 0.430796962 */,

  /* 3664 */ ((uint32_t)0x06e52fca | ((uint32_t)(17) << 27)) /* 0.430953779 */,
  /* 3665 */ ((uint32_t)0x06e5d43d | ((uint32_t)(17) << 27)) /* 0.431110611 */,
  /* 3666 */ ((uint32_t)0x06e678b4 | ((uint32_t)(17) << 27)) /* 0.431267457 */,
  /* 3667 */ ((uint32_t)0x06e71d2f | ((uint32_t)(17) << 27)) /* 0.431424317 */,
  /* 3668 */ ((uint32_t)0x06e7c1ae | ((uint32_t)(17) << 27)) /* 0.431581192 */,
  /* 3669 */ ((uint32_t)0x06e86630 | ((uint32_t)(17) << 27)) /* 0.431738080 */,
  /* 3670 */ ((uint32_t)0x06e90ab7 | ((uint32_t)(17) << 27)) /* 0.431894983 */,
  /* 3671 */ ((uint32_t)0x06e9af41 | ((uint32_t)(17) << 27)) /* 0.432051900 */,
  /* 3672 */ ((uint32_t)0x06ea53cf | ((uint32_t)(17) << 27)) /* 0.432208832 */,
  /* 3673 */ ((uint32_t)0x06eaf860 | ((uint32_t)(17) << 27)) /* 0.432365778 */,
  /* 3674 */ ((uint32_t)0x06eb9cf6 | ((uint32_t)(17) << 27)) /* 0.432522737 */,
  /* 3675 */ ((uint32_t)0x06ec418f | ((uint32_t)(17) << 27)) /* 0.432679712 */,
  /* 3676 */ ((uint32_t)0x06ece62d | ((uint32_t)(17) << 27)) /* 0.432836700 */,
  /* 3677 */ ((uint32_t)0x06ed8ace | ((uint32_t)(17) << 27)) /* 0.432993703 */,
  /* 3678 */ ((uint32_t)0x06ee2f73 | ((uint32_t)(17) << 27)) /* 0.433150720 */,
  /* 3679 */ ((uint32_t)0x06eed41b | ((uint32_t)(17) << 27)) /* 0.433307751 */,

  /* 3680 */ ((uint32_t)0x06ef78c8 | ((uint32_t)(17) << 27)) /* 0.433464796 */,
  /* 3681 */ ((uint32_t)0x06f01d78 | ((uint32_t)(17) << 27)) /* 0.433621856 */,
  /* 3682 */ ((uint32_t)0x06f0c22c | ((uint32_t)(17) << 27)) /* 0.433778929 */,
  /* 3683 */ ((uint32_t)0x06f166e4 | ((uint32_t)(17) << 27)) /* 0.433936017 */,
  /* 3684 */ ((uint32_t)0x06f20ba0 | ((uint32_t)(17) << 27)) /* 0.434093120 */,
  /* 3685 */ ((uint32_t)0x06f2b060 | ((uint32_t)(17) << 27)) /* 0.434250236 */,
  /* 3686 */ ((uint32_t)0x06f35523 | ((uint32_t)(17) << 27)) /* 0.434407367 */,
  /* 3687 */ ((uint32_t)0x06f3f9eb | ((uint32_t)(17) << 27)) /* 0.434564512 */,
  /* 3688 */ ((uint32_t)0x06f49eb6 | ((uint32_t)(17) << 27)) /* 0.434721671 */,
  /* 3689 */ ((uint32_t)0x06f54385 | ((uint32_t)(17) << 27)) /* 0.434878844 */,
  /* 3690 */ ((uint32_t)0x06f5e857 | ((uint32_t)(17) << 27)) /* 0.435036032 */,
  /* 3691 */ ((uint32_t)0x06f68d2e | ((uint32_t)(17) << 27)) /* 0.435193233 */,
  /* 3692 */ ((uint32_t)0x06f73208 | ((uint32_t)(17) << 27)) /* 0.435350449 */,
  /* 3693 */ ((uint32_t)0x06f7d6e6 | ((uint32_t)(17) << 27)) /* 0.435507679 */,
  /* 3694 */ ((uint32_t)0x06f87bc8 | ((uint32_t)(17) << 27)) /* 0.435664924 */,
  /* 3695 */ ((uint32_t)0x06f920ae | ((uint32_t)(17) << 27)) /* 0.435822182 */,

  /* 3696 */ ((uint32_t)0x06f9c597 | ((uint32_t)(17) << 27)) /* 0.435979455 */,
  /* 3697 */ ((uint32_t)0x06fa6a85 | ((uint32_t)(17) << 27)) /* 0.436136741 */,
  /* 3698 */ ((uint32_t)0x06fb0f76 | ((uint32_t)(17) << 27)) /* 0.436294042 */,
  /* 3699 */ ((uint32_t)0x06fbb46b | ((uint32_t)(17) << 27)) /* 0.436451358 */,
  /* 3700 */ ((uint32_t)0x06fc5964 | ((uint32_t)(17) << 27)) /* 0.436608687 */,
  /* 3701 */ ((uint32_t)0x06fcfe60 | ((uint32_t)(17) << 27)) /* 0.436766031 */,
  /* 3702 */ ((uint32_t)0x06fda361 | ((uint32_t)(17) << 27)) /* 0.436923388 */,
  /* 3703 */ ((uint32_t)0x06fe4865 | ((uint32_t)(17) << 27)) /* 0.437080760 */,
  /* 3704 */ ((uint32_t)0x06feed6d | ((uint32_t)(17) << 27)) /* 0.437238146 */,
  /* 3705 */ ((uint32_t)0x06ff9279 | ((uint32_t)(17) << 27)) /* 0.437395547 */,
  /* 3706 */ ((uint32_t)0x07003788 | ((uint32_t)(17) << 27)) /* 0.437552961 */,
  /* 3707 */ ((uint32_t)0x0700dc9c | ((uint32_t)(17) << 27)) /* 0.437710389 */,
  /* 3708 */ ((uint32_t)0x070181b3 | ((uint32_t)(17) << 27)) /* 0.437867832 */,
  /* 3709 */ ((uint32_t)0x070226ce | ((uint32_t)(17) << 27)) /* 0.438025289 */,
  /* 3710 */ ((uint32_t)0x0702cbed | ((uint32_t)(17) << 27)) /* 0.438182760 */,
  /* 3711 */ ((uint32_t)0x0703710f | ((uint32_t)(17) << 27)) /* 0.438340245 */,

  /* 3712 */ ((uint32_t)0x07041636 | ((uint32_t)(17) << 27)) /* 0.438497744 */,
  /* 3713 */ ((uint32_t)0x0704bb60 | ((uint32_t)(17) << 27)) /* 0.438655258 */,
  /* 3714 */ ((uint32_t)0x0705608e | ((uint32_t)(17) << 27)) /* 0.438812785 */,
  /* 3715 */ ((uint32_t)0x070605c0 | ((uint32_t)(17) << 27)) /* 0.438970327 */,
  /* 3716 */ ((uint32_t)0x0706aaf5 | ((uint32_t)(17) << 27)) /* 0.439127883 */,
  /* 3717 */ ((uint32_t)0x0707502f | ((uint32_t)(17) << 27)) /* 0.439285453 */,
  /* 3718 */ ((uint32_t)0x0707f56c | ((uint32_t)(17) << 27)) /* 0.439443037 */,
  /* 3719 */ ((uint32_t)0x07089aad | ((uint32_t)(17) << 27)) /* 0.439600635 */,
  /* 3720 */ ((uint32_t)0x07093ff2 | ((uint32_t)(17) << 27)) /* 0.439758248 */,
  /* 3721 */ ((uint32_t)0x0709e53a | ((uint32_t)(17) << 27)) /* 0.439915874 */,
  /* 3722 */ ((uint32_t)0x070a8a86 | ((uint32_t)(17) << 27)) /* 0.440073515 */,
  /* 3723 */ ((uint32_t)0x070b2fd7 | ((uint32_t)(17) << 27)) /* 0.440231170 */,
  /* 3724 */ ((uint32_t)0x070bd52a | ((uint32_t)(17) << 27)) /* 0.440388839 */,
  /* 3725 */ ((uint32_t)0x070c7a82 | ((uint32_t)(17) << 27)) /* 0.440546522 */,
  /* 3726 */ ((uint32_t)0x070d1fde | ((uint32_t)(17) << 27)) /* 0.440704219 */,
  /* 3727 */ ((uint32_t)0x070dc53d | ((uint32_t)(17) << 27)) /* 0.440861930 */,

  /* 3728 */ ((uint32_t)0x070e6aa0 | ((uint32_t)(17) << 27)) /* 0.441019655 */,
  /* 3729 */ ((uint32_t)0x070f1007 | ((uint32_t)(17) << 27)) /* 0.441177395 */,
  /* 3730 */ ((uint32_t)0x070fb571 | ((uint32_t)(17) << 27)) /* 0.441335148 */,
  /* 3731 */ ((uint32_t)0x07105ae0 | ((uint32_t)(17) << 27)) /* 0.441492916 */,
  /* 3732 */ ((uint32_t)0x07110052 | ((uint32_t)(17) << 27)) /* 0.441650697 */,
  /* 3733 */ ((uint32_t)0x0711a5c8 | ((uint32_t)(17) << 27)) /* 0.441808493 */,
  /* 3734 */ ((uint32_t)0x07124b42 | ((uint32_t)(17) << 27)) /* 0.441966303 */,
  /* 3735 */ ((uint32_t)0x0712f0bf | ((uint32_t)(17) << 27)) /* 0.442124127 */,
  /* 3736 */ ((uint32_t)0x07139641 | ((uint32_t)(17) << 27)) /* 0.442281965 */,
  /* 3737 */ ((uint32_t)0x07143bc6 | ((uint32_t)(17) << 27)) /* 0.442439817 */,
  /* 3738 */ ((uint32_t)0x0714e14f | ((uint32_t)(17) << 27)) /* 0.442597683 */,
  /* 3739 */ ((uint32_t)0x071586db | ((uint32_t)(17) << 27)) /* 0.442755564 */,
  /* 3740 */ ((uint32_t)0x07162c6c | ((uint32_t)(17) << 27)) /* 0.442913458 */,
  /* 3741 */ ((uint32_t)0x0716d200 | ((uint32_t)(17) << 27)) /* 0.443071366 */,
  /* 3742 */ ((uint32_t)0x07177798 | ((uint32_t)(17) << 27)) /* 0.443229289 */,
  /* 3743 */ ((uint32_t)0x07181d34 | ((uint32_t)(17) << 27)) /* 0.443387226 */,

  /* 3744 */ ((uint32_t)0x0718c2d3 | ((uint32_t)(17) << 27)) /* 0.443545176 */,
  /* 3745 */ ((uint32_t)0x07196877 | ((uint32_t)(17) << 27)) /* 0.443703141 */,
  /* 3746 */ ((uint32_t)0x071a0e1e | ((uint32_t)(17) << 27)) /* 0.443861120 */,
  /* 3747 */ ((uint32_t)0x071ab3c9 | ((uint32_t)(17) << 27)) /* 0.444019113 */,
  /* 3748 */ ((uint32_t)0x071b5977 | ((uint32_t)(17) << 27)) /* 0.444177119 */,
  /* 3749 */ ((uint32_t)0x071bff2a | ((uint32_t)(17) << 27)) /* 0.444335140 */,
  /* 3750 */ ((uint32_t)0x071ca4e0 | ((uint32_t)(17) << 27)) /* 0.444493175 */,
  /* 3751 */ ((uint32_t)0x071d4a9a | ((uint32_t)(17) << 27)) /* 0.444651224 */,
  /* 3752 */ ((uint32_t)0x071df058 | ((uint32_t)(17) << 27)) /* 0.444809288 */,
  /* 3753 */ ((uint32_t)0x071e9619 | ((uint32_t)(17) << 27)) /* 0.444967365 */,
  /* 3754 */ ((uint32_t)0x071f3bde | ((uint32_t)(17) << 27)) /* 0.445125456 */,
  /* 3755 */ ((uint32_t)0x071fe1a8 | ((uint32_t)(17) << 27)) /* 0.445283561 */,
  /* 3756 */ ((uint32_t)0x07208774 | ((uint32_t)(17) << 27)) /* 0.445441680 */,
  /* 3757 */ ((uint32_t)0x07212d45 | ((uint32_t)(17) << 27)) /* 0.445599814 */,
  /* 3758 */ ((uint32_t)0x0721d319 | ((uint32_t)(17) << 27)) /* 0.445757961 */,
  /* 3759 */ ((uint32_t)0x072278f1 | ((uint32_t)(17) << 27)) /* 0.445916122 */,

  /* 3760 */ ((uint32_t)0x07231ecd | ((uint32_t)(17) << 27)) /* 0.446074298 */,
  /* 3761 */ ((uint32_t)0x0723c4ad | ((uint32_t)(17) << 27)) /* 0.446232487 */,
  /* 3762 */ ((uint32_t)0x07246a90 | ((uint32_t)(17) << 27)) /* 0.446390690 */,
  /* 3763 */ ((uint32_t)0x07251077 | ((uint32_t)(17) << 27)) /* 0.446548908 */,
  /* 3764 */ ((uint32_t)0x0725b662 | ((uint32_t)(17) << 27)) /* 0.446707139 */,
  /* 3765 */ ((uint32_t)0x07265c51 | ((uint32_t)(17) << 27)) /* 0.446865385 */,
  /* 3766 */ ((uint32_t)0x07270244 | ((uint32_t)(17) << 27)) /* 0.447023644 */,
  /* 3767 */ ((uint32_t)0x0727a83a | ((uint32_t)(17) << 27)) /* 0.447181918 */,
  /* 3768 */ ((uint32_t)0x07284e34 | ((uint32_t)(17) << 27)) /* 0.447340205 */,
  /* 3769 */ ((uint32_t)0x0728f431 | ((uint32_t)(17) << 27)) /* 0.447498507 */,
  /* 3770 */ ((uint32_t)0x07299a33 | ((uint32_t)(17) << 27)) /* 0.447656822 */,
  /* 3771 */ ((uint32_t)0x072a4038 | ((uint32_t)(17) << 27)) /* 0.447815152 */,
  /* 3772 */ ((uint32_t)0x072ae641 | ((uint32_t)(17) << 27)) /* 0.447973495 */,
  /* 3773 */ ((uint32_t)0x072b8c4e | ((uint32_t)(17) << 27)) /* 0.448131853 */,
  /* 3774 */ ((uint32_t)0x072c325e | ((uint32_t)(17) << 27)) /* 0.448290224 */,
  /* 3775 */ ((uint32_t)0x072cd873 | ((uint32_t)(17) << 27)) /* 0.448448609 */,

  /* 3776 */ ((uint32_t)0x072d7e8b | ((uint32_t)(17) << 27)) /* 0.448607009 */,
  /* 3777 */ ((uint32_t)0x072e24a7 | ((uint32_t)(17) << 27)) /* 0.448765422 */,
  /* 3778 */ ((uint32_t)0x072ecac6 | ((uint32_t)(17) << 27)) /* 0.448923850 */,
  /* 3779 */ ((uint32_t)0x072f70e9 | ((uint32_t)(17) << 27)) /* 0.449082291 */,
  /* 3780 */ ((uint32_t)0x07301710 | ((uint32_t)(17) << 27)) /* 0.449240746 */,
  /* 3781 */ ((uint32_t)0x0730bd3b | ((uint32_t)(17) << 27)) /* 0.449399216 */,
  /* 3782 */ ((uint32_t)0x0731636a | ((uint32_t)(17) << 27)) /* 0.449557699 */,
  /* 3783 */ ((uint32_t)0x0732099c | ((uint32_t)(17) << 27)) /* 0.449716196 */,
  /* 3784 */ ((uint32_t)0x0732afd2 | ((uint32_t)(17) << 27)) /* 0.449874708 */,
  /* 3785 */ ((uint32_t)0x0733560c | ((uint32_t)(17) << 27)) /* 0.450033233 */,
  /* 3786 */ ((uint32_t)0x0733fc49 | ((uint32_t)(17) << 27)) /* 0.450191772 */,
  /* 3787 */ ((uint32_t)0x0734a28b | ((uint32_t)(17) << 27)) /* 0.450350325 */,
  /* 3788 */ ((uint32_t)0x073548d0 | ((uint32_t)(17) << 27)) /* 0.450508892 */,
  /* 3789 */ ((uint32_t)0x0735ef18 | ((uint32_t)(17) << 27)) /* 0.450667473 */,
  /* 3790 */ ((uint32_t)0x07369565 | ((uint32_t)(17) << 27)) /* 0.450826068 */,
  /* 3791 */ ((uint32_t)0x07373bb5 | ((uint32_t)(17) << 27)) /* 0.450984677 */,

  /* 3792 */ ((uint32_t)0x0737e209 | ((uint32_t)(17) << 27)) /* 0.451143300 */,
  /* 3793 */ ((uint32_t)0x07388861 | ((uint32_t)(17) << 27)) /* 0.451301937 */,
  /* 3794 */ ((uint32_t)0x07392ebc | ((uint32_t)(17) << 27)) /* 0.451460588 */,
  /* 3795 */ ((uint32_t)0x0739d51c | ((uint32_t)(17) << 27)) /* 0.451619252 */,
  /* 3796 */ ((uint32_t)0x073a7b7f | ((uint32_t)(17) << 27)) /* 0.451777931 */,
  /* 3797 */ ((uint32_t)0x073b21e5 | ((uint32_t)(17) << 27)) /* 0.451936623 */,
  /* 3798 */ ((uint32_t)0x073bc850 | ((uint32_t)(17) << 27)) /* 0.452095330 */,
  /* 3799 */ ((uint32_t)0x073c6ebe | ((uint32_t)(17) << 27)) /* 0.452254050 */,
  /* 3800 */ ((uint32_t)0x073d1530 | ((uint32_t)(17) << 27)) /* 0.452412785 */,
  /* 3801 */ ((uint32_t)0x073dbba6 | ((uint32_t)(17) << 27)) /* 0.452571533 */,
  /* 3802 */ ((uint32_t)0x073e621f | ((uint32_t)(17) << 27)) /* 0.452730295 */,
  /* 3803 */ ((uint32_t)0x073f089c | ((uint32_t)(17) << 27)) /* 0.452889071 */,
  /* 3804 */ ((uint32_t)0x073faf1d | ((uint32_t)(17) << 27)) /* 0.453047861 */,
  /* 3805 */ ((uint32_t)0x074055a2 | ((uint32_t)(17) << 27)) /* 0.453206665 */,
  /* 3806 */ ((uint32_t)0x0740fc2a | ((uint32_t)(17) << 27)) /* 0.453365483 */,
  /* 3807 */ ((uint32_t)0x0741a2b6 | ((uint32_t)(17) << 27)) /* 0.453524315 */,

  /* 3808 */ ((uint32_t)0x07424946 | ((uint32_t)(17) << 27)) /* 0.453683161 */,
  /* 3809 */ ((uint32_t)0x0742efd9 | ((uint32_t)(17) << 27)) /* 0.453842020 */,
  /* 3810 */ ((uint32_t)0x07439671 | ((uint32_t)(17) << 27)) /* 0.454000894 */,
  /* 3811 */ ((uint32_t)0x07443d0c | ((uint32_t)(17) << 27)) /* 0.454159781 */,
  /* 3812 */ ((uint32_t)0x0744e3aa | ((uint32_t)(17) << 27)) /* 0.454318683 */,
  /* 3813 */ ((uint32_t)0x07458a4d | ((uint32_t)(17) << 27)) /* 0.454477598 */,
  /* 3814 */ ((uint32_t)0x074630f3 | ((uint32_t)(17) << 27)) /* 0.454636527 */,
  /* 3815 */ ((uint32_t)0x0746d79d | ((uint32_t)(17) << 27)) /* 0.454795470 */,
  /* 3816 */ ((uint32_t)0x07477e4b | ((uint32_t)(17) << 27)) /* 0.454954427 */,
  /* 3817 */ ((uint32_t)0x074824fc | ((uint32_t)(17) << 27)) /* 0.455113397 */,
  /* 3818 */ ((uint32_t)0x0748cbb1 | ((uint32_t)(17) << 27)) /* 0.455272382 */,
  /* 3819 */ ((uint32_t)0x0749726a | ((uint32_t)(17) << 27)) /* 0.455431381 */,
  /* 3820 */ ((uint32_t)0x074a1927 | ((uint32_t)(17) << 27)) /* 0.455590393 */,
  /* 3821 */ ((uint32_t)0x074abfe7 | ((uint32_t)(17) << 27)) /* 0.455749419 */,
  /* 3822 */ ((uint32_t)0x074b66ab | ((uint32_t)(17) << 27)) /* 0.455908459 */,
  /* 3823 */ ((uint32_t)0x074c0d73 | ((uint32_t)(17) << 27)) /* 0.456067513 */,

  /* 3824 */ ((uint32_t)0x074cb43e | ((uint32_t)(17) << 27)) /* 0.456226581 */,
  /* 3825 */ ((uint32_t)0x074d5b0d | ((uint32_t)(17) << 27)) /* 0.456385663 */,
  /* 3826 */ ((uint32_t)0x074e01e0 | ((uint32_t)(17) << 27)) /* 0.456544759 */,
  /* 3827 */ ((uint32_t)0x074ea8b7 | ((uint32_t)(17) << 27)) /* 0.456703868 */,
  /* 3828 */ ((uint32_t)0x074f4f91 | ((uint32_t)(17) << 27)) /* 0.456862992 */,
  /* 3829 */ ((uint32_t)0x074ff66f | ((uint32_t)(17) << 27)) /* 0.457022129 */,
  /* 3830 */ ((uint32_t)0x07509d51 | ((uint32_t)(17) << 27)) /* 0.457181280 */,
  /* 3831 */ ((uint32_t)0x07514437 | ((uint32_t)(17) << 27)) /* 0.457340445 */,
  /* 3832 */ ((uint32_t)0x0751eb20 | ((uint32_t)(17) << 27)) /* 0.457499623 */,
  /* 3833 */ ((uint32_t)0x0752920d | ((uint32_t)(17) << 27)) /* 0.457658816 */,
  /* 3834 */ ((uint32_t)0x075338fd | ((uint32_t)(17) << 27)) /* 0.457818022 */,
  /* 3835 */ ((uint32_t)0x0753dff2 | ((uint32_t)(17) << 27)) /* 0.457977243 */,
  /* 3836 */ ((uint32_t)0x075486ea | ((uint32_t)(17) << 27)) /* 0.458136477 */,
  /* 3837 */ ((uint32_t)0x07552de6 | ((uint32_t)(17) << 27)) /* 0.458295725 */,
  /* 3838 */ ((uint32_t)0x0755d4e5 | ((uint32_t)(17) << 27)) /* 0.458454987 */,
  /* 3839 */ ((uint32_t)0x07567be8 | ((uint32_t)(17) << 27)) /* 0.458614262 */,

  /* 3840 */ ((uint32_t)0x075722ef | ((uint32_t)(17) << 27)) /* 0.458773552 */,
  /* 3841 */ ((uint32_t)0x0757c9fa | ((uint32_t)(17) << 27)) /* 0.458932855 */,
  /* 3842 */ ((uint32_t)0x07587108 | ((uint32_t)(17) << 27)) /* 0.459092172 */,
  /* 3843 */ ((uint32_t)0x0759181a | ((uint32_t)(17) << 27)) /* 0.459251503 */,
  /* 3844 */ ((uint32_t)0x0759bf30 | ((uint32_t)(17) << 27)) /* 0.459410848 */,
  /* 3845 */ ((uint32_t)0x075a664a | ((uint32_t)(17) << 27)) /* 0.459570206 */,
  /* 3846 */ ((uint32_t)0x075b0d67 | ((uint32_t)(17) << 27)) /* 0.459729579 */,
  /* 3847 */ ((uint32_t)0x075bb488 | ((uint32_t)(17) << 27)) /* 0.459888965 */,
  /* 3848 */ ((uint32_t)0x075c5bac | ((uint32_t)(17) << 27)) /* 0.460048365 */,
  /* 3849 */ ((uint32_t)0x075d02d5 | ((uint32_t)(17) << 27)) /* 0.460207779 */,
  /* 3850 */ ((uint32_t)0x075daa01 | ((uint32_t)(17) << 27)) /* 0.460367206 */,
  /* 3851 */ ((uint32_t)0x075e5130 | ((uint32_t)(17) << 27)) /* 0.460526648 */,
  /* 3852 */ ((uint32_t)0x075ef864 | ((uint32_t)(17) << 27)) /* 0.460686103 */,
  /* 3853 */ ((uint32_t)0x075f9f9b | ((uint32_t)(17) << 27)) /* 0.460845572 */,
  /* 3854 */ ((uint32_t)0x076046d6 | ((uint32_t)(17) << 27)) /* 0.461005055 */,
  /* 3855 */ ((uint32_t)0x0760ee14 | ((uint32_t)(17) << 27)) /* 0.461164552 */,

  /* 3856 */ ((uint32_t)0x07619557 | ((uint32_t)(17) << 27)) /* 0.461324062 */,
  /* 3857 */ ((uint32_t)0x07623c9d | ((uint32_t)(17) << 27)) /* 0.461483586 */,
  /* 3858 */ ((uint32_t)0x0762e3e6 | ((uint32_t)(17) << 27)) /* 0.461643124 */,
  /* 3859 */ ((uint32_t)0x07638b34 | ((uint32_t)(17) << 27)) /* 0.461802676 */,
  /* 3860 */ ((uint32_t)0x07643285 | ((uint32_t)(17) << 27)) /* 0.461962242 */,
  /* 3861 */ ((uint32_t)0x0764d9d9 | ((uint32_t)(17) << 27)) /* 0.462121821 */,
  /* 3862 */ ((uint32_t)0x07658132 | ((uint32_t)(17) << 27)) /* 0.462281414 */,
  /* 3863 */ ((uint32_t)0x0766288e | ((uint32_t)(17) << 27)) /* 0.462441021 */,
  /* 3864 */ ((uint32_t)0x0766cfee | ((uint32_t)(17) << 27)) /* 0.462600642 */,
  /* 3865 */ ((uint32_t)0x07677751 | ((uint32_t)(17) << 27)) /* 0.462760276 */,
  /* 3866 */ ((uint32_t)0x07681eb9 | ((uint32_t)(17) << 27)) /* 0.462919924 */,
  /* 3867 */ ((uint32_t)0x0768c624 | ((uint32_t)(17) << 27)) /* 0.463079586 */,
  /* 3868 */ ((uint32_t)0x07696d92 | ((uint32_t)(17) << 27)) /* 0.463239262 */,
  /* 3869 */ ((uint32_t)0x076a1505 | ((uint32_t)(17) << 27)) /* 0.463398951 */,
  /* 3870 */ ((uint32_t)0x076abc7b | ((uint32_t)(17) << 27)) /* 0.463558655 */,
  /* 3871 */ ((uint32_t)0x076b63f4 | ((uint32_t)(17) << 27)) /* 0.463718372 */,

  /* 3872 */ ((uint32_t)0x076c0b72 | ((uint32_t)(17) << 27)) /* 0.463878102 */,
  /* 3873 */ ((uint32_t)0x076cb2f3 | ((uint32_t)(17) << 27)) /* 0.464037847 */,
  /* 3874 */ ((uint32_t)0x076d5a78 | ((uint32_t)(17) << 27)) /* 0.464197605 */,
  /* 3875 */ ((uint32_t)0x076e0200 | ((uint32_t)(17) << 27)) /* 0.464357377 */,
  /* 3876 */ ((uint32_t)0x076ea98c | ((uint32_t)(17) << 27)) /* 0.464517163 */,
  /* 3877 */ ((uint32_t)0x076f511c | ((uint32_t)(17) << 27)) /* 0.464676962 */,
  /* 3878 */ ((uint32_t)0x076ff8b0 | ((uint32_t)(17) << 27)) /* 0.464836776 */,
  /* 3879 */ ((uint32_t)0x0770a047 | ((uint32_t)(17) << 27)) /* 0.464996603 */,
  /* 3880 */ ((uint32_t)0x077147e2 | ((uint32_t)(17) << 27)) /* 0.465156443 */,
  /* 3881 */ ((uint32_t)0x0771ef80 | ((uint32_t)(17) << 27)) /* 0.465316298 */,
  /* 3882 */ ((uint32_t)0x07729723 | ((uint32_t)(17) << 27)) /* 0.465476166 */,
  /* 3883 */ ((uint32_t)0x07733ec9 | ((uint32_t)(17) << 27)) /* 0.465636048 */,
  /* 3884 */ ((uint32_t)0x0773e672 | ((uint32_t)(17) << 27)) /* 0.465795943 */,
  /* 3885 */ ((uint32_t)0x07748e20 | ((uint32_t)(17) << 27)) /* 0.465955853 */,
  /* 3886 */ ((uint32_t)0x077535d1 | ((uint32_t)(17) << 27)) /* 0.466115776 */,
  /* 3887 */ ((uint32_t)0x0775dd85 | ((uint32_t)(17) << 27)) /* 0.466275713 */,

  /* 3888 */ ((uint32_t)0x0776853e | ((uint32_t)(17) << 27)) /* 0.466435663 */,
  /* 3889 */ ((uint32_t)0x07772cfa | ((uint32_t)(17) << 27)) /* 0.466595627 */,
  /* 3890 */ ((uint32_t)0x0777d4ba | ((uint32_t)(17) << 27)) /* 0.466755605 */,
  /* 3891 */ ((uint32_t)0x07787c7d | ((uint32_t)(17) << 27)) /* 0.466915597 */,
  /* 3892 */ ((uint32_t)0x07792444 | ((uint32_t)(17) << 27)) /* 0.467075602 */,
  /* 3893 */ ((uint32_t)0x0779cc0f | ((uint32_t)(17) << 27)) /* 0.467235621 */,
  /* 3894 */ ((uint32_t)0x077a73dd | ((uint32_t)(17) << 27)) /* 0.467395654 */,
  /* 3895 */ ((uint32_t)0x077b1baf | ((uint32_t)(17) << 27)) /* 0.467555701 */,
  /* 3896 */ ((uint32_t)0x077bc385 | ((uint32_t)(17) << 27)) /* 0.467715761 */,
  /* 3897 */ ((uint32_t)0x077c6b5f | ((uint32_t)(17) << 27)) /* 0.467875835 */,
  /* 3898 */ ((uint32_t)0x077d133c | ((uint32_t)(17) << 27)) /* 0.468035922 */,
  /* 3899 */ ((uint32_t)0x077dbb1d | ((uint32_t)(17) << 27)) /* 0.468196023 */,
  /* 3900 */ ((uint32_t)0x077e6301 | ((uint32_t)(17) << 27)) /* 0.468356138 */,
  /* 3901 */ ((uint32_t)0x077f0ae9 | ((uint32_t)(17) << 27)) /* 0.468516267 */,
  /* 3902 */ ((uint32_t)0x077fb2d5 | ((uint32_t)(17) << 27)) /* 0.468676409 */,
  /* 3903 */ ((uint32_t)0x07805ac5 | ((uint32_t)(17) << 27)) /* 0.468836565 */,

  /* 3904 */ ((uint32_t)0x078102b8 | ((uint32_t)(17) << 27)) /* 0.468996735 */,
  /* 3905 */ ((uint32_t)0x0781aaaf | ((uint32_t)(17) << 27)) /* 0.469156918 */,
  /* 3906 */ ((uint32_t)0x078252aa | ((uint32_t)(17) << 27)) /* 0.469317115 */,
  /* 3907 */ ((uint32_t)0x0782faa8 | ((uint32_t)(17) << 27)) /* 0.469477326 */,
  /* 3908 */ ((uint32_t)0x0783a2aa | ((uint32_t)(17) << 27)) /* 0.469637550 */,
  /* 3909 */ ((uint32_t)0x07844aaf | ((uint32_t)(17) << 27)) /* 0.469797788 */,
  /* 3910 */ ((uint32_t)0x0784f2b8 | ((uint32_t)(17) << 27)) /* 0.469958040 */,
  /* 3911 */ ((uint32_t)0x07859ac5 | ((uint32_t)(17) << 27)) /* 0.470118305 */,
  /* 3912 */ ((uint32_t)0x078642d6 | ((uint32_t)(17) << 27)) /* 0.470278584 */,
  /* 3913 */ ((uint32_t)0x0786eaea | ((uint32_t)(17) << 27)) /* 0.470438877 */,
  /* 3914 */ ((uint32_t)0x07879302 | ((uint32_t)(17) << 27)) /* 0.470599183 */,
  /* 3915 */ ((uint32_t)0x07883b1e | ((uint32_t)(17) << 27)) /* 0.470759503 */,
  /* 3916 */ ((uint32_t)0x0788e33d | ((uint32_t)(17) << 27)) /* 0.470919836 */,
  /* 3917 */ ((uint32_t)0x07898b60 | ((uint32_t)(17) << 27)) /* 0.471080184 */,
  /* 3918 */ ((uint32_t)0x078a3386 | ((uint32_t)(17) << 27)) /* 0.471240545 */,
  /* 3919 */ ((uint32_t)0x078adbb0 | ((uint32_t)(17) << 27)) /* 0.471400919 */,

  /* 3920 */ ((uint32_t)0x078b83de | ((uint32_t)(17) << 27)) /* 0.471561307 */,
  /* 3921 */ ((uint32_t)0x078c2c10 | ((uint32_t)(17) << 27)) /* 0.471721709 */,
  /* 3922 */ ((uint32_t)0x078cd445 | ((uint32_t)(17) << 27)) /* 0.471882125 */,
  /* 3923 */ ((uint32_t)0x078d7c7e | ((uint32_t)(17) << 27)) /* 0.472042554 */,
  /* 3924 */ ((uint32_t)0x078e24ba | ((uint32_t)(17) << 27)) /* 0.472202996 */,
  /* 3925 */ ((uint32_t)0x078eccfb | ((uint32_t)(17) << 27)) /* 0.472363453 */,
  /* 3926 */ ((uint32_t)0x078f753e | ((uint32_t)(17) << 27)) /* 0.472523923 */,
  /* 3927 */ ((uint32_t)0x07901d86 | ((uint32_t)(17) << 27)) /* 0.472684406 */,
  /* 3928 */ ((uint32_t)0x0790c5d1 | ((uint32_t)(17) << 27)) /* 0.472844904 */,
  /* 3929 */ ((uint32_t)0x07916e20 | ((uint32_t)(17) << 27)) /* 0.473005414 */,
  /* 3930 */ ((uint32_t)0x07921672 | ((uint32_t)(17) << 27)) /* 0.473165939 */,
  /* 3931 */ ((uint32_t)0x0792bec8 | ((uint32_t)(17) << 27)) /* 0.473326477 */,
  /* 3932 */ ((uint32_t)0x07936722 | ((uint32_t)(17) << 27)) /* 0.473487029 */,
  /* 3933 */ ((uint32_t)0x07940f80 | ((uint32_t)(17) << 27)) /* 0.473647594 */,
  /* 3934 */ ((uint32_t)0x0794b7e1 | ((uint32_t)(17) << 27)) /* 0.473808173 */,
  /* 3935 */ ((uint32_t)0x07956045 | ((uint32_t)(17) << 27)) /* 0.473968765 */,

  /* 3936 */ ((uint32_t)0x079608ae | ((uint32_t)(17) << 27)) /* 0.474129372 */,
  /* 3937 */ ((uint32_t)0x0796b11a | ((uint32_t)(17) << 27)) /* 0.474289991 */,
  /* 3938 */ ((uint32_t)0x0797598a | ((uint32_t)(17) << 27)) /* 0.474450625 */,
  /* 3939 */ ((uint32_t)0x079801fd | ((uint32_t)(17) << 27)) /* 0.474611272 */,
  /* 3940 */ ((uint32_t)0x0798aa74 | ((uint32_t)(17) << 27)) /* 0.474771932 */,
  /* 3941 */ ((uint32_t)0x079952ee | ((uint32_t)(17) << 27)) /* 0.474932606 */,
  /* 3942 */ ((uint32_t)0x0799fb6d | ((uint32_t)(17) << 27)) /* 0.475093294 */,
  /* 3943 */ ((uint32_t)0x079aa3ef | ((uint32_t)(17) << 27)) /* 0.475253995 */,
  /* 3944 */ ((uint32_t)0x079b4c74 | ((uint32_t)(17) << 27)) /* 0.475414710 */,
  /* 3945 */ ((uint32_t)0x079bf4fd | ((uint32_t)(17) << 27)) /* 0.475575439 */,
  /* 3946 */ ((uint32_t)0x079c9d8a | ((uint32_t)(17) << 27)) /* 0.475736181 */,
  /* 3947 */ ((uint32_t)0x079d461b | ((uint32_t)(17) << 27)) /* 0.475896936 */,
  /* 3948 */ ((uint32_t)0x079deeaf | ((uint32_t)(17) << 27)) /* 0.476057705 */,
  /* 3949 */ ((uint32_t)0x079e9747 | ((uint32_t)(17) << 27)) /* 0.476218488 */,
  /* 3950 */ ((uint32_t)0x079f3fe2 | ((uint32_t)(17) << 27)) /* 0.476379285 */,
  /* 3951 */ ((uint32_t)0x079fe881 | ((uint32_t)(17) << 27)) /* 0.476540095 */,

  /* 3952 */ ((uint32_t)0x07a09124 | ((uint32_t)(17) << 27)) /* 0.476700918 */,
  /* 3953 */ ((uint32_t)0x07a139ca | ((uint32_t)(17) << 27)) /* 0.476861755 */,
  /* 3954 */ ((uint32_t)0x07a1e274 | ((uint32_t)(17) << 27)) /* 0.477022606 */,
  /* 3955 */ ((uint32_t)0x07a28b22 | ((uint32_t)(17) << 27)) /* 0.477183470 */,
  /* 3956 */ ((uint32_t)0x07a333d3 | ((uint32_t)(17) << 27)) /* 0.477344348 */,
  /* 3957 */ ((uint32_t)0x07a3dc88 | ((uint32_t)(17) << 27)) /* 0.477505239 */,
  /* 3958 */ ((uint32_t)0x07a48541 | ((uint32_t)(17) << 27)) /* 0.477666144 */,
  /* 3959 */ ((uint32_t)0x07a52dfd | ((uint32_t)(17) << 27)) /* 0.477827062 */,
  /* 3960 */ ((uint32_t)0x07a5d6bd | ((uint32_t)(17) << 27)) /* 0.477987994 */,
  /* 3961 */ ((uint32_t)0x07a67f80 | ((uint32_t)(17) << 27)) /* 0.478148940 */,
  /* 3962 */ ((uint32_t)0x07a72847 | ((uint32_t)(17) << 27)) /* 0.478309899 */,
  /* 3963 */ ((uint32_t)0x07a7d112 | ((uint32_t)(17) << 27)) /* 0.478470871 */,
  /* 3964 */ ((uint32_t)0x07a879e1 | ((uint32_t)(17) << 27)) /* 0.478631857 */,
  /* 3965 */ ((uint32_t)0x07a922b3 | ((uint32_t)(17) << 27)) /* 0.478792857 */,
  /* 3966 */ ((uint32_t)0x07a9cb88 | ((uint32_t)(17) << 27)) /* 0.478953870 */,
  /* 3967 */ ((uint32_t)0x07aa7462 | ((uint32_t)(17) << 27)) /* 0.479114897 */,

  /* 3968 */ ((uint32_t)0x07ab1d3e | ((uint32_t)(17) << 27)) /* 0.479275937 */,
  /* 3969 */ ((uint32_t)0x07abc61f | ((uint32_t)(17) << 27)) /* 0.479436991 */,
  /* 3970 */ ((uint32_t)0x07ac6f03 | ((uint32_t)(17) << 27)) /* 0.479598058 */,
  /* 3971 */ ((uint32_t)0x07ad17eb | ((uint32_t)(17) << 27)) /* 0.479759139 */,
  /* 3972 */ ((uint32_t)0x07adc0d6 | ((uint32_t)(17) << 27)) /* 0.479920233 */,
  /* 3973 */ ((uint32_t)0x07ae69c6 | ((uint32_t)(17) << 27)) /* 0.480081341 */,
  /* 3974 */ ((uint32_t)0x07af12b8 | ((uint32_t)(17) << 27)) /* 0.480242463 */,
  /* 3975 */ ((uint32_t)0x07afbbaf | ((uint32_t)(17) << 27)) /* 0.480403598 */,
  /* 3976 */ ((uint32_t)0x07b064a8 | ((uint32_t)(17) << 27)) /* 0.480564746 */,
  /* 3977 */ ((uint32_t)0x07b10da6 | ((uint32_t)(17) << 27)) /* 0.480725908 */,
  /* 3978 */ ((uint32_t)0x07b1b6a7 | ((uint32_t)(17) << 27)) /* 0.480887083 */,
  /* 3979 */ ((uint32_t)0x07b25fac | ((uint32_t)(17) << 27)) /* 0.481048272 */,
  /* 3980 */ ((uint32_t)0x07b308b5 | ((uint32_t)(17) << 27)) /* 0.481209475 */,
  /* 3981 */ ((uint32_t)0x07b3b1c1 | ((uint32_t)(17) << 27)) /* 0.481370691 */,
  /* 3982 */ ((uint32_t)0x07b45ad0 | ((uint32_t)(17) << 27)) /* 0.481531920 */,
  /* 3983 */ ((uint32_t)0x07b503e4 | ((uint32_t)(17) << 27)) /* 0.481693163 */,

  /* 3984 */ ((uint32_t)0x07b5acfb | ((uint32_t)(17) << 27)) /* 0.481854420 */,
  /* 3985 */ ((uint32_t)0x07b65615 | ((uint32_t)(17) << 27)) /* 0.482015690 */,
  /* 3986 */ ((uint32_t)0x07b6ff33 | ((uint32_t)(17) << 27)) /* 0.482176973 */,
  /* 3987 */ ((uint32_t)0x07b7a855 | ((uint32_t)(17) << 27)) /* 0.482338270 */,
  /* 3988 */ ((uint32_t)0x07b8517b | ((uint32_t)(17) << 27)) /* 0.482499580 */,
  /* 3989 */ ((uint32_t)0x07b8faa4 | ((uint32_t)(17) << 27)) /* 0.482660904 */,
  /* 3990 */ ((uint32_t)0x07b9a3d0 | ((uint32_t)(17) << 27)) /* 0.482822242 */,
  /* 3991 */ ((uint32_t)0x07ba4d01 | ((uint32_t)(17) << 27)) /* 0.482983592 */,
  /* 3992 */ ((uint32_t)0x07baf635 | ((uint32_t)(17) << 27)) /* 0.483144957 */,
  /* 3993 */ ((uint32_t)0x07bb9f6c | ((uint32_t)(17) << 27)) /* 0.483306335 */,
  /* 3994 */ ((uint32_t)0x07bc48a7 | ((uint32_t)(17) << 27)) /* 0.483467726 */,
  /* 3995 */ ((uint32_t)0x07bcf1e6 | ((uint32_t)(17) << 27)) /* 0.483629131 */,
  /* 3996 */ ((uint32_t)0x07bd9b28 | ((uint32_t)(17) << 27)) /* 0.483790549 */,
  /* 3997 */ ((uint32_t)0x07be446e | ((uint32_t)(17) << 27)) /* 0.483951980 */,
  /* 3998 */ ((uint32_t)0x07beedb8 | ((uint32_t)(17) << 27)) /* 0.484113426 */,
  /* 3999 */ ((uint32_t)0x07bf9705 | ((uint32_t)(17) << 27)) /* 0.484274884 */,

  /* 4000 */ ((uint32_t)0x07c04056 | ((uint32_t)(17) << 27)) /* 0.484436356 */,
  /* 4001 */ ((uint32_t)0x07c0e9aa | ((uint32_t)(17) << 27)) /* 0.484597842 */,
  /* 4002 */ ((uint32_t)0x07c19302 | ((uint32_t)(17) << 27)) /* 0.484759341 */,
  /* 4003 */ ((uint32_t)0x07c23c5e | ((uint32_t)(17) << 27)) /* 0.484920853 */,
  /* 4004 */ ((uint32_t)0x07c2e5bd | ((uint32_t)(17) << 27)) /* 0.485082379 */,
  /* 4005 */ ((uint32_t)0x07c38f20 | ((uint32_t)(17) << 27)) /* 0.485243918 */,
  /* 4006 */ ((uint32_t)0x07c43887 | ((uint32_t)(17) << 27)) /* 0.485405471 */,
  /* 4007 */ ((uint32_t)0x07c4e1f1 | ((uint32_t)(17) << 27)) /* 0.485567037 */,
  /* 4008 */ ((uint32_t)0x07c58b5f | ((uint32_t)(17) << 27)) /* 0.485728617 */,
  /* 4009 */ ((uint32_t)0x07c634d0 | ((uint32_t)(17) << 27)) /* 0.485890210 */,
  /* 4010 */ ((uint32_t)0x07c6de45 | ((uint32_t)(17) << 27)) /* 0.486051817 */,
  /* 4011 */ ((uint32_t)0x07c787bd | ((uint32_t)(17) << 27)) /* 0.486213436 */,
  /* 4012 */ ((uint32_t)0x07c83139 | ((uint32_t)(17) << 27)) /* 0.486375070 */,
  /* 4013 */ ((uint32_t)0x07c8dab9 | ((uint32_t)(17) << 27)) /* 0.486536717 */,
  /* 4014 */ ((uint32_t)0x07c9843c | ((uint32_t)(17) << 27)) /* 0.486698377 */,
  /* 4015 */ ((uint32_t)0x07ca2dc3 | ((uint32_t)(17) << 27)) /* 0.486860051 */,

  /* 4016 */ ((uint32_t)0x07cad74e | ((uint32_t)(17) << 27)) /* 0.487021738 */,
  /* 4017 */ ((uint32_t)0x07cb80dc | ((uint32_t)(17) << 27)) /* 0.487183438 */,
  /* 4018 */ ((uint32_t)0x07cc2a6e | ((uint32_t)(17) << 27)) /* 0.487345152 */,
  /* 4019 */ ((uint32_t)0x07ccd403 | ((uint32_t)(17) << 27)) /* 0.487506879 */,
  /* 4020 */ ((uint32_t)0x07cd7d9c | ((uint32_t)(17) << 27)) /* 0.487668620 */,
  /* 4021 */ ((uint32_t)0x07ce2739 | ((uint32_t)(17) << 27)) /* 0.487830374 */,
  /* 4022 */ ((uint32_t)0x07ced0d9 | ((uint32_t)(17) << 27)) /* 0.487992142 */,
  /* 4023 */ ((uint32_t)0x07cf7a7d | ((uint32_t)(17) << 27)) /* 0.488153923 */,
  /* 4024 */ ((uint32_t)0x07d02424 | ((uint32_t)(17) << 27)) /* 0.488315717 */,
  /* 4025 */ ((uint32_t)0x07d0cdcf | ((uint32_t)(17) << 27)) /* 0.488477525 */,
  /* 4026 */ ((uint32_t)0x07d1777e | ((uint32_t)(17) << 27)) /* 0.488639346 */,
  /* 4027 */ ((uint32_t)0x07d22130 | ((uint32_t)(17) << 27)) /* 0.488801181 */,
  /* 4028 */ ((uint32_t)0x07d2cae5 | ((uint32_t)(17) << 27)) /* 0.488963029 */,
  /* 4029 */ ((uint32_t)0x07d3749f | ((uint32_t)(17) << 27)) /* 0.489124890 */,
  /* 4030 */ ((uint32_t)0x07d41e5c | ((uint32_t)(17) << 27)) /* 0.489286765 */,
  /* 4031 */ ((uint32_t)0x07d4c81c | ((uint32_t)(17) << 27)) /* 0.489448653 */,

  /* 4032 */ ((uint32_t)0x07d571e0 | ((uint32_t)(17) << 27)) /* 0.489610555 */,
  /* 4033 */ ((uint32_t)0x07d61ba8 | ((uint32_t)(17) << 27)) /* 0.489772470 */,
  /* 4034 */ ((uint32_t)0x07d6c573 | ((uint32_t)(17) << 27)) /* 0.489934398 */,
  /* 4035 */ ((uint32_t)0x07d76f42 | ((uint32_t)(17) << 27)) /* 0.490096340 */,
  /* 4036 */ ((uint32_t)0x07d81915 | ((uint32_t)(17) << 27)) /* 0.490258295 */,
  /* 4037 */ ((uint32_t)0x07d8c2eb | ((uint32_t)(17) << 27)) /* 0.490420263 */,
  /* 4038 */ ((uint32_t)0x07d96cc4 | ((uint32_t)(17) << 27)) /* 0.490582245 */,
  /* 4039 */ ((uint32_t)0x07da16a2 | ((uint32_t)(17) << 27)) /* 0.490744240 */,
  /* 4040 */ ((uint32_t)0x07dac083 | ((uint32_t)(17) << 27)) /* 0.490906249 */,
  /* 4041 */ ((uint32_t)0x07db6a67 | ((uint32_t)(17) << 27)) /* 0.491068271 */,
  /* 4042 */ ((uint32_t)0x07dc144f | ((uint32_t)(17) << 27)) /* 0.491230306 */,
  /* 4043 */ ((uint32_t)0x07dcbe3b | ((uint32_t)(17) << 27)) /* 0.491392355 */,
  /* 4044 */ ((uint32_t)0x07dd682a | ((uint32_t)(17) << 27)) /* 0.491554417 */,
  /* 4045 */ ((uint32_t)0x07de121d | ((uint32_t)(17) << 27)) /* 0.491716492 */,
  /* 4046 */ ((uint32_t)0x07debc13 | ((uint32_t)(17) << 27)) /* 0.491878581 */,
  /* 4047 */ ((uint32_t)0x07df660d | ((uint32_t)(17) << 27)) /* 0.492040683 */,

  /* 4048 */ ((uint32_t)0x07e0100a | ((uint32_t)(17) << 27)) /* 0.492202799 */,
  /* 4049 */ ((uint32_t)0x07e0ba0c | ((uint32_t)(17) << 27)) /* 0.492364928 */,
  /* 4050 */ ((uint32_t)0x07e16410 | ((uint32_t)(17) << 27)) /* 0.492527070 */,
  /* 4051 */ ((uint32_t)0x07e20e19 | ((uint32_t)(17) << 27)) /* 0.492689225 */,
  /* 4052 */ ((uint32_t)0x07e2b824 | ((uint32_t)(17) << 27)) /* 0.492851394 */,
  /* 4053 */ ((uint32_t)0x07e36234 | ((uint32_t)(17) << 27)) /* 0.493013576 */,
  /* 4054 */ ((uint32_t)0x07e40c47 | ((uint32_t)(17) << 27)) /* 0.493175772 */,
  /* 4055 */ ((uint32_t)0x07e4b65e | ((uint32_t)(17) << 27)) /* 0.493337981 */,
  /* 4056 */ ((uint32_t)0x07e56078 | ((uint32_t)(17) << 27)) /* 0.493500203 */,
  /* 4057 */ ((uint32_t)0x07e60a95 | ((uint32_t)(17) << 27)) /* 0.493662438 */,
  /* 4058 */ ((uint32_t)0x07e6b4b7 | ((uint32_t)(17) << 27)) /* 0.493824687 */,
  /* 4059 */ ((uint32_t)0x07e75edc | ((uint32_t)(17) << 27)) /* 0.493986949 */,
  /* 4060 */ ((uint32_t)0x07e80904 | ((uint32_t)(17) << 27)) /* 0.494149225 */,
  /* 4061 */ ((uint32_t)0x07e8b330 | ((uint32_t)(17) << 27)) /* 0.494311514 */,
  /* 4062 */ ((uint32_t)0x07e95d60 | ((uint32_t)(17) << 27)) /* 0.494473816 */,
  /* 4063 */ ((uint32_t)0x07ea0793 | ((uint32_t)(17) << 27)) /* 0.494636131 */,

  /* 4064 */ ((uint32_t)0x07eab1ca | ((uint32_t)(17) << 27)) /* 0.494798460 */,
  /* 4065 */ ((uint32_t)0x07eb5c04 | ((uint32_t)(17) << 27)) /* 0.494960802 */,
  /* 4066 */ ((uint32_t)0x07ec0642 | ((uint32_t)(17) << 27)) /* 0.495123158 */,
  /* 4067 */ ((uint32_t)0x07ecb084 | ((uint32_t)(17) << 27)) /* 0.495285526 */,
  /* 4068 */ ((uint32_t)0x07ed5ac9 | ((uint32_t)(17) << 27)) /* 0.495447908 */,
  /* 4069 */ ((uint32_t)0x07ee0512 | ((uint32_t)(17) << 27)) /* 0.495610304 */,
  /* 4070 */ ((uint32_t)0x07eeaf5e | ((uint32_t)(17) << 27)) /* 0.495772712 */,
  /* 4071 */ ((uint32_t)0x07ef59ae | ((uint32_t)(17) << 27)) /* 0.495935134 */,
  /* 4072 */ ((uint32_t)0x07f00401 | ((uint32_t)(17) << 27)) /* 0.496097570 */,
  /* 4073 */ ((uint32_t)0x07f0ae58 | ((uint32_t)(17) << 27)) /* 0.496260018 */,
  /* 4074 */ ((uint32_t)0x07f158b3 | ((uint32_t)(17) << 27)) /* 0.496422480 */,
  /* 4075 */ ((uint32_t)0x07f20311 | ((uint32_t)(17) << 27)) /* 0.496584955 */,
  /* 4076 */ ((uint32_t)0x07f2ad72 | ((uint32_t)(17) << 27)) /* 0.496747444 */,
  /* 4077 */ ((uint32_t)0x07f357d8 | ((uint32_t)(17) << 27)) /* 0.496909945 */,
  /* 4078 */ ((uint32_t)0x07f40240 | ((uint32_t)(17) << 27)) /* 0.497072460 */,
  /* 4079 */ ((uint32_t)0x07f4acad | ((uint32_t)(17) << 27)) /* 0.497234989 */,

  /* 4080 */ ((uint32_t)0x07f5571d | ((uint32_t)(17) << 27)) /* 0.497397530 */,
  /* 4081 */ ((uint32_t)0x07f60190 | ((uint32_t)(17) << 27)) /* 0.497560085 */,
  /* 4082 */ ((uint32_t)0x07f6ac07 | ((uint32_t)(17) << 27)) /* 0.497722653 */,
  /* 4083 */ ((uint32_t)0x07f75682 | ((uint32_t)(17) << 27)) /* 0.497885235 */,
  /* 4084 */ ((uint32_t)0x07f80100 | ((uint32_t)(17) << 27)) /* 0.498047829 */,
  /* 4085 */ ((uint32_t)0x07f8ab82 | ((uint32_t)(17) << 27)) /* 0.498210437 */,
  /* 4086 */ ((uint32_t)0x07f95607 | ((uint32_t)(17) << 27)) /* 0.498373058 */,
  /* 4087 */ ((uint32_t)0x07fa0090 | ((uint32_t)(17) << 27)) /* 0.498535693 */,
  /* 4088 */ ((uint32_t)0x07faab1c | ((uint32_t)(17) << 27)) /* 0.498698341 */,
  /* 4089 */ ((uint32_t)0x07fb55ac | ((uint32_t)(17) << 27)) /* 0.498861002 */,
  /* 4090 */ ((uint32_t)0x07fc0040 | ((uint32_t)(17) << 27)) /* 0.499023676 */,
  /* 4091 */ ((uint32_t)0x07fcaad7 | ((uint32_t)(17) << 27)) /* 0.499186364 */,
  /* 4092 */ ((uint32_t)0x07fd5572 | ((uint32_t)(17) << 27)) /* 0.499349064 */,
  /* 4093 */ ((uint32_t)0x07fe0010 | ((uint32_t)(17) << 27)) /* 0.499511778 */,
  /* 4094 */ ((uint32_t)0x07feaab2 | ((uint32_t)(17) << 27)) /* 0.499674506 */,
  /* 4095 */ ((uint32_t)0x07ff5557 | ((uint32_t)(17) << 27)) /* 0.499837246 */,

  /* 4096 */ ((uint32_t)0x04000000 | ((uint32_t)(18) << 27)) /* 0.250000000 */,
  /* 4097 */ ((uint32_t)0x04005556 | ((uint32_t)(18) << 27)) /* 0.250081384 */,
  /* 4098 */ ((uint32_t)0x0400aaae | ((uint32_t)(18) << 27)) /* 0.250162774 */,
  /* 4099 */ ((uint32_t)0x04010008 | ((uint32_t)(18) << 27)) /* 0.250244170 */,
  /* 4100 */ ((uint32_t)0x04015563 | ((uint32_t)(18) << 27)) /* 0.250325574 */,
  /* 4101 */ ((uint32_t)0x0401aac1 | ((uint32_t)(18) << 27)) /* 0.250406984 */,
  /* 4102 */ ((uint32_t)0x04020020 | ((uint32_t)(18) << 27)) /* 0.250488400 */,
  /* 4103 */ ((uint32_t)0x04025581 | ((uint32_t)(18) << 27)) /* 0.250569824 */,
  /* 4104 */ ((uint32_t)0x0402aae3 | ((uint32_t)(18) << 27)) /* 0.250651254 */,
  /* 4105 */ ((uint32_t)0x04030048 | ((uint32_t)(18) << 27)) /* 0.250732690 */,
  /* 4106 */ ((uint32_t)0x040355ae | ((uint32_t)(18) << 27)) /* 0.250814133 */,
  /* 4107 */ ((uint32_t)0x0403ab16 | ((uint32_t)(18) << 27)) /* 0.250895583 */,
  /* 4108 */ ((uint32_t)0x04040080 | ((uint32_t)(18) << 27)) /* 0.250977039 */,
  /* 4109 */ ((uint32_t)0x040455eb | ((uint32_t)(18) << 27)) /* 0.251058502 */,
  /* 4110 */ ((uint32_t)0x0404ab59 | ((uint32_t)(18) << 27)) /* 0.251139971 */,
  /* 4111 */ ((uint32_t)0x040500c8 | ((uint32_t)(18) << 27)) /* 0.251221448 */,

  /* 4112 */ ((uint32_t)0x04055638 | ((uint32_t)(18) << 27)) /* 0.251302930 */,
  /* 4113 */ ((uint32_t)0x0405abab | ((uint32_t)(18) << 27)) /* 0.251384420 */,
  /* 4114 */ ((uint32_t)0x0406011f | ((uint32_t)(18) << 27)) /* 0.251465916 */,
  /* 4115 */ ((uint32_t)0x04065696 | ((uint32_t)(18) << 27)) /* 0.251547418 */,
  /* 4116 */ ((uint32_t)0x0406ac0e | ((uint32_t)(18) << 27)) /* 0.251628927 */,
  /* 4117 */ ((uint32_t)0x04070187 | ((uint32_t)(18) << 27)) /* 0.251710443 */,
  /* 4118 */ ((uint32_t)0x04075703 | ((uint32_t)(18) << 27)) /* 0.251791965 */,
  /* 4119 */ ((uint32_t)0x0407ac80 | ((uint32_t)(18) << 27)) /* 0.251873494 */,
  /* 4120 */ ((uint32_t)0x040801ff | ((uint32_t)(18) << 27)) /* 0.251955030 */,
  /* 4121 */ ((uint32_t)0x04085780 | ((uint32_t)(18) << 27)) /* 0.252036572 */,
  /* 4122 */ ((uint32_t)0x0408ad02 | ((uint32_t)(18) << 27)) /* 0.252118121 */,
  /* 4123 */ ((uint32_t)0x04090287 | ((uint32_t)(18) << 27)) /* 0.252199676 */,
  /* 4124 */ ((uint32_t)0x0409580d | ((uint32_t)(18) << 27)) /* 0.252281238 */,
  /* 4125 */ ((uint32_t)0x0409ad95 | ((uint32_t)(18) << 27)) /* 0.252362807 */,
  /* 4126 */ ((uint32_t)0x040a031e | ((uint32_t)(18) << 27)) /* 0.252444382 */,
  /* 4127 */ ((uint32_t)0x040a58aa | ((uint32_t)(18) << 27)) /* 0.252525963 */,

  /* 4128 */ ((uint32_t)0x040aae37 | ((uint32_t)(18) << 27)) /* 0.252607552 */,
  /* 4129 */ ((uint32_t)0x040b03c6 | ((uint32_t)(18) << 27)) /* 0.252689147 */,
  /* 4130 */ ((uint32_t)0x040b5957 | ((uint32_t)(18) << 27)) /* 0.252770748 */,
  /* 4131 */ ((uint32_t)0x040baee9 | ((uint32_t)(18) << 27)) /* 0.252852356 */,
  /* 4132 */ ((uint32_t)0x040c047e | ((uint32_t)(18) << 27)) /* 0.252933971 */,
  /* 4133 */ ((uint32_t)0x040c5a14 | ((uint32_t)(18) << 27)) /* 0.253015592 */,
  /* 4134 */ ((uint32_t)0x040cafab | ((uint32_t)(18) << 27)) /* 0.253097220 */,
  /* 4135 */ ((uint32_t)0x040d0545 | ((uint32_t)(18) << 27)) /* 0.253178854 */,
  /* 4136 */ ((uint32_t)0x040d5ae0 | ((uint32_t)(18) << 27)) /* 0.253260495 */,
  /* 4137 */ ((uint32_t)0x040db07d | ((uint32_t)(18) << 27)) /* 0.253342143 */,
  /* 4138 */ ((uint32_t)0x040e061c | ((uint32_t)(18) << 27)) /* 0.253423797 */,
  /* 4139 */ ((uint32_t)0x040e5bbd | ((uint32_t)(18) << 27)) /* 0.253505457 */,
  /* 4140 */ ((uint32_t)0x040eb15f | ((uint32_t)(18) << 27)) /* 0.253587125 */,
  /* 4141 */ ((uint32_t)0x040f0703 | ((uint32_t)(18) << 27)) /* 0.253668799 */,
  /* 4142 */ ((uint32_t)0x040f5ca9 | ((uint32_t)(18) << 27)) /* 0.253750479 */,
  /* 4143 */ ((uint32_t)0x040fb251 | ((uint32_t)(18) << 27)) /* 0.253832166 */,

  /* 4144 */ ((uint32_t)0x041007fa | ((uint32_t)(18) << 27)) /* 0.253913860 */,
  /* 4145 */ ((uint32_t)0x04105da6 | ((uint32_t)(18) << 27)) /* 0.253995560 */,
  /* 4146 */ ((uint32_t)0x0410b353 | ((uint32_t)(18) << 27)) /* 0.254077266 */,
  /* 4147 */ ((uint32_t)0x04110901 | ((uint32_t)(18) << 27)) /* 0.254158980 */,
  /* 4148 */ ((uint32_t)0x04115eb2 | ((uint32_t)(18) << 27)) /* 0.254240700 */,
  /* 4149 */ ((uint32_t)0x0411b464 | ((uint32_t)(18) << 27)) /* 0.254322426 */,
  /* 4150 */ ((uint32_t)0x04120a18 | ((uint32_t)(18) << 27)) /* 0.254404159 */,
  /* 4151 */ ((uint32_t)0x04125fce | ((uint32_t)(18) << 27)) /* 0.254485899 */,
  /* 4152 */ ((uint32_t)0x0412b586 | ((uint32_t)(18) << 27)) /* 0.254567645 */,
  /* 4153 */ ((uint32_t)0x04130b3f | ((uint32_t)(18) << 27)) /* 0.254649397 */,
  /* 4154 */ ((uint32_t)0x041360fa | ((uint32_t)(18) << 27)) /* 0.254731157 */,
  /* 4155 */ ((uint32_t)0x0413b6b7 | ((uint32_t)(18) << 27)) /* 0.254812922 */,
  /* 4156 */ ((uint32_t)0x04140c75 | ((uint32_t)(18) << 27)) /* 0.254894695 */,
  /* 4157 */ ((uint32_t)0x04146236 | ((uint32_t)(18) << 27)) /* 0.254976474 */,
  /* 4158 */ ((uint32_t)0x0414b7f8 | ((uint32_t)(18) << 27)) /* 0.255058259 */,
  /* 4159 */ ((uint32_t)0x04150dbc | ((uint32_t)(18) << 27)) /* 0.255140051 */,

  /* 4160 */ ((uint32_t)0x04156381 | ((uint32_t)(18) << 27)) /* 0.255221850 */,
  /* 4161 */ ((uint32_t)0x0415b949 | ((uint32_t)(18) << 27)) /* 0.255303655 */,
  /* 4162 */ ((uint32_t)0x04160f12 | ((uint32_t)(18) << 27)) /* 0.255385467 */,
  /* 4163 */ ((uint32_t)0x041664dd | ((uint32_t)(18) << 27)) /* 0.255467285 */,
  /* 4164 */ ((uint32_t)0x0416baaa | ((uint32_t)(18) << 27)) /* 0.255549110 */,
  /* 4165 */ ((uint32_t)0x04171078 | ((uint32_t)(18) << 27)) /* 0.255630941 */,
  /* 4166 */ ((uint32_t)0x04176648 | ((uint32_t)(18) << 27)) /* 0.255712779 */,
  /* 4167 */ ((uint32_t)0x0417bc1a | ((uint32_t)(18) << 27)) /* 0.255794624 */,
  /* 4168 */ ((uint32_t)0x041811ee | ((uint32_t)(18) << 27)) /* 0.255876475 */,
  /* 4169 */ ((uint32_t)0x041867c3 | ((uint32_t)(18) << 27)) /* 0.255958332 */,
  /* 4170 */ ((uint32_t)0x0418bd9b | ((uint32_t)(18) << 27)) /* 0.256040196 */,
  /* 4171 */ ((uint32_t)0x04191374 | ((uint32_t)(18) << 27)) /* 0.256122067 */,
  /* 4172 */ ((uint32_t)0x0419694e | ((uint32_t)(18) << 27)) /* 0.256203944 */,
  /* 4173 */ ((uint32_t)0x0419bf2b | ((uint32_t)(18) << 27)) /* 0.256285828 */,
  /* 4174 */ ((uint32_t)0x041a1509 | ((uint32_t)(18) << 27)) /* 0.256367718 */,
  /* 4175 */ ((uint32_t)0x041a6ae9 | ((uint32_t)(18) << 27)) /* 0.256449615 */,

  /* 4176 */ ((uint32_t)0x041ac0cb | ((uint32_t)(18) << 27)) /* 0.256531518 */,
  /* 4177 */ ((uint32_t)0x041b16ae | ((uint32_t)(18) << 27)) /* 0.256613428 */,
  /* 4178 */ ((uint32_t)0x041b6c94 | ((uint32_t)(18) << 27)) /* 0.256695344 */,
  /* 4179 */ ((uint32_t)0x041bc27b | ((uint32_t)(18) << 27)) /* 0.256777267 */,
  /* 4180 */ ((uint32_t)0x041c1863 | ((uint32_t)(18) << 27)) /* 0.256859197 */,
  /* 4181 */ ((uint32_t)0x041c6e4e | ((uint32_t)(18) << 27)) /* 0.256941133 */,
  /* 4182 */ ((uint32_t)0x041cc43a | ((uint32_t)(18) << 27)) /* 0.257023076 */,
  /* 4183 */ ((uint32_t)0x041d1a28 | ((uint32_t)(18) << 27)) /* 0.257105025 */,
  /* 4184 */ ((uint32_t)0x041d7018 | ((uint32_t)(18) << 27)) /* 0.257186980 */,
  /* 4185 */ ((uint32_t)0x041dc60a | ((uint32_t)(18) << 27)) /* 0.257268942 */,
  /* 4186 */ ((uint32_t)0x041e1bfd | ((uint32_t)(18) << 27)) /* 0.257350911 */,
  /* 4187 */ ((uint32_t)0x041e71f2 | ((uint32_t)(18) << 27)) /* 0.257432886 */,
  /* 4188 */ ((uint32_t)0x041ec7e9 | ((uint32_t)(18) << 27)) /* 0.257514868 */,
  /* 4189 */ ((uint32_t)0x041f1de1 | ((uint32_t)(18) << 27)) /* 0.257596856 */,
  /* 4190 */ ((uint32_t)0x041f73dc | ((uint32_t)(18) << 27)) /* 0.257678851 */,
  /* 4191 */ ((uint32_t)0x041fc9d8 | ((uint32_t)(18) << 27)) /* 0.257760852 */,

  /* 4192 */ ((uint32_t)0x04201fd5 | ((uint32_t)(18) << 27)) /* 0.257842860 */,
  /* 4193 */ ((uint32_t)0x042075d5 | ((uint32_t)(18) << 27)) /* 0.257924875 */,
  /* 4194 */ ((uint32_t)0x0420cbd6 | ((uint32_t)(18) << 27)) /* 0.258006895 */,
  /* 4195 */ ((uint32_t)0x042121d9 | ((uint32_t)(18) << 27)) /* 0.258088923 */,
  /* 4196 */ ((uint32_t)0x042177de | ((uint32_t)(18) << 27)) /* 0.258170957 */,
  /* 4197 */ ((uint32_t)0x0421cde5 | ((uint32_t)(18) << 27)) /* 0.258252997 */,
  /* 4198 */ ((uint32_t)0x042223ed | ((uint32_t)(18) << 27)) /* 0.258335044 */,
  /* 4199 */ ((uint32_t)0x042279f7 | ((uint32_t)(18) << 27)) /* 0.258417097 */,
  /* 4200 */ ((uint32_t)0x0422d003 | ((uint32_t)(18) << 27)) /* 0.258499157 */,
  /* 4201 */ ((uint32_t)0x04232611 | ((uint32_t)(18) << 27)) /* 0.258581224 */,
  /* 4202 */ ((uint32_t)0x04237c20 | ((uint32_t)(18) << 27)) /* 0.258663297 */,
  /* 4203 */ ((uint32_t)0x0423d231 | ((uint32_t)(18) << 27)) /* 0.258745376 */,
  /* 4204 */ ((uint32_t)0x04242844 | ((uint32_t)(18) << 27)) /* 0.258827462 */,
  /* 4205 */ ((uint32_t)0x04247e58 | ((uint32_t)(18) << 27)) /* 0.258909555 */,
  /* 4206 */ ((uint32_t)0x0424d46e | ((uint32_t)(18) << 27)) /* 0.258991654 */,
  /* 4207 */ ((uint32_t)0x04252a87 | ((uint32_t)(18) << 27)) /* 0.259073760 */,

  /* 4208 */ ((uint32_t)0x042580a0 | ((uint32_t)(18) << 27)) /* 0.259155872 */,
  /* 4209 */ ((uint32_t)0x0425d6bc | ((uint32_t)(18) << 27)) /* 0.259237990 */,
  /* 4210 */ ((uint32_t)0x04262cd9 | ((uint32_t)(18) << 27)) /* 0.259320115 */,
  /* 4211 */ ((uint32_t)0x042682f8 | ((uint32_t)(18) << 27)) /* 0.259402247 */,
  /* 4212 */ ((uint32_t)0x0426d919 | ((uint32_t)(18) << 27)) /* 0.259484385 */,
  /* 4213 */ ((uint32_t)0x04272f3b | ((uint32_t)(18) << 27)) /* 0.259566529 */,
  /* 4214 */ ((uint32_t)0x04278560 | ((uint32_t)(18) << 27)) /* 0.259648680 */,
  /* 4215 */ ((uint32_t)0x0427db86 | ((uint32_t)(18) << 27)) /* 0.259730838 */,
  /* 4216 */ ((uint32_t)0x042831ad | ((uint32_t)(18) << 27)) /* 0.259813002 */,
  /* 4217 */ ((uint32_t)0x042887d7 | ((uint32_t)(18) << 27)) /* 0.259895173 */,
  /* 4218 */ ((uint32_t)0x0428de02 | ((uint32_t)(18) << 27)) /* 0.259977350 */,
  /* 4219 */ ((uint32_t)0x0429342f | ((uint32_t)(18) << 27)) /* 0.260059533 */,
  /* 4220 */ ((uint32_t)0x04298a5e | ((uint32_t)(18) << 27)) /* 0.260141723 */,
  /* 4221 */ ((uint32_t)0x0429e08e | ((uint32_t)(18) << 27)) /* 0.260223920 */,
  /* 4222 */ ((uint32_t)0x042a36c0 | ((uint32_t)(18) << 27)) /* 0.260306123 */,
  /* 4223 */ ((uint32_t)0x042a8cf4 | ((uint32_t)(18) << 27)) /* 0.260388332 */,

  /* 4224 */ ((uint32_t)0x042ae32a | ((uint32_t)(18) << 27)) /* 0.260470548 */,
  /* 4225 */ ((uint32_t)0x042b3962 | ((uint32_t)(18) << 27)) /* 0.260552771 */,
  /* 4226 */ ((uint32_t)0x042b8f9b | ((uint32_t)(18) << 27)) /* 0.260635000 */,
  /* 4227 */ ((uint32_t)0x042be5d6 | ((uint32_t)(18) << 27)) /* 0.260717235 */,
  /* 4228 */ ((uint32_t)0x042c3c12 | ((uint32_t)(18) << 27)) /* 0.260799477 */,
  /* 4229 */ ((uint32_t)0x042c9251 | ((uint32_t)(18) << 27)) /* 0.260881725 */,
  /* 4230 */ ((uint32_t)0x042ce891 | ((uint32_t)(18) << 27)) /* 0.260963980 */,
  /* 4231 */ ((uint32_t)0x042d3ed3 | ((uint32_t)(18) << 27)) /* 0.261046242 */,
  /* 4232 */ ((uint32_t)0x042d9516 | ((uint32_t)(18) << 27)) /* 0.261128510 */,
  /* 4233 */ ((uint32_t)0x042deb5c | ((uint32_t)(18) << 27)) /* 0.261210784 */,
  /* 4234 */ ((uint32_t)0x042e41a3 | ((uint32_t)(18) << 27)) /* 0.261293065 */,
  /* 4235 */ ((uint32_t)0x042e97ec | ((uint32_t)(18) << 27)) /* 0.261375352 */,
  /* 4236 */ ((uint32_t)0x042eee36 | ((uint32_t)(18) << 27)) /* 0.261457646 */,
  /* 4237 */ ((uint32_t)0x042f4482 | ((uint32_t)(18) << 27)) /* 0.261539946 */,
  /* 4238 */ ((uint32_t)0x042f9ad1 | ((uint32_t)(18) << 27)) /* 0.261622253 */,
  /* 4239 */ ((uint32_t)0x042ff120 | ((uint32_t)(18) << 27)) /* 0.261704566 */,

  /* 4240 */ ((uint32_t)0x04304772 | ((uint32_t)(18) << 27)) /* 0.261786886 */,
  /* 4241 */ ((uint32_t)0x04309dc5 | ((uint32_t)(18) << 27)) /* 0.261869212 */,
  /* 4242 */ ((uint32_t)0x0430f41a | ((uint32_t)(18) << 27)) /* 0.261951545 */,
  /* 4243 */ ((uint32_t)0x04314a71 | ((uint32_t)(18) << 27)) /* 0.262033884 */,
  /* 4244 */ ((uint32_t)0x0431a0c9 | ((uint32_t)(18) << 27)) /* 0.262116229 */,
  /* 4245 */ ((uint32_t)0x0431f723 | ((uint32_t)(18) << 27)) /* 0.262198581 */,
  /* 4246 */ ((uint32_t)0x04324d7f | ((uint32_t)(18) << 27)) /* 0.262280940 */,
  /* 4247 */ ((uint32_t)0x0432a3dd | ((uint32_t)(18) << 27)) /* 0.262363305 */,
  /* 4248 */ ((uint32_t)0x0432fa3d | ((uint32_t)(18) << 27)) /* 0.262445676 */,
  /* 4249 */ ((uint32_t)0x0433509e | ((uint32_t)(18) << 27)) /* 0.262528054 */,
  /* 4250 */ ((uint32_t)0x0433a701 | ((uint32_t)(18) << 27)) /* 0.262610438 */,
  /* 4251 */ ((uint32_t)0x0433fd65 | ((uint32_t)(18) << 27)) /* 0.262692829 */,
  /* 4252 */ ((uint32_t)0x043453cc | ((uint32_t)(18) << 27)) /* 0.262775227 */,
  /* 4253 */ ((uint32_t)0x0434aa34 | ((uint32_t)(18) << 27)) /* 0.262857630 */,
  /* 4254 */ ((uint32_t)0x0435009d | ((uint32_t)(18) << 27)) /* 0.262940040 */,
  /* 4255 */ ((uint32_t)0x04355709 | ((uint32_t)(18) << 27)) /* 0.263022457 */,

  /* 4256 */ ((uint32_t)0x0435ad76 | ((uint32_t)(18) << 27)) /* 0.263104880 */,
  /* 4257 */ ((uint32_t)0x043603e5 | ((uint32_t)(18) << 27)) /* 0.263187310 */,
  /* 4258 */ ((uint32_t)0x04365a56 | ((uint32_t)(18) << 27)) /* 0.263269746 */,
  /* 4259 */ ((uint32_t)0x0436b0c9 | ((uint32_t)(18) << 27)) /* 0.263352188 */,
  /* 4260 */ ((uint32_t)0x0437073d | ((uint32_t)(18) << 27)) /* 0.263434637 */,
  /* 4261 */ ((uint32_t)0x04375db3 | ((uint32_t)(18) << 27)) /* 0.263517093 */,
  /* 4262 */ ((uint32_t)0x0437b42a | ((uint32_t)(18) << 27)) /* 0.263599554 */,
  /* 4263 */ ((uint32_t)0x04380aa4 | ((uint32_t)(18) << 27)) /* 0.263682023 */,
  /* 4264 */ ((uint32_t)0x0438611f | ((uint32_t)(18) << 27)) /* 0.263764497 */,
  /* 4265 */ ((uint32_t)0x0438b79c | ((uint32_t)(18) << 27)) /* 0.263846979 */,
  /* 4266 */ ((uint32_t)0x04390e1a | ((uint32_t)(18) << 27)) /* 0.263929466 */,
  /* 4267 */ ((uint32_t)0x0439649b | ((uint32_t)(18) << 27)) /* 0.264011960 */,
  /* 4268 */ ((uint32_t)0x0439bb1d | ((uint32_t)(18) << 27)) /* 0.264094461 */,
  /* 4269 */ ((uint32_t)0x043a11a1 | ((uint32_t)(18) << 27)) /* 0.264176968 */,
  /* 4270 */ ((uint32_t)0x043a6826 | ((uint32_t)(18) << 27)) /* 0.264259481 */,
  /* 4271 */ ((uint32_t)0x043abead | ((uint32_t)(18) << 27)) /* 0.264342001 */,

  /* 4272 */ ((uint32_t)0x043b1536 | ((uint32_t)(18) << 27)) /* 0.264424527 */,
  /* 4273 */ ((uint32_t)0x043b6bc1 | ((uint32_t)(18) << 27)) /* 0.264507060 */,
  /* 4274 */ ((uint32_t)0x043bc24d | ((uint32_t)(18) << 27)) /* 0.264589599 */,
  /* 4275 */ ((uint32_t)0x043c18dc | ((uint32_t)(18) << 27)) /* 0.264672145 */,
  /* 4276 */ ((uint32_t)0x043c6f6c | ((uint32_t)(18) << 27)) /* 0.264754697 */,
  /* 4277 */ ((uint32_t)0x043cc5fd | ((uint32_t)(18) << 27)) /* 0.264837255 */,
  /* 4278 */ ((uint32_t)0x043d1c91 | ((uint32_t)(18) << 27)) /* 0.264919820 */,
  /* 4279 */ ((uint32_t)0x043d7326 | ((uint32_t)(18) << 27)) /* 0.265002392 */,
  /* 4280 */ ((uint32_t)0x043dc9bc | ((uint32_t)(18) << 27)) /* 0.265084969 */,
  /* 4281 */ ((uint32_t)0x043e2055 | ((uint32_t)(18) << 27)) /* 0.265167554 */,
  /* 4282 */ ((uint32_t)0x043e76ef | ((uint32_t)(18) << 27)) /* 0.265250144 */,
  /* 4283 */ ((uint32_t)0x043ecd8b | ((uint32_t)(18) << 27)) /* 0.265332741 */,
  /* 4284 */ ((uint32_t)0x043f2429 | ((uint32_t)(18) << 27)) /* 0.265415345 */,
  /* 4285 */ ((uint32_t)0x043f7ac8 | ((uint32_t)(18) << 27)) /* 0.265497955 */,
  /* 4286 */ ((uint32_t)0x043fd169 | ((uint32_t)(18) << 27)) /* 0.265580571 */,
  /* 4287 */ ((uint32_t)0x0440280c | ((uint32_t)(18) << 27)) /* 0.265663194 */,

  /* 4288 */ ((uint32_t)0x04407eb1 | ((uint32_t)(18) << 27)) /* 0.265745823 */,
  /* 4289 */ ((uint32_t)0x0440d557 | ((uint32_t)(18) << 27)) /* 0.265828459 */,
  /* 4290 */ ((uint32_t)0x04412bff | ((uint32_t)(18) << 27)) /* 0.265911101 */,
  /* 4291 */ ((uint32_t)0x044182a9 | ((uint32_t)(18) << 27)) /* 0.265993749 */,
  /* 4292 */ ((uint32_t)0x0441d955 | ((uint32_t)(18) << 27)) /* 0.266076404 */,
  /* 4293 */ ((uint32_t)0x04423002 | ((uint32_t)(18) << 27)) /* 0.266159065 */,
  /* 4294 */ ((uint32_t)0x044286b1 | ((uint32_t)(18) << 27)) /* 0.266241733 */,
  /* 4295 */ ((uint32_t)0x0442dd61 | ((uint32_t)(18) << 27)) /* 0.266324407 */,
  /* 4296 */ ((uint32_t)0x04433414 | ((uint32_t)(18) << 27)) /* 0.266407088 */,
  /* 4297 */ ((uint32_t)0x04438ac8 | ((uint32_t)(18) << 27)) /* 0.266489775 */,
  /* 4298 */ ((uint32_t)0x0443e17e | ((uint32_t)(18) << 27)) /* 0.266572468 */,
  /* 4299 */ ((uint32_t)0x04443835 | ((uint32_t)(18) << 27)) /* 0.266655168 */,
  /* 4300 */ ((uint32_t)0x04448eef | ((uint32_t)(18) << 27)) /* 0.266737874 */,
  /* 4301 */ ((uint32_t)0x0444e5aa | ((uint32_t)(18) << 27)) /* 0.266820587 */,
  /* 4302 */ ((uint32_t)0x04453c66 | ((uint32_t)(18) << 27)) /* 0.266903306 */,
  /* 4303 */ ((uint32_t)0x04459325 | ((uint32_t)(18) << 27)) /* 0.266986031 */,

  /* 4304 */ ((uint32_t)0x0445e9e5 | ((uint32_t)(18) << 27)) /* 0.267068763 */,
  /* 4305 */ ((uint32_t)0x044640a7 | ((uint32_t)(18) << 27)) /* 0.267151501 */,
  /* 4306 */ ((uint32_t)0x0446976a | ((uint32_t)(18) << 27)) /* 0.267234246 */,
  /* 4307 */ ((uint32_t)0x0446ee30 | ((uint32_t)(18) << 27)) /* 0.267316997 */,
  /* 4308 */ ((uint32_t)0x044744f7 | ((uint32_t)(18) << 27)) /* 0.267399755 */,
  /* 4309 */ ((uint32_t)0x04479bc0 | ((uint32_t)(18) << 27)) /* 0.267482518 */,
  /* 4310 */ ((uint32_t)0x0447f28a | ((uint32_t)(18) << 27)) /* 0.267565289 */,
  /* 4311 */ ((uint32_t)0x04484956 | ((uint32_t)(18) << 27)) /* 0.267648065 */,
  /* 4312 */ ((uint32_t)0x0448a024 | ((uint32_t)(18) << 27)) /* 0.267730848 */,
  /* 4313 */ ((uint32_t)0x0448f6f4 | ((uint32_t)(18) << 27)) /* 0.267813638 */,
  /* 4314 */ ((uint32_t)0x04494dc5 | ((uint32_t)(18) << 27)) /* 0.267896434 */,
  /* 4315 */ ((uint32_t)0x0449a498 | ((uint32_t)(18) << 27)) /* 0.267979236 */,
  /* 4316 */ ((uint32_t)0x0449fb6d | ((uint32_t)(18) << 27)) /* 0.268062045 */,
  /* 4317 */ ((uint32_t)0x044a5243 | ((uint32_t)(18) << 27)) /* 0.268144860 */,
  /* 4318 */ ((uint32_t)0x044aa91c | ((uint32_t)(18) << 27)) /* 0.268227681 */,
  /* 4319 */ ((uint32_t)0x044afff6 | ((uint32_t)(18) << 27)) /* 0.268310509 */,

  /* 4320 */ ((uint32_t)0x044b56d1 | ((uint32_t)(18) << 27)) /* 0.268393343 */,
  /* 4321 */ ((uint32_t)0x044badaf | ((uint32_t)(18) << 27)) /* 0.268476184 */,
  /* 4322 */ ((uint32_t)0x044c048e | ((uint32_t)(18) << 27)) /* 0.268559031 */,
  /* 4323 */ ((uint32_t)0x044c5b6f | ((uint32_t)(18) << 27)) /* 0.268641885 */,
  /* 4324 */ ((uint32_t)0x044cb251 | ((uint32_t)(18) << 27)) /* 0.268724744 */,
  /* 4325 */ ((uint32_t)0x044d0935 | ((uint32_t)(18) << 27)) /* 0.268807611 */,
  /* 4326 */ ((uint32_t)0x044d601b | ((uint32_t)(18) << 27)) /* 0.268890483 */,
  /* 4327 */ ((uint32_t)0x044db703 | ((uint32_t)(18) << 27)) /* 0.268973362 */,
  /* 4328 */ ((uint32_t)0x044e0dec | ((uint32_t)(18) << 27)) /* 0.269056248 */,
  /* 4329 */ ((uint32_t)0x044e64d7 | ((uint32_t)(18) << 27)) /* 0.269139139 */,
  /* 4330 */ ((uint32_t)0x044ebbc4 | ((uint32_t)(18) << 27)) /* 0.269222037 */,
  /* 4331 */ ((uint32_t)0x044f12b3 | ((uint32_t)(18) << 27)) /* 0.269304942 */,
  /* 4332 */ ((uint32_t)0x044f69a3 | ((uint32_t)(18) << 27)) /* 0.269387853 */,
  /* 4333 */ ((uint32_t)0x044fc095 | ((uint32_t)(18) << 27)) /* 0.269470770 */,
  /* 4334 */ ((uint32_t)0x04501788 | ((uint32_t)(18) << 27)) /* 0.269553694 */,
  /* 4335 */ ((uint32_t)0x04506e7e | ((uint32_t)(18) << 27)) /* 0.269636624 */,

  /* 4336 */ ((uint32_t)0x0450c575 | ((uint32_t)(18) << 27)) /* 0.269719560 */,
  /* 4337 */ ((uint32_t)0x04511c6e | ((uint32_t)(18) << 27)) /* 0.269802503 */,
  /* 4338 */ ((uint32_t)0x04517368 | ((uint32_t)(18) << 27)) /* 0.269885452 */,
  /* 4339 */ ((uint32_t)0x0451ca64 | ((uint32_t)(18) << 27)) /* 0.269968408 */,
  /* 4340 */ ((uint32_t)0x04522162 | ((uint32_t)(18) << 27)) /* 0.270051370 */,
  /* 4341 */ ((uint32_t)0x04527862 | ((uint32_t)(18) << 27)) /* 0.270134338 */,
  /* 4342 */ ((uint32_t)0x0452cf63 | ((uint32_t)(18) << 27)) /* 0.270217312 */,
  /* 4343 */ ((uint32_t)0x04532666 | ((uint32_t)(18) << 27)) /* 0.270300293 */,
  /* 4344 */ ((uint32_t)0x04537d6b | ((uint32_t)(18) << 27)) /* 0.270383281 */,
  /* 4345 */ ((uint32_t)0x0453d472 | ((uint32_t)(18) << 27)) /* 0.270466275 */,
  /* 4346 */ ((uint32_t)0x04542b7a | ((uint32_t)(18) << 27)) /* 0.270549275 */,
  /* 4347 */ ((uint32_t)0x04548284 | ((uint32_t)(18) << 27)) /* 0.270632281 */,
  /* 4348 */ ((uint32_t)0x0454d98f | ((uint32_t)(18) << 27)) /* 0.270715294 */,
  /* 4349 */ ((uint32_t)0x0455309c | ((uint32_t)(18) << 27)) /* 0.270798313 */,
  /* 4350 */ ((uint32_t)0x045587ab | ((uint32_t)(18) << 27)) /* 0.270881339 */,
  /* 4351 */ ((uint32_t)0x0455debc | ((uint32_t)(18) << 27)) /* 0.270964371 */,

  /* 4352 */ ((uint32_t)0x045635cf | ((uint32_t)(18) << 27)) /* 0.271047409 */,
  /* 4353 */ ((uint32_t)0x04568ce3 | ((uint32_t)(18) << 27)) /* 0.271130454 */,
  /* 4354 */ ((uint32_t)0x0456e3f9 | ((uint32_t)(18) << 27)) /* 0.271213505 */,
  /* 4355 */ ((uint32_t)0x04573b10 | ((uint32_t)(18) << 27)) /* 0.271296562 */,
  /* 4356 */ ((uint32_t)0x04579229 | ((uint32_t)(18) << 27)) /* 0.271379626 */,
  /* 4357 */ ((uint32_t)0x0457e944 | ((uint32_t)(18) << 27)) /* 0.271462696 */,
  /* 4358 */ ((uint32_t)0x04584061 | ((uint32_t)(18) << 27)) /* 0.271545772 */,
  /* 4359 */ ((uint32_t)0x0458977f | ((uint32_t)(18) << 27)) /* 0.271628855 */,
  /* 4360 */ ((uint32_t)0x0458ee9f | ((uint32_t)(18) << 27)) /* 0.271711944 */,
  /* 4361 */ ((uint32_t)0x045945c1 | ((uint32_t)(18) << 27)) /* 0.271795040 */,
  /* 4362 */ ((uint32_t)0x04599ce5 | ((uint32_t)(18) << 27)) /* 0.271878142 */,
  /* 4363 */ ((uint32_t)0x0459f40a | ((uint32_t)(18) << 27)) /* 0.271961250 */,
  /* 4364 */ ((uint32_t)0x045a4b31 | ((uint32_t)(18) << 27)) /* 0.272044365 */,
  /* 4365 */ ((uint32_t)0x045aa259 | ((uint32_t)(18) << 27)) /* 0.272127486 */,
  /* 4366 */ ((uint32_t)0x045af984 | ((uint32_t)(18) << 27)) /* 0.272210613 */,
  /* 4367 */ ((uint32_t)0x045b50b0 | ((uint32_t)(18) << 27)) /* 0.272293746 */,

  /* 4368 */ ((uint32_t)0x045ba7dd | ((uint32_t)(18) << 27)) /* 0.272376886 */,
  /* 4369 */ ((uint32_t)0x045bff0d | ((uint32_t)(18) << 27)) /* 0.272460033 */,
  /* 4370 */ ((uint32_t)0x045c563e | ((uint32_t)(18) << 27)) /* 0.272543185 */,
  /* 4371 */ ((uint32_t)0x045cad71 | ((uint32_t)(18) << 27)) /* 0.272626344 */,
  /* 4372 */ ((uint32_t)0x045d04a5 | ((uint32_t)(18) << 27)) /* 0.272709510 */,
  /* 4373 */ ((uint32_t)0x045d5bdc | ((uint32_t)(18) << 27)) /* 0.272792681 */,
  /* 4374 */ ((uint32_t)0x045db313 | ((uint32_t)(18) << 27)) /* 0.272875859 */,
  /* 4375 */ ((uint32_t)0x045e0a4d | ((uint32_t)(18) << 27)) /* 0.272959044 */,
  /* 4376 */ ((uint32_t)0x045e6188 | ((uint32_t)(18) << 27)) /* 0.273042234 */,
  /* 4377 */ ((uint32_t)0x045eb8c5 | ((uint32_t)(18) << 27)) /* 0.273125431 */,
  /* 4378 */ ((uint32_t)0x045f1004 | ((uint32_t)(18) << 27)) /* 0.273208635 */,
  /* 4379 */ ((uint32_t)0x045f6745 | ((uint32_t)(18) << 27)) /* 0.273291844 */,
  /* 4380 */ ((uint32_t)0x045fbe87 | ((uint32_t)(18) << 27)) /* 0.273375060 */,
  /* 4381 */ ((uint32_t)0x046015cb | ((uint32_t)(18) << 27)) /* 0.273458283 */,
  /* 4382 */ ((uint32_t)0x04606d10 | ((uint32_t)(18) << 27)) /* 0.273541511 */,
  /* 4383 */ ((uint32_t)0x0460c457 | ((uint32_t)(18) << 27)) /* 0.273624747 */,

  /* 4384 */ ((uint32_t)0x04611ba0 | ((uint32_t)(18) << 27)) /* 0.273707988 */,
  /* 4385 */ ((uint32_t)0x046172eb | ((uint32_t)(18) << 27)) /* 0.273791236 */,
  /* 4386 */ ((uint32_t)0x0461ca37 | ((uint32_t)(18) << 27)) /* 0.273874490 */,
  /* 4387 */ ((uint32_t)0x04622185 | ((uint32_t)(18) << 27)) /* 0.273957750 */,
  /* 4388 */ ((uint32_t)0x046278d5 | ((uint32_t)(18) << 27)) /* 0.274041017 */,
  /* 4389 */ ((uint32_t)0x0462d026 | ((uint32_t)(18) << 27)) /* 0.274124290 */,
  /* 4390 */ ((uint32_t)0x0463277a | ((uint32_t)(18) << 27)) /* 0.274207569 */,
  /* 4391 */ ((uint32_t)0x04637ece | ((uint32_t)(18) << 27)) /* 0.274290855 */,
  /* 4392 */ ((uint32_t)0x0463d625 | ((uint32_t)(18) << 27)) /* 0.274374147 */,
  /* 4393 */ ((uint32_t)0x04642d7d | ((uint32_t)(18) << 27)) /* 0.274457445 */,
  /* 4394 */ ((uint32_t)0x046484d7 | ((uint32_t)(18) << 27)) /* 0.274540749 */,
  /* 4395 */ ((uint32_t)0x0464dc33 | ((uint32_t)(18) << 27)) /* 0.274624060 */,
  /* 4396 */ ((uint32_t)0x04653390 | ((uint32_t)(18) << 27)) /* 0.274707378 */,
  /* 4397 */ ((uint32_t)0x04658aef | ((uint32_t)(18) << 27)) /* 0.274790701 */,
  /* 4398 */ ((uint32_t)0x0465e250 | ((uint32_t)(18) << 27)) /* 0.274874031 */,
  /* 4399 */ ((uint32_t)0x046639b2 | ((uint32_t)(18) << 27)) /* 0.274957367 */,

  /* 4400 */ ((uint32_t)0x04669116 | ((uint32_t)(18) << 27)) /* 0.275040710 */,
  /* 4401 */ ((uint32_t)0x0466e87c | ((uint32_t)(18) << 27)) /* 0.275124059 */,
  /* 4402 */ ((uint32_t)0x04673fe3 | ((uint32_t)(18) << 27)) /* 0.275207414 */,
  /* 4403 */ ((uint32_t)0x0467974d | ((uint32_t)(18) << 27)) /* 0.275290775 */,
  /* 4404 */ ((uint32_t)0x0467eeb7 | ((uint32_t)(18) << 27)) /* 0.275374143 */,
  /* 4405 */ ((uint32_t)0x04684624 | ((uint32_t)(18) << 27)) /* 0.275457517 */,
  /* 4406 */ ((uint32_t)0x04689d92 | ((uint32_t)(18) << 27)) /* 0.275540897 */,
  /* 4407 */ ((uint32_t)0x0468f502 | ((uint32_t)(18) << 27)) /* 0.275624284 */,
  /* 4408 */ ((uint32_t)0x04694c74 | ((uint32_t)(18) << 27)) /* 0.275707677 */,
  /* 4409 */ ((uint32_t)0x0469a3e7 | ((uint32_t)(18) << 27)) /* 0.275791076 */,
  /* 4410 */ ((uint32_t)0x0469fb5c | ((uint32_t)(18) << 27)) /* 0.275874482 */,
  /* 4411 */ ((uint32_t)0x046a52d3 | ((uint32_t)(18) << 27)) /* 0.275957894 */,
  /* 4412 */ ((uint32_t)0x046aaa4b | ((uint32_t)(18) << 27)) /* 0.276041312 */,
  /* 4413 */ ((uint32_t)0x046b01c5 | ((uint32_t)(18) << 27)) /* 0.276124737 */,
  /* 4414 */ ((uint32_t)0x046b5941 | ((uint32_t)(18) << 27)) /* 0.276208167 */,
  /* 4415 */ ((uint32_t)0x046bb0bf | ((uint32_t)(18) << 27)) /* 0.276291605 */,

  /* 4416 */ ((uint32_t)0x046c083e | ((uint32_t)(18) << 27)) /* 0.276375048 */,
  /* 4417 */ ((uint32_t)0x046c5fbf | ((uint32_t)(18) << 27)) /* 0.276458498 */,
  /* 4418 */ ((uint32_t)0x046cb741 | ((uint32_t)(18) << 27)) /* 0.276541954 */,
  /* 4419 */ ((uint32_t)0x046d0ec5 | ((uint32_t)(18) << 27)) /* 0.276625416 */,
  /* 4420 */ ((uint32_t)0x046d664b | ((uint32_t)(18) << 27)) /* 0.276708885 */,
  /* 4421 */ ((uint32_t)0x046dbdd3 | ((uint32_t)(18) << 27)) /* 0.276792360 */,
  /* 4422 */ ((uint32_t)0x046e155c | ((uint32_t)(18) << 27)) /* 0.276875841 */,
  /* 4423 */ ((uint32_t)0x046e6ce7 | ((uint32_t)(18) << 27)) /* 0.276959328 */,
  /* 4424 */ ((uint32_t)0x046ec474 | ((uint32_t)(18) << 27)) /* 0.277042822 */,
  /* 4425 */ ((uint32_t)0x046f1c02 | ((uint32_t)(18) << 27)) /* 0.277126322 */,
  /* 4426 */ ((uint32_t)0x046f7392 | ((uint32_t)(18) << 27)) /* 0.277209829 */,
  /* 4427 */ ((uint32_t)0x046fcb24 | ((uint32_t)(18) << 27)) /* 0.277293341 */,
  /* 4428 */ ((uint32_t)0x047022b8 | ((uint32_t)(18) << 27)) /* 0.277376860 */,
  /* 4429 */ ((uint32_t)0x04707a4d | ((uint32_t)(18) << 27)) /* 0.277460385 */,
  /* 4430 */ ((uint32_t)0x0470d1e4 | ((uint32_t)(18) << 27)) /* 0.277543917 */,
  /* 4431 */ ((uint32_t)0x0471297c | ((uint32_t)(18) << 27)) /* 0.277627455 */,

  /* 4432 */ ((uint32_t)0x04718116 | ((uint32_t)(18) << 27)) /* 0.277710999 */,
  /* 4433 */ ((uint32_t)0x0471d8b2 | ((uint32_t)(18) << 27)) /* 0.277794549 */,
  /* 4434 */ ((uint32_t)0x04723050 | ((uint32_t)(18) << 27)) /* 0.277878106 */,
  /* 4435 */ ((uint32_t)0x047287ef | ((uint32_t)(18) << 27)) /* 0.277961669 */,
  /* 4436 */ ((uint32_t)0x0472df90 | ((uint32_t)(18) << 27)) /* 0.278045238 */,
  /* 4437 */ ((uint32_t)0x04733733 | ((uint32_t)(18) << 27)) /* 0.278128813 */,
  /* 4438 */ ((uint32_t)0x04738ed7 | ((uint32_t)(18) << 27)) /* 0.278212395 */,
  /* 4439 */ ((uint32_t)0x0473e67d | ((uint32_t)(18) << 27)) /* 0.278295983 */,
  /* 4440 */ ((uint32_t)0x04743e25 | ((uint32_t)(18) << 27)) /* 0.278379578 */,
  /* 4441 */ ((uint32_t)0x047495ce | ((uint32_t)(18) << 27)) /* 0.278463178 */,
  /* 4442 */ ((uint32_t)0x0474ed79 | ((uint32_t)(18) << 27)) /* 0.278546785 */,
  /* 4443 */ ((uint32_t)0x04754526 | ((uint32_t)(18) << 27)) /* 0.278630398 */,
  /* 4444 */ ((uint32_t)0x04759cd4 | ((uint32_t)(18) << 27)) /* 0.278714018 */,
  /* 4445 */ ((uint32_t)0x0475f484 | ((uint32_t)(18) << 27)) /* 0.278797643 */,
  /* 4446 */ ((uint32_t)0x04764c36 | ((uint32_t)(18) << 27)) /* 0.278881275 */,
  /* 4447 */ ((uint32_t)0x0476a3ea | ((uint32_t)(18) << 27)) /* 0.278964914 */,

  /* 4448 */ ((uint32_t)0x0476fb9f | ((uint32_t)(18) << 27)) /* 0.279048558 */,
  /* 4449 */ ((uint32_t)0x04775356 | ((uint32_t)(18) << 27)) /* 0.279132209 */,
  /* 4450 */ ((uint32_t)0x0477ab0e | ((uint32_t)(18) << 27)) /* 0.279215866 */,
  /* 4451 */ ((uint32_t)0x047802c8 | ((uint32_t)(18) << 27)) /* 0.279299529 */,
  /* 4452 */ ((uint32_t)0x04785a84 | ((uint32_t)(18) << 27)) /* 0.279383199 */,
  /* 4453 */ ((uint32_t)0x0478b242 | ((uint32_t)(18) << 27)) /* 0.279466875 */,
  /* 4454 */ ((uint32_t)0x04790a01 | ((uint32_t)(18) << 27)) /* 0.279550557 */,
  /* 4455 */ ((uint32_t)0x047961c2 | ((uint32_t)(18) << 27)) /* 0.279634245 */,
  /* 4456 */ ((uint32_t)0x0479b984 | ((uint32_t)(18) << 27)) /* 0.279717940 */,
  /* 4457 */ ((uint32_t)0x047a1149 | ((uint32_t)(18) << 27)) /* 0.279801641 */,
  /* 4458 */ ((uint32_t)0x047a690f | ((uint32_t)(18) << 27)) /* 0.279885348 */,
  /* 4459 */ ((uint32_t)0x047ac0d6 | ((uint32_t)(18) << 27)) /* 0.279969061 */,
  /* 4460 */ ((uint32_t)0x047b18a0 | ((uint32_t)(18) << 27)) /* 0.280052781 */,
  /* 4461 */ ((uint32_t)0x047b706b | ((uint32_t)(18) << 27)) /* 0.280136507 */,
  /* 4462 */ ((uint32_t)0x047bc837 | ((uint32_t)(18) << 27)) /* 0.280220239 */,
  /* 4463 */ ((uint32_t)0x047c2006 | ((uint32_t)(18) << 27)) /* 0.280303978 */,

  /* 4464 */ ((uint32_t)0x047c77d6 | ((uint32_t)(18) << 27)) /* 0.280387722 */,
  /* 4465 */ ((uint32_t)0x047ccfa8 | ((uint32_t)(18) << 27)) /* 0.280471473 */,
  /* 4466 */ ((uint32_t)0x047d277b | ((uint32_t)(18) << 27)) /* 0.280555230 */,
  /* 4467 */ ((uint32_t)0x047d7f50 | ((uint32_t)(18) << 27)) /* 0.280638994 */,
  /* 4468 */ ((uint32_t)0x047dd727 | ((uint32_t)(18) << 27)) /* 0.280722764 */,
  /* 4469 */ ((uint32_t)0x047e2eff | ((uint32_t)(18) << 27)) /* 0.280806540 */,
  /* 4470 */ ((uint32_t)0x047e86d9 | ((uint32_t)(18) << 27)) /* 0.280890322 */,
  /* 4471 */ ((uint32_t)0x047edeb5 | ((uint32_t)(18) << 27)) /* 0.280974110 */,
  /* 4472 */ ((uint32_t)0x047f3693 | ((uint32_t)(18) << 27)) /* 0.281057905 */,
  /* 4473 */ ((uint32_t)0x047f8e72 | ((uint32_t)(18) << 27)) /* 0.281141706 */,
  /* 4474 */ ((uint32_t)0x047fe653 | ((uint32_t)(18) << 27)) /* 0.281225513 */,
  /* 4475 */ ((uint32_t)0x04803e35 | ((uint32_t)(18) << 27)) /* 0.281309326 */,
  /* 4476 */ ((uint32_t)0x04809619 | ((uint32_t)(18) << 27)) /* 0.281393146 */,
  /* 4477 */ ((uint32_t)0x0480edff | ((uint32_t)(18) << 27)) /* 0.281476972 */,
  /* 4478 */ ((uint32_t)0x048145e7 | ((uint32_t)(18) << 27)) /* 0.281560804 */,
  /* 4479 */ ((uint32_t)0x04819dd0 | ((uint32_t)(18) << 27)) /* 0.281644643 */,

  /* 4480 */ ((uint32_t)0x0481f5bb | ((uint32_t)(18) << 27)) /* 0.281728487 */,
  /* 4481 */ ((uint32_t)0x04824da7 | ((uint32_t)(18) << 27)) /* 0.281812338 */,
  /* 4482 */ ((uint32_t)0x0482a595 | ((uint32_t)(18) << 27)) /* 0.281896195 */,
  /* 4483 */ ((uint32_t)0x0482fd85 | ((uint32_t)(18) << 27)) /* 0.281980059 */,
  /* 4484 */ ((uint32_t)0x04835577 | ((uint32_t)(18) << 27)) /* 0.282063928 */,
  /* 4485 */ ((uint32_t)0x0483ad6a | ((uint32_t)(18) << 27)) /* 0.282147804 */,
  /* 4486 */ ((uint32_t)0x0484055f | ((uint32_t)(18) << 27)) /* 0.282231686 */,
  /* 4487 */ ((uint32_t)0x04845d56 | ((uint32_t)(18) << 27)) /* 0.282315574 */,
  /* 4488 */ ((uint32_t)0x0484b54e | ((uint32_t)(18) << 27)) /* 0.282399469 */,
  /* 4489 */ ((uint32_t)0x04850d48 | ((uint32_t)(18) << 27)) /* 0.282483370 */,
  /* 4490 */ ((uint32_t)0x04856544 | ((uint32_t)(18) << 27)) /* 0.282567277 */,
  /* 4491 */ ((uint32_t)0x0485bd41 | ((uint32_t)(18) << 27)) /* 0.282651190 */,
  /* 4492 */ ((uint32_t)0x04861540 | ((uint32_t)(18) << 27)) /* 0.282735109 */,
  /* 4493 */ ((uint32_t)0x04866d40 | ((uint32_t)(18) << 27)) /* 0.282819035 */,
  /* 4494 */ ((uint32_t)0x0486c543 | ((uint32_t)(18) << 27)) /* 0.282902967 */,
  /* 4495 */ ((uint32_t)0x04871d47 | ((uint32_t)(18) << 27)) /* 0.282986905 */,

  /* 4496 */ ((uint32_t)0x0487754c | ((uint32_t)(18) << 27)) /* 0.283070849 */,
  /* 4497 */ ((uint32_t)0x0487cd54 | ((uint32_t)(18) << 27)) /* 0.283154800 */,
  /* 4498 */ ((uint32_t)0x0488255d | ((uint32_t)(18) << 27)) /* 0.283238757 */,
  /* 4499 */ ((uint32_t)0x04887d67 | ((uint32_t)(18) << 27)) /* 0.283322720 */,
  /* 4500 */ ((uint32_t)0x0488d574 | ((uint32_t)(18) << 27)) /* 0.283406689 */,
  /* 4501 */ ((uint32_t)0x04892d82 | ((uint32_t)(18) << 27)) /* 0.283490665 */,
  /* 4502 */ ((uint32_t)0x04898591 | ((uint32_t)(18) << 27)) /* 0.283574646 */,
  /* 4503 */ ((uint32_t)0x0489dda3 | ((uint32_t)(18) << 27)) /* 0.283658634 */,
  /* 4504 */ ((uint32_t)0x048a35b6 | ((uint32_t)(18) << 27)) /* 0.283742628 */,
  /* 4505 */ ((uint32_t)0x048a8dca | ((uint32_t)(18) << 27)) /* 0.283826629 */,
  /* 4506 */ ((uint32_t)0x048ae5e1 | ((uint32_t)(18) << 27)) /* 0.283910635 */,
  /* 4507 */ ((uint32_t)0x048b3df9 | ((uint32_t)(18) << 27)) /* 0.283994648 */,
  /* 4508 */ ((uint32_t)0x048b9612 | ((uint32_t)(18) << 27)) /* 0.284078667 */,
  /* 4509 */ ((uint32_t)0x048bee2e | ((uint32_t)(18) << 27)) /* 0.284162692 */,
  /* 4510 */ ((uint32_t)0x048c464b | ((uint32_t)(18) << 27)) /* 0.284246723 */,
  /* 4511 */ ((uint32_t)0x048c9e69 | ((uint32_t)(18) << 27)) /* 0.284330761 */,

  /* 4512 */ ((uint32_t)0x048cf68a | ((uint32_t)(18) << 27)) /* 0.284414805 */,
  /* 4513 */ ((uint32_t)0x048d4eac | ((uint32_t)(18) << 27)) /* 0.284498855 */,
  /* 4514 */ ((uint32_t)0x048da6cf | ((uint32_t)(18) << 27)) /* 0.284582911 */,
  /* 4515 */ ((uint32_t)0x048dfef5 | ((uint32_t)(18) << 27)) /* 0.284666974 */,
  /* 4516 */ ((uint32_t)0x048e571c | ((uint32_t)(18) << 27)) /* 0.284751042 */,
  /* 4517 */ ((uint32_t)0x048eaf44 | ((uint32_t)(18) << 27)) /* 0.284835117 */,
  /* 4518 */ ((uint32_t)0x048f076f | ((uint32_t)(18) << 27)) /* 0.284919198 */,
  /* 4519 */ ((uint32_t)0x048f5f9b | ((uint32_t)(18) << 27)) /* 0.285003285 */,
  /* 4520 */ ((uint32_t)0x048fb7c8 | ((uint32_t)(18) << 27)) /* 0.285087379 */,
  /* 4521 */ ((uint32_t)0x04900ff8 | ((uint32_t)(18) << 27)) /* 0.285171479 */,
  /* 4522 */ ((uint32_t)0x04906829 | ((uint32_t)(18) << 27)) /* 0.285255584 */,
  /* 4523 */ ((uint32_t)0x0490c05b | ((uint32_t)(18) << 27)) /* 0.285339697 */,
  /* 4524 */ ((uint32_t)0x04911890 | ((uint32_t)(18) << 27)) /* 0.285423815 */,
  /* 4525 */ ((uint32_t)0x049170c6 | ((uint32_t)(18) << 27)) /* 0.285507939 */,
  /* 4526 */ ((uint32_t)0x0491c8fd | ((uint32_t)(18) << 27)) /* 0.285592070 */,
  /* 4527 */ ((uint32_t)0x04922137 | ((uint32_t)(18) << 27)) /* 0.285676207 */,

  /* 4528 */ ((uint32_t)0x04927972 | ((uint32_t)(18) << 27)) /* 0.285760350 */,
  /* 4529 */ ((uint32_t)0x0492d1ae | ((uint32_t)(18) << 27)) /* 0.285844499 */,
  /* 4530 */ ((uint32_t)0x049329ed | ((uint32_t)(18) << 27)) /* 0.285928655 */,
  /* 4531 */ ((uint32_t)0x0493822c | ((uint32_t)(18) << 27)) /* 0.286012816 */,
  /* 4532 */ ((uint32_t)0x0493da6e | ((uint32_t)(18) << 27)) /* 0.286096984 */,
  /* 4533 */ ((uint32_t)0x049432b1 | ((uint32_t)(18) << 27)) /* 0.286181158 */,
  /* 4534 */ ((uint32_t)0x04948af6 | ((uint32_t)(18) << 27)) /* 0.286265338 */,
  /* 4535 */ ((uint32_t)0x0494e33d | ((uint32_t)(18) << 27)) /* 0.286349525 */,
  /* 4536 */ ((uint32_t)0x04953b85 | ((uint32_t)(18) << 27)) /* 0.286433717 */,
  /* 4537 */ ((uint32_t)0x049593cf | ((uint32_t)(18) << 27)) /* 0.286517916 */,
  /* 4538 */ ((uint32_t)0x0495ec1b | ((uint32_t)(18) << 27)) /* 0.286602121 */,
  /* 4539 */ ((uint32_t)0x04964468 | ((uint32_t)(18) << 27)) /* 0.286686332 */,
  /* 4540 */ ((uint32_t)0x04969cb7 | ((uint32_t)(18) << 27)) /* 0.286770550 */,
  /* 4541 */ ((uint32_t)0x0496f508 | ((uint32_t)(18) << 27)) /* 0.286854773 */,
  /* 4542 */ ((uint32_t)0x04974d5a | ((uint32_t)(18) << 27)) /* 0.286939003 */,
  /* 4543 */ ((uint32_t)0x0497a5ae | ((uint32_t)(18) << 27)) /* 0.287023239 */,

  /* 4544 */ ((uint32_t)0x0497fe03 | ((uint32_t)(18) << 27)) /* 0.287107481 */,
  /* 4545 */ ((uint32_t)0x0498565a | ((uint32_t)(18) << 27)) /* 0.287191729 */,
  /* 4546 */ ((uint32_t)0x0498aeb3 | ((uint32_t)(18) << 27)) /* 0.287275983 */,
  /* 4547 */ ((uint32_t)0x0499070e | ((uint32_t)(18) << 27)) /* 0.287360244 */,
  /* 4548 */ ((uint32_t)0x04995f6a | ((uint32_t)(18) << 27)) /* 0.287444511 */,
  /* 4549 */ ((uint32_t)0x0499b7c8 | ((uint32_t)(18) << 27)) /* 0.287528784 */,
  /* 4550 */ ((uint32_t)0x049a1027 | ((uint32_t)(18) << 27)) /* 0.287613063 */,
  /* 4551 */ ((uint32_t)0x049a6889 | ((uint32_t)(18) << 27)) /* 0.287697348 */,
  /* 4552 */ ((uint32_t)0x049ac0eb | ((uint32_t)(18) << 27)) /* 0.287781640 */,
  /* 4553 */ ((uint32_t)0x049b1950 | ((uint32_t)(18) << 27)) /* 0.287865937 */,
  /* 4554 */ ((uint32_t)0x049b71b6 | ((uint32_t)(18) << 27)) /* 0.287950241 */,
  /* 4555 */ ((uint32_t)0x049bca1e | ((uint32_t)(18) << 27)) /* 0.288034551 */,
  /* 4556 */ ((uint32_t)0x049c2287 | ((uint32_t)(18) << 27)) /* 0.288118867 */,
  /* 4557 */ ((uint32_t)0x049c7af2 | ((uint32_t)(18) << 27)) /* 0.288203190 */,
  /* 4558 */ ((uint32_t)0x049cd35f | ((uint32_t)(18) << 27)) /* 0.288287518 */,
  /* 4559 */ ((uint32_t)0x049d2bce | ((uint32_t)(18) << 27)) /* 0.288371853 */,

  /* 4560 */ ((uint32_t)0x049d843e | ((uint32_t)(18) << 27)) /* 0.288456194 */,
  /* 4561 */ ((uint32_t)0x049ddcaf | ((uint32_t)(18) << 27)) /* 0.288540541 */,
  /* 4562 */ ((uint32_t)0x049e3523 | ((uint32_t)(18) << 27)) /* 0.288624894 */,
  /* 4563 */ ((uint32_t)0x049e8d98 | ((uint32_t)(18) << 27)) /* 0.288709253 */,
  /* 4564 */ ((uint32_t)0x049ee60e | ((uint32_t)(18) << 27)) /* 0.288793619 */,
  /* 4565 */ ((uint32_t)0x049f3e87 | ((uint32_t)(18) << 27)) /* 0.288877990 */,
  /* 4566 */ ((uint32_t)0x049f9701 | ((uint32_t)(18) << 27)) /* 0.288962368 */,
  /* 4567 */ ((uint32_t)0x049fef7c | ((uint32_t)(18) << 27)) /* 0.289046752 */,
  /* 4568 */ ((uint32_t)0x04a047fa | ((uint32_t)(18) << 27)) /* 0.289131142 */,
  /* 4569 */ ((uint32_t)0x04a0a079 | ((uint32_t)(18) << 27)) /* 0.289215538 */,
  /* 4570 */ ((uint32_t)0x04a0f8f9 | ((uint32_t)(18) << 27)) /* 0.289299941 */,
  /* 4571 */ ((uint32_t)0x04a1517c | ((uint32_t)(18) << 27)) /* 0.289384349 */,
  /* 4572 */ ((uint32_t)0x04a1a9ff | ((uint32_t)(18) << 27)) /* 0.289468764 */,
  /* 4573 */ ((uint32_t)0x04a20285 | ((uint32_t)(18) << 27)) /* 0.289553185 */,
  /* 4574 */ ((uint32_t)0x04a25b0c | ((uint32_t)(18) << 27)) /* 0.289637612 */,
  /* 4575 */ ((uint32_t)0x04a2b395 | ((uint32_t)(18) << 27)) /* 0.289722045 */,

  /* 4576 */ ((uint32_t)0x04a30c20 | ((uint32_t)(18) << 27)) /* 0.289806485 */,
  /* 4577 */ ((uint32_t)0x04a364ac | ((uint32_t)(18) << 27)) /* 0.289890930 */,
  /* 4578 */ ((uint32_t)0x04a3bd3a | ((uint32_t)(18) << 27)) /* 0.289975382 */,
  /* 4579 */ ((uint32_t)0x04a415c9 | ((uint32_t)(18) << 27)) /* 0.290059840 */,
  /* 4580 */ ((uint32_t)0x04a46e5a | ((uint32_t)(18) << 27)) /* 0.290144304 */,
  /* 4581 */ ((uint32_t)0x04a4c6ed | ((uint32_t)(18) << 27)) /* 0.290228774 */,
  /* 4582 */ ((uint32_t)0x04a51f81 | ((uint32_t)(18) << 27)) /* 0.290313250 */,
  /* 4583 */ ((uint32_t)0x04a57818 | ((uint32_t)(18) << 27)) /* 0.290397733 */,
  /* 4584 */ ((uint32_t)0x04a5d0af | ((uint32_t)(18) << 27)) /* 0.290482221 */,
  /* 4585 */ ((uint32_t)0x04a62949 | ((uint32_t)(18) << 27)) /* 0.290566716 */,
  /* 4586 */ ((uint32_t)0x04a681e4 | ((uint32_t)(18) << 27)) /* 0.290651217 */,
  /* 4587 */ ((uint32_t)0x04a6da80 | ((uint32_t)(18) << 27)) /* 0.290735724 */,
  /* 4588 */ ((uint32_t)0x04a7331f | ((uint32_t)(18) << 27)) /* 0.290820237 */,
  /* 4589 */ ((uint32_t)0x04a78bbf | ((uint32_t)(18) << 27)) /* 0.290904756 */,
  /* 4590 */ ((uint32_t)0x04a7e460 | ((uint32_t)(18) << 27)) /* 0.290989281 */,
  /* 4591 */ ((uint32_t)0x04a83d03 | ((uint32_t)(18) << 27)) /* 0.291073813 */,

  /* 4592 */ ((uint32_t)0x04a895a8 | ((uint32_t)(18) << 27)) /* 0.291158351 */,
  /* 4593 */ ((uint32_t)0x04a8ee4f | ((uint32_t)(18) << 27)) /* 0.291242894 */,
  /* 4594 */ ((uint32_t)0x04a946f7 | ((uint32_t)(18) << 27)) /* 0.291327444 */,
  /* 4595 */ ((uint32_t)0x04a99fa1 | ((uint32_t)(18) << 27)) /* 0.291412001 */,
  /* 4596 */ ((uint32_t)0x04a9f84c | ((uint32_t)(18) << 27)) /* 0.291496563 */,
  /* 4597 */ ((uint32_t)0x04aa50fa | ((uint32_t)(18) << 27)) /* 0.291581131 */,
  /* 4598 */ ((uint32_t)0x04aaa9a8 | ((uint32_t)(18) << 27)) /* 0.291665706 */,
  /* 4599 */ ((uint32_t)0x04ab0259 | ((uint32_t)(18) << 27)) /* 0.291750286 */,
  /* 4600 */ ((uint32_t)0x04ab5b0b | ((uint32_t)(18) << 27)) /* 0.291834873 */,
  /* 4601 */ ((uint32_t)0x04abb3bf | ((uint32_t)(18) << 27)) /* 0.291919466 */,
  /* 4602 */ ((uint32_t)0x04ac0c74 | ((uint32_t)(18) << 27)) /* 0.292004065 */,
  /* 4603 */ ((uint32_t)0x04ac652b | ((uint32_t)(18) << 27)) /* 0.292088670 */,
  /* 4604 */ ((uint32_t)0x04acbde4 | ((uint32_t)(18) << 27)) /* 0.292173281 */,
  /* 4605 */ ((uint32_t)0x04ad169e | ((uint32_t)(18) << 27)) /* 0.292257899 */,
  /* 4606 */ ((uint32_t)0x04ad6f5a | ((uint32_t)(18) << 27)) /* 0.292342522 */,
  /* 4607 */ ((uint32_t)0x04adc818 | ((uint32_t)(18) << 27)) /* 0.292427152 */,

  /* 4608 */ ((uint32_t)0x04ae20d7 | ((uint32_t)(18) << 27)) /* 0.292511788 */,
  /* 4609 */ ((uint32_t)0x04ae7998 | ((uint32_t)(18) << 27)) /* 0.292596430 */,
  /* 4610 */ ((uint32_t)0x04aed25a | ((uint32_t)(18) << 27)) /* 0.292681078 */,
  /* 4611 */ ((uint32_t)0x04af2b1e | ((uint32_t)(18) << 27)) /* 0.292765732 */,
  /* 4612 */ ((uint32_t)0x04af83e4 | ((uint32_t)(18) << 27)) /* 0.292850392 */,
  /* 4613 */ ((uint32_t)0x04afdcac | ((uint32_t)(18) << 27)) /* 0.292935058 */,
  /* 4614 */ ((uint32_t)0x04b03575 | ((uint32_t)(18) << 27)) /* 0.293019731 */,
  /* 4615 */ ((uint32_t)0x04b08e40 | ((uint32_t)(18) << 27)) /* 0.293104409 */,
  /* 4616 */ ((uint32_t)0x04b0e70c | ((uint32_t)(18) << 27)) /* 0.293189094 */,
  /* 4617 */ ((uint32_t)0x04b13fda | ((uint32_t)(18) << 27)) /* 0.293273785 */,
  /* 4618 */ ((uint32_t)0x04b198aa | ((uint32_t)(18) << 27)) /* 0.293358482 */,
  /* 4619 */ ((uint32_t)0x04b1f17b | ((uint32_t)(18) << 27)) /* 0.293443185 */,
  /* 4620 */ ((uint32_t)0x04b24a4e | ((uint32_t)(18) << 27)) /* 0.293527894 */,
  /* 4621 */ ((uint32_t)0x04b2a322 | ((uint32_t)(18) << 27)) /* 0.293612609 */,
  /* 4622 */ ((uint32_t)0x04b2fbf9 | ((uint32_t)(18) << 27)) /* 0.293697331 */,
  /* 4623 */ ((uint32_t)0x04b354d1 | ((uint32_t)(18) << 27)) /* 0.293782058 */,

  /* 4624 */ ((uint32_t)0x04b3adaa | ((uint32_t)(18) << 27)) /* 0.293866792 */,
  /* 4625 */ ((uint32_t)0x04b40685 | ((uint32_t)(18) << 27)) /* 0.293951532 */,
  /* 4626 */ ((uint32_t)0x04b45f62 | ((uint32_t)(18) << 27)) /* 0.294036278 */,
  /* 4627 */ ((uint32_t)0x04b4b840 | ((uint32_t)(18) << 27)) /* 0.294121029 */,
  /* 4628 */ ((uint32_t)0x04b51120 | ((uint32_t)(18) << 27)) /* 0.294205788 */,
  /* 4629 */ ((uint32_t)0x04b56a02 | ((uint32_t)(18) << 27)) /* 0.294290552 */,
  /* 4630 */ ((uint32_t)0x04b5c2e6 | ((uint32_t)(18) << 27)) /* 0.294375322 */,
  /* 4631 */ ((uint32_t)0x04b61bcb | ((uint32_t)(18) << 27)) /* 0.294460098 */,
  /* 4632 */ ((uint32_t)0x04b674b1 | ((uint32_t)(18) << 27)) /* 0.294544881 */,
  /* 4633 */ ((uint32_t)0x04b6cd99 | ((uint32_t)(18) << 27)) /* 0.294629669 */,
  /* 4634 */ ((uint32_t)0x04b72683 | ((uint32_t)(18) << 27)) /* 0.294714464 */,
  /* 4635 */ ((uint32_t)0x04b77f6f | ((uint32_t)(18) << 27)) /* 0.294799265 */,
  /* 4636 */ ((uint32_t)0x04b7d85c | ((uint32_t)(18) << 27)) /* 0.294884072 */,
  /* 4637 */ ((uint32_t)0x04b8314b | ((uint32_t)(18) << 27)) /* 0.294968885 */,
  /* 4638 */ ((uint32_t)0x04b88a3b | ((uint32_t)(18) << 27)) /* 0.295053704 */,
  /* 4639 */ ((uint32_t)0x04b8e32d | ((uint32_t)(18) << 27)) /* 0.295138529 */,

  /* 4640 */ ((uint32_t)0x04b93c21 | ((uint32_t)(18) << 27)) /* 0.295223360 */,
  /* 4641 */ ((uint32_t)0x04b99516 | ((uint32_t)(18) << 27)) /* 0.295308197 */,
  /* 4642 */ ((uint32_t)0x04b9ee0d | ((uint32_t)(18) << 27)) /* 0.295393041 */,
  /* 4643 */ ((uint32_t)0x04ba4706 | ((uint32_t)(18) << 27)) /* 0.295477890 */,
  /* 4644 */ ((uint32_t)0x04baa000 | ((uint32_t)(18) << 27)) /* 0.295562746 */,
  /* 4645 */ ((uint32_t)0x04baf8fc | ((uint32_t)(18) << 27)) /* 0.295647608 */,
  /* 4646 */ ((uint32_t)0x04bb51fa | ((uint32_t)(18) << 27)) /* 0.295732476 */,
  /* 4647 */ ((uint32_t)0x04bbaaf9 | ((uint32_t)(18) << 27)) /* 0.295817349 */,
  /* 4648 */ ((uint32_t)0x04bc03fa | ((uint32_t)(18) << 27)) /* 0.295902229 */,
  /* 4649 */ ((uint32_t)0x04bc5cfc | ((uint32_t)(18) << 27)) /* 0.295987115 */,
  /* 4650 */ ((uint32_t)0x04bcb600 | ((uint32_t)(18) << 27)) /* 0.296072008 */,
  /* 4651 */ ((uint32_t)0x04bd0f06 | ((uint32_t)(18) << 27)) /* 0.296156906 */,
  /* 4652 */ ((uint32_t)0x04bd680d | ((uint32_t)(18) << 27)) /* 0.296241810 */,
  /* 4653 */ ((uint32_t)0x04bdc116 | ((uint32_t)(18) << 27)) /* 0.296326721 */,
  /* 4654 */ ((uint32_t)0x04be1a21 | ((uint32_t)(18) << 27)) /* 0.296411637 */,
  /* 4655 */ ((uint32_t)0x04be732d | ((uint32_t)(18) << 27)) /* 0.296496560 */,

  /* 4656 */ ((uint32_t)0x04becc3b | ((uint32_t)(18) << 27)) /* 0.296581488 */,
  /* 4657 */ ((uint32_t)0x04bf254a | ((uint32_t)(18) << 27)) /* 0.296666423 */,
  /* 4658 */ ((uint32_t)0x04bf7e5b | ((uint32_t)(18) << 27)) /* 0.296751364 */,
  /* 4659 */ ((uint32_t)0x04bfd76e | ((uint32_t)(18) << 27)) /* 0.296836311 */,
  /* 4660 */ ((uint32_t)0x04c03083 | ((uint32_t)(18) << 27)) /* 0.296921264 */,
  /* 4661 */ ((uint32_t)0x04c08999 | ((uint32_t)(18) << 27)) /* 0.297006223 */,
  /* 4662 */ ((uint32_t)0x04c0e2b0 | ((uint32_t)(18) << 27)) /* 0.297091188 */,
  /* 4663 */ ((uint32_t)0x04c13bca | ((uint32_t)(18) << 27)) /* 0.297176159 */,
  /* 4664 */ ((uint32_t)0x04c194e4 | ((uint32_t)(18) << 27)) /* 0.297261136 */,
  /* 4665 */ ((uint32_t)0x04c1ee01 | ((uint32_t)(18) << 27)) /* 0.297346120 */,
  /* 4666 */ ((uint32_t)0x04c2471f | ((uint32_t)(18) << 27)) /* 0.297431109 */,
  /* 4667 */ ((uint32_t)0x04c2a03f | ((uint32_t)(18) << 27)) /* 0.297516105 */,
  /* 4668 */ ((uint32_t)0x04c2f960 | ((uint32_t)(18) << 27)) /* 0.297601106 */,
  /* 4669 */ ((uint32_t)0x04c35283 | ((uint32_t)(18) << 27)) /* 0.297686114 */,
  /* 4670 */ ((uint32_t)0x04c3aba8 | ((uint32_t)(18) << 27)) /* 0.297771128 */,
  /* 4671 */ ((uint32_t)0x04c404ce | ((uint32_t)(18) << 27)) /* 0.297856147 */,

  /* 4672 */ ((uint32_t)0x04c45df6 | ((uint32_t)(18) << 27)) /* 0.297941173 */,
  /* 4673 */ ((uint32_t)0x04c4b720 | ((uint32_t)(18) << 27)) /* 0.298026205 */,
  /* 4674 */ ((uint32_t)0x04c5104b | ((uint32_t)(18) << 27)) /* 0.298111243 */,
  /* 4675 */ ((uint32_t)0x04c56978 | ((uint32_t)(18) << 27)) /* 0.298196287 */,
  /* 4676 */ ((uint32_t)0x04c5c2a7 | ((uint32_t)(18) << 27)) /* 0.298281337 */,
  /* 4677 */ ((uint32_t)0x04c61bd7 | ((uint32_t)(18) << 27)) /* 0.298366393 */,
  /* 4678 */ ((uint32_t)0x04c67508 | ((uint32_t)(18) << 27)) /* 0.298451456 */,
  /* 4679 */ ((uint32_t)0x04c6ce3c | ((uint32_t)(18) << 27)) /* 0.298536524 */,
  /* 4680 */ ((uint32_t)0x04c72771 | ((uint32_t)(18) << 27)) /* 0.298621598 */,
  /* 4681 */ ((uint32_t)0x04c780a7 | ((uint32_t)(18) << 27)) /* 0.298706679 */,
  /* 4682 */ ((uint32_t)0x04c7d9df | ((uint32_t)(18) << 27)) /* 0.298791765 */,
  /* 4683 */ ((uint32_t)0x04c83319 | ((uint32_t)(18) << 27)) /* 0.298876858 */,
  /* 4684 */ ((uint32_t)0x04c88c55 | ((uint32_t)(18) << 27)) /* 0.298961956 */,
  /* 4685 */ ((uint32_t)0x04c8e592 | ((uint32_t)(18) << 27)) /* 0.299047061 */,
  /* 4686 */ ((uint32_t)0x04c93ed1 | ((uint32_t)(18) << 27)) /* 0.299132172 */,
  /* 4687 */ ((uint32_t)0x04c99811 | ((uint32_t)(18) << 27)) /* 0.299217288 */,

  /* 4688 */ ((uint32_t)0x04c9f153 | ((uint32_t)(18) << 27)) /* 0.299302411 */,
  /* 4689 */ ((uint32_t)0x04ca4a97 | ((uint32_t)(18) << 27)) /* 0.299387540 */,
  /* 4690 */ ((uint32_t)0x04caa3dc | ((uint32_t)(18) << 27)) /* 0.299472675 */,
  /* 4691 */ ((uint32_t)0x04cafd23 | ((uint32_t)(18) << 27)) /* 0.299557816 */,
  /* 4692 */ ((uint32_t)0x04cb566b | ((uint32_t)(18) << 27)) /* 0.299642963 */,
  /* 4693 */ ((uint32_t)0x04cbafb5 | ((uint32_t)(18) << 27)) /* 0.299728116 */,
  /* 4694 */ ((uint32_t)0x04cc0901 | ((uint32_t)(18) << 27)) /* 0.299813275 */,
  /* 4695 */ ((uint32_t)0x04cc624e | ((uint32_t)(18) << 27)) /* 0.299898440 */,
  /* 4696 */ ((uint32_t)0x04ccbb9d | ((uint32_t)(18) << 27)) /* 0.299983611 */,
  /* 4697 */ ((uint32_t)0x04cd14ee | ((uint32_t)(18) << 27)) /* 0.300068789 */,
  /* 4698 */ ((uint32_t)0x04cd6e40 | ((uint32_t)(18) << 27)) /* 0.300153972 */,
  /* 4699 */ ((uint32_t)0x04cdc794 | ((uint32_t)(18) << 27)) /* 0.300239161 */,
  /* 4700 */ ((uint32_t)0x04ce20e9 | ((uint32_t)(18) << 27)) /* 0.300324357 */,
  /* 4701 */ ((uint32_t)0x04ce7a40 | ((uint32_t)(18) << 27)) /* 0.300409558 */,
  /* 4702 */ ((uint32_t)0x04ced399 | ((uint32_t)(18) << 27)) /* 0.300494765 */,
  /* 4703 */ ((uint32_t)0x04cf2cf3 | ((uint32_t)(18) << 27)) /* 0.300579979 */,

  /* 4704 */ ((uint32_t)0x04cf864f | ((uint32_t)(18) << 27)) /* 0.300665198 */,
  /* 4705 */ ((uint32_t)0x04cfdfad | ((uint32_t)(18) << 27)) /* 0.300750424 */,
  /* 4706 */ ((uint32_t)0x04d0390c | ((uint32_t)(18) << 27)) /* 0.300835656 */,
  /* 4707 */ ((uint32_t)0x04d0926d | ((uint32_t)(18) << 27)) /* 0.300920893 */,
  /* 4708 */ ((uint32_t)0x04d0ebcf | ((uint32_t)(18) << 27)) /* 0.301006137 */,
  /* 4709 */ ((uint32_t)0x04d14533 | ((uint32_t)(18) << 27)) /* 0.301091387 */,
  /* 4710 */ ((uint32_t)0x04d19e99 | ((uint32_t)(18) << 27)) /* 0.301176643 */,
  /* 4711 */ ((uint32_t)0x04d1f800 | ((uint32_t)(18) << 27)) /* 0.301261904 */,
  /* 4712 */ ((uint32_t)0x04d25169 | ((uint32_t)(18) << 27)) /* 0.301347172 */,
  /* 4713 */ ((uint32_t)0x04d2aad4 | ((uint32_t)(18) << 27)) /* 0.301432446 */,
  /* 4714 */ ((uint32_t)0x04d30440 | ((uint32_t)(18) << 27)) /* 0.301517726 */,
  /* 4715 */ ((uint32_t)0x04d35dae | ((uint32_t)(18) << 27)) /* 0.301603012 */,
  /* 4716 */ ((uint32_t)0x04d3b71d | ((uint32_t)(18) << 27)) /* 0.301688304 */,
  /* 4717 */ ((uint32_t)0x04d4108e | ((uint32_t)(18) << 27)) /* 0.301773602 */,
  /* 4718 */ ((uint32_t)0x04d46a01 | ((uint32_t)(18) << 27)) /* 0.301858906 */,
  /* 4719 */ ((uint32_t)0x04d4c375 | ((uint32_t)(18) << 27)) /* 0.301944216 */,

  /* 4720 */ ((uint32_t)0x04d51ceb | ((uint32_t)(18) << 27)) /* 0.302029532 */,
  /* 4721 */ ((uint32_t)0x04d57662 | ((uint32_t)(18) << 27)) /* 0.302114854 */,
  /* 4722 */ ((uint32_t)0x04d5cfdb | ((uint32_t)(18) << 27)) /* 0.302200182 */,
  /* 4723 */ ((uint32_t)0x04d62956 | ((uint32_t)(18) << 27)) /* 0.302285516 */,
  /* 4724 */ ((uint32_t)0x04d682d2 | ((uint32_t)(18) << 27)) /* 0.302370856 */,
  /* 4725 */ ((uint32_t)0x04d6dc50 | ((uint32_t)(18) << 27)) /* 0.302456203 */,
  /* 4726 */ ((uint32_t)0x04d735d0 | ((uint32_t)(18) << 27)) /* 0.302541555 */,
  /* 4727 */ ((uint32_t)0x04d78f51 | ((uint32_t)(18) << 27)) /* 0.302626913 */,
  /* 4728 */ ((uint32_t)0x04d7e8d4 | ((uint32_t)(18) << 27)) /* 0.302712277 */,
  /* 4729 */ ((uint32_t)0x04d84258 | ((uint32_t)(18) << 27)) /* 0.302797648 */,
  /* 4730 */ ((uint32_t)0x04d89bde | ((uint32_t)(18) << 27)) /* 0.302883024 */,
  /* 4731 */ ((uint32_t)0x04d8f566 | ((uint32_t)(18) << 27)) /* 0.302968406 */,
  /* 4732 */ ((uint32_t)0x04d94eef | ((uint32_t)(18) << 27)) /* 0.303053794 */,
  /* 4733 */ ((uint32_t)0x04d9a87a | ((uint32_t)(18) << 27)) /* 0.303139189 */,
  /* 4734 */ ((uint32_t)0x04da0207 | ((uint32_t)(18) << 27)) /* 0.303224589 */,
  /* 4735 */ ((uint32_t)0x04da5b95 | ((uint32_t)(18) << 27)) /* 0.303309995 */,

  /* 4736 */ ((uint32_t)0x04dab524 | ((uint32_t)(18) << 27)) /* 0.303395408 */,
  /* 4737 */ ((uint32_t)0x04db0eb6 | ((uint32_t)(18) << 27)) /* 0.303480826 */,
  /* 4738 */ ((uint32_t)0x04db6849 | ((uint32_t)(18) << 27)) /* 0.303566251 */,
  /* 4739 */ ((uint32_t)0x04dbc1dd | ((uint32_t)(18) << 27)) /* 0.303651681 */,
  /* 4740 */ ((uint32_t)0x04dc1b73 | ((uint32_t)(18) << 27)) /* 0.303737117 */,
  /* 4741 */ ((uint32_t)0x04dc750b | ((uint32_t)(18) << 27)) /* 0.303822560 */,
  /* 4742 */ ((uint32_t)0x04dccea5 | ((uint32_t)(18) << 27)) /* 0.303908008 */,
  /* 4743 */ ((uint32_t)0x04dd2840 | ((uint32_t)(18) << 27)) /* 0.303993463 */,
  /* 4744 */ ((uint32_t)0x04dd81dc | ((uint32_t)(18) << 27)) /* 0.304078923 */,
  /* 4745 */ ((uint32_t)0x04dddb7a | ((uint32_t)(18) << 27)) /* 0.304164390 */,
  /* 4746 */ ((uint32_t)0x04de351a | ((uint32_t)(18) << 27)) /* 0.304249862 */,
  /* 4747 */ ((uint32_t)0x04de8ebc | ((uint32_t)(18) << 27)) /* 0.304335340 */,
  /* 4748 */ ((uint32_t)0x04dee85f | ((uint32_t)(18) << 27)) /* 0.304420825 */,
  /* 4749 */ ((uint32_t)0x04df4203 | ((uint32_t)(18) << 27)) /* 0.304506315 */,
  /* 4750 */ ((uint32_t)0x04df9baa | ((uint32_t)(18) << 27)) /* 0.304591812 */,
  /* 4751 */ ((uint32_t)0x04dff552 | ((uint32_t)(18) << 27)) /* 0.304677314 */,

  /* 4752 */ ((uint32_t)0x04e04efb | ((uint32_t)(18) << 27)) /* 0.304762823 */,
  /* 4753 */ ((uint32_t)0x04e0a8a6 | ((uint32_t)(18) << 27)) /* 0.304848337 */,
  /* 4754 */ ((uint32_t)0x04e10253 | ((uint32_t)(18) << 27)) /* 0.304933858 */,
  /* 4755 */ ((uint32_t)0x04e15c01 | ((uint32_t)(18) << 27)) /* 0.305019384 */,
  /* 4756 */ ((uint32_t)0x04e1b5b1 | ((uint32_t)(18) << 27)) /* 0.305104917 */,
  /* 4757 */ ((uint32_t)0x04e20f63 | ((uint32_t)(18) << 27)) /* 0.305190455 */,
  /* 4758 */ ((uint32_t)0x04e26916 | ((uint32_t)(18) << 27)) /* 0.305275999 */,
  /* 4759 */ ((uint32_t)0x04e2c2cb | ((uint32_t)(18) << 27)) /* 0.305361550 */,
  /* 4760 */ ((uint32_t)0x04e31c81 | ((uint32_t)(18) << 27)) /* 0.305447106 */,
  /* 4761 */ ((uint32_t)0x04e37639 | ((uint32_t)(18) << 27)) /* 0.305532669 */,
  /* 4762 */ ((uint32_t)0x04e3cff3 | ((uint32_t)(18) << 27)) /* 0.305618237 */,
  /* 4763 */ ((uint32_t)0x04e429ae | ((uint32_t)(18) << 27)) /* 0.305703811 */,
  /* 4764 */ ((uint32_t)0x04e4836b | ((uint32_t)(18) << 27)) /* 0.305789392 */,
  /* 4765 */ ((uint32_t)0x04e4dd29 | ((uint32_t)(18) << 27)) /* 0.305874978 */,
  /* 4766 */ ((uint32_t)0x04e536e9 | ((uint32_t)(18) << 27)) /* 0.305960571 */,
  /* 4767 */ ((uint32_t)0x04e590ab | ((uint32_t)(18) << 27)) /* 0.306046169 */,

  /* 4768 */ ((uint32_t)0x04e5ea6e | ((uint32_t)(18) << 27)) /* 0.306131773 */,
  /* 4769 */ ((uint32_t)0x04e64433 | ((uint32_t)(18) << 27)) /* 0.306217383 */,
  /* 4770 */ ((uint32_t)0x04e69df9 | ((uint32_t)(18) << 27)) /* 0.306303000 */,
  /* 4771 */ ((uint32_t)0x04e6f7c1 | ((uint32_t)(18) << 27)) /* 0.306388622 */,
  /* 4772 */ ((uint32_t)0x04e7518b | ((uint32_t)(18) << 27)) /* 0.306474250 */,
  /* 4773 */ ((uint32_t)0x04e7ab56 | ((uint32_t)(18) << 27)) /* 0.306559885 */,
  /* 4774 */ ((uint32_t)0x04e80523 | ((uint32_t)(18) << 27)) /* 0.306645525 */,
  /* 4775 */ ((uint32_t)0x04e85ef2 | ((uint32_t)(18) << 27)) /* 0.306731171 */,
  /* 4776 */ ((uint32_t)0x04e8b8c2 | ((uint32_t)(18) << 27)) /* 0.306816823 */,
  /* 4777 */ ((uint32_t)0x04e91293 | ((uint32_t)(18) << 27)) /* 0.306902481 */,
  /* 4778 */ ((uint32_t)0x04e96c67 | ((uint32_t)(18) << 27)) /* 0.306988145 */,
  /* 4779 */ ((uint32_t)0x04e9c63b | ((uint32_t)(18) << 27)) /* 0.307073816 */,
  /* 4780 */ ((uint32_t)0x04ea2012 | ((uint32_t)(18) << 27)) /* 0.307159492 */,
  /* 4781 */ ((uint32_t)0x04ea79ea | ((uint32_t)(18) << 27)) /* 0.307245174 */,
  /* 4782 */ ((uint32_t)0x04ead3c4 | ((uint32_t)(18) << 27)) /* 0.307330862 */,
  /* 4783 */ ((uint32_t)0x04eb2d9f | ((uint32_t)(18) << 27)) /* 0.307416556 */,

  /* 4784 */ ((uint32_t)0x04eb877c | ((uint32_t)(18) << 27)) /* 0.307502256 */,
  /* 4785 */ ((uint32_t)0x04ebe15b | ((uint32_t)(18) << 27)) /* 0.307587962 */,
  /* 4786 */ ((uint32_t)0x04ec3b3b | ((uint32_t)(18) << 27)) /* 0.307673674 */,
  /* 4787 */ ((uint32_t)0x04ec951c | ((uint32_t)(18) << 27)) /* 0.307759392 */,
  /* 4788 */ ((uint32_t)0x04ecef00 | ((uint32_t)(18) << 27)) /* 0.307845115 */,
  /* 4789 */ ((uint32_t)0x04ed48e5 | ((uint32_t)(18) << 27)) /* 0.307930845 */,
  /* 4790 */ ((uint32_t)0x04eda2cb | ((uint32_t)(18) << 27)) /* 0.308016581 */,
  /* 4791 */ ((uint32_t)0x04edfcb3 | ((uint32_t)(18) << 27)) /* 0.308102323 */,
  /* 4792 */ ((uint32_t)0x04ee569d | ((uint32_t)(18) << 27)) /* 0.308188071 */,
  /* 4793 */ ((uint32_t)0x04eeb088 | ((uint32_t)(18) << 27)) /* 0.308273824 */,
  /* 4794 */ ((uint32_t)0x04ef0a75 | ((uint32_t)(18) << 27)) /* 0.308359584 */,
  /* 4795 */ ((uint32_t)0x04ef6464 | ((uint32_t)(18) << 27)) /* 0.308445350 */,
  /* 4796 */ ((uint32_t)0x04efbe54 | ((uint32_t)(18) << 27)) /* 0.308531121 */,
  /* 4797 */ ((uint32_t)0x04f01846 | ((uint32_t)(18) << 27)) /* 0.308616899 */,
  /* 4798 */ ((uint32_t)0x04f07239 | ((uint32_t)(18) << 27)) /* 0.308702682 */,
  /* 4799 */ ((uint32_t)0x04f0cc2e | ((uint32_t)(18) << 27)) /* 0.308788472 */,

  /* 4800 */ ((uint32_t)0x04f12624 | ((uint32_t)(18) << 27)) /* 0.308874267 */,
  /* 4801 */ ((uint32_t)0x04f1801d | ((uint32_t)(18) << 27)) /* 0.308960068 */,
  /* 4802 */ ((uint32_t)0x04f1da16 | ((uint32_t)(18) << 27)) /* 0.309045876 */,
  /* 4803 */ ((uint32_t)0x04f23412 | ((uint32_t)(18) << 27)) /* 0.309131689 */,
  /* 4804 */ ((uint32_t)0x04f28e0f | ((uint32_t)(18) << 27)) /* 0.309217508 */,
  /* 4805 */ ((uint32_t)0x04f2e80d | ((uint32_t)(18) << 27)) /* 0.309303334 */,
  /* 4806 */ ((uint32_t)0x04f3420d | ((uint32_t)(18) << 27)) /* 0.309389165 */,
  /* 4807 */ ((uint32_t)0x04f39c0f | ((uint32_t)(18) << 27)) /* 0.309475002 */,
  /* 4808 */ ((uint32_t)0x04f3f612 | ((uint32_t)(18) << 27)) /* 0.309560845 */,
  /* 4809 */ ((uint32_t)0x04f45017 | ((uint32_t)(18) << 27)) /* 0.309646694 */,
  /* 4810 */ ((uint32_t)0x04f4aa1e | ((uint32_t)(18) << 27)) /* 0.309732549 */,
  /* 4811 */ ((uint32_t)0x04f50426 | ((uint32_t)(18) << 27)) /* 0.309818410 */,
  /* 4812 */ ((uint32_t)0x04f55e30 | ((uint32_t)(18) << 27)) /* 0.309904277 */,
  /* 4813 */ ((uint32_t)0x04f5b83b | ((uint32_t)(18) << 27)) /* 0.309990150 */,
  /* 4814 */ ((uint32_t)0x04f61248 | ((uint32_t)(18) << 27)) /* 0.310076028 */,
  /* 4815 */ ((uint32_t)0x04f66c56 | ((uint32_t)(18) << 27)) /* 0.310161913 */,

  /* 4816 */ ((uint32_t)0x04f6c666 | ((uint32_t)(18) << 27)) /* 0.310247804 */,
  /* 4817 */ ((uint32_t)0x04f72078 | ((uint32_t)(18) << 27)) /* 0.310333700 */,
  /* 4818 */ ((uint32_t)0x04f77a8b | ((uint32_t)(18) << 27)) /* 0.310419603 */,
  /* 4819 */ ((uint32_t)0x04f7d4a0 | ((uint32_t)(18) << 27)) /* 0.310505511 */,
  /* 4820 */ ((uint32_t)0x04f82eb7 | ((uint32_t)(18) << 27)) /* 0.310591426 */,
  /* 4821 */ ((uint32_t)0x04f888cf | ((uint32_t)(18) << 27)) /* 0.310677346 */,
  /* 4822 */ ((uint32_t)0x04f8e2e9 | ((uint32_t)(18) << 27)) /* 0.310763272 */,
  /* 4823 */ ((uint32_t)0x04f93d04 | ((uint32_t)(18) << 27)) /* 0.310849205 */,
  /* 4824 */ ((uint32_t)0x04f99721 | ((uint32_t)(18) << 27)) /* 0.310935143 */,
  /* 4825 */ ((uint32_t)0x04f9f13f | ((uint32_t)(18) << 27)) /* 0.311021087 */,
  /* 4826 */ ((uint32_t)0x04fa4b5f | ((uint32_t)(18) << 27)) /* 0.311107037 */,
  /* 4827 */ ((uint32_t)0x04faa581 | ((uint32_t)(18) << 27)) /* 0.311192993 */,
  /* 4828 */ ((uint32_t)0x04faffa4 | ((uint32_t)(18) << 27)) /* 0.311278955 */,
  /* 4829 */ ((uint32_t)0x04fb59c9 | ((uint32_t)(18) << 27)) /* 0.311364923 */,
  /* 4830 */ ((uint32_t)0x04fbb3ef | ((uint32_t)(18) << 27)) /* 0.311450897 */,
  /* 4831 */ ((uint32_t)0x04fc0e17 | ((uint32_t)(18) << 27)) /* 0.311536877 */,

  /* 4832 */ ((uint32_t)0x04fc6841 | ((uint32_t)(18) << 27)) /* 0.311622862 */,
  /* 4833 */ ((uint32_t)0x04fcc26c | ((uint32_t)(18) << 27)) /* 0.311708854 */,
  /* 4834 */ ((uint32_t)0x04fd1c99 | ((uint32_t)(18) << 27)) /* 0.311794851 */,
  /* 4835 */ ((uint32_t)0x04fd76c7 | ((uint32_t)(18) << 27)) /* 0.311880855 */,
  /* 4836 */ ((uint32_t)0x04fdd0f7 | ((uint32_t)(18) << 27)) /* 0.311966864 */,
  /* 4837 */ ((uint32_t)0x04fe2b29 | ((uint32_t)(18) << 27)) /* 0.312052880 */,
  /* 4838 */ ((uint32_t)0x04fe855c | ((uint32_t)(18) << 27)) /* 0.312138901 */,
  /* 4839 */ ((uint32_t)0x04fedf91 | ((uint32_t)(18) << 27)) /* 0.312224928 */,
  /* 4840 */ ((uint32_t)0x04ff39c7 | ((uint32_t)(18) << 27)) /* 0.312310961 */,
  /* 4841 */ ((uint32_t)0x04ff93ff | ((uint32_t)(18) << 27)) /* 0.312397000 */,
  /* 4842 */ ((uint32_t)0x04ffee38 | ((uint32_t)(18) << 27)) /* 0.312483045 */,
  /* 4843 */ ((uint32_t)0x05004874 | ((uint32_t)(18) << 27)) /* 0.312569096 */,
  /* 4844 */ ((uint32_t)0x0500a2b0 | ((uint32_t)(18) << 27)) /* 0.312655153 */,
  /* 4845 */ ((uint32_t)0x0500fcef | ((uint32_t)(18) << 27)) /* 0.312741216 */,
  /* 4846 */ ((uint32_t)0x0501572e | ((uint32_t)(18) << 27)) /* 0.312827284 */,
  /* 4847 */ ((uint32_t)0x0501b170 | ((uint32_t)(18) << 27)) /* 0.312913359 */,

  /* 4848 */ ((uint32_t)0x05020bb3 | ((uint32_t)(18) << 27)) /* 0.312999439 */,
  /* 4849 */ ((uint32_t)0x050265f8 | ((uint32_t)(18) << 27)) /* 0.313085526 */,
  /* 4850 */ ((uint32_t)0x0502c03e | ((uint32_t)(18) << 27)) /* 0.313171618 */,
  /* 4851 */ ((uint32_t)0x05031a86 | ((uint32_t)(18) << 27)) /* 0.313257716 */,
  /* 4852 */ ((uint32_t)0x050374cf | ((uint32_t)(18) << 27)) /* 0.313343820 */,
  /* 4853 */ ((uint32_t)0x0503cf1a | ((uint32_t)(18) << 27)) /* 0.313429931 */,
  /* 4854 */ ((uint32_t)0x05042967 | ((uint32_t)(18) << 27)) /* 0.313516047 */,
  /* 4855 */ ((uint32_t)0x050483b5 | ((uint32_t)(18) << 27)) /* 0.313602168 */,
  /* 4856 */ ((uint32_t)0x0504de05 | ((uint32_t)(18) << 27)) /* 0.313688296 */,
  /* 4857 */ ((uint32_t)0x05053856 | ((uint32_t)(18) << 27)) /* 0.313774430 */,
  /* 4858 */ ((uint32_t)0x050592a9 | ((uint32_t)(18) << 27)) /* 0.313860570 */,
  /* 4859 */ ((uint32_t)0x0505ecfd | ((uint32_t)(18) << 27)) /* 0.313946715 */,
  /* 4860 */ ((uint32_t)0x05064754 | ((uint32_t)(18) << 27)) /* 0.314032867 */,
  /* 4861 */ ((uint32_t)0x0506a1ab | ((uint32_t)(18) << 27)) /* 0.314119024 */,
  /* 4862 */ ((uint32_t)0x0506fc04 | ((uint32_t)(18) << 27)) /* 0.314205187 */,
  /* 4863 */ ((uint32_t)0x0507565f | ((uint32_t)(18) << 27)) /* 0.314291357 */,

  /* 4864 */ ((uint32_t)0x0507b0bc | ((uint32_t)(18) << 27)) /* 0.314377532 */,
  /* 4865 */ ((uint32_t)0x05080b1a | ((uint32_t)(18) << 27)) /* 0.314463713 */,
  /* 4866 */ ((uint32_t)0x05086579 | ((uint32_t)(18) << 27)) /* 0.314549900 */,
  /* 4867 */ ((uint32_t)0x0508bfdb | ((uint32_t)(18) << 27)) /* 0.314636092 */,
  /* 4868 */ ((uint32_t)0x05091a3d | ((uint32_t)(18) << 27)) /* 0.314722291 */,
  /* 4869 */ ((uint32_t)0x050974a2 | ((uint32_t)(18) << 27)) /* 0.314808496 */,
  /* 4870 */ ((uint32_t)0x0509cf08 | ((uint32_t)(18) << 27)) /* 0.314894706 */,
  /* 4871 */ ((uint32_t)0x050a296f | ((uint32_t)(18) << 27)) /* 0.314980923 */,
  /* 4872 */ ((uint32_t)0x050a83d8 | ((uint32_t)(18) << 27)) /* 0.315067145 */,
  /* 4873 */ ((uint32_t)0x050ade43 | ((uint32_t)(18) << 27)) /* 0.315153373 */,
  /* 4874 */ ((uint32_t)0x050b38af | ((uint32_t)(18) << 27)) /* 0.315239607 */,
  /* 4875 */ ((uint32_t)0x050b931d | ((uint32_t)(18) << 27)) /* 0.315325847 */,
  /* 4876 */ ((uint32_t)0x050bed8d | ((uint32_t)(18) << 27)) /* 0.315412093 */,
  /* 4877 */ ((uint32_t)0x050c47fe | ((uint32_t)(18) << 27)) /* 0.315498345 */,
  /* 4878 */ ((uint32_t)0x050ca271 | ((uint32_t)(18) << 27)) /* 0.315584603 */,
  /* 4879 */ ((uint32_t)0x050cfce5 | ((uint32_t)(18) << 27)) /* 0.315670866 */,

  /* 4880 */ ((uint32_t)0x050d575b | ((uint32_t)(18) << 27)) /* 0.315757136 */,
  /* 4881 */ ((uint32_t)0x050db1d2 | ((uint32_t)(18) << 27)) /* 0.315843411 */,
  /* 4882 */ ((uint32_t)0x050e0c4b | ((uint32_t)(18) << 27)) /* 0.315929693 */,
  /* 4883 */ ((uint32_t)0x050e66c5 | ((uint32_t)(18) << 27)) /* 0.316015980 */,
  /* 4884 */ ((uint32_t)0x050ec141 | ((uint32_t)(18) << 27)) /* 0.316102273 */,
  /* 4885 */ ((uint32_t)0x050f1bbf | ((uint32_t)(18) << 27)) /* 0.316188572 */,
  /* 4886 */ ((uint32_t)0x050f763e | ((uint32_t)(18) << 27)) /* 0.316274877 */,
  /* 4887 */ ((uint32_t)0x050fd0bf | ((uint32_t)(18) << 27)) /* 0.316361187 */,
  /* 4888 */ ((uint32_t)0x05102b42 | ((uint32_t)(18) << 27)) /* 0.316447504 */,
  /* 4889 */ ((uint32_t)0x051085c6 | ((uint32_t)(18) << 27)) /* 0.316533826 */,
  /* 4890 */ ((uint32_t)0x0510e04b | ((uint32_t)(18) << 27)) /* 0.316620155 */,
  /* 4891 */ ((uint32_t)0x05113ad3 | ((uint32_t)(18) << 27)) /* 0.316706489 */,
  /* 4892 */ ((uint32_t)0x0511955b | ((uint32_t)(18) << 27)) /* 0.316792829 */,
  /* 4893 */ ((uint32_t)0x0511efe6 | ((uint32_t)(18) << 27)) /* 0.316879175 */,
  /* 4894 */ ((uint32_t)0x05124a72 | ((uint32_t)(18) << 27)) /* 0.316965527 */,
  /* 4895 */ ((uint32_t)0x0512a4ff | ((uint32_t)(18) << 27)) /* 0.317051885 */,

  /* 4896 */ ((uint32_t)0x0512ff8e | ((uint32_t)(18) << 27)) /* 0.317138249 */,
  /* 4897 */ ((uint32_t)0x05135a1f | ((uint32_t)(18) << 27)) /* 0.317224618 */,
  /* 4898 */ ((uint32_t)0x0513b4b1 | ((uint32_t)(18) << 27)) /* 0.317310994 */,
  /* 4899 */ ((uint32_t)0x05140f45 | ((uint32_t)(18) << 27)) /* 0.317397375 */,
  /* 4900 */ ((uint32_t)0x051469da | ((uint32_t)(18) << 27)) /* 0.317483762 */,
  /* 4901 */ ((uint32_t)0x0514c471 | ((uint32_t)(18) << 27)) /* 0.317570155 */,
  /* 4902 */ ((uint32_t)0x05151f0a | ((uint32_t)(18) << 27)) /* 0.317656554 */,
  /* 4903 */ ((uint32_t)0x051579a4 | ((uint32_t)(18) << 27)) /* 0.317742959 */,
  /* 4904 */ ((uint32_t)0x0515d440 | ((uint32_t)(18) << 27)) /* 0.317829370 */,
  /* 4905 */ ((uint32_t)0x05162edd | ((uint32_t)(18) << 27)) /* 0.317915786 */,
  /* 4906 */ ((uint32_t)0x0516897c | ((uint32_t)(18) << 27)) /* 0.318002209 */,
  /* 4907 */ ((uint32_t)0x0516e41c | ((uint32_t)(18) << 27)) /* 0.318088637 */,
  /* 4908 */ ((uint32_t)0x05173ebe | ((uint32_t)(18) << 27)) /* 0.318175071 */,
  /* 4909 */ ((uint32_t)0x05179962 | ((uint32_t)(18) << 27)) /* 0.318261511 */,
  /* 4910 */ ((uint32_t)0x0517f407 | ((uint32_t)(18) << 27)) /* 0.318347957 */,
  /* 4911 */ ((uint32_t)0x05184eae | ((uint32_t)(18) << 27)) /* 0.318434409 */,

  /* 4912 */ ((uint32_t)0x0518a956 | ((uint32_t)(18) << 27)) /* 0.318520867 */,
  /* 4913 */ ((uint32_t)0x05190400 | ((uint32_t)(18) << 27)) /* 0.318607330 */,
  /* 4914 */ ((uint32_t)0x05195eab | ((uint32_t)(18) << 27)) /* 0.318693800 */,
  /* 4915 */ ((uint32_t)0x0519b958 | ((uint32_t)(18) << 27)) /* 0.318780275 */,
  /* 4916 */ ((uint32_t)0x051a1407 | ((uint32_t)(18) << 27)) /* 0.318866756 */,
  /* 4917 */ ((uint32_t)0x051a6eb7 | ((uint32_t)(18) << 27)) /* 0.318953243 */,
  /* 4918 */ ((uint32_t)0x051ac969 | ((uint32_t)(18) << 27)) /* 0.319039736 */,
  /* 4919 */ ((uint32_t)0x051b241c | ((uint32_t)(18) << 27)) /* 0.319126235 */,
  /* 4920 */ ((uint32_t)0x051b7ed1 | ((uint32_t)(18) << 27)) /* 0.319212739 */,
  /* 4921 */ ((uint32_t)0x051bd987 | ((uint32_t)(18) << 27)) /* 0.319299250 */,
  /* 4922 */ ((uint32_t)0x051c3440 | ((uint32_t)(18) << 27)) /* 0.319385766 */,
  /* 4923 */ ((uint32_t)0x051c8ef9 | ((uint32_t)(18) << 27)) /* 0.319472288 */,
  /* 4924 */ ((uint32_t)0x051ce9b4 | ((uint32_t)(18) << 27)) /* 0.319558816 */,
  /* 4925 */ ((uint32_t)0x051d4471 | ((uint32_t)(18) << 27)) /* 0.319645350 */,
  /* 4926 */ ((uint32_t)0x051d9f2f | ((uint32_t)(18) << 27)) /* 0.319731890 */,
  /* 4927 */ ((uint32_t)0x051df9ef | ((uint32_t)(18) << 27)) /* 0.319818435 */,

  /* 4928 */ ((uint32_t)0x051e54b1 | ((uint32_t)(18) << 27)) /* 0.319904987 */,
  /* 4929 */ ((uint32_t)0x051eaf74 | ((uint32_t)(18) << 27)) /* 0.319991544 */,
  /* 4930 */ ((uint32_t)0x051f0a38 | ((uint32_t)(18) << 27)) /* 0.320078107 */,
  /* 4931 */ ((uint32_t)0x051f64ff | ((uint32_t)(18) << 27)) /* 0.320164676 */,
  /* 4932 */ ((uint32_t)0x051fbfc6 | ((uint32_t)(18) << 27)) /* 0.320251251 */,
  /* 4933 */ ((uint32_t)0x05201a90 | ((uint32_t)(18) << 27)) /* 0.320337832 */,
  /* 4934 */ ((uint32_t)0x0520755b | ((uint32_t)(18) << 27)) /* 0.320424419 */,
  /* 4935 */ ((uint32_t)0x0520d027 | ((uint32_t)(18) << 27)) /* 0.320511011 */,
  /* 4936 */ ((uint32_t)0x05212af5 | ((uint32_t)(18) << 27)) /* 0.320597609 */,
  /* 4937 */ ((uint32_t)0x052185c5 | ((uint32_t)(18) << 27)) /* 0.320684213 */,
  /* 4938 */ ((uint32_t)0x0521e096 | ((uint32_t)(18) << 27)) /* 0.320770823 */,
  /* 4939 */ ((uint32_t)0x05223b69 | ((uint32_t)(18) << 27)) /* 0.320857439 */,
  /* 4940 */ ((uint32_t)0x0522963d | ((uint32_t)(18) << 27)) /* 0.320944061 */,
  /* 4941 */ ((uint32_t)0x0522f113 | ((uint32_t)(18) << 27)) /* 0.321030688 */,
  /* 4942 */ ((uint32_t)0x05234bea | ((uint32_t)(18) << 27)) /* 0.321117322 */,
  /* 4943 */ ((uint32_t)0x0523a6c3 | ((uint32_t)(18) << 27)) /* 0.321203961 */,

  /* 4944 */ ((uint32_t)0x0524019e | ((uint32_t)(18) << 27)) /* 0.321290606 */,
  /* 4945 */ ((uint32_t)0x05245c7a | ((uint32_t)(18) << 27)) /* 0.321377257 */,
  /* 4946 */ ((uint32_t)0x0524b758 | ((uint32_t)(18) << 27)) /* 0.321463913 */,
  /* 4947 */ ((uint32_t)0x05251237 | ((uint32_t)(18) << 27)) /* 0.321550576 */,
  /* 4948 */ ((uint32_t)0x05256d18 | ((uint32_t)(18) << 27)) /* 0.321637244 */,
  /* 4949 */ ((uint32_t)0x0525c7fb | ((uint32_t)(18) << 27)) /* 0.321723919 */,
  /* 4950 */ ((uint32_t)0x052622df | ((uint32_t)(18) << 27)) /* 0.321810599 */,
  /* 4951 */ ((uint32_t)0x05267dc4 | ((uint32_t)(18) << 27)) /* 0.321897285 */,
  /* 4952 */ ((uint32_t)0x0526d8ab | ((uint32_t)(18) << 27)) /* 0.321983976 */,
  /* 4953 */ ((uint32_t)0x05273394 | ((uint32_t)(18) << 27)) /* 0.322070674 */,
  /* 4954 */ ((uint32_t)0x05278e7e | ((uint32_t)(18) << 27)) /* 0.322157377 */,
  /* 4955 */ ((uint32_t)0x0527e96a | ((uint32_t)(18) << 27)) /* 0.322244087 */,
  /* 4956 */ ((uint32_t)0x05284457 | ((uint32_t)(18) << 27)) /* 0.322330802 */,
  /* 4957 */ ((uint32_t)0x05289f46 | ((uint32_t)(18) << 27)) /* 0.322417523 */,
  /* 4958 */ ((uint32_t)0x0528fa37 | ((uint32_t)(18) << 27)) /* 0.322504249 */,
  /* 4959 */ ((uint32_t)0x05295529 | ((uint32_t)(18) << 27)) /* 0.322590982 */,

  /* 4960 */ ((uint32_t)0x0529b01d | ((uint32_t)(18) << 27)) /* 0.322677720 */,
  /* 4961 */ ((uint32_t)0x052a0b12 | ((uint32_t)(18) << 27)) /* 0.322764465 */,
  /* 4962 */ ((uint32_t)0x052a6609 | ((uint32_t)(18) << 27)) /* 0.322851215 */,
  /* 4963 */ ((uint32_t)0x052ac101 | ((uint32_t)(18) << 27)) /* 0.322937971 */,
  /* 4964 */ ((uint32_t)0x052b1bfb | ((uint32_t)(18) << 27)) /* 0.323024732 */,
  /* 4965 */ ((uint32_t)0x052b76f7 | ((uint32_t)(18) << 27)) /* 0.323111500 */,
  /* 4966 */ ((uint32_t)0x052bd1f4 | ((uint32_t)(18) << 27)) /* 0.323198273 */,
  /* 4967 */ ((uint32_t)0x052c2cf2 | ((uint32_t)(18) << 27)) /* 0.323285052 */,
  /* 4968 */ ((uint32_t)0x052c87f2 | ((uint32_t)(18) << 27)) /* 0.323371837 */,
  /* 4969 */ ((uint32_t)0x052ce2f4 | ((uint32_t)(18) << 27)) /* 0.323458628 */,
  /* 4970 */ ((uint32_t)0x052d3df7 | ((uint32_t)(18) << 27)) /* 0.323545425 */,
  /* 4971 */ ((uint32_t)0x052d98fc | ((uint32_t)(18) << 27)) /* 0.323632227 */,
  /* 4972 */ ((uint32_t)0x052df403 | ((uint32_t)(18) << 27)) /* 0.323719036 */,
  /* 4973 */ ((uint32_t)0x052e4f0b | ((uint32_t)(18) << 27)) /* 0.323805850 */,
  /* 4974 */ ((uint32_t)0x052eaa14 | ((uint32_t)(18) << 27)) /* 0.323892670 */,
  /* 4975 */ ((uint32_t)0x052f051f | ((uint32_t)(18) << 27)) /* 0.323979496 */,

  /* 4976 */ ((uint32_t)0x052f602c | ((uint32_t)(18) << 27)) /* 0.324066327 */,
  /* 4977 */ ((uint32_t)0x052fbb3a | ((uint32_t)(18) << 27)) /* 0.324153165 */,
  /* 4978 */ ((uint32_t)0x0530164a | ((uint32_t)(18) << 27)) /* 0.324240008 */,
  /* 4979 */ ((uint32_t)0x0530715b | ((uint32_t)(18) << 27)) /* 0.324326857 */,
  /* 4980 */ ((uint32_t)0x0530cc6e | ((uint32_t)(18) << 27)) /* 0.324413712 */,
  /* 4981 */ ((uint32_t)0x05312783 | ((uint32_t)(18) << 27)) /* 0.324500572 */,
  /* 4982 */ ((uint32_t)0x05318299 | ((uint32_t)(18) << 27)) /* 0.324587439 */,
  /* 4983 */ ((uint32_t)0x0531ddb0 | ((uint32_t)(18) << 27)) /* 0.324674311 */,
  /* 4984 */ ((uint32_t)0x053238ca | ((uint32_t)(18) << 27)) /* 0.324761189 */,
  /* 4985 */ ((uint32_t)0x053293e4 | ((uint32_t)(18) << 27)) /* 0.324848073 */,
  /* 4986 */ ((uint32_t)0x0532ef01 | ((uint32_t)(18) << 27)) /* 0.324934963 */,
  /* 4987 */ ((uint32_t)0x05334a1e | ((uint32_t)(18) << 27)) /* 0.325021858 */,
  /* 4988 */ ((uint32_t)0x0533a53e | ((uint32_t)(18) << 27)) /* 0.325108760 */,
  /* 4989 */ ((uint32_t)0x0534005f | ((uint32_t)(18) << 27)) /* 0.325195667 */,
  /* 4990 */ ((uint32_t)0x05345b81 | ((uint32_t)(18) << 27)) /* 0.325282580 */,
  /* 4991 */ ((uint32_t)0x0534b6a5 | ((uint32_t)(18) << 27)) /* 0.325369498 */,

  /* 4992 */ ((uint32_t)0x053511cb | ((uint32_t)(18) << 27)) /* 0.325456423 */,
  /* 4993 */ ((uint32_t)0x05356cf2 | ((uint32_t)(18) << 27)) /* 0.325543353 */,
  /* 4994 */ ((uint32_t)0x0535c81b | ((uint32_t)(18) << 27)) /* 0.325630290 */,
  /* 4995 */ ((uint32_t)0x05362345 | ((uint32_t)(18) << 27)) /* 0.325717232 */,
  /* 4996 */ ((uint32_t)0x05367e71 | ((uint32_t)(18) << 27)) /* 0.325804179 */,
  /* 4997 */ ((uint32_t)0x0536d99f | ((uint32_t)(18) << 27)) /* 0.325891133 */,
  /* 4998 */ ((uint32_t)0x053734ce | ((uint32_t)(18) << 27)) /* 0.325978092 */,
  /* 4999 */ ((uint32_t)0x05378ffe | ((uint32_t)(18) << 27)) /* 0.326065057 */,
  /* 5000 */ ((uint32_t)0x0537eb30 | ((uint32_t)(18) << 27)) /* 0.326152028 */,
  /* 5001 */ ((uint32_t)0x05384664 | ((uint32_t)(18) << 27)) /* 0.326239005 */,
  /* 5002 */ ((uint32_t)0x0538a199 | ((uint32_t)(18) << 27)) /* 0.326325988 */,
  /* 5003 */ ((uint32_t)0x0538fcd0 | ((uint32_t)(18) << 27)) /* 0.326412976 */,
  /* 5004 */ ((uint32_t)0x05395808 | ((uint32_t)(18) << 27)) /* 0.326499970 */,
  /* 5005 */ ((uint32_t)0x0539b342 | ((uint32_t)(18) << 27)) /* 0.326586970 */,
  /* 5006 */ ((uint32_t)0x053a0e7d | ((uint32_t)(18) << 27)) /* 0.326673976 */,
  /* 5007 */ ((uint32_t)0x053a69ba | ((uint32_t)(18) << 27)) /* 0.326760988 */,

  /* 5008 */ ((uint32_t)0x053ac4f9 | ((uint32_t)(18) << 27)) /* 0.326848005 */,
  /* 5009 */ ((uint32_t)0x053b2039 | ((uint32_t)(18) << 27)) /* 0.326935028 */,
  /* 5010 */ ((uint32_t)0x053b7b7b | ((uint32_t)(18) << 27)) /* 0.327022057 */,
  /* 5011 */ ((uint32_t)0x053bd6be | ((uint32_t)(18) << 27)) /* 0.327109092 */,
  /* 5012 */ ((uint32_t)0x053c3203 | ((uint32_t)(18) << 27)) /* 0.327196132 */,
  /* 5013 */ ((uint32_t)0x053c8d49 | ((uint32_t)(18) << 27)) /* 0.327283178 */,
  /* 5014 */ ((uint32_t)0x053ce891 | ((uint32_t)(18) << 27)) /* 0.327370231 */,
  /* 5015 */ ((uint32_t)0x053d43da | ((uint32_t)(18) << 27)) /* 0.327457288 */,
  /* 5016 */ ((uint32_t)0x053d9f25 | ((uint32_t)(18) << 27)) /* 0.327544352 */,
  /* 5017 */ ((uint32_t)0x053dfa72 | ((uint32_t)(18) << 27)) /* 0.327631421 */,
  /* 5018 */ ((uint32_t)0x053e55c0 | ((uint32_t)(18) << 27)) /* 0.327718497 */,
  /* 5019 */ ((uint32_t)0x053eb10f | ((uint32_t)(18) << 27)) /* 0.327805578 */,
  /* 5020 */ ((uint32_t)0x053f0c61 | ((uint32_t)(18) << 27)) /* 0.327892665 */,
  /* 5021 */ ((uint32_t)0x053f67b3 | ((uint32_t)(18) << 27)) /* 0.327979757 */,
  /* 5022 */ ((uint32_t)0x053fc308 | ((uint32_t)(18) << 27)) /* 0.328066855 */,
  /* 5023 */ ((uint32_t)0x05401e5e | ((uint32_t)(18) << 27)) /* 0.328153960 */,

  /* 5024 */ ((uint32_t)0x054079b5 | ((uint32_t)(18) << 27)) /* 0.328241070 */,
  /* 5025 */ ((uint32_t)0x0540d50e | ((uint32_t)(18) << 27)) /* 0.328328185 */,
  /* 5026 */ ((uint32_t)0x05413068 | ((uint32_t)(18) << 27)) /* 0.328415307 */,
  /* 5027 */ ((uint32_t)0x05418bc4 | ((uint32_t)(18) << 27)) /* 0.328502434 */,
  /* 5028 */ ((uint32_t)0x0541e722 | ((uint32_t)(18) << 27)) /* 0.328589567 */,
  /* 5029 */ ((uint32_t)0x05424281 | ((uint32_t)(18) << 27)) /* 0.328676706 */,
  /* 5030 */ ((uint32_t)0x05429de2 | ((uint32_t)(18) << 27)) /* 0.328763850 */,
  /* 5031 */ ((uint32_t)0x0542f944 | ((uint32_t)(18) << 27)) /* 0.328851001 */,
  /* 5032 */ ((uint32_t)0x054354a8 | ((uint32_t)(18) << 27)) /* 0.328938157 */,
  /* 5033 */ ((uint32_t)0x0543b00d | ((uint32_t)(18) << 27)) /* 0.329025319 */,
  /* 5034 */ ((uint32_t)0x05440b74 | ((uint32_t)(18) << 27)) /* 0.329112486 */,
  /* 5035 */ ((uint32_t)0x054466dd | ((uint32_t)(18) << 27)) /* 0.329199660 */,
  /* 5036 */ ((uint32_t)0x0544c247 | ((uint32_t)(18) << 27)) /* 0.329286839 */,
  /* 5037 */ ((uint32_t)0x05451db2 | ((uint32_t)(18) << 27)) /* 0.329374024 */,
  /* 5038 */ ((uint32_t)0x0545791f | ((uint32_t)(18) << 27)) /* 0.329461215 */,
  /* 5039 */ ((uint32_t)0x0545d48e | ((uint32_t)(18) << 27)) /* 0.329548411 */,

  /* 5040 */ ((uint32_t)0x05462ffe | ((uint32_t)(18) << 27)) /* 0.329635614 */,
  /* 5041 */ ((uint32_t)0x05468b70 | ((uint32_t)(18) << 27)) /* 0.329722822 */,
  /* 5042 */ ((uint32_t)0x0546e6e3 | ((uint32_t)(18) << 27)) /* 0.329810036 */,
  /* 5043 */ ((uint32_t)0x05474258 | ((uint32_t)(18) << 27)) /* 0.329897255 */,
  /* 5044 */ ((uint32_t)0x05479dce | ((uint32_t)(18) << 27)) /* 0.329984481 */,
  /* 5045 */ ((uint32_t)0x0547f946 | ((uint32_t)(18) << 27)) /* 0.330071712 */,
  /* 5046 */ ((uint32_t)0x054854c0 | ((uint32_t)(18) << 27)) /* 0.330158949 */,
  /* 5047 */ ((uint32_t)0x0548b03b | ((uint32_t)(18) << 27)) /* 0.330246191 */,
  /* 5048 */ ((uint32_t)0x05490bb7 | ((uint32_t)(18) << 27)) /* 0.330333440 */,
  /* 5049 */ ((uint32_t)0x05496735 | ((uint32_t)(18) << 27)) /* 0.330420694 */,
  /* 5050 */ ((uint32_t)0x0549c2b5 | ((uint32_t)(18) << 27)) /* 0.330507954 */,
  /* 5051 */ ((uint32_t)0x054a1e36 | ((uint32_t)(18) << 27)) /* 0.330595220 */,
  /* 5052 */ ((uint32_t)0x054a79b9 | ((uint32_t)(18) << 27)) /* 0.330682491 */,
  /* 5053 */ ((uint32_t)0x054ad53d | ((uint32_t)(18) << 27)) /* 0.330769768 */,
  /* 5054 */ ((uint32_t)0x054b30c3 | ((uint32_t)(18) << 27)) /* 0.330857051 */,
  /* 5055 */ ((uint32_t)0x054b8c4b | ((uint32_t)(18) << 27)) /* 0.330944340 */,

  /* 5056 */ ((uint32_t)0x054be7d4 | ((uint32_t)(18) << 27)) /* 0.331031635 */,
  /* 5057 */ ((uint32_t)0x054c435e | ((uint32_t)(18) << 27)) /* 0.331118935 */,
  /* 5058 */ ((uint32_t)0x054c9eea | ((uint32_t)(18) << 27)) /* 0.331206241 */,
  /* 5059 */ ((uint32_t)0x054cfa78 | ((uint32_t)(18) << 27)) /* 0.331293553 */,
  /* 5060 */ ((uint32_t)0x054d5607 | ((uint32_t)(18) << 27)) /* 0.331380870 */,
  /* 5061 */ ((uint32_t)0x054db197 | ((uint32_t)(18) << 27)) /* 0.331468193 */,
  /* 5062 */ ((uint32_t)0x054e0d2a | ((uint32_t)(18) << 27)) /* 0.331555522 */,
  /* 5063 */ ((uint32_t)0x054e68bd | ((uint32_t)(18) << 27)) /* 0.331642857 */,
  /* 5064 */ ((uint32_t)0x054ec453 | ((uint32_t)(18) << 27)) /* 0.331730198 */,
  /* 5065 */ ((uint32_t)0x054f1fe9 | ((uint32_t)(18) << 27)) /* 0.331817544 */,
  /* 5066 */ ((uint32_t)0x054f7b82 | ((uint32_t)(18) << 27)) /* 0.331904896 */,
  /* 5067 */ ((uint32_t)0x054fd71c | ((uint32_t)(18) << 27)) /* 0.331992254 */,
  /* 5068 */ ((uint32_t)0x055032b7 | ((uint32_t)(18) << 27)) /* 0.332079617 */,
  /* 5069 */ ((uint32_t)0x05508e54 | ((uint32_t)(18) << 27)) /* 0.332166986 */,
  /* 5070 */ ((uint32_t)0x0550e9f3 | ((uint32_t)(18) << 27)) /* 0.332254361 */,
  /* 5071 */ ((uint32_t)0x05514593 | ((uint32_t)(18) << 27)) /* 0.332341742 */,

  /* 5072 */ ((uint32_t)0x0551a134 | ((uint32_t)(18) << 27)) /* 0.332429129 */,
  /* 5073 */ ((uint32_t)0x0551fcd8 | ((uint32_t)(18) << 27)) /* 0.332516521 */,
  /* 5074 */ ((uint32_t)0x0552587c | ((uint32_t)(18) << 27)) /* 0.332603919 */,
  /* 5075 */ ((uint32_t)0x0552b423 | ((uint32_t)(18) << 27)) /* 0.332691323 */,
  /* 5076 */ ((uint32_t)0x05530fca | ((uint32_t)(18) << 27)) /* 0.332778732 */,
  /* 5077 */ ((uint32_t)0x05536b74 | ((uint32_t)(18) << 27)) /* 0.332866147 */,
  /* 5078 */ ((uint32_t)0x0553c71f | ((uint32_t)(18) << 27)) /* 0.332953568 */,
  /* 5079 */ ((uint32_t)0x055422cb | ((uint32_t)(18) << 27)) /* 0.333040995 */,
  /* 5080 */ ((uint32_t)0x05547e79 | ((uint32_t)(18) << 27)) /* 0.333128427 */,
  /* 5081 */ ((uint32_t)0x0554da29 | ((uint32_t)(18) << 27)) /* 0.333215865 */,
  /* 5082 */ ((uint32_t)0x055535da | ((uint32_t)(18) << 27)) /* 0.333303309 */,
  /* 5083 */ ((uint32_t)0x0555918c | ((uint32_t)(18) << 27)) /* 0.333390759 */,
  /* 5084 */ ((uint32_t)0x0555ed40 | ((uint32_t)(18) << 27)) /* 0.333478214 */,
  /* 5085 */ ((uint32_t)0x055648f6 | ((uint32_t)(18) << 27)) /* 0.333565675 */,
  /* 5086 */ ((uint32_t)0x0556a4ad | ((uint32_t)(18) << 27)) /* 0.333653142 */,
  /* 5087 */ ((uint32_t)0x05570066 | ((uint32_t)(18) << 27)) /* 0.333740615 */,

  /* 5088 */ ((uint32_t)0x05575c20 | ((uint32_t)(18) << 27)) /* 0.333828093 */,
  /* 5089 */ ((uint32_t)0x0557b7dc | ((uint32_t)(18) << 27)) /* 0.333915577 */,
  /* 5090 */ ((uint32_t)0x05581399 | ((uint32_t)(18) << 27)) /* 0.334003067 */,
  /* 5091 */ ((uint32_t)0x05586f58 | ((uint32_t)(18) << 27)) /* 0.334090562 */,
  /* 5092 */ ((uint32_t)0x0558cb19 | ((uint32_t)(18) << 27)) /* 0.334178063 */,
  /* 5093 */ ((uint32_t)0x055926db | ((uint32_t)(18) << 27)) /* 0.334265570 */,
  /* 5094 */ ((uint32_t)0x0559829e | ((uint32_t)(18) << 27)) /* 0.334353083 */,
  /* 5095 */ ((uint32_t)0x0559de63 | ((uint32_t)(18) << 27)) /* 0.334440601 */,
  /* 5096 */ ((uint32_t)0x055a3a2a | ((uint32_t)(18) << 27)) /* 0.334528126 */,
  /* 5097 */ ((uint32_t)0x055a95f2 | ((uint32_t)(18) << 27)) /* 0.334615655 */,
  /* 5098 */ ((uint32_t)0x055af1bb | ((uint32_t)(18) << 27)) /* 0.334703191 */,
  /* 5099 */ ((uint32_t)0x055b4d87 | ((uint32_t)(18) << 27)) /* 0.334790732 */,
  /* 5100 */ ((uint32_t)0x055ba953 | ((uint32_t)(18) << 27)) /* 0.334878279 */,
  /* 5101 */ ((uint32_t)0x055c0522 | ((uint32_t)(18) << 27)) /* 0.334965832 */,
  /* 5102 */ ((uint32_t)0x055c60f1 | ((uint32_t)(18) << 27)) /* 0.335053391 */,
  /* 5103 */ ((uint32_t)0x055cbcc3 | ((uint32_t)(18) << 27)) /* 0.335140955 */,

  /* 5104 */ ((uint32_t)0x055d1896 | ((uint32_t)(18) << 27)) /* 0.335228525 */,
  /* 5105 */ ((uint32_t)0x055d746a | ((uint32_t)(18) << 27)) /* 0.335316100 */,
  /* 5106 */ ((uint32_t)0x055dd040 | ((uint32_t)(18) << 27)) /* 0.335403682 */,
  /* 5107 */ ((uint32_t)0x055e2c17 | ((uint32_t)(18) << 27)) /* 0.335491269 */,
  /* 5108 */ ((uint32_t)0x055e87f0 | ((uint32_t)(18) << 27)) /* 0.335578861 */,
  /* 5109 */ ((uint32_t)0x055ee3cb | ((uint32_t)(18) << 27)) /* 0.335666460 */,
  /* 5110 */ ((uint32_t)0x055f3fa7 | ((uint32_t)(18) << 27)) /* 0.335754064 */,
  /* 5111 */ ((uint32_t)0x055f9b85 | ((uint32_t)(18) << 27)) /* 0.335841674 */,
  /* 5112 */ ((uint32_t)0x055ff764 | ((uint32_t)(18) << 27)) /* 0.335929290 */,
  /* 5113 */ ((uint32_t)0x05605344 | ((uint32_t)(18) << 27)) /* 0.336016911 */,
  /* 5114 */ ((uint32_t)0x0560af27 | ((uint32_t)(18) << 27)) /* 0.336104538 */,
  /* 5115 */ ((uint32_t)0x05610b0a | ((uint32_t)(18) << 27)) /* 0.336192171 */,
  /* 5116 */ ((uint32_t)0x056166f0 | ((uint32_t)(18) << 27)) /* 0.336279809 */,
  /* 5117 */ ((uint32_t)0x0561c2d7 | ((uint32_t)(18) << 27)) /* 0.336367453 */,
  /* 5118 */ ((uint32_t)0x05621ebf | ((uint32_t)(18) << 27)) /* 0.336455103 */,
  /* 5119 */ ((uint32_t)0x05627aa9 | ((uint32_t)(18) << 27)) /* 0.336542759 */,

  /* 5120 */ ((uint32_t)0x0562d694 | ((uint32_t)(18) << 27)) /* 0.336630420 */,
  /* 5121 */ ((uint32_t)0x05633281 | ((uint32_t)(18) << 27)) /* 0.336718087 */,
  /* 5122 */ ((uint32_t)0x05638e70 | ((uint32_t)(18) << 27)) /* 0.336805760 */,
  /* 5123 */ ((uint32_t)0x0563ea60 | ((uint32_t)(18) << 27)) /* 0.336893439 */,
  /* 5124 */ ((uint32_t)0x05644651 | ((uint32_t)(18) << 27)) /* 0.336981123 */,
  /* 5125 */ ((uint32_t)0x0564a244 | ((uint32_t)(18) << 27)) /* 0.337068813 */,
  /* 5126 */ ((uint32_t)0x0564fe39 | ((uint32_t)(18) << 27)) /* 0.337156508 */,
  /* 5127 */ ((uint32_t)0x05655a2f | ((uint32_t)(18) << 27)) /* 0.337244209 */,
  /* 5128 */ ((uint32_t)0x0565b627 | ((uint32_t)(18) << 27)) /* 0.337331916 */,
  /* 5129 */ ((uint32_t)0x05661220 | ((uint32_t)(18) << 27)) /* 0.337419629 */,
  /* 5130 */ ((uint32_t)0x05666e1a | ((uint32_t)(18) << 27)) /* 0.337507347 */,
  /* 5131 */ ((uint32_t)0x0566ca17 | ((uint32_t)(18) << 27)) /* 0.337595071 */,
  /* 5132 */ ((uint32_t)0x05672614 | ((uint32_t)(18) << 27)) /* 0.337682801 */,
  /* 5133 */ ((uint32_t)0x05678214 | ((uint32_t)(18) << 27)) /* 0.337770537 */,
  /* 5134 */ ((uint32_t)0x0567de15 | ((uint32_t)(18) << 27)) /* 0.337858278 */,
  /* 5135 */ ((uint32_t)0x05683a17 | ((uint32_t)(18) << 27)) /* 0.337946025 */,

  /* 5136 */ ((uint32_t)0x0568961b | ((uint32_t)(18) << 27)) /* 0.338033777 */,
  /* 5137 */ ((uint32_t)0x0568f220 | ((uint32_t)(18) << 27)) /* 0.338121535 */,
  /* 5138 */ ((uint32_t)0x05694e27 | ((uint32_t)(18) << 27)) /* 0.338209299 */,
  /* 5139 */ ((uint32_t)0x0569aa30 | ((uint32_t)(18) << 27)) /* 0.338297069 */,
  /* 5140 */ ((uint32_t)0x056a063a | ((uint32_t)(18) << 27)) /* 0.338384844 */,
  /* 5141 */ ((uint32_t)0x056a6245 | ((uint32_t)(18) << 27)) /* 0.338472625 */,
  /* 5142 */ ((uint32_t)0x056abe52 | ((uint32_t)(18) << 27)) /* 0.338560412 */,
  /* 5143 */ ((uint32_t)0x056b1a61 | ((uint32_t)(18) << 27)) /* 0.338648204 */,
  /* 5144 */ ((uint32_t)0x056b7671 | ((uint32_t)(18) << 27)) /* 0.338736002 */,
  /* 5145 */ ((uint32_t)0x056bd283 | ((uint32_t)(18) << 27)) /* 0.338823806 */,
  /* 5146 */ ((uint32_t)0x056c2e96 | ((uint32_t)(18) << 27)) /* 0.338911616 */,
  /* 5147 */ ((uint32_t)0x056c8aab | ((uint32_t)(18) << 27)) /* 0.338999431 */,
  /* 5148 */ ((uint32_t)0x056ce6c1 | ((uint32_t)(18) << 27)) /* 0.339087252 */,
  /* 5149 */ ((uint32_t)0x056d42d9 | ((uint32_t)(18) << 27)) /* 0.339175078 */,
  /* 5150 */ ((uint32_t)0x056d9ef2 | ((uint32_t)(18) << 27)) /* 0.339262910 */,
  /* 5151 */ ((uint32_t)0x056dfb0d | ((uint32_t)(18) << 27)) /* 0.339350748 */,

  /* 5152 */ ((uint32_t)0x056e5729 | ((uint32_t)(18) << 27)) /* 0.339438592 */,
  /* 5153 */ ((uint32_t)0x056eb347 | ((uint32_t)(18) << 27)) /* 0.339526441 */,
  /* 5154 */ ((uint32_t)0x056f0f66 | ((uint32_t)(18) << 27)) /* 0.339614296 */,
  /* 5155 */ ((uint32_t)0x056f6b87 | ((uint32_t)(18) << 27)) /* 0.339702157 */,
  /* 5156 */ ((uint32_t)0x056fc7aa | ((uint32_t)(18) << 27)) /* 0.339790023 */,
  /* 5157 */ ((uint32_t)0x057023cd | ((uint32_t)(18) << 27)) /* 0.339877895 */,
  /* 5158 */ ((uint32_t)0x05707ff3 | ((uint32_t)(18) << 27)) /* 0.339965773 */,
  /* 5159 */ ((uint32_t)0x0570dc1a | ((uint32_t)(18) << 27)) /* 0.340053656 */,
  /* 5160 */ ((uint32_t)0x05713843 | ((uint32_t)(18) << 27)) /* 0.340141545 */,
  /* 5161 */ ((uint32_t)0x0571946d | ((uint32_t)(18) << 27)) /* 0.340229440 */,
  /* 5162 */ ((uint32_t)0x0571f098 | ((uint32_t)(18) << 27)) /* 0.340317340 */,
  /* 5163 */ ((uint32_t)0x05724cc5 | ((uint32_t)(18) << 27)) /* 0.340405246 */,
  /* 5164 */ ((uint32_t)0x0572a8f4 | ((uint32_t)(18) << 27)) /* 0.340493158 */,
  /* 5165 */ ((uint32_t)0x05730524 | ((uint32_t)(18) << 27)) /* 0.340581075 */,
  /* 5166 */ ((uint32_t)0x05736156 | ((uint32_t)(18) << 27)) /* 0.340668999 */,
  /* 5167 */ ((uint32_t)0x0573bd89 | ((uint32_t)(18) << 27)) /* 0.340756927 */,

  /* 5168 */ ((uint32_t)0x057419be | ((uint32_t)(18) << 27)) /* 0.340844862 */,
  /* 5169 */ ((uint32_t)0x057475f4 | ((uint32_t)(18) << 27)) /* 0.340932802 */,
  /* 5170 */ ((uint32_t)0x0574d22c | ((uint32_t)(18) << 27)) /* 0.341020748 */,
  /* 5171 */ ((uint32_t)0x05752e65 | ((uint32_t)(18) << 27)) /* 0.341108699 */,
  /* 5172 */ ((uint32_t)0x05758aa0 | ((uint32_t)(18) << 27)) /* 0.341196656 */,
  /* 5173 */ ((uint32_t)0x0575e6dc | ((uint32_t)(18) << 27)) /* 0.341284619 */,
  /* 5174 */ ((uint32_t)0x0576431a | ((uint32_t)(18) << 27)) /* 0.341372587 */,
  /* 5175 */ ((uint32_t)0x05769f59 | ((uint32_t)(18) << 27)) /* 0.341460562 */,
  /* 5176 */ ((uint32_t)0x0576fb9a | ((uint32_t)(18) << 27)) /* 0.341548541 */,
  /* 5177 */ ((uint32_t)0x057757dd | ((uint32_t)(18) << 27)) /* 0.341636527 */,
  /* 5178 */ ((uint32_t)0x0577b421 | ((uint32_t)(18) << 27)) /* 0.341724518 */,
  /* 5179 */ ((uint32_t)0x05781066 | ((uint32_t)(18) << 27)) /* 0.341812515 */,
  /* 5180 */ ((uint32_t)0x05786cad | ((uint32_t)(18) << 27)) /* 0.341900517 */,
  /* 5181 */ ((uint32_t)0x0578c8f5 | ((uint32_t)(18) << 27)) /* 0.341988525 */,
  /* 5182 */ ((uint32_t)0x0579253f | ((uint32_t)(18) << 27)) /* 0.342076539 */,
  /* 5183 */ ((uint32_t)0x0579818b | ((uint32_t)(18) << 27)) /* 0.342164558 */,

  /* 5184 */ ((uint32_t)0x0579ddd8 | ((uint32_t)(18) << 27)) /* 0.342252584 */,
  /* 5185 */ ((uint32_t)0x057a3a27 | ((uint32_t)(18) << 27)) /* 0.342340614 */,
  /* 5186 */ ((uint32_t)0x057a9677 | ((uint32_t)(18) << 27)) /* 0.342428651 */,
  /* 5187 */ ((uint32_t)0x057af2c8 | ((uint32_t)(18) << 27)) /* 0.342516693 */,
  /* 5188 */ ((uint32_t)0x057b4f1c | ((uint32_t)(18) << 27)) /* 0.342604741 */,
  /* 5189 */ ((uint32_t)0x057bab70 | ((uint32_t)(18) << 27)) /* 0.342692794 */,
  /* 5190 */ ((uint32_t)0x057c07c6 | ((uint32_t)(18) << 27)) /* 0.342780853 */,
  /* 5191 */ ((uint32_t)0x057c641e | ((uint32_t)(18) << 27)) /* 0.342868918 */,
  /* 5192 */ ((uint32_t)0x057cc077 | ((uint32_t)(18) << 27)) /* 0.342956988 */,
  /* 5193 */ ((uint32_t)0x057d1cd2 | ((uint32_t)(18) << 27)) /* 0.343045064 */,
  /* 5194 */ ((uint32_t)0x057d792e | ((uint32_t)(18) << 27)) /* 0.343133146 */,
  /* 5195 */ ((uint32_t)0x057dd58c | ((uint32_t)(18) << 27)) /* 0.343221233 */,
  /* 5196 */ ((uint32_t)0x057e31eb | ((uint32_t)(18) << 27)) /* 0.343309326 */,
  /* 5197 */ ((uint32_t)0x057e8e4c | ((uint32_t)(18) << 27)) /* 0.343397425 */,
  /* 5198 */ ((uint32_t)0x057eeaae | ((uint32_t)(18) << 27)) /* 0.343485529 */,
  /* 5199 */ ((uint32_t)0x057f4712 | ((uint32_t)(18) << 27)) /* 0.343573639 */,

  /* 5200 */ ((uint32_t)0x057fa378 | ((uint32_t)(18) << 27)) /* 0.343661754 */,
  /* 5201 */ ((uint32_t)0x057fffde | ((uint32_t)(18) << 27)) /* 0.343749876 */,
  /* 5202 */ ((uint32_t)0x05805c47 | ((uint32_t)(18) << 27)) /* 0.343838003 */,
  /* 5203 */ ((uint32_t)0x0580b8b1 | ((uint32_t)(18) << 27)) /* 0.343926135 */,
  /* 5204 */ ((uint32_t)0x0581151c | ((uint32_t)(18) << 27)) /* 0.344014273 */,
  /* 5205 */ ((uint32_t)0x05817189 | ((uint32_t)(18) << 27)) /* 0.344102417 */,
  /* 5206 */ ((uint32_t)0x0581cdf7 | ((uint32_t)(18) << 27)) /* 0.344190566 */,
  /* 5207 */ ((uint32_t)0x05822a67 | ((uint32_t)(18) << 27)) /* 0.344278722 */,
  /* 5208 */ ((uint32_t)0x058286d9 | ((uint32_t)(18) << 27)) /* 0.344366882 */,
  /* 5209 */ ((uint32_t)0x0582e34c | ((uint32_t)(18) << 27)) /* 0.344455049 */,
  /* 5210 */ ((uint32_t)0x05833fc0 | ((uint32_t)(18) << 27)) /* 0.344543221 */,
  /* 5211 */ ((uint32_t)0x05839c36 | ((uint32_t)(18) << 27)) /* 0.344631398 */,
  /* 5212 */ ((uint32_t)0x0583f8ae | ((uint32_t)(18) << 27)) /* 0.344719582 */,
  /* 5213 */ ((uint32_t)0x05845527 | ((uint32_t)(18) << 27)) /* 0.344807771 */,
  /* 5214 */ ((uint32_t)0x0584b1a1 | ((uint32_t)(18) << 27)) /* 0.344895965 */,
  /* 5215 */ ((uint32_t)0x05850e1e | ((uint32_t)(18) << 27)) /* 0.344984165 */,

  /* 5216 */ ((uint32_t)0x05856a9b | ((uint32_t)(18) << 27)) /* 0.345072371 */,
  /* 5217 */ ((uint32_t)0x0585c71a | ((uint32_t)(18) << 27)) /* 0.345160583 */,
  /* 5218 */ ((uint32_t)0x0586239b | ((uint32_t)(18) << 27)) /* 0.345248800 */,
  /* 5219 */ ((uint32_t)0x0586801d | ((uint32_t)(18) << 27)) /* 0.345337023 */,
  /* 5220 */ ((uint32_t)0x0586dca1 | ((uint32_t)(18) << 27)) /* 0.345425251 */,
  /* 5221 */ ((uint32_t)0x05873926 | ((uint32_t)(18) << 27)) /* 0.345513485 */,
  /* 5222 */ ((uint32_t)0x058795ac | ((uint32_t)(18) << 27)) /* 0.345601725 */,
  /* 5223 */ ((uint32_t)0x0587f235 | ((uint32_t)(18) << 27)) /* 0.345689970 */,
  /* 5224 */ ((uint32_t)0x05884ebe | ((uint32_t)(18) << 27)) /* 0.345778221 */,
  /* 5225 */ ((uint32_t)0x0588ab49 | ((uint32_t)(18) << 27)) /* 0.345866478 */,
  /* 5226 */ ((uint32_t)0x058907d6 | ((uint32_t)(18) << 27)) /* 0.345954740 */,
  /* 5227 */ ((uint32_t)0x05896464 | ((uint32_t)(18) << 27)) /* 0.346043008 */,
  /* 5228 */ ((uint32_t)0x0589c0f4 | ((uint32_t)(18) << 27)) /* 0.346131281 */,
  /* 5229 */ ((uint32_t)0x058a1d85 | ((uint32_t)(18) << 27)) /* 0.346219560 */,
  /* 5230 */ ((uint32_t)0x058a7a18 | ((uint32_t)(18) << 27)) /* 0.346307845 */,
  /* 5231 */ ((uint32_t)0x058ad6ac | ((uint32_t)(18) << 27)) /* 0.346396135 */,

  /* 5232 */ ((uint32_t)0x058b3342 | ((uint32_t)(18) << 27)) /* 0.346484431 */,
  /* 5233 */ ((uint32_t)0x058b8fd9 | ((uint32_t)(18) << 27)) /* 0.346572733 */,
  /* 5234 */ ((uint32_t)0x058bec72 | ((uint32_t)(18) << 27)) /* 0.346661040 */,
  /* 5235 */ ((uint32_t)0x058c490c | ((uint32_t)(18) << 27)) /* 0.346749353 */,
  /* 5236 */ ((uint32_t)0x058ca5a8 | ((uint32_t)(18) << 27)) /* 0.346837671 */,
  /* 5237 */ ((uint32_t)0x058d0246 | ((uint32_t)(18) << 27)) /* 0.346925996 */,
  /* 5238 */ ((uint32_t)0x058d5ee4 | ((uint32_t)(18) << 27)) /* 0.347014325 */,
  /* 5239 */ ((uint32_t)0x058dbb85 | ((uint32_t)(18) << 27)) /* 0.347102661 */,
  /* 5240 */ ((uint32_t)0x058e1827 | ((uint32_t)(18) << 27)) /* 0.347191002 */,
  /* 5241 */ ((uint32_t)0x058e74ca | ((uint32_t)(18) << 27)) /* 0.347279348 */,
  /* 5242 */ ((uint32_t)0x058ed16f | ((uint32_t)(18) << 27)) /* 0.347367700 */,
  /* 5243 */ ((uint32_t)0x058f2e15 | ((uint32_t)(18) << 27)) /* 0.347456058 */,
  /* 5244 */ ((uint32_t)0x058f8abd | ((uint32_t)(18) << 27)) /* 0.347544422 */,
  /* 5245 */ ((uint32_t)0x058fe766 | ((uint32_t)(18) << 27)) /* 0.347632791 */,
  /* 5246 */ ((uint32_t)0x05904411 | ((uint32_t)(18) << 27)) /* 0.347721165 */,
  /* 5247 */ ((uint32_t)0x0590a0be | ((uint32_t)(18) << 27)) /* 0.347809546 */,

  /* 5248 */ ((uint32_t)0x0590fd6c | ((uint32_t)(18) << 27)) /* 0.347897931 */,
  /* 5249 */ ((uint32_t)0x05915a1b | ((uint32_t)(18) << 27)) /* 0.347986323 */,
  /* 5250 */ ((uint32_t)0x0591b6cc | ((uint32_t)(18) << 27)) /* 0.348074720 */,
  /* 5251 */ ((uint32_t)0x0592137e | ((uint32_t)(18) << 27)) /* 0.348163123 */,
  /* 5252 */ ((uint32_t)0x05927032 | ((uint32_t)(18) << 27)) /* 0.348251531 */,
  /* 5253 */ ((uint32_t)0x0592cce8 | ((uint32_t)(18) << 27)) /* 0.348339945 */,
  /* 5254 */ ((uint32_t)0x0593299f | ((uint32_t)(18) << 27)) /* 0.348428365 */,
  /* 5255 */ ((uint32_t)0x05938657 | ((uint32_t)(18) << 27)) /* 0.348516790 */,
  /* 5256 */ ((uint32_t)0x0593e311 | ((uint32_t)(18) << 27)) /* 0.348605221 */,
  /* 5257 */ ((uint32_t)0x05943fcd | ((uint32_t)(18) << 27)) /* 0.348693657 */,
  /* 5258 */ ((uint32_t)0x05949c8a | ((uint32_t)(18) << 27)) /* 0.348782099 */,
  /* 5259 */ ((uint32_t)0x0594f948 | ((uint32_t)(18) << 27)) /* 0.348870547 */,
  /* 5260 */ ((uint32_t)0x05955608 | ((uint32_t)(18) << 27)) /* 0.348959000 */,
  /* 5261 */ ((uint32_t)0x0595b2ca | ((uint32_t)(18) << 27)) /* 0.349047459 */,
  /* 5262 */ ((uint32_t)0x05960f8c | ((uint32_t)(18) << 27)) /* 0.349135923 */,
  /* 5263 */ ((uint32_t)0x05966c51 | ((uint32_t)(18) << 27)) /* 0.349224393 */,

  /* 5264 */ ((uint32_t)0x0596c917 | ((uint32_t)(18) << 27)) /* 0.349312869 */,
  /* 5265 */ ((uint32_t)0x059725de | ((uint32_t)(18) << 27)) /* 0.349401350 */,
  /* 5266 */ ((uint32_t)0x059782a7 | ((uint32_t)(18) << 27)) /* 0.349489837 */,
  /* 5267 */ ((uint32_t)0x0597df72 | ((uint32_t)(18) << 27)) /* 0.349578329 */,
  /* 5268 */ ((uint32_t)0x05983c3e | ((uint32_t)(18) << 27)) /* 0.349666827 */,
  /* 5269 */ ((uint32_t)0x0598990c | ((uint32_t)(18) << 27)) /* 0.349755331 */,
  /* 5270 */ ((uint32_t)0x0598f5db | ((uint32_t)(18) << 27)) /* 0.349843840 */,
  /* 5271 */ ((uint32_t)0x059952ab | ((uint32_t)(18) << 27)) /* 0.349932355 */,
  /* 5272 */ ((uint32_t)0x0599af7d | ((uint32_t)(18) << 27)) /* 0.350020876 */,
  /* 5273 */ ((uint32_t)0x059a0c51 | ((uint32_t)(18) << 27)) /* 0.350109402 */,
  /* 5274 */ ((uint32_t)0x059a6926 | ((uint32_t)(18) << 27)) /* 0.350197933 */,
  /* 5275 */ ((uint32_t)0x059ac5fc | ((uint32_t)(18) << 27)) /* 0.350286470 */,
  /* 5276 */ ((uint32_t)0x059b22d4 | ((uint32_t)(18) << 27)) /* 0.350375013 */,
  /* 5277 */ ((uint32_t)0x059b7fae | ((uint32_t)(18) << 27)) /* 0.350463562 */,
  /* 5278 */ ((uint32_t)0x059bdc89 | ((uint32_t)(18) << 27)) /* 0.350552116 */,
  /* 5279 */ ((uint32_t)0x059c3965 | ((uint32_t)(18) << 27)) /* 0.350640675 */,

  /* 5280 */ ((uint32_t)0x059c9643 | ((uint32_t)(18) << 27)) /* 0.350729240 */,
  /* 5281 */ ((uint32_t)0x059cf323 | ((uint32_t)(18) << 27)) /* 0.350817811 */,
  /* 5282 */ ((uint32_t)0x059d5004 | ((uint32_t)(18) << 27)) /* 0.350906388 */,
  /* 5283 */ ((uint32_t)0x059dace6 | ((uint32_t)(18) << 27)) /* 0.350994970 */,
  /* 5284 */ ((uint32_t)0x059e09cb | ((uint32_t)(18) << 27)) /* 0.351083557 */,
  /* 5285 */ ((uint32_t)0x059e66b0 | ((uint32_t)(18) << 27)) /* 0.351172150 */,
  /* 5286 */ ((uint32_t)0x059ec397 | ((uint32_t)(18) << 27)) /* 0.351260749 */,
  /* 5287 */ ((uint32_t)0x059f2080 | ((uint32_t)(18) << 27)) /* 0.351349353 */,
  /* 5288 */ ((uint32_t)0x059f7d6a | ((uint32_t)(18) << 27)) /* 0.351437963 */,
  /* 5289 */ ((uint32_t)0x059fda55 | ((uint32_t)(18) << 27)) /* 0.351526579 */,
  /* 5290 */ ((uint32_t)0x05a03742 | ((uint32_t)(18) << 27)) /* 0.351615200 */,
  /* 5291 */ ((uint32_t)0x05a09431 | ((uint32_t)(18) << 27)) /* 0.351703827 */,
  /* 5292 */ ((uint32_t)0x05a0f121 | ((uint32_t)(18) << 27)) /* 0.351792459 */,
  /* 5293 */ ((uint32_t)0x05a14e12 | ((uint32_t)(18) << 27)) /* 0.351881097 */,
  /* 5294 */ ((uint32_t)0x05a1ab05 | ((uint32_t)(18) << 27)) /* 0.351969740 */,
  /* 5295 */ ((uint32_t)0x05a207fa | ((uint32_t)(18) << 27)) /* 0.352058389 */,

  /* 5296 */ ((uint32_t)0x05a264f0 | ((uint32_t)(18) << 27)) /* 0.352147044 */,
  /* 5297 */ ((uint32_t)0x05a2c1e7 | ((uint32_t)(18) << 27)) /* 0.352235704 */,
  /* 5298 */ ((uint32_t)0x05a31ee1 | ((uint32_t)(18) << 27)) /* 0.352324369 */,
  /* 5299 */ ((uint32_t)0x05a37bdb | ((uint32_t)(18) << 27)) /* 0.352413041 */,
  /* 5300 */ ((uint32_t)0x05a3d8d7 | ((uint32_t)(18) << 27)) /* 0.352501718 */,
  /* 5301 */ ((uint32_t)0x05a435d5 | ((uint32_t)(18) << 27)) /* 0.352590400 */,
  /* 5302 */ ((uint32_t)0x05a492d4 | ((uint32_t)(18) << 27)) /* 0.352679088 */,
  /* 5303 */ ((uint32_t)0x05a4efd4 | ((uint32_t)(18) << 27)) /* 0.352767782 */,
  /* 5304 */ ((uint32_t)0x05a54cd6 | ((uint32_t)(18) << 27)) /* 0.352856481 */,
  /* 5305 */ ((uint32_t)0x05a5a9da | ((uint32_t)(18) << 27)) /* 0.352945186 */,
  /* 5306 */ ((uint32_t)0x05a606df | ((uint32_t)(18) << 27)) /* 0.353033896 */,
  /* 5307 */ ((uint32_t)0x05a663e5 | ((uint32_t)(18) << 27)) /* 0.353122612 */,
  /* 5308 */ ((uint32_t)0x05a6c0ed | ((uint32_t)(18) << 27)) /* 0.353211333 */,
  /* 5309 */ ((uint32_t)0x05a71df7 | ((uint32_t)(18) << 27)) /* 0.353300061 */,
  /* 5310 */ ((uint32_t)0x05a77b02 | ((uint32_t)(18) << 27)) /* 0.353388793 */,
  /* 5311 */ ((uint32_t)0x05a7d80e | ((uint32_t)(18) << 27)) /* 0.353477531 */,

  /* 5312 */ ((uint32_t)0x05a8351c | ((uint32_t)(18) << 27)) /* 0.353566275 */,
  /* 5313 */ ((uint32_t)0x05a8922c | ((uint32_t)(18) << 27)) /* 0.353655024 */,
  /* 5314 */ ((uint32_t)0x05a8ef3c | ((uint32_t)(18) << 27)) /* 0.353743779 */,
  /* 5315 */ ((uint32_t)0x05a94c4f | ((uint32_t)(18) << 27)) /* 0.353832540 */,
  /* 5316 */ ((uint32_t)0x05a9a963 | ((uint32_t)(18) << 27)) /* 0.353921306 */,
  /* 5317 */ ((uint32_t)0x05aa0678 | ((uint32_t)(18) << 27)) /* 0.354010077 */,
  /* 5318 */ ((uint32_t)0x05aa638f | ((uint32_t)(18) << 27)) /* 0.354098855 */,
  /* 5319 */ ((uint32_t)0x05aac0a8 | ((uint32_t)(18) << 27)) /* 0.354187637 */,
  /* 5320 */ ((uint32_t)0x05ab1dc2 | ((uint32_t)(18) << 27)) /* 0.354276426 */,
  /* 5321 */ ((uint32_t)0x05ab7add | ((uint32_t)(18) << 27)) /* 0.354365220 */,
  /* 5322 */ ((uint32_t)0x05abd7fa | ((uint32_t)(18) << 27)) /* 0.354454019 */,
  /* 5323 */ ((uint32_t)0x05ac3518 | ((uint32_t)(18) << 27)) /* 0.354542824 */,
  /* 5324 */ ((uint32_t)0x05ac9238 | ((uint32_t)(18) << 27)) /* 0.354631635 */,
  /* 5325 */ ((uint32_t)0x05acef5a | ((uint32_t)(18) << 27)) /* 0.354720451 */,
  /* 5326 */ ((uint32_t)0x05ad4c7d | ((uint32_t)(18) << 27)) /* 0.354809272 */,
  /* 5327 */ ((uint32_t)0x05ada9a1 | ((uint32_t)(18) << 27)) /* 0.354898100 */,

  /* 5328 */ ((uint32_t)0x05ae06c7 | ((uint32_t)(18) << 27)) /* 0.354986932 */,
  /* 5329 */ ((uint32_t)0x05ae63ee | ((uint32_t)(18) << 27)) /* 0.355075771 */,
  /* 5330 */ ((uint32_t)0x05aec117 | ((uint32_t)(18) << 27)) /* 0.355164615 */,
  /* 5331 */ ((uint32_t)0x05af1e41 | ((uint32_t)(18) << 27)) /* 0.355253464 */,
  /* 5332 */ ((uint32_t)0x05af7b6d | ((uint32_t)(18) << 27)) /* 0.355342319 */,
  /* 5333 */ ((uint32_t)0x05afd89b | ((uint32_t)(18) << 27)) /* 0.355431180 */,
  /* 5334 */ ((uint32_t)0x05b035c9 | ((uint32_t)(18) << 27)) /* 0.355520046 */,
  /* 5335 */ ((uint32_t)0x05b092fa | ((uint32_t)(18) << 27)) /* 0.355608917 */,
  /* 5336 */ ((uint32_t)0x05b0f02b | ((uint32_t)(18) << 27)) /* 0.355697795 */,
  /* 5337 */ ((uint32_t)0x05b14d5f | ((uint32_t)(18) << 27)) /* 0.355786677 */,
  /* 5338 */ ((uint32_t)0x05b1aa94 | ((uint32_t)(18) << 27)) /* 0.355875566 */,
  /* 5339 */ ((uint32_t)0x05b207ca | ((uint32_t)(18) << 27)) /* 0.355964460 */,
  /* 5340 */ ((uint32_t)0x05b26502 | ((uint32_t)(18) << 27)) /* 0.356053359 */,
  /* 5341 */ ((uint32_t)0x05b2c23b | ((uint32_t)(18) << 27)) /* 0.356142264 */,
  /* 5342 */ ((uint32_t)0x05b31f76 | ((uint32_t)(18) << 27)) /* 0.356231175 */,
  /* 5343 */ ((uint32_t)0x05b37cb2 | ((uint32_t)(18) << 27)) /* 0.356320091 */,

  /* 5344 */ ((uint32_t)0x05b3d9f0 | ((uint32_t)(18) << 27)) /* 0.356409012 */,
  /* 5345 */ ((uint32_t)0x05b4372f | ((uint32_t)(18) << 27)) /* 0.356497940 */,
  /* 5346 */ ((uint32_t)0x05b4946f | ((uint32_t)(18) << 27)) /* 0.356586872 */,
  /* 5347 */ ((uint32_t)0x05b4f1b2 | ((uint32_t)(18) << 27)) /* 0.356675811 */,
  /* 5348 */ ((uint32_t)0x05b54ef5 | ((uint32_t)(18) << 27)) /* 0.356764754 */,
  /* 5349 */ ((uint32_t)0x05b5ac3a | ((uint32_t)(18) << 27)) /* 0.356853704 */,
  /* 5350 */ ((uint32_t)0x05b60981 | ((uint32_t)(18) << 27)) /* 0.356942659 */,
  /* 5351 */ ((uint32_t)0x05b666c9 | ((uint32_t)(18) << 27)) /* 0.357031619 */,
  /* 5352 */ ((uint32_t)0x05b6c413 | ((uint32_t)(18) << 27)) /* 0.357120585 */,
  /* 5353 */ ((uint32_t)0x05b7215e | ((uint32_t)(18) << 27)) /* 0.357209557 */,
  /* 5354 */ ((uint32_t)0x05b77eab | ((uint32_t)(18) << 27)) /* 0.357298534 */,
  /* 5355 */ ((uint32_t)0x05b7dbf9 | ((uint32_t)(18) << 27)) /* 0.357387516 */,
  /* 5356 */ ((uint32_t)0x05b83948 | ((uint32_t)(18) << 27)) /* 0.357476504 */,
  /* 5357 */ ((uint32_t)0x05b89699 | ((uint32_t)(18) << 27)) /* 0.357565498 */,
  /* 5358 */ ((uint32_t)0x05b8f3ec | ((uint32_t)(18) << 27)) /* 0.357654497 */,
  /* 5359 */ ((uint32_t)0x05b95140 | ((uint32_t)(18) << 27)) /* 0.357743502 */,

  /* 5360 */ ((uint32_t)0x05b9ae95 | ((uint32_t)(18) << 27)) /* 0.357832512 */,
  /* 5361 */ ((uint32_t)0x05ba0bec | ((uint32_t)(18) << 27)) /* 0.357921528 */,
  /* 5362 */ ((uint32_t)0x05ba6945 | ((uint32_t)(18) << 27)) /* 0.358010550 */,
  /* 5363 */ ((uint32_t)0x05bac69f | ((uint32_t)(18) << 27)) /* 0.358099576 */,
  /* 5364 */ ((uint32_t)0x05bb23fa | ((uint32_t)(18) << 27)) /* 0.358188609 */,
  /* 5365 */ ((uint32_t)0x05bb8157 | ((uint32_t)(18) << 27)) /* 0.358277647 */,
  /* 5366 */ ((uint32_t)0x05bbdeb6 | ((uint32_t)(18) << 27)) /* 0.358366690 */,
  /* 5367 */ ((uint32_t)0x05bc3c16 | ((uint32_t)(18) << 27)) /* 0.358455739 */,
  /* 5368 */ ((uint32_t)0x05bc9977 | ((uint32_t)(18) << 27)) /* 0.358544794 */,
  /* 5369 */ ((uint32_t)0x05bcf6da | ((uint32_t)(18) << 27)) /* 0.358633854 */,
  /* 5370 */ ((uint32_t)0x05bd543e | ((uint32_t)(18) << 27)) /* 0.358722920 */,
  /* 5371 */ ((uint32_t)0x05bdb1a4 | ((uint32_t)(18) << 27)) /* 0.358811991 */,
  /* 5372 */ ((uint32_t)0x05be0f0b | ((uint32_t)(18) << 27)) /* 0.358901067 */,
  /* 5373 */ ((uint32_t)0x05be6c74 | ((uint32_t)(18) << 27)) /* 0.358990150 */,
  /* 5374 */ ((uint32_t)0x05bec9df | ((uint32_t)(18) << 27)) /* 0.359079237 */,
  /* 5375 */ ((uint32_t)0x05bf274a | ((uint32_t)(18) << 27)) /* 0.359168331 */,

  /* 5376 */ ((uint32_t)0x05bf84b8 | ((uint32_t)(18) << 27)) /* 0.359257429 */,
  /* 5377 */ ((uint32_t)0x05bfe226 | ((uint32_t)(18) << 27)) /* 0.359346534 */,
  /* 5378 */ ((uint32_t)0x05c03f97 | ((uint32_t)(18) << 27)) /* 0.359435644 */,
  /* 5379 */ ((uint32_t)0x05c09d08 | ((uint32_t)(18) << 27)) /* 0.359524759 */,
  /* 5380 */ ((uint32_t)0x05c0fa7c | ((uint32_t)(18) << 27)) /* 0.359613880 */,
  /* 5381 */ ((uint32_t)0x05c157f0 | ((uint32_t)(18) << 27)) /* 0.359703006 */,
  /* 5382 */ ((uint32_t)0x05c1b566 | ((uint32_t)(18) << 27)) /* 0.359792138 */,
  /* 5383 */ ((uint32_t)0x05c212de | ((uint32_t)(18) << 27)) /* 0.359881276 */,
  /* 5384 */ ((uint32_t)0x05c27057 | ((uint32_t)(18) << 27)) /* 0.359970419 */,
  /* 5385 */ ((uint32_t)0x05c2cdd2 | ((uint32_t)(18) << 27)) /* 0.360059567 */,
  /* 5386 */ ((uint32_t)0x05c32b4e | ((uint32_t)(18) << 27)) /* 0.360148721 */,
  /* 5387 */ ((uint32_t)0x05c388cb | ((uint32_t)(18) << 27)) /* 0.360237881 */,
  /* 5388 */ ((uint32_t)0x05c3e64b | ((uint32_t)(18) << 27)) /* 0.360327046 */,
  /* 5389 */ ((uint32_t)0x05c443cb | ((uint32_t)(18) << 27)) /* 0.360416216 */,
  /* 5390 */ ((uint32_t)0x05c4a14d | ((uint32_t)(18) << 27)) /* 0.360505392 */,
  /* 5391 */ ((uint32_t)0x05c4fed1 | ((uint32_t)(18) << 27)) /* 0.360594574 */,

  /* 5392 */ ((uint32_t)0x05c55c56 | ((uint32_t)(18) << 27)) /* 0.360683761 */,
  /* 5393 */ ((uint32_t)0x05c5b9dc | ((uint32_t)(18) << 27)) /* 0.360772953 */,
  /* 5394 */ ((uint32_t)0x05c61764 | ((uint32_t)(18) << 27)) /* 0.360862152 */,
  /* 5395 */ ((uint32_t)0x05c674ed | ((uint32_t)(18) << 27)) /* 0.360951355 */,
  /* 5396 */ ((uint32_t)0x05c6d278 | ((uint32_t)(18) << 27)) /* 0.361040564 */,
  /* 5397 */ ((uint32_t)0x05c73005 | ((uint32_t)(18) << 27)) /* 0.361129779 */,
  /* 5398 */ ((uint32_t)0x05c78d93 | ((uint32_t)(18) << 27)) /* 0.361218999 */,
  /* 5399 */ ((uint32_t)0x05c7eb22 | ((uint32_t)(18) << 27)) /* 0.361308225 */,
  /* 5400 */ ((uint32_t)0x05c848b3 | ((uint32_t)(18) << 27)) /* 0.361397456 */,
  /* 5401 */ ((uint32_t)0x05c8a645 | ((uint32_t)(18) << 27)) /* 0.361486693 */,
  /* 5402 */ ((uint32_t)0x05c903d9 | ((uint32_t)(18) << 27)) /* 0.361575935 */,
  /* 5403 */ ((uint32_t)0x05c9616e | ((uint32_t)(18) << 27)) /* 0.361665183 */,
  /* 5404 */ ((uint32_t)0x05c9bf05 | ((uint32_t)(18) << 27)) /* 0.361754436 */,
  /* 5405 */ ((uint32_t)0x05ca1c9d | ((uint32_t)(18) << 27)) /* 0.361843695 */,
  /* 5406 */ ((uint32_t)0x05ca7a37 | ((uint32_t)(18) << 27)) /* 0.361932959 */,
  /* 5407 */ ((uint32_t)0x05cad7d2 | ((uint32_t)(18) << 27)) /* 0.362022229 */,

  /* 5408 */ ((uint32_t)0x05cb356e | ((uint32_t)(18) << 27)) /* 0.362111504 */,
  /* 5409 */ ((uint32_t)0x05cb930d | ((uint32_t)(18) << 27)) /* 0.362200785 */,
  /* 5410 */ ((uint32_t)0x05cbf0ac | ((uint32_t)(18) << 27)) /* 0.362290071 */,
  /* 5411 */ ((uint32_t)0x05cc4e4d | ((uint32_t)(18) << 27)) /* 0.362379362 */,
  /* 5412 */ ((uint32_t)0x05ccabf0 | ((uint32_t)(18) << 27)) /* 0.362468660 */,
  /* 5413 */ ((uint32_t)0x05cd0994 | ((uint32_t)(18) << 27)) /* 0.362557962 */,
  /* 5414 */ ((uint32_t)0x05cd6739 | ((uint32_t)(18) << 27)) /* 0.362647271 */,
  /* 5415 */ ((uint32_t)0x05cdc4e0 | ((uint32_t)(18) << 27)) /* 0.362736584 */,
  /* 5416 */ ((uint32_t)0x05ce2289 | ((uint32_t)(18) << 27)) /* 0.362825904 */,
  /* 5417 */ ((uint32_t)0x05ce8033 | ((uint32_t)(18) << 27)) /* 0.362915228 */,
  /* 5418 */ ((uint32_t)0x05ceddde | ((uint32_t)(18) << 27)) /* 0.363004559 */,
  /* 5419 */ ((uint32_t)0x05cf3b8b | ((uint32_t)(18) << 27)) /* 0.363093894 */,
  /* 5420 */ ((uint32_t)0x05cf9939 | ((uint32_t)(18) << 27)) /* 0.363183236 */,
  /* 5421 */ ((uint32_t)0x05cff6e9 | ((uint32_t)(18) << 27)) /* 0.363272582 */,
  /* 5422 */ ((uint32_t)0x05d0549a | ((uint32_t)(18) << 27)) /* 0.363361935 */,
  /* 5423 */ ((uint32_t)0x05d0b24d | ((uint32_t)(18) << 27)) /* 0.363451292 */,

  /* 5424 */ ((uint32_t)0x05d11001 | ((uint32_t)(18) << 27)) /* 0.363540655 */,
  /* 5425 */ ((uint32_t)0x05d16db7 | ((uint32_t)(18) << 27)) /* 0.363630024 */,
  /* 5426 */ ((uint32_t)0x05d1cb6e | ((uint32_t)(18) << 27)) /* 0.363719398 */,
  /* 5427 */ ((uint32_t)0x05d22927 | ((uint32_t)(18) << 27)) /* 0.363808778 */,
  /* 5428 */ ((uint32_t)0x05d286e1 | ((uint32_t)(18) << 27)) /* 0.363898163 */,
  /* 5429 */ ((uint32_t)0x05d2e49d | ((uint32_t)(18) << 27)) /* 0.363987554 */,
  /* 5430 */ ((uint32_t)0x05d3425a | ((uint32_t)(18) << 27)) /* 0.364076950 */,
  /* 5431 */ ((uint32_t)0x05d3a018 | ((uint32_t)(18) << 27)) /* 0.364166352 */,
  /* 5432 */ ((uint32_t)0x05d3fdd8 | ((uint32_t)(18) << 27)) /* 0.364255759 */,
  /* 5433 */ ((uint32_t)0x05d45b9a | ((uint32_t)(18) << 27)) /* 0.364345171 */,
  /* 5434 */ ((uint32_t)0x05d4b95d | ((uint32_t)(18) << 27)) /* 0.364434589 */,
  /* 5435 */ ((uint32_t)0x05d51721 | ((uint32_t)(18) << 27)) /* 0.364524013 */,
  /* 5436 */ ((uint32_t)0x05d574e7 | ((uint32_t)(18) << 27)) /* 0.364613442 */,
  /* 5437 */ ((uint32_t)0x05d5d2af | ((uint32_t)(18) << 27)) /* 0.364702877 */,
  /* 5438 */ ((uint32_t)0x05d63078 | ((uint32_t)(18) << 27)) /* 0.364792317 */,
  /* 5439 */ ((uint32_t)0x05d68e42 | ((uint32_t)(18) << 27)) /* 0.364881762 */,

  /* 5440 */ ((uint32_t)0x05d6ec0e | ((uint32_t)(18) << 27)) /* 0.364971213 */,
  /* 5441 */ ((uint32_t)0x05d749db | ((uint32_t)(18) << 27)) /* 0.365060669 */,
  /* 5442 */ ((uint32_t)0x05d7a7aa | ((uint32_t)(18) << 27)) /* 0.365150131 */,
  /* 5443 */ ((uint32_t)0x05d8057a | ((uint32_t)(18) << 27)) /* 0.365239599 */,
  /* 5444 */ ((uint32_t)0x05d8634c | ((uint32_t)(18) << 27)) /* 0.365329072 */,
  /* 5445 */ ((uint32_t)0x05d8c11f | ((uint32_t)(18) << 27)) /* 0.365418550 */,
  /* 5446 */ ((uint32_t)0x05d91ef4 | ((uint32_t)(18) << 27)) /* 0.365508034 */,
  /* 5447 */ ((uint32_t)0x05d97cca | ((uint32_t)(18) << 27)) /* 0.365597523 */,
  /* 5448 */ ((uint32_t)0x05d9daa1 | ((uint32_t)(18) << 27)) /* 0.365687018 */,
  /* 5449 */ ((uint32_t)0x05da387a | ((uint32_t)(18) << 27)) /* 0.365776518 */,
  /* 5450 */ ((uint32_t)0x05da9655 | ((uint32_t)(18) << 27)) /* 0.365866024 */,
  /* 5451 */ ((uint32_t)0x05daf431 | ((uint32_t)(18) << 27)) /* 0.365955536 */,
  /* 5452 */ ((uint32_t)0x05db520e | ((uint32_t)(18) << 27)) /* 0.366045052 */,
  /* 5453 */ ((uint32_t)0x05dbafed | ((uint32_t)(18) << 27)) /* 0.366134574 */,
  /* 5454 */ ((uint32_t)0x05dc0dce | ((uint32_t)(18) << 27)) /* 0.366224102 */,
  /* 5455 */ ((uint32_t)0x05dc6baf | ((uint32_t)(18) << 27)) /* 0.366313635 */,

  /* 5456 */ ((uint32_t)0x05dcc993 | ((uint32_t)(18) << 27)) /* 0.366403174 */,
  /* 5457 */ ((uint32_t)0x05dd2778 | ((uint32_t)(18) << 27)) /* 0.366492718 */,
  /* 5458 */ ((uint32_t)0x05dd855e | ((uint32_t)(18) << 27)) /* 0.366582267 */,
  /* 5459 */ ((uint32_t)0x05dde346 | ((uint32_t)(18) << 27)) /* 0.366671822 */,
  /* 5460 */ ((uint32_t)0x05de412f | ((uint32_t)(18) << 27)) /* 0.366761383 */,
  /* 5461 */ ((uint32_t)0x05de9f1a | ((uint32_t)(18) << 27)) /* 0.366850949 */,
  /* 5462 */ ((uint32_t)0x05defd06 | ((uint32_t)(18) << 27)) /* 0.366940520 */,
  /* 5463 */ ((uint32_t)0x05df5af3 | ((uint32_t)(18) << 27)) /* 0.367030097 */,
  /* 5464 */ ((uint32_t)0x05dfb8e2 | ((uint32_t)(18) << 27)) /* 0.367119680 */,
  /* 5465 */ ((uint32_t)0x05e016d3 | ((uint32_t)(18) << 27)) /* 0.367209267 */,
  /* 5466 */ ((uint32_t)0x05e074c5 | ((uint32_t)(18) << 27)) /* 0.367298861 */,
  /* 5467 */ ((uint32_t)0x05e0d2b8 | ((uint32_t)(18) << 27)) /* 0.367388459 */,
  /* 5468 */ ((uint32_t)0x05e130ad | ((uint32_t)(18) << 27)) /* 0.367478064 */,
  /* 5469 */ ((uint32_t)0x05e18ea4 | ((uint32_t)(18) << 27)) /* 0.367567673 */,
  /* 5470 */ ((uint32_t)0x05e1ec9c | ((uint32_t)(18) << 27)) /* 0.367657288 */,
  /* 5471 */ ((uint32_t)0x05e24a95 | ((uint32_t)(18) << 27)) /* 0.367746909 */,

  /* 5472 */ ((uint32_t)0x05e2a890 | ((uint32_t)(18) << 27)) /* 0.367836535 */,
  /* 5473 */ ((uint32_t)0x05e3068c | ((uint32_t)(18) << 27)) /* 0.367926167 */,
  /* 5474 */ ((uint32_t)0x05e3648a | ((uint32_t)(18) << 27)) /* 0.368015804 */,
  /* 5475 */ ((uint32_t)0x05e3c289 | ((uint32_t)(18) << 27)) /* 0.368105446 */,
  /* 5476 */ ((uint32_t)0x05e4208a | ((uint32_t)(18) << 27)) /* 0.368195094 */,
  /* 5477 */ ((uint32_t)0x05e47e8c | ((uint32_t)(18) << 27)) /* 0.368284747 */,
  /* 5478 */ ((uint32_t)0x05e4dc8f | ((uint32_t)(18) << 27)) /* 0.368374406 */,
  /* 5479 */ ((uint32_t)0x05e53a94 | ((uint32_t)(18) << 27)) /* 0.368464070 */,
  /* 5480 */ ((uint32_t)0x05e5989b | ((uint32_t)(18) << 27)) /* 0.368553740 */,
  /* 5481 */ ((uint32_t)0x05e5f6a3 | ((uint32_t)(18) << 27)) /* 0.368643415 */,
  /* 5482 */ ((uint32_t)0x05e654ac | ((uint32_t)(18) << 27)) /* 0.368733096 */,
  /* 5483 */ ((uint32_t)0x05e6b2b7 | ((uint32_t)(18) << 27)) /* 0.368822782 */,
  /* 5484 */ ((uint32_t)0x05e710c4 | ((uint32_t)(18) << 27)) /* 0.368912473 */,
  /* 5485 */ ((uint32_t)0x05e76ed2 | ((uint32_t)(18) << 27)) /* 0.369002170 */,
  /* 5486 */ ((uint32_t)0x05e7cce1 | ((uint32_t)(18) << 27)) /* 0.369091873 */,
  /* 5487 */ ((uint32_t)0x05e82af2 | ((uint32_t)(18) << 27)) /* 0.369181581 */,

  /* 5488 */ ((uint32_t)0x05e88904 | ((uint32_t)(18) << 27)) /* 0.369271294 */,
  /* 5489 */ ((uint32_t)0x05e8e718 | ((uint32_t)(18) << 27)) /* 0.369361013 */,
  /* 5490 */ ((uint32_t)0x05e9452d | ((uint32_t)(18) << 27)) /* 0.369450737 */,
  /* 5491 */ ((uint32_t)0x05e9a343 | ((uint32_t)(18) << 27)) /* 0.369540467 */,
  /* 5492 */ ((uint32_t)0x05ea015c | ((uint32_t)(18) << 27)) /* 0.369630202 */,
  /* 5493 */ ((uint32_t)0x05ea5f75 | ((uint32_t)(18) << 27)) /* 0.369719942 */,
  /* 5494 */ ((uint32_t)0x05eabd90 | ((uint32_t)(18) << 27)) /* 0.369809688 */,
  /* 5495 */ ((uint32_t)0x05eb1bad | ((uint32_t)(18) << 27)) /* 0.369899440 */,
  /* 5496 */ ((uint32_t)0x05eb79cb | ((uint32_t)(18) << 27)) /* 0.369989197 */,
  /* 5497 */ ((uint32_t)0x05ebd7ea | ((uint32_t)(18) << 27)) /* 0.370078959 */,
  /* 5498 */ ((uint32_t)0x05ec360b | ((uint32_t)(18) << 27)) /* 0.370168727 */,
  /* 5499 */ ((uint32_t)0x05ec942d | ((uint32_t)(18) << 27)) /* 0.370258500 */,
  /* 5500 */ ((uint32_t)0x05ecf251 | ((uint32_t)(18) << 27)) /* 0.370348279 */,
  /* 5501 */ ((uint32_t)0x05ed5076 | ((uint32_t)(18) << 27)) /* 0.370438063 */,
  /* 5502 */ ((uint32_t)0x05edae9d | ((uint32_t)(18) << 27)) /* 0.370527853 */,
  /* 5503 */ ((uint32_t)0x05ee0cc5 | ((uint32_t)(18) << 27)) /* 0.370617648 */,

  /* 5504 */ ((uint32_t)0x05ee6aef | ((uint32_t)(18) << 27)) /* 0.370707448 */,
  /* 5505 */ ((uint32_t)0x05eec91a | ((uint32_t)(18) << 27)) /* 0.370797254 */,
  /* 5506 */ ((uint32_t)0x05ef2746 | ((uint32_t)(18) << 27)) /* 0.370887065 */,
  /* 5507 */ ((uint32_t)0x05ef8574 | ((uint32_t)(18) << 27)) /* 0.370976882 */,
  /* 5508 */ ((uint32_t)0x05efe3a4 | ((uint32_t)(18) << 27)) /* 0.371066704 */,
  /* 5509 */ ((uint32_t)0x05f041d5 | ((uint32_t)(18) << 27)) /* 0.371156532 */,
  /* 5510 */ ((uint32_t)0x05f0a007 | ((uint32_t)(18) << 27)) /* 0.371246365 */,
  /* 5511 */ ((uint32_t)0x05f0fe3b | ((uint32_t)(18) << 27)) /* 0.371336203 */,
  /* 5512 */ ((uint32_t)0x05f15c70 | ((uint32_t)(18) << 27)) /* 0.371426047 */,
  /* 5513 */ ((uint32_t)0x05f1baa7 | ((uint32_t)(18) << 27)) /* 0.371515897 */,
  /* 5514 */ ((uint32_t)0x05f218df | ((uint32_t)(18) << 27)) /* 0.371605751 */,
  /* 5515 */ ((uint32_t)0x05f27719 | ((uint32_t)(18) << 27)) /* 0.371695612 */,
  /* 5516 */ ((uint32_t)0x05f2d554 | ((uint32_t)(18) << 27)) /* 0.371785477 */,
  /* 5517 */ ((uint32_t)0x05f33390 | ((uint32_t)(18) << 27)) /* 0.371875348 */,
  /* 5518 */ ((uint32_t)0x05f391cf | ((uint32_t)(18) << 27)) /* 0.371965225 */,
  /* 5519 */ ((uint32_t)0x05f3f00e | ((uint32_t)(18) << 27)) /* 0.372055107 */,

  /* 5520 */ ((uint32_t)0x05f44e4f | ((uint32_t)(18) << 27)) /* 0.372144994 */,
  /* 5521 */ ((uint32_t)0x05f4ac91 | ((uint32_t)(18) << 27)) /* 0.372234887 */,
  /* 5522 */ ((uint32_t)0x05f50ad5 | ((uint32_t)(18) << 27)) /* 0.372324785 */,
  /* 5523 */ ((uint32_t)0x05f5691b | ((uint32_t)(18) << 27)) /* 0.372414689 */,
  /* 5524 */ ((uint32_t)0x05f5c761 | ((uint32_t)(18) << 27)) /* 0.372504598 */,
  /* 5525 */ ((uint32_t)0x05f625aa | ((uint32_t)(18) << 27)) /* 0.372594513 */,
  /* 5526 */ ((uint32_t)0x05f683f3 | ((uint32_t)(18) << 27)) /* 0.372684433 */,
  /* 5527 */ ((uint32_t)0x05f6e23f | ((uint32_t)(18) << 27)) /* 0.372774358 */,
  /* 5528 */ ((uint32_t)0x05f7408b | ((uint32_t)(18) << 27)) /* 0.372864289 */,
  /* 5529 */ ((uint32_t)0x05f79ed9 | ((uint32_t)(18) << 27)) /* 0.372954225 */,
  /* 5530 */ ((uint32_t)0x05f7fd29 | ((uint32_t)(18) << 27)) /* 0.373044167 */,
  /* 5531 */ ((uint32_t)0x05f85b7a | ((uint32_t)(18) << 27)) /* 0.373134114 */,
  /* 5532 */ ((uint32_t)0x05f8b9cc | ((uint32_t)(18) << 27)) /* 0.373224066 */,
  /* 5533 */ ((uint32_t)0x05f91820 | ((uint32_t)(18) << 27)) /* 0.373314024 */,
  /* 5534 */ ((uint32_t)0x05f97675 | ((uint32_t)(18) << 27)) /* 0.373403987 */,
  /* 5535 */ ((uint32_t)0x05f9d4cc | ((uint32_t)(18) << 27)) /* 0.373493956 */,

  /* 5536 */ ((uint32_t)0x05fa3324 | ((uint32_t)(18) << 27)) /* 0.373583930 */,
  /* 5537 */ ((uint32_t)0x05fa917e | ((uint32_t)(18) << 27)) /* 0.373673910 */,
  /* 5538 */ ((uint32_t)0x05faefd9 | ((uint32_t)(18) << 27)) /* 0.373763895 */,
  /* 5539 */ ((uint32_t)0x05fb4e36 | ((uint32_t)(18) << 27)) /* 0.373853885 */,
  /* 5540 */ ((uint32_t)0x05fbac94 | ((uint32_t)(18) << 27)) /* 0.373943881 */,
  /* 5541 */ ((uint32_t)0x05fc0af3 | ((uint32_t)(18) << 27)) /* 0.374033882 */,
  /* 5542 */ ((uint32_t)0x05fc6954 | ((uint32_t)(18) << 27)) /* 0.374123889 */,
  /* 5543 */ ((uint32_t)0x05fcc7b7 | ((uint32_t)(18) << 27)) /* 0.374213901 */,
  /* 5544 */ ((uint32_t)0x05fd261b | ((uint32_t)(18) << 27)) /* 0.374303918 */,
  /* 5545 */ ((uint32_t)0x05fd8480 | ((uint32_t)(18) << 27)) /* 0.374393941 */,
  /* 5546 */ ((uint32_t)0x05fde2e7 | ((uint32_t)(18) << 27)) /* 0.374483970 */,
  /* 5547 */ ((uint32_t)0x05fe414f | ((uint32_t)(18) << 27)) /* 0.374574003 */,
  /* 5548 */ ((uint32_t)0x05fe9fb9 | ((uint32_t)(18) << 27)) /* 0.374664042 */,
  /* 5549 */ ((uint32_t)0x05fefe24 | ((uint32_t)(18) << 27)) /* 0.374754087 */,
  /* 5550 */ ((uint32_t)0x05ff5c91 | ((uint32_t)(18) << 27)) /* 0.374844137 */,
  /* 5551 */ ((uint32_t)0x05ffbaff | ((uint32_t)(18) << 27)) /* 0.374934192 */,

  /* 5552 */ ((uint32_t)0x0600196e | ((uint32_t)(18) << 27)) /* 0.375024253 */,
  /* 5553 */ ((uint32_t)0x060077df | ((uint32_t)(18) << 27)) /* 0.375114319 */,
  /* 5554 */ ((uint32_t)0x0600d651 | ((uint32_t)(18) << 27)) /* 0.375204391 */,
  /* 5555 */ ((uint32_t)0x060134c5 | ((uint32_t)(18) << 27)) /* 0.375294468 */,
  /* 5556 */ ((uint32_t)0x0601933b | ((uint32_t)(18) << 27)) /* 0.375384550 */,
  /* 5557 */ ((uint32_t)0x0601f1b1 | ((uint32_t)(18) << 27)) /* 0.375474638 */,
  /* 5558 */ ((uint32_t)0x0602502a | ((uint32_t)(18) << 27)) /* 0.375564731 */,
  /* 5559 */ ((uint32_t)0x0602aea3 | ((uint32_t)(18) << 27)) /* 0.375654830 */,
  /* 5560 */ ((uint32_t)0x06030d1e | ((uint32_t)(18) << 27)) /* 0.375744934 */,
  /* 5561 */ ((uint32_t)0x06036b9b | ((uint32_t)(18) << 27)) /* 0.375835043 */,
  /* 5562 */ ((uint32_t)0x0603ca19 | ((uint32_t)(18) << 27)) /* 0.375925158 */,
  /* 5563 */ ((uint32_t)0x06042898 | ((uint32_t)(18) << 27)) /* 0.376015278 */,
  /* 5564 */ ((uint32_t)0x06048719 | ((uint32_t)(18) << 27)) /* 0.376105404 */,
  /* 5565 */ ((uint32_t)0x0604e59c | ((uint32_t)(18) << 27)) /* 0.376195535 */,
  /* 5566 */ ((uint32_t)0x0605441f | ((uint32_t)(18) << 27)) /* 0.376285671 */,
  /* 5567 */ ((uint32_t)0x0605a2a5 | ((uint32_t)(18) << 27)) /* 0.376375813 */,

  /* 5568 */ ((uint32_t)0x0606012b | ((uint32_t)(18) << 27)) /* 0.376465960 */,
  /* 5569 */ ((uint32_t)0x06065fb4 | ((uint32_t)(18) << 27)) /* 0.376556113 */,
  /* 5570 */ ((uint32_t)0x0606be3d | ((uint32_t)(18) << 27)) /* 0.376646271 */,
  /* 5571 */ ((uint32_t)0x06071cc8 | ((uint32_t)(18) << 27)) /* 0.376736434 */,
  /* 5572 */ ((uint32_t)0x06077b55 | ((uint32_t)(18) << 27)) /* 0.376826603 */,
  /* 5573 */ ((uint32_t)0x0607d9e3 | ((uint32_t)(18) << 27)) /* 0.376916777 */,
  /* 5574 */ ((uint32_t)0x06083872 | ((uint32_t)(18) << 27)) /* 0.377006957 */,
  /* 5575 */ ((uint32_t)0x06089703 | ((uint32_t)(18) << 27)) /* 0.377097141 */,
  /* 5576 */ ((uint32_t)0x0608f595 | ((uint32_t)(18) << 27)) /* 0.377187332 */,
  /* 5577 */ ((uint32_t)0x06095429 | ((uint32_t)(18) << 27)) /* 0.377277528 */,
  /* 5578 */ ((uint32_t)0x0609b2be | ((uint32_t)(18) << 27)) /* 0.377367729 */,
  /* 5579 */ ((uint32_t)0x060a1155 | ((uint32_t)(18) << 27)) /* 0.377457935 */,
  /* 5580 */ ((uint32_t)0x060a6fed | ((uint32_t)(18) << 27)) /* 0.377548147 */,
  /* 5581 */ ((uint32_t)0x060ace86 | ((uint32_t)(18) << 27)) /* 0.377638364 */,
  /* 5582 */ ((uint32_t)0x060b2d21 | ((uint32_t)(18) << 27)) /* 0.377728587 */,
  /* 5583 */ ((uint32_t)0x060b8bbe | ((uint32_t)(18) << 27)) /* 0.377818815 */,

  /* 5584 */ ((uint32_t)0x060bea5c | ((uint32_t)(18) << 27)) /* 0.377909049 */,
  /* 5585 */ ((uint32_t)0x060c48fb | ((uint32_t)(18) << 27)) /* 0.377999288 */,
  /* 5586 */ ((uint32_t)0x060ca79c | ((uint32_t)(18) << 27)) /* 0.378089532 */,
  /* 5587 */ ((uint32_t)0x060d063e | ((uint32_t)(18) << 27)) /* 0.378179781 */,
  /* 5588 */ ((uint32_t)0x060d64e1 | ((uint32_t)(18) << 27)) /* 0.378270036 */,
  /* 5589 */ ((uint32_t)0x060dc387 | ((uint32_t)(18) << 27)) /* 0.378360297 */,
  /* 5590 */ ((uint32_t)0x060e222d | ((uint32_t)(18) << 27)) /* 0.378450563 */,
  /* 5591 */ ((uint32_t)0x060e80d5 | ((uint32_t)(18) << 27)) /* 0.378540834 */,
  /* 5592 */ ((uint32_t)0x060edf7f | ((uint32_t)(18) << 27)) /* 0.378631110 */,
  /* 5593 */ ((uint32_t)0x060f3e29 | ((uint32_t)(18) << 27)) /* 0.378721392 */,
  /* 5594 */ ((uint32_t)0x060f9cd6 | ((uint32_t)(18) << 27)) /* 0.378811680 */,
  /* 5595 */ ((uint32_t)0x060ffb83 | ((uint32_t)(18) << 27)) /* 0.378901972 */,
  /* 5596 */ ((uint32_t)0x06105a33 | ((uint32_t)(18) << 27)) /* 0.378992270 */,
  /* 5597 */ ((uint32_t)0x0610b8e3 | ((uint32_t)(18) << 27)) /* 0.379082574 */,
  /* 5598 */ ((uint32_t)0x06111795 | ((uint32_t)(18) << 27)) /* 0.379172883 */,
  /* 5599 */ ((uint32_t)0x06117649 | ((uint32_t)(18) << 27)) /* 0.379263197 */,

  /* 5600 */ ((uint32_t)0x0611d4fe | ((uint32_t)(18) << 27)) /* 0.379353516 */,
  /* 5601 */ ((uint32_t)0x061233b4 | ((uint32_t)(18) << 27)) /* 0.379443841 */,
  /* 5602 */ ((uint32_t)0x0612926c | ((uint32_t)(18) << 27)) /* 0.379534172 */,
  /* 5603 */ ((uint32_t)0x0612f125 | ((uint32_t)(18) << 27)) /* 0.379624507 */,
  /* 5604 */ ((uint32_t)0x06134fe0 | ((uint32_t)(18) << 27)) /* 0.379714848 */,
  /* 5605 */ ((uint32_t)0x0613ae9c | ((uint32_t)(18) << 27)) /* 0.379805195 */,
  /* 5606 */ ((uint32_t)0x06140d5a | ((uint32_t)(18) << 27)) /* 0.379895547 */,
  /* 5607 */ ((uint32_t)0x06146c19 | ((uint32_t)(18) << 27)) /* 0.379985904 */,
  /* 5608 */ ((uint32_t)0x0614cada | ((uint32_t)(18) << 27)) /* 0.380076266 */,
  /* 5609 */ ((uint32_t)0x0615299c | ((uint32_t)(18) << 27)) /* 0.380166634 */,
  /* 5610 */ ((uint32_t)0x0615885f | ((uint32_t)(18) << 27)) /* 0.380257008 */,
  /* 5611 */ ((uint32_t)0x0615e724 | ((uint32_t)(18) << 27)) /* 0.380347386 */,
  /* 5612 */ ((uint32_t)0x061645ea | ((uint32_t)(18) << 27)) /* 0.380437770 */,
  /* 5613 */ ((uint32_t)0x0616a4b2 | ((uint32_t)(18) << 27)) /* 0.380528160 */,
  /* 5614 */ ((uint32_t)0x0617037b | ((uint32_t)(18) << 27)) /* 0.380618555 */,
  /* 5615 */ ((uint32_t)0x06176246 | ((uint32_t)(18) << 27)) /* 0.380708955 */,

  /* 5616 */ ((uint32_t)0x0617c112 | ((uint32_t)(18) << 27)) /* 0.380799360 */,
  /* 5617 */ ((uint32_t)0x06181fdf | ((uint32_t)(18) << 27)) /* 0.380889771 */,
  /* 5618 */ ((uint32_t)0x06187eae | ((uint32_t)(18) << 27)) /* 0.380980187 */,
  /* 5619 */ ((uint32_t)0x0618dd7e | ((uint32_t)(18) << 27)) /* 0.381070609 */,
  /* 5620 */ ((uint32_t)0x06193c50 | ((uint32_t)(18) << 27)) /* 0.381161036 */,
  /* 5621 */ ((uint32_t)0x06199b24 | ((uint32_t)(18) << 27)) /* 0.381251468 */,
  /* 5622 */ ((uint32_t)0x0619f9f8 | ((uint32_t)(18) << 27)) /* 0.381341906 */,
  /* 5623 */ ((uint32_t)0x061a58ce | ((uint32_t)(18) << 27)) /* 0.381432349 */,
  /* 5624 */ ((uint32_t)0x061ab7a6 | ((uint32_t)(18) << 27)) /* 0.381522798 */,
  /* 5625 */ ((uint32_t)0x061b167f | ((uint32_t)(18) << 27)) /* 0.381613251 */,
  /* 5626 */ ((uint32_t)0x061b7559 | ((uint32_t)(18) << 27)) /* 0.381703711 */,
  /* 5627 */ ((uint32_t)0x061bd435 | ((uint32_t)(18) << 27)) /* 0.381794175 */,
  /* 5628 */ ((uint32_t)0x061c3313 | ((uint32_t)(18) << 27)) /* 0.381884645 */,
  /* 5629 */ ((uint32_t)0x061c91f1 | ((uint32_t)(18) << 27)) /* 0.381975120 */,
  /* 5630 */ ((uint32_t)0x061cf0d2 | ((uint32_t)(18) << 27)) /* 0.382065601 */,
  /* 5631 */ ((uint32_t)0x061d4fb3 | ((uint32_t)(18) << 27)) /* 0.382156087 */,

  /* 5632 */ ((uint32_t)0x061dae96 | ((uint32_t)(18) << 27)) /* 0.382246578 */,
  /* 5633 */ ((uint32_t)0x061e0d7b | ((uint32_t)(18) << 27)) /* 0.382337075 */,
  /* 5634 */ ((uint32_t)0x061e6c61 | ((uint32_t)(18) << 27)) /* 0.382427577 */,
  /* 5635 */ ((uint32_t)0x061ecb48 | ((uint32_t)(18) << 27)) /* 0.382518084 */,
  /* 5636 */ ((uint32_t)0x061f2a31 | ((uint32_t)(18) << 27)) /* 0.382608597 */,
  /* 5637 */ ((uint32_t)0x061f891b | ((uint32_t)(18) << 27)) /* 0.382699115 */,
  /* 5638 */ ((uint32_t)0x061fe807 | ((uint32_t)(18) << 27)) /* 0.382789638 */,
  /* 5639 */ ((uint32_t)0x062046f4 | ((uint32_t)(18) << 27)) /* 0.382880167 */,
  /* 5640 */ ((uint32_t)0x0620a5e3 | ((uint32_t)(18) << 27)) /* 0.382970701 */,
  /* 5641 */ ((uint32_t)0x062104d3 | ((uint32_t)(18) << 27)) /* 0.383061241 */,
  /* 5642 */ ((uint32_t)0x062163c4 | ((uint32_t)(18) << 27)) /* 0.383151786 */,
  /* 5643 */ ((uint32_t)0x0621c2b7 | ((uint32_t)(18) << 27)) /* 0.383242336 */,
  /* 5644 */ ((uint32_t)0x062221ab | ((uint32_t)(18) << 27)) /* 0.383332891 */,
  /* 5645 */ ((uint32_t)0x062280a1 | ((uint32_t)(18) << 27)) /* 0.383423452 */,
  /* 5646 */ ((uint32_t)0x0622df98 | ((uint32_t)(18) << 27)) /* 0.383514018 */,
  /* 5647 */ ((uint32_t)0x06233e91 | ((uint32_t)(18) << 27)) /* 0.383604590 */,

  /* 5648 */ ((uint32_t)0x06239d8b | ((uint32_t)(18) << 27)) /* 0.383695167 */,
  /* 5649 */ ((uint32_t)0x0623fc86 | ((uint32_t)(18) << 27)) /* 0.383785749 */,
  /* 5650 */ ((uint32_t)0x06245b83 | ((uint32_t)(18) << 27)) /* 0.383876337 */,
  /* 5651 */ ((uint32_t)0x0624ba82 | ((uint32_t)(18) << 27)) /* 0.383966930 */,
  /* 5652 */ ((uint32_t)0x06251981 | ((uint32_t)(18) << 27)) /* 0.384057528 */,
  /* 5653 */ ((uint32_t)0x06257883 | ((uint32_t)(18) << 27)) /* 0.384148132 */,
  /* 5654 */ ((uint32_t)0x0625d785 | ((uint32_t)(18) << 27)) /* 0.384238741 */,
  /* 5655 */ ((uint32_t)0x06263689 | ((uint32_t)(18) << 27)) /* 0.384329355 */,
  /* 5656 */ ((uint32_t)0x0626958f | ((uint32_t)(18) << 27)) /* 0.384419975 */,
  /* 5657 */ ((uint32_t)0x0626f496 | ((uint32_t)(18) << 27)) /* 0.384510600 */,
  /* 5658 */ ((uint32_t)0x0627539e | ((uint32_t)(18) << 27)) /* 0.384601230 */,
  /* 5659 */ ((uint32_t)0x0627b2a8 | ((uint32_t)(18) << 27)) /* 0.384691866 */,
  /* 5660 */ ((uint32_t)0x062811b3 | ((uint32_t)(18) << 27)) /* 0.384782507 */,
  /* 5661 */ ((uint32_t)0x062870c0 | ((uint32_t)(18) << 27)) /* 0.384873153 */,
  /* 5662 */ ((uint32_t)0x0628cfce | ((uint32_t)(18) << 27)) /* 0.384963805 */,
  /* 5663 */ ((uint32_t)0x06292ede | ((uint32_t)(18) << 27)) /* 0.385054462 */,

  /* 5664 */ ((uint32_t)0x06298def | ((uint32_t)(18) << 27)) /* 0.385145124 */,
  /* 5665 */ ((uint32_t)0x0629ed01 | ((uint32_t)(18) << 27)) /* 0.385235792 */,
  /* 5666 */ ((uint32_t)0x062a4c15 | ((uint32_t)(18) << 27)) /* 0.385326465 */,
  /* 5667 */ ((uint32_t)0x062aab2a | ((uint32_t)(18) << 27)) /* 0.385417143 */,
  /* 5668 */ ((uint32_t)0x062b0a41 | ((uint32_t)(18) << 27)) /* 0.385507827 */,
  /* 5669 */ ((uint32_t)0x062b6959 | ((uint32_t)(18) << 27)) /* 0.385598516 */,
  /* 5670 */ ((uint32_t)0x062bc873 | ((uint32_t)(18) << 27)) /* 0.385689211 */,
  /* 5671 */ ((uint32_t)0x062c278e | ((uint32_t)(18) << 27)) /* 0.385779910 */,
  /* 5672 */ ((uint32_t)0x062c86aa | ((uint32_t)(18) << 27)) /* 0.385870615 */,
  /* 5673 */ ((uint32_t)0x062ce5c8 | ((uint32_t)(18) << 27)) /* 0.385961326 */,
  /* 5674 */ ((uint32_t)0x062d44e8 | ((uint32_t)(18) << 27)) /* 0.386052041 */,
  /* 5675 */ ((uint32_t)0x062da408 | ((uint32_t)(18) << 27)) /* 0.386142762 */,
  /* 5676 */ ((uint32_t)0x062e032a | ((uint32_t)(18) << 27)) /* 0.386233489 */,
  /* 5677 */ ((uint32_t)0x062e624e | ((uint32_t)(18) << 27)) /* 0.386324221 */,
  /* 5678 */ ((uint32_t)0x062ec173 | ((uint32_t)(18) << 27)) /* 0.386414958 */,
  /* 5679 */ ((uint32_t)0x062f209a | ((uint32_t)(18) << 27)) /* 0.386505700 */,

  /* 5680 */ ((uint32_t)0x062f7fc1 | ((uint32_t)(18) << 27)) /* 0.386596448 */,
  /* 5681 */ ((uint32_t)0x062fdeeb | ((uint32_t)(18) << 27)) /* 0.386687201 */,
  /* 5682 */ ((uint32_t)0x06303e16 | ((uint32_t)(18) << 27)) /* 0.386777959 */,
  /* 5683 */ ((uint32_t)0x06309d42 | ((uint32_t)(18) << 27)) /* 0.386868723 */,
  /* 5684 */ ((uint32_t)0x0630fc6f | ((uint32_t)(18) << 27)) /* 0.386959492 */,
  /* 5685 */ ((uint32_t)0x06315b9e | ((uint32_t)(18) << 27)) /* 0.387050266 */,
  /* 5686 */ ((uint32_t)0x0631bacf | ((uint32_t)(18) << 27)) /* 0.387141045 */,
  /* 5687 */ ((uint32_t)0x06321a01 | ((uint32_t)(18) << 27)) /* 0.387231830 */,
  /* 5688 */ ((uint32_t)0x06327934 | ((uint32_t)(18) << 27)) /* 0.387322621 */,
  /* 5689 */ ((uint32_t)0x0632d869 | ((uint32_t)(18) << 27)) /* 0.387413416 */,
  /* 5690 */ ((uint32_t)0x0633379f | ((uint32_t)(18) << 27)) /* 0.387504217 */,
  /* 5691 */ ((uint32_t)0x063396d7 | ((uint32_t)(18) << 27)) /* 0.387595023 */,
  /* 5692 */ ((uint32_t)0x0633f610 | ((uint32_t)(18) << 27)) /* 0.387685835 */,
  /* 5693 */ ((uint32_t)0x0634554a | ((uint32_t)(18) << 27)) /* 0.387776652 */,
  /* 5694 */ ((uint32_t)0x0634b486 | ((uint32_t)(18) << 27)) /* 0.387867474 */,
  /* 5695 */ ((uint32_t)0x063513c3 | ((uint32_t)(18) << 27)) /* 0.387958301 */,

  /* 5696 */ ((uint32_t)0x06357302 | ((uint32_t)(18) << 27)) /* 0.388049134 */,
  /* 5697 */ ((uint32_t)0x0635d242 | ((uint32_t)(18) << 27)) /* 0.388139972 */,
  /* 5698 */ ((uint32_t)0x06363184 | ((uint32_t)(18) << 27)) /* 0.388230816 */,
  /* 5699 */ ((uint32_t)0x063690c7 | ((uint32_t)(18) << 27)) /* 0.388321665 */,
  /* 5700 */ ((uint32_t)0x0636f00b | ((uint32_t)(18) << 27)) /* 0.388412519 */,
  /* 5701 */ ((uint32_t)0x06374f51 | ((uint32_t)(18) << 27)) /* 0.388503378 */,
  /* 5702 */ ((uint32_t)0x0637ae99 | ((uint32_t)(18) << 27)) /* 0.388594243 */,
  /* 5703 */ ((uint32_t)0x06380de1 | ((uint32_t)(18) << 27)) /* 0.388685113 */,
  /* 5704 */ ((uint32_t)0x06386d2b | ((uint32_t)(18) << 27)) /* 0.388775988 */,
  /* 5705 */ ((uint32_t)0x0638cc77 | ((uint32_t)(18) << 27)) /* 0.388866869 */,
  /* 5706 */ ((uint32_t)0x06392bc4 | ((uint32_t)(18) << 27)) /* 0.388957755 */,
  /* 5707 */ ((uint32_t)0x06398b12 | ((uint32_t)(18) << 27)) /* 0.389048646 */,
  /* 5708 */ ((uint32_t)0x0639ea62 | ((uint32_t)(18) << 27)) /* 0.389139542 */,
  /* 5709 */ ((uint32_t)0x063a49b4 | ((uint32_t)(18) << 27)) /* 0.389230444 */,
  /* 5710 */ ((uint32_t)0x063aa906 | ((uint32_t)(18) << 27)) /* 0.389321352 */,
  /* 5711 */ ((uint32_t)0x063b085a | ((uint32_t)(18) << 27)) /* 0.389412264 */,

  /* 5712 */ ((uint32_t)0x063b67b0 | ((uint32_t)(18) << 27)) /* 0.389503182 */,
  /* 5713 */ ((uint32_t)0x063bc707 | ((uint32_t)(18) << 27)) /* 0.389594105 */,
  /* 5714 */ ((uint32_t)0x063c265f | ((uint32_t)(18) << 27)) /* 0.389685033 */,
  /* 5715 */ ((uint32_t)0x063c85b9 | ((uint32_t)(18) << 27)) /* 0.389775967 */,
  /* 5716 */ ((uint32_t)0x063ce514 | ((uint32_t)(18) << 27)) /* 0.389866906 */,
  /* 5717 */ ((uint32_t)0x063d4471 | ((uint32_t)(18) << 27)) /* 0.389957850 */,
  /* 5718 */ ((uint32_t)0x063da3cf | ((uint32_t)(18) << 27)) /* 0.390048800 */,
  /* 5719 */ ((uint32_t)0x063e032f | ((uint32_t)(18) << 27)) /* 0.390139755 */,
  /* 5720 */ ((uint32_t)0x063e6290 | ((uint32_t)(18) << 27)) /* 0.390230715 */,
  /* 5721 */ ((uint32_t)0x063ec1f2 | ((uint32_t)(18) << 27)) /* 0.390321681 */,
  /* 5722 */ ((uint32_t)0x063f2156 | ((uint32_t)(18) << 27)) /* 0.390412651 */,
  /* 5723 */ ((uint32_t)0x063f80bb | ((uint32_t)(18) << 27)) /* 0.390503628 */,
  /* 5724 */ ((uint32_t)0x063fe022 | ((uint32_t)(18) << 27)) /* 0.390594609 */,
  /* 5725 */ ((uint32_t)0x06403f8a | ((uint32_t)(18) << 27)) /* 0.390685596 */,
  /* 5726 */ ((uint32_t)0x06409ef3 | ((uint32_t)(18) << 27)) /* 0.390776588 */,
  /* 5727 */ ((uint32_t)0x0640fe5e | ((uint32_t)(18) << 27)) /* 0.390867585 */,

  /* 5728 */ ((uint32_t)0x06415dcb | ((uint32_t)(18) << 27)) /* 0.390958588 */,
  /* 5729 */ ((uint32_t)0x0641bd38 | ((uint32_t)(18) << 27)) /* 0.391049596 */,
  /* 5730 */ ((uint32_t)0x06421ca7 | ((uint32_t)(18) << 27)) /* 0.391140609 */,
  /* 5731 */ ((uint32_t)0x06427c18 | ((uint32_t)(18) << 27)) /* 0.391231627 */,
  /* 5732 */ ((uint32_t)0x0642db8a | ((uint32_t)(18) << 27)) /* 0.391322651 */,
  /* 5733 */ ((uint32_t)0x06433afd | ((uint32_t)(18) << 27)) /* 0.391413680 */,
  /* 5734 */ ((uint32_t)0x06439a72 | ((uint32_t)(18) << 27)) /* 0.391504714 */,
  /* 5735 */ ((uint32_t)0x0643f9e9 | ((uint32_t)(18) << 27)) /* 0.391595754 */,
  /* 5736 */ ((uint32_t)0x06445960 | ((uint32_t)(18) << 27)) /* 0.391686799 */,
  /* 5737 */ ((uint32_t)0x0644b8d9 | ((uint32_t)(18) << 27)) /* 0.391777849 */,
  /* 5738 */ ((uint32_t)0x06451854 | ((uint32_t)(18) << 27)) /* 0.391868905 */,
  /* 5739 */ ((uint32_t)0x064577d0 | ((uint32_t)(18) << 27)) /* 0.391959966 */,
  /* 5740 */ ((uint32_t)0x0645d74d | ((uint32_t)(18) << 27)) /* 0.392051032 */,
  /* 5741 */ ((uint32_t)0x064636cc | ((uint32_t)(18) << 27)) /* 0.392142103 */,
  /* 5742 */ ((uint32_t)0x0646964c | ((uint32_t)(18) << 27)) /* 0.392233180 */,
  /* 5743 */ ((uint32_t)0x0646f5ce | ((uint32_t)(18) << 27)) /* 0.392324262 */,

  /* 5744 */ ((uint32_t)0x06475551 | ((uint32_t)(18) << 27)) /* 0.392415349 */,
  /* 5745 */ ((uint32_t)0x0647b4d5 | ((uint32_t)(18) << 27)) /* 0.392506442 */,
  /* 5746 */ ((uint32_t)0x0648145b | ((uint32_t)(18) << 27)) /* 0.392597540 */,
  /* 5747 */ ((uint32_t)0x064873e3 | ((uint32_t)(18) << 27)) /* 0.392688643 */,
  /* 5748 */ ((uint32_t)0x0648d36b | ((uint32_t)(18) << 27)) /* 0.392779751 */,
  /* 5749 */ ((uint32_t)0x064932f6 | ((uint32_t)(18) << 27)) /* 0.392870865 */,
  /* 5750 */ ((uint32_t)0x06499281 | ((uint32_t)(18) << 27)) /* 0.392961984 */,
  /* 5751 */ ((uint32_t)0x0649f20e | ((uint32_t)(18) << 27)) /* 0.393053108 */,
  /* 5752 */ ((uint32_t)0x064a519c | ((uint32_t)(18) << 27)) /* 0.393144238 */,
  /* 5753 */ ((uint32_t)0x064ab12c | ((uint32_t)(18) << 27)) /* 0.393235372 */,
  /* 5754 */ ((uint32_t)0x064b10be | ((uint32_t)(18) << 27)) /* 0.393326513 */,
  /* 5755 */ ((uint32_t)0x064b7050 | ((uint32_t)(18) << 27)) /* 0.393417658 */,
  /* 5756 */ ((uint32_t)0x064bcfe4 | ((uint32_t)(18) << 27)) /* 0.393508809 */,
  /* 5757 */ ((uint32_t)0x064c2f7a | ((uint32_t)(18) << 27)) /* 0.393599965 */,
  /* 5758 */ ((uint32_t)0x064c8f11 | ((uint32_t)(18) << 27)) /* 0.393691126 */,
  /* 5759 */ ((uint32_t)0x064ceea9 | ((uint32_t)(18) << 27)) /* 0.393782292 */,

  /* 5760 */ ((uint32_t)0x064d4e43 | ((uint32_t)(18) << 27)) /* 0.393873464 */,
  /* 5761 */ ((uint32_t)0x064dadde | ((uint32_t)(18) << 27)) /* 0.393964641 */,
  /* 5762 */ ((uint32_t)0x064e0d7a | ((uint32_t)(18) << 27)) /* 0.394055823 */,
  /* 5763 */ ((uint32_t)0x064e6d18 | ((uint32_t)(18) << 27)) /* 0.394147011 */,
  /* 5764 */ ((uint32_t)0x064eccb8 | ((uint32_t)(18) << 27)) /* 0.394238204 */,
  /* 5765 */ ((uint32_t)0x064f2c59 | ((uint32_t)(18) << 27)) /* 0.394329402 */,
  /* 5766 */ ((uint32_t)0x064f8bfb | ((uint32_t)(18) << 27)) /* 0.394420605 */,
  /* 5767 */ ((uint32_t)0x064feb9e | ((uint32_t)(18) << 27)) /* 0.394511814 */,
  /* 5768 */ ((uint32_t)0x06504b44 | ((uint32_t)(18) << 27)) /* 0.394603028 */,
  /* 5769 */ ((uint32_t)0x0650aaea | ((uint32_t)(18) << 27)) /* 0.394694247 */,
  /* 5770 */ ((uint32_t)0x06510a92 | ((uint32_t)(18) << 27)) /* 0.394785472 */,
  /* 5771 */ ((uint32_t)0x06516a3b | ((uint32_t)(18) << 27)) /* 0.394876702 */,
  /* 5772 */ ((uint32_t)0x0651c9e6 | ((uint32_t)(18) << 27)) /* 0.394967937 */,
  /* 5773 */ ((uint32_t)0x06522992 | ((uint32_t)(18) << 27)) /* 0.395059177 */,
  /* 5774 */ ((uint32_t)0x06528940 | ((uint32_t)(18) << 27)) /* 0.395150423 */,
  /* 5775 */ ((uint32_t)0x0652e8ef | ((uint32_t)(18) << 27)) /* 0.395241673 */,

  /* 5776 */ ((uint32_t)0x0653489f | ((uint32_t)(18) << 27)) /* 0.395332930 */,
  /* 5777 */ ((uint32_t)0x0653a851 | ((uint32_t)(18) << 27)) /* 0.395424191 */,
  /* 5778 */ ((uint32_t)0x06540804 | ((uint32_t)(18) << 27)) /* 0.395515458 */,
  /* 5779 */ ((uint32_t)0x065467b9 | ((uint32_t)(18) << 27)) /* 0.395606730 */,
  /* 5780 */ ((uint32_t)0x0654c76f | ((uint32_t)(18) << 27)) /* 0.395698007 */,
  /* 5781 */ ((uint32_t)0x06552726 | ((uint32_t)(18) << 27)) /* 0.395789289 */,
  /* 5782 */ ((uint32_t)0x065586df | ((uint32_t)(18) << 27)) /* 0.395880577 */,
  /* 5783 */ ((uint32_t)0x0655e699 | ((uint32_t)(18) << 27)) /* 0.395971870 */,
  /* 5784 */ ((uint32_t)0x06564655 | ((uint32_t)(18) << 27)) /* 0.396063168 */,
  /* 5785 */ ((uint32_t)0x0656a612 | ((uint32_t)(18) << 27)) /* 0.396154472 */,
  /* 5786 */ ((uint32_t)0x065705d0 | ((uint32_t)(18) << 27)) /* 0.396245780 */,
  /* 5787 */ ((uint32_t)0x06576590 | ((uint32_t)(18) << 27)) /* 0.396337094 */,
  /* 5788 */ ((uint32_t)0x0657c552 | ((uint32_t)(18) << 27)) /* 0.396428414 */,
  /* 5789 */ ((uint32_t)0x06582514 | ((uint32_t)(18) << 27)) /* 0.396519738 */,
  /* 5790 */ ((uint32_t)0x065884d9 | ((uint32_t)(18) << 27)) /* 0.396611068 */,
  /* 5791 */ ((uint32_t)0x0658e49e | ((uint32_t)(18) << 27)) /* 0.396702403 */,

  /* 5792 */ ((uint32_t)0x06594465 | ((uint32_t)(18) << 27)) /* 0.396793743 */,
  /* 5793 */ ((uint32_t)0x0659a42e | ((uint32_t)(18) << 27)) /* 0.396885089 */,
  /* 5794 */ ((uint32_t)0x065a03f7 | ((uint32_t)(18) << 27)) /* 0.396976440 */,
  /* 5795 */ ((uint32_t)0x065a63c3 | ((uint32_t)(18) << 27)) /* 0.397067796 */,
  /* 5796 */ ((uint32_t)0x065ac38f | ((uint32_t)(18) << 27)) /* 0.397159157 */,
  /* 5797 */ ((uint32_t)0x065b235d | ((uint32_t)(18) << 27)) /* 0.397250524 */,
  /* 5798 */ ((uint32_t)0x065b832d | ((uint32_t)(18) << 27)) /* 0.397341896 */,
  /* 5799 */ ((uint32_t)0x065be2fe | ((uint32_t)(18) << 27)) /* 0.397433273 */,
  /* 5800 */ ((uint32_t)0x065c42d0 | ((uint32_t)(18) << 27)) /* 0.397524655 */,
  /* 5801 */ ((uint32_t)0x065ca2a3 | ((uint32_t)(18) << 27)) /* 0.397616043 */,
  /* 5802 */ ((uint32_t)0x065d0279 | ((uint32_t)(18) << 27)) /* 0.397707436 */,
  /* 5803 */ ((uint32_t)0x065d624f | ((uint32_t)(18) << 27)) /* 0.397798834 */,
  /* 5804 */ ((uint32_t)0x065dc227 | ((uint32_t)(18) << 27)) /* 0.397890237 */,
  /* 5805 */ ((uint32_t)0x065e2200 | ((uint32_t)(18) << 27)) /* 0.397981646 */,
  /* 5806 */ ((uint32_t)0x065e81db | ((uint32_t)(18) << 27)) /* 0.398073059 */,
  /* 5807 */ ((uint32_t)0x065ee1b7 | ((uint32_t)(18) << 27)) /* 0.398164479 */,

  /* 5808 */ ((uint32_t)0x065f4195 | ((uint32_t)(18) << 27)) /* 0.398255903 */,
  /* 5809 */ ((uint32_t)0x065fa174 | ((uint32_t)(18) << 27)) /* 0.398347333 */,
  /* 5810 */ ((uint32_t)0x06600154 | ((uint32_t)(18) << 27)) /* 0.398438767 */,
  /* 5811 */ ((uint32_t)0x06606136 | ((uint32_t)(18) << 27)) /* 0.398530207 */,
  /* 5812 */ ((uint32_t)0x0660c119 | ((uint32_t)(18) << 27)) /* 0.398621653 */,
  /* 5813 */ ((uint32_t)0x066120fd | ((uint32_t)(18) << 27)) /* 0.398713103 */,
  /* 5814 */ ((uint32_t)0x066180e3 | ((uint32_t)(18) << 27)) /* 0.398804559 */,
  /* 5815 */ ((uint32_t)0x0661e0cb | ((uint32_t)(18) << 27)) /* 0.398896020 */,
  /* 5816 */ ((uint32_t)0x066240b4 | ((uint32_t)(18) << 27)) /* 0.398987487 */,
  /* 5817 */ ((uint32_t)0x0662a09e | ((uint32_t)(18) << 27)) /* 0.399078958 */,
  /* 5818 */ ((uint32_t)0x06630089 | ((uint32_t)(18) << 27)) /* 0.399170435 */,
  /* 5819 */ ((uint32_t)0x06636077 | ((uint32_t)(18) << 27)) /* 0.399261917 */,
  /* 5820 */ ((uint32_t)0x0663c065 | ((uint32_t)(18) << 27)) /* 0.399353404 */,
  /* 5821 */ ((uint32_t)0x06642055 | ((uint32_t)(18) << 27)) /* 0.399444897 */,
  /* 5822 */ ((uint32_t)0x06648046 | ((uint32_t)(18) << 27)) /* 0.399536395 */,
  /* 5823 */ ((uint32_t)0x0664e039 | ((uint32_t)(18) << 27)) /* 0.399627898 */,

  /* 5824 */ ((uint32_t)0x0665402d | ((uint32_t)(18) << 27)) /* 0.399719406 */,
  /* 5825 */ ((uint32_t)0x0665a022 | ((uint32_t)(18) << 27)) /* 0.399810919 */,
  /* 5826 */ ((uint32_t)0x06660019 | ((uint32_t)(18) << 27)) /* 0.399902438 */,
  /* 5827 */ ((uint32_t)0x06666011 | ((uint32_t)(18) << 27)) /* 0.399993962 */,
  /* 5828 */ ((uint32_t)0x0666c00b | ((uint32_t)(18) << 27)) /* 0.400085491 */,
  /* 5829 */ ((uint32_t)0x06672006 | ((uint32_t)(18) << 27)) /* 0.400177026 */,
  /* 5830 */ ((uint32_t)0x06678003 | ((uint32_t)(18) << 27)) /* 0.400268565 */,
  /* 5831 */ ((uint32_t)0x0667e000 | ((uint32_t)(18) << 27)) /* 0.400360110 */,
  /* 5832 */ ((uint32_t)0x06684000 | ((uint32_t)(18) << 27)) /* 0.400451660 */,
  /* 5833 */ ((uint32_t)0x0668a000 | ((uint32_t)(18) << 27)) /* 0.400543216 */,
  /* 5834 */ ((uint32_t)0x06690003 | ((uint32_t)(18) << 27)) /* 0.400634776 */,
  /* 5835 */ ((uint32_t)0x06696006 | ((uint32_t)(18) << 27)) /* 0.400726342 */,
  /* 5836 */ ((uint32_t)0x0669c00b | ((uint32_t)(18) << 27)) /* 0.400817913 */,
  /* 5837 */ ((uint32_t)0x066a2011 | ((uint32_t)(18) << 27)) /* 0.400909489 */,
  /* 5838 */ ((uint32_t)0x066a8019 | ((uint32_t)(18) << 27)) /* 0.401001071 */,
  /* 5839 */ ((uint32_t)0x066ae022 | ((uint32_t)(18) << 27)) /* 0.401092657 */,

  /* 5840 */ ((uint32_t)0x066b402d | ((uint32_t)(18) << 27)) /* 0.401184249 */,
  /* 5841 */ ((uint32_t)0x066ba039 | ((uint32_t)(18) << 27)) /* 0.401275847 */,
  /* 5842 */ ((uint32_t)0x066c0046 | ((uint32_t)(18) << 27)) /* 0.401367449 */,
  /* 5843 */ ((uint32_t)0x066c6055 | ((uint32_t)(18) << 27)) /* 0.401459057 */,
  /* 5844 */ ((uint32_t)0x066cc065 | ((uint32_t)(18) << 27)) /* 0.401550670 */,
  /* 5845 */ ((uint32_t)0x066d2076 | ((uint32_t)(18) << 27)) /* 0.401642288 */,
  /* 5846 */ ((uint32_t)0x066d8089 | ((uint32_t)(18) << 27)) /* 0.401733911 */,
  /* 5847 */ ((uint32_t)0x066de09e | ((uint32_t)(18) << 27)) /* 0.401825540 */,
  /* 5848 */ ((uint32_t)0x066e40b3 | ((uint32_t)(18) << 27)) /* 0.401917173 */,
  /* 5849 */ ((uint32_t)0x066ea0cb | ((uint32_t)(18) << 27)) /* 0.402008812 */,
  /* 5850 */ ((uint32_t)0x066f00e3 | ((uint32_t)(18) << 27)) /* 0.402100457 */,
  /* 5851 */ ((uint32_t)0x066f60fd | ((uint32_t)(18) << 27)) /* 0.402192106 */,
  /* 5852 */ ((uint32_t)0x066fc118 | ((uint32_t)(18) << 27)) /* 0.402283761 */,
  /* 5853 */ ((uint32_t)0x06702135 | ((uint32_t)(18) << 27)) /* 0.402375420 */,
  /* 5854 */ ((uint32_t)0x06708153 | ((uint32_t)(18) << 27)) /* 0.402467086 */,
  /* 5855 */ ((uint32_t)0x0670e173 | ((uint32_t)(18) << 27)) /* 0.402558756 */,

  /* 5856 */ ((uint32_t)0x06714194 | ((uint32_t)(18) << 27)) /* 0.402650431 */,
  /* 5857 */ ((uint32_t)0x0671a1b6 | ((uint32_t)(18) << 27)) /* 0.402742112 */,
  /* 5858 */ ((uint32_t)0x067201da | ((uint32_t)(18) << 27)) /* 0.402833798 */,
  /* 5859 */ ((uint32_t)0x067261ff | ((uint32_t)(18) << 27)) /* 0.402925489 */,
  /* 5860 */ ((uint32_t)0x0672c226 | ((uint32_t)(18) << 27)) /* 0.403017186 */,
  /* 5861 */ ((uint32_t)0x0673224e | ((uint32_t)(18) << 27)) /* 0.403108887 */,
  /* 5862 */ ((uint32_t)0x06738277 | ((uint32_t)(18) << 27)) /* 0.403200594 */,
  /* 5863 */ ((uint32_t)0x0673e2a2 | ((uint32_t)(18) << 27)) /* 0.403292306 */,
  /* 5864 */ ((uint32_t)0x067442ce | ((uint32_t)(18) << 27)) /* 0.403384024 */,
  /* 5865 */ ((uint32_t)0x0674a2fc | ((uint32_t)(18) << 27)) /* 0.403475746 */,
  /* 5866 */ ((uint32_t)0x0675032b | ((uint32_t)(18) << 27)) /* 0.403567474 */,
  /* 5867 */ ((uint32_t)0x0675635b | ((uint32_t)(18) << 27)) /* 0.403659207 */,
  /* 5868 */ ((uint32_t)0x0675c38d | ((uint32_t)(18) << 27)) /* 0.403750945 */,
  /* 5869 */ ((uint32_t)0x067623c0 | ((uint32_t)(18) << 27)) /* 0.403842688 */,
  /* 5870 */ ((uint32_t)0x067683f4 | ((uint32_t)(18) << 27)) /* 0.403934437 */,
  /* 5871 */ ((uint32_t)0x0676e42a | ((uint32_t)(18) << 27)) /* 0.404026190 */,

  /* 5872 */ ((uint32_t)0x06774462 | ((uint32_t)(18) << 27)) /* 0.404117949 */,
  /* 5873 */ ((uint32_t)0x0677a49b | ((uint32_t)(18) << 27)) /* 0.404209714 */,
  /* 5874 */ ((uint32_t)0x067804d5 | ((uint32_t)(18) << 27)) /* 0.404301483 */,
  /* 5875 */ ((uint32_t)0x06786510 | ((uint32_t)(18) << 27)) /* 0.404393258 */,
  /* 5876 */ ((uint32_t)0x0678c54d | ((uint32_t)(18) << 27)) /* 0.404485037 */,
  /* 5877 */ ((uint32_t)0x0679258c | ((uint32_t)(18) << 27)) /* 0.404576822 */,
  /* 5878 */ ((uint32_t)0x067985cb | ((uint32_t)(18) << 27)) /* 0.404668613 */,
  /* 5879 */ ((uint32_t)0x0679e60c | ((uint32_t)(18) << 27)) /* 0.404760408 */,
  /* 5880 */ ((uint32_t)0x067a464f | ((uint32_t)(18) << 27)) /* 0.404852209 */,
  /* 5881 */ ((uint32_t)0x067aa693 | ((uint32_t)(18) << 27)) /* 0.404944014 */,
  /* 5882 */ ((uint32_t)0x067b06d8 | ((uint32_t)(18) << 27)) /* 0.405035825 */,
  /* 5883 */ ((uint32_t)0x067b671f | ((uint32_t)(18) << 27)) /* 0.405127642 */,
  /* 5884 */ ((uint32_t)0x067bc767 | ((uint32_t)(18) << 27)) /* 0.405219463 */,
  /* 5885 */ ((uint32_t)0x067c27b1 | ((uint32_t)(18) << 27)) /* 0.405311290 */,
  /* 5886 */ ((uint32_t)0x067c87fc | ((uint32_t)(18) << 27)) /* 0.405403122 */,
  /* 5887 */ ((uint32_t)0x067ce848 | ((uint32_t)(18) << 27)) /* 0.405494959 */,

  /* 5888 */ ((uint32_t)0x067d4896 | ((uint32_t)(18) << 27)) /* 0.405586801 */,
  /* 5889 */ ((uint32_t)0x067da8e5 | ((uint32_t)(18) << 27)) /* 0.405678648 */,
  /* 5890 */ ((uint32_t)0x067e0935 | ((uint32_t)(18) << 27)) /* 0.405770501 */,
  /* 5891 */ ((uint32_t)0x067e6987 | ((uint32_t)(18) << 27)) /* 0.405862359 */,
  /* 5892 */ ((uint32_t)0x067ec9da | ((uint32_t)(18) << 27)) /* 0.405954222 */,
  /* 5893 */ ((uint32_t)0x067f2a2f | ((uint32_t)(18) << 27)) /* 0.406046090 */,
  /* 5894 */ ((uint32_t)0x067f8a85 | ((uint32_t)(18) << 27)) /* 0.406137963 */,
  /* 5895 */ ((uint32_t)0x067feadd | ((uint32_t)(18) << 27)) /* 0.406229842 */,
  /* 5896 */ ((uint32_t)0x06804b36 | ((uint32_t)(18) << 27)) /* 0.406321726 */,
  /* 5897 */ ((uint32_t)0x0680ab90 | ((uint32_t)(18) << 27)) /* 0.406413615 */,
  /* 5898 */ ((uint32_t)0x06810beb | ((uint32_t)(18) << 27)) /* 0.406505509 */,
  /* 5899 */ ((uint32_t)0x06816c49 | ((uint32_t)(18) << 27)) /* 0.406597408 */,
  /* 5900 */ ((uint32_t)0x0681cca7 | ((uint32_t)(18) << 27)) /* 0.406689313 */,
  /* 5901 */ ((uint32_t)0x06822d07 | ((uint32_t)(18) << 27)) /* 0.406781223 */,
  /* 5902 */ ((uint32_t)0x06828d68 | ((uint32_t)(18) << 27)) /* 0.406873138 */,
  /* 5903 */ ((uint32_t)0x0682edcb | ((uint32_t)(18) << 27)) /* 0.406965058 */,

  /* 5904 */ ((uint32_t)0x06834e2f | ((uint32_t)(18) << 27)) /* 0.407056983 */,
  /* 5905 */ ((uint32_t)0x0683ae94 | ((uint32_t)(18) << 27)) /* 0.407148914 */,
  /* 5906 */ ((uint32_t)0x06840efb | ((uint32_t)(18) << 27)) /* 0.407240850 */,
  /* 5907 */ ((uint32_t)0x06846f63 | ((uint32_t)(18) << 27)) /* 0.407332791 */,
  /* 5908 */ ((uint32_t)0x0684cfcd | ((uint32_t)(18) << 27)) /* 0.407424737 */,
  /* 5909 */ ((uint32_t)0x06853038 | ((uint32_t)(18) << 27)) /* 0.407516688 */,
  /* 5910 */ ((uint32_t)0x068590a4 | ((uint32_t)(18) << 27)) /* 0.407608645 */,
  /* 5911 */ ((uint32_t)0x0685f112 | ((uint32_t)(18) << 27)) /* 0.407700606 */,
  /* 5912 */ ((uint32_t)0x06865181 | ((uint32_t)(18) << 27)) /* 0.407792573 */,
  /* 5913 */ ((uint32_t)0x0686b1f2 | ((uint32_t)(18) << 27)) /* 0.407884545 */,
  /* 5914 */ ((uint32_t)0x06871264 | ((uint32_t)(18) << 27)) /* 0.407976522 */,
  /* 5915 */ ((uint32_t)0x068772d7 | ((uint32_t)(18) << 27)) /* 0.408068505 */,
  /* 5916 */ ((uint32_t)0x0687d34c | ((uint32_t)(18) << 27)) /* 0.408160492 */,
  /* 5917 */ ((uint32_t)0x068833c2 | ((uint32_t)(18) << 27)) /* 0.408252485 */,
  /* 5918 */ ((uint32_t)0x06889439 | ((uint32_t)(18) << 27)) /* 0.408344483 */,
  /* 5919 */ ((uint32_t)0x0688f4b2 | ((uint32_t)(18) << 27)) /* 0.408436486 */,

  /* 5920 */ ((uint32_t)0x0689552c | ((uint32_t)(18) << 27)) /* 0.408528495 */,
  /* 5921 */ ((uint32_t)0x0689b5a8 | ((uint32_t)(18) << 27)) /* 0.408620508 */,
  /* 5922 */ ((uint32_t)0x068a1625 | ((uint32_t)(18) << 27)) /* 0.408712527 */,
  /* 5923 */ ((uint32_t)0x068a76a4 | ((uint32_t)(18) << 27)) /* 0.408804551 */,
  /* 5924 */ ((uint32_t)0x068ad724 | ((uint32_t)(18) << 27)) /* 0.408896580 */,
  /* 5925 */ ((uint32_t)0x068b37a5 | ((uint32_t)(18) << 27)) /* 0.408988614 */,
  /* 5926 */ ((uint32_t)0x068b9827 | ((uint32_t)(18) << 27)) /* 0.409080653 */,
  /* 5927 */ ((uint32_t)0x068bf8ac | ((uint32_t)(18) << 27)) /* 0.409172698 */,
  /* 5928 */ ((uint32_t)0x068c5931 | ((uint32_t)(18) << 27)) /* 0.409264748 */,
  /* 5929 */ ((uint32_t)0x068cb9b8 | ((uint32_t)(18) << 27)) /* 0.409356803 */,
  /* 5930 */ ((uint32_t)0x068d1a40 | ((uint32_t)(18) << 27)) /* 0.409448863 */,
  /* 5931 */ ((uint32_t)0x068d7aca | ((uint32_t)(18) << 27)) /* 0.409540928 */,
  /* 5932 */ ((uint32_t)0x068ddb54 | ((uint32_t)(18) << 27)) /* 0.409632999 */,
  /* 5933 */ ((uint32_t)0x068e3be1 | ((uint32_t)(18) << 27)) /* 0.409725074 */,
  /* 5934 */ ((uint32_t)0x068e9c6f | ((uint32_t)(18) << 27)) /* 0.409817155 */,
  /* 5935 */ ((uint32_t)0x068efcfe | ((uint32_t)(18) << 27)) /* 0.409909241 */,

  /* 5936 */ ((uint32_t)0x068f5d8e | ((uint32_t)(18) << 27)) /* 0.410001332 */,
  /* 5937 */ ((uint32_t)0x068fbe20 | ((uint32_t)(18) << 27)) /* 0.410093428 */,
  /* 5938 */ ((uint32_t)0x06901eb4 | ((uint32_t)(18) << 27)) /* 0.410185530 */,
  /* 5939 */ ((uint32_t)0x06907f48 | ((uint32_t)(18) << 27)) /* 0.410277637 */,
  /* 5940 */ ((uint32_t)0x0690dfde | ((uint32_t)(18) << 27)) /* 0.410369748 */,
  /* 5941 */ ((uint32_t)0x06914076 | ((uint32_t)(18) << 27)) /* 0.410461865 */,
  /* 5942 */ ((uint32_t)0x0691a10f | ((uint32_t)(18) << 27)) /* 0.410553988 */,
  /* 5943 */ ((uint32_t)0x069201a9 | ((uint32_t)(18) << 27)) /* 0.410646115 */,
  /* 5944 */ ((uint32_t)0x06926245 | ((uint32_t)(18) << 27)) /* 0.410738247 */,
  /* 5945 */ ((uint32_t)0x0692c2e2 | ((uint32_t)(18) << 27)) /* 0.410830385 */,
  /* 5946 */ ((uint32_t)0x06932380 | ((uint32_t)(18) << 27)) /* 0.410922528 */,
  /* 5947 */ ((uint32_t)0x06938420 | ((uint32_t)(18) << 27)) /* 0.411014676 */,
  /* 5948 */ ((uint32_t)0x0693e4c1 | ((uint32_t)(18) << 27)) /* 0.411106829 */,
  /* 5949 */ ((uint32_t)0x06944563 | ((uint32_t)(18) << 27)) /* 0.411198987 */,
  /* 5950 */ ((uint32_t)0x0694a607 | ((uint32_t)(18) << 27)) /* 0.411291151 */,
  /* 5951 */ ((uint32_t)0x069506ad | ((uint32_t)(18) << 27)) /* 0.411383320 */,

  /* 5952 */ ((uint32_t)0x06956753 | ((uint32_t)(18) << 27)) /* 0.411475493 */,
  /* 5953 */ ((uint32_t)0x0695c7fc | ((uint32_t)(18) << 27)) /* 0.411567672 */,
  /* 5954 */ ((uint32_t)0x069628a5 | ((uint32_t)(18) << 27)) /* 0.411659857 */,
  /* 5955 */ ((uint32_t)0x06968950 | ((uint32_t)(18) << 27)) /* 0.411752046 */,
  /* 5956 */ ((uint32_t)0x0696e9fc | ((uint32_t)(18) << 27)) /* 0.411844240 */,
  /* 5957 */ ((uint32_t)0x06974aaa | ((uint32_t)(18) << 27)) /* 0.411936440 */,
  /* 5958 */ ((uint32_t)0x0697ab59 | ((uint32_t)(18) << 27)) /* 0.412028645 */,
  /* 5959 */ ((uint32_t)0x06980c09 | ((uint32_t)(18) << 27)) /* 0.412120855 */,
  /* 5960 */ ((uint32_t)0x06986cbb | ((uint32_t)(18) << 27)) /* 0.412213070 */,
  /* 5961 */ ((uint32_t)0x0698cd6e | ((uint32_t)(18) << 27)) /* 0.412305290 */,
  /* 5962 */ ((uint32_t)0x06992e23 | ((uint32_t)(18) << 27)) /* 0.412397516 */,
  /* 5963 */ ((uint32_t)0x06998ed9 | ((uint32_t)(18) << 27)) /* 0.412489746 */,
  /* 5964 */ ((uint32_t)0x0699ef90 | ((uint32_t)(18) << 27)) /* 0.412581982 */,
  /* 5965 */ ((uint32_t)0x069a5049 | ((uint32_t)(18) << 27)) /* 0.412674223 */,
  /* 5966 */ ((uint32_t)0x069ab103 | ((uint32_t)(18) << 27)) /* 0.412766469 */,
  /* 5967 */ ((uint32_t)0x069b11bf | ((uint32_t)(18) << 27)) /* 0.412858720 */,

  /* 5968 */ ((uint32_t)0x069b727b | ((uint32_t)(18) << 27)) /* 0.412950976 */,
  /* 5969 */ ((uint32_t)0x069bd33a | ((uint32_t)(18) << 27)) /* 0.413043238 */,
  /* 5970 */ ((uint32_t)0x069c33f9 | ((uint32_t)(18) << 27)) /* 0.413135505 */,
  /* 5971 */ ((uint32_t)0x069c94ba | ((uint32_t)(18) << 27)) /* 0.413227776 */,
  /* 5972 */ ((uint32_t)0x069cf57d | ((uint32_t)(18) << 27)) /* 0.413320053 */,
  /* 5973 */ ((uint32_t)0x069d5641 | ((uint32_t)(18) << 27)) /* 0.413412335 */,
  /* 5974 */ ((uint32_t)0x069db706 | ((uint32_t)(18) << 27)) /* 0.413504623 */,
  /* 5975 */ ((uint32_t)0x069e17cc | ((uint32_t)(18) << 27)) /* 0.413596915 */,
  /* 5976 */ ((uint32_t)0x069e7894 | ((uint32_t)(18) << 27)) /* 0.413689213 */,
  /* 5977 */ ((uint32_t)0x069ed95e | ((uint32_t)(18) << 27)) /* 0.413781515 */,
  /* 5978 */ ((uint32_t)0x069f3a28 | ((uint32_t)(18) << 27)) /* 0.413873823 */,
  /* 5979 */ ((uint32_t)0x069f9af4 | ((uint32_t)(18) << 27)) /* 0.413966136 */,
  /* 5980 */ ((uint32_t)0x069ffbc2 | ((uint32_t)(18) << 27)) /* 0.414058454 */,
  /* 5981 */ ((uint32_t)0x06a05c91 | ((uint32_t)(18) << 27)) /* 0.414150778 */,
  /* 5982 */ ((uint32_t)0x06a0bd61 | ((uint32_t)(18) << 27)) /* 0.414243106 */,
  /* 5983 */ ((uint32_t)0x06a11e32 | ((uint32_t)(18) << 27)) /* 0.414335440 */,

  /* 5984 */ ((uint32_t)0x06a17f05 | ((uint32_t)(18) << 27)) /* 0.414427779 */,
  /* 5985 */ ((uint32_t)0x06a1dfda | ((uint32_t)(18) << 27)) /* 0.414520122 */,
  /* 5986 */ ((uint32_t)0x06a240b0 | ((uint32_t)(18) << 27)) /* 0.414612471 */,
  /* 5987 */ ((uint32_t)0x06a2a187 | ((uint32_t)(18) << 27)) /* 0.414704826 */,
  /* 5988 */ ((uint32_t)0x06a3025f | ((uint32_t)(18) << 27)) /* 0.414797185 */,
  /* 5989 */ ((uint32_t)0x06a36339 | ((uint32_t)(18) << 27)) /* 0.414889549 */,
  /* 5990 */ ((uint32_t)0x06a3c414 | ((uint32_t)(18) << 27)) /* 0.414981919 */,
  /* 5991 */ ((uint32_t)0x06a424f1 | ((uint32_t)(18) << 27)) /* 0.415074294 */,
  /* 5992 */ ((uint32_t)0x06a485cf | ((uint32_t)(18) << 27)) /* 0.415166674 */,
  /* 5993 */ ((uint32_t)0x06a4e6ae | ((uint32_t)(18) << 27)) /* 0.415259059 */,
  /* 5994 */ ((uint32_t)0x06a5478f | ((uint32_t)(18) << 27)) /* 0.415351449 */,
  /* 5995 */ ((uint32_t)0x06a5a871 | ((uint32_t)(18) << 27)) /* 0.415443844 */,
  /* 5996 */ ((uint32_t)0x06a60955 | ((uint32_t)(18) << 27)) /* 0.415536244 */,
  /* 5997 */ ((uint32_t)0x06a66a3a | ((uint32_t)(18) << 27)) /* 0.415628650 */,
  /* 5998 */ ((uint32_t)0x06a6cb20 | ((uint32_t)(18) << 27)) /* 0.415721061 */,
  /* 5999 */ ((uint32_t)0x06a72c08 | ((uint32_t)(18) << 27)) /* 0.415813476 */,

  /* 6000 */ ((uint32_t)0x06a78cf1 | ((uint32_t)(18) << 27)) /* 0.415905897 */,
  /* 6001 */ ((uint32_t)0x06a7eddb | ((uint32_t)(18) << 27)) /* 0.415998324 */,
  /* 6002 */ ((uint32_t)0x06a84ec7 | ((uint32_t)(18) << 27)) /* 0.416090755 */,
  /* 6003 */ ((uint32_t)0x06a8afb4 | ((uint32_t)(18) << 27)) /* 0.416183191 */,
  /* 6004 */ ((uint32_t)0x06a910a3 | ((uint32_t)(18) << 27)) /* 0.416275633 */,
  /* 6005 */ ((uint32_t)0x06a97193 | ((uint32_t)(18) << 27)) /* 0.416368079 */,
  /* 6006 */ ((uint32_t)0x06a9d284 | ((uint32_t)(18) << 27)) /* 0.416460531 */,
  /* 6007 */ ((uint32_t)0x06aa3377 | ((uint32_t)(18) << 27)) /* 0.416552988 */,
  /* 6008 */ ((uint32_t)0x06aa946b | ((uint32_t)(18) << 27)) /* 0.416645450 */,
  /* 6009 */ ((uint32_t)0x06aaf561 | ((uint32_t)(18) << 27)) /* 0.416737917 */,
  /* 6010 */ ((uint32_t)0x06ab5657 | ((uint32_t)(18) << 27)) /* 0.416830389 */,
  /* 6011 */ ((uint32_t)0x06abb750 | ((uint32_t)(18) << 27)) /* 0.416922867 */,
  /* 6012 */ ((uint32_t)0x06ac1849 | ((uint32_t)(18) << 27)) /* 0.417015349 */,
  /* 6013 */ ((uint32_t)0x06ac7944 | ((uint32_t)(18) << 27)) /* 0.417107837 */,
  /* 6014 */ ((uint32_t)0x06acda41 | ((uint32_t)(18) << 27)) /* 0.417200330 */,
  /* 6015 */ ((uint32_t)0x06ad3b3e | ((uint32_t)(18) << 27)) /* 0.417292828 */,

  /* 6016 */ ((uint32_t)0x06ad9c3d | ((uint32_t)(18) << 27)) /* 0.417385331 */,
  /* 6017 */ ((uint32_t)0x06adfd3e | ((uint32_t)(18) << 27)) /* 0.417477839 */,
  /* 6018 */ ((uint32_t)0x06ae5e40 | ((uint32_t)(18) << 27)) /* 0.417570352 */,
  /* 6019 */ ((uint32_t)0x06aebf43 | ((uint32_t)(18) << 27)) /* 0.417662871 */,
  /* 6020 */ ((uint32_t)0x06af2047 | ((uint32_t)(18) << 27)) /* 0.417755394 */,
  /* 6021 */ ((uint32_t)0x06af814d | ((uint32_t)(18) << 27)) /* 0.417847923 */,
  /* 6022 */ ((uint32_t)0x06afe255 | ((uint32_t)(18) << 27)) /* 0.417940457 */,
  /* 6023 */ ((uint32_t)0x06b0435e | ((uint32_t)(18) << 27)) /* 0.418032996 */,
  /* 6024 */ ((uint32_t)0x06b0a468 | ((uint32_t)(18) << 27)) /* 0.418125540 */,
  /* 6025 */ ((uint32_t)0x06b10573 | ((uint32_t)(18) << 27)) /* 0.418218089 */,
  /* 6026 */ ((uint32_t)0x06b16680 | ((uint32_t)(18) << 27)) /* 0.418310643 */,
  /* 6027 */ ((uint32_t)0x06b1c78e | ((uint32_t)(18) << 27)) /* 0.418403203 */,
  /* 6028 */ ((uint32_t)0x06b2289e | ((uint32_t)(18) << 27)) /* 0.418495767 */,
  /* 6029 */ ((uint32_t)0x06b289af | ((uint32_t)(18) << 27)) /* 0.418588337 */,
  /* 6030 */ ((uint32_t)0x06b2eac1 | ((uint32_t)(18) << 27)) /* 0.418680911 */,
  /* 6031 */ ((uint32_t)0x06b34bd5 | ((uint32_t)(18) << 27)) /* 0.418773491 */,

  /* 6032 */ ((uint32_t)0x06b3acea | ((uint32_t)(18) << 27)) /* 0.418866076 */,
  /* 6033 */ ((uint32_t)0x06b40e00 | ((uint32_t)(18) << 27)) /* 0.418958666 */,
  /* 6034 */ ((uint32_t)0x06b46f18 | ((uint32_t)(18) << 27)) /* 0.419051262 */,
  /* 6035 */ ((uint32_t)0x06b4d031 | ((uint32_t)(18) << 27)) /* 0.419143862 */,
  /* 6036 */ ((uint32_t)0x06b5314c | ((uint32_t)(18) << 27)) /* 0.419236467 */,
  /* 6037 */ ((uint32_t)0x06b59268 | ((uint32_t)(18) << 27)) /* 0.419329078 */,
  /* 6038 */ ((uint32_t)0x06b5f385 | ((uint32_t)(18) << 27)) /* 0.419421694 */,
  /* 6039 */ ((uint32_t)0x06b654a4 | ((uint32_t)(18) << 27)) /* 0.419514314 */,
  /* 6040 */ ((uint32_t)0x06b6b5c4 | ((uint32_t)(18) << 27)) /* 0.419606940 */,
  /* 6041 */ ((uint32_t)0x06b716e6 | ((uint32_t)(18) << 27)) /* 0.419699571 */,
  /* 6042 */ ((uint32_t)0x06b77808 | ((uint32_t)(18) << 27)) /* 0.419792208 */,
  /* 6043 */ ((uint32_t)0x06b7d92d | ((uint32_t)(18) << 27)) /* 0.419884849 */,
  /* 6044 */ ((uint32_t)0x06b83a52 | ((uint32_t)(18) << 27)) /* 0.419977495 */,
  /* 6045 */ ((uint32_t)0x06b89b79 | ((uint32_t)(18) << 27)) /* 0.420070147 */,
  /* 6046 */ ((uint32_t)0x06b8fca1 | ((uint32_t)(18) << 27)) /* 0.420162803 */,
  /* 6047 */ ((uint32_t)0x06b95dcb | ((uint32_t)(18) << 27)) /* 0.420255465 */,

  /* 6048 */ ((uint32_t)0x06b9bef6 | ((uint32_t)(18) << 27)) /* 0.420348132 */,
  /* 6049 */ ((uint32_t)0x06ba2023 | ((uint32_t)(18) << 27)) /* 0.420440803 */,
  /* 6050 */ ((uint32_t)0x06ba8150 | ((uint32_t)(18) << 27)) /* 0.420533481 */,
  /* 6051 */ ((uint32_t)0x06bae280 | ((uint32_t)(18) << 27)) /* 0.420626163 */,
  /* 6052 */ ((uint32_t)0x06bb43b0 | ((uint32_t)(18) << 27)) /* 0.420718850 */,
  /* 6053 */ ((uint32_t)0x06bba4e2 | ((uint32_t)(18) << 27)) /* 0.420811542 */,
  /* 6054 */ ((uint32_t)0x06bc0615 | ((uint32_t)(18) << 27)) /* 0.420904240 */,
  /* 6055 */ ((uint32_t)0x06bc674a | ((uint32_t)(18) << 27)) /* 0.420996942 */,
  /* 6056 */ ((uint32_t)0x06bcc880 | ((uint32_t)(18) << 27)) /* 0.421089650 */,
  /* 6057 */ ((uint32_t)0x06bd29b7 | ((uint32_t)(18) << 27)) /* 0.421182362 */,
  /* 6058 */ ((uint32_t)0x06bd8af0 | ((uint32_t)(18) << 27)) /* 0.421275080 */,
  /* 6059 */ ((uint32_t)0x06bdec2a | ((uint32_t)(18) << 27)) /* 0.421367803 */,
  /* 6060 */ ((uint32_t)0x06be4d66 | ((uint32_t)(18) << 27)) /* 0.421460531 */,
  /* 6061 */ ((uint32_t)0x06beaea3 | ((uint32_t)(18) << 27)) /* 0.421553264 */,
  /* 6062 */ ((uint32_t)0x06bf0fe1 | ((uint32_t)(18) << 27)) /* 0.421646003 */,
  /* 6063 */ ((uint32_t)0x06bf7120 | ((uint32_t)(18) << 27)) /* 0.421738746 */,

  /* 6064 */ ((uint32_t)0x06bfd261 | ((uint32_t)(18) << 27)) /* 0.421831494 */,
  /* 6065 */ ((uint32_t)0x06c033a4 | ((uint32_t)(18) << 27)) /* 0.421924248 */,
  /* 6066 */ ((uint32_t)0x06c094e7 | ((uint32_t)(18) << 27)) /* 0.422017007 */,
  /* 6067 */ ((uint32_t)0x06c0f62c | ((uint32_t)(18) << 27)) /* 0.422109770 */,
  /* 6068 */ ((uint32_t)0x06c15773 | ((uint32_t)(18) << 27)) /* 0.422202539 */,
  /* 6069 */ ((uint32_t)0x06c1b8bb | ((uint32_t)(18) << 27)) /* 0.422295313 */,
  /* 6070 */ ((uint32_t)0x06c21a04 | ((uint32_t)(18) << 27)) /* 0.422388092 */,
  /* 6071 */ ((uint32_t)0x06c27b4e | ((uint32_t)(18) << 27)) /* 0.422480876 */,
  /* 6072 */ ((uint32_t)0x06c2dc9a | ((uint32_t)(18) << 27)) /* 0.422573665 */,
  /* 6073 */ ((uint32_t)0x06c33de8 | ((uint32_t)(18) << 27)) /* 0.422666460 */,
  /* 6074 */ ((uint32_t)0x06c39f36 | ((uint32_t)(18) << 27)) /* 0.422759259 */,
  /* 6075 */ ((uint32_t)0x06c40086 | ((uint32_t)(18) << 27)) /* 0.422852064 */,
  /* 6076 */ ((uint32_t)0x06c461d8 | ((uint32_t)(18) << 27)) /* 0.422944873 */,
  /* 6077 */ ((uint32_t)0x06c4c32a | ((uint32_t)(18) << 27)) /* 0.423037688 */,
  /* 6078 */ ((uint32_t)0x06c5247f | ((uint32_t)(18) << 27)) /* 0.423130508 */,
  /* 6079 */ ((uint32_t)0x06c585d4 | ((uint32_t)(18) << 27)) /* 0.423223333 */,

  /* 6080 */ ((uint32_t)0x06c5e72b | ((uint32_t)(18) << 27)) /* 0.423316162 */,
  /* 6081 */ ((uint32_t)0x06c64883 | ((uint32_t)(18) << 27)) /* 0.423408997 */,
  /* 6082 */ ((uint32_t)0x06c6a9dd | ((uint32_t)(18) << 27)) /* 0.423501838 */,
  /* 6083 */ ((uint32_t)0x06c70b38 | ((uint32_t)(18) << 27)) /* 0.423594683 */,
  /* 6084 */ ((uint32_t)0x06c76c94 | ((uint32_t)(18) << 27)) /* 0.423687533 */,
  /* 6085 */ ((uint32_t)0x06c7cdf2 | ((uint32_t)(18) << 27)) /* 0.423780389 */,
  /* 6086 */ ((uint32_t)0x06c82f51 | ((uint32_t)(18) << 27)) /* 0.423873249 */,
  /* 6087 */ ((uint32_t)0x06c890b1 | ((uint32_t)(18) << 27)) /* 0.423966115 */,
  /* 6088 */ ((uint32_t)0x06c8f213 | ((uint32_t)(18) << 27)) /* 0.424058985 */,
  /* 6089 */ ((uint32_t)0x06c95376 | ((uint32_t)(18) << 27)) /* 0.424151861 */,
  /* 6090 */ ((uint32_t)0x06c9b4da | ((uint32_t)(18) << 27)) /* 0.424244742 */,
  /* 6091 */ ((uint32_t)0x06ca1640 | ((uint32_t)(18) << 27)) /* 0.424337628 */,
  /* 6092 */ ((uint32_t)0x06ca77a8 | ((uint32_t)(18) << 27)) /* 0.424430519 */,
  /* 6093 */ ((uint32_t)0x06cad910 | ((uint32_t)(18) << 27)) /* 0.424523415 */,
  /* 6094 */ ((uint32_t)0x06cb3a7a | ((uint32_t)(18) << 27)) /* 0.424616316 */,
  /* 6095 */ ((uint32_t)0x06cb9be5 | ((uint32_t)(18) << 27)) /* 0.424709222 */,

  /* 6096 */ ((uint32_t)0x06cbfd52 | ((uint32_t)(18) << 27)) /* 0.424802133 */,
  /* 6097 */ ((uint32_t)0x06cc5ec0 | ((uint32_t)(18) << 27)) /* 0.424895050 */,
  /* 6098 */ ((uint32_t)0x06ccc030 | ((uint32_t)(18) << 27)) /* 0.424987971 */,
  /* 6099 */ ((uint32_t)0x06cd21a0 | ((uint32_t)(18) << 27)) /* 0.425080898 */,
  /* 6100 */ ((uint32_t)0x06cd8313 | ((uint32_t)(18) << 27)) /* 0.425173829 */,
  /* 6101 */ ((uint32_t)0x06cde486 | ((uint32_t)(18) << 27)) /* 0.425266766 */,
  /* 6102 */ ((uint32_t)0x06ce45fb | ((uint32_t)(18) << 27)) /* 0.425359708 */,
  /* 6103 */ ((uint32_t)0x06cea771 | ((uint32_t)(18) << 27)) /* 0.425452655 */,
  /* 6104 */ ((uint32_t)0x06cf08e9 | ((uint32_t)(18) << 27)) /* 0.425545607 */,
  /* 6105 */ ((uint32_t)0x06cf6a62 | ((uint32_t)(18) << 27)) /* 0.425638564 */,
  /* 6106 */ ((uint32_t)0x06cfcbdc | ((uint32_t)(18) << 27)) /* 0.425731526 */,
  /* 6107 */ ((uint32_t)0x06d02d58 | ((uint32_t)(18) << 27)) /* 0.425824493 */,
  /* 6108 */ ((uint32_t)0x06d08ed5 | ((uint32_t)(18) << 27)) /* 0.425917465 */,
  /* 6109 */ ((uint32_t)0x06d0f053 | ((uint32_t)(18) << 27)) /* 0.426010443 */,
  /* 6110 */ ((uint32_t)0x06d151d3 | ((uint32_t)(18) << 27)) /* 0.426103425 */,
  /* 6111 */ ((uint32_t)0x06d1b354 | ((uint32_t)(18) << 27)) /* 0.426196412 */,

  /* 6112 */ ((uint32_t)0x06d214d7 | ((uint32_t)(18) << 27)) /* 0.426289405 */,
  /* 6113 */ ((uint32_t)0x06d2765a | ((uint32_t)(18) << 27)) /* 0.426382403 */,
  /* 6114 */ ((uint32_t)0x06d2d7e0 | ((uint32_t)(18) << 27)) /* 0.426475405 */,
  /* 6115 */ ((uint32_t)0x06d33966 | ((uint32_t)(18) << 27)) /* 0.426568413 */,
  /* 6116 */ ((uint32_t)0x06d39aee | ((uint32_t)(18) << 27)) /* 0.426661426 */,
  /* 6117 */ ((uint32_t)0x06d3fc77 | ((uint32_t)(18) << 27)) /* 0.426754444 */,
  /* 6118 */ ((uint32_t)0x06d45e02 | ((uint32_t)(18) << 27)) /* 0.426847467 */,
  /* 6119 */ ((uint32_t)0x06d4bf8e | ((uint32_t)(18) << 27)) /* 0.426940495 */,
  /* 6120 */ ((uint32_t)0x06d5211c | ((uint32_t)(18) << 27)) /* 0.427033528 */,
  /* 6121 */ ((uint32_t)0x06d582aa | ((uint32_t)(18) << 27)) /* 0.427126566 */,
  /* 6122 */ ((uint32_t)0x06d5e43a | ((uint32_t)(18) << 27)) /* 0.427219609 */,
  /* 6123 */ ((uint32_t)0x06d645cc | ((uint32_t)(18) << 27)) /* 0.427312657 */,
  /* 6124 */ ((uint32_t)0x06d6a75f | ((uint32_t)(18) << 27)) /* 0.427405711 */,
  /* 6125 */ ((uint32_t)0x06d708f3 | ((uint32_t)(18) << 27)) /* 0.427498769 */,
  /* 6126 */ ((uint32_t)0x06d76a88 | ((uint32_t)(18) << 27)) /* 0.427591833 */,
  /* 6127 */ ((uint32_t)0x06d7cc1f | ((uint32_t)(18) << 27)) /* 0.427684901 */,

  /* 6128 */ ((uint32_t)0x06d82db8 | ((uint32_t)(18) << 27)) /* 0.427777975 */,
  /* 6129 */ ((uint32_t)0x06d88f51 | ((uint32_t)(18) << 27)) /* 0.427871054 */,
  /* 6130 */ ((uint32_t)0x06d8f0ec | ((uint32_t)(18) << 27)) /* 0.427964137 */,
  /* 6131 */ ((uint32_t)0x06d95288 | ((uint32_t)(18) << 27)) /* 0.428057226 */,
  /* 6132 */ ((uint32_t)0x06d9b426 | ((uint32_t)(18) << 27)) /* 0.428150320 */,
  /* 6133 */ ((uint32_t)0x06da15c5 | ((uint32_t)(18) << 27)) /* 0.428243419 */,
  /* 6134 */ ((uint32_t)0x06da7766 | ((uint32_t)(18) << 27)) /* 0.428336523 */,
  /* 6135 */ ((uint32_t)0x06dad907 | ((uint32_t)(18) << 27)) /* 0.428429632 */,
  /* 6136 */ ((uint32_t)0x06db3aaa | ((uint32_t)(18) << 27)) /* 0.428522746 */,
  /* 6137 */ ((uint32_t)0x06db9c4f | ((uint32_t)(18) << 27)) /* 0.428615865 */,
  /* 6138 */ ((uint32_t)0x06dbfdf5 | ((uint32_t)(18) << 27)) /* 0.428708989 */,
  /* 6139 */ ((uint32_t)0x06dc5f9c | ((uint32_t)(18) << 27)) /* 0.428802119 */,
  /* 6140 */ ((uint32_t)0x06dcc145 | ((uint32_t)(18) << 27)) /* 0.428895253 */,
  /* 6141 */ ((uint32_t)0x06dd22ee | ((uint32_t)(18) << 27)) /* 0.428988392 */,
  /* 6142 */ ((uint32_t)0x06dd849a | ((uint32_t)(18) << 27)) /* 0.429081537 */,
  /* 6143 */ ((uint32_t)0x06dde646 | ((uint32_t)(18) << 27)) /* 0.429174686 */,

  /* 6144 */ ((uint32_t)0x06de47f4 | ((uint32_t)(18) << 27)) /* 0.429267841 */,
  /* 6145 */ ((uint32_t)0x06dea9a4 | ((uint32_t)(18) << 27)) /* 0.429361001 */,
  /* 6146 */ ((uint32_t)0x06df0b54 | ((uint32_t)(18) << 27)) /* 0.429454165 */,
  /* 6147 */ ((uint32_t)0x06df6d06 | ((uint32_t)(18) << 27)) /* 0.429547335 */,
  /* 6148 */ ((uint32_t)0x06dfceba | ((uint32_t)(18) << 27)) /* 0.429640510 */,
  /* 6149 */ ((uint32_t)0x06e0306f | ((uint32_t)(18) << 27)) /* 0.429733690 */,
  /* 6150 */ ((uint32_t)0x06e09225 | ((uint32_t)(18) << 27)) /* 0.429826874 */,
  /* 6151 */ ((uint32_t)0x06e0f3dc | ((uint32_t)(18) << 27)) /* 0.429920064 */,
  /* 6152 */ ((uint32_t)0x06e15595 | ((uint32_t)(18) << 27)) /* 0.430013259 */,
  /* 6153 */ ((uint32_t)0x06e1b74f | ((uint32_t)(18) << 27)) /* 0.430106459 */,
  /* 6154 */ ((uint32_t)0x06e2190b | ((uint32_t)(18) << 27)) /* 0.430199664 */,
  /* 6155 */ ((uint32_t)0x06e27ac8 | ((uint32_t)(18) << 27)) /* 0.430292875 */,
  /* 6156 */ ((uint32_t)0x06e2dc86 | ((uint32_t)(18) << 27)) /* 0.430386090 */,
  /* 6157 */ ((uint32_t)0x06e33e46 | ((uint32_t)(18) << 27)) /* 0.430479310 */,
  /* 6158 */ ((uint32_t)0x06e3a007 | ((uint32_t)(18) << 27)) /* 0.430572535 */,
  /* 6159 */ ((uint32_t)0x06e401c9 | ((uint32_t)(18) << 27)) /* 0.430665765 */,

  /* 6160 */ ((uint32_t)0x06e4638d | ((uint32_t)(18) << 27)) /* 0.430759001 */,
  /* 6161 */ ((uint32_t)0x06e4c552 | ((uint32_t)(18) << 27)) /* 0.430852241 */,
  /* 6162 */ ((uint32_t)0x06e52718 | ((uint32_t)(18) << 27)) /* 0.430945487 */,
  /* 6163 */ ((uint32_t)0x06e588e0 | ((uint32_t)(18) << 27)) /* 0.431038737 */,
  /* 6164 */ ((uint32_t)0x06e5eaa9 | ((uint32_t)(18) << 27)) /* 0.431131993 */,
  /* 6165 */ ((uint32_t)0x06e64c73 | ((uint32_t)(18) << 27)) /* 0.431225253 */,
  /* 6166 */ ((uint32_t)0x06e6ae3f | ((uint32_t)(18) << 27)) /* 0.431318519 */,
  /* 6167 */ ((uint32_t)0x06e7100c | ((uint32_t)(18) << 27)) /* 0.431411790 */,
  /* 6168 */ ((uint32_t)0x06e771db | ((uint32_t)(18) << 27)) /* 0.431505065 */,
  /* 6169 */ ((uint32_t)0x06e7d3ab | ((uint32_t)(18) << 27)) /* 0.431598346 */,
  /* 6170 */ ((uint32_t)0x06e8357c | ((uint32_t)(18) << 27)) /* 0.431691632 */,
  /* 6171 */ ((uint32_t)0x06e8974e | ((uint32_t)(18) << 27)) /* 0.431784923 */,
  /* 6172 */ ((uint32_t)0x06e8f922 | ((uint32_t)(18) << 27)) /* 0.431878218 */,
  /* 6173 */ ((uint32_t)0x06e95af8 | ((uint32_t)(18) << 27)) /* 0.431971519 */,
  /* 6174 */ ((uint32_t)0x06e9bcce | ((uint32_t)(18) << 27)) /* 0.432064825 */,
  /* 6175 */ ((uint32_t)0x06ea1ea6 | ((uint32_t)(18) << 27)) /* 0.432158136 */,

  /* 6176 */ ((uint32_t)0x06ea807f | ((uint32_t)(18) << 27)) /* 0.432251452 */,
  /* 6177 */ ((uint32_t)0x06eae25a | ((uint32_t)(18) << 27)) /* 0.432344773 */,
  /* 6178 */ ((uint32_t)0x06eb4436 | ((uint32_t)(18) << 27)) /* 0.432438099 */,
  /* 6179 */ ((uint32_t)0x06eba614 | ((uint32_t)(18) << 27)) /* 0.432531431 */,
  /* 6180 */ ((uint32_t)0x06ec07f2 | ((uint32_t)(18) << 27)) /* 0.432624767 */,
  /* 6181 */ ((uint32_t)0x06ec69d2 | ((uint32_t)(18) << 27)) /* 0.432718108 */,
  /* 6182 */ ((uint32_t)0x06eccbb4 | ((uint32_t)(18) << 27)) /* 0.432811454 */,
  /* 6183 */ ((uint32_t)0x06ed2d97 | ((uint32_t)(18) << 27)) /* 0.432904805 */,
  /* 6184 */ ((uint32_t)0x06ed8f7b | ((uint32_t)(18) << 27)) /* 0.432998162 */,
  /* 6185 */ ((uint32_t)0x06edf160 | ((uint32_t)(18) << 27)) /* 0.433091523 */,
  /* 6186 */ ((uint32_t)0x06ee5347 | ((uint32_t)(18) << 27)) /* 0.433184889 */,
  /* 6187 */ ((uint32_t)0x06eeb52f | ((uint32_t)(18) << 27)) /* 0.433278261 */,
  /* 6188 */ ((uint32_t)0x06ef1719 | ((uint32_t)(18) << 27)) /* 0.433371637 */,
  /* 6189 */ ((uint32_t)0x06ef7904 | ((uint32_t)(18) << 27)) /* 0.433465019 */,
  /* 6190 */ ((uint32_t)0x06efdaf0 | ((uint32_t)(18) << 27)) /* 0.433558405 */,
  /* 6191 */ ((uint32_t)0x06f03cde | ((uint32_t)(18) << 27)) /* 0.433651797 */,

  /* 6192 */ ((uint32_t)0x06f09ecc | ((uint32_t)(18) << 27)) /* 0.433745193 */,
  /* 6193 */ ((uint32_t)0x06f100bd | ((uint32_t)(18) << 27)) /* 0.433838595 */,
  /* 6194 */ ((uint32_t)0x06f162ae | ((uint32_t)(18) << 27)) /* 0.433932001 */,
  /* 6195 */ ((uint32_t)0x06f1c4a1 | ((uint32_t)(18) << 27)) /* 0.434025413 */,
  /* 6196 */ ((uint32_t)0x06f22696 | ((uint32_t)(18) << 27)) /* 0.434118830 */,
  /* 6197 */ ((uint32_t)0x06f2888b | ((uint32_t)(18) << 27)) /* 0.434212251 */,
  /* 6198 */ ((uint32_t)0x06f2ea82 | ((uint32_t)(18) << 27)) /* 0.434305678 */,
  /* 6199 */ ((uint32_t)0x06f34c7b | ((uint32_t)(18) << 27)) /* 0.434399110 */,
  /* 6200 */ ((uint32_t)0x06f3ae75 | ((uint32_t)(18) << 27)) /* 0.434492546 */,
  /* 6201 */ ((uint32_t)0x06f41070 | ((uint32_t)(18) << 27)) /* 0.434585988 */,
  /* 6202 */ ((uint32_t)0x06f4726c | ((uint32_t)(18) << 27)) /* 0.434679435 */,
  /* 6203 */ ((uint32_t)0x06f4d46a | ((uint32_t)(18) << 27)) /* 0.434772887 */,
  /* 6204 */ ((uint32_t)0x06f53669 | ((uint32_t)(18) << 27)) /* 0.434866344 */,
  /* 6205 */ ((uint32_t)0x06f59869 | ((uint32_t)(18) << 27)) /* 0.434959806 */,
  /* 6206 */ ((uint32_t)0x06f5fa6b | ((uint32_t)(18) << 27)) /* 0.435053272 */,
  /* 6207 */ ((uint32_t)0x06f65c6e | ((uint32_t)(18) << 27)) /* 0.435146744 */,

  /* 6208 */ ((uint32_t)0x06f6be73 | ((uint32_t)(18) << 27)) /* 0.435240221 */,
  /* 6209 */ ((uint32_t)0x06f72079 | ((uint32_t)(18) << 27)) /* 0.435333703 */,
  /* 6210 */ ((uint32_t)0x06f78280 | ((uint32_t)(18) << 27)) /* 0.435427190 */,
  /* 6211 */ ((uint32_t)0x06f7e489 | ((uint32_t)(18) << 27)) /* 0.435520682 */,
  /* 6212 */ ((uint32_t)0x06f84693 | ((uint32_t)(18) << 27)) /* 0.435614179 */,
  /* 6213 */ ((uint32_t)0x06f8a89e | ((uint32_t)(18) << 27)) /* 0.435707681 */,
  /* 6214 */ ((uint32_t)0x06f90aaa | ((uint32_t)(18) << 27)) /* 0.435801188 */,
  /* 6215 */ ((uint32_t)0x06f96cb8 | ((uint32_t)(18) << 27)) /* 0.435894700 */,
  /* 6216 */ ((uint32_t)0x06f9cec8 | ((uint32_t)(18) << 27)) /* 0.435988217 */,
  /* 6217 */ ((uint32_t)0x06fa30d8 | ((uint32_t)(18) << 27)) /* 0.436081739 */,
  /* 6218 */ ((uint32_t)0x06fa92ea | ((uint32_t)(18) << 27)) /* 0.436175266 */,
  /* 6219 */ ((uint32_t)0x06faf4fe | ((uint32_t)(18) << 27)) /* 0.436268799 */,
  /* 6220 */ ((uint32_t)0x06fb5712 | ((uint32_t)(18) << 27)) /* 0.436362336 */,
  /* 6221 */ ((uint32_t)0x06fbb928 | ((uint32_t)(18) << 27)) /* 0.436455878 */,
  /* 6222 */ ((uint32_t)0x06fc1b40 | ((uint32_t)(18) << 27)) /* 0.436549425 */,
  /* 6223 */ ((uint32_t)0x06fc7d58 | ((uint32_t)(18) << 27)) /* 0.436642977 */,

  /* 6224 */ ((uint32_t)0x06fcdf72 | ((uint32_t)(18) << 27)) /* 0.436736534 */,
  /* 6225 */ ((uint32_t)0x06fd418e | ((uint32_t)(18) << 27)) /* 0.436830096 */,
  /* 6226 */ ((uint32_t)0x06fda3ab | ((uint32_t)(18) << 27)) /* 0.436923664 */,
  /* 6227 */ ((uint32_t)0x06fe05c9 | ((uint32_t)(18) << 27)) /* 0.437017236 */,
  /* 6228 */ ((uint32_t)0x06fe67e8 | ((uint32_t)(18) << 27)) /* 0.437110813 */,
  /* 6229 */ ((uint32_t)0x06feca09 | ((uint32_t)(18) << 27)) /* 0.437204395 */,
  /* 6230 */ ((uint32_t)0x06ff2c2b | ((uint32_t)(18) << 27)) /* 0.437297982 */,
  /* 6231 */ ((uint32_t)0x06ff8e4f | ((uint32_t)(18) << 27)) /* 0.437391575 */,
  /* 6232 */ ((uint32_t)0x06fff073 | ((uint32_t)(18) << 27)) /* 0.437485172 */,
  /* 6233 */ ((uint32_t)0x0700529a | ((uint32_t)(18) << 27)) /* 0.437578774 */,
  /* 6234 */ ((uint32_t)0x0700b4c1 | ((uint32_t)(18) << 27)) /* 0.437672381 */,
  /* 6235 */ ((uint32_t)0x070116ea | ((uint32_t)(18) << 27)) /* 0.437765994 */,
  /* 6236 */ ((uint32_t)0x07017914 | ((uint32_t)(18) << 27)) /* 0.437859611 */,
  /* 6237 */ ((uint32_t)0x0701db40 | ((uint32_t)(18) << 27)) /* 0.437953233 */,
  /* 6238 */ ((uint32_t)0x07023d6c | ((uint32_t)(18) << 27)) /* 0.438046860 */,
  /* 6239 */ ((uint32_t)0x07029f9b | ((uint32_t)(18) << 27)) /* 0.438140493 */,

  /* 6240 */ ((uint32_t)0x070301ca | ((uint32_t)(18) << 27)) /* 0.438234130 */,
  /* 6241 */ ((uint32_t)0x070363fb | ((uint32_t)(18) << 27)) /* 0.438327772 */,
  /* 6242 */ ((uint32_t)0x0703c62d | ((uint32_t)(18) << 27)) /* 0.438421419 */,
  /* 6243 */ ((uint32_t)0x07042861 | ((uint32_t)(18) << 27)) /* 0.438515072 */,
  /* 6244 */ ((uint32_t)0x07048a96 | ((uint32_t)(18) << 27)) /* 0.438608729 */,
  /* 6245 */ ((uint32_t)0x0704eccc | ((uint32_t)(18) << 27)) /* 0.438702391 */,
  /* 6246 */ ((uint32_t)0x07054f04 | ((uint32_t)(18) << 27)) /* 0.438796059 */,
  /* 6247 */ ((uint32_t)0x0705b13d | ((uint32_t)(18) << 27)) /* 0.438889731 */,
  /* 6248 */ ((uint32_t)0x07061377 | ((uint32_t)(18) << 27)) /* 0.438983408 */,
  /* 6249 */ ((uint32_t)0x070675b3 | ((uint32_t)(18) << 27)) /* 0.439077090 */,
  /* 6250 */ ((uint32_t)0x0706d7f0 | ((uint32_t)(18) << 27)) /* 0.439170778 */,
  /* 6251 */ ((uint32_t)0x07073a2e | ((uint32_t)(18) << 27)) /* 0.439264470 */,
  /* 6252 */ ((uint32_t)0x07079c6e | ((uint32_t)(18) << 27)) /* 0.439358167 */,
  /* 6253 */ ((uint32_t)0x0707feaf | ((uint32_t)(18) << 27)) /* 0.439451869 */,
  /* 6254 */ ((uint32_t)0x070860f1 | ((uint32_t)(18) << 27)) /* 0.439545577 */,
  /* 6255 */ ((uint32_t)0x0708c335 | ((uint32_t)(18) << 27)) /* 0.439639289 */,

  /* 6256 */ ((uint32_t)0x0709257a | ((uint32_t)(18) << 27)) /* 0.439733006 */,
  /* 6257 */ ((uint32_t)0x070987c0 | ((uint32_t)(18) << 27)) /* 0.439826728 */,
  /* 6258 */ ((uint32_t)0x0709ea08 | ((uint32_t)(18) << 27)) /* 0.439920456 */,
  /* 6259 */ ((uint32_t)0x070a4c51 | ((uint32_t)(18) << 27)) /* 0.440014188 */,
  /* 6260 */ ((uint32_t)0x070aae9b | ((uint32_t)(18) << 27)) /* 0.440107925 */,
  /* 6261 */ ((uint32_t)0x070b10e7 | ((uint32_t)(18) << 27)) /* 0.440201667 */,
  /* 6262 */ ((uint32_t)0x070b7334 | ((uint32_t)(18) << 27)) /* 0.440295414 */,
  /* 6263 */ ((uint32_t)0x070bd583 | ((uint32_t)(18) << 27)) /* 0.440389167 */,
  /* 6264 */ ((uint32_t)0x070c37d2 | ((uint32_t)(18) << 27)) /* 0.440482924 */,
  /* 6265 */ ((uint32_t)0x070c9a23 | ((uint32_t)(18) << 27)) /* 0.440576686 */,
  /* 6266 */ ((uint32_t)0x070cfc76 | ((uint32_t)(18) << 27)) /* 0.440670453 */,
  /* 6267 */ ((uint32_t)0x070d5eca | ((uint32_t)(18) << 27)) /* 0.440764225 */,
  /* 6268 */ ((uint32_t)0x070dc11f | ((uint32_t)(18) << 27)) /* 0.440858002 */,
  /* 6269 */ ((uint32_t)0x070e2375 | ((uint32_t)(18) << 27)) /* 0.440951784 */,
  /* 6270 */ ((uint32_t)0x070e85cd | ((uint32_t)(18) << 27)) /* 0.441045572 */,
  /* 6271 */ ((uint32_t)0x070ee826 | ((uint32_t)(18) << 27)) /* 0.441139364 */,

  /* 6272 */ ((uint32_t)0x070f4a80 | ((uint32_t)(18) << 27)) /* 0.441233161 */,
  /* 6273 */ ((uint32_t)0x070facdc | ((uint32_t)(18) << 27)) /* 0.441326963 */,
  /* 6274 */ ((uint32_t)0x07100f39 | ((uint32_t)(18) << 27)) /* 0.441420770 */,
  /* 6275 */ ((uint32_t)0x07107198 | ((uint32_t)(18) << 27)) /* 0.441514582 */,
  /* 6276 */ ((uint32_t)0x0710d3f8 | ((uint32_t)(18) << 27)) /* 0.441608399 */,
  /* 6277 */ ((uint32_t)0x07113659 | ((uint32_t)(18) << 27)) /* 0.441702221 */,
  /* 6278 */ ((uint32_t)0x071198bb | ((uint32_t)(18) << 27)) /* 0.441796048 */,
  /* 6279 */ ((uint32_t)0x0711fb1f | ((uint32_t)(18) << 27)) /* 0.441889880 */,
  /* 6280 */ ((uint32_t)0x07125d84 | ((uint32_t)(18) << 27)) /* 0.441983717 */,
  /* 6281 */ ((uint32_t)0x0712bfeb | ((uint32_t)(18) << 27)) /* 0.442077559 */,
  /* 6282 */ ((uint32_t)0x07132253 | ((uint32_t)(18) << 27)) /* 0.442171406 */,
  /* 6283 */ ((uint32_t)0x071384bc | ((uint32_t)(18) << 27)) /* 0.442265257 */,
  /* 6284 */ ((uint32_t)0x0713e726 | ((uint32_t)(18) << 27)) /* 0.442359114 */,
  /* 6285 */ ((uint32_t)0x07144992 | ((uint32_t)(18) << 27)) /* 0.442452976 */,
  /* 6286 */ ((uint32_t)0x0714abff | ((uint32_t)(18) << 27)) /* 0.442546843 */,
  /* 6287 */ ((uint32_t)0x07150e6e | ((uint32_t)(18) << 27)) /* 0.442640715 */,

  /* 6288 */ ((uint32_t)0x071570de | ((uint32_t)(18) << 27)) /* 0.442734592 */,
  /* 6289 */ ((uint32_t)0x0715d34f | ((uint32_t)(18) << 27)) /* 0.442828473 */,
  /* 6290 */ ((uint32_t)0x071635c1 | ((uint32_t)(18) << 27)) /* 0.442922360 */,
  /* 6291 */ ((uint32_t)0x07169835 | ((uint32_t)(18) << 27)) /* 0.443016252 */,
  /* 6292 */ ((uint32_t)0x0716faaa | ((uint32_t)(18) << 27)) /* 0.443110148 */,
  /* 6293 */ ((uint32_t)0x07175d21 | ((uint32_t)(18) << 27)) /* 0.443204050 */,
  /* 6294 */ ((uint32_t)0x0717bf99 | ((uint32_t)(18) << 27)) /* 0.443297957 */,
  /* 6295 */ ((uint32_t)0x07182212 | ((uint32_t)(18) << 27)) /* 0.443391868 */,
  /* 6296 */ ((uint32_t)0x0718848d | ((uint32_t)(18) << 27)) /* 0.443485785 */,
  /* 6297 */ ((uint32_t)0x0718e709 | ((uint32_t)(18) << 27)) /* 0.443579706 */,
  /* 6298 */ ((uint32_t)0x07194986 | ((uint32_t)(18) << 27)) /* 0.443673633 */,
  /* 6299 */ ((uint32_t)0x0719ac04 | ((uint32_t)(18) << 27)) /* 0.443767564 */,
  /* 6300 */ ((uint32_t)0x071a0e84 | ((uint32_t)(18) << 27)) /* 0.443861501 */,
  /* 6301 */ ((uint32_t)0x071a7105 | ((uint32_t)(18) << 27)) /* 0.443955442 */,
  /* 6302 */ ((uint32_t)0x071ad388 | ((uint32_t)(18) << 27)) /* 0.444049389 */,
  /* 6303 */ ((uint32_t)0x071b360c | ((uint32_t)(18) << 27)) /* 0.444143340 */,

  /* 6304 */ ((uint32_t)0x071b9891 | ((uint32_t)(18) << 27)) /* 0.444237296 */,
  /* 6305 */ ((uint32_t)0x071bfb18 | ((uint32_t)(18) << 27)) /* 0.444331258 */,
  /* 6306 */ ((uint32_t)0x071c5d9f | ((uint32_t)(18) << 27)) /* 0.444425224 */,
  /* 6307 */ ((uint32_t)0x071cc029 | ((uint32_t)(18) << 27)) /* 0.444519195 */,
  /* 6308 */ ((uint32_t)0x071d22b3 | ((uint32_t)(18) << 27)) /* 0.444613171 */,
  /* 6309 */ ((uint32_t)0x071d853f | ((uint32_t)(18) << 27)) /* 0.444707153 */,
  /* 6310 */ ((uint32_t)0x071de7cc | ((uint32_t)(18) << 27)) /* 0.444801139 */,
  /* 6311 */ ((uint32_t)0x071e4a5b | ((uint32_t)(18) << 27)) /* 0.444895130 */,
  /* 6312 */ ((uint32_t)0x071eaceb | ((uint32_t)(18) << 27)) /* 0.444989126 */,
  /* 6313 */ ((uint32_t)0x071f0f7c | ((uint32_t)(18) << 27)) /* 0.445083127 */,
  /* 6314 */ ((uint32_t)0x071f720e | ((uint32_t)(18) << 27)) /* 0.445177133 */,
  /* 6315 */ ((uint32_t)0x071fd4a2 | ((uint32_t)(18) << 27)) /* 0.445271144 */,
  /* 6316 */ ((uint32_t)0x07203737 | ((uint32_t)(18) << 27)) /* 0.445365160 */,
  /* 6317 */ ((uint32_t)0x072099ce | ((uint32_t)(18) << 27)) /* 0.445459181 */,
  /* 6318 */ ((uint32_t)0x0720fc66 | ((uint32_t)(18) << 27)) /* 0.445553206 */,
  /* 6319 */ ((uint32_t)0x07215eff | ((uint32_t)(18) << 27)) /* 0.445647237 */,

  /* 6320 */ ((uint32_t)0x0721c19a | ((uint32_t)(18) << 27)) /* 0.445741273 */,
  /* 6321 */ ((uint32_t)0x07222436 | ((uint32_t)(18) << 27)) /* 0.445835314 */,
  /* 6322 */ ((uint32_t)0x072286d3 | ((uint32_t)(18) << 27)) /* 0.445929359 */,
  /* 6323 */ ((uint32_t)0x0722e971 | ((uint32_t)(18) << 27)) /* 0.446023410 */,
  /* 6324 */ ((uint32_t)0x07234c11 | ((uint32_t)(18) << 27)) /* 0.446117466 */,
  /* 6325 */ ((uint32_t)0x0723aeb2 | ((uint32_t)(18) << 27)) /* 0.446211526 */,
  /* 6326 */ ((uint32_t)0x07241155 | ((uint32_t)(18) << 27)) /* 0.446305592 */,
  /* 6327 */ ((uint32_t)0x072473f9 | ((uint32_t)(18) << 27)) /* 0.446399662 */,
  /* 6328 */ ((uint32_t)0x0724d69e | ((uint32_t)(18) << 27)) /* 0.446493738 */,
  /* 6329 */ ((uint32_t)0x07253944 | ((uint32_t)(18) << 27)) /* 0.446587818 */,
  /* 6330 */ ((uint32_t)0x07259bec | ((uint32_t)(18) << 27)) /* 0.446681903 */,
  /* 6331 */ ((uint32_t)0x0725fe95 | ((uint32_t)(18) << 27)) /* 0.446775994 */,
  /* 6332 */ ((uint32_t)0x07266140 | ((uint32_t)(18) << 27)) /* 0.446870089 */,
  /* 6333 */ ((uint32_t)0x0726c3ec | ((uint32_t)(18) << 27)) /* 0.446964189 */,
  /* 6334 */ ((uint32_t)0x07272699 | ((uint32_t)(18) << 27)) /* 0.447058294 */,
  /* 6335 */ ((uint32_t)0x07278947 | ((uint32_t)(18) << 27)) /* 0.447152404 */,

  /* 6336 */ ((uint32_t)0x0727ebf7 | ((uint32_t)(18) << 27)) /* 0.447246519 */,
  /* 6337 */ ((uint32_t)0x07284ea8 | ((uint32_t)(18) << 27)) /* 0.447340639 */,
  /* 6338 */ ((uint32_t)0x0728b15b | ((uint32_t)(18) << 27)) /* 0.447434764 */,
  /* 6339 */ ((uint32_t)0x0729140f | ((uint32_t)(18) << 27)) /* 0.447528894 */,
  /* 6340 */ ((uint32_t)0x072976c4 | ((uint32_t)(18) << 27)) /* 0.447623029 */,
  /* 6341 */ ((uint32_t)0x0729d97a | ((uint32_t)(18) << 27)) /* 0.447717169 */,
  /* 6342 */ ((uint32_t)0x072a3c32 | ((uint32_t)(18) << 27)) /* 0.447811314 */,
  /* 6343 */ ((uint32_t)0x072a9eeb | ((uint32_t)(18) << 27)) /* 0.447905463 */,
  /* 6344 */ ((uint32_t)0x072b01a6 | ((uint32_t)(18) << 27)) /* 0.447999618 */,
  /* 6345 */ ((uint32_t)0x072b6461 | ((uint32_t)(18) << 27)) /* 0.448093778 */,
  /* 6346 */ ((uint32_t)0x072bc71e | ((uint32_t)(18) << 27)) /* 0.448187942 */,
  /* 6347 */ ((uint32_t)0x072c29dd | ((uint32_t)(18) << 27)) /* 0.448282112 */,
  /* 6348 */ ((uint32_t)0x072c8c9d | ((uint32_t)(18) << 27)) /* 0.448376286 */,
  /* 6349 */ ((uint32_t)0x072cef5e | ((uint32_t)(18) << 27)) /* 0.448470466 */,
  /* 6350 */ ((uint32_t)0x072d5220 | ((uint32_t)(18) << 27)) /* 0.448564650 */,
  /* 6351 */ ((uint32_t)0x072db4e4 | ((uint32_t)(18) << 27)) /* 0.448658839 */,

  /* 6352 */ ((uint32_t)0x072e17a9 | ((uint32_t)(18) << 27)) /* 0.448753033 */,
  /* 6353 */ ((uint32_t)0x072e7a6f | ((uint32_t)(18) << 27)) /* 0.448847233 */,
  /* 6354 */ ((uint32_t)0x072edd37 | ((uint32_t)(18) << 27)) /* 0.448941437 */,
  /* 6355 */ ((uint32_t)0x072f4000 | ((uint32_t)(18) << 27)) /* 0.449035646 */,
  /* 6356 */ ((uint32_t)0x072fa2ca | ((uint32_t)(18) << 27)) /* 0.449129860 */,
  /* 6357 */ ((uint32_t)0x07300596 | ((uint32_t)(18) << 27)) /* 0.449224079 */,
  /* 6358 */ ((uint32_t)0x07306863 | ((uint32_t)(18) << 27)) /* 0.449318303 */,
  /* 6359 */ ((uint32_t)0x0730cb32 | ((uint32_t)(18) << 27)) /* 0.449412531 */,
  /* 6360 */ ((uint32_t)0x07312e01 | ((uint32_t)(18) << 27)) /* 0.449506765 */,
  /* 6361 */ ((uint32_t)0x073190d2 | ((uint32_t)(18) << 27)) /* 0.449601004 */,
  /* 6362 */ ((uint32_t)0x0731f3a5 | ((uint32_t)(18) << 27)) /* 0.449695247 */,
  /* 6363 */ ((uint32_t)0x07325678 | ((uint32_t)(18) << 27)) /* 0.449789496 */,
  /* 6364 */ ((uint32_t)0x0732b94d | ((uint32_t)(18) << 27)) /* 0.449883749 */,
  /* 6365 */ ((uint32_t)0x07331c23 | ((uint32_t)(18) << 27)) /* 0.449978008 */,
  /* 6366 */ ((uint32_t)0x07337efb | ((uint32_t)(18) << 27)) /* 0.450072271 */,
  /* 6367 */ ((uint32_t)0x0733e1d4 | ((uint32_t)(18) << 27)) /* 0.450166540 */,

  /* 6368 */ ((uint32_t)0x073444ae | ((uint32_t)(18) << 27)) /* 0.450260813 */,
  /* 6369 */ ((uint32_t)0x0734a78a | ((uint32_t)(18) << 27)) /* 0.450355091 */,
  /* 6370 */ ((uint32_t)0x07350a67 | ((uint32_t)(18) << 27)) /* 0.450449374 */,
  /* 6371 */ ((uint32_t)0x07356d45 | ((uint32_t)(18) << 27)) /* 0.450543662 */,
  /* 6372 */ ((uint32_t)0x0735d025 | ((uint32_t)(18) << 27)) /* 0.450637955 */,
  /* 6373 */ ((uint32_t)0x07363306 | ((uint32_t)(18) << 27)) /* 0.450732253 */,
  /* 6374 */ ((uint32_t)0x073695e8 | ((uint32_t)(18) << 27)) /* 0.450826556 */,
  /* 6375 */ ((uint32_t)0x0736f8cb | ((uint32_t)(18) << 27)) /* 0.450920864 */,
  /* 6376 */ ((uint32_t)0x07375bb0 | ((uint32_t)(18) << 27)) /* 0.451015176 */,
  /* 6377 */ ((uint32_t)0x0737be96 | ((uint32_t)(18) << 27)) /* 0.451109494 */,
  /* 6378 */ ((uint32_t)0x0738217e | ((uint32_t)(18) << 27)) /* 0.451203817 */,
  /* 6379 */ ((uint32_t)0x07388467 | ((uint32_t)(18) << 27)) /* 0.451298144 */,
  /* 6380 */ ((uint32_t)0x0738e751 | ((uint32_t)(18) << 27)) /* 0.451392477 */,
  /* 6381 */ ((uint32_t)0x07394a3d | ((uint32_t)(18) << 27)) /* 0.451486814 */,
  /* 6382 */ ((uint32_t)0x0739ad29 | ((uint32_t)(18) << 27)) /* 0.451581156 */,
  /* 6383 */ ((uint32_t)0x073a1017 | ((uint32_t)(18) << 27)) /* 0.451675503 */,

  /* 6384 */ ((uint32_t)0x073a7307 | ((uint32_t)(18) << 27)) /* 0.451769856 */,
  /* 6385 */ ((uint32_t)0x073ad5f8 | ((uint32_t)(18) << 27)) /* 0.451864213 */,
  /* 6386 */ ((uint32_t)0x073b38ea | ((uint32_t)(18) << 27)) /* 0.451958575 */,
  /* 6387 */ ((uint32_t)0x073b9bdd | ((uint32_t)(18) << 27)) /* 0.452052942 */,
  /* 6388 */ ((uint32_t)0x073bfed2 | ((uint32_t)(18) << 27)) /* 0.452147313 */,
  /* 6389 */ ((uint32_t)0x073c61c8 | ((uint32_t)(18) << 27)) /* 0.452241690 */,
  /* 6390 */ ((uint32_t)0x073cc4bf | ((uint32_t)(18) << 27)) /* 0.452336072 */,
  /* 6391 */ ((uint32_t)0x073d27b8 | ((uint32_t)(18) << 27)) /* 0.452430458 */,
  /* 6392 */ ((uint32_t)0x073d8ab2 | ((uint32_t)(18) << 27)) /* 0.452524850 */,
  /* 6393 */ ((uint32_t)0x073dedae | ((uint32_t)(18) << 27)) /* 0.452619246 */,
  /* 6394 */ ((uint32_t)0x073e50aa | ((uint32_t)(18) << 27)) /* 0.452713648 */,
  /* 6395 */ ((uint32_t)0x073eb3a8 | ((uint32_t)(18) << 27)) /* 0.452808054 */,
  /* 6396 */ ((uint32_t)0x073f16a8 | ((uint32_t)(18) << 27)) /* 0.452902465 */,
  /* 6397 */ ((uint32_t)0x073f79a8 | ((uint32_t)(18) << 27)) /* 0.452996882 */,
  /* 6398 */ ((uint32_t)0x073fdcaa | ((uint32_t)(18) << 27)) /* 0.453091303 */,
  /* 6399 */ ((uint32_t)0x07403fad | ((uint32_t)(18) << 27)) /* 0.453185729 */,

  /* 6400 */ ((uint32_t)0x0740a2b2 | ((uint32_t)(18) << 27)) /* 0.453280160 */,
  /* 6401 */ ((uint32_t)0x074105b8 | ((uint32_t)(18) << 27)) /* 0.453374595 */,
  /* 6402 */ ((uint32_t)0x074168bf | ((uint32_t)(18) << 27)) /* 0.453469036 */,
  /* 6403 */ ((uint32_t)0x0741cbc8 | ((uint32_t)(18) << 27)) /* 0.453563482 */,
  /* 6404 */ ((uint32_t)0x07422ed2 | ((uint32_t)(18) << 27)) /* 0.453657932 */,
  /* 6405 */ ((uint32_t)0x074291dd | ((uint32_t)(18) << 27)) /* 0.453752388 */,
  /* 6406 */ ((uint32_t)0x0742f4e9 | ((uint32_t)(18) << 27)) /* 0.453846848 */,
  /* 6407 */ ((uint32_t)0x074357f7 | ((uint32_t)(18) << 27)) /* 0.453941314 */,
  /* 6408 */ ((uint32_t)0x0743bb06 | ((uint32_t)(18) << 27)) /* 0.454035784 */,
  /* 6409 */ ((uint32_t)0x07441e17 | ((uint32_t)(18) << 27)) /* 0.454130259 */,
  /* 6410 */ ((uint32_t)0x07448129 | ((uint32_t)(18) << 27)) /* 0.454224739 */,
  /* 6411 */ ((uint32_t)0x0744e43c | ((uint32_t)(18) << 27)) /* 0.454319224 */,
  /* 6412 */ ((uint32_t)0x07454750 | ((uint32_t)(18) << 27)) /* 0.454413714 */,
  /* 6413 */ ((uint32_t)0x0745aa66 | ((uint32_t)(18) << 27)) /* 0.454508209 */,
  /* 6414 */ ((uint32_t)0x07460d7d | ((uint32_t)(18) << 27)) /* 0.454602708 */,
  /* 6415 */ ((uint32_t)0x07467095 | ((uint32_t)(18) << 27)) /* 0.454697213 */,

  /* 6416 */ ((uint32_t)0x0746d3af | ((uint32_t)(18) << 27)) /* 0.454791723 */,
  /* 6417 */ ((uint32_t)0x074736ca | ((uint32_t)(18) << 27)) /* 0.454886237 */,
  /* 6418 */ ((uint32_t)0x074799e7 | ((uint32_t)(18) << 27)) /* 0.454980756 */,
  /* 6419 */ ((uint32_t)0x0747fd04 | ((uint32_t)(18) << 27)) /* 0.455075281 */,
  /* 6420 */ ((uint32_t)0x07486023 | ((uint32_t)(18) << 27)) /* 0.455169810 */,
  /* 6421 */ ((uint32_t)0x0748c344 | ((uint32_t)(18) << 27)) /* 0.455264344 */,
  /* 6422 */ ((uint32_t)0x07492665 | ((uint32_t)(18) << 27)) /* 0.455358883 */,
  /* 6423 */ ((uint32_t)0x07498988 | ((uint32_t)(18) << 27)) /* 0.455453427 */,
  /* 6424 */ ((uint32_t)0x0749ecac | ((uint32_t)(18) << 27)) /* 0.455547976 */,
  /* 6425 */ ((uint32_t)0x074a4fd2 | ((uint32_t)(18) << 27)) /* 0.455642529 */,
  /* 6426 */ ((uint32_t)0x074ab2f9 | ((uint32_t)(18) << 27)) /* 0.455737088 */,
  /* 6427 */ ((uint32_t)0x074b1621 | ((uint32_t)(18) << 27)) /* 0.455831652 */,
  /* 6428 */ ((uint32_t)0x074b794b | ((uint32_t)(18) << 27)) /* 0.455926220 */,
  /* 6429 */ ((uint32_t)0x074bdc75 | ((uint32_t)(18) << 27)) /* 0.456020793 */,
  /* 6430 */ ((uint32_t)0x074c3fa1 | ((uint32_t)(18) << 27)) /* 0.456115372 */,
  /* 6431 */ ((uint32_t)0x074ca2cf | ((uint32_t)(18) << 27)) /* 0.456209955 */,

  /* 6432 */ ((uint32_t)0x074d05fe | ((uint32_t)(18) << 27)) /* 0.456304543 */,
  /* 6433 */ ((uint32_t)0x074d692e | ((uint32_t)(18) << 27)) /* 0.456399136 */,
  /* 6434 */ ((uint32_t)0x074dcc5f | ((uint32_t)(18) << 27)) /* 0.456493733 */,
  /* 6435 */ ((uint32_t)0x074e2f92 | ((uint32_t)(18) << 27)) /* 0.456588336 */,
  /* 6436 */ ((uint32_t)0x074e92c6 | ((uint32_t)(18) << 27)) /* 0.456682944 */,
  /* 6437 */ ((uint32_t)0x074ef5fb | ((uint32_t)(18) << 27)) /* 0.456777556 */,
  /* 6438 */ ((uint32_t)0x074f5932 | ((uint32_t)(18) << 27)) /* 0.456872174 */,
  /* 6439 */ ((uint32_t)0x074fbc6a | ((uint32_t)(18) << 27)) /* 0.456966796 */,
  /* 6440 */ ((uint32_t)0x07501fa3 | ((uint32_t)(18) << 27)) /* 0.457061423 */,
  /* 6441 */ ((uint32_t)0x075082de | ((uint32_t)(18) << 27)) /* 0.457156056 */,
  /* 6442 */ ((uint32_t)0x0750e61a | ((uint32_t)(18) << 27)) /* 0.457250693 */,
  /* 6443 */ ((uint32_t)0x07514957 | ((uint32_t)(18) << 27)) /* 0.457345335 */,
  /* 6444 */ ((uint32_t)0x0751ac96 | ((uint32_t)(18) << 27)) /* 0.457439981 */,
  /* 6445 */ ((uint32_t)0x07520fd6 | ((uint32_t)(18) << 27)) /* 0.457534633 */,
  /* 6446 */ ((uint32_t)0x07527317 | ((uint32_t)(18) << 27)) /* 0.457629290 */,
  /* 6447 */ ((uint32_t)0x0752d659 | ((uint32_t)(18) << 27)) /* 0.457723951 */,

  /* 6448 */ ((uint32_t)0x0753399d | ((uint32_t)(18) << 27)) /* 0.457818618 */,
  /* 6449 */ ((uint32_t)0x07539ce2 | ((uint32_t)(18) << 27)) /* 0.457913289 */,
  /* 6450 */ ((uint32_t)0x07540029 | ((uint32_t)(18) << 27)) /* 0.458007965 */,
  /* 6451 */ ((uint32_t)0x07546371 | ((uint32_t)(18) << 27)) /* 0.458102646 */,
  /* 6452 */ ((uint32_t)0x0754c6ba | ((uint32_t)(18) << 27)) /* 0.458197332 */,
  /* 6453 */ ((uint32_t)0x07552a04 | ((uint32_t)(18) << 27)) /* 0.458292023 */,
  /* 6454 */ ((uint32_t)0x07558d50 | ((uint32_t)(18) << 27)) /* 0.458386719 */,
  /* 6455 */ ((uint32_t)0x0755f09d | ((uint32_t)(18) << 27)) /* 0.458481420 */,
  /* 6456 */ ((uint32_t)0x075653eb | ((uint32_t)(18) << 27)) /* 0.458576125 */,
  /* 6457 */ ((uint32_t)0x0756b73b | ((uint32_t)(18) << 27)) /* 0.458670836 */,
  /* 6458 */ ((uint32_t)0x07571a8c | ((uint32_t)(18) << 27)) /* 0.458765551 */,
  /* 6459 */ ((uint32_t)0x07577dde | ((uint32_t)(18) << 27)) /* 0.458860271 */,
  /* 6460 */ ((uint32_t)0x0757e131 | ((uint32_t)(18) << 27)) /* 0.458954996 */,
  /* 6461 */ ((uint32_t)0x07584486 | ((uint32_t)(18) << 27)) /* 0.459049726 */,
  /* 6462 */ ((uint32_t)0x0758a7dd | ((uint32_t)(18) << 27)) /* 0.459144461 */,
  /* 6463 */ ((uint32_t)0x07590b34 | ((uint32_t)(18) << 27)) /* 0.459239201 */,

  /* 6464 */ ((uint32_t)0x07596e8d | ((uint32_t)(18) << 27)) /* 0.459333946 */,
  /* 6465 */ ((uint32_t)0x0759d1e7 | ((uint32_t)(18) << 27)) /* 0.459428695 */,
  /* 6466 */ ((uint32_t)0x075a3542 | ((uint32_t)(18) << 27)) /* 0.459523450 */,
  /* 6467 */ ((uint32_t)0x075a989f | ((uint32_t)(18) << 27)) /* 0.459618209 */,
  /* 6468 */ ((uint32_t)0x075afbfd | ((uint32_t)(18) << 27)) /* 0.459712973 */,
  /* 6469 */ ((uint32_t)0x075b5f5d | ((uint32_t)(18) << 27)) /* 0.459807742 */,
  /* 6470 */ ((uint32_t)0x075bc2bd | ((uint32_t)(18) << 27)) /* 0.459902516 */,
  /* 6471 */ ((uint32_t)0x075c261f | ((uint32_t)(18) << 27)) /* 0.459997295 */,
  /* 6472 */ ((uint32_t)0x075c8983 | ((uint32_t)(18) << 27)) /* 0.460092079 */,
  /* 6473 */ ((uint32_t)0x075cece7 | ((uint32_t)(18) << 27)) /* 0.460186867 */,
  /* 6474 */ ((uint32_t)0x075d504d | ((uint32_t)(18) << 27)) /* 0.460281661 */,
  /* 6475 */ ((uint32_t)0x075db3b5 | ((uint32_t)(18) << 27)) /* 0.460376459 */,
  /* 6476 */ ((uint32_t)0x075e171d | ((uint32_t)(18) << 27)) /* 0.460471262 */,
  /* 6477 */ ((uint32_t)0x075e7a87 | ((uint32_t)(18) << 27)) /* 0.460566071 */,
  /* 6478 */ ((uint32_t)0x075eddf2 | ((uint32_t)(18) << 27)) /* 0.460660884 */,
  /* 6479 */ ((uint32_t)0x075f415f | ((uint32_t)(18) << 27)) /* 0.460755701 */,

  /* 6480 */ ((uint32_t)0x075fa4cc | ((uint32_t)(18) << 27)) /* 0.460850524 */,
  /* 6481 */ ((uint32_t)0x0760083b | ((uint32_t)(18) << 27)) /* 0.460945352 */,
  /* 6482 */ ((uint32_t)0x07606bac | ((uint32_t)(18) << 27)) /* 0.461040184 */,
  /* 6483 */ ((uint32_t)0x0760cf1e | ((uint32_t)(18) << 27)) /* 0.461135022 */,
  /* 6484 */ ((uint32_t)0x07613291 | ((uint32_t)(18) << 27)) /* 0.461229864 */,
  /* 6485 */ ((uint32_t)0x07619605 | ((uint32_t)(18) << 27)) /* 0.461324711 */,
  /* 6486 */ ((uint32_t)0x0761f97b | ((uint32_t)(18) << 27)) /* 0.461419563 */,
  /* 6487 */ ((uint32_t)0x07625cf2 | ((uint32_t)(18) << 27)) /* 0.461514420 */,
  /* 6488 */ ((uint32_t)0x0762c06a | ((uint32_t)(18) << 27)) /* 0.461609282 */,
  /* 6489 */ ((uint32_t)0x076323e3 | ((uint32_t)(18) << 27)) /* 0.461704149 */,
  /* 6490 */ ((uint32_t)0x0763875e | ((uint32_t)(18) << 27)) /* 0.461799020 */,
  /* 6491 */ ((uint32_t)0x0763eadb | ((uint32_t)(18) << 27)) /* 0.461893897 */,
  /* 6492 */ ((uint32_t)0x07644e58 | ((uint32_t)(18) << 27)) /* 0.461988778 */,
  /* 6493 */ ((uint32_t)0x0764b1d7 | ((uint32_t)(18) << 27)) /* 0.462083664 */,
  /* 6494 */ ((uint32_t)0x07651557 | ((uint32_t)(18) << 27)) /* 0.462178555 */,
  /* 6495 */ ((uint32_t)0x076578d8 | ((uint32_t)(18) << 27)) /* 0.462273451 */,

  /* 6496 */ ((uint32_t)0x0765dc5b | ((uint32_t)(18) << 27)) /* 0.462368352 */,
  /* 6497 */ ((uint32_t)0x07663fdf | ((uint32_t)(18) << 27)) /* 0.462463257 */,
  /* 6498 */ ((uint32_t)0x0766a364 | ((uint32_t)(18) << 27)) /* 0.462558168 */,
  /* 6499 */ ((uint32_t)0x076706eb | ((uint32_t)(18) << 27)) /* 0.462653083 */,
  /* 6500 */ ((uint32_t)0x07676a73 | ((uint32_t)(18) << 27)) /* 0.462748003 */,
  /* 6501 */ ((uint32_t)0x0767cdfc | ((uint32_t)(18) << 27)) /* 0.462842928 */,
  /* 6502 */ ((uint32_t)0x07683187 | ((uint32_t)(18) << 27)) /* 0.462937858 */,
  /* 6503 */ ((uint32_t)0x07689513 | ((uint32_t)(18) << 27)) /* 0.463032793 */,
  /* 6504 */ ((uint32_t)0x0768f8a0 | ((uint32_t)(18) << 27)) /* 0.463127733 */,
  /* 6505 */ ((uint32_t)0x07695c2e | ((uint32_t)(18) << 27)) /* 0.463222678 */,
  /* 6506 */ ((uint32_t)0x0769bfbe | ((uint32_t)(18) << 27)) /* 0.463317627 */,
  /* 6507 */ ((uint32_t)0x076a234f | ((uint32_t)(18) << 27)) /* 0.463412581 */,
  /* 6508 */ ((uint32_t)0x076a86e2 | ((uint32_t)(18) << 27)) /* 0.463507540 */,
  /* 6509 */ ((uint32_t)0x076aea75 | ((uint32_t)(18) << 27)) /* 0.463602504 */,
  /* 6510 */ ((uint32_t)0x076b4e0a | ((uint32_t)(18) << 27)) /* 0.463697473 */,
  /* 6511 */ ((uint32_t)0x076bb1a1 | ((uint32_t)(18) << 27)) /* 0.463792447 */,

  /* 6512 */ ((uint32_t)0x076c1538 | ((uint32_t)(18) << 27)) /* 0.463887426 */,
  /* 6513 */ ((uint32_t)0x076c78d1 | ((uint32_t)(18) << 27)) /* 0.463982409 */,
  /* 6514 */ ((uint32_t)0x076cdc6c | ((uint32_t)(18) << 27)) /* 0.464077398 */,
  /* 6515 */ ((uint32_t)0x076d4007 | ((uint32_t)(18) << 27)) /* 0.464172391 */,
  /* 6516 */ ((uint32_t)0x076da3a4 | ((uint32_t)(18) << 27)) /* 0.464267389 */,
  /* 6517 */ ((uint32_t)0x076e0742 | ((uint32_t)(18) << 27)) /* 0.464362392 */,
  /* 6518 */ ((uint32_t)0x076e6ae2 | ((uint32_t)(18) << 27)) /* 0.464457399 */,
  /* 6519 */ ((uint32_t)0x076ece82 | ((uint32_t)(18) << 27)) /* 0.464552412 */,
  /* 6520 */ ((uint32_t)0x076f3224 | ((uint32_t)(18) << 27)) /* 0.464647430 */,
  /* 6521 */ ((uint32_t)0x076f95c8 | ((uint32_t)(18) << 27)) /* 0.464742452 */,
  /* 6522 */ ((uint32_t)0x076ff96c | ((uint32_t)(18) << 27)) /* 0.464837479 */,
  /* 6523 */ ((uint32_t)0x07705d12 | ((uint32_t)(18) << 27)) /* 0.464932511 */,
  /* 6524 */ ((uint32_t)0x0770c0ba | ((uint32_t)(18) << 27)) /* 0.465027548 */,
  /* 6525 */ ((uint32_t)0x07712462 | ((uint32_t)(18) << 27)) /* 0.465122590 */,
  /* 6526 */ ((uint32_t)0x0771880c | ((uint32_t)(18) << 27)) /* 0.465217637 */,
  /* 6527 */ ((uint32_t)0x0771ebb7 | ((uint32_t)(18) << 27)) /* 0.465312688 */,

  /* 6528 */ ((uint32_t)0x07724f64 | ((uint32_t)(18) << 27)) /* 0.465407744 */,
  /* 6529 */ ((uint32_t)0x0772b312 | ((uint32_t)(18) << 27)) /* 0.465502806 */,
  /* 6530 */ ((uint32_t)0x077316c1 | ((uint32_t)(18) << 27)) /* 0.465597872 */,
  /* 6531 */ ((uint32_t)0x07737a71 | ((uint32_t)(18) << 27)) /* 0.465692943 */,
  /* 6532 */ ((uint32_t)0x0773de23 | ((uint32_t)(18) << 27)) /* 0.465788018 */,
  /* 6533 */ ((uint32_t)0x077441d6 | ((uint32_t)(18) << 27)) /* 0.465883099 */,
  /* 6534 */ ((uint32_t)0x0774a58a | ((uint32_t)(18) << 27)) /* 0.465978184 */,
  /* 6535 */ ((uint32_t)0x07750940 | ((uint32_t)(18) << 27)) /* 0.466073275 */,
  /* 6536 */ ((uint32_t)0x07756cf7 | ((uint32_t)(18) << 27)) /* 0.466168370 */,
  /* 6537 */ ((uint32_t)0x0775d0af | ((uint32_t)(18) << 27)) /* 0.466263470 */,
  /* 6538 */ ((uint32_t)0x07763468 | ((uint32_t)(18) << 27)) /* 0.466358575 */,
  /* 6539 */ ((uint32_t)0x07769823 | ((uint32_t)(18) << 27)) /* 0.466453684 */,
  /* 6540 */ ((uint32_t)0x0776fbdf | ((uint32_t)(18) << 27)) /* 0.466548799 */,
  /* 6541 */ ((uint32_t)0x07775f9d | ((uint32_t)(18) << 27)) /* 0.466643918 */,
  /* 6542 */ ((uint32_t)0x0777c35c | ((uint32_t)(18) << 27)) /* 0.466739043 */,
  /* 6543 */ ((uint32_t)0x0778271c | ((uint32_t)(18) << 27)) /* 0.466834172 */,

  /* 6544 */ ((uint32_t)0x07788add | ((uint32_t)(18) << 27)) /* 0.466929306 */,
  /* 6545 */ ((uint32_t)0x0778ee9f | ((uint32_t)(18) << 27)) /* 0.467024445 */,
  /* 6546 */ ((uint32_t)0x07795263 | ((uint32_t)(18) << 27)) /* 0.467119588 */,
  /* 6547 */ ((uint32_t)0x0779b629 | ((uint32_t)(18) << 27)) /* 0.467214737 */,
  /* 6548 */ ((uint32_t)0x077a19ef | ((uint32_t)(18) << 27)) /* 0.467309890 */,
  /* 6549 */ ((uint32_t)0x077a7db7 | ((uint32_t)(18) << 27)) /* 0.467405048 */,
  /* 6550 */ ((uint32_t)0x077ae180 | ((uint32_t)(18) << 27)) /* 0.467500211 */,
  /* 6551 */ ((uint32_t)0x077b454b | ((uint32_t)(18) << 27)) /* 0.467595379 */,
  /* 6552 */ ((uint32_t)0x077ba916 | ((uint32_t)(18) << 27)) /* 0.467690552 */,
  /* 6553 */ ((uint32_t)0x077c0ce3 | ((uint32_t)(18) << 27)) /* 0.467785729 */,
  /* 6554 */ ((uint32_t)0x077c70b2 | ((uint32_t)(18) << 27)) /* 0.467880912 */,
  /* 6555 */ ((uint32_t)0x077cd481 | ((uint32_t)(18) << 27)) /* 0.467976099 */,
  /* 6556 */ ((uint32_t)0x077d3852 | ((uint32_t)(18) << 27)) /* 0.468071291 */,
  /* 6557 */ ((uint32_t)0x077d9c24 | ((uint32_t)(18) << 27)) /* 0.468166488 */,
  /* 6558 */ ((uint32_t)0x077dfff8 | ((uint32_t)(18) << 27)) /* 0.468261690 */,
  /* 6559 */ ((uint32_t)0x077e63cd | ((uint32_t)(18) << 27)) /* 0.468356896 */,

  /* 6560 */ ((uint32_t)0x077ec7a3 | ((uint32_t)(18) << 27)) /* 0.468452108 */,
  /* 6561 */ ((uint32_t)0x077f2b7a | ((uint32_t)(18) << 27)) /* 0.468547324 */,
  /* 6562 */ ((uint32_t)0x077f8f53 | ((uint32_t)(18) << 27)) /* 0.468642545 */,
  /* 6563 */ ((uint32_t)0x077ff32d | ((uint32_t)(18) << 27)) /* 0.468737771 */,
  /* 6564 */ ((uint32_t)0x07805708 | ((uint32_t)(18) << 27)) /* 0.468833002 */,
  /* 6565 */ ((uint32_t)0x0780bae5 | ((uint32_t)(18) << 27)) /* 0.468928237 */,
  /* 6566 */ ((uint32_t)0x07811ec3 | ((uint32_t)(18) << 27)) /* 0.469023478 */,
  /* 6567 */ ((uint32_t)0x078182a2 | ((uint32_t)(18) << 27)) /* 0.469118723 */,
  /* 6568 */ ((uint32_t)0x0781e683 | ((uint32_t)(18) << 27)) /* 0.469213973 */,
  /* 6569 */ ((uint32_t)0x07824a64 | ((uint32_t)(18) << 27)) /* 0.469309228 */,
  /* 6570 */ ((uint32_t)0x0782ae47 | ((uint32_t)(18) << 27)) /* 0.469404488 */,
  /* 6571 */ ((uint32_t)0x0783122c | ((uint32_t)(18) << 27)) /* 0.469499752 */,
  /* 6572 */ ((uint32_t)0x07837612 | ((uint32_t)(18) << 27)) /* 0.469595022 */,
  /* 6573 */ ((uint32_t)0x0783d9f9 | ((uint32_t)(18) << 27)) /* 0.469690296 */,
  /* 6574 */ ((uint32_t)0x07843de1 | ((uint32_t)(18) << 27)) /* 0.469785575 */,
  /* 6575 */ ((uint32_t)0x0784a1ca | ((uint32_t)(18) << 27)) /* 0.469880859 */,

  /* 6576 */ ((uint32_t)0x078505b5 | ((uint32_t)(18) << 27)) /* 0.469976148 */,
  /* 6577 */ ((uint32_t)0x078569a2 | ((uint32_t)(18) << 27)) /* 0.470071442 */,
  /* 6578 */ ((uint32_t)0x0785cd8f | ((uint32_t)(18) << 27)) /* 0.470166740 */,
  /* 6579 */ ((uint32_t)0x0786317e | ((uint32_t)(18) << 27)) /* 0.470262043 */,
  /* 6580 */ ((uint32_t)0x0786956e | ((uint32_t)(18) << 27)) /* 0.470357351 */,
  /* 6581 */ ((uint32_t)0x0786f95f | ((uint32_t)(18) << 27)) /* 0.470452664 */,
  /* 6582 */ ((uint32_t)0x07875d52 | ((uint32_t)(18) << 27)) /* 0.470547982 */,
  /* 6583 */ ((uint32_t)0x0787c146 | ((uint32_t)(18) << 27)) /* 0.470643305 */,
  /* 6584 */ ((uint32_t)0x0788253b | ((uint32_t)(18) << 27)) /* 0.470738632 */,
  /* 6585 */ ((uint32_t)0x07888932 | ((uint32_t)(18) << 27)) /* 0.470833964 */,
  /* 6586 */ ((uint32_t)0x0788ed2a | ((uint32_t)(18) << 27)) /* 0.470929301 */,
  /* 6587 */ ((uint32_t)0x07895123 | ((uint32_t)(18) << 27)) /* 0.471024643 */,
  /* 6588 */ ((uint32_t)0x0789b51d | ((uint32_t)(18) << 27)) /* 0.471119990 */,
  /* 6589 */ ((uint32_t)0x078a1919 | ((uint32_t)(18) << 27)) /* 0.471215341 */,
  /* 6590 */ ((uint32_t)0x078a7d16 | ((uint32_t)(18) << 27)) /* 0.471310698 */,
  /* 6591 */ ((uint32_t)0x078ae114 | ((uint32_t)(18) << 27)) /* 0.471406059 */,

  /* 6592 */ ((uint32_t)0x078b4514 | ((uint32_t)(18) << 27)) /* 0.471501425 */,
  /* 6593 */ ((uint32_t)0x078ba915 | ((uint32_t)(18) << 27)) /* 0.471596796 */,
  /* 6594 */ ((uint32_t)0x078c0d17 | ((uint32_t)(18) << 27)) /* 0.471692171 */,
  /* 6595 */ ((uint32_t)0x078c711a | ((uint32_t)(18) << 27)) /* 0.471787552 */,
  /* 6596 */ ((uint32_t)0x078cd51f | ((uint32_t)(18) << 27)) /* 0.471882937 */,
  /* 6597 */ ((uint32_t)0x078d3925 | ((uint32_t)(18) << 27)) /* 0.471978327 */,
  /* 6598 */ ((uint32_t)0x078d9d2d | ((uint32_t)(18) << 27)) /* 0.472073722 */,
  /* 6599 */ ((uint32_t)0x078e0135 | ((uint32_t)(18) << 27)) /* 0.472169122 */,
  /* 6600 */ ((uint32_t)0x078e653f | ((uint32_t)(18) << 27)) /* 0.472264527 */,
  /* 6601 */ ((uint32_t)0x078ec94b | ((uint32_t)(18) << 27)) /* 0.472359936 */,
  /* 6602 */ ((uint32_t)0x078f2d57 | ((uint32_t)(18) << 27)) /* 0.472455350 */,
  /* 6603 */ ((uint32_t)0x078f9165 | ((uint32_t)(18) << 27)) /* 0.472550769 */,
  /* 6604 */ ((uint32_t)0x078ff574 | ((uint32_t)(18) << 27)) /* 0.472646193 */,
  /* 6605 */ ((uint32_t)0x07905985 | ((uint32_t)(18) << 27)) /* 0.472741622 */,
  /* 6606 */ ((uint32_t)0x0790bd96 | ((uint32_t)(18) << 27)) /* 0.472837055 */,
  /* 6607 */ ((uint32_t)0x079121a9 | ((uint32_t)(18) << 27)) /* 0.472932493 */,

  /* 6608 */ ((uint32_t)0x079185be | ((uint32_t)(18) << 27)) /* 0.473027937 */,
  /* 6609 */ ((uint32_t)0x0791e9d3 | ((uint32_t)(18) << 27)) /* 0.473123384 */,
  /* 6610 */ ((uint32_t)0x07924dea | ((uint32_t)(18) << 27)) /* 0.473218837 */,
  /* 6611 */ ((uint32_t)0x0792b202 | ((uint32_t)(18) << 27)) /* 0.473314295 */,
  /* 6612 */ ((uint32_t)0x0793161c | ((uint32_t)(18) << 27)) /* 0.473409757 */,
  /* 6613 */ ((uint32_t)0x07937a37 | ((uint32_t)(18) << 27)) /* 0.473505224 */,
  /* 6614 */ ((uint32_t)0x0793de53 | ((uint32_t)(18) << 27)) /* 0.473600696 */,
  /* 6615 */ ((uint32_t)0x07944270 | ((uint32_t)(18) << 27)) /* 0.473696173 */,
  /* 6616 */ ((uint32_t)0x0794a68f | ((uint32_t)(18) << 27)) /* 0.473791655 */,
  /* 6617 */ ((uint32_t)0x07950aaf | ((uint32_t)(18) << 27)) /* 0.473887141 */,
  /* 6618 */ ((uint32_t)0x07956ed0 | ((uint32_t)(18) << 27)) /* 0.473982632 */,
  /* 6619 */ ((uint32_t)0x0795d2f2 | ((uint32_t)(18) << 27)) /* 0.474078128 */,
  /* 6620 */ ((uint32_t)0x07963716 | ((uint32_t)(18) << 27)) /* 0.474173629 */,
  /* 6621 */ ((uint32_t)0x07969b3b | ((uint32_t)(18) << 27)) /* 0.474269135 */,
  /* 6622 */ ((uint32_t)0x0796ff62 | ((uint32_t)(18) << 27)) /* 0.474364645 */,
  /* 6623 */ ((uint32_t)0x07976389 | ((uint32_t)(18) << 27)) /* 0.474460161 */,

  /* 6624 */ ((uint32_t)0x0797c7b2 | ((uint32_t)(18) << 27)) /* 0.474555681 */,
  /* 6625 */ ((uint32_t)0x07982bdd | ((uint32_t)(18) << 27)) /* 0.474651205 */,
  /* 6626 */ ((uint32_t)0x07989008 | ((uint32_t)(18) << 27)) /* 0.474746735 */,
  /* 6627 */ ((uint32_t)0x0798f435 | ((uint32_t)(18) << 27)) /* 0.474842270 */,
  /* 6628 */ ((uint32_t)0x07995863 | ((uint32_t)(18) << 27)) /* 0.474937809 */,
  /* 6629 */ ((uint32_t)0x0799bc92 | ((uint32_t)(18) << 27)) /* 0.475033353 */,
  /* 6630 */ ((uint32_t)0x079a20c3 | ((uint32_t)(18) << 27)) /* 0.475128902 */,
  /* 6631 */ ((uint32_t)0x079a84f5 | ((uint32_t)(18) << 27)) /* 0.475224456 */,
  /* 6632 */ ((uint32_t)0x079ae929 | ((uint32_t)(18) << 27)) /* 0.475320014 */,
  /* 6633 */ ((uint32_t)0x079b4d5d | ((uint32_t)(18) << 27)) /* 0.475415578 */,
  /* 6634 */ ((uint32_t)0x079bb193 | ((uint32_t)(18) << 27)) /* 0.475511146 */,
  /* 6635 */ ((uint32_t)0x079c15ca | ((uint32_t)(18) << 27)) /* 0.475606719 */,
  /* 6636 */ ((uint32_t)0x079c7a03 | ((uint32_t)(18) << 27)) /* 0.475702296 */,
  /* 6637 */ ((uint32_t)0x079cde3c | ((uint32_t)(18) << 27)) /* 0.475797879 */,
  /* 6638 */ ((uint32_t)0x079d4277 | ((uint32_t)(18) << 27)) /* 0.475893466 */,
  /* 6639 */ ((uint32_t)0x079da6b4 | ((uint32_t)(18) << 27)) /* 0.475989058 */,

  /* 6640 */ ((uint32_t)0x079e0af1 | ((uint32_t)(18) << 27)) /* 0.476084655 */,
  /* 6641 */ ((uint32_t)0x079e6f30 | ((uint32_t)(18) << 27)) /* 0.476180257 */,
  /* 6642 */ ((uint32_t)0x079ed370 | ((uint32_t)(18) << 27)) /* 0.476275863 */,
  /* 6643 */ ((uint32_t)0x079f37b2 | ((uint32_t)(18) << 27)) /* 0.476371475 */,
  /* 6644 */ ((uint32_t)0x079f9bf5 | ((uint32_t)(18) << 27)) /* 0.476467091 */,
  /* 6645 */ ((uint32_t)0x07a00039 | ((uint32_t)(18) << 27)) /* 0.476562712 */,
  /* 6646 */ ((uint32_t)0x07a0647e | ((uint32_t)(18) << 27)) /* 0.476658338 */,
  /* 6647 */ ((uint32_t)0x07a0c8c5 | ((uint32_t)(18) << 27)) /* 0.476753968 */,
  /* 6648 */ ((uint32_t)0x07a12d0c | ((uint32_t)(18) << 27)) /* 0.476849603 */,
  /* 6649 */ ((uint32_t)0x07a19156 | ((uint32_t)(18) << 27)) /* 0.476945243 */,
  /* 6650 */ ((uint32_t)0x07a1f5a0 | ((uint32_t)(18) << 27)) /* 0.477040888 */,
  /* 6651 */ ((uint32_t)0x07a259ec | ((uint32_t)(18) << 27)) /* 0.477136538 */,
  /* 6652 */ ((uint32_t)0x07a2be39 | ((uint32_t)(18) << 27)) /* 0.477232193 */,
  /* 6653 */ ((uint32_t)0x07a32287 | ((uint32_t)(18) << 27)) /* 0.477327852 */,
  /* 6654 */ ((uint32_t)0x07a386d7 | ((uint32_t)(18) << 27)) /* 0.477423516 */,
  /* 6655 */ ((uint32_t)0x07a3eb28 | ((uint32_t)(18) << 27)) /* 0.477519185 */,

  /* 6656 */ ((uint32_t)0x07a44f7a | ((uint32_t)(18) << 27)) /* 0.477614858 */,
  /* 6657 */ ((uint32_t)0x07a4b3ce | ((uint32_t)(18) << 27)) /* 0.477710537 */,
  /* 6658 */ ((uint32_t)0x07a51822 | ((uint32_t)(18) << 27)) /* 0.477806220 */,
  /* 6659 */ ((uint32_t)0x07a57c78 | ((uint32_t)(18) << 27)) /* 0.477901908 */,
  /* 6660 */ ((uint32_t)0x07a5e0d0 | ((uint32_t)(18) << 27)) /* 0.477997601 */,
  /* 6661 */ ((uint32_t)0x07a64528 | ((uint32_t)(18) << 27)) /* 0.478093299 */,
  /* 6662 */ ((uint32_t)0x07a6a982 | ((uint32_t)(18) << 27)) /* 0.478189001 */,
  /* 6663 */ ((uint32_t)0x07a70ddd | ((uint32_t)(18) << 27)) /* 0.478284708 */,
  /* 6664 */ ((uint32_t)0x07a7723a | ((uint32_t)(18) << 27)) /* 0.478380420 */,
  /* 6665 */ ((uint32_t)0x07a7d698 | ((uint32_t)(18) << 27)) /* 0.478476137 */,
  /* 6666 */ ((uint32_t)0x07a83af7 | ((uint32_t)(18) << 27)) /* 0.478571858 */,
  /* 6667 */ ((uint32_t)0x07a89f57 | ((uint32_t)(18) << 27)) /* 0.478667585 */,
  /* 6668 */ ((uint32_t)0x07a903b9 | ((uint32_t)(18) << 27)) /* 0.478763316 */,
  /* 6669 */ ((uint32_t)0x07a9681c | ((uint32_t)(18) << 27)) /* 0.478859052 */,
  /* 6670 */ ((uint32_t)0x07a9cc80 | ((uint32_t)(18) << 27)) /* 0.478954793 */,
  /* 6671 */ ((uint32_t)0x07aa30e5 | ((uint32_t)(18) << 27)) /* 0.479050538 */,

  /* 6672 */ ((uint32_t)0x07aa954c | ((uint32_t)(18) << 27)) /* 0.479146288 */,
  /* 6673 */ ((uint32_t)0x07aaf9b4 | ((uint32_t)(18) << 27)) /* 0.479242043 */,
  /* 6674 */ ((uint32_t)0x07ab5e1e | ((uint32_t)(18) << 27)) /* 0.479337803 */,
  /* 6675 */ ((uint32_t)0x07abc288 | ((uint32_t)(18) << 27)) /* 0.479433568 */,
  /* 6676 */ ((uint32_t)0x07ac26f4 | ((uint32_t)(18) << 27)) /* 0.479529337 */,
  /* 6677 */ ((uint32_t)0x07ac8b61 | ((uint32_t)(18) << 27)) /* 0.479625111 */,
  /* 6678 */ ((uint32_t)0x07acefd0 | ((uint32_t)(18) << 27)) /* 0.479720890 */,
  /* 6679 */ ((uint32_t)0x07ad543f | ((uint32_t)(18) << 27)) /* 0.479816674 */,
  /* 6680 */ ((uint32_t)0x07adb8b0 | ((uint32_t)(18) << 27)) /* 0.479912463 */,
  /* 6681 */ ((uint32_t)0x07ae1d23 | ((uint32_t)(18) << 27)) /* 0.480008256 */,
  /* 6682 */ ((uint32_t)0x07ae8196 | ((uint32_t)(18) << 27)) /* 0.480104054 */,
  /* 6683 */ ((uint32_t)0x07aee60b | ((uint32_t)(18) << 27)) /* 0.480199857 */,
  /* 6684 */ ((uint32_t)0x07af4a81 | ((uint32_t)(18) << 27)) /* 0.480295664 */,
  /* 6685 */ ((uint32_t)0x07afaef9 | ((uint32_t)(18) << 27)) /* 0.480391477 */,
  /* 6686 */ ((uint32_t)0x07b01372 | ((uint32_t)(18) << 27)) /* 0.480487294 */,
  /* 6687 */ ((uint32_t)0x07b077ec | ((uint32_t)(18) << 27)) /* 0.480583116 */,

  /* 6688 */ ((uint32_t)0x07b0dc67 | ((uint32_t)(18) << 27)) /* 0.480678943 */,
  /* 6689 */ ((uint32_t)0x07b140e4 | ((uint32_t)(18) << 27)) /* 0.480774774 */,
  /* 6690 */ ((uint32_t)0x07b1a561 | ((uint32_t)(18) << 27)) /* 0.480870611 */,
  /* 6691 */ ((uint32_t)0x07b209e1 | ((uint32_t)(18) << 27)) /* 0.480966452 */,
  /* 6692 */ ((uint32_t)0x07b26e61 | ((uint32_t)(18) << 27)) /* 0.481062298 */,
  /* 6693 */ ((uint32_t)0x07b2d2e3 | ((uint32_t)(18) << 27)) /* 0.481158148 */,
  /* 6694 */ ((uint32_t)0x07b33766 | ((uint32_t)(18) << 27)) /* 0.481254004 */,
  /* 6695 */ ((uint32_t)0x07b39bea | ((uint32_t)(18) << 27)) /* 0.481349864 */,
  /* 6696 */ ((uint32_t)0x07b4006f | ((uint32_t)(18) << 27)) /* 0.481445729 */,
  /* 6697 */ ((uint32_t)0x07b464f6 | ((uint32_t)(18) << 27)) /* 0.481541598 */,
  /* 6698 */ ((uint32_t)0x07b4c97e | ((uint32_t)(18) << 27)) /* 0.481637473 */,
  /* 6699 */ ((uint32_t)0x07b52e08 | ((uint32_t)(18) << 27)) /* 0.481733352 */,
  /* 6700 */ ((uint32_t)0x07b59292 | ((uint32_t)(18) << 27)) /* 0.481829236 */,
  /* 6701 */ ((uint32_t)0x07b5f71e | ((uint32_t)(18) << 27)) /* 0.481925125 */,
  /* 6702 */ ((uint32_t)0x07b65bac | ((uint32_t)(18) << 27)) /* 0.482021019 */,
  /* 6703 */ ((uint32_t)0x07b6c03a | ((uint32_t)(18) << 27)) /* 0.482116917 */,

  /* 6704 */ ((uint32_t)0x07b724ca | ((uint32_t)(18) << 27)) /* 0.482212820 */,
  /* 6705 */ ((uint32_t)0x07b7895b | ((uint32_t)(18) << 27)) /* 0.482308728 */,
  /* 6706 */ ((uint32_t)0x07b7eded | ((uint32_t)(18) << 27)) /* 0.482404640 */,
  /* 6707 */ ((uint32_t)0x07b85281 | ((uint32_t)(18) << 27)) /* 0.482500558 */,
  /* 6708 */ ((uint32_t)0x07b8b716 | ((uint32_t)(18) << 27)) /* 0.482596480 */,
  /* 6709 */ ((uint32_t)0x07b91bac | ((uint32_t)(18) << 27)) /* 0.482692407 */,
  /* 6710 */ ((uint32_t)0x07b98044 | ((uint32_t)(18) << 27)) /* 0.482788339 */,
  /* 6711 */ ((uint32_t)0x07b9e4dc | ((uint32_t)(18) << 27)) /* 0.482884275 */,
  /* 6712 */ ((uint32_t)0x07ba4976 | ((uint32_t)(18) << 27)) /* 0.482980216 */,
  /* 6713 */ ((uint32_t)0x07baae12 | ((uint32_t)(18) << 27)) /* 0.483076162 */,
  /* 6714 */ ((uint32_t)0x07bb12ae | ((uint32_t)(18) << 27)) /* 0.483172113 */,
  /* 6715 */ ((uint32_t)0x07bb774c | ((uint32_t)(18) << 27)) /* 0.483268069 */,
  /* 6716 */ ((uint32_t)0x07bbdbeb | ((uint32_t)(18) << 27)) /* 0.483364029 */,
  /* 6717 */ ((uint32_t)0x07bc408c | ((uint32_t)(18) << 27)) /* 0.483459994 */,
  /* 6718 */ ((uint32_t)0x07bca52d | ((uint32_t)(18) << 27)) /* 0.483555964 */,
  /* 6719 */ ((uint32_t)0x07bd09d0 | ((uint32_t)(18) << 27)) /* 0.483651939 */,

  /* 6720 */ ((uint32_t)0x07bd6e75 | ((uint32_t)(18) << 27)) /* 0.483747918 */,
  /* 6721 */ ((uint32_t)0x07bdd31a | ((uint32_t)(18) << 27)) /* 0.483843902 */,
  /* 6722 */ ((uint32_t)0x07be37c1 | ((uint32_t)(18) << 27)) /* 0.483939891 */,
  /* 6723 */ ((uint32_t)0x07be9c69 | ((uint32_t)(18) << 27)) /* 0.484035885 */,
  /* 6724 */ ((uint32_t)0x07bf0113 | ((uint32_t)(18) << 27)) /* 0.484131883 */,
  /* 6725 */ ((uint32_t)0x07bf65bd | ((uint32_t)(18) << 27)) /* 0.484227886 */,
  /* 6726 */ ((uint32_t)0x07bfca69 | ((uint32_t)(18) << 27)) /* 0.484323894 */,
  /* 6727 */ ((uint32_t)0x07c02f16 | ((uint32_t)(18) << 27)) /* 0.484419907 */,
  /* 6728 */ ((uint32_t)0x07c093c5 | ((uint32_t)(18) << 27)) /* 0.484515924 */,
  /* 6729 */ ((uint32_t)0x07c0f875 | ((uint32_t)(18) << 27)) /* 0.484611946 */,
  /* 6730 */ ((uint32_t)0x07c15d26 | ((uint32_t)(18) << 27)) /* 0.484707973 */,
  /* 6731 */ ((uint32_t)0x07c1c1d8 | ((uint32_t)(18) << 27)) /* 0.484804005 */,
  /* 6732 */ ((uint32_t)0x07c2268b | ((uint32_t)(18) << 27)) /* 0.484900041 */,
  /* 6733 */ ((uint32_t)0x07c28b40 | ((uint32_t)(18) << 27)) /* 0.484996083 */,
  /* 6734 */ ((uint32_t)0x07c2eff6 | ((uint32_t)(18) << 27)) /* 0.485092128 */,
  /* 6735 */ ((uint32_t)0x07c354ae | ((uint32_t)(18) << 27)) /* 0.485188179 */,

  /* 6736 */ ((uint32_t)0x07c3b967 | ((uint32_t)(18) << 27)) /* 0.485284235 */,
  /* 6737 */ ((uint32_t)0x07c41e21 | ((uint32_t)(18) << 27)) /* 0.485380295 */,
  /* 6738 */ ((uint32_t)0x07c482dc | ((uint32_t)(18) << 27)) /* 0.485476360 */,
  /* 6739 */ ((uint32_t)0x07c4e798 | ((uint32_t)(18) << 27)) /* 0.485572430 */,
  /* 6740 */ ((uint32_t)0x07c54c56 | ((uint32_t)(18) << 27)) /* 0.485668504 */,
  /* 6741 */ ((uint32_t)0x07c5b115 | ((uint32_t)(18) << 27)) /* 0.485764583 */,
  /* 6742 */ ((uint32_t)0x07c615d6 | ((uint32_t)(18) << 27)) /* 0.485860667 */,
  /* 6743 */ ((uint32_t)0x07c67a97 | ((uint32_t)(18) << 27)) /* 0.485956756 */,
  /* 6744 */ ((uint32_t)0x07c6df5a | ((uint32_t)(18) << 27)) /* 0.486052849 */,
  /* 6745 */ ((uint32_t)0x07c7441e | ((uint32_t)(18) << 27)) /* 0.486148948 */,
  /* 6746 */ ((uint32_t)0x07c7a8e4 | ((uint32_t)(18) << 27)) /* 0.486245051 */,
  /* 6747 */ ((uint32_t)0x07c80daa | ((uint32_t)(18) << 27)) /* 0.486341158 */,
  /* 6748 */ ((uint32_t)0x07c87272 | ((uint32_t)(18) << 27)) /* 0.486437271 */,
  /* 6749 */ ((uint32_t)0x07c8d73c | ((uint32_t)(18) << 27)) /* 0.486533388 */,
  /* 6750 */ ((uint32_t)0x07c93c06 | ((uint32_t)(18) << 27)) /* 0.486629510 */,
  /* 6751 */ ((uint32_t)0x07c9a0d2 | ((uint32_t)(18) << 27)) /* 0.486725637 */,

  /* 6752 */ ((uint32_t)0x07ca059f | ((uint32_t)(18) << 27)) /* 0.486821768 */,
  /* 6753 */ ((uint32_t)0x07ca6a6d | ((uint32_t)(18) << 27)) /* 0.486917905 */,
  /* 6754 */ ((uint32_t)0x07cacf3d | ((uint32_t)(18) << 27)) /* 0.487014045 */,
  /* 6755 */ ((uint32_t)0x07cb340e | ((uint32_t)(18) << 27)) /* 0.487110191 */,
  /* 6756 */ ((uint32_t)0x07cb98e0 | ((uint32_t)(18) << 27)) /* 0.487206342 */,
  /* 6757 */ ((uint32_t)0x07cbfdb4 | ((uint32_t)(18) << 27)) /* 0.487302497 */,
  /* 6758 */ ((uint32_t)0x07cc6288 | ((uint32_t)(18) << 27)) /* 0.487398657 */,
  /* 6759 */ ((uint32_t)0x07ccc75e | ((uint32_t)(18) << 27)) /* 0.487494821 */,
  /* 6760 */ ((uint32_t)0x07cd2c36 | ((uint32_t)(18) << 27)) /* 0.487590991 */,
  /* 6761 */ ((uint32_t)0x07cd910e | ((uint32_t)(18) << 27)) /* 0.487687165 */,
  /* 6762 */ ((uint32_t)0x07cdf5e8 | ((uint32_t)(18) << 27)) /* 0.487783344 */,
  /* 6763 */ ((uint32_t)0x07ce5ac3 | ((uint32_t)(18) << 27)) /* 0.487879528 */,
  /* 6764 */ ((uint32_t)0x07cebfa0 | ((uint32_t)(18) << 27)) /* 0.487975716 */,
  /* 6765 */ ((uint32_t)0x07cf247d | ((uint32_t)(18) << 27)) /* 0.488071909 */,
  /* 6766 */ ((uint32_t)0x07cf895c | ((uint32_t)(18) << 27)) /* 0.488168107 */,
  /* 6767 */ ((uint32_t)0x07cfee3c | ((uint32_t)(18) << 27)) /* 0.488264310 */,

  /* 6768 */ ((uint32_t)0x07d0531e | ((uint32_t)(18) << 27)) /* 0.488360517 */,
  /* 6769 */ ((uint32_t)0x07d0b801 | ((uint32_t)(18) << 27)) /* 0.488456729 */,
  /* 6770 */ ((uint32_t)0x07d11ce5 | ((uint32_t)(18) << 27)) /* 0.488552946 */,
  /* 6771 */ ((uint32_t)0x07d181ca | ((uint32_t)(18) << 27)) /* 0.488649167 */,
  /* 6772 */ ((uint32_t)0x07d1e6b0 | ((uint32_t)(18) << 27)) /* 0.488745394 */,
  /* 6773 */ ((uint32_t)0x07d24b98 | ((uint32_t)(18) << 27)) /* 0.488841625 */,
  /* 6774 */ ((uint32_t)0x07d2b081 | ((uint32_t)(18) << 27)) /* 0.488937860 */,
  /* 6775 */ ((uint32_t)0x07d3156c | ((uint32_t)(18) << 27)) /* 0.489034101 */,
  /* 6776 */ ((uint32_t)0x07d37a57 | ((uint32_t)(18) << 27)) /* 0.489130346 */,
  /* 6777 */ ((uint32_t)0x07d3df44 | ((uint32_t)(18) << 27)) /* 0.489226596 */,
  /* 6778 */ ((uint32_t)0x07d44432 | ((uint32_t)(18) << 27)) /* 0.489322851 */,
  /* 6779 */ ((uint32_t)0x07d4a922 | ((uint32_t)(18) << 27)) /* 0.489419110 */,
  /* 6780 */ ((uint32_t)0x07d50e13 | ((uint32_t)(18) << 27)) /* 0.489515375 */,
  /* 6781 */ ((uint32_t)0x07d57305 | ((uint32_t)(18) << 27)) /* 0.489611643 */,
  /* 6782 */ ((uint32_t)0x07d5d7f8 | ((uint32_t)(18) << 27)) /* 0.489707917 */,
  /* 6783 */ ((uint32_t)0x07d63cec | ((uint32_t)(18) << 27)) /* 0.489804195 */,

  /* 6784 */ ((uint32_t)0x07d6a1e2 | ((uint32_t)(18) << 27)) /* 0.489900479 */,
  /* 6785 */ ((uint32_t)0x07d706d9 | ((uint32_t)(18) << 27)) /* 0.489996766 */,
  /* 6786 */ ((uint32_t)0x07d76bd2 | ((uint32_t)(18) << 27)) /* 0.490093059 */,
  /* 6787 */ ((uint32_t)0x07d7d0cb | ((uint32_t)(18) << 27)) /* 0.490189356 */,
  /* 6788 */ ((uint32_t)0x07d835c6 | ((uint32_t)(18) << 27)) /* 0.490285658 */,
  /* 6789 */ ((uint32_t)0x07d89ac2 | ((uint32_t)(18) << 27)) /* 0.490381965 */,
  /* 6790 */ ((uint32_t)0x07d8ffc0 | ((uint32_t)(18) << 27)) /* 0.490478277 */,
  /* 6791 */ ((uint32_t)0x07d964be | ((uint32_t)(18) << 27)) /* 0.490574593 */,
  /* 6792 */ ((uint32_t)0x07d9c9be | ((uint32_t)(18) << 27)) /* 0.490670914 */,
  /* 6793 */ ((uint32_t)0x07da2ebf | ((uint32_t)(18) << 27)) /* 0.490767239 */,
  /* 6794 */ ((uint32_t)0x07da93c2 | ((uint32_t)(18) << 27)) /* 0.490863570 */,
  /* 6795 */ ((uint32_t)0x07daf8c6 | ((uint32_t)(18) << 27)) /* 0.490959905 */,
  /* 6796 */ ((uint32_t)0x07db5dcb | ((uint32_t)(18) << 27)) /* 0.491056245 */,
  /* 6797 */ ((uint32_t)0x07dbc2d1 | ((uint32_t)(18) << 27)) /* 0.491152589 */,
  /* 6798 */ ((uint32_t)0x07dc27d9 | ((uint32_t)(18) << 27)) /* 0.491248939 */,
  /* 6799 */ ((uint32_t)0x07dc8ce1 | ((uint32_t)(18) << 27)) /* 0.491345293 */,

  /* 6800 */ ((uint32_t)0x07dcf1ec | ((uint32_t)(18) << 27)) /* 0.491441651 */,
  /* 6801 */ ((uint32_t)0x07dd56f7 | ((uint32_t)(18) << 27)) /* 0.491538015 */,
  /* 6802 */ ((uint32_t)0x07ddbc04 | ((uint32_t)(18) << 27)) /* 0.491634383 */,
  /* 6803 */ ((uint32_t)0x07de2111 | ((uint32_t)(18) << 27)) /* 0.491730756 */,
  /* 6804 */ ((uint32_t)0x07de8621 | ((uint32_t)(18) << 27)) /* 0.491827134 */,
  /* 6805 */ ((uint32_t)0x07deeb31 | ((uint32_t)(18) << 27)) /* 0.491923516 */,
  /* 6806 */ ((uint32_t)0x07df5043 | ((uint32_t)(18) << 27)) /* 0.492019903 */,
  /* 6807 */ ((uint32_t)0x07dfb556 | ((uint32_t)(18) << 27)) /* 0.492116295 */,
  /* 6808 */ ((uint32_t)0x07e01a6a | ((uint32_t)(18) << 27)) /* 0.492212691 */,
  /* 6809 */ ((uint32_t)0x07e07f80 | ((uint32_t)(18) << 27)) /* 0.492309093 */,
  /* 6810 */ ((uint32_t)0x07e0e496 | ((uint32_t)(18) << 27)) /* 0.492405499 */,
  /* 6811 */ ((uint32_t)0x07e149ae | ((uint32_t)(18) << 27)) /* 0.492501909 */,
  /* 6812 */ ((uint32_t)0x07e1aec8 | ((uint32_t)(18) << 27)) /* 0.492598325 */,
  /* 6813 */ ((uint32_t)0x07e213e2 | ((uint32_t)(18) << 27)) /* 0.492694745 */,
  /* 6814 */ ((uint32_t)0x07e278fe | ((uint32_t)(18) << 27)) /* 0.492791170 */,
  /* 6815 */ ((uint32_t)0x07e2de1b | ((uint32_t)(18) << 27)) /* 0.492887599 */,

  /* 6816 */ ((uint32_t)0x07e3433a | ((uint32_t)(18) << 27)) /* 0.492984033 */,
  /* 6817 */ ((uint32_t)0x07e3a859 | ((uint32_t)(18) << 27)) /* 0.493080472 */,
  /* 6818 */ ((uint32_t)0x07e40d7a | ((uint32_t)(18) << 27)) /* 0.493176916 */,
  /* 6819 */ ((uint32_t)0x07e4729c | ((uint32_t)(18) << 27)) /* 0.493273365 */,
  /* 6820 */ ((uint32_t)0x07e4d7c0 | ((uint32_t)(18) << 27)) /* 0.493369818 */,
  /* 6821 */ ((uint32_t)0x07e53ce4 | ((uint32_t)(18) << 27)) /* 0.493466275 */,
  /* 6822 */ ((uint32_t)0x07e5a20a | ((uint32_t)(18) << 27)) /* 0.493562738 */,
  /* 6823 */ ((uint32_t)0x07e60732 | ((uint32_t)(18) << 27)) /* 0.493659205 */,
  /* 6824 */ ((uint32_t)0x07e66c5a | ((uint32_t)(18) << 27)) /* 0.493755677 */,
  /* 6825 */ ((uint32_t)0x07e6d184 | ((uint32_t)(18) << 27)) /* 0.493852154 */,
  /* 6826 */ ((uint32_t)0x07e736af | ((uint32_t)(18) << 27)) /* 0.493948635 */,
  /* 6827 */ ((uint32_t)0x07e79bdb | ((uint32_t)(18) << 27)) /* 0.494045122 */,
  /* 6828 */ ((uint32_t)0x07e80109 | ((uint32_t)(18) << 27)) /* 0.494141612 */,
  /* 6829 */ ((uint32_t)0x07e86638 | ((uint32_t)(18) << 27)) /* 0.494238108 */,
  /* 6830 */ ((uint32_t)0x07e8cb68 | ((uint32_t)(18) << 27)) /* 0.494334608 */,
  /* 6831 */ ((uint32_t)0x07e93099 | ((uint32_t)(18) << 27)) /* 0.494431113 */,

  /* 6832 */ ((uint32_t)0x07e995cc | ((uint32_t)(18) << 27)) /* 0.494527623 */,
  /* 6833 */ ((uint32_t)0x07e9fb00 | ((uint32_t)(18) << 27)) /* 0.494624137 */,
  /* 6834 */ ((uint32_t)0x07ea6035 | ((uint32_t)(18) << 27)) /* 0.494720656 */,
  /* 6835 */ ((uint32_t)0x07eac56b | ((uint32_t)(18) << 27)) /* 0.494817180 */,
  /* 6836 */ ((uint32_t)0x07eb2aa3 | ((uint32_t)(18) << 27)) /* 0.494913709 */,
  /* 6837 */ ((uint32_t)0x07eb8fdc | ((uint32_t)(18) << 27)) /* 0.495010242 */,
  /* 6838 */ ((uint32_t)0x07ebf516 | ((uint32_t)(18) << 27)) /* 0.495106780 */,
  /* 6839 */ ((uint32_t)0x07ec5a51 | ((uint32_t)(18) << 27)) /* 0.495203322 */,
  /* 6840 */ ((uint32_t)0x07ecbf8e | ((uint32_t)(18) << 27)) /* 0.495299870 */,
  /* 6841 */ ((uint32_t)0x07ed24cc | ((uint32_t)(18) << 27)) /* 0.495396422 */,
  /* 6842 */ ((uint32_t)0x07ed8a0b | ((uint32_t)(18) << 27)) /* 0.495492978 */,
  /* 6843 */ ((uint32_t)0x07edef4c | ((uint32_t)(18) << 27)) /* 0.495589540 */,
  /* 6844 */ ((uint32_t)0x07ee548e | ((uint32_t)(18) << 27)) /* 0.495686106 */,
  /* 6845 */ ((uint32_t)0x07eeb9d1 | ((uint32_t)(18) << 27)) /* 0.495782677 */,
  /* 6846 */ ((uint32_t)0x07ef1f15 | ((uint32_t)(18) << 27)) /* 0.495879252 */,
  /* 6847 */ ((uint32_t)0x07ef845b | ((uint32_t)(18) << 27)) /* 0.495975833 */,

  /* 6848 */ ((uint32_t)0x07efe9a1 | ((uint32_t)(18) << 27)) /* 0.496072418 */,
  /* 6849 */ ((uint32_t)0x07f04ee9 | ((uint32_t)(18) << 27)) /* 0.496169007 */,
  /* 6850 */ ((uint32_t)0x07f0b433 | ((uint32_t)(18) << 27)) /* 0.496265602 */,
  /* 6851 */ ((uint32_t)0x07f1197d | ((uint32_t)(18) << 27)) /* 0.496362201 */,
  /* 6852 */ ((uint32_t)0x07f17ec9 | ((uint32_t)(18) << 27)) /* 0.496458804 */,
  /* 6853 */ ((uint32_t)0x07f1e416 | ((uint32_t)(18) << 27)) /* 0.496555413 */,
  /* 6854 */ ((uint32_t)0x07f24965 | ((uint32_t)(18) << 27)) /* 0.496652026 */,
  /* 6855 */ ((uint32_t)0x07f2aeb5 | ((uint32_t)(18) << 27)) /* 0.496748644 */,
  /* 6856 */ ((uint32_t)0x07f31405 | ((uint32_t)(18) << 27)) /* 0.496845266 */,
  /* 6857 */ ((uint32_t)0x07f37958 | ((uint32_t)(18) << 27)) /* 0.496941894 */,
  /* 6858 */ ((uint32_t)0x07f3deab | ((uint32_t)(18) << 27)) /* 0.497038526 */,
  /* 6859 */ ((uint32_t)0x07f44400 | ((uint32_t)(18) << 27)) /* 0.497135162 */,
  /* 6860 */ ((uint32_t)0x07f4a956 | ((uint32_t)(18) << 27)) /* 0.497231804 */,
  /* 6861 */ ((uint32_t)0x07f50ead | ((uint32_t)(18) << 27)) /* 0.497328450 */,
  /* 6862 */ ((uint32_t)0x07f57405 | ((uint32_t)(18) << 27)) /* 0.497425100 */,
  /* 6863 */ ((uint32_t)0x07f5d95f | ((uint32_t)(18) << 27)) /* 0.497521756 */,

  /* 6864 */ ((uint32_t)0x07f63eba | ((uint32_t)(18) << 27)) /* 0.497618416 */,
  /* 6865 */ ((uint32_t)0x07f6a416 | ((uint32_t)(18) << 27)) /* 0.497715081 */,
  /* 6866 */ ((uint32_t)0x07f70974 | ((uint32_t)(18) << 27)) /* 0.497811750 */,
  /* 6867 */ ((uint32_t)0x07f76ed3 | ((uint32_t)(18) << 27)) /* 0.497908425 */,
  /* 6868 */ ((uint32_t)0x07f7d433 | ((uint32_t)(18) << 27)) /* 0.498005103 */,
  /* 6869 */ ((uint32_t)0x07f83994 | ((uint32_t)(18) << 27)) /* 0.498101787 */,
  /* 6870 */ ((uint32_t)0x07f89ef7 | ((uint32_t)(18) << 27)) /* 0.498198475 */,
  /* 6871 */ ((uint32_t)0x07f9045a | ((uint32_t)(18) << 27)) /* 0.498295168 */,
  /* 6872 */ ((uint32_t)0x07f969c0 | ((uint32_t)(18) << 27)) /* 0.498391866 */,
  /* 6873 */ ((uint32_t)0x07f9cf26 | ((uint32_t)(18) << 27)) /* 0.498488568 */,
  /* 6874 */ ((uint32_t)0x07fa348e | ((uint32_t)(18) << 27)) /* 0.498585275 */,
  /* 6875 */ ((uint32_t)0x07fa99f6 | ((uint32_t)(18) << 27)) /* 0.498681987 */,
  /* 6876 */ ((uint32_t)0x07faff60 | ((uint32_t)(18) << 27)) /* 0.498778704 */,
  /* 6877 */ ((uint32_t)0x07fb64cc | ((uint32_t)(18) << 27)) /* 0.498875425 */,
  /* 6878 */ ((uint32_t)0x07fbca38 | ((uint32_t)(18) << 27)) /* 0.498972150 */,
  /* 6879 */ ((uint32_t)0x07fc2fa6 | ((uint32_t)(18) << 27)) /* 0.499068881 */,

  /* 6880 */ ((uint32_t)0x07fc9516 | ((uint32_t)(18) << 27)) /* 0.499165616 */,
  /* 6881 */ ((uint32_t)0x07fcfa86 | ((uint32_t)(18) << 27)) /* 0.499262356 */,
  /* 6882 */ ((uint32_t)0x07fd5ff8 | ((uint32_t)(18) << 27)) /* 0.499359101 */,
  /* 6883 */ ((uint32_t)0x07fdc56b | ((uint32_t)(18) << 27)) /* 0.499455850 */,
  /* 6884 */ ((uint32_t)0x07fe2adf | ((uint32_t)(18) << 27)) /* 0.499552604 */,
  /* 6885 */ ((uint32_t)0x07fe9054 | ((uint32_t)(18) << 27)) /* 0.499649362 */,
  /* 6886 */ ((uint32_t)0x07fef5cb | ((uint32_t)(18) << 27)) /* 0.499746126 */,
  /* 6887 */ ((uint32_t)0x07ff5b43 | ((uint32_t)(18) << 27)) /* 0.499842894 */,
  /* 6888 */ ((uint32_t)0x07ffc0bc | ((uint32_t)(18) << 27)) /* 0.499939666 */,
  /* 6889 */ ((uint32_t)0x0400131b | ((uint32_t)(19) << 27)) /* 0.250018222 */,
  /* 6890 */ ((uint32_t)0x040045d9 | ((uint32_t)(19) << 27)) /* 0.250066613 */,
  /* 6891 */ ((uint32_t)0x04007897 | ((uint32_t)(19) << 27)) /* 0.250115006 */,
  /* 6892 */ ((uint32_t)0x0400ab57 | ((uint32_t)(19) << 27)) /* 0.250163402 */,
  /* 6893 */ ((uint32_t)0x0400de16 | ((uint32_t)(19) << 27)) /* 0.250211800 */,
  /* 6894 */ ((uint32_t)0x040110d7 | ((uint32_t)(19) << 27)) /* 0.250260200 */,
  /* 6895 */ ((uint32_t)0x04014398 | ((uint32_t)(19) << 27)) /* 0.250308603 */,

  /* 6896 */ ((uint32_t)0x04017659 | ((uint32_t)(19) << 27)) /* 0.250357008 */,
  /* 6897 */ ((uint32_t)0x0401a91c | ((uint32_t)(19) << 27)) /* 0.250405415 */,
  /* 6898 */ ((uint32_t)0x0401dbdf | ((uint32_t)(19) << 27)) /* 0.250453825 */,
  /* 6899 */ ((uint32_t)0x04020ea2 | ((uint32_t)(19) << 27)) /* 0.250502237 */,
  /* 6900 */ ((uint32_t)0x04024166 | ((uint32_t)(19) << 27)) /* 0.250550652 */,
  /* 6901 */ ((uint32_t)0x0402742b | ((uint32_t)(19) << 27)) /* 0.250599068 */,
  /* 6902 */ ((uint32_t)0x0402a6f0 | ((uint32_t)(19) << 27)) /* 0.250647488 */,
  /* 6903 */ ((uint32_t)0x0402d9b6 | ((uint32_t)(19) << 27)) /* 0.250695909 */,
  /* 6904 */ ((uint32_t)0x04030c7d | ((uint32_t)(19) << 27)) /* 0.250744333 */,
  /* 6905 */ ((uint32_t)0x04033f44 | ((uint32_t)(19) << 27)) /* 0.250792759 */,
  /* 6906 */ ((uint32_t)0x0403720c | ((uint32_t)(19) << 27)) /* 0.250841187 */,
  /* 6907 */ ((uint32_t)0x0403a4d5 | ((uint32_t)(19) << 27)) /* 0.250889618 */,
  /* 6908 */ ((uint32_t)0x0403d79e | ((uint32_t)(19) << 27)) /* 0.250938051 */,
  /* 6909 */ ((uint32_t)0x04040a68 | ((uint32_t)(19) << 27)) /* 0.250986487 */,
  /* 6910 */ ((uint32_t)0x04043d32 | ((uint32_t)(19) << 27)) /* 0.251034924 */,
  /* 6911 */ ((uint32_t)0x04046ffd | ((uint32_t)(19) << 27)) /* 0.251083365 */,

  /* 6912 */ ((uint32_t)0x0404a2c9 | ((uint32_t)(19) << 27)) /* 0.251131807 */,
  /* 6913 */ ((uint32_t)0x0404d595 | ((uint32_t)(19) << 27)) /* 0.251180252 */,
  /* 6914 */ ((uint32_t)0x04050862 | ((uint32_t)(19) << 27)) /* 0.251228699 */,
  /* 6915 */ ((uint32_t)0x04053b30 | ((uint32_t)(19) << 27)) /* 0.251277148 */,
  /* 6916 */ ((uint32_t)0x04056dfe | ((uint32_t)(19) << 27)) /* 0.251325600 */,
  /* 6917 */ ((uint32_t)0x0405a0cd | ((uint32_t)(19) << 27)) /* 0.251374054 */,
  /* 6918 */ ((uint32_t)0x0405d39c | ((uint32_t)(19) << 27)) /* 0.251422511 */,
  /* 6919 */ ((uint32_t)0x0406066c | ((uint32_t)(19) << 27)) /* 0.251470970 */,
  /* 6920 */ ((uint32_t)0x0406393d | ((uint32_t)(19) << 27)) /* 0.251519431 */,
  /* 6921 */ ((uint32_t)0x04066c0e | ((uint32_t)(19) << 27)) /* 0.251567894 */,
  /* 6922 */ ((uint32_t)0x04069ee0 | ((uint32_t)(19) << 27)) /* 0.251616360 */,
  /* 6923 */ ((uint32_t)0x0406d1b3 | ((uint32_t)(19) << 27)) /* 0.251664828 */,
  /* 6924 */ ((uint32_t)0x04070486 | ((uint32_t)(19) << 27)) /* 0.251713299 */,
  /* 6925 */ ((uint32_t)0x0407375a | ((uint32_t)(19) << 27)) /* 0.251761772 */,
  /* 6926 */ ((uint32_t)0x04076a2e | ((uint32_t)(19) << 27)) /* 0.251810247 */,
  /* 6927 */ ((uint32_t)0x04079d03 | ((uint32_t)(19) << 27)) /* 0.251858724 */,

  /* 6928 */ ((uint32_t)0x0407cfd9 | ((uint32_t)(19) << 27)) /* 0.251907204 */,
  /* 6929 */ ((uint32_t)0x040802af | ((uint32_t)(19) << 27)) /* 0.251955686 */,
  /* 6930 */ ((uint32_t)0x04083586 | ((uint32_t)(19) << 27)) /* 0.252004171 */,
  /* 6931 */ ((uint32_t)0x0408685e | ((uint32_t)(19) << 27)) /* 0.252052658 */,
  /* 6932 */ ((uint32_t)0x04089b36 | ((uint32_t)(19) << 27)) /* 0.252101147 */,
  /* 6933 */ ((uint32_t)0x0408ce0f | ((uint32_t)(19) << 27)) /* 0.252149638 */,
  /* 6934 */ ((uint32_t)0x040900e8 | ((uint32_t)(19) << 27)) /* 0.252198132 */,
  /* 6935 */ ((uint32_t)0x040933c2 | ((uint32_t)(19) << 27)) /* 0.252246628 */,
  /* 6936 */ ((uint32_t)0x0409669d | ((uint32_t)(19) << 27)) /* 0.252295127 */,
  /* 6937 */ ((uint32_t)0x04099978 | ((uint32_t)(19) << 27)) /* 0.252343627 */,
  /* 6938 */ ((uint32_t)0x0409cc54 | ((uint32_t)(19) << 27)) /* 0.252392131 */,
  /* 6939 */ ((uint32_t)0x0409ff31 | ((uint32_t)(19) << 27)) /* 0.252440636 */,
  /* 6940 */ ((uint32_t)0x040a320e | ((uint32_t)(19) << 27)) /* 0.252489144 */,
  /* 6941 */ ((uint32_t)0x040a64ec | ((uint32_t)(19) << 27)) /* 0.252537654 */,
  /* 6942 */ ((uint32_t)0x040a97cb | ((uint32_t)(19) << 27)) /* 0.252586166 */,
  /* 6943 */ ((uint32_t)0x040acaaa | ((uint32_t)(19) << 27)) /* 0.252634681 */,

  /* 6944 */ ((uint32_t)0x040afd89 | ((uint32_t)(19) << 27)) /* 0.252683198 */,
  /* 6945 */ ((uint32_t)0x040b306a | ((uint32_t)(19) << 27)) /* 0.252731718 */,
  /* 6946 */ ((uint32_t)0x040b634b | ((uint32_t)(19) << 27)) /* 0.252780240 */,
  /* 6947 */ ((uint32_t)0x040b962c | ((uint32_t)(19) << 27)) /* 0.252828764 */,
  /* 6948 */ ((uint32_t)0x040bc90e | ((uint32_t)(19) << 27)) /* 0.252877290 */,
  /* 6949 */ ((uint32_t)0x040bfbf1 | ((uint32_t)(19) << 27)) /* 0.252925819 */,
  /* 6950 */ ((uint32_t)0x040c2ed5 | ((uint32_t)(19) << 27)) /* 0.252974350 */,
  /* 6951 */ ((uint32_t)0x040c61b9 | ((uint32_t)(19) << 27)) /* 0.253022883 */,
  /* 6952 */ ((uint32_t)0x040c949e | ((uint32_t)(19) << 27)) /* 0.253071419 */,
  /* 6953 */ ((uint32_t)0x040cc783 | ((uint32_t)(19) << 27)) /* 0.253119957 */,
  /* 6954 */ ((uint32_t)0x040cfa69 | ((uint32_t)(19) << 27)) /* 0.253168498 */,
  /* 6955 */ ((uint32_t)0x040d2d4f | ((uint32_t)(19) << 27)) /* 0.253217040 */,
  /* 6956 */ ((uint32_t)0x040d6037 | ((uint32_t)(19) << 27)) /* 0.253265585 */,
  /* 6957 */ ((uint32_t)0x040d931e | ((uint32_t)(19) << 27)) /* 0.253314133 */,
  /* 6958 */ ((uint32_t)0x040dc607 | ((uint32_t)(19) << 27)) /* 0.253362682 */,
  /* 6959 */ ((uint32_t)0x040df8f0 | ((uint32_t)(19) << 27)) /* 0.253411234 */,

  /* 6960 */ ((uint32_t)0x040e2bda | ((uint32_t)(19) << 27)) /* 0.253459789 */,
  /* 6961 */ ((uint32_t)0x040e5ec4 | ((uint32_t)(19) << 27)) /* 0.253508345 */,
  /* 6962 */ ((uint32_t)0x040e91af | ((uint32_t)(19) << 27)) /* 0.253556904 */,
  /* 6963 */ ((uint32_t)0x040ec49b | ((uint32_t)(19) << 27)) /* 0.253605466 */,
  /* 6964 */ ((uint32_t)0x040ef787 | ((uint32_t)(19) << 27)) /* 0.253654029 */,
  /* 6965 */ ((uint32_t)0x040f2a74 | ((uint32_t)(19) << 27)) /* 0.253702595 */,
  /* 6966 */ ((uint32_t)0x040f5d61 | ((uint32_t)(19) << 27)) /* 0.253751164 */,
  /* 6967 */ ((uint32_t)0x040f904f | ((uint32_t)(19) << 27)) /* 0.253799734 */,
  /* 6968 */ ((uint32_t)0x040fc33e | ((uint32_t)(19) << 27)) /* 0.253848307 */,
  /* 6969 */ ((uint32_t)0x040ff62d | ((uint32_t)(19) << 27)) /* 0.253896883 */,
  /* 6970 */ ((uint32_t)0x0410291d | ((uint32_t)(19) << 27)) /* 0.253945460 */,
  /* 6971 */ ((uint32_t)0x04105c0e | ((uint32_t)(19) << 27)) /* 0.253994040 */,
  /* 6972 */ ((uint32_t)0x04108eff | ((uint32_t)(19) << 27)) /* 0.254042622 */,
  /* 6973 */ ((uint32_t)0x0410c1f1 | ((uint32_t)(19) << 27)) /* 0.254091207 */,
  /* 6974 */ ((uint32_t)0x0410f4e3 | ((uint32_t)(19) << 27)) /* 0.254139794 */,
  /* 6975 */ ((uint32_t)0x041127d6 | ((uint32_t)(19) << 27)) /* 0.254188383 */,

  /* 6976 */ ((uint32_t)0x04115aca | ((uint32_t)(19) << 27)) /* 0.254236974 */,
  /* 6977 */ ((uint32_t)0x04118dbe | ((uint32_t)(19) << 27)) /* 0.254285568 */,
  /* 6978 */ ((uint32_t)0x0411c0b3 | ((uint32_t)(19) << 27)) /* 0.254334165 */,
  /* 6979 */ ((uint32_t)0x0411f3a9 | ((uint32_t)(19) << 27)) /* 0.254382763 */,
  /* 6980 */ ((uint32_t)0x0412269f | ((uint32_t)(19) << 27)) /* 0.254431364 */,
  /* 6981 */ ((uint32_t)0x04125996 | ((uint32_t)(19) << 27)) /* 0.254479967 */,
  /* 6982 */ ((uint32_t)0x04128c8d | ((uint32_t)(19) << 27)) /* 0.254528572 */,
  /* 6983 */ ((uint32_t)0x0412bf85 | ((uint32_t)(19) << 27)) /* 0.254577180 */,
  /* 6984 */ ((uint32_t)0x0412f27e | ((uint32_t)(19) << 27)) /* 0.254625790 */,
  /* 6985 */ ((uint32_t)0x04132577 | ((uint32_t)(19) << 27)) /* 0.254674403 */,
  /* 6986 */ ((uint32_t)0x04135871 | ((uint32_t)(19) << 27)) /* 0.254723017 */,
  /* 6987 */ ((uint32_t)0x04138b6c | ((uint32_t)(19) << 27)) /* 0.254771635 */,
  /* 6988 */ ((uint32_t)0x0413be67 | ((uint32_t)(19) << 27)) /* 0.254820254 */,
  /* 6989 */ ((uint32_t)0x0413f163 | ((uint32_t)(19) << 27)) /* 0.254868876 */,
  /* 6990 */ ((uint32_t)0x0414245f | ((uint32_t)(19) << 27)) /* 0.254917500 */,
  /* 6991 */ ((uint32_t)0x0414575c | ((uint32_t)(19) << 27)) /* 0.254966126 */,

  /* 6992 */ ((uint32_t)0x04148a5a | ((uint32_t)(19) << 27)) /* 0.255014755 */,
  /* 6993 */ ((uint32_t)0x0414bd58 | ((uint32_t)(19) << 27)) /* 0.255063386 */,
  /* 6994 */ ((uint32_t)0x0414f057 | ((uint32_t)(19) << 27)) /* 0.255112019 */,
  /* 6995 */ ((uint32_t)0x04152356 | ((uint32_t)(19) << 27)) /* 0.255160655 */,
  /* 6996 */ ((uint32_t)0x04155657 | ((uint32_t)(19) << 27)) /* 0.255209292 */,
  /* 6997 */ ((uint32_t)0x04158957 | ((uint32_t)(19) << 27)) /* 0.255257933 */,
  /* 6998 */ ((uint32_t)0x0415bc59 | ((uint32_t)(19) << 27)) /* 0.255306575 */,
  /* 6999 */ ((uint32_t)0x0415ef5b | ((uint32_t)(19) << 27)) /* 0.255355220 */,
  /* 7000 */ ((uint32_t)0x0416225d | ((uint32_t)(19) << 27)) /* 0.255403867 */,
  /* 7001 */ ((uint32_t)0x04165561 | ((uint32_t)(19) << 27)) /* 0.255452517 */,
  /* 7002 */ ((uint32_t)0x04168864 | ((uint32_t)(19) << 27)) /* 0.255501169 */,
  /* 7003 */ ((uint32_t)0x0416bb69 | ((uint32_t)(19) << 27)) /* 0.255549823 */,
  /* 7004 */ ((uint32_t)0x0416ee6e | ((uint32_t)(19) << 27)) /* 0.255598479 */,
  /* 7005 */ ((uint32_t)0x04172174 | ((uint32_t)(19) << 27)) /* 0.255647138 */,
  /* 7006 */ ((uint32_t)0x0417547a | ((uint32_t)(19) << 27)) /* 0.255695799 */,
  /* 7007 */ ((uint32_t)0x04178781 | ((uint32_t)(19) << 27)) /* 0.255744463 */,

  /* 7008 */ ((uint32_t)0x0417ba89 | ((uint32_t)(19) << 27)) /* 0.255793128 */,
  /* 7009 */ ((uint32_t)0x0417ed91 | ((uint32_t)(19) << 27)) /* 0.255841796 */,
  /* 7010 */ ((uint32_t)0x0418209a | ((uint32_t)(19) << 27)) /* 0.255890467 */,
  /* 7011 */ ((uint32_t)0x041853a3 | ((uint32_t)(19) << 27)) /* 0.255939139 */,
  /* 7012 */ ((uint32_t)0x041886ad | ((uint32_t)(19) << 27)) /* 0.255987814 */,
  /* 7013 */ ((uint32_t)0x0418b9b8 | ((uint32_t)(19) << 27)) /* 0.256036492 */,
  /* 7014 */ ((uint32_t)0x0418ecc3 | ((uint32_t)(19) << 27)) /* 0.256085171 */,
  /* 7015 */ ((uint32_t)0x04191fcf | ((uint32_t)(19) << 27)) /* 0.256133853 */,
  /* 7016 */ ((uint32_t)0x041952dc | ((uint32_t)(19) << 27)) /* 0.256182537 */,
  /* 7017 */ ((uint32_t)0x041985e9 | ((uint32_t)(19) << 27)) /* 0.256231224 */,
  /* 7018 */ ((uint32_t)0x0419b8f7 | ((uint32_t)(19) << 27)) /* 0.256279913 */,
  /* 7019 */ ((uint32_t)0x0419ec05 | ((uint32_t)(19) << 27)) /* 0.256328604 */,
  /* 7020 */ ((uint32_t)0x041a1f15 | ((uint32_t)(19) << 27)) /* 0.256377297 */,
  /* 7021 */ ((uint32_t)0x041a5224 | ((uint32_t)(19) << 27)) /* 0.256425993 */,
  /* 7022 */ ((uint32_t)0x041a8534 | ((uint32_t)(19) << 27)) /* 0.256474691 */,
  /* 7023 */ ((uint32_t)0x041ab845 | ((uint32_t)(19) << 27)) /* 0.256523392 */,

  /* 7024 */ ((uint32_t)0x041aeb57 | ((uint32_t)(19) << 27)) /* 0.256572095 */,
  /* 7025 */ ((uint32_t)0x041b1e69 | ((uint32_t)(19) << 27)) /* 0.256620800 */,
  /* 7026 */ ((uint32_t)0x041b517c | ((uint32_t)(19) << 27)) /* 0.256669507 */,
  /* 7027 */ ((uint32_t)0x041b848f | ((uint32_t)(19) << 27)) /* 0.256718217 */,
  /* 7028 */ ((uint32_t)0x041bb7a3 | ((uint32_t)(19) << 27)) /* 0.256766929 */,
  /* 7029 */ ((uint32_t)0x041beab8 | ((uint32_t)(19) << 27)) /* 0.256815643 */,
  /* 7030 */ ((uint32_t)0x041c1dcd | ((uint32_t)(19) << 27)) /* 0.256864359 */,
  /* 7031 */ ((uint32_t)0x041c50e3 | ((uint32_t)(19) << 27)) /* 0.256913078 */,
  /* 7032 */ ((uint32_t)0x041c83fa | ((uint32_t)(19) << 27)) /* 0.256961800 */,
  /* 7033 */ ((uint32_t)0x041cb711 | ((uint32_t)(19) << 27)) /* 0.257010523 */,
  /* 7034 */ ((uint32_t)0x041cea28 | ((uint32_t)(19) << 27)) /* 0.257059249 */,
  /* 7035 */ ((uint32_t)0x041d1d41 | ((uint32_t)(19) << 27)) /* 0.257107977 */,
  /* 7036 */ ((uint32_t)0x041d505a | ((uint32_t)(19) << 27)) /* 0.257156708 */,
  /* 7037 */ ((uint32_t)0x041d8373 | ((uint32_t)(19) << 27)) /* 0.257205440 */,
  /* 7038 */ ((uint32_t)0x041db68e | ((uint32_t)(19) << 27)) /* 0.257254175 */,
  /* 7039 */ ((uint32_t)0x041de9a8 | ((uint32_t)(19) << 27)) /* 0.257302913 */,

  /* 7040 */ ((uint32_t)0x041e1cc4 | ((uint32_t)(19) << 27)) /* 0.257351652 */,
  /* 7041 */ ((uint32_t)0x041e4fe0 | ((uint32_t)(19) << 27)) /* 0.257400394 */,
  /* 7042 */ ((uint32_t)0x041e82fd | ((uint32_t)(19) << 27)) /* 0.257449139 */,
  /* 7043 */ ((uint32_t)0x041eb61a | ((uint32_t)(19) << 27)) /* 0.257497885 */,
  /* 7044 */ ((uint32_t)0x041ee938 | ((uint32_t)(19) << 27)) /* 0.257546634 */,
  /* 7045 */ ((uint32_t)0x041f1c57 | ((uint32_t)(19) << 27)) /* 0.257595386 */,
  /* 7046 */ ((uint32_t)0x041f4f76 | ((uint32_t)(19) << 27)) /* 0.257644139 */,
  /* 7047 */ ((uint32_t)0x041f8296 | ((uint32_t)(19) << 27)) /* 0.257692895 */,
  /* 7048 */ ((uint32_t)0x041fb5b6 | ((uint32_t)(19) << 27)) /* 0.257741653 */,
  /* 7049 */ ((uint32_t)0x041fe8d7 | ((uint32_t)(19) << 27)) /* 0.257790414 */,
  /* 7050 */ ((uint32_t)0x04201bf9 | ((uint32_t)(19) << 27)) /* 0.257839176 */,
  /* 7051 */ ((uint32_t)0x04204f1b | ((uint32_t)(19) << 27)) /* 0.257887941 */,
  /* 7052 */ ((uint32_t)0x0420823e | ((uint32_t)(19) << 27)) /* 0.257936709 */,
  /* 7053 */ ((uint32_t)0x0420b561 | ((uint32_t)(19) << 27)) /* 0.257985478 */,
  /* 7054 */ ((uint32_t)0x0420e885 | ((uint32_t)(19) << 27)) /* 0.258034250 */,
  /* 7055 */ ((uint32_t)0x04211baa | ((uint32_t)(19) << 27)) /* 0.258083025 */,

  /* 7056 */ ((uint32_t)0x04214ed0 | ((uint32_t)(19) << 27)) /* 0.258131801 */,
  /* 7057 */ ((uint32_t)0x042181f6 | ((uint32_t)(19) << 27)) /* 0.258180580 */,
  /* 7058 */ ((uint32_t)0x0421b51c | ((uint32_t)(19) << 27)) /* 0.258229361 */,
  /* 7059 */ ((uint32_t)0x0421e843 | ((uint32_t)(19) << 27)) /* 0.258278145 */,
  /* 7060 */ ((uint32_t)0x04221b6b | ((uint32_t)(19) << 27)) /* 0.258326931 */,
  /* 7061 */ ((uint32_t)0x04224e94 | ((uint32_t)(19) << 27)) /* 0.258375719 */,
  /* 7062 */ ((uint32_t)0x042281bd | ((uint32_t)(19) << 27)) /* 0.258424509 */,
  /* 7063 */ ((uint32_t)0x0422b4e6 | ((uint32_t)(19) << 27)) /* 0.258473302 */,
  /* 7064 */ ((uint32_t)0x0422e811 | ((uint32_t)(19) << 27)) /* 0.258522097 */,
  /* 7065 */ ((uint32_t)0x04231b3c | ((uint32_t)(19) << 27)) /* 0.258570894 */,
  /* 7066 */ ((uint32_t)0x04234e67 | ((uint32_t)(19) << 27)) /* 0.258619694 */,
  /* 7067 */ ((uint32_t)0x04238193 | ((uint32_t)(19) << 27)) /* 0.258668496 */,
  /* 7068 */ ((uint32_t)0x0423b4c0 | ((uint32_t)(19) << 27)) /* 0.258717300 */,
  /* 7069 */ ((uint32_t)0x0423e7ee | ((uint32_t)(19) << 27)) /* 0.258766106 */,
  /* 7070 */ ((uint32_t)0x04241b1c | ((uint32_t)(19) << 27)) /* 0.258814915 */,
  /* 7071 */ ((uint32_t)0x04244e4a | ((uint32_t)(19) << 27)) /* 0.258863726 */,

  /* 7072 */ ((uint32_t)0x04248179 | ((uint32_t)(19) << 27)) /* 0.258912540 */,
  /* 7073 */ ((uint32_t)0x0424b4a9 | ((uint32_t)(19) << 27)) /* 0.258961356 */,
  /* 7074 */ ((uint32_t)0x0424e7da | ((uint32_t)(19) << 27)) /* 0.259010174 */,
  /* 7075 */ ((uint32_t)0x04251b0b | ((uint32_t)(19) << 27)) /* 0.259058994 */,
  /* 7076 */ ((uint32_t)0x04254e3d | ((uint32_t)(19) << 27)) /* 0.259107817 */,
  /* 7077 */ ((uint32_t)0x0425816f | ((uint32_t)(19) << 27)) /* 0.259156642 */,
  /* 7078 */ ((uint32_t)0x0425b4a2 | ((uint32_t)(19) << 27)) /* 0.259205469 */,
  /* 7079 */ ((uint32_t)0x0425e7d6 | ((uint32_t)(19) << 27)) /* 0.259254298 */,
  /* 7080 */ ((uint32_t)0x04261b0a | ((uint32_t)(19) << 27)) /* 0.259303130 */,
  /* 7081 */ ((uint32_t)0x04264e3f | ((uint32_t)(19) << 27)) /* 0.259351964 */,
  /* 7082 */ ((uint32_t)0x04268174 | ((uint32_t)(19) << 27)) /* 0.259400801 */,
  /* 7083 */ ((uint32_t)0x0426b4aa | ((uint32_t)(19) << 27)) /* 0.259449639 */,
  /* 7084 */ ((uint32_t)0x0426e7e1 | ((uint32_t)(19) << 27)) /* 0.259498480 */,
  /* 7085 */ ((uint32_t)0x04271b18 | ((uint32_t)(19) << 27)) /* 0.259547324 */,
  /* 7086 */ ((uint32_t)0x04274e50 | ((uint32_t)(19) << 27)) /* 0.259596169 */,
  /* 7087 */ ((uint32_t)0x04278188 | ((uint32_t)(19) << 27)) /* 0.259645017 */,

  /* 7088 */ ((uint32_t)0x0427b4c2 | ((uint32_t)(19) << 27)) /* 0.259693868 */,
  /* 7089 */ ((uint32_t)0x0427e7fb | ((uint32_t)(19) << 27)) /* 0.259742720 */,
  /* 7090 */ ((uint32_t)0x04281b36 | ((uint32_t)(19) << 27)) /* 0.259791575 */,
  /* 7091 */ ((uint32_t)0x04284e71 | ((uint32_t)(19) << 27)) /* 0.259840432 */,
  /* 7092 */ ((uint32_t)0x042881ac | ((uint32_t)(19) << 27)) /* 0.259889291 */,
  /* 7093 */ ((uint32_t)0x0428b4e8 | ((uint32_t)(19) << 27)) /* 0.259938153 */,
  /* 7094 */ ((uint32_t)0x0428e825 | ((uint32_t)(19) << 27)) /* 0.259987017 */,
  /* 7095 */ ((uint32_t)0x04291b63 | ((uint32_t)(19) << 27)) /* 0.260035883 */,
  /* 7096 */ ((uint32_t)0x04294ea1 | ((uint32_t)(19) << 27)) /* 0.260084752 */,
  /* 7097 */ ((uint32_t)0x042981df | ((uint32_t)(19) << 27)) /* 0.260133623 */,
  /* 7098 */ ((uint32_t)0x0429b51f | ((uint32_t)(19) << 27)) /* 0.260182496 */,
  /* 7099 */ ((uint32_t)0x0429e85f | ((uint32_t)(19) << 27)) /* 0.260231372 */,
  /* 7100 */ ((uint32_t)0x042a1b9f | ((uint32_t)(19) << 27)) /* 0.260280249 */,
  /* 7101 */ ((uint32_t)0x042a4ee0 | ((uint32_t)(19) << 27)) /* 0.260329129 */,
  /* 7102 */ ((uint32_t)0x042a8222 | ((uint32_t)(19) << 27)) /* 0.260378012 */,
  /* 7103 */ ((uint32_t)0x042ab564 | ((uint32_t)(19) << 27)) /* 0.260426896 */,

  /* 7104 */ ((uint32_t)0x042ae8a7 | ((uint32_t)(19) << 27)) /* 0.260475783 */,
  /* 7105 */ ((uint32_t)0x042b1beb | ((uint32_t)(19) << 27)) /* 0.260524673 */,
  /* 7106 */ ((uint32_t)0x042b4f2f | ((uint32_t)(19) << 27)) /* 0.260573564 */,
  /* 7107 */ ((uint32_t)0x042b8274 | ((uint32_t)(19) << 27)) /* 0.260622458 */,
  /* 7108 */ ((uint32_t)0x042bb5ba | ((uint32_t)(19) << 27)) /* 0.260671354 */,
  /* 7109 */ ((uint32_t)0x042be900 | ((uint32_t)(19) << 27)) /* 0.260720252 */,
  /* 7110 */ ((uint32_t)0x042c1c46 | ((uint32_t)(19) << 27)) /* 0.260769153 */,
  /* 7111 */ ((uint32_t)0x042c4f8e | ((uint32_t)(19) << 27)) /* 0.260818056 */,
  /* 7112 */ ((uint32_t)0x042c82d6 | ((uint32_t)(19) << 27)) /* 0.260866961 */,
  /* 7113 */ ((uint32_t)0x042cb61e | ((uint32_t)(19) << 27)) /* 0.260915869 */,
  /* 7114 */ ((uint32_t)0x042ce967 | ((uint32_t)(19) << 27)) /* 0.260964779 */,
  /* 7115 */ ((uint32_t)0x042d1cb1 | ((uint32_t)(19) << 27)) /* 0.261013691 */,
  /* 7116 */ ((uint32_t)0x042d4ffb | ((uint32_t)(19) << 27)) /* 0.261062606 */,
  /* 7117 */ ((uint32_t)0x042d8346 | ((uint32_t)(19) << 27)) /* 0.261111522 */,
  /* 7118 */ ((uint32_t)0x042db692 | ((uint32_t)(19) << 27)) /* 0.261160441 */,
  /* 7119 */ ((uint32_t)0x042de9de | ((uint32_t)(19) << 27)) /* 0.261209363 */,

  /* 7120 */ ((uint32_t)0x042e1d2b | ((uint32_t)(19) << 27)) /* 0.261258286 */,
  /* 7121 */ ((uint32_t)0x042e5078 | ((uint32_t)(19) << 27)) /* 0.261307212 */,
  /* 7122 */ ((uint32_t)0x042e83c6 | ((uint32_t)(19) << 27)) /* 0.261356140 */,
  /* 7123 */ ((uint32_t)0x042eb715 | ((uint32_t)(19) << 27)) /* 0.261405071 */,
  /* 7124 */ ((uint32_t)0x042eea64 | ((uint32_t)(19) << 27)) /* 0.261454004 */,
  /* 7125 */ ((uint32_t)0x042f1db4 | ((uint32_t)(19) << 27)) /* 0.261502939 */,
  /* 7126 */ ((uint32_t)0x042f5105 | ((uint32_t)(19) << 27)) /* 0.261551876 */,
  /* 7127 */ ((uint32_t)0x042f8456 | ((uint32_t)(19) << 27)) /* 0.261600816 */,
  /* 7128 */ ((uint32_t)0x042fb7a8 | ((uint32_t)(19) << 27)) /* 0.261649758 */,
  /* 7129 */ ((uint32_t)0x042feafa | ((uint32_t)(19) << 27)) /* 0.261698702 */,
  /* 7130 */ ((uint32_t)0x04301e4d | ((uint32_t)(19) << 27)) /* 0.261747649 */,
  /* 7131 */ ((uint32_t)0x043051a1 | ((uint32_t)(19) << 27)) /* 0.261796597 */,
  /* 7132 */ ((uint32_t)0x043084f5 | ((uint32_t)(19) << 27)) /* 0.261845548 */,
  /* 7133 */ ((uint32_t)0x0430b84a | ((uint32_t)(19) << 27)) /* 0.261894502 */,
  /* 7134 */ ((uint32_t)0x0430eb9f | ((uint32_t)(19) << 27)) /* 0.261943458 */,
  /* 7135 */ ((uint32_t)0x04311ef5 | ((uint32_t)(19) << 27)) /* 0.261992416 */,

  /* 7136 */ ((uint32_t)0x0431524c | ((uint32_t)(19) << 27)) /* 0.262041376 */,
  /* 7137 */ ((uint32_t)0x043185a3 | ((uint32_t)(19) << 27)) /* 0.262090338 */,
  /* 7138 */ ((uint32_t)0x0431b8fb | ((uint32_t)(19) << 27)) /* 0.262139303 */,
  /* 7139 */ ((uint32_t)0x0431ec54 | ((uint32_t)(19) << 27)) /* 0.262188270 */,
  /* 7140 */ ((uint32_t)0x04321fad | ((uint32_t)(19) << 27)) /* 0.262237240 */,
  /* 7141 */ ((uint32_t)0x04325306 | ((uint32_t)(19) << 27)) /* 0.262286211 */,
  /* 7142 */ ((uint32_t)0x04328661 | ((uint32_t)(19) << 27)) /* 0.262335185 */,
  /* 7143 */ ((uint32_t)0x0432b9bc | ((uint32_t)(19) << 27)) /* 0.262384162 */,
  /* 7144 */ ((uint32_t)0x0432ed17 | ((uint32_t)(19) << 27)) /* 0.262433140 */,
  /* 7145 */ ((uint32_t)0x04332074 | ((uint32_t)(19) << 27)) /* 0.262482121 */,
  /* 7146 */ ((uint32_t)0x043353d0 | ((uint32_t)(19) << 27)) /* 0.262531104 */,
  /* 7147 */ ((uint32_t)0x0433872e | ((uint32_t)(19) << 27)) /* 0.262580089 */,
  /* 7148 */ ((uint32_t)0x0433ba8c | ((uint32_t)(19) << 27)) /* 0.262629077 */,
  /* 7149 */ ((uint32_t)0x0433edea | ((uint32_t)(19) << 27)) /* 0.262678067 */,
  /* 7150 */ ((uint32_t)0x0434214a | ((uint32_t)(19) << 27)) /* 0.262727059 */,
  /* 7151 */ ((uint32_t)0x043454aa | ((uint32_t)(19) << 27)) /* 0.262776054 */,

  /* 7152 */ ((uint32_t)0x0434880a | ((uint32_t)(19) << 27)) /* 0.262825051 */,
  /* 7153 */ ((uint32_t)0x0434bb6b | ((uint32_t)(19) << 27)) /* 0.262874050 */,
  /* 7154 */ ((uint32_t)0x0434eecd | ((uint32_t)(19) << 27)) /* 0.262923051 */,
  /* 7155 */ ((uint32_t)0x0435222f | ((uint32_t)(19) << 27)) /* 0.262972055 */,
  /* 7156 */ ((uint32_t)0x04355592 | ((uint32_t)(19) << 27)) /* 0.263021061 */,
  /* 7157 */ ((uint32_t)0x043588f6 | ((uint32_t)(19) << 27)) /* 0.263070069 */,
  /* 7158 */ ((uint32_t)0x0435bc5a | ((uint32_t)(19) << 27)) /* 0.263119079 */,
  /* 7159 */ ((uint32_t)0x0435efbf | ((uint32_t)(19) << 27)) /* 0.263168092 */,
  /* 7160 */ ((uint32_t)0x04362324 | ((uint32_t)(19) << 27)) /* 0.263217107 */,
  /* 7161 */ ((uint32_t)0x0436568a | ((uint32_t)(19) << 27)) /* 0.263266125 */,
  /* 7162 */ ((uint32_t)0x043689f1 | ((uint32_t)(19) << 27)) /* 0.263315144 */,
  /* 7163 */ ((uint32_t)0x0436bd58 | ((uint32_t)(19) << 27)) /* 0.263364166 */,
  /* 7164 */ ((uint32_t)0x0436f0c0 | ((uint32_t)(19) << 27)) /* 0.263413191 */,
  /* 7165 */ ((uint32_t)0x04372428 | ((uint32_t)(19) << 27)) /* 0.263462217 */,
  /* 7166 */ ((uint32_t)0x04375791 | ((uint32_t)(19) << 27)) /* 0.263511246 */,
  /* 7167 */ ((uint32_t)0x04378afb | ((uint32_t)(19) << 27)) /* 0.263560277 */,

  /* 7168 */ ((uint32_t)0x0437be65 | ((uint32_t)(19) << 27)) /* 0.263609310 */,
  /* 7169 */ ((uint32_t)0x0437f1d0 | ((uint32_t)(19) << 27)) /* 0.263658346 */,
  /* 7170 */ ((uint32_t)0x0438253c | ((uint32_t)(19) << 27)) /* 0.263707384 */,
  /* 7171 */ ((uint32_t)0x043858a8 | ((uint32_t)(19) << 27)) /* 0.263756424 */,
  /* 7172 */ ((uint32_t)0x04388c14 | ((uint32_t)(19) << 27)) /* 0.263805466 */,
  /* 7173 */ ((uint32_t)0x0438bf82 | ((uint32_t)(19) << 27)) /* 0.263854511 */,
  /* 7174 */ ((uint32_t)0x0438f2f0 | ((uint32_t)(19) << 27)) /* 0.263903558 */,
  /* 7175 */ ((uint32_t)0x0439265e | ((uint32_t)(19) << 27)) /* 0.263952607 */,
  /* 7176 */ ((uint32_t)0x043959cd | ((uint32_t)(19) << 27)) /* 0.264001659 */,
  /* 7177 */ ((uint32_t)0x04398d3d | ((uint32_t)(19) << 27)) /* 0.264050713 */,
  /* 7178 */ ((uint32_t)0x0439c0ae | ((uint32_t)(19) << 27)) /* 0.264099769 */,
  /* 7179 */ ((uint32_t)0x0439f41f | ((uint32_t)(19) << 27)) /* 0.264148827 */,
  /* 7180 */ ((uint32_t)0x043a2790 | ((uint32_t)(19) << 27)) /* 0.264197888 */,
  /* 7181 */ ((uint32_t)0x043a5b02 | ((uint32_t)(19) << 27)) /* 0.264246951 */,
  /* 7182 */ ((uint32_t)0x043a8e75 | ((uint32_t)(19) << 27)) /* 0.264296016 */,
  /* 7183 */ ((uint32_t)0x043ac1e9 | ((uint32_t)(19) << 27)) /* 0.264345084 */,

  /* 7184 */ ((uint32_t)0x043af55d | ((uint32_t)(19) << 27)) /* 0.264394153 */,
  /* 7185 */ ((uint32_t)0x043b28d2 | ((uint32_t)(19) << 27)) /* 0.264443225 */,
  /* 7186 */ ((uint32_t)0x043b5c47 | ((uint32_t)(19) << 27)) /* 0.264492300 */,
  /* 7187 */ ((uint32_t)0x043b8fbd | ((uint32_t)(19) << 27)) /* 0.264541376 */,
  /* 7188 */ ((uint32_t)0x043bc333 | ((uint32_t)(19) << 27)) /* 0.264590455 */,
  /* 7189 */ ((uint32_t)0x043bf6aa | ((uint32_t)(19) << 27)) /* 0.264639536 */,
  /* 7190 */ ((uint32_t)0x043c2a22 | ((uint32_t)(19) << 27)) /* 0.264688620 */,
  /* 7191 */ ((uint32_t)0x043c5d9a | ((uint32_t)(19) << 27)) /* 0.264737706 */,
  /* 7192 */ ((uint32_t)0x043c9113 | ((uint32_t)(19) << 27)) /* 0.264786794 */,
  /* 7193 */ ((uint32_t)0x043cc48d | ((uint32_t)(19) << 27)) /* 0.264835884 */,
  /* 7194 */ ((uint32_t)0x043cf807 | ((uint32_t)(19) << 27)) /* 0.264884976 */,
  /* 7195 */ ((uint32_t)0x043d2b82 | ((uint32_t)(19) << 27)) /* 0.264934071 */,
  /* 7196 */ ((uint32_t)0x043d5efd | ((uint32_t)(19) << 27)) /* 0.264983168 */,
  /* 7197 */ ((uint32_t)0x043d9279 | ((uint32_t)(19) << 27)) /* 0.265032268 */,
  /* 7198 */ ((uint32_t)0x043dc5f6 | ((uint32_t)(19) << 27)) /* 0.265081369 */,
  /* 7199 */ ((uint32_t)0x043df973 | ((uint32_t)(19) << 27)) /* 0.265130473 */,

  /* 7200 */ ((uint32_t)0x043e2cf1 | ((uint32_t)(19) << 27)) /* 0.265179580 */,
  /* 7201 */ ((uint32_t)0x043e6070 | ((uint32_t)(19) << 27)) /* 0.265228688 */,
  /* 7202 */ ((uint32_t)0x043e93ef | ((uint32_t)(19) << 27)) /* 0.265277799 */,
  /* 7203 */ ((uint32_t)0x043ec76e | ((uint32_t)(19) << 27)) /* 0.265326912 */,
  /* 7204 */ ((uint32_t)0x043efaef | ((uint32_t)(19) << 27)) /* 0.265376027 */,
  /* 7205 */ ((uint32_t)0x043f2e6f | ((uint32_t)(19) << 27)) /* 0.265425145 */,
  /* 7206 */ ((uint32_t)0x043f61f1 | ((uint32_t)(19) << 27)) /* 0.265474264 */,
  /* 7207 */ ((uint32_t)0x043f9573 | ((uint32_t)(19) << 27)) /* 0.265523387 */,
  /* 7208 */ ((uint32_t)0x043fc8f6 | ((uint32_t)(19) << 27)) /* 0.265572511 */,
  /* 7209 */ ((uint32_t)0x043ffc79 | ((uint32_t)(19) << 27)) /* 0.265621638 */,
  /* 7210 */ ((uint32_t)0x04402ffd | ((uint32_t)(19) << 27)) /* 0.265670766 */,
  /* 7211 */ ((uint32_t)0x04406382 | ((uint32_t)(19) << 27)) /* 0.265719898 */,
  /* 7212 */ ((uint32_t)0x04409707 | ((uint32_t)(19) << 27)) /* 0.265769031 */,
  /* 7213 */ ((uint32_t)0x0440ca8d | ((uint32_t)(19) << 27)) /* 0.265818167 */,
  /* 7214 */ ((uint32_t)0x0440fe13 | ((uint32_t)(19) << 27)) /* 0.265867305 */,
  /* 7215 */ ((uint32_t)0x0441319a | ((uint32_t)(19) << 27)) /* 0.265916445 */,

  /* 7216 */ ((uint32_t)0x04416522 | ((uint32_t)(19) << 27)) /* 0.265965588 */,
  /* 7217 */ ((uint32_t)0x044198aa | ((uint32_t)(19) << 27)) /* 0.266014732 */,
  /* 7218 */ ((uint32_t)0x0441cc33 | ((uint32_t)(19) << 27)) /* 0.266063880 */,
  /* 7219 */ ((uint32_t)0x0441ffbc | ((uint32_t)(19) << 27)) /* 0.266113029 */,
  /* 7220 */ ((uint32_t)0x04423346 | ((uint32_t)(19) << 27)) /* 0.266162181 */,
  /* 7221 */ ((uint32_t)0x044266d1 | ((uint32_t)(19) << 27)) /* 0.266211334 */,
  /* 7222 */ ((uint32_t)0x04429a5c | ((uint32_t)(19) << 27)) /* 0.266260491 */,
  /* 7223 */ ((uint32_t)0x0442cde8 | ((uint32_t)(19) << 27)) /* 0.266309649 */,
  /* 7224 */ ((uint32_t)0x04430174 | ((uint32_t)(19) << 27)) /* 0.266358810 */,
  /* 7225 */ ((uint32_t)0x04433501 | ((uint32_t)(19) << 27)) /* 0.266407973 */,
  /* 7226 */ ((uint32_t)0x0443688f | ((uint32_t)(19) << 27)) /* 0.266457138 */,
  /* 7227 */ ((uint32_t)0x04439c1d | ((uint32_t)(19) << 27)) /* 0.266506305 */,
  /* 7228 */ ((uint32_t)0x0443cfac | ((uint32_t)(19) << 27)) /* 0.266555475 */,
  /* 7229 */ ((uint32_t)0x0444033c | ((uint32_t)(19) << 27)) /* 0.266604647 */,
  /* 7230 */ ((uint32_t)0x044436cc | ((uint32_t)(19) << 27)) /* 0.266653822 */,
  /* 7231 */ ((uint32_t)0x04446a5d | ((uint32_t)(19) << 27)) /* 0.266702998 */,

  /* 7232 */ ((uint32_t)0x04449dee | ((uint32_t)(19) << 27)) /* 0.266752177 */,
  /* 7233 */ ((uint32_t)0x0444d180 | ((uint32_t)(19) << 27)) /* 0.266801358 */,
  /* 7234 */ ((uint32_t)0x04450513 | ((uint32_t)(19) << 27)) /* 0.266850541 */,
  /* 7235 */ ((uint32_t)0x044538a6 | ((uint32_t)(19) << 27)) /* 0.266899727 */,
  /* 7236 */ ((uint32_t)0x04456c39 | ((uint32_t)(19) << 27)) /* 0.266948915 */,
  /* 7237 */ ((uint32_t)0x04459fce | ((uint32_t)(19) << 27)) /* 0.266998105 */,
  /* 7238 */ ((uint32_t)0x0445d363 | ((uint32_t)(19) << 27)) /* 0.267047298 */,
  /* 7239 */ ((uint32_t)0x044606f8 | ((uint32_t)(19) << 27)) /* 0.267096492 */,
  /* 7240 */ ((uint32_t)0x04463a8f | ((uint32_t)(19) << 27)) /* 0.267145689 */,
  /* 7241 */ ((uint32_t)0x04466e25 | ((uint32_t)(19) << 27)) /* 0.267194888 */,
  /* 7242 */ ((uint32_t)0x0446a1bd | ((uint32_t)(19) << 27)) /* 0.267244090 */,
  /* 7243 */ ((uint32_t)0x0446d555 | ((uint32_t)(19) << 27)) /* 0.267293294 */,
  /* 7244 */ ((uint32_t)0x044708ee | ((uint32_t)(19) << 27)) /* 0.267342500 */,
  /* 7245 */ ((uint32_t)0x04473c87 | ((uint32_t)(19) << 27)) /* 0.267391708 */,
  /* 7246 */ ((uint32_t)0x04477021 | ((uint32_t)(19) << 27)) /* 0.267440919 */,
  /* 7247 */ ((uint32_t)0x0447a3bb | ((uint32_t)(19) << 27)) /* 0.267490131 */,

  /* 7248 */ ((uint32_t)0x0447d756 | ((uint32_t)(19) << 27)) /* 0.267539347 */,
  /* 7249 */ ((uint32_t)0x04480af2 | ((uint32_t)(19) << 27)) /* 0.267588564 */,
  /* 7250 */ ((uint32_t)0x04483e8e | ((uint32_t)(19) << 27)) /* 0.267637783 */,
  /* 7251 */ ((uint32_t)0x0448722b | ((uint32_t)(19) << 27)) /* 0.267687005 */,
  /* 7252 */ ((uint32_t)0x0448a5c9 | ((uint32_t)(19) << 27)) /* 0.267736229 */,
  /* 7253 */ ((uint32_t)0x0448d967 | ((uint32_t)(19) << 27)) /* 0.267785456 */,
  /* 7254 */ ((uint32_t)0x04490d05 | ((uint32_t)(19) << 27)) /* 0.267834685 */,
  /* 7255 */ ((uint32_t)0x044940a5 | ((uint32_t)(19) << 27)) /* 0.267883915 */,
  /* 7256 */ ((uint32_t)0x04497445 | ((uint32_t)(19) << 27)) /* 0.267933149 */,
  /* 7257 */ ((uint32_t)0x0449a7e5 | ((uint32_t)(19) << 27)) /* 0.267982384 */,
  /* 7258 */ ((uint32_t)0x0449db86 | ((uint32_t)(19) << 27)) /* 0.268031622 */,
  /* 7259 */ ((uint32_t)0x044a0f28 | ((uint32_t)(19) << 27)) /* 0.268080862 */,
  /* 7260 */ ((uint32_t)0x044a42ca | ((uint32_t)(19) << 27)) /* 0.268130104 */,
  /* 7261 */ ((uint32_t)0x044a766d | ((uint32_t)(19) << 27)) /* 0.268179349 */,
  /* 7262 */ ((uint32_t)0x044aaa11 | ((uint32_t)(19) << 27)) /* 0.268228595 */,
  /* 7263 */ ((uint32_t)0x044addb5 | ((uint32_t)(19) << 27)) /* 0.268277844 */,

  /* 7264 */ ((uint32_t)0x044b115a | ((uint32_t)(19) << 27)) /* 0.268327096 */,
  /* 7265 */ ((uint32_t)0x044b44ff | ((uint32_t)(19) << 27)) /* 0.268376349 */,
  /* 7266 */ ((uint32_t)0x044b78a5 | ((uint32_t)(19) << 27)) /* 0.268425605 */,
  /* 7267 */ ((uint32_t)0x044bac4c | ((uint32_t)(19) << 27)) /* 0.268474863 */,
  /* 7268 */ ((uint32_t)0x044bdff3 | ((uint32_t)(19) << 27)) /* 0.268524123 */,
  /* 7269 */ ((uint32_t)0x044c139b | ((uint32_t)(19) << 27)) /* 0.268573386 */,
  /* 7270 */ ((uint32_t)0x044c4743 | ((uint32_t)(19) << 27)) /* 0.268622651 */,
  /* 7271 */ ((uint32_t)0x044c7aec | ((uint32_t)(19) << 27)) /* 0.268671918 */,
  /* 7272 */ ((uint32_t)0x044cae96 | ((uint32_t)(19) << 27)) /* 0.268721187 */,
  /* 7273 */ ((uint32_t)0x044ce240 | ((uint32_t)(19) << 27)) /* 0.268770459 */,
  /* 7274 */ ((uint32_t)0x044d15eb | ((uint32_t)(19) << 27)) /* 0.268819733 */,
  /* 7275 */ ((uint32_t)0x044d4997 | ((uint32_t)(19) << 27)) /* 0.268869009 */,
  /* 7276 */ ((uint32_t)0x044d7d43 | ((uint32_t)(19) << 27)) /* 0.268918287 */,
  /* 7277 */ ((uint32_t)0x044db0ef | ((uint32_t)(19) << 27)) /* 0.268967568 */,
  /* 7278 */ ((uint32_t)0x044de49d | ((uint32_t)(19) << 27)) /* 0.269016851 */,
  /* 7279 */ ((uint32_t)0x044e184b | ((uint32_t)(19) << 27)) /* 0.269066136 */,

  /* 7280 */ ((uint32_t)0x044e4bf9 | ((uint32_t)(19) << 27)) /* 0.269115423 */,
  /* 7281 */ ((uint32_t)0x044e7fa8 | ((uint32_t)(19) << 27)) /* 0.269164713 */,
  /* 7282 */ ((uint32_t)0x044eb358 | ((uint32_t)(19) << 27)) /* 0.269214005 */,
  /* 7283 */ ((uint32_t)0x044ee708 | ((uint32_t)(19) << 27)) /* 0.269263299 */,
  /* 7284 */ ((uint32_t)0x044f1ab9 | ((uint32_t)(19) << 27)) /* 0.269312595 */,
  /* 7285 */ ((uint32_t)0x044f4e6b | ((uint32_t)(19) << 27)) /* 0.269361894 */,
  /* 7286 */ ((uint32_t)0x044f821d | ((uint32_t)(19) << 27)) /* 0.269411195 */,
  /* 7287 */ ((uint32_t)0x044fb5cf | ((uint32_t)(19) << 27)) /* 0.269460498 */,
  /* 7288 */ ((uint32_t)0x044fe983 | ((uint32_t)(19) << 27)) /* 0.269509804 */,
  /* 7289 */ ((uint32_t)0x04501d37 | ((uint32_t)(19) << 27)) /* 0.269559111 */,
  /* 7290 */ ((uint32_t)0x045050eb | ((uint32_t)(19) << 27)) /* 0.269608421 */,
  /* 7291 */ ((uint32_t)0x045084a0 | ((uint32_t)(19) << 27)) /* 0.269657734 */,
  /* 7292 */ ((uint32_t)0x0450b856 | ((uint32_t)(19) << 27)) /* 0.269707048 */,
  /* 7293 */ ((uint32_t)0x0450ec0d | ((uint32_t)(19) << 27)) /* 0.269756365 */,
  /* 7294 */ ((uint32_t)0x04511fc4 | ((uint32_t)(19) << 27)) /* 0.269805684 */,
  /* 7295 */ ((uint32_t)0x0451537b | ((uint32_t)(19) << 27)) /* 0.269855005 */,

  /* 7296 */ ((uint32_t)0x04518733 | ((uint32_t)(19) << 27)) /* 0.269904329 */,
  /* 7297 */ ((uint32_t)0x0451baec | ((uint32_t)(19) << 27)) /* 0.269953654 */,
  /* 7298 */ ((uint32_t)0x0451eea5 | ((uint32_t)(19) << 27)) /* 0.270002982 */,
  /* 7299 */ ((uint32_t)0x0452225f | ((uint32_t)(19) << 27)) /* 0.270052313 */,
  /* 7300 */ ((uint32_t)0x0452561a | ((uint32_t)(19) << 27)) /* 0.270101645 */,
  /* 7301 */ ((uint32_t)0x045289d5 | ((uint32_t)(19) << 27)) /* 0.270150980 */,
  /* 7302 */ ((uint32_t)0x0452bd91 | ((uint32_t)(19) << 27)) /* 0.270200317 */,
  /* 7303 */ ((uint32_t)0x0452f14d | ((uint32_t)(19) << 27)) /* 0.270249656 */,
  /* 7304 */ ((uint32_t)0x0453250a | ((uint32_t)(19) << 27)) /* 0.270298998 */,
  /* 7305 */ ((uint32_t)0x045358c8 | ((uint32_t)(19) << 27)) /* 0.270348341 */,
  /* 7306 */ ((uint32_t)0x04538c86 | ((uint32_t)(19) << 27)) /* 0.270397687 */,
  /* 7307 */ ((uint32_t)0x0453c045 | ((uint32_t)(19) << 27)) /* 0.270447036 */,
  /* 7308 */ ((uint32_t)0x0453f405 | ((uint32_t)(19) << 27)) /* 0.270496386 */,
  /* 7309 */ ((uint32_t)0x045427c5 | ((uint32_t)(19) << 27)) /* 0.270545739 */,
  /* 7310 */ ((uint32_t)0x04545b85 | ((uint32_t)(19) << 27)) /* 0.270595094 */,
  /* 7311 */ ((uint32_t)0x04548f46 | ((uint32_t)(19) << 27)) /* 0.270644451 */,

  /* 7312 */ ((uint32_t)0x0454c308 | ((uint32_t)(19) << 27)) /* 0.270693811 */,
  /* 7313 */ ((uint32_t)0x0454f6cb | ((uint32_t)(19) << 27)) /* 0.270743173 */,
  /* 7314 */ ((uint32_t)0x04552a8e | ((uint32_t)(19) << 27)) /* 0.270792537 */,
  /* 7315 */ ((uint32_t)0x04555e51 | ((uint32_t)(19) << 27)) /* 0.270841903 */,
  /* 7316 */ ((uint32_t)0x04559216 | ((uint32_t)(19) << 27)) /* 0.270891271 */,
  /* 7317 */ ((uint32_t)0x0455c5db | ((uint32_t)(19) << 27)) /* 0.270940642 */,
  /* 7318 */ ((uint32_t)0x0455f9a0 | ((uint32_t)(19) << 27)) /* 0.270990015 */,
  /* 7319 */ ((uint32_t)0x04562d66 | ((uint32_t)(19) << 27)) /* 0.271039390 */,
  /* 7320 */ ((uint32_t)0x0456612d | ((uint32_t)(19) << 27)) /* 0.271088768 */,
  /* 7321 */ ((uint32_t)0x045694f4 | ((uint32_t)(19) << 27)) /* 0.271138148 */,
  /* 7322 */ ((uint32_t)0x0456c8bc | ((uint32_t)(19) << 27)) /* 0.271187530 */,
  /* 7323 */ ((uint32_t)0x0456fc84 | ((uint32_t)(19) << 27)) /* 0.271236914 */,
  /* 7324 */ ((uint32_t)0x0457304e | ((uint32_t)(19) << 27)) /* 0.271286301 */,
  /* 7325 */ ((uint32_t)0x04576417 | ((uint32_t)(19) << 27)) /* 0.271335689 */,
  /* 7326 */ ((uint32_t)0x045797e2 | ((uint32_t)(19) << 27)) /* 0.271385080 */,
  /* 7327 */ ((uint32_t)0x0457cbac | ((uint32_t)(19) << 27)) /* 0.271434474 */,

  /* 7328 */ ((uint32_t)0x0457ff78 | ((uint32_t)(19) << 27)) /* 0.271483869 */,
  /* 7329 */ ((uint32_t)0x04583344 | ((uint32_t)(19) << 27)) /* 0.271533267 */,
  /* 7330 */ ((uint32_t)0x04586711 | ((uint32_t)(19) << 27)) /* 0.271582667 */,
  /* 7331 */ ((uint32_t)0x04589ade | ((uint32_t)(19) << 27)) /* 0.271632069 */,
  /* 7332 */ ((uint32_t)0x0458ceac | ((uint32_t)(19) << 27)) /* 0.271681474 */,
  /* 7333 */ ((uint32_t)0x0459027b | ((uint32_t)(19) << 27)) /* 0.271730880 */,
  /* 7334 */ ((uint32_t)0x0459364a | ((uint32_t)(19) << 27)) /* 0.271780289 */,
  /* 7335 */ ((uint32_t)0x04596a19 | ((uint32_t)(19) << 27)) /* 0.271829701 */,
  /* 7336 */ ((uint32_t)0x04599dea | ((uint32_t)(19) << 27)) /* 0.271879114 */,
  /* 7337 */ ((uint32_t)0x0459d1bb | ((uint32_t)(19) << 27)) /* 0.271928530 */,
  /* 7338 */ ((uint32_t)0x045a058c | ((uint32_t)(19) << 27)) /* 0.271977948 */,
  /* 7339 */ ((uint32_t)0x045a395e | ((uint32_t)(19) << 27)) /* 0.272027368 */,
  /* 7340 */ ((uint32_t)0x045a6d31 | ((uint32_t)(19) << 27)) /* 0.272076790 */,
  /* 7341 */ ((uint32_t)0x045aa104 | ((uint32_t)(19) << 27)) /* 0.272126215 */,
  /* 7342 */ ((uint32_t)0x045ad4d8 | ((uint32_t)(19) << 27)) /* 0.272175642 */,
  /* 7343 */ ((uint32_t)0x045b08ad | ((uint32_t)(19) << 27)) /* 0.272225071 */,

  /* 7344 */ ((uint32_t)0x045b3c82 | ((uint32_t)(19) << 27)) /* 0.272274503 */,
  /* 7345 */ ((uint32_t)0x045b7058 | ((uint32_t)(19) << 27)) /* 0.272323936 */,
  /* 7346 */ ((uint32_t)0x045ba42e | ((uint32_t)(19) << 27)) /* 0.272373372 */,
  /* 7347 */ ((uint32_t)0x045bd805 | ((uint32_t)(19) << 27)) /* 0.272422810 */,
  /* 7348 */ ((uint32_t)0x045c0bdd | ((uint32_t)(19) << 27)) /* 0.272472251 */,
  /* 7349 */ ((uint32_t)0x045c3fb5 | ((uint32_t)(19) << 27)) /* 0.272521693 */,
  /* 7350 */ ((uint32_t)0x045c738e | ((uint32_t)(19) << 27)) /* 0.272571138 */,
  /* 7351 */ ((uint32_t)0x045ca767 | ((uint32_t)(19) << 27)) /* 0.272620585 */,
  /* 7352 */ ((uint32_t)0x045cdb41 | ((uint32_t)(19) << 27)) /* 0.272670035 */,
  /* 7353 */ ((uint32_t)0x045d0f1b | ((uint32_t)(19) << 27)) /* 0.272719486 */,
  /* 7354 */ ((uint32_t)0x045d42f7 | ((uint32_t)(19) << 27)) /* 0.272768940 */,
  /* 7355 */ ((uint32_t)0x045d76d2 | ((uint32_t)(19) << 27)) /* 0.272818396 */,
  /* 7356 */ ((uint32_t)0x045daaaf | ((uint32_t)(19) << 27)) /* 0.272867855 */,
  /* 7357 */ ((uint32_t)0x045dde8c | ((uint32_t)(19) << 27)) /* 0.272917315 */,
  /* 7358 */ ((uint32_t)0x045e1269 | ((uint32_t)(19) << 27)) /* 0.272966778 */,
  /* 7359 */ ((uint32_t)0x045e4647 | ((uint32_t)(19) << 27)) /* 0.273016243 */,

  /* 7360 */ ((uint32_t)0x045e7a26 | ((uint32_t)(19) << 27)) /* 0.273065710 */,
  /* 7361 */ ((uint32_t)0x045eae06 | ((uint32_t)(19) << 27)) /* 0.273115180 */,
  /* 7362 */ ((uint32_t)0x045ee1e6 | ((uint32_t)(19) << 27)) /* 0.273164652 */,
  /* 7363 */ ((uint32_t)0x045f15c6 | ((uint32_t)(19) << 27)) /* 0.273214126 */,
  /* 7364 */ ((uint32_t)0x045f49a7 | ((uint32_t)(19) << 27)) /* 0.273263602 */,
  /* 7365 */ ((uint32_t)0x045f7d89 | ((uint32_t)(19) << 27)) /* 0.273313081 */,
  /* 7366 */ ((uint32_t)0x045fb16c | ((uint32_t)(19) << 27)) /* 0.273362561 */,
  /* 7367 */ ((uint32_t)0x045fe54f | ((uint32_t)(19) << 27)) /* 0.273412044 */,
  /* 7368 */ ((uint32_t)0x04601932 | ((uint32_t)(19) << 27)) /* 0.273461530 */,
  /* 7369 */ ((uint32_t)0x04604d16 | ((uint32_t)(19) << 27)) /* 0.273511017 */,
  /* 7370 */ ((uint32_t)0x046080fb | ((uint32_t)(19) << 27)) /* 0.273560507 */,
  /* 7371 */ ((uint32_t)0x0460b4e1 | ((uint32_t)(19) << 27)) /* 0.273609999 */,
  /* 7372 */ ((uint32_t)0x0460e8c7 | ((uint32_t)(19) << 27)) /* 0.273659493 */,
  /* 7373 */ ((uint32_t)0x04611cad | ((uint32_t)(19) << 27)) /* 0.273708989 */,
  /* 7374 */ ((uint32_t)0x04615094 | ((uint32_t)(19) << 27)) /* 0.273758488 */,
  /* 7375 */ ((uint32_t)0x0461847c | ((uint32_t)(19) << 27)) /* 0.273807989 */,

  /* 7376 */ ((uint32_t)0x0461b864 | ((uint32_t)(19) << 27)) /* 0.273857492 */,
  /* 7377 */ ((uint32_t)0x0461ec4d | ((uint32_t)(19) << 27)) /* 0.273906997 */,
  /* 7378 */ ((uint32_t)0x04622037 | ((uint32_t)(19) << 27)) /* 0.273956505 */,
  /* 7379 */ ((uint32_t)0x04625421 | ((uint32_t)(19) << 27)) /* 0.274006015 */,
  /* 7380 */ ((uint32_t)0x0462880c | ((uint32_t)(19) << 27)) /* 0.274055527 */,
  /* 7381 */ ((uint32_t)0x0462bbf7 | ((uint32_t)(19) << 27)) /* 0.274105041 */,
  /* 7382 */ ((uint32_t)0x0462efe3 | ((uint32_t)(19) << 27)) /* 0.274154558 */,
  /* 7383 */ ((uint32_t)0x046323d0 | ((uint32_t)(19) << 27)) /* 0.274204076 */,
  /* 7384 */ ((uint32_t)0x046357bd | ((uint32_t)(19) << 27)) /* 0.274253597 */,
  /* 7385 */ ((uint32_t)0x04638bab | ((uint32_t)(19) << 27)) /* 0.274303121 */,
  /* 7386 */ ((uint32_t)0x0463bf99 | ((uint32_t)(19) << 27)) /* 0.274352646 */,
  /* 7387 */ ((uint32_t)0x0463f388 | ((uint32_t)(19) << 27)) /* 0.274402174 */,
  /* 7388 */ ((uint32_t)0x04642778 | ((uint32_t)(19) << 27)) /* 0.274451704 */,
  /* 7389 */ ((uint32_t)0x04645b68 | ((uint32_t)(19) << 27)) /* 0.274501236 */,
  /* 7390 */ ((uint32_t)0x04648f59 | ((uint32_t)(19) << 27)) /* 0.274550771 */,
  /* 7391 */ ((uint32_t)0x0464c34a | ((uint32_t)(19) << 27)) /* 0.274600307 */,

  /* 7392 */ ((uint32_t)0x0464f73c | ((uint32_t)(19) << 27)) /* 0.274649846 */,
  /* 7393 */ ((uint32_t)0x04652b2f | ((uint32_t)(19) << 27)) /* 0.274699387 */,
  /* 7394 */ ((uint32_t)0x04655f22 | ((uint32_t)(19) << 27)) /* 0.274748931 */,
  /* 7395 */ ((uint32_t)0x04659316 | ((uint32_t)(19) << 27)) /* 0.274798476 */,
  /* 7396 */ ((uint32_t)0x0465c70a | ((uint32_t)(19) << 27)) /* 0.274848024 */,
  /* 7397 */ ((uint32_t)0x0465faff | ((uint32_t)(19) << 27)) /* 0.274897574 */,
  /* 7398 */ ((uint32_t)0x04662ef5 | ((uint32_t)(19) << 27)) /* 0.274947126 */,
  /* 7399 */ ((uint32_t)0x046662eb | ((uint32_t)(19) << 27)) /* 0.274996681 */,
  /* 7400 */ ((uint32_t)0x046696e2 | ((uint32_t)(19) << 27)) /* 0.275046238 */,
  /* 7401 */ ((uint32_t)0x0466cad9 | ((uint32_t)(19) << 27)) /* 0.275095797 */,
  /* 7402 */ ((uint32_t)0x0466fed1 | ((uint32_t)(19) << 27)) /* 0.275145358 */,
  /* 7403 */ ((uint32_t)0x046732ca | ((uint32_t)(19) << 27)) /* 0.275194921 */,
  /* 7404 */ ((uint32_t)0x046766c3 | ((uint32_t)(19) << 27)) /* 0.275244487 */,
  /* 7405 */ ((uint32_t)0x04679abd | ((uint32_t)(19) << 27)) /* 0.275294055 */,
  /* 7406 */ ((uint32_t)0x0467ceb7 | ((uint32_t)(19) << 27)) /* 0.275343625 */,
  /* 7407 */ ((uint32_t)0x046802b2 | ((uint32_t)(19) << 27)) /* 0.275393198 */,

  /* 7408 */ ((uint32_t)0x046836ae | ((uint32_t)(19) << 27)) /* 0.275442772 */,
  /* 7409 */ ((uint32_t)0x04686aaa | ((uint32_t)(19) << 27)) /* 0.275492349 */,
  /* 7410 */ ((uint32_t)0x04689ea7 | ((uint32_t)(19) << 27)) /* 0.275541928 */,
  /* 7411 */ ((uint32_t)0x0468d2a4 | ((uint32_t)(19) << 27)) /* 0.275591509 */,
  /* 7412 */ ((uint32_t)0x046906a2 | ((uint32_t)(19) << 27)) /* 0.275641093 */,
  /* 7413 */ ((uint32_t)0x04693aa1 | ((uint32_t)(19) << 27)) /* 0.275690679 */,
  /* 7414 */ ((uint32_t)0x04696ea0 | ((uint32_t)(19) << 27)) /* 0.275740267 */,
  /* 7415 */ ((uint32_t)0x0469a2a0 | ((uint32_t)(19) << 27)) /* 0.275789857 */,
  /* 7416 */ ((uint32_t)0x0469d6a0 | ((uint32_t)(19) << 27)) /* 0.275839449 */,
  /* 7417 */ ((uint32_t)0x046a0aa1 | ((uint32_t)(19) << 27)) /* 0.275889044 */,
  /* 7418 */ ((uint32_t)0x046a3ea3 | ((uint32_t)(19) << 27)) /* 0.275938641 */,
  /* 7419 */ ((uint32_t)0x046a72a5 | ((uint32_t)(19) << 27)) /* 0.275988240 */,
  /* 7420 */ ((uint32_t)0x046aa6a8 | ((uint32_t)(19) << 27)) /* 0.276037842 */,
  /* 7421 */ ((uint32_t)0x046adaab | ((uint32_t)(19) << 27)) /* 0.276087445 */,
  /* 7422 */ ((uint32_t)0x046b0eaf | ((uint32_t)(19) << 27)) /* 0.276137051 */,
  /* 7423 */ ((uint32_t)0x046b42b3 | ((uint32_t)(19) << 27)) /* 0.276186659 */,

  /* 7424 */ ((uint32_t)0x046b76b9 | ((uint32_t)(19) << 27)) /* 0.276236269 */,
  /* 7425 */ ((uint32_t)0x046baabe | ((uint32_t)(19) << 27)) /* 0.276285882 */,
  /* 7426 */ ((uint32_t)0x046bdec5 | ((uint32_t)(19) << 27)) /* 0.276335497 */,
  /* 7427 */ ((uint32_t)0x046c12cc | ((uint32_t)(19) << 27)) /* 0.276385113 */,
  /* 7428 */ ((uint32_t)0x046c46d3 | ((uint32_t)(19) << 27)) /* 0.276434733 */,
  /* 7429 */ ((uint32_t)0x046c7adb | ((uint32_t)(19) << 27)) /* 0.276484354 */,
  /* 7430 */ ((uint32_t)0x046caee4 | ((uint32_t)(19) << 27)) /* 0.276533978 */,
  /* 7431 */ ((uint32_t)0x046ce2ee | ((uint32_t)(19) << 27)) /* 0.276583604 */,
  /* 7432 */ ((uint32_t)0x046d16f7 | ((uint32_t)(19) << 27)) /* 0.276633232 */,
  /* 7433 */ ((uint32_t)0x046d4b02 | ((uint32_t)(19) << 27)) /* 0.276682862 */,
  /* 7434 */ ((uint32_t)0x046d7f0d | ((uint32_t)(19) << 27)) /* 0.276732495 */,
  /* 7435 */ ((uint32_t)0x046db319 | ((uint32_t)(19) << 27)) /* 0.276782129 */,
  /* 7436 */ ((uint32_t)0x046de725 | ((uint32_t)(19) << 27)) /* 0.276831766 */,
  /* 7437 */ ((uint32_t)0x046e1b32 | ((uint32_t)(19) << 27)) /* 0.276881406 */,
  /* 7438 */ ((uint32_t)0x046e4f40 | ((uint32_t)(19) << 27)) /* 0.276931047 */,
  /* 7439 */ ((uint32_t)0x046e834e | ((uint32_t)(19) << 27)) /* 0.276980691 */,

  /* 7440 */ ((uint32_t)0x046eb75c | ((uint32_t)(19) << 27)) /* 0.277030337 */,
  /* 7441 */ ((uint32_t)0x046eeb6c | ((uint32_t)(19) << 27)) /* 0.277079985 */,
  /* 7442 */ ((uint32_t)0x046f1f7c | ((uint32_t)(19) << 27)) /* 0.277129635 */,
  /* 7443 */ ((uint32_t)0x046f538c | ((uint32_t)(19) << 27)) /* 0.277179288 */,
  /* 7444 */ ((uint32_t)0x046f879d | ((uint32_t)(19) << 27)) /* 0.277228942 */,
  /* 7445 */ ((uint32_t)0x046fbbaf | ((uint32_t)(19) << 27)) /* 0.277278600 */,
  /* 7446 */ ((uint32_t)0x046fefc1 | ((uint32_t)(19) << 27)) /* 0.277328259 */,
  /* 7447 */ ((uint32_t)0x047023d4 | ((uint32_t)(19) << 27)) /* 0.277377920 */,
  /* 7448 */ ((uint32_t)0x047057e8 | ((uint32_t)(19) << 27)) /* 0.277427584 */,
  /* 7449 */ ((uint32_t)0x04708bfc | ((uint32_t)(19) << 27)) /* 0.277477250 */,
  /* 7450 */ ((uint32_t)0x0470c011 | ((uint32_t)(19) << 27)) /* 0.277526918 */,
  /* 7451 */ ((uint32_t)0x0470f426 | ((uint32_t)(19) << 27)) /* 0.277576588 */,
  /* 7452 */ ((uint32_t)0x0471283c | ((uint32_t)(19) << 27)) /* 0.277626261 */,
  /* 7453 */ ((uint32_t)0x04715c52 | ((uint32_t)(19) << 27)) /* 0.277675936 */,
  /* 7454 */ ((uint32_t)0x04719069 | ((uint32_t)(19) << 27)) /* 0.277725613 */,
  /* 7455 */ ((uint32_t)0x0471c481 | ((uint32_t)(19) << 27)) /* 0.277775292 */,

  /* 7456 */ ((uint32_t)0x0471f899 | ((uint32_t)(19) << 27)) /* 0.277824973 */,
  /* 7457 */ ((uint32_t)0x04722cb2 | ((uint32_t)(19) << 27)) /* 0.277874657 */,
  /* 7458 */ ((uint32_t)0x047260cc | ((uint32_t)(19) << 27)) /* 0.277924343 */,
  /* 7459 */ ((uint32_t)0x047294e6 | ((uint32_t)(19) << 27)) /* 0.277974031 */,
  /* 7460 */ ((uint32_t)0x0472c900 | ((uint32_t)(19) << 27)) /* 0.278023722 */,
  /* 7461 */ ((uint32_t)0x0472fd1b | ((uint32_t)(19) << 27)) /* 0.278073414 */,
  /* 7462 */ ((uint32_t)0x04733137 | ((uint32_t)(19) << 27)) /* 0.278123109 */,
  /* 7463 */ ((uint32_t)0x04736554 | ((uint32_t)(19) << 27)) /* 0.278172806 */,
  /* 7464 */ ((uint32_t)0x04739971 | ((uint32_t)(19) << 27)) /* 0.278222505 */,
  /* 7465 */ ((uint32_t)0x0473cd8e | ((uint32_t)(19) << 27)) /* 0.278272207 */,
  /* 7466 */ ((uint32_t)0x047401ad | ((uint32_t)(19) << 27)) /* 0.278321910 */,
  /* 7467 */ ((uint32_t)0x047435cb | ((uint32_t)(19) << 27)) /* 0.278371616 */,
  /* 7468 */ ((uint32_t)0x047469eb | ((uint32_t)(19) << 27)) /* 0.278421324 */,
  /* 7469 */ ((uint32_t)0x04749e0b | ((uint32_t)(19) << 27)) /* 0.278471035 */,
  /* 7470 */ ((uint32_t)0x0474d22c | ((uint32_t)(19) << 27)) /* 0.278520747 */,
  /* 7471 */ ((uint32_t)0x0475064d | ((uint32_t)(19) << 27)) /* 0.278570462 */,

  /* 7472 */ ((uint32_t)0x04753a6f | ((uint32_t)(19) << 27)) /* 0.278620179 */,
  /* 7473 */ ((uint32_t)0x04756e91 | ((uint32_t)(19) << 27)) /* 0.278669898 */,
  /* 7474 */ ((uint32_t)0x0475a2b4 | ((uint32_t)(19) << 27)) /* 0.278719619 */,
  /* 7475 */ ((uint32_t)0x0475d6d7 | ((uint32_t)(19) << 27)) /* 0.278769343 */,
  /* 7476 */ ((uint32_t)0x04760afc | ((uint32_t)(19) << 27)) /* 0.278819069 */,
  /* 7477 */ ((uint32_t)0x04763f20 | ((uint32_t)(19) << 27)) /* 0.278868797 */,
  /* 7478 */ ((uint32_t)0x04767346 | ((uint32_t)(19) << 27)) /* 0.278918527 */,
  /* 7479 */ ((uint32_t)0x0476a76c | ((uint32_t)(19) << 27)) /* 0.278968260 */,
  /* 7480 */ ((uint32_t)0x0476db92 | ((uint32_t)(19) << 27)) /* 0.279017995 */,
  /* 7481 */ ((uint32_t)0x04770fba | ((uint32_t)(19) << 27)) /* 0.279067731 */,
  /* 7482 */ ((uint32_t)0x047743e1 | ((uint32_t)(19) << 27)) /* 0.279117471 */,
  /* 7483 */ ((uint32_t)0x0477780a | ((uint32_t)(19) << 27)) /* 0.279167212 */,
  /* 7484 */ ((uint32_t)0x0477ac33 | ((uint32_t)(19) << 27)) /* 0.279216956 */,
  /* 7485 */ ((uint32_t)0x0477e05c | ((uint32_t)(19) << 27)) /* 0.279266701 */,
  /* 7486 */ ((uint32_t)0x04781486 | ((uint32_t)(19) << 27)) /* 0.279316449 */,
  /* 7487 */ ((uint32_t)0x047848b1 | ((uint32_t)(19) << 27)) /* 0.279366200 */,

  /* 7488 */ ((uint32_t)0x04787cdc | ((uint32_t)(19) << 27)) /* 0.279415952 */,
  /* 7489 */ ((uint32_t)0x0478b108 | ((uint32_t)(19) << 27)) /* 0.279465707 */,
  /* 7490 */ ((uint32_t)0x0478e535 | ((uint32_t)(19) << 27)) /* 0.279515464 */,
  /* 7491 */ ((uint32_t)0x04791962 | ((uint32_t)(19) << 27)) /* 0.279565223 */,
  /* 7492 */ ((uint32_t)0x04794d8f | ((uint32_t)(19) << 27)) /* 0.279614984 */,
  /* 7493 */ ((uint32_t)0x047981be | ((uint32_t)(19) << 27)) /* 0.279664748 */,
  /* 7494 */ ((uint32_t)0x0479b5ed | ((uint32_t)(19) << 27)) /* 0.279714513 */,
  /* 7495 */ ((uint32_t)0x0479ea1c | ((uint32_t)(19) << 27)) /* 0.279764281 */,
  /* 7496 */ ((uint32_t)0x047a1e4c | ((uint32_t)(19) << 27)) /* 0.279814051 */,
  /* 7497 */ ((uint32_t)0x047a527d | ((uint32_t)(19) << 27)) /* 0.279863824 */,
  /* 7498 */ ((uint32_t)0x047a86ae | ((uint32_t)(19) << 27)) /* 0.279913598 */,
  /* 7499 */ ((uint32_t)0x047abae0 | ((uint32_t)(19) << 27)) /* 0.279963375 */,
  /* 7500 */ ((uint32_t)0x047aef12 | ((uint32_t)(19) << 27)) /* 0.280013154 */,
  /* 7501 */ ((uint32_t)0x047b2346 | ((uint32_t)(19) << 27)) /* 0.280062935 */,
  /* 7502 */ ((uint32_t)0x047b5779 | ((uint32_t)(19) << 27)) /* 0.280112719 */,
  /* 7503 */ ((uint32_t)0x047b8bad | ((uint32_t)(19) << 27)) /* 0.280162504 */,

  /* 7504 */ ((uint32_t)0x047bbfe2 | ((uint32_t)(19) << 27)) /* 0.280212292 */,
  /* 7505 */ ((uint32_t)0x047bf418 | ((uint32_t)(19) << 27)) /* 0.280262082 */,
  /* 7506 */ ((uint32_t)0x047c284e | ((uint32_t)(19) << 27)) /* 0.280311875 */,
  /* 7507 */ ((uint32_t)0x047c5c84 | ((uint32_t)(19) << 27)) /* 0.280361669 */,
  /* 7508 */ ((uint32_t)0x047c90bb | ((uint32_t)(19) << 27)) /* 0.280411466 */,
  /* 7509 */ ((uint32_t)0x047cc4f3 | ((uint32_t)(19) << 27)) /* 0.280461265 */,
  /* 7510 */ ((uint32_t)0x047cf92c | ((uint32_t)(19) << 27)) /* 0.280511066 */,
  /* 7511 */ ((uint32_t)0x047d2d65 | ((uint32_t)(19) << 27)) /* 0.280560869 */,
  /* 7512 */ ((uint32_t)0x047d619e | ((uint32_t)(19) << 27)) /* 0.280610675 */,
  /* 7513 */ ((uint32_t)0x047d95d8 | ((uint32_t)(19) << 27)) /* 0.280660483 */,
  /* 7514 */ ((uint32_t)0x047dca13 | ((uint32_t)(19) << 27)) /* 0.280710292 */,
  /* 7515 */ ((uint32_t)0x047dfe4e | ((uint32_t)(19) << 27)) /* 0.280760105 */,
  /* 7516 */ ((uint32_t)0x047e328a | ((uint32_t)(19) << 27)) /* 0.280809919 */,
  /* 7517 */ ((uint32_t)0x047e66c7 | ((uint32_t)(19) << 27)) /* 0.280859736 */,
  /* 7518 */ ((uint32_t)0x047e9b04 | ((uint32_t)(19) << 27)) /* 0.280909554 */,
  /* 7519 */ ((uint32_t)0x047ecf42 | ((uint32_t)(19) << 27)) /* 0.280959375 */,

  /* 7520 */ ((uint32_t)0x047f0380 | ((uint32_t)(19) << 27)) /* 0.281009199 */,
  /* 7521 */ ((uint32_t)0x047f37bf | ((uint32_t)(19) << 27)) /* 0.281059024 */,
  /* 7522 */ ((uint32_t)0x047f6bff | ((uint32_t)(19) << 27)) /* 0.281108852 */,
  /* 7523 */ ((uint32_t)0x047fa03f | ((uint32_t)(19) << 27)) /* 0.281158682 */,
  /* 7524 */ ((uint32_t)0x047fd47f | ((uint32_t)(19) << 27)) /* 0.281208514 */,
  /* 7525 */ ((uint32_t)0x048008c1 | ((uint32_t)(19) << 27)) /* 0.281258348 */,
  /* 7526 */ ((uint32_t)0x04803d02 | ((uint32_t)(19) << 27)) /* 0.281308184 */,
  /* 7527 */ ((uint32_t)0x04807145 | ((uint32_t)(19) << 27)) /* 0.281358023 */,
  /* 7528 */ ((uint32_t)0x0480a588 | ((uint32_t)(19) << 27)) /* 0.281407864 */,
  /* 7529 */ ((uint32_t)0x0480d9cc | ((uint32_t)(19) << 27)) /* 0.281457707 */,
  /* 7530 */ ((uint32_t)0x04810e10 | ((uint32_t)(19) << 27)) /* 0.281507552 */,
  /* 7531 */ ((uint32_t)0x04814255 | ((uint32_t)(19) << 27)) /* 0.281557400 */,
  /* 7532 */ ((uint32_t)0x0481769a | ((uint32_t)(19) << 27)) /* 0.281607250 */,
  /* 7533 */ ((uint32_t)0x0481aae0 | ((uint32_t)(19) << 27)) /* 0.281657101 */,
  /* 7534 */ ((uint32_t)0x0481df27 | ((uint32_t)(19) << 27)) /* 0.281706956 */,
  /* 7535 */ ((uint32_t)0x0482136e | ((uint32_t)(19) << 27)) /* 0.281756812 */,

  /* 7536 */ ((uint32_t)0x048247b6 | ((uint32_t)(19) << 27)) /* 0.281806670 */,
  /* 7537 */ ((uint32_t)0x04827bfe | ((uint32_t)(19) << 27)) /* 0.281856531 */,
  /* 7538 */ ((uint32_t)0x0482b047 | ((uint32_t)(19) << 27)) /* 0.281906394 */,
  /* 7539 */ ((uint32_t)0x0482e491 | ((uint32_t)(19) << 27)) /* 0.281956259 */,
  /* 7540 */ ((uint32_t)0x048318db | ((uint32_t)(19) << 27)) /* 0.282006127 */,
  /* 7541 */ ((uint32_t)0x04834d26 | ((uint32_t)(19) << 27)) /* 0.282055996 */,
  /* 7542 */ ((uint32_t)0x04838171 | ((uint32_t)(19) << 27)) /* 0.282105868 */,
  /* 7543 */ ((uint32_t)0x0483b5bd | ((uint32_t)(19) << 27)) /* 0.282155742 */,
  /* 7544 */ ((uint32_t)0x0483ea0a | ((uint32_t)(19) << 27)) /* 0.282205618 */,
  /* 7545 */ ((uint32_t)0x04841e57 | ((uint32_t)(19) << 27)) /* 0.282255496 */,
  /* 7546 */ ((uint32_t)0x048452a4 | ((uint32_t)(19) << 27)) /* 0.282305377 */,
  /* 7547 */ ((uint32_t)0x048486f3 | ((uint32_t)(19) << 27)) /* 0.282355260 */,
  /* 7548 */ ((uint32_t)0x0484bb42 | ((uint32_t)(19) << 27)) /* 0.282405145 */,
  /* 7549 */ ((uint32_t)0x0484ef91 | ((uint32_t)(19) << 27)) /* 0.282455032 */,
  /* 7550 */ ((uint32_t)0x048523e1 | ((uint32_t)(19) << 27)) /* 0.282504921 */,
  /* 7551 */ ((uint32_t)0x04855832 | ((uint32_t)(19) << 27)) /* 0.282554813 */,

  /* 7552 */ ((uint32_t)0x04858c83 | ((uint32_t)(19) << 27)) /* 0.282604707 */,
  /* 7553 */ ((uint32_t)0x0485c0d5 | ((uint32_t)(19) << 27)) /* 0.282654603 */,
  /* 7554 */ ((uint32_t)0x0485f527 | ((uint32_t)(19) << 27)) /* 0.282704501 */,
  /* 7555 */ ((uint32_t)0x0486297a | ((uint32_t)(19) << 27)) /* 0.282754401 */,
  /* 7556 */ ((uint32_t)0x04865dce | ((uint32_t)(19) << 27)) /* 0.282804304 */,
  /* 7557 */ ((uint32_t)0x04869222 | ((uint32_t)(19) << 27)) /* 0.282854209 */,
  /* 7558 */ ((uint32_t)0x0486c677 | ((uint32_t)(19) << 27)) /* 0.282904116 */,
  /* 7559 */ ((uint32_t)0x0486facc | ((uint32_t)(19) << 27)) /* 0.282954025 */,
  /* 7560 */ ((uint32_t)0x04872f22 | ((uint32_t)(19) << 27)) /* 0.283003936 */,
  /* 7561 */ ((uint32_t)0x04876379 | ((uint32_t)(19) << 27)) /* 0.283053850 */,
  /* 7562 */ ((uint32_t)0x048797d0 | ((uint32_t)(19) << 27)) /* 0.283103766 */,
  /* 7563 */ ((uint32_t)0x0487cc28 | ((uint32_t)(19) << 27)) /* 0.283153684 */,
  /* 7564 */ ((uint32_t)0x04880080 | ((uint32_t)(19) << 27)) /* 0.283203604 */,
  /* 7565 */ ((uint32_t)0x048834d9 | ((uint32_t)(19) << 27)) /* 0.283253527 */,
  /* 7566 */ ((uint32_t)0x04886933 | ((uint32_t)(19) << 27)) /* 0.283303451 */,
  /* 7567 */ ((uint32_t)0x04889d8d | ((uint32_t)(19) << 27)) /* 0.283353378 */,

  /* 7568 */ ((uint32_t)0x0488d1e8 | ((uint32_t)(19) << 27)) /* 0.283403307 */,
  /* 7569 */ ((uint32_t)0x04890643 | ((uint32_t)(19) << 27)) /* 0.283453238 */,
  /* 7570 */ ((uint32_t)0x04893a9f | ((uint32_t)(19) << 27)) /* 0.283503172 */,
  /* 7571 */ ((uint32_t)0x04896efb | ((uint32_t)(19) << 27)) /* 0.283553107 */,
  /* 7572 */ ((uint32_t)0x0489a358 | ((uint32_t)(19) << 27)) /* 0.283603045 */,
  /* 7573 */ ((uint32_t)0x0489d7b6 | ((uint32_t)(19) << 27)) /* 0.283652985 */,
  /* 7574 */ ((uint32_t)0x048a0c14 | ((uint32_t)(19) << 27)) /* 0.283702927 */,
  /* 7575 */ ((uint32_t)0x048a4073 | ((uint32_t)(19) << 27)) /* 0.283752872 */,
  /* 7576 */ ((uint32_t)0x048a74d3 | ((uint32_t)(19) << 27)) /* 0.283802818 */,
  /* 7577 */ ((uint32_t)0x048aa933 | ((uint32_t)(19) << 27)) /* 0.283852767 */,
  /* 7578 */ ((uint32_t)0x048add93 | ((uint32_t)(19) << 27)) /* 0.283902718 */,
  /* 7579 */ ((uint32_t)0x048b11f5 | ((uint32_t)(19) << 27)) /* 0.283952671 */,
  /* 7580 */ ((uint32_t)0x048b4656 | ((uint32_t)(19) << 27)) /* 0.284002627 */,
  /* 7581 */ ((uint32_t)0x048b7ab9 | ((uint32_t)(19) << 27)) /* 0.284052584 */,
  /* 7582 */ ((uint32_t)0x048baf1c | ((uint32_t)(19) << 27)) /* 0.284102544 */,
  /* 7583 */ ((uint32_t)0x048be37f | ((uint32_t)(19) << 27)) /* 0.284152506 */,

  /* 7584 */ ((uint32_t)0x048c17e3 | ((uint32_t)(19) << 27)) /* 0.284202470 */,
  /* 7585 */ ((uint32_t)0x048c4c48 | ((uint32_t)(19) << 27)) /* 0.284252436 */,
  /* 7586 */ ((uint32_t)0x048c80ad | ((uint32_t)(19) << 27)) /* 0.284302405 */,
  /* 7587 */ ((uint32_t)0x048cb513 | ((uint32_t)(19) << 27)) /* 0.284352376 */,
  /* 7588 */ ((uint32_t)0x048ce97a | ((uint32_t)(19) << 27)) /* 0.284402349 */,
  /* 7589 */ ((uint32_t)0x048d1de1 | ((uint32_t)(19) << 27)) /* 0.284452324 */,
  /* 7590 */ ((uint32_t)0x048d5249 | ((uint32_t)(19) << 27)) /* 0.284502301 */,
  /* 7591 */ ((uint32_t)0x048d86b1 | ((uint32_t)(19) << 27)) /* 0.284552281 */,
  /* 7592 */ ((uint32_t)0x048dbb1a | ((uint32_t)(19) << 27)) /* 0.284602263 */,
  /* 7593 */ ((uint32_t)0x048def83 | ((uint32_t)(19) << 27)) /* 0.284652246 */,
  /* 7594 */ ((uint32_t)0x048e23ed | ((uint32_t)(19) << 27)) /* 0.284702233 */,
  /* 7595 */ ((uint32_t)0x048e5858 | ((uint32_t)(19) << 27)) /* 0.284752221 */,
  /* 7596 */ ((uint32_t)0x048e8cc3 | ((uint32_t)(19) << 27)) /* 0.284802211 */,
  /* 7597 */ ((uint32_t)0x048ec12f | ((uint32_t)(19) << 27)) /* 0.284852204 */,
  /* 7598 */ ((uint32_t)0x048ef59b | ((uint32_t)(19) << 27)) /* 0.284902199 */,
  /* 7599 */ ((uint32_t)0x048f2a08 | ((uint32_t)(19) << 27)) /* 0.284952196 */,

  /* 7600 */ ((uint32_t)0x048f5e76 | ((uint32_t)(19) << 27)) /* 0.285002195 */,
  /* 7601 */ ((uint32_t)0x048f92e4 | ((uint32_t)(19) << 27)) /* 0.285052197 */,
  /* 7602 */ ((uint32_t)0x048fc753 | ((uint32_t)(19) << 27)) /* 0.285102201 */,
  /* 7603 */ ((uint32_t)0x048ffbc2 | ((uint32_t)(19) << 27)) /* 0.285152206 */,
  /* 7604 */ ((uint32_t)0x04903032 | ((uint32_t)(19) << 27)) /* 0.285202214 */,
  /* 7605 */ ((uint32_t)0x049064a3 | ((uint32_t)(19) << 27)) /* 0.285252225 */,
  /* 7606 */ ((uint32_t)0x04909914 | ((uint32_t)(19) << 27)) /* 0.285302237 */,
  /* 7607 */ ((uint32_t)0x0490cd86 | ((uint32_t)(19) << 27)) /* 0.285352252 */,
  /* 7608 */ ((uint32_t)0x049101f8 | ((uint32_t)(19) << 27)) /* 0.285402269 */,
  /* 7609 */ ((uint32_t)0x0491366b | ((uint32_t)(19) << 27)) /* 0.285452288 */,
  /* 7610 */ ((uint32_t)0x04916ade | ((uint32_t)(19) << 27)) /* 0.285502309 */,
  /* 7611 */ ((uint32_t)0x04919f52 | ((uint32_t)(19) << 27)) /* 0.285552332 */,
  /* 7612 */ ((uint32_t)0x0491d3c7 | ((uint32_t)(19) << 27)) /* 0.285602358 */,
  /* 7613 */ ((uint32_t)0x0492083c | ((uint32_t)(19) << 27)) /* 0.285652386 */,
  /* 7614 */ ((uint32_t)0x04923cb2 | ((uint32_t)(19) << 27)) /* 0.285702416 */,
  /* 7615 */ ((uint32_t)0x04927128 | ((uint32_t)(19) << 27)) /* 0.285752448 */,

  /* 7616 */ ((uint32_t)0x0492a59f | ((uint32_t)(19) << 27)) /* 0.285802482 */,
  /* 7617 */ ((uint32_t)0x0492da17 | ((uint32_t)(19) << 27)) /* 0.285852519 */,
  /* 7618 */ ((uint32_t)0x04930e8f | ((uint32_t)(19) << 27)) /* 0.285902557 */,
  /* 7619 */ ((uint32_t)0x04934308 | ((uint32_t)(19) << 27)) /* 0.285952598 */,
  /* 7620 */ ((uint32_t)0x04937781 | ((uint32_t)(19) << 27)) /* 0.286002641 */,
  /* 7621 */ ((uint32_t)0x0493abfb | ((uint32_t)(19) << 27)) /* 0.286052687 */,
  /* 7622 */ ((uint32_t)0x0493e076 | ((uint32_t)(19) << 27)) /* 0.286102734 */,
  /* 7623 */ ((uint32_t)0x049414f1 | ((uint32_t)(19) << 27)) /* 0.286152784 */,
  /* 7624 */ ((uint32_t)0x0494496c | ((uint32_t)(19) << 27)) /* 0.286202836 */,
  /* 7625 */ ((uint32_t)0x04947de9 | ((uint32_t)(19) << 27)) /* 0.286252890 */,
  /* 7626 */ ((uint32_t)0x0494b266 | ((uint32_t)(19) << 27)) /* 0.286302946 */,
  /* 7627 */ ((uint32_t)0x0494e6e3 | ((uint32_t)(19) << 27)) /* 0.286353005 */,
  /* 7628 */ ((uint32_t)0x04951b61 | ((uint32_t)(19) << 27)) /* 0.286403065 */,
  /* 7629 */ ((uint32_t)0x04954fe0 | ((uint32_t)(19) << 27)) /* 0.286453128 */,
  /* 7630 */ ((uint32_t)0x0495845f | ((uint32_t)(19) << 27)) /* 0.286503193 */,
  /* 7631 */ ((uint32_t)0x0495b8df | ((uint32_t)(19) << 27)) /* 0.286553260 */,

  /* 7632 */ ((uint32_t)0x0495ed5f | ((uint32_t)(19) << 27)) /* 0.286603329 */,
  /* 7633 */ ((uint32_t)0x049621e0 | ((uint32_t)(19) << 27)) /* 0.286653401 */,
  /* 7634 */ ((uint32_t)0x04965662 | ((uint32_t)(19) << 27)) /* 0.286703475 */,
  /* 7635 */ ((uint32_t)0x04968ae4 | ((uint32_t)(19) << 27)) /* 0.286753551 */,
  /* 7636 */ ((uint32_t)0x0496bf67 | ((uint32_t)(19) << 27)) /* 0.286803629 */,
  /* 7637 */ ((uint32_t)0x0496f3ea | ((uint32_t)(19) << 27)) /* 0.286853709 */,
  /* 7638 */ ((uint32_t)0x0497286e | ((uint32_t)(19) << 27)) /* 0.286903792 */,
  /* 7639 */ ((uint32_t)0x04975cf2 | ((uint32_t)(19) << 27)) /* 0.286953876 */,
  /* 7640 */ ((uint32_t)0x04979177 | ((uint32_t)(19) << 27)) /* 0.287003963 */,
  /* 7641 */ ((uint32_t)0x0497c5fd | ((uint32_t)(19) << 27)) /* 0.287054052 */,
  /* 7642 */ ((uint32_t)0x0497fa83 | ((uint32_t)(19) << 27)) /* 0.287104143 */,
  /* 7643 */ ((uint32_t)0x04982f0a | ((uint32_t)(19) << 27)) /* 0.287154237 */,
  /* 7644 */ ((uint32_t)0x04986392 | ((uint32_t)(19) << 27)) /* 0.287204332 */,
  /* 7645 */ ((uint32_t)0x0498981a | ((uint32_t)(19) << 27)) /* 0.287254430 */,
  /* 7646 */ ((uint32_t)0x0498cca2 | ((uint32_t)(19) << 27)) /* 0.287304530 */,
  /* 7647 */ ((uint32_t)0x0499012c | ((uint32_t)(19) << 27)) /* 0.287354632 */,

  /* 7648 */ ((uint32_t)0x049935b5 | ((uint32_t)(19) << 27)) /* 0.287404737 */,
  /* 7649 */ ((uint32_t)0x04996a40 | ((uint32_t)(19) << 27)) /* 0.287454843 */,
  /* 7650 */ ((uint32_t)0x04999ecb | ((uint32_t)(19) << 27)) /* 0.287504952 */,
  /* 7651 */ ((uint32_t)0x0499d356 | ((uint32_t)(19) << 27)) /* 0.287555063 */,
  /* 7652 */ ((uint32_t)0x049a07e2 | ((uint32_t)(19) << 27)) /* 0.287605176 */,
  /* 7653 */ ((uint32_t)0x049a3c6f | ((uint32_t)(19) << 27)) /* 0.287655291 */,
  /* 7654 */ ((uint32_t)0x049a70fc | ((uint32_t)(19) << 27)) /* 0.287705409 */,
  /* 7655 */ ((uint32_t)0x049aa58a | ((uint32_t)(19) << 27)) /* 0.287755528 */,
  /* 7656 */ ((uint32_t)0x049ada19 | ((uint32_t)(19) << 27)) /* 0.287805650 */,
  /* 7657 */ ((uint32_t)0x049b0ea8 | ((uint32_t)(19) << 27)) /* 0.287855774 */,
  /* 7658 */ ((uint32_t)0x049b4337 | ((uint32_t)(19) << 27)) /* 0.287905900 */,
  /* 7659 */ ((uint32_t)0x049b77c8 | ((uint32_t)(19) << 27)) /* 0.287956028 */,
  /* 7660 */ ((uint32_t)0x049bac58 | ((uint32_t)(19) << 27)) /* 0.288006159 */,
  /* 7661 */ ((uint32_t)0x049be0ea | ((uint32_t)(19) << 27)) /* 0.288056292 */,
  /* 7662 */ ((uint32_t)0x049c157c | ((uint32_t)(19) << 27)) /* 0.288106427 */,
  /* 7663 */ ((uint32_t)0x049c4a0e | ((uint32_t)(19) << 27)) /* 0.288156564 */,

  /* 7664 */ ((uint32_t)0x049c7ea1 | ((uint32_t)(19) << 27)) /* 0.288206703 */,
  /* 7665 */ ((uint32_t)0x049cb335 | ((uint32_t)(19) << 27)) /* 0.288256844 */,
  /* 7666 */ ((uint32_t)0x049ce7ca | ((uint32_t)(19) << 27)) /* 0.288306988 */,
  /* 7667 */ ((uint32_t)0x049d1c5e | ((uint32_t)(19) << 27)) /* 0.288357134 */,
  /* 7668 */ ((uint32_t)0x049d50f4 | ((uint32_t)(19) << 27)) /* 0.288407282 */,
  /* 7669 */ ((uint32_t)0x049d858a | ((uint32_t)(19) << 27)) /* 0.288457432 */,
  /* 7670 */ ((uint32_t)0x049dba21 | ((uint32_t)(19) << 27)) /* 0.288507584 */,
  /* 7671 */ ((uint32_t)0x049deeb8 | ((uint32_t)(19) << 27)) /* 0.288557739 */,
  /* 7672 */ ((uint32_t)0x049e2350 | ((uint32_t)(19) << 27)) /* 0.288607895 */,
  /* 7673 */ ((uint32_t)0x049e57e8 | ((uint32_t)(19) << 27)) /* 0.288658054 */,
  /* 7674 */ ((uint32_t)0x049e8c81 | ((uint32_t)(19) << 27)) /* 0.288708215 */,
  /* 7675 */ ((uint32_t)0x049ec11b | ((uint32_t)(19) << 27)) /* 0.288758379 */,
  /* 7676 */ ((uint32_t)0x049ef5b5 | ((uint32_t)(19) << 27)) /* 0.288808544 */,
  /* 7677 */ ((uint32_t)0x049f2a50 | ((uint32_t)(19) << 27)) /* 0.288858712 */,
  /* 7678 */ ((uint32_t)0x049f5eeb | ((uint32_t)(19) << 27)) /* 0.288908881 */,
  /* 7679 */ ((uint32_t)0x049f9387 | ((uint32_t)(19) << 27)) /* 0.288959053 */,

  /* 7680 */ ((uint32_t)0x049fc824 | ((uint32_t)(19) << 27)) /* 0.289009227 */,
  /* 7681 */ ((uint32_t)0x049ffcc1 | ((uint32_t)(19) << 27)) /* 0.289059404 */,
  /* 7682 */ ((uint32_t)0x04a0315e | ((uint32_t)(19) << 27)) /* 0.289109582 */,
  /* 7683 */ ((uint32_t)0x04a065fd | ((uint32_t)(19) << 27)) /* 0.289159763 */,
  /* 7684 */ ((uint32_t)0x04a09a9b | ((uint32_t)(19) << 27)) /* 0.289209946 */,
  /* 7685 */ ((uint32_t)0x04a0cf3b | ((uint32_t)(19) << 27)) /* 0.289260131 */,
  /* 7686 */ ((uint32_t)0x04a103db | ((uint32_t)(19) << 27)) /* 0.289310318 */,
  /* 7687 */ ((uint32_t)0x04a1387b | ((uint32_t)(19) << 27)) /* 0.289360507 */,
  /* 7688 */ ((uint32_t)0x04a16d1d | ((uint32_t)(19) << 27)) /* 0.289410699 */,
  /* 7689 */ ((uint32_t)0x04a1a1be | ((uint32_t)(19) << 27)) /* 0.289460893 */,
  /* 7690 */ ((uint32_t)0x04a1d661 | ((uint32_t)(19) << 27)) /* 0.289511088 */,
  /* 7691 */ ((uint32_t)0x04a20b04 | ((uint32_t)(19) << 27)) /* 0.289561287 */,
  /* 7692 */ ((uint32_t)0x04a23fa7 | ((uint32_t)(19) << 27)) /* 0.289611487 */,
  /* 7693 */ ((uint32_t)0x04a2744b | ((uint32_t)(19) << 27)) /* 0.289661689 */,
  /* 7694 */ ((uint32_t)0x04a2a8f0 | ((uint32_t)(19) << 27)) /* 0.289711894 */,
  /* 7695 */ ((uint32_t)0x04a2dd95 | ((uint32_t)(19) << 27)) /* 0.289762101 */,

  /* 7696 */ ((uint32_t)0x04a3123b | ((uint32_t)(19) << 27)) /* 0.289812309 */,
  /* 7697 */ ((uint32_t)0x04a346e2 | ((uint32_t)(19) << 27)) /* 0.289862521 */,
  /* 7698 */ ((uint32_t)0x04a37b89 | ((uint32_t)(19) << 27)) /* 0.289912734 */,
  /* 7699 */ ((uint32_t)0x04a3b030 | ((uint32_t)(19) << 27)) /* 0.289962949 */,
  /* 7700 */ ((uint32_t)0x04a3e4d8 | ((uint32_t)(19) << 27)) /* 0.290013167 */,
  /* 7701 */ ((uint32_t)0x04a41981 | ((uint32_t)(19) << 27)) /* 0.290063387 */,
  /* 7702 */ ((uint32_t)0x04a44e2b | ((uint32_t)(19) << 27)) /* 0.290113609 */,
  /* 7703 */ ((uint32_t)0x04a482d5 | ((uint32_t)(19) << 27)) /* 0.290163833 */,
  /* 7704 */ ((uint32_t)0x04a4b77f | ((uint32_t)(19) << 27)) /* 0.290214059 */,
  /* 7705 */ ((uint32_t)0x04a4ec2a | ((uint32_t)(19) << 27)) /* 0.290264288 */,
  /* 7706 */ ((uint32_t)0x04a520d6 | ((uint32_t)(19) << 27)) /* 0.290314519 */,
  /* 7707 */ ((uint32_t)0x04a55582 | ((uint32_t)(19) << 27)) /* 0.290364751 */,
  /* 7708 */ ((uint32_t)0x04a58a2f | ((uint32_t)(19) << 27)) /* 0.290414986 */,
  /* 7709 */ ((uint32_t)0x04a5bedd | ((uint32_t)(19) << 27)) /* 0.290465224 */,
  /* 7710 */ ((uint32_t)0x04a5f38b | ((uint32_t)(19) << 27)) /* 0.290515463 */,
  /* 7711 */ ((uint32_t)0x04a62839 | ((uint32_t)(19) << 27)) /* 0.290565705 */,

  /* 7712 */ ((uint32_t)0x04a65ce8 | ((uint32_t)(19) << 27)) /* 0.290615948 */,
  /* 7713 */ ((uint32_t)0x04a69198 | ((uint32_t)(19) << 27)) /* 0.290666194 */,
  /* 7714 */ ((uint32_t)0x04a6c648 | ((uint32_t)(19) << 27)) /* 0.290716442 */,
  /* 7715 */ ((uint32_t)0x04a6faf9 | ((uint32_t)(19) << 27)) /* 0.290766692 */,
  /* 7716 */ ((uint32_t)0x04a72fab | ((uint32_t)(19) << 27)) /* 0.290816945 */,
  /* 7717 */ ((uint32_t)0x04a7645d | ((uint32_t)(19) << 27)) /* 0.290867199 */,
  /* 7718 */ ((uint32_t)0x04a79910 | ((uint32_t)(19) << 27)) /* 0.290917456 */,
  /* 7719 */ ((uint32_t)0x04a7cdc3 | ((uint32_t)(19) << 27)) /* 0.290967715 */,
  /* 7720 */ ((uint32_t)0x04a80277 | ((uint32_t)(19) << 27)) /* 0.291017976 */,
  /* 7721 */ ((uint32_t)0x04a8372b | ((uint32_t)(19) << 27)) /* 0.291068239 */,
  /* 7722 */ ((uint32_t)0x04a86be0 | ((uint32_t)(19) << 27)) /* 0.291118505 */,
  /* 7723 */ ((uint32_t)0x04a8a096 | ((uint32_t)(19) << 27)) /* 0.291168772 */,
  /* 7724 */ ((uint32_t)0x04a8d54c | ((uint32_t)(19) << 27)) /* 0.291219042 */,
  /* 7725 */ ((uint32_t)0x04a90a03 | ((uint32_t)(19) << 27)) /* 0.291269314 */,
  /* 7726 */ ((uint32_t)0x04a93eba | ((uint32_t)(19) << 27)) /* 0.291319588 */,
  /* 7727 */ ((uint32_t)0x04a97372 | ((uint32_t)(19) << 27)) /* 0.291369865 */,

  /* 7728 */ ((uint32_t)0x04a9a82b | ((uint32_t)(19) << 27)) /* 0.291420143 */,
  /* 7729 */ ((uint32_t)0x04a9dce4 | ((uint32_t)(19) << 27)) /* 0.291470424 */,
  /* 7730 */ ((uint32_t)0x04aa119d | ((uint32_t)(19) << 27)) /* 0.291520706 */,
  /* 7731 */ ((uint32_t)0x04aa4658 | ((uint32_t)(19) << 27)) /* 0.291570991 */,
  /* 7732 */ ((uint32_t)0x04aa7b13 | ((uint32_t)(19) << 27)) /* 0.291621278 */,
  /* 7733 */ ((uint32_t)0x04aaafce | ((uint32_t)(19) << 27)) /* 0.291671568 */,
  /* 7734 */ ((uint32_t)0x04aae48a | ((uint32_t)(19) << 27)) /* 0.291721859 */,
  /* 7735 */ ((uint32_t)0x04ab1947 | ((uint32_t)(19) << 27)) /* 0.291772153 */,
  /* 7736 */ ((uint32_t)0x04ab4e04 | ((uint32_t)(19) << 27)) /* 0.291822449 */,
  /* 7737 */ ((uint32_t)0x04ab82c2 | ((uint32_t)(19) << 27)) /* 0.291872747 */,
  /* 7738 */ ((uint32_t)0x04abb780 | ((uint32_t)(19) << 27)) /* 0.291923047 */,
  /* 7739 */ ((uint32_t)0x04abec3f | ((uint32_t)(19) << 27)) /* 0.291973349 */,
  /* 7740 */ ((uint32_t)0x04ac20fe | ((uint32_t)(19) << 27)) /* 0.292023653 */,
  /* 7741 */ ((uint32_t)0x04ac55be | ((uint32_t)(19) << 27)) /* 0.292073960 */,
  /* 7742 */ ((uint32_t)0x04ac8a7f | ((uint32_t)(19) << 27)) /* 0.292124269 */,
  /* 7743 */ ((uint32_t)0x04acbf40 | ((uint32_t)(19) << 27)) /* 0.292174580 */,

  /* 7744 */ ((uint32_t)0x04acf402 | ((uint32_t)(19) << 27)) /* 0.292224893 */,
  /* 7745 */ ((uint32_t)0x04ad28c5 | ((uint32_t)(19) << 27)) /* 0.292275208 */,
  /* 7746 */ ((uint32_t)0x04ad5d88 | ((uint32_t)(19) << 27)) /* 0.292325526 */,
  /* 7747 */ ((uint32_t)0x04ad924b | ((uint32_t)(19) << 27)) /* 0.292375845 */,
  /* 7748 */ ((uint32_t)0x04adc70f | ((uint32_t)(19) << 27)) /* 0.292426167 */,
  /* 7749 */ ((uint32_t)0x04adfbd4 | ((uint32_t)(19) << 27)) /* 0.292476491 */,
  /* 7750 */ ((uint32_t)0x04ae3099 | ((uint32_t)(19) << 27)) /* 0.292526817 */,
  /* 7751 */ ((uint32_t)0x04ae655f | ((uint32_t)(19) << 27)) /* 0.292577145 */,
  /* 7752 */ ((uint32_t)0x04ae9a26 | ((uint32_t)(19) << 27)) /* 0.292627476 */,
  /* 7753 */ ((uint32_t)0x04aeceed | ((uint32_t)(19) << 27)) /* 0.292677808 */,
  /* 7754 */ ((uint32_t)0x04af03b4 | ((uint32_t)(19) << 27)) /* 0.292728143 */,
  /* 7755 */ ((uint32_t)0x04af387d | ((uint32_t)(19) << 27)) /* 0.292778480 */,
  /* 7756 */ ((uint32_t)0x04af6d45 | ((uint32_t)(19) << 27)) /* 0.292828819 */,
  /* 7757 */ ((uint32_t)0x04afa20f | ((uint32_t)(19) << 27)) /* 0.292879160 */,
  /* 7758 */ ((uint32_t)0x04afd6d9 | ((uint32_t)(19) << 27)) /* 0.292929504 */,
  /* 7759 */ ((uint32_t)0x04b00ba3 | ((uint32_t)(19) << 27)) /* 0.292979849 */,

  /* 7760 */ ((uint32_t)0x04b0406e | ((uint32_t)(19) << 27)) /* 0.293030197 */,
  /* 7761 */ ((uint32_t)0x04b0753a | ((uint32_t)(19) << 27)) /* 0.293080547 */,
  /* 7762 */ ((uint32_t)0x04b0aa06 | ((uint32_t)(19) << 27)) /* 0.293130899 */,
  /* 7763 */ ((uint32_t)0x04b0ded3 | ((uint32_t)(19) << 27)) /* 0.293181253 */,
  /* 7764 */ ((uint32_t)0x04b113a1 | ((uint32_t)(19) << 27)) /* 0.293231610 */,
  /* 7765 */ ((uint32_t)0x04b1486f | ((uint32_t)(19) << 27)) /* 0.293281968 */,
  /* 7766 */ ((uint32_t)0x04b17d3d | ((uint32_t)(19) << 27)) /* 0.293332329 */,
  /* 7767 */ ((uint32_t)0x04b1b20c | ((uint32_t)(19) << 27)) /* 0.293382692 */,
  /* 7768 */ ((uint32_t)0x04b1e6dc | ((uint32_t)(19) << 27)) /* 0.293433057 */,
  /* 7769 */ ((uint32_t)0x04b21bad | ((uint32_t)(19) << 27)) /* 0.293483424 */,
  /* 7770 */ ((uint32_t)0x04b2507d | ((uint32_t)(19) << 27)) /* 0.293533794 */,
  /* 7771 */ ((uint32_t)0x04b2854f | ((uint32_t)(19) << 27)) /* 0.293584165 */,
  /* 7772 */ ((uint32_t)0x04b2ba21 | ((uint32_t)(19) << 27)) /* 0.293634539 */,
  /* 7773 */ ((uint32_t)0x04b2eef4 | ((uint32_t)(19) << 27)) /* 0.293684915 */,
  /* 7774 */ ((uint32_t)0x04b323c7 | ((uint32_t)(19) << 27)) /* 0.293735293 */,
  /* 7775 */ ((uint32_t)0x04b3589b | ((uint32_t)(19) << 27)) /* 0.293785673 */,

  /* 7776 */ ((uint32_t)0x04b38d6f | ((uint32_t)(19) << 27)) /* 0.293836055 */,
  /* 7777 */ ((uint32_t)0x04b3c244 | ((uint32_t)(19) << 27)) /* 0.293886440 */,
  /* 7778 */ ((uint32_t)0x04b3f71a | ((uint32_t)(19) << 27)) /* 0.293936826 */,
  /* 7779 */ ((uint32_t)0x04b42bf0 | ((uint32_t)(19) << 27)) /* 0.293987215 */,
  /* 7780 */ ((uint32_t)0x04b460c7 | ((uint32_t)(19) << 27)) /* 0.294037606 */,
  /* 7781 */ ((uint32_t)0x04b4959e | ((uint32_t)(19) << 27)) /* 0.294087999 */,
  /* 7782 */ ((uint32_t)0x04b4ca76 | ((uint32_t)(19) << 27)) /* 0.294138395 */,
  /* 7783 */ ((uint32_t)0x04b4ff4e | ((uint32_t)(19) << 27)) /* 0.294188792 */,
  /* 7784 */ ((uint32_t)0x04b53427 | ((uint32_t)(19) << 27)) /* 0.294239192 */,
  /* 7785 */ ((uint32_t)0x04b56901 | ((uint32_t)(19) << 27)) /* 0.294289593 */,
  /* 7786 */ ((uint32_t)0x04b59ddb | ((uint32_t)(19) << 27)) /* 0.294339997 */,
  /* 7787 */ ((uint32_t)0x04b5d2b6 | ((uint32_t)(19) << 27)) /* 0.294390403 */,
  /* 7788 */ ((uint32_t)0x04b60791 | ((uint32_t)(19) << 27)) /* 0.294440812 */,
  /* 7789 */ ((uint32_t)0x04b63c6d | ((uint32_t)(19) << 27)) /* 0.294491222 */,
  /* 7790 */ ((uint32_t)0x04b6714a | ((uint32_t)(19) << 27)) /* 0.294541635 */,
  /* 7791 */ ((uint32_t)0x04b6a627 | ((uint32_t)(19) << 27)) /* 0.294592049 */,

  /* 7792 */ ((uint32_t)0x04b6db05 | ((uint32_t)(19) << 27)) /* 0.294642466 */,
  /* 7793 */ ((uint32_t)0x04b70fe3 | ((uint32_t)(19) << 27)) /* 0.294692885 */,
  /* 7794 */ ((uint32_t)0x04b744c2 | ((uint32_t)(19) << 27)) /* 0.294743306 */,
  /* 7795 */ ((uint32_t)0x04b779a1 | ((uint32_t)(19) << 27)) /* 0.294793730 */,
  /* 7796 */ ((uint32_t)0x04b7ae81 | ((uint32_t)(19) << 27)) /* 0.294844155 */,
  /* 7797 */ ((uint32_t)0x04b7e362 | ((uint32_t)(19) << 27)) /* 0.294894583 */,
  /* 7798 */ ((uint32_t)0x04b81843 | ((uint32_t)(19) << 27)) /* 0.294945013 */,
  /* 7799 */ ((uint32_t)0x04b84d24 | ((uint32_t)(19) << 27)) /* 0.294995445 */,
  /* 7800 */ ((uint32_t)0x04b88207 | ((uint32_t)(19) << 27)) /* 0.295045879 */,
  /* 7801 */ ((uint32_t)0x04b8b6ea | ((uint32_t)(19) << 27)) /* 0.295096315 */,
  /* 7802 */ ((uint32_t)0x04b8ebcd | ((uint32_t)(19) << 27)) /* 0.295146753 */,
  /* 7803 */ ((uint32_t)0x04b920b1 | ((uint32_t)(19) << 27)) /* 0.295197194 */,
  /* 7804 */ ((uint32_t)0x04b95596 | ((uint32_t)(19) << 27)) /* 0.295247637 */,
  /* 7805 */ ((uint32_t)0x04b98a7b | ((uint32_t)(19) << 27)) /* 0.295298082 */,
  /* 7806 */ ((uint32_t)0x04b9bf61 | ((uint32_t)(19) << 27)) /* 0.295348529 */,
  /* 7807 */ ((uint32_t)0x04b9f447 | ((uint32_t)(19) << 27)) /* 0.295398978 */,

  /* 7808 */ ((uint32_t)0x04ba292e | ((uint32_t)(19) << 27)) /* 0.295449429 */,
  /* 7809 */ ((uint32_t)0x04ba5e16 | ((uint32_t)(19) << 27)) /* 0.295499883 */,
  /* 7810 */ ((uint32_t)0x04ba92fe | ((uint32_t)(19) << 27)) /* 0.295550338 */,
  /* 7811 */ ((uint32_t)0x04bac7e6 | ((uint32_t)(19) << 27)) /* 0.295600796 */,
  /* 7812 */ ((uint32_t)0x04bafcd0 | ((uint32_t)(19) << 27)) /* 0.295651256 */,
  /* 7813 */ ((uint32_t)0x04bb31b9 | ((uint32_t)(19) << 27)) /* 0.295701718 */,
  /* 7814 */ ((uint32_t)0x04bb66a4 | ((uint32_t)(19) << 27)) /* 0.295752183 */,
  /* 7815 */ ((uint32_t)0x04bb9b8f | ((uint32_t)(19) << 27)) /* 0.295802649 */,
  /* 7816 */ ((uint32_t)0x04bbd07a | ((uint32_t)(19) << 27)) /* 0.295853118 */,
  /* 7817 */ ((uint32_t)0x04bc0566 | ((uint32_t)(19) << 27)) /* 0.295903588 */,
  /* 7818 */ ((uint32_t)0x04bc3a53 | ((uint32_t)(19) << 27)) /* 0.295954061 */,
  /* 7819 */ ((uint32_t)0x04bc6f40 | ((uint32_t)(19) << 27)) /* 0.296004536 */,
  /* 7820 */ ((uint32_t)0x04bca42e | ((uint32_t)(19) << 27)) /* 0.296055013 */,
  /* 7821 */ ((uint32_t)0x04bcd91d | ((uint32_t)(19) << 27)) /* 0.296105493 */,
  /* 7822 */ ((uint32_t)0x04bd0e0c | ((uint32_t)(19) << 27)) /* 0.296155974 */,
  /* 7823 */ ((uint32_t)0x04bd42fb | ((uint32_t)(19) << 27)) /* 0.296206458 */,

  /* 7824 */ ((uint32_t)0x04bd77ec | ((uint32_t)(19) << 27)) /* 0.296256944 */,
  /* 7825 */ ((uint32_t)0x04bdacdc | ((uint32_t)(19) << 27)) /* 0.296307432 */,
  /* 7826 */ ((uint32_t)0x04bde1ce | ((uint32_t)(19) << 27)) /* 0.296357922 */,
  /* 7827 */ ((uint32_t)0x04be16c0 | ((uint32_t)(19) << 27)) /* 0.296408414 */,
  /* 7828 */ ((uint32_t)0x04be4bb2 | ((uint32_t)(19) << 27)) /* 0.296458908 */,
  /* 7829 */ ((uint32_t)0x04be80a5 | ((uint32_t)(19) << 27)) /* 0.296509405 */,
  /* 7830 */ ((uint32_t)0x04beb599 | ((uint32_t)(19) << 27)) /* 0.296559904 */,
  /* 7831 */ ((uint32_t)0x04beea8d | ((uint32_t)(19) << 27)) /* 0.296610404 */,
  /* 7832 */ ((uint32_t)0x04bf1f82 | ((uint32_t)(19) << 27)) /* 0.296660907 */,
  /* 7833 */ ((uint32_t)0x04bf5477 | ((uint32_t)(19) << 27)) /* 0.296711413 */,
  /* 7834 */ ((uint32_t)0x04bf896d | ((uint32_t)(19) << 27)) /* 0.296761920 */,
  /* 7835 */ ((uint32_t)0x04bfbe64 | ((uint32_t)(19) << 27)) /* 0.296812429 */,
  /* 7836 */ ((uint32_t)0x04bff35b | ((uint32_t)(19) << 27)) /* 0.296862941 */,
  /* 7837 */ ((uint32_t)0x04c02852 | ((uint32_t)(19) << 27)) /* 0.296913455 */,
  /* 7838 */ ((uint32_t)0x04c05d4b | ((uint32_t)(19) << 27)) /* 0.296963971 */,
  /* 7839 */ ((uint32_t)0x04c09243 | ((uint32_t)(19) << 27)) /* 0.297014489 */,

  /* 7840 */ ((uint32_t)0x04c0c73d | ((uint32_t)(19) << 27)) /* 0.297065009 */,
  /* 7841 */ ((uint32_t)0x04c0fc37 | ((uint32_t)(19) << 27)) /* 0.297115531 */,
  /* 7842 */ ((uint32_t)0x04c13131 | ((uint32_t)(19) << 27)) /* 0.297166056 */,
  /* 7843 */ ((uint32_t)0x04c1662d | ((uint32_t)(19) << 27)) /* 0.297216582 */,
  /* 7844 */ ((uint32_t)0x04c19b28 | ((uint32_t)(19) << 27)) /* 0.297267111 */,
  /* 7845 */ ((uint32_t)0x04c1d025 | ((uint32_t)(19) << 27)) /* 0.297317642 */,
  /* 7846 */ ((uint32_t)0x04c20521 | ((uint32_t)(19) << 27)) /* 0.297368175 */,
  /* 7847 */ ((uint32_t)0x04c23a1f | ((uint32_t)(19) << 27)) /* 0.297418710 */,
  /* 7848 */ ((uint32_t)0x04c26f1d | ((uint32_t)(19) << 27)) /* 0.297469248 */,
  /* 7849 */ ((uint32_t)0x04c2a41b | ((uint32_t)(19) << 27)) /* 0.297519787 */,
  /* 7850 */ ((uint32_t)0x04c2d91b | ((uint32_t)(19) << 27)) /* 0.297570329 */,
  /* 7851 */ ((uint32_t)0x04c30e1a | ((uint32_t)(19) << 27)) /* 0.297620873 */,
  /* 7852 */ ((uint32_t)0x04c3431b | ((uint32_t)(19) << 27)) /* 0.297671418 */,
  /* 7853 */ ((uint32_t)0x04c3781c | ((uint32_t)(19) << 27)) /* 0.297721967 */,
  /* 7854 */ ((uint32_t)0x04c3ad1d | ((uint32_t)(19) << 27)) /* 0.297772517 */,
  /* 7855 */ ((uint32_t)0x04c3e21f | ((uint32_t)(19) << 27)) /* 0.297823069 */,

  /* 7856 */ ((uint32_t)0x04c41722 | ((uint32_t)(19) << 27)) /* 0.297873624 */,
  /* 7857 */ ((uint32_t)0x04c44c25 | ((uint32_t)(19) << 27)) /* 0.297924180 */,
  /* 7858 */ ((uint32_t)0x04c48129 | ((uint32_t)(19) << 27)) /* 0.297974739 */,
  /* 7859 */ ((uint32_t)0x04c4b62d | ((uint32_t)(19) << 27)) /* 0.298025300 */,
  /* 7860 */ ((uint32_t)0x04c4eb32 | ((uint32_t)(19) << 27)) /* 0.298075863 */,
  /* 7861 */ ((uint32_t)0x04c52038 | ((uint32_t)(19) << 27)) /* 0.298126429 */,
  /* 7862 */ ((uint32_t)0x04c5553e | ((uint32_t)(19) << 27)) /* 0.298176996 */,
  /* 7863 */ ((uint32_t)0x04c58a44 | ((uint32_t)(19) << 27)) /* 0.298227565 */,
  /* 7864 */ ((uint32_t)0x04c5bf4c | ((uint32_t)(19) << 27)) /* 0.298278137 */,
  /* 7865 */ ((uint32_t)0x04c5f453 | ((uint32_t)(19) << 27)) /* 0.298328711 */,
  /* 7866 */ ((uint32_t)0x04c6295c | ((uint32_t)(19) << 27)) /* 0.298379287 */,
  /* 7867 */ ((uint32_t)0x04c65e65 | ((uint32_t)(19) << 27)) /* 0.298429865 */,
  /* 7868 */ ((uint32_t)0x04c6936e | ((uint32_t)(19) << 27)) /* 0.298480445 */,
  /* 7869 */ ((uint32_t)0x04c6c878 | ((uint32_t)(19) << 27)) /* 0.298531028 */,
  /* 7870 */ ((uint32_t)0x04c6fd83 | ((uint32_t)(19) << 27)) /* 0.298581612 */,
  /* 7871 */ ((uint32_t)0x04c7328e | ((uint32_t)(19) << 27)) /* 0.298632199 */,

  /* 7872 */ ((uint32_t)0x04c7679a | ((uint32_t)(19) << 27)) /* 0.298682788 */,
  /* 7873 */ ((uint32_t)0x04c79ca7 | ((uint32_t)(19) << 27)) /* 0.298733379 */,
  /* 7874 */ ((uint32_t)0x04c7d1b4 | ((uint32_t)(19) << 27)) /* 0.298783972 */,
  /* 7875 */ ((uint32_t)0x04c806c1 | ((uint32_t)(19) << 27)) /* 0.298834567 */,
  /* 7876 */ ((uint32_t)0x04c83bcf | ((uint32_t)(19) << 27)) /* 0.298885165 */,
  /* 7877 */ ((uint32_t)0x04c870de | ((uint32_t)(19) << 27)) /* 0.298935764 */,
  /* 7878 */ ((uint32_t)0x04c8a5ed | ((uint32_t)(19) << 27)) /* 0.298986366 */,
  /* 7879 */ ((uint32_t)0x04c8dafd | ((uint32_t)(19) << 27)) /* 0.299036970 */,
  /* 7880 */ ((uint32_t)0x04c9100d | ((uint32_t)(19) << 27)) /* 0.299087576 */,
  /* 7881 */ ((uint32_t)0x04c9451e | ((uint32_t)(19) << 27)) /* 0.299138184 */,
  /* 7882 */ ((uint32_t)0x04c97a30 | ((uint32_t)(19) << 27)) /* 0.299188794 */,
  /* 7883 */ ((uint32_t)0x04c9af42 | ((uint32_t)(19) << 27)) /* 0.299239406 */,
  /* 7884 */ ((uint32_t)0x04c9e455 | ((uint32_t)(19) << 27)) /* 0.299290021 */,
  /* 7885 */ ((uint32_t)0x04ca1968 | ((uint32_t)(19) << 27)) /* 0.299340638 */,
  /* 7886 */ ((uint32_t)0x04ca4e7c | ((uint32_t)(19) << 27)) /* 0.299391256 */,
  /* 7887 */ ((uint32_t)0x04ca8391 | ((uint32_t)(19) << 27)) /* 0.299441877 */,

  /* 7888 */ ((uint32_t)0x04cab8a6 | ((uint32_t)(19) << 27)) /* 0.299492500 */,
  /* 7889 */ ((uint32_t)0x04caedbb | ((uint32_t)(19) << 27)) /* 0.299543126 */,
  /* 7890 */ ((uint32_t)0x04cb22d1 | ((uint32_t)(19) << 27)) /* 0.299593753 */,
  /* 7891 */ ((uint32_t)0x04cb57e8 | ((uint32_t)(19) << 27)) /* 0.299644382 */,
  /* 7892 */ ((uint32_t)0x04cb8d00 | ((uint32_t)(19) << 27)) /* 0.299695014 */,
  /* 7893 */ ((uint32_t)0x04cbc217 | ((uint32_t)(19) << 27)) /* 0.299745648 */,
  /* 7894 */ ((uint32_t)0x04cbf730 | ((uint32_t)(19) << 27)) /* 0.299796284 */,
  /* 7895 */ ((uint32_t)0x04cc2c49 | ((uint32_t)(19) << 27)) /* 0.299846922 */,
  /* 7896 */ ((uint32_t)0x04cc6163 | ((uint32_t)(19) << 27)) /* 0.299897562 */,
  /* 7897 */ ((uint32_t)0x04cc967d | ((uint32_t)(19) << 27)) /* 0.299948204 */,
  /* 7898 */ ((uint32_t)0x04cccb98 | ((uint32_t)(19) << 27)) /* 0.299998849 */,
  /* 7899 */ ((uint32_t)0x04cd00b3 | ((uint32_t)(19) << 27)) /* 0.300049495 */,
  /* 7900 */ ((uint32_t)0x04cd35cf | ((uint32_t)(19) << 27)) /* 0.300100144 */,
  /* 7901 */ ((uint32_t)0x04cd6aeb | ((uint32_t)(19) << 27)) /* 0.300150795 */,
  /* 7902 */ ((uint32_t)0x04cda008 | ((uint32_t)(19) << 27)) /* 0.300201448 */,
  /* 7903 */ ((uint32_t)0x04cdd526 | ((uint32_t)(19) << 27)) /* 0.300252103 */,

  /* 7904 */ ((uint32_t)0x04ce0a44 | ((uint32_t)(19) << 27)) /* 0.300302761 */,
  /* 7905 */ ((uint32_t)0x04ce3f63 | ((uint32_t)(19) << 27)) /* 0.300353420 */,
  /* 7906 */ ((uint32_t)0x04ce7482 | ((uint32_t)(19) << 27)) /* 0.300404082 */,
  /* 7907 */ ((uint32_t)0x04cea9a2 | ((uint32_t)(19) << 27)) /* 0.300454745 */,
  /* 7908 */ ((uint32_t)0x04cedec3 | ((uint32_t)(19) << 27)) /* 0.300505411 */,
  /* 7909 */ ((uint32_t)0x04cf13e4 | ((uint32_t)(19) << 27)) /* 0.300556079 */,
  /* 7910 */ ((uint32_t)0x04cf4906 | ((uint32_t)(19) << 27)) /* 0.300606749 */,
  /* 7911 */ ((uint32_t)0x04cf7e28 | ((uint32_t)(19) << 27)) /* 0.300657421 */,
  /* 7912 */ ((uint32_t)0x04cfb34b | ((uint32_t)(19) << 27)) /* 0.300708096 */,
  /* 7913 */ ((uint32_t)0x04cfe86e | ((uint32_t)(19) << 27)) /* 0.300758772 */,
  /* 7914 */ ((uint32_t)0x04d01d92 | ((uint32_t)(19) << 27)) /* 0.300809451 */,
  /* 7915 */ ((uint32_t)0x04d052b6 | ((uint32_t)(19) << 27)) /* 0.300860132 */,
  /* 7916 */ ((uint32_t)0x04d087db | ((uint32_t)(19) << 27)) /* 0.300910815 */,
  /* 7917 */ ((uint32_t)0x04d0bd01 | ((uint32_t)(19) << 27)) /* 0.300961500 */,
  /* 7918 */ ((uint32_t)0x04d0f227 | ((uint32_t)(19) << 27)) /* 0.301012187 */,
  /* 7919 */ ((uint32_t)0x04d1274e | ((uint32_t)(19) << 27)) /* 0.301062876 */,

  /* 7920 */ ((uint32_t)0x04d15c76 | ((uint32_t)(19) << 27)) /* 0.301113568 */,
  /* 7921 */ ((uint32_t)0x04d1919e | ((uint32_t)(19) << 27)) /* 0.301164261 */,
  /* 7922 */ ((uint32_t)0x04d1c6c6 | ((uint32_t)(19) << 27)) /* 0.301214957 */,
  /* 7923 */ ((uint32_t)0x04d1fbef | ((uint32_t)(19) << 27)) /* 0.301265655 */,
  /* 7924 */ ((uint32_t)0x04d23119 | ((uint32_t)(19) << 27)) /* 0.301316355 */,
  /* 7925 */ ((uint32_t)0x04d26643 | ((uint32_t)(19) << 27)) /* 0.301367057 */,
  /* 7926 */ ((uint32_t)0x04d29b6e | ((uint32_t)(19) << 27)) /* 0.301417761 */,
  /* 7927 */ ((uint32_t)0x04d2d099 | ((uint32_t)(19) << 27)) /* 0.301468468 */,
  /* 7928 */ ((uint32_t)0x04d305c5 | ((uint32_t)(19) << 27)) /* 0.301519176 */,
  /* 7929 */ ((uint32_t)0x04d33af2 | ((uint32_t)(19) << 27)) /* 0.301569887 */,
  /* 7930 */ ((uint32_t)0x04d3701f | ((uint32_t)(19) << 27)) /* 0.301620599 */,
  /* 7931 */ ((uint32_t)0x04d3a54d | ((uint32_t)(19) << 27)) /* 0.301671314 */,
  /* 7932 */ ((uint32_t)0x04d3da7b | ((uint32_t)(19) << 27)) /* 0.301722031 */,
  /* 7933 */ ((uint32_t)0x04d40faa | ((uint32_t)(19) << 27)) /* 0.301772751 */,
  /* 7934 */ ((uint32_t)0x04d444d9 | ((uint32_t)(19) << 27)) /* 0.301823472 */,
  /* 7935 */ ((uint32_t)0x04d47a09 | ((uint32_t)(19) << 27)) /* 0.301874195 */,

  /* 7936 */ ((uint32_t)0x04d4af3a | ((uint32_t)(19) << 27)) /* 0.301924921 */,
  /* 7937 */ ((uint32_t)0x04d4e46b | ((uint32_t)(19) << 27)) /* 0.301975649 */,
  /* 7938 */ ((uint32_t)0x04d5199c | ((uint32_t)(19) << 27)) /* 0.302026378 */,
  /* 7939 */ ((uint32_t)0x04d54ecf | ((uint32_t)(19) << 27)) /* 0.302077110 */,
  /* 7940 */ ((uint32_t)0x04d58401 | ((uint32_t)(19) << 27)) /* 0.302127845 */,
  /* 7941 */ ((uint32_t)0x04d5b935 | ((uint32_t)(19) << 27)) /* 0.302178581 */,
  /* 7942 */ ((uint32_t)0x04d5ee69 | ((uint32_t)(19) << 27)) /* 0.302229319 */,
  /* 7943 */ ((uint32_t)0x04d6239d | ((uint32_t)(19) << 27)) /* 0.302280060 */,
  /* 7944 */ ((uint32_t)0x04d658d2 | ((uint32_t)(19) << 27)) /* 0.302330802 */,
  /* 7945 */ ((uint32_t)0x04d68e08 | ((uint32_t)(19) << 27)) /* 0.302381547 */,
  /* 7946 */ ((uint32_t)0x04d6c33e | ((uint32_t)(19) << 27)) /* 0.302432294 */,
  /* 7947 */ ((uint32_t)0x04d6f875 | ((uint32_t)(19) << 27)) /* 0.302483043 */,
  /* 7948 */ ((uint32_t)0x04d72dad | ((uint32_t)(19) << 27)) /* 0.302533794 */,
  /* 7949 */ ((uint32_t)0x04d762e5 | ((uint32_t)(19) << 27)) /* 0.302584547 */,
  /* 7950 */ ((uint32_t)0x04d7981d | ((uint32_t)(19) << 27)) /* 0.302635303 */,
  /* 7951 */ ((uint32_t)0x04d7cd56 | ((uint32_t)(19) << 27)) /* 0.302686060 */,

  /* 7952 */ ((uint32_t)0x04d80290 | ((uint32_t)(19) << 27)) /* 0.302736820 */,
  /* 7953 */ ((uint32_t)0x04d837ca | ((uint32_t)(19) << 27)) /* 0.302787581 */,
  /* 7954 */ ((uint32_t)0x04d86d05 | ((uint32_t)(19) << 27)) /* 0.302838345 */,
  /* 7955 */ ((uint32_t)0x04d8a240 | ((uint32_t)(19) << 27)) /* 0.302889111 */,
  /* 7956 */ ((uint32_t)0x04d8d77c | ((uint32_t)(19) << 27)) /* 0.302939879 */,
  /* 7957 */ ((uint32_t)0x04d90cb9 | ((uint32_t)(19) << 27)) /* 0.302990650 */,
  /* 7958 */ ((uint32_t)0x04d941f6 | ((uint32_t)(19) << 27)) /* 0.303041422 */,
  /* 7959 */ ((uint32_t)0x04d97734 | ((uint32_t)(19) << 27)) /* 0.303092197 */,
  /* 7960 */ ((uint32_t)0x04d9ac72 | ((uint32_t)(19) << 27)) /* 0.303142973 */,
  /* 7961 */ ((uint32_t)0x04d9e1b1 | ((uint32_t)(19) << 27)) /* 0.303193752 */,
  /* 7962 */ ((uint32_t)0x04da16f0 | ((uint32_t)(19) << 27)) /* 0.303244533 */,
  /* 7963 */ ((uint32_t)0x04da4c30 | ((uint32_t)(19) << 27)) /* 0.303295316 */,
  /* 7964 */ ((uint32_t)0x04da8171 | ((uint32_t)(19) << 27)) /* 0.303346101 */,
  /* 7965 */ ((uint32_t)0x04dab6b2 | ((uint32_t)(19) << 27)) /* 0.303396889 */,
  /* 7966 */ ((uint32_t)0x04daebf4 | ((uint32_t)(19) << 27)) /* 0.303447678 */,
  /* 7967 */ ((uint32_t)0x04db2136 | ((uint32_t)(19) << 27)) /* 0.303498469 */,

  /* 7968 */ ((uint32_t)0x04db5679 | ((uint32_t)(19) << 27)) /* 0.303549263 */,
  /* 7969 */ ((uint32_t)0x04db8bbc | ((uint32_t)(19) << 27)) /* 0.303600059 */,
  /* 7970 */ ((uint32_t)0x04dbc100 | ((uint32_t)(19) << 27)) /* 0.303650857 */,
  /* 7971 */ ((uint32_t)0x04dbf644 | ((uint32_t)(19) << 27)) /* 0.303701657 */,
  /* 7972 */ ((uint32_t)0x04dc2b8a | ((uint32_t)(19) << 27)) /* 0.303752459 */,
  /* 7973 */ ((uint32_t)0x04dc60cf | ((uint32_t)(19) << 27)) /* 0.303803263 */,
  /* 7974 */ ((uint32_t)0x04dc9616 | ((uint32_t)(19) << 27)) /* 0.303854070 */,
  /* 7975 */ ((uint32_t)0x04dccb5c | ((uint32_t)(19) << 27)) /* 0.303904878 */,
  /* 7976 */ ((uint32_t)0x04dd00a4 | ((uint32_t)(19) << 27)) /* 0.303955689 */,
  /* 7977 */ ((uint32_t)0x04dd35ec | ((uint32_t)(19) << 27)) /* 0.304006502 */,
  /* 7978 */ ((uint32_t)0x04dd6b34 | ((uint32_t)(19) << 27)) /* 0.304057317 */,
  /* 7979 */ ((uint32_t)0x04dda07d | ((uint32_t)(19) << 27)) /* 0.304108134 */,
  /* 7980 */ ((uint32_t)0x04ddd5c7 | ((uint32_t)(19) << 27)) /* 0.304158953 */,
  /* 7981 */ ((uint32_t)0x04de0b11 | ((uint32_t)(19) << 27)) /* 0.304209774 */,
  /* 7982 */ ((uint32_t)0x04de405c | ((uint32_t)(19) << 27)) /* 0.304260597 */,
  /* 7983 */ ((uint32_t)0x04de75a7 | ((uint32_t)(19) << 27)) /* 0.304311423 */,

  /* 7984 */ ((uint32_t)0x04deaaf3 | ((uint32_t)(19) << 27)) /* 0.304362251 */,
  /* 7985 */ ((uint32_t)0x04dee040 | ((uint32_t)(19) << 27)) /* 0.304413080 */,
  /* 7986 */ ((uint32_t)0x04df158d | ((uint32_t)(19) << 27)) /* 0.304463912 */,
  /* 7987 */ ((uint32_t)0x04df4adb | ((uint32_t)(19) << 27)) /* 0.304514746 */,
  /* 7988 */ ((uint32_t)0x04df8029 | ((uint32_t)(19) << 27)) /* 0.304565582 */,
  /* 7989 */ ((uint32_t)0x04dfb578 | ((uint32_t)(19) << 27)) /* 0.304616421 */,
  /* 7990 */ ((uint32_t)0x04dfeac7 | ((uint32_t)(19) << 27)) /* 0.304667261 */,
  /* 7991 */ ((uint32_t)0x04e02017 | ((uint32_t)(19) << 27)) /* 0.304718103 */,
  /* 7992 */ ((uint32_t)0x04e05567 | ((uint32_t)(19) << 27)) /* 0.304768948 */,
  /* 7993 */ ((uint32_t)0x04e08ab8 | ((uint32_t)(19) << 27)) /* 0.304819795 */,
  /* 7994 */ ((uint32_t)0x04e0c00a | ((uint32_t)(19) << 27)) /* 0.304870644 */,
  /* 7995 */ ((uint32_t)0x04e0f55c | ((uint32_t)(19) << 27)) /* 0.304921495 */,
  /* 7996 */ ((uint32_t)0x04e12aaf | ((uint32_t)(19) << 27)) /* 0.304972348 */,
  /* 7997 */ ((uint32_t)0x04e16002 | ((uint32_t)(19) << 27)) /* 0.305023203 */,
  /* 7998 */ ((uint32_t)0x04e19556 | ((uint32_t)(19) << 27)) /* 0.305074060 */,
  /* 7999 */ ((uint32_t)0x04e1caab | ((uint32_t)(19) << 27)) /* 0.305124920 */,

  /* 8000 */ ((uint32_t)0x04e20000 | ((uint32_t)(19) << 27)) /* 0.305175781 */,
  /* 8001 */ ((uint32_t)0x04e23555 | ((uint32_t)(19) << 27)) /* 0.305226645 */,
  /* 8002 */ ((uint32_t)0x04e26aac | ((uint32_t)(19) << 27)) /* 0.305277511 */,
  /* 8003 */ ((uint32_t)0x04e2a002 | ((uint32_t)(19) << 27)) /* 0.305328379 */,
  /* 8004 */ ((uint32_t)0x04e2d55a | ((uint32_t)(19) << 27)) /* 0.305379249 */,
  /* 8005 */ ((uint32_t)0x04e30ab2 | ((uint32_t)(19) << 27)) /* 0.305430121 */,
  /* 8006 */ ((uint32_t)0x04e3400a | ((uint32_t)(19) << 27)) /* 0.305480995 */,
  /* 8007 */ ((uint32_t)0x04e37563 | ((uint32_t)(19) << 27)) /* 0.305531872 */,
  /* 8008 */ ((uint32_t)0x04e3aabd | ((uint32_t)(19) << 27)) /* 0.305582750 */,
  /* 8009 */ ((uint32_t)0x04e3e017 | ((uint32_t)(19) << 27)) /* 0.305633631 */,
  /* 8010 */ ((uint32_t)0x04e41572 | ((uint32_t)(19) << 27)) /* 0.305684513 */,
  /* 8011 */ ((uint32_t)0x04e44acd | ((uint32_t)(19) << 27)) /* 0.305735398 */,
  /* 8012 */ ((uint32_t)0x04e48029 | ((uint32_t)(19) << 27)) /* 0.305786285 */,
  /* 8013 */ ((uint32_t)0x04e4b585 | ((uint32_t)(19) << 27)) /* 0.305837174 */,
  /* 8014 */ ((uint32_t)0x04e4eae2 | ((uint32_t)(19) << 27)) /* 0.305888066 */,
  /* 8015 */ ((uint32_t)0x04e52040 | ((uint32_t)(19) << 27)) /* 0.305938959 */,

  /* 8016 */ ((uint32_t)0x04e5559e | ((uint32_t)(19) << 27)) /* 0.305989854 */,
  /* 8017 */ ((uint32_t)0x04e58afd | ((uint32_t)(19) << 27)) /* 0.306040752 */,
  /* 8018 */ ((uint32_t)0x04e5c05c | ((uint32_t)(19) << 27)) /* 0.306091652 */,
  /* 8019 */ ((uint32_t)0x04e5f5bc | ((uint32_t)(19) << 27)) /* 0.306142554 */,
  /* 8020 */ ((uint32_t)0x04e62b1c | ((uint32_t)(19) << 27)) /* 0.306193457 */,
  /* 8021 */ ((uint32_t)0x04e6607d | ((uint32_t)(19) << 27)) /* 0.306244364 */,
  /* 8022 */ ((uint32_t)0x04e695df | ((uint32_t)(19) << 27)) /* 0.306295272 */,
  /* 8023 */ ((uint32_t)0x04e6cb41 | ((uint32_t)(19) << 27)) /* 0.306346182 */,
  /* 8024 */ ((uint32_t)0x04e700a3 | ((uint32_t)(19) << 27)) /* 0.306397094 */,
  /* 8025 */ ((uint32_t)0x04e73607 | ((uint32_t)(19) << 27)) /* 0.306448009 */,
  /* 8026 */ ((uint32_t)0x04e76b6b | ((uint32_t)(19) << 27)) /* 0.306498925 */,
  /* 8027 */ ((uint32_t)0x04e7a0cf | ((uint32_t)(19) << 27)) /* 0.306549844 */,
  /* 8028 */ ((uint32_t)0x04e7d634 | ((uint32_t)(19) << 27)) /* 0.306600765 */,
  /* 8029 */ ((uint32_t)0x04e80b99 | ((uint32_t)(19) << 27)) /* 0.306651688 */,
  /* 8030 */ ((uint32_t)0x04e84100 | ((uint32_t)(19) << 27)) /* 0.306702613 */,
  /* 8031 */ ((uint32_t)0x04e87666 | ((uint32_t)(19) << 27)) /* 0.306753540 */,

  /* 8032 */ ((uint32_t)0x04e8abcd | ((uint32_t)(19) << 27)) /* 0.306804470 */,
  /* 8033 */ ((uint32_t)0x04e8e135 | ((uint32_t)(19) << 27)) /* 0.306855401 */,
  /* 8034 */ ((uint32_t)0x04e9169e | ((uint32_t)(19) << 27)) /* 0.306906334 */,
  /* 8035 */ ((uint32_t)0x04e94c07 | ((uint32_t)(19) << 27)) /* 0.306957270 */,
  /* 8036 */ ((uint32_t)0x04e98170 | ((uint32_t)(19) << 27)) /* 0.307008208 */,
  /* 8037 */ ((uint32_t)0x04e9b6da | ((uint32_t)(19) << 27)) /* 0.307059148 */,
  /* 8038 */ ((uint32_t)0x04e9ec45 | ((uint32_t)(19) << 27)) /* 0.307110090 */,
  /* 8039 */ ((uint32_t)0x04ea21b0 | ((uint32_t)(19) << 27)) /* 0.307161034 */,
  /* 8040 */ ((uint32_t)0x04ea571c | ((uint32_t)(19) << 27)) /* 0.307211980 */,
  /* 8041 */ ((uint32_t)0x04ea8c88 | ((uint32_t)(19) << 27)) /* 0.307262928 */,
  /* 8042 */ ((uint32_t)0x04eac1f5 | ((uint32_t)(19) << 27)) /* 0.307313879 */,
  /* 8043 */ ((uint32_t)0x04eaf762 | ((uint32_t)(19) << 27)) /* 0.307364831 */,
  /* 8044 */ ((uint32_t)0x04eb2cd0 | ((uint32_t)(19) << 27)) /* 0.307415786 */,
  /* 8045 */ ((uint32_t)0x04eb623f | ((uint32_t)(19) << 27)) /* 0.307466743 */,
  /* 8046 */ ((uint32_t)0x04eb97ae | ((uint32_t)(19) << 27)) /* 0.307517702 */,
  /* 8047 */ ((uint32_t)0x04ebcd1e | ((uint32_t)(19) << 27)) /* 0.307568663 */,

  /* 8048 */ ((uint32_t)0x04ec028e | ((uint32_t)(19) << 27)) /* 0.307619626 */,
  /* 8049 */ ((uint32_t)0x04ec37ff | ((uint32_t)(19) << 27)) /* 0.307670591 */,
  /* 8050 */ ((uint32_t)0x04ec6d71 | ((uint32_t)(19) << 27)) /* 0.307721558 */,
  /* 8051 */ ((uint32_t)0x04eca2e3 | ((uint32_t)(19) << 27)) /* 0.307772528 */,
  /* 8052 */ ((uint32_t)0x04ecd855 | ((uint32_t)(19) << 27)) /* 0.307823499 */,
  /* 8053 */ ((uint32_t)0x04ed0dc8 | ((uint32_t)(19) << 27)) /* 0.307874473 */,
  /* 8054 */ ((uint32_t)0x04ed433c | ((uint32_t)(19) << 27)) /* 0.307925449 */,
  /* 8055 */ ((uint32_t)0x04ed78b0 | ((uint32_t)(19) << 27)) /* 0.307976426 */,
  /* 8056 */ ((uint32_t)0x04edae25 | ((uint32_t)(19) << 27)) /* 0.308027406 */,
  /* 8057 */ ((uint32_t)0x04ede39a | ((uint32_t)(19) << 27)) /* 0.308078389 */,
  /* 8058 */ ((uint32_t)0x04ee1910 | ((uint32_t)(19) << 27)) /* 0.308129373 */,
  /* 8059 */ ((uint32_t)0x04ee4e87 | ((uint32_t)(19) << 27)) /* 0.308180359 */,
  /* 8060 */ ((uint32_t)0x04ee83fe | ((uint32_t)(19) << 27)) /* 0.308231347 */,
  /* 8061 */ ((uint32_t)0x04eeb976 | ((uint32_t)(19) << 27)) /* 0.308282338 */,
  /* 8062 */ ((uint32_t)0x04eeeeee | ((uint32_t)(19) << 27)) /* 0.308333331 */,
  /* 8063 */ ((uint32_t)0x04ef2467 | ((uint32_t)(19) << 27)) /* 0.308384325 */,

  /* 8064 */ ((uint32_t)0x04ef59e0 | ((uint32_t)(19) << 27)) /* 0.308435322 */,
  /* 8065 */ ((uint32_t)0x04ef8f5a | ((uint32_t)(19) << 27)) /* 0.308486321 */,
  /* 8066 */ ((uint32_t)0x04efc4d5 | ((uint32_t)(19) << 27)) /* 0.308537322 */,
  /* 8067 */ ((uint32_t)0x04effa50 | ((uint32_t)(19) << 27)) /* 0.308588325 */,
  /* 8068 */ ((uint32_t)0x04f02fcb | ((uint32_t)(19) << 27)) /* 0.308639331 */,
  /* 8069 */ ((uint32_t)0x04f06547 | ((uint32_t)(19) << 27)) /* 0.308690338 */,
  /* 8070 */ ((uint32_t)0x04f09ac4 | ((uint32_t)(19) << 27)) /* 0.308741348 */,
  /* 8071 */ ((uint32_t)0x04f0d041 | ((uint32_t)(19) << 27)) /* 0.308792359 */,
  /* 8072 */ ((uint32_t)0x04f105bf | ((uint32_t)(19) << 27)) /* 0.308843373 */,
  /* 8073 */ ((uint32_t)0x04f13b3e | ((uint32_t)(19) << 27)) /* 0.308894389 */,
  /* 8074 */ ((uint32_t)0x04f170bd | ((uint32_t)(19) << 27)) /* 0.308945407 */,
  /* 8075 */ ((uint32_t)0x04f1a63c | ((uint32_t)(19) << 27)) /* 0.308996427 */,
  /* 8076 */ ((uint32_t)0x04f1dbbd | ((uint32_t)(19) << 27)) /* 0.309047449 */,
  /* 8077 */ ((uint32_t)0x04f2113d | ((uint32_t)(19) << 27)) /* 0.309098473 */,
  /* 8078 */ ((uint32_t)0x04f246bf | ((uint32_t)(19) << 27)) /* 0.309149499 */,
  /* 8079 */ ((uint32_t)0x04f27c40 | ((uint32_t)(19) << 27)) /* 0.309200528 */,

  /* 8080 */ ((uint32_t)0x04f2b1c3 | ((uint32_t)(19) << 27)) /* 0.309251558 */,
  /* 8081 */ ((uint32_t)0x04f2e746 | ((uint32_t)(19) << 27)) /* 0.309302591 */,
  /* 8082 */ ((uint32_t)0x04f31cc9 | ((uint32_t)(19) << 27)) /* 0.309353626 */,
  /* 8083 */ ((uint32_t)0x04f3524d | ((uint32_t)(19) << 27)) /* 0.309404663 */,
  /* 8084 */ ((uint32_t)0x04f387d2 | ((uint32_t)(19) << 27)) /* 0.309455702 */,
  /* 8085 */ ((uint32_t)0x04f3bd57 | ((uint32_t)(19) << 27)) /* 0.309506743 */,
  /* 8086 */ ((uint32_t)0x04f3f2dd | ((uint32_t)(19) << 27)) /* 0.309557786 */,
  /* 8087 */ ((uint32_t)0x04f42864 | ((uint32_t)(19) << 27)) /* 0.309608831 */,
  /* 8088 */ ((uint32_t)0x04f45dea | ((uint32_t)(19) << 27)) /* 0.309659879 */,
  /* 8089 */ ((uint32_t)0x04f49372 | ((uint32_t)(19) << 27)) /* 0.309710928 */,
  /* 8090 */ ((uint32_t)0x04f4c8fa | ((uint32_t)(19) << 27)) /* 0.309761980 */,
  /* 8091 */ ((uint32_t)0x04f4fe83 | ((uint32_t)(19) << 27)) /* 0.309813033 */,
  /* 8092 */ ((uint32_t)0x04f5340c | ((uint32_t)(19) << 27)) /* 0.309864089 */,
  /* 8093 */ ((uint32_t)0x04f56996 | ((uint32_t)(19) << 27)) /* 0.309915147 */,
  /* 8094 */ ((uint32_t)0x04f59f20 | ((uint32_t)(19) << 27)) /* 0.309966207 */,
  /* 8095 */ ((uint32_t)0x04f5d4ab | ((uint32_t)(19) << 27)) /* 0.310017269 */,

  /* 8096 */ ((uint32_t)0x04f60a36 | ((uint32_t)(19) << 27)) /* 0.310068333 */,
  /* 8097 */ ((uint32_t)0x04f63fc2 | ((uint32_t)(19) << 27)) /* 0.310119400 */,
  /* 8098 */ ((uint32_t)0x04f6754f | ((uint32_t)(19) << 27)) /* 0.310170468 */,
  /* 8099 */ ((uint32_t)0x04f6aadc | ((uint32_t)(19) << 27)) /* 0.310221539 */,
  /* 8100 */ ((uint32_t)0x04f6e06a | ((uint32_t)(19) << 27)) /* 0.310272611 */,
  /* 8101 */ ((uint32_t)0x04f715f8 | ((uint32_t)(19) << 27)) /* 0.310323686 */,
  /* 8102 */ ((uint32_t)0x04f74b87 | ((uint32_t)(19) << 27)) /* 0.310374763 */,
  /* 8103 */ ((uint32_t)0x04f78116 | ((uint32_t)(19) << 27)) /* 0.310425842 */,
  /* 8104 */ ((uint32_t)0x04f7b6a6 | ((uint32_t)(19) << 27)) /* 0.310476923 */,
  /* 8105 */ ((uint32_t)0x04f7ec37 | ((uint32_t)(19) << 27)) /* 0.310528006 */,
  /* 8106 */ ((uint32_t)0x04f821c8 | ((uint32_t)(19) << 27)) /* 0.310579091 */,
  /* 8107 */ ((uint32_t)0x04f85759 | ((uint32_t)(19) << 27)) /* 0.310630179 */,
  /* 8108 */ ((uint32_t)0x04f88cec | ((uint32_t)(19) << 27)) /* 0.310681268 */,
  /* 8109 */ ((uint32_t)0x04f8c27e | ((uint32_t)(19) << 27)) /* 0.310732360 */,
  /* 8110 */ ((uint32_t)0x04f8f812 | ((uint32_t)(19) << 27)) /* 0.310783453 */,
  /* 8111 */ ((uint32_t)0x04f92da6 | ((uint32_t)(19) << 27)) /* 0.310834549 */,

  /* 8112 */ ((uint32_t)0x04f9633a | ((uint32_t)(19) << 27)) /* 0.310885647 */,
  /* 8113 */ ((uint32_t)0x04f998cf | ((uint32_t)(19) << 27)) /* 0.310936747 */,
  /* 8114 */ ((uint32_t)0x04f9ce65 | ((uint32_t)(19) << 27)) /* 0.310987849 */,
  /* 8115 */ ((uint32_t)0x04fa03fb | ((uint32_t)(19) << 27)) /* 0.311038953 */,
  /* 8116 */ ((uint32_t)0x04fa3992 | ((uint32_t)(19) << 27)) /* 0.311090059 */,
  /* 8117 */ ((uint32_t)0x04fa6f29 | ((uint32_t)(19) << 27)) /* 0.311141168 */,
  /* 8118 */ ((uint32_t)0x04faa4c1 | ((uint32_t)(19) << 27)) /* 0.311192278 */,
  /* 8119 */ ((uint32_t)0x04fada59 | ((uint32_t)(19) << 27)) /* 0.311243390 */,
  /* 8120 */ ((uint32_t)0x04fb0ff2 | ((uint32_t)(19) << 27)) /* 0.311294505 */,
  /* 8121 */ ((uint32_t)0x04fb458c | ((uint32_t)(19) << 27)) /* 0.311345622 */,
  /* 8122 */ ((uint32_t)0x04fb7b26 | ((uint32_t)(19) << 27)) /* 0.311396741 */,
  /* 8123 */ ((uint32_t)0x04fbb0c1 | ((uint32_t)(19) << 27)) /* 0.311447862 */,
  /* 8124 */ ((uint32_t)0x04fbe65c | ((uint32_t)(19) << 27)) /* 0.311498985 */,
  /* 8125 */ ((uint32_t)0x04fc1bf8 | ((uint32_t)(19) << 27)) /* 0.311550110 */,
  /* 8126 */ ((uint32_t)0x04fc5194 | ((uint32_t)(19) << 27)) /* 0.311601237 */,
  /* 8127 */ ((uint32_t)0x04fc8731 | ((uint32_t)(19) << 27)) /* 0.311652366 */,

  /* 8128 */ ((uint32_t)0x04fcbcce | ((uint32_t)(19) << 27)) /* 0.311703498 */,
  /* 8129 */ ((uint32_t)0x04fcf26c | ((uint32_t)(19) << 27)) /* 0.311754631 */,
  /* 8130 */ ((uint32_t)0x04fd280b | ((uint32_t)(19) << 27)) /* 0.311805767 */,
  /* 8131 */ ((uint32_t)0x04fd5daa | ((uint32_t)(19) << 27)) /* 0.311856905 */,
  /* 8132 */ ((uint32_t)0x04fd934a | ((uint32_t)(19) << 27)) /* 0.311908044 */,
  /* 8133 */ ((uint32_t)0x04fdc8ea | ((uint32_t)(19) << 27)) /* 0.311959186 */,
  /* 8134 */ ((uint32_t)0x04fdfe8b | ((uint32_t)(19) << 27)) /* 0.312010330 */,
  /* 8135 */ ((uint32_t)0x04fe342c | ((uint32_t)(19) << 27)) /* 0.312061476 */,
  /* 8136 */ ((uint32_t)0x04fe69ce | ((uint32_t)(19) << 27)) /* 0.312112625 */,
  /* 8137 */ ((uint32_t)0x04fe9f71 | ((uint32_t)(19) << 27)) /* 0.312163775 */,
  /* 8138 */ ((uint32_t)0x04fed514 | ((uint32_t)(19) << 27)) /* 0.312214927 */,
  /* 8139 */ ((uint32_t)0x04ff0ab8 | ((uint32_t)(19) << 27)) /* 0.312266082 */,
  /* 8140 */ ((uint32_t)0x04ff405c | ((uint32_t)(19) << 27)) /* 0.312317238 */,
  /* 8141 */ ((uint32_t)0x04ff7601 | ((uint32_t)(19) << 27)) /* 0.312368397 */,
  /* 8142 */ ((uint32_t)0x04ffaba6 | ((uint32_t)(19) << 27)) /* 0.312419558 */,
  /* 8143 */ ((uint32_t)0x04ffe14c | ((uint32_t)(19) << 27)) /* 0.312470720 */,

  /* 8144 */ ((uint32_t)0x050016f3 | ((uint32_t)(19) << 27)) /* 0.312521885 */,
  /* 8145 */ ((uint32_t)0x05004c9a | ((uint32_t)(19) << 27)) /* 0.312573052 */,
  /* 8146 */ ((uint32_t)0x05008241 | ((uint32_t)(19) << 27)) /* 0.312624222 */,
  /* 8147 */ ((uint32_t)0x0500b7e9 | ((uint32_t)(19) << 27)) /* 0.312675393 */,
  /* 8148 */ ((uint32_t)0x0500ed92 | ((uint32_t)(19) << 27)) /* 0.312726566 */,
  /* 8149 */ ((uint32_t)0x0501233b | ((uint32_t)(19) << 27)) /* 0.312777742 */,
  /* 8150 */ ((uint32_t)0x050158e5 | ((uint32_t)(19) << 27)) /* 0.312828919 */,
  /* 8151 */ ((uint32_t)0x05018e90 | ((uint32_t)(19) << 27)) /* 0.312880099 */,
  /* 8152 */ ((uint32_t)0x0501c43b | ((uint32_t)(19) << 27)) /* 0.312931280 */,
  /* 8153 */ ((uint32_t)0x0501f9e6 | ((uint32_t)(19) << 27)) /* 0.312982464 */,
  /* 8154 */ ((uint32_t)0x05022f92 | ((uint32_t)(19) << 27)) /* 0.313033650 */,
  /* 8155 */ ((uint32_t)0x0502653f | ((uint32_t)(19) << 27)) /* 0.313084838 */,
  /* 8156 */ ((uint32_t)0x05029aec | ((uint32_t)(19) << 27)) /* 0.313136028 */,
  /* 8157 */ ((uint32_t)0x0502d09a | ((uint32_t)(19) << 27)) /* 0.313187220 */,
  /* 8158 */ ((uint32_t)0x05030648 | ((uint32_t)(19) << 27)) /* 0.313238414 */,
  /* 8159 */ ((uint32_t)0x05033bf7 | ((uint32_t)(19) << 27)) /* 0.313289611 */,

  /* 8160 */ ((uint32_t)0x050371a7 | ((uint32_t)(19) << 27)) /* 0.313340809 */,
  /* 8161 */ ((uint32_t)0x0503a757 | ((uint32_t)(19) << 27)) /* 0.313392010 */,
  /* 8162 */ ((uint32_t)0x0503dd07 | ((uint32_t)(19) << 27)) /* 0.313443212 */,
  /* 8163 */ ((uint32_t)0x050412b9 | ((uint32_t)(19) << 27)) /* 0.313494417 */,
  /* 8164 */ ((uint32_t)0x0504486a | ((uint32_t)(19) << 27)) /* 0.313545624 */,
  /* 8165 */ ((uint32_t)0x05047e1d | ((uint32_t)(19) << 27)) /* 0.313596833 */,
  /* 8166 */ ((uint32_t)0x0504b3cf | ((uint32_t)(19) << 27)) /* 0.313648044 */,
  /* 8167 */ ((uint32_t)0x0504e983 | ((uint32_t)(19) << 27)) /* 0.313699257 */,
  /* 8168 */ ((uint32_t)0x05051f37 | ((uint32_t)(19) << 27)) /* 0.313750472 */,
  /* 8169 */ ((uint32_t)0x050554eb | ((uint32_t)(19) << 27)) /* 0.313801689 */,
  /* 8170 */ ((uint32_t)0x05058aa0 | ((uint32_t)(19) << 27)) /* 0.313852909 */,
  /* 8171 */ ((uint32_t)0x0505c056 | ((uint32_t)(19) << 27)) /* 0.313904130 */,
  /* 8172 */ ((uint32_t)0x0505f60c | ((uint32_t)(19) << 27)) /* 0.313955354 */,
  /* 8173 */ ((uint32_t)0x05062bc3 | ((uint32_t)(19) << 27)) /* 0.314006579 */,
  /* 8174 */ ((uint32_t)0x0506617a | ((uint32_t)(19) << 27)) /* 0.314057807 */,
  /* 8175 */ ((uint32_t)0x05069732 | ((uint32_t)(19) << 27)) /* 0.314109037 */,

  /* 8176 */ ((uint32_t)0x0506cceb | ((uint32_t)(19) << 27)) /* 0.314160269 */,
  /* 8177 */ ((uint32_t)0x050702a4 | ((uint32_t)(19) << 27)) /* 0.314211502 */,
  /* 8178 */ ((uint32_t)0x0507385d | ((uint32_t)(19) << 27)) /* 0.314262739 */,
  /* 8179 */ ((uint32_t)0x05076e17 | ((uint32_t)(19) << 27)) /* 0.314313977 */,
  /* 8180 */ ((uint32_t)0x0507a3d2 | ((uint32_t)(19) << 27)) /* 0.314365217 */,
  /* 8181 */ ((uint32_t)0x0507d98d | ((uint32_t)(19) << 27)) /* 0.314416459 */,
  /* 8182 */ ((uint32_t)0x05080f49 | ((uint32_t)(19) << 27)) /* 0.314467704 */,
  /* 8183 */ ((uint32_t)0x05084506 | ((uint32_t)(19) << 27)) /* 0.314518950 */,
  /* 8184 */ ((uint32_t)0x05087ac2 | ((uint32_t)(19) << 27)) /* 0.314570199 */,
  /* 8185 */ ((uint32_t)0x0508b080 | ((uint32_t)(19) << 27)) /* 0.314621449 */,
  /* 8186 */ ((uint32_t)0x0508e63e | ((uint32_t)(19) << 27)) /* 0.314672702 */,
  /* 8187 */ ((uint32_t)0x05091bfd | ((uint32_t)(19) << 27)) /* 0.314723957 */,
  /* 8188 */ ((uint32_t)0x050951bc | ((uint32_t)(19) << 27)) /* 0.314775214 */,
  /* 8189 */ ((uint32_t)0x0509877c | ((uint32_t)(19) << 27)) /* 0.314826473 */,
  /* 8190 */ ((uint32_t)0x0509bd3c | ((uint32_t)(19) << 27)) /* 0.314877734 */,
  /* 8191 */ ((uint32_t)0x0509f2fd | ((uint32_t)(19) << 27)) /* 0.314928997 */,

  /* 8192 */ ((uint32_t)0x050a28be | ((uint32_t)(19) << 27)) /* 0.314980262 */,
  /* 8193 */ ((uint32_t)0x050a5e80 | ((uint32_t)(19) << 27)) /* 0.315031530 */,
  /* 8194 */ ((uint32_t)0x050a9443 | ((uint32_t)(19) << 27)) /* 0.315082799 */,
  /* 8195 */ ((uint32_t)0x050aca06 | ((uint32_t)(19) << 27)) /* 0.315134071 */,
  /* 8196 */ ((uint32_t)0x050affc9 | ((uint32_t)(19) << 27)) /* 0.315185344 */,
  /* 8197 */ ((uint32_t)0x050b358e | ((uint32_t)(19) << 27)) /* 0.315236620 */,
  /* 8198 */ ((uint32_t)0x050b6b52 | ((uint32_t)(19) << 27)) /* 0.315287898 */,
  /* 8199 */ ((uint32_t)0x050ba118 | ((uint32_t)(19) << 27)) /* 0.315339178 */,
  /* 8200 */ ((uint32_t)0x050bd6de | ((uint32_t)(19) << 27)) /* 0.315390460 */,
  /* 8201 */ ((uint32_t)0x050c0ca4 | ((uint32_t)(19) << 27)) /* 0.315441744 */,
  /* 8202 */ ((uint32_t)0x050c426b | ((uint32_t)(19) << 27)) /* 0.315493030 */,
  /* 8203 */ ((uint32_t)0x050c7833 | ((uint32_t)(19) << 27)) /* 0.315544318 */,
  /* 8204 */ ((uint32_t)0x050cadfb | ((uint32_t)(19) << 27)) /* 0.315595608 */,
  /* 8205 */ ((uint32_t)0x050ce3c4 | ((uint32_t)(19) << 27)) /* 0.315646901 */,
  /* 8206 */ ((uint32_t)0x050d198d | ((uint32_t)(19) << 27)) /* 0.315698195 */,

};

/*
 * fractional powers of two
 * used for requantization and joint stereo decoding
 *
 * root_table[3 + x] = 2^(x/4)
 */
static den_mad_fixed_t const root_table[7] ICONST_ATTR MEM_ALIGN_ATTR = {
  DENMAD_F(0x09837f05) /* 2^(-3/4) == 0.59460355750136 */,
  DENMAD_F(0x0b504f33) /* 2^(-2/4) == 0.70710678118655 */,
  DENMAD_F(0x0d744fcd) /* 2^(-1/4) == 0.84089641525371 */,
  DENMAD_F(0x10000000) /* 2^( 0/4) == 1.00000000000000 */,
  DENMAD_F(0x1306fe0a) /* 2^(+1/4) == 1.18920711500272 */,
  DENMAD_F(0x16a09e66) /* 2^(+2/4) == 1.41421356237310 */,
  DENMAD_F(0x1ae89f99) /* 2^(+3/4) == 1.68179283050743 */
};

/*
 * coefficients for aliasing reduction
 * derived from Table B.9 of ISO/IEC 11172-3
 *
 *  c[]  = { -0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037 }
 * cs[i] =    1 / sqrt(1 + c[i]^2)
 * ca[i] = c[i] / sqrt(1 + c[i]^2)
 */
static den_mad_fixed_t const cs[8] ICONST_ATTR MEM_ALIGN_ATTR = {
  +DENMAD_F(0x0db84a81) /* +0.857492926 */, +DENMAD_F(0x0e1b9d7f) /* +0.881741997 */,
  +DENMAD_F(0x0f31adcf) /* +0.949628649 */, +DENMAD_F(0x0fbba815) /* +0.983314592 */,
  +DENMAD_F(0x0feda417) /* +0.995517816 */, +DENMAD_F(0x0ffc8fc8) /* +0.999160558 */,
  +DENMAD_F(0x0fff964c) /* +0.999899195 */, +DENMAD_F(0x0ffff8d3) /* +0.999993155 */
};

static den_mad_fixed_t const ca[8] ICONST_ATTR MEM_ALIGN_ATTR = {
  -DENMAD_F(0x083b5fe7) /* -0.514495755 */, -DENMAD_F(0x078c36d2) /* -0.471731969 */,
  -DENMAD_F(0x05039814) /* -0.313377454 */, -DENMAD_F(0x02e91dd1) /* -0.181913200 */,
  -DENMAD_F(0x0183603a) /* -0.094574193 */, -DENMAD_F(0x00a7cb87) /* -0.040965583 */,
  -DENMAD_F(0x003a2847) /* -0.014198569 */, -DENMAD_F(0x000f27b4) /* -0.003699975 */
};

/*
 * IMDCT coefficients for short blocks
 * derived from section 2.4.3.4.10.2 of ISO/IEC 11172-3
 *
 * imdct_s[i/even][k] = cos((PI / 24) * (2 *       (i / 2) + 7) * (2 * k + 1))
 * imdct_s[i /odd][k] = cos((PI / 24) * (2 * (6 + (i-1)/2) + 7) * (2 * k + 1))
 */
static den_mad_fixed_t const imdct_s[6][6] ICONST_ATTR MEM_ALIGN_ATTR = {
/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

  /*  0 */  {  DENMAD_F(0x09bd7ca0) /*  0.608761429 */,
              -DENMAD_F(0x0ec835e8) /* -0.923879533 */,
              -DENMAD_F(0x0216a2a2) /* -0.130526192 */,
               DENMAD_F(0x0fdcf549) /*  0.991444861 */,
              -DENMAD_F(0x061f78aa) /* -0.382683432 */,
              -DENMAD_F(0x0cb19346) /* -0.793353340 */ },

  /*  6 */  { -DENMAD_F(0x0cb19346) /* -0.793353340 */,
               DENMAD_F(0x061f78aa) /*  0.382683432 */,
               DENMAD_F(0x0fdcf549) /*  0.991444861 */,
               DENMAD_F(0x0216a2a2) /*  0.130526192 */,
              -DENMAD_F(0x0ec835e8) /* -0.923879533 */,
              -DENMAD_F(0x09bd7ca0) /* -0.608761429 */ },

  /*  1 */  {  DENMAD_F(0x061f78aa) /*  0.382683432 */,
              -DENMAD_F(0x0ec835e8) /* -0.923879533 */,
               DENMAD_F(0x0ec835e8) /*  0.923879533 */,
              -DENMAD_F(0x061f78aa) /* -0.382683432 */,
              -DENMAD_F(0x061f78aa) /* -0.382683432 */,
               DENMAD_F(0x0ec835e8) /*  0.923879533 */ },

  /*  7 */  { -DENMAD_F(0x0ec835e8) /* -0.923879533 */,
              -DENMAD_F(0x061f78aa) /* -0.382683432 */,
               DENMAD_F(0x061f78aa) /*  0.382683432 */,
               DENMAD_F(0x0ec835e8) /*  0.923879533 */,
               DENMAD_F(0x0ec835e8) /*  0.923879533 */,
               DENMAD_F(0x061f78aa) /*  0.382683432 */ },

  /*  2 */  {  DENMAD_F(0x0216a2a2) /*  0.130526192 */,
              -DENMAD_F(0x061f78aa) /* -0.382683432 */,
               DENMAD_F(0x09bd7ca0) /*  0.608761429 */,
              -DENMAD_F(0x0cb19346) /* -0.793353340 */,
               DENMAD_F(0x0ec835e8) /*  0.923879533 */,
              -DENMAD_F(0x0fdcf549) /* -0.991444861 */ },

  /*  8 */  { -DENMAD_F(0x0fdcf549) /* -0.991444861 */,
              -DENMAD_F(0x0ec835e8) /* -0.923879533 */,
              -DENMAD_F(0x0cb19346) /* -0.793353340 */,
              -DENMAD_F(0x09bd7ca0) /* -0.608761429 */,
              -DENMAD_F(0x061f78aa) /* -0.382683432 */,
              -DENMAD_F(0x0216a2a2) /* -0.130526192 */ }

};

# if !defined(FPM_ARM)
/*
 * windowing coefficients for long blocks
 * derived from section 2.4.3.4.10.3 of ISO/IEC 11172-3
 *
 * window_l[i] = sin((PI / 36) * (i + 1/2))
 */
static
den_mad_fixed_t const window_l[36] ICONST_ATTR MEM_ALIGN_ATTR = {
  DENMAD_F(0x00b2aa3e) /* 0.043619387 */, DENMAD_F(0x0216a2a2) /* 0.130526192 */,
  DENMAD_F(0x03768962) /* 0.216439614 */, DENMAD_F(0x04cfb0e2) /* 0.300705800 */,
  DENMAD_F(0x061f78aa) /* 0.382683432 */, DENMAD_F(0x07635284) /* 0.461748613 */,
  DENMAD_F(0x0898c779) /* 0.537299608 */, DENMAD_F(0x09bd7ca0) /* 0.608761429 */,
  DENMAD_F(0x0acf37ad) /* 0.675590208 */, DENMAD_F(0x0bcbe352) /* 0.737277337 */,
  DENMAD_F(0x0cb19346) /* 0.793353340 */, DENMAD_F(0x0d7e8807) /* 0.843391446 */,

  DENMAD_F(0x0e313245) /* 0.887010833 */, DENMAD_F(0x0ec835e8) /* 0.923879533 */,
  DENMAD_F(0x0f426cb5) /* 0.953716951 */, DENMAD_F(0x0f9ee890) /* 0.976296007 */,
  DENMAD_F(0x0fdcf549) /* 0.991444861 */, DENMAD_F(0x0ffc19fd) /* 0.999048222 */,
  DENMAD_F(0x0ffc19fd) /* 0.999048222 */, DENMAD_F(0x0fdcf549) /* 0.991444861 */,
  DENMAD_F(0x0f9ee890) /* 0.976296007 */, DENMAD_F(0x0f426cb5) /* 0.953716951 */,
  DENMAD_F(0x0ec835e8) /* 0.923879533 */, DENMAD_F(0x0e313245) /* 0.887010833 */,

  DENMAD_F(0x0d7e8807) /* 0.843391446 */, DENMAD_F(0x0cb19346) /* 0.793353340 */,
  DENMAD_F(0x0bcbe352) /* 0.737277337 */, DENMAD_F(0x0acf37ad) /* 0.675590208 */,
  DENMAD_F(0x09bd7ca0) /* 0.608761429 */, DENMAD_F(0x0898c779) /* 0.537299608 */,
  DENMAD_F(0x07635284) /* 0.461748613 */, DENMAD_F(0x061f78aa) /* 0.382683432 */,
  DENMAD_F(0x04cfb0e2) /* 0.300705800 */, DENMAD_F(0x03768962) /* 0.216439614 */,
  DENMAD_F(0x0216a2a2) /* 0.130526192 */, DENMAD_F(0x00b2aa3e) /* 0.043619387 */,
};
# endif  /* FPM_ARM */

/*
 * windowing coefficients for short blocks
 * derived from section 2.4.3.4.10.3 of ISO/IEC 11172-3
 *
 * window_s[i] = sin((PI / 12) * (i + 1/2))
 */
static den_mad_fixed_t const window_s[12] ICONST_ATTR MEM_ALIGN_ATTR = {
  DENMAD_F(0x0216a2a2) /* 0.130526192 */, DENMAD_F(0x061f78aa) /* 0.382683432 */,
  DENMAD_F(0x09bd7ca0) /* 0.608761429 */, DENMAD_F(0x0cb19346) /* 0.793353340 */,
  DENMAD_F(0x0ec835e8) /* 0.923879533 */, DENMAD_F(0x0fdcf549) /* 0.991444861 */,
  DENMAD_F(0x0fdcf549) /* 0.991444861 */, DENMAD_F(0x0ec835e8) /* 0.923879533 */,
  DENMAD_F(0x0cb19346) /* 0.793353340 */, DENMAD_F(0x09bd7ca0) /* 0.608761429 */,
  DENMAD_F(0x061f78aa) /* 0.382683432 */, DENMAD_F(0x0216a2a2) /* 0.130526192 */,
};

/*
 * coefficients for intensity stereo processing
 * derived from section 2.4.3.4.9.3 of ISO/IEC 11172-3
 *
 * is_ratio[i] = tan(i * (PI / 12))
 * is_table[i] = is_ratio[i] / (1 + is_ratio[i])
 */
static
den_mad_fixed_t const is_table[7] = {
  DENMAD_F(0x00000000) /* 0.000000000 */,
  DENMAD_F(0x0361962f) /* 0.211324865 */,
  DENMAD_F(0x05db3d74) /* 0.366025404 */,
  DENMAD_F(0x08000000) /* 0.500000000 */,
  DENMAD_F(0x0a24c28c) /* 0.633974596 */,
  DENMAD_F(0x0c9e69d1) /* 0.788675135 */,
  DENMAD_F(0x10000000) /* 1.000000000 */
};

/*
 * coefficients for LSF intensity stereo processing
 * derived from section 2.4.3.2 of ISO/IEC 13818-3
 *
 * is_lsf_table[0][i] = (1 / sqrt(sqrt(2)))^(i + 1)
 * is_lsf_table[1][i] = (1 /      sqrt(2)) ^(i + 1)
 */
static
den_mad_fixed_t const is_lsf_table[2][15] = {
  {
    DENMAD_F(0x0d744fcd) /* 0.840896415 */,
    DENMAD_F(0x0b504f33) /* 0.707106781 */,
    DENMAD_F(0x09837f05) /* 0.594603558 */,
    DENMAD_F(0x08000000) /* 0.500000000 */,
    DENMAD_F(0x06ba27e6) /* 0.420448208 */,
    DENMAD_F(0x05a8279a) /* 0.353553391 */,
    DENMAD_F(0x04c1bf83) /* 0.297301779 */,
    DENMAD_F(0x04000000) /* 0.250000000 */,
    DENMAD_F(0x035d13f3) /* 0.210224104 */,
    DENMAD_F(0x02d413cd) /* 0.176776695 */,
    DENMAD_F(0x0260dfc1) /* 0.148650889 */,
    DENMAD_F(0x02000000) /* 0.125000000 */,
    DENMAD_F(0x01ae89fa) /* 0.105112052 */,
    DENMAD_F(0x016a09e6) /* 0.088388348 */,
    DENMAD_F(0x01306fe1) /* 0.074325445 */
  }, {
    DENMAD_F(0x0b504f33) /* 0.707106781 */,
    DENMAD_F(0x08000000) /* 0.500000000 */,
    DENMAD_F(0x05a8279a) /* 0.353553391 */,
    DENMAD_F(0x04000000) /* 0.250000000 */,
    DENMAD_F(0x02d413cd) /* 0.176776695 */,
    DENMAD_F(0x02000000) /* 0.125000000 */,
    DENMAD_F(0x016a09e6) /* 0.088388348 */,
    DENMAD_F(0x01000000) /* 0.062500000 */,
    DENMAD_F(0x00b504f3) /* 0.044194174 */,
    DENMAD_F(0x00800000) /* 0.031250000 */,
    DENMAD_F(0x005a827a) /* 0.022097087 */,
    DENMAD_F(0x00400000) /* 0.015625000 */,
    DENMAD_F(0x002d413d) /* 0.011048543 */,
    DENMAD_F(0x00200000) /* 0.007812500 */,
    DENMAD_F(0x0016a09e) /* 0.005524272 */
  }
};

/*
 * NAME:        III_sideinfo()
 * DESCRIPTION: decode frame side information from a bitstream
 */
static
den_mad_error III_sideinfo(struct den_mad_bitptr *ptr, unsigned int nch,
                            int lsf, struct den_mad_sideinfo *si,
                            unsigned int *data_bitlen,
                            unsigned int *priv_bitlen)
{
  unsigned int ngr, gr, ch, i;
  den_mad_error result = DENMAD_ERROR_NONE;

  *data_bitlen = 0;
  *priv_bitlen = lsf ? ((nch == 1) ? 1 : 2) : ((nch == 1) ? 5 : 3);

  si->main_data_begin = den_mad_bit_read(ptr, lsf ? 8 : 9);
  si->private_bits    = den_mad_bit_read(ptr, *priv_bitlen);

  ngr = 1;
  if (!lsf) {
    ngr = 2;

    for (ch = 0; ch < nch; ++ch)
      si->scfsi[ch] = den_mad_bit_read(ptr, 4);
  }

  for (gr = 0; gr < ngr; ++gr) {
    struct den_mad_granule *granule = &si->gr[gr];

    for (ch = 0; ch < nch; ++ch) {
      struct den_mad_channel *channel = &granule->ch[ch];

      channel->part2_3_length    = den_mad_bit_read(ptr, 12);
      channel->big_values        = den_mad_bit_read(ptr, 9);
      channel->global_gain       = den_mad_bit_read(ptr, 8);
      channel->scalefac_compress = den_mad_bit_read(ptr, lsf ? 9 : 4);

      *data_bitlen += channel->part2_3_length;

      if (channel->big_values > 288 && result == 0)
        result = DENMAD_ERROR_BADBIGVALUES;

      channel->flags = 0;

      /* window_switching_flag */
      if (den_mad_bit_read(ptr, 1)) {
        channel->block_type = den_mad_bit_read(ptr, 2);

        if (channel->block_type == 0 && result == 0)
          result = DENMAD_ERROR_BADBLOCKTYPE;

        if (!lsf && channel->block_type == 2 && si->scfsi[ch] && result == 0)
          result = DENMAD_ERROR_BADSCFSI;

        channel->region0_count = 7;
        channel->region1_count = 36;

        if (den_mad_bit_read(ptr, 1))
          channel->flags |= mixed_block_flag;
        else if (channel->block_type == 2)
          channel->region0_count = 8;

        for (i = 0; i < 2; ++i)
          channel->table_select[i] = den_mad_bit_read(ptr, 5);

# if defined(DEBUG)
        channel->table_select[2] = 4;  /* not used */
# endif

        for (i = 0; i < 3; ++i)
          channel->subblock_gain[i] = den_mad_bit_read(ptr, 3);
      }
      else {
        channel->block_type = 0;

        for (i = 0; i < 3; ++i)
          channel->table_select[i] = den_mad_bit_read(ptr, 5);

        channel->region0_count = den_mad_bit_read(ptr, 4);
        channel->region1_count = den_mad_bit_read(ptr, 3);
      }

      /* [preflag,] scalefac_scale, count1table_select */
      channel->flags |= den_mad_bit_read(ptr, lsf ? 2 : 3);
    }
  }

  return result;
}

/*
 * NAME:        III_scalefactors_lsf()
 * DESCRIPTION: decode channel scalefactors for LSF from a bitstream
 */
static
unsigned int III_scalefactors_lsf(struct den_mad_bitptr *ptr,
                                  struct den_mad_channel *channel,
                                  struct den_mad_channel *gr1ch, int mode_extension)
{
  struct den_mad_bitptr start;
  unsigned int scalefac_compress, index, slen[4], part, n, i;
  unsigned char const *nsfb;

  start = *ptr;

  scalefac_compress = channel->scalefac_compress;
  index = (channel->block_type == 2) ?
    ((channel->flags & mixed_block_flag) ? 2 : 1) : 0;

  if (!((mode_extension & I_STEREO) && gr1ch)) {
    if (scalefac_compress < 400) {
      slen[0] = (scalefac_compress >> 4) / 5;
      slen[1] = (scalefac_compress >> 4) % 5;
      slen[2] = (scalefac_compress % 16) >> 2;
      slen[3] =  scalefac_compress %  4;

      nsfb = nsfb_table[0][index];
    }
    else if (scalefac_compress < 500) {
      scalefac_compress -= 400;

      slen[0] = (scalefac_compress >> 2) / 5;
      slen[1] = (scalefac_compress >> 2) % 5;
      slen[2] =  scalefac_compress %  4;
      slen[3] = 0;

      nsfb = nsfb_table[1][index];
    }
    else {
      scalefac_compress -= 500;

      slen[0] = scalefac_compress / 3;
      slen[1] = scalefac_compress % 3;
      slen[2] = 0;
      slen[3] = 0;

      channel->flags |= preflag;

      nsfb = nsfb_table[2][index];
    }

    n = 0;
    for (part = 0; part < 4; ++part) {
      for (i = 0; i < nsfb[part]; ++i)
        channel->scalefac[n++] = den_mad_bit_read(ptr, slen[part]);
    }

    while (n < 39)
      channel->scalefac[n++] = 0;
  }
  else {  /* (mode_extension & I_STEREO) && gr1ch (i.e. ch == 1) */
    scalefac_compress >>= 1;

    if (scalefac_compress < 180) {
      slen[0] =  scalefac_compress / 36;
      slen[1] = (scalefac_compress % 36) / 6;
      slen[2] = (scalefac_compress % 36) % 6;
      slen[3] = 0;

      nsfb = nsfb_table[3][index];
    }
    else if (scalefac_compress < 244) {
      scalefac_compress -= 180;

      slen[0] = (scalefac_compress % 64) >> 4;
      slen[1] = (scalefac_compress % 16) >> 2;
      slen[2] =  scalefac_compress %  4;
      slen[3] = 0;

      nsfb = nsfb_table[4][index];
    }
    else {
      scalefac_compress -= 244;

      slen[0] = scalefac_compress / 3;
      slen[1] = scalefac_compress % 3;
      slen[2] = 0;
      slen[3] = 0;

      nsfb = nsfb_table[5][index];
    }

    n = 0;
    for (part = 0; part < 4; ++part) {
      unsigned int max, is_pos;

      max = (unsigned int)((1 << slen[part]) - 1);

      for (i = 0; i < nsfb[part]; ++i) {
        is_pos = den_mad_bit_read(ptr, slen[part]);

        channel->scalefac[n] = is_pos;
        gr1ch->scalefac[n++] = (is_pos == max);
      }
    }

    while (n < 39) {
      channel->scalefac[n] = 0;
      gr1ch->scalefac[n++] = 0;  /* apparently not illegal */
    }
  }

  return den_mad_bit_length(&start, ptr);
}

/*
 * NAME:        III_scalefactors()
 * DESCRIPTION: decode channel scalefactors of one granule from a bitstream
 */
static
unsigned int III_scalefactors(struct den_mad_bitptr *ptr, struct den_mad_channel *channel,
                              struct den_mad_channel const *gr0ch, unsigned int scfsi)
{
  struct den_mad_bitptr start;
  unsigned int slen1, slen2, sfbi;

  start = *ptr;

  slen1 = sflen_table[channel->scalefac_compress].slen1;
  slen2 = sflen_table[channel->scalefac_compress].slen2;

  if (channel->block_type == 2) {
    unsigned int nsfb;

    sfbi = 0;

    nsfb = (channel->flags & mixed_block_flag) ? 8 + 3 * 3 : 6 * 3;
    while (nsfb--)
      channel->scalefac[sfbi++] = den_mad_bit_read(ptr, slen1);

    nsfb = 6 * 3;
    while (nsfb--)
      channel->scalefac[sfbi++] = den_mad_bit_read(ptr, slen2);

    nsfb = 1 * 3;
    while (nsfb--)
      channel->scalefac[sfbi++] = 0;
  }
  else {  /* channel->block_type != 2 */
    if (scfsi & 0x8) {
      for (sfbi = 0; sfbi < 6; ++sfbi)
        channel->scalefac[sfbi] = gr0ch->scalefac[sfbi];
    }
    else {
      for (sfbi = 0; sfbi < 6; ++sfbi)
        channel->scalefac[sfbi] = den_mad_bit_read(ptr, slen1);
    }

    if (scfsi & 0x4) {
      for (sfbi = 6; sfbi < 11; ++sfbi)
        channel->scalefac[sfbi] = gr0ch->scalefac[sfbi];
    }
    else {
      for (sfbi = 6; sfbi < 11; ++sfbi)
        channel->scalefac[sfbi] = den_mad_bit_read(ptr, slen1);
    }

    if (scfsi & 0x2) {
      for (sfbi = 11; sfbi < 16; ++sfbi)
        channel->scalefac[sfbi] = gr0ch->scalefac[sfbi];
    }
    else {
      for (sfbi = 11; sfbi < 16; ++sfbi)
        channel->scalefac[sfbi] = den_mad_bit_read(ptr, slen2);
    }

    if (scfsi & 0x1) {
      for (sfbi = 16; sfbi < 21; ++sfbi)
        channel->scalefac[sfbi] = gr0ch->scalefac[sfbi];
    }
    else {
      for (sfbi = 16; sfbi < 21; ++sfbi)
        channel->scalefac[sfbi] = den_mad_bit_read(ptr, slen2);
    }

    channel->scalefac[21] = 0;
  }

  return den_mad_bit_length(&start, ptr);
}

/*
 * The Layer III formula for requantization and scaling is defined by
 * section 2.4.3.4.7.1 of ISO/IEC 11172-3, as follows:
 *
 *   long blocks:
 *   xr[i] = sign(is[i]) * abs(is[i])^(4/3) *
 *           2^((1/4) * (global_gain - 210)) *
 *           2^-(scalefac_multiplier *
 *               (scalefac_l[sfb] + preflag * pretab[sfb]))
 *
 *   short blocks:
 *   xr[i] = sign(is[i]) * abs(is[i])^(4/3) *
 *           2^((1/4) * (global_gain - 210 - 8 * subblock_gain[w])) *
 *           2^-(scalefac_multiplier * scalefac_s[sfb][w])
 *
 *   where:
 *   scalefac_multiplier = (scalefac_scale + 1) / 2
 *
 * The routines III_exponents() and III_requantize() facilitate this
 * calculation.
 */

/*
 * NAME:        III_exponents()
 * DESCRIPTION: calculate scalefactor exponents
 */
static
void III_exponents(struct den_mad_channel const *channel,
                   unsigned char const *sfbwidth, signed int exponents[39])
{
  signed int gain;
  unsigned int scalefac_multiplier, sfbi;

  gain = (signed int) channel->global_gain - 210;
  scalefac_multiplier = (channel->flags & scalefac_scale) ? 2 : 1;

  if (channel->block_type == 2) {
    unsigned int l;
    signed int gain0, gain1, gain2;

    sfbi = l = 0;

    if (channel->flags & mixed_block_flag) {
      unsigned int premask;

      premask = (channel->flags & preflag) ? ~0u : 0u;

      /* long block subbands 0-1 */

      while (l < 36) {
        exponents[sfbi] = gain -
          (signed int) ((channel->scalefac[sfbi] + (pretab[sfbi] & premask)) <<
                        scalefac_multiplier);

        l += sfbwidth[sfbi++];
      }
    }

    /* this is probably wrong for 8000 Hz short/mixed blocks */

    gain0 = gain - 8 * (signed int) channel->subblock_gain[0];
    gain1 = gain - 8 * (signed int) channel->subblock_gain[1];
    gain2 = gain - 8 * (signed int) channel->subblock_gain[2];

    while (l < 576) {
      exponents[sfbi + 0] = gain0 -
        (signed int) (channel->scalefac[sfbi + 0] << scalefac_multiplier);
      exponents[sfbi + 1] = gain1 -
        (signed int) (channel->scalefac[sfbi + 1] << scalefac_multiplier);
      exponents[sfbi + 2] = gain2 -
        (signed int) (channel->scalefac[sfbi + 2] << scalefac_multiplier);
      unsigned int w = sfbwidth[sfbi];
      l    += 3 * w;
      sfbi += 3;
    }
  }
  else {  /* channel->block_type != 2 */
    if (channel->flags & preflag) {
      for (sfbi = 0; sfbi < 22; ++sfbi) {
        exponents[sfbi] = gain -
          (signed int) ((channel->scalefac[sfbi] + pretab[sfbi]) <<
                        scalefac_multiplier);
      }
    }
    else {
      for (sfbi = 0; sfbi < 22; ++sfbi) {
        exponents[sfbi] = gain -
          (signed int) (channel->scalefac[sfbi] << scalefac_multiplier);
      }
    }
  }
}

/*
 * NAME:        III_requantize()
 * DESCRIPTION: requantize one (positive) value
 */
static
den_mad_fixed_t III_requantize(unsigned int value, signed int exp)
{
  den_mad_fixed_t requantized;
  signed int frac;
  uint32_t power;

  frac = exp % 4;  /* assumes sign(frac) == sign(exp) */
  exp /= 4;

  /* format rq_table: bit31-27=exponent bit26-0=mantissa */
  power = rq_table[value];
  requantized = power & 0x07ffffff;
  exp += (signed int)(power >> 27);

  if (exp < 0) {
    if (-exp >= (signed int) (sizeof(den_mad_fixed_t) * CHAR_BIT)) {
      /* underflow */
      requantized = 0;
    }
    else {
      requantized += 1L << (-exp - 1);
      requantized >>= -exp;
    }
  }
  else {
    if (exp >= 5) {
      /* overflow */
# if defined(DEBUG)
      fprintf(stderr, "requantize overflow (%f * 2^%d)\n",
              den_mad_f_todouble(requantized), exp);
# endif
      requantized = DENMAD_F_MAX;
    }
    else
      requantized <<= exp;
  }

  return frac ? den_mad_f_mul(requantized, root_table[3 + frac]) : requantized;
}

/* we must take care that sz >= bits and sz < sizeof(long) lest bits == 0 */
# if defined(CPU_ARM_CLASSIC)
# define MASK(cache, sz, bits) \
    ({ unsigned long res; \
       asm ("mov  %0, #1\n\t" \
            "rsb  %0, %0, %0, lsl %3\n\t" \
            "and  %0, %0, %1, lsr %2" \
           : "=&r" (res) : "r" (cache), "r" ((sz) - (bits)), "r" (bits)); \
       res; \
    })
#else
# define MASK(cache, sz, bits)  \
    (((cache) >> ((unsigned int)(sz) - (unsigned int)(bits))) & \
     ((1u << (unsigned int)(bits)) - 1u))
#endif
# define MASK1BIT(cache, sz)  \
    ((cache) & (1u << ((unsigned int)(sz) - 1u)))

/*
 * NAME:        III_huffdecode()
 * DESCRIPTION: decode Huffman code words of one channel of one granule
 */
static
den_mad_error III_huffdecode(struct den_mad_bitptr *ptr, den_mad_fixed_t xrarr[576],
                              struct den_mad_channel *channel,
                              unsigned char const *sfbwidth,
                              unsigned int part2_length)
{
  unsigned int bits;
  signed int exponents[39], exp;
  signed int const *expptr;
  struct den_mad_bitptr peek;
  signed int bits_left, cachesz;
  register den_mad_fixed_t *xr;
  den_mad_fixed_t const *sfbound;
  register unsigned long bitcache;

  bits_left = (signed) channel->part2_3_length - (signed) part2_length;
  if (bits_left < 0)
    return DENMAD_ERROR_BADPART3LEN;

  III_exponents(channel, sfbwidth, exponents);

  peek    = *ptr;
  cachesz = 0;
  sfbound = xr = xrarr;
  den_mad_bit_skip(ptr, (unsigned int)bits_left);

  /* big_values */
  {
    int                    region;
    struct den_mad_hufftable const *entry;
    union den_mad_huffpair const   *table;
    unsigned int           linbits, startbits, rcount;
    den_mad_fixed_t            reqcache[16];
    den_mad_fixed_t const      *xr_end, *xr_big_val;

    rcount     = 1;
    expptr     = &exponents[0];
    region     = -1;
    exp        = 0x3210; /* start value */
    bitcache   = 0;
    linbits    = startbits = 0; 
    table      = NULL;
    xr_big_val = xr + 2 * channel->big_values;

    while(xr < xr_big_val)
    {
      sfbound += *sfbwidth++;
      xr_end = sfbound > xr_big_val ? xr_big_val : sfbound;

      /* change table if region boundary */
      if(--rcount == 0)
      {
        if(exp == 0x3210)
            rcount = channel->region0_count + 1;
        else
          if(region == 0)
            rcount = channel->region1_count + 1;
          else
            rcount = 0;  /* all remaining */

        entry     = &den_mad_huff_pair_table[channel->table_select[++region]];
        table     = entry->table;
        linbits   = entry->linbits;
        startbits = entry->startbits;

        if(table == 0)
          return DENMAD_ERROR_BADHUFFTABLE;
      }

      if(exp != *expptr)
      {
        exp = *expptr;
        /* clear cache */
        memset(reqcache, 0, sizeof(reqcache));
      }

      ++expptr;

      if(linbits)
      {
        for( ; xr<xr_end; xr+=2)
        {
          union den_mad_huffpair const *pair;
          register den_mad_fixed_t requantized;
          unsigned int clumpsz, value;

          /* maxhuffcode(hufftab16,hufftab24)=17bit + sign(x,y)=2bit */
          if(cachesz < 19)
          {
            if(cachesz < 0)
              return DENMAD_ERROR_BADHUFFDATA;  /* cache underrun */

            bits     = (unsigned int)(MAXLSHIFT - cachesz);
            bitcache = (bitcache << bits) | den_mad_bit_read(&peek, bits);
            cachesz += (signed int)bits;
          }

          /* hcod (0..19) */
          clumpsz = startbits;
          pair    = &table[MASK(bitcache, cachesz, clumpsz)];

          while(!pair->final)
          {
            cachesz -= (signed int)clumpsz;
            clumpsz = pair->ptr.bits;
            pair    = &table[pair->ptr.offset + MASK(bitcache, cachesz, clumpsz)];
          }

          cachesz -= pair->value.hlen;

          /* x (0..14) */
          value = pair->value.x;
          if(value == 0)
            xr[0] = 0;
          else
          {
            if(value == 15)
            {
              /* maxlinbits=13bit + sign(x,y)=2bit */
              if(cachesz < 15)
              {
                if(cachesz < 0)
                  return DENMAD_ERROR_BADHUFFDATA;  /* cache underrun */

                bits     = (unsigned int)(MAXLSHIFT - cachesz);
                bitcache = (bitcache << bits) | den_mad_bit_read(&peek, bits);
                cachesz += (signed int)bits;
              }

              requantized = III_requantize(15+MASK(bitcache, cachesz, linbits), exp);
              cachesz    -= (signed int)linbits;
            }
            else
            {
              if(reqcache[value])
                requantized = reqcache[value];
              else
                requantized = reqcache[value] = III_requantize(value, exp);
            }

            xr[0] = MASK1BIT(bitcache, cachesz--) ? -requantized : requantized;
          }

          /* y (0..14) */
          value = pair->value.y;
          if(value == 0)
            xr[1] = 0;
          else
          {
            if(value == 15)
            {
              /* maxlinbits=13bit + sign(y)=1bit */
              if(cachesz < 14)
              {
                if(cachesz < 0)
                  return DENMAD_ERROR_BADHUFFDATA;  /* cache underrun */

                bits     = (unsigned int)(MAXLSHIFT - cachesz);
                bitcache = (bitcache << bits) | den_mad_bit_read(&peek, bits);
                cachesz += (signed int)bits;
              }

              requantized = III_requantize(15+MASK(bitcache, cachesz, linbits), exp);
              cachesz -= (signed int)linbits;
            }
            else
            {
              if(reqcache[value])
                requantized = reqcache[value];
              else
                requantized = reqcache[value] = III_requantize(value, exp);
            }
            xr[1] = MASK1BIT(bitcache, cachesz--) ? -requantized : requantized;
          }
        }
      }
      else
      {
        for( ; xr<xr_end; xr+=2)
        {
          union den_mad_huffpair const *pair;
          register den_mad_fixed_t requantized;
          unsigned int clumpsz, value;

          /* maxlookup=4bit + sign(x,y)=2bit */
          if(cachesz < 6)
          {
            if(cachesz < 0)
              return DENMAD_ERROR_BADHUFFDATA;  /* cache underrun */

            bits     = (unsigned int)(MAXLSHIFT - cachesz);
            bitcache = (bitcache << bits) | den_mad_bit_read(&peek, bits);
            cachesz += (signed int)bits;
          }

          /* hcod (0..19) */
          clumpsz = startbits;
          pair    = &table[MASK(bitcache, cachesz, clumpsz)];

          while(!pair->final)
          {
            cachesz -= (signed int)clumpsz;

            /* maxlookup=4bit + sign(x,y)=2bit */
            if(cachesz < 6)
            {
              if(cachesz < 0)
                return DENMAD_ERROR_BADHUFFDATA;  /* cache underrun */

              bits     = (unsigned int)(MAXLSHIFT - cachesz);
              bitcache = (bitcache << bits) | den_mad_bit_read(&peek, bits);
              cachesz += (signed int)bits;
            }

            clumpsz = pair->ptr.bits;
            pair    = &table[pair->ptr.offset + MASK(bitcache, cachesz, clumpsz)];
          }

          cachesz -= pair->value.hlen;

          /* x (0..1) */
          value = pair->value.x;
          if(value == 0)
            xr[0] = 0;
          else
          {
            if(reqcache[value])
              requantized = reqcache[value];
            else
              requantized = reqcache[value] = III_requantize(value, exp);

            xr[0] = MASK1BIT(bitcache, cachesz--) ? -requantized : requantized;
          }

          /* y (0..1) */
          value = pair->value.y;
          if(value == 0)
            xr[1] = 0;
          else
          {
            if(reqcache[value])
              requantized = reqcache[value];
            else
              requantized = reqcache[value] = III_requantize(value, exp);

            xr[1] = MASK1BIT(bitcache, cachesz--) ? -requantized : requantized;
          }
        }
      }
    }
  }

  bits_left = (signed int)(ptr->readbit - peek.readbit);

  if(bits_left + cachesz < 0)
    return DENMAD_ERROR_BADHUFFDATA;  /* big_values overrun */

  /* count1 */
  {
    union den_mad_huffquad const *table;
    register den_mad_fixed_t requantized;

    table = den_mad_huff_quad_table[channel->flags & count1table_select];

    requantized = III_requantize(1, exp);

    while(xr <= &xrarr[572] && bits_left + cachesz > 0)
    {
      union den_mad_huffquad const *quad;

      /* hcod (1..6) */
      if(cachesz < 10)
      {
        if(cachesz < 0)
          return DENMAD_ERROR_BADHUFFDATA;  /* cache underrun */

        bits       = (unsigned int)(MAXLSHIFT - cachesz);
        bitcache   = (bitcache << bits) | den_mad_bit_read(&peek, bits);
        cachesz   += (signed int)bits;
        bits_left -= (signed int)bits;
      }

      quad = &table[MASK(bitcache, cachesz, 4)];

      /* quad tables guaranteed to have at most one extra lookup */
      if (!quad->final) {
        cachesz -= 4;

        quad = &table[quad->ptr.offset +
                      MASK(bitcache, cachesz, quad->ptr.bits)];
      }

      cachesz -= quad->value.hlen;

      if (xr == sfbound) {
        sfbound += *sfbwidth++;

        if (exp != *expptr) {
          exp = *expptr;
          requantized = III_requantize(1, exp);
        }

        ++expptr;
      }

      /* v (0..1) */
      xr[0] = quad->value.v ?
        (MASK1BIT(bitcache, cachesz--) ? -requantized : requantized) : 0;

      /* w (0..1) */
      xr[1] = quad->value.w ?
        (MASK1BIT(bitcache, cachesz--) ? -requantized : requantized) : 0;

      xr += 2;

      if (xr == sfbound) {
        sfbound += *sfbwidth++;

        if (exp != *expptr) {
          exp = *expptr;
          requantized = III_requantize(1, exp);
        }

        ++expptr;
      }

      /* x (0..1) */
      xr[0] = quad->value.x ?
        (MASK1BIT(bitcache, cachesz--) ? -requantized : requantized) : 0;

      /* y (0..1) */
      xr[1] = quad->value.y ?
        (MASK1BIT(bitcache, cachesz--) ? -requantized : requantized) : 0;

      xr += 2;
    }

    if(bits_left + cachesz < 0)
    {
      /* technically the bitstream is misformatted, but apparently
         some encoders are just a bit sloppy with stuffing bits */
      xr -= 4;
    }
  }

  /* rzero */
  memset(xr, 0, (size_t)((char*)&xrarr[576] - (char*)xr));

  return DENMAD_ERROR_NONE;
}

# undef MASK
# undef MASK1BIT

/*
 * NAME:        III_reorder()
 * DESCRIPTION: reorder frequency lines of a short block into subband order
 */
static
void III_reorder(den_mad_fixed_t xr[576], struct den_mad_channel const *channel,
                 unsigned char const sfbwidth[39])
{
  den_mad_fixed_t tmp[32][3][6];
  unsigned int sb, l, f, w, sbw[3], sw[3];

  /* this is probably wrong for 8000 Hz mixed blocks */

  sb = 0;
  if (channel->flags & mixed_block_flag) {
    sb = 2;

    l = 0;
    while (l < 36)
      l += *sfbwidth++;
  }

  for (w = 0; w < 3; ++w) {
    sbw[w] = sb;
    sw[w]  = 0;
  }

  f = *sfbwidth++;
  w = 0;

  for (l = 18 * sb; l < 576; ++l) {
    if (f-- == 0) {
      f = (unsigned int)(*sfbwidth++ - 1);
      w = (w + 1) % 3;
    }

    unsigned int sbww = sbw[w];
    tmp[sbww][w][sw[w]++] = xr[l];

    if (sw[w] == 6) {
      sw[w] = 0;
      ++sbw[w];
    }
  }

  memcpy(&xr[18 * sb], &tmp[sb], (576 - 18 * sb) * sizeof(den_mad_fixed_t));
}

/*
 * NAME:        III_stereo()
 * DESCRIPTION: perform joint stereo processing on a granule
 */
static
den_mad_error III_stereo(den_mad_fixed_t xr[2][576],
                          struct den_mad_granule const *granule,
                          struct den_mad_header *header,
                          unsigned char const *sfbwidth)
{
  unsigned int modes[39];
  unsigned int sfbi, l, n, i;

  if (granule->ch[0].block_type !=
      granule->ch[1].block_type ||
      (granule->ch[0].flags & mixed_block_flag) !=
      (granule->ch[1].flags & mixed_block_flag))
    return DENMAD_ERROR_BADSTEREO;

  for (i = 0; i < 39; ++i)
    modes[i] = header->mode_extension;

  /* intensity stereo */

  if (header->mode_extension & I_STEREO) {
    struct den_mad_channel const *right_ch = &granule->ch[1];
    den_mad_fixed_t const *right_xr = xr[1];
    unsigned int is_pos;

    header->flags |= DENMAD_FLAG_I_STEREO;

    /* first determine which scalefactor bands are to be processed */

    if (right_ch->block_type == 2) {
      unsigned int lower, start, max, bound[3], w;

      lower = start = max = bound[0] = bound[1] = bound[2] = 0;

      sfbi = l = 0;

      if (right_ch->flags & mixed_block_flag) {
        while (l < 36) {
          n = sfbwidth[sfbi++];

          for (i = 0; i < n; ++i) {
            if (right_xr[i]) {
              lower = sfbi;
              break;
            }
          }

          right_xr += n;
          l += n;
        }

        start = sfbi;
      }

      w = 0;
      while (l < 576) {
        n = sfbwidth[sfbi++];

        for (i = 0; i < n; ++i) {
          if (right_xr[i]) {
            max = bound[w] = sfbi;
            break;
          }
        }

        right_xr += n;
        l += n;
        w = (w + 1) % 3;
      }

      if (max)
        lower = start;

      /* long blocks */

      for (i = 0; i < lower; ++i)
        modes[i] = header->mode_extension & ~(unsigned int)I_STEREO;

      /* short blocks */

      w = 0;
      for (i = start; i < max; ++i) {
        if (i < bound[w])
          modes[i] = header->mode_extension & ~(unsigned int)I_STEREO;

        w = (w + 1) % 3;
      }
    }
    else {  /* right_ch->block_type != 2 */
      unsigned int bound;

      bound = 0;
      for (sfbi = l = 0; l < 576; l += n) {
        n = sfbwidth[sfbi++];

        for (i = 0; i < n; ++i) {
          if (right_xr[i]) {
            bound = sfbi;
            break;
          }
        }

        right_xr += n;
      }

      for (i = 0; i < bound; ++i)
        modes[i] = header->mode_extension & ~(unsigned int)I_STEREO;
    }

    /* now do the actual processing */

    if (header->flags & DENMAD_FLAG_LSF_EXT) {
      unsigned int const *illegal_pos = granule[1].ch[1].scalefac;
      den_mad_fixed_t const *lsf_scale;

      /* intensity_scale */
      lsf_scale = is_lsf_table[right_ch->scalefac_compress & 0x1];

      for (sfbi = l = 0; l < 576; ++sfbi, l += n) {
        n = sfbwidth[sfbi];

        if (!(modes[sfbi] & I_STEREO))
          continue;

        if (illegal_pos[sfbi]) {
          modes[sfbi] &= ~(unsigned int)I_STEREO;
          continue;
        }

        is_pos = right_ch->scalefac[sfbi];

        for (i = 0; i < n; ++i) {
          register den_mad_fixed_t left;

          left = xr[0][l + i];

          if (is_pos == 0)
            xr[1][l + i] = left;
          else {
            register den_mad_fixed_t opposite;

            opposite = den_mad_f_mul(left, lsf_scale[(is_pos - 1) / 2]);

            if (is_pos & 1) {
              xr[0][l + i] = opposite;
              xr[1][l + i] = left;
            }
            else
              xr[1][l + i] = opposite;
          }
        }
      }
    }
    else {  /* !(header->flags & DENMAD_FLAG_LSF_EXT) */
      for (sfbi = l = 0; l < 576; ++sfbi, l += n) {
        n = sfbwidth[sfbi];

        if (!(modes[sfbi] & I_STEREO))
          continue;

        is_pos = right_ch->scalefac[sfbi];

        if (is_pos >= 7) {  /* illegal intensity position */
          modes[sfbi] &= ~(unsigned int)I_STEREO;
          continue;
        }

        for (i = 0; i < n; ++i) {
          register den_mad_fixed_t left;

          left = xr[0][l + i];

          xr[0][l + i] = den_mad_f_mul(left, is_table[    is_pos]);
          xr[1][l + i] = den_mad_f_mul(left, is_table[6 - is_pos]);
        }
      }
    }
  }

  /* middle/side stereo */

  if (header->mode_extension & MS_STEREO) {
    register den_mad_fixed_t invsqrt2;

    header->flags |= DENMAD_FLAG_MS_STEREO;

    invsqrt2 = root_table[3 + -2];

    for (sfbi = l = 0; l < 576; ++sfbi, l += n) {
      n = sfbwidth[sfbi];

      if (modes[sfbi] != MS_STEREO)
        continue;

      for (i = 0; i < n; ++i) {
        register den_mad_fixed_t m, s;

        m = xr[0][l + i];
        s = xr[1][l + i];

        xr[0][l + i] = den_mad_f_mul(m + s, invsqrt2);  /* l = (m + s) / sqrt(2) */
        xr[1][l + i] = den_mad_f_mul(m - s, invsqrt2);  /* r = (m - s) / sqrt(2) */
      }
    }
  }

  return DENMAD_ERROR_NONE;
}

#if defined(CPU_ARM_CLASSIC)
void III_aliasreduce(den_mad_fixed_t xr[576], int lines);
#else
/*
 * NAME:        III_aliasreduce()
 * DESCRIPTION: perform frequency line alias reduction
 */
static
void III_aliasreduce(den_mad_fixed_t xr[576], int lines)
{
  den_mad_fixed_t const *bound;
  int i;

  bound = &xr[lines];
  for (xr += 18; xr < bound; xr += 18) {
    for (i = 0; i < 8; ++i) {
      register den_mad_fixed_t a, b;
      register den_mad_fixed64hi_t hi;
      register den_mad_fixed64lo_t lo;

      a = xr[-1 - i];
      b = xr[     i];

# if defined(CPU_COLDFIRE)
      (void)hi, (void)lo;
      asm volatile ("mac.l %[a], %[csi], %%acc0\n\t"
                    "msac.l %[b], %[cai], %%acc0\n\t"
                    "mac.l %[b], %[csi], %%acc1\n\t"
                    "mac.l %[a], %[cai], %%acc1\n\t"
                    "movclr.l %%acc0, %[a]\n\t"
                    "asl.l #3, %[a]\n\t"
                    "movclr.l %%acc1, %[b]\n\t"
                    "asl.l #3, %[b]\n\t"
                    : [a] "+d" (a), [b] "+d" (b)
                    : [csi] "r" (cs[i]), [cai] "r" (ca[i]));
      xr[-1 - i] = a;
      xr[     i] = b;
# else
        DENMAD_F_ML0(hi, lo,  a, cs[i]);
        DENMAD_F_MLA(hi, lo, -b, ca[i]);

        xr[-1 - i] = DENMAD_F_MLZ(hi, lo);

        DENMAD_F_ML0(hi, lo,  b, cs[i]);
        DENMAD_F_MLA(hi, lo,  a, ca[i]);

        xr[     i] = DENMAD_F_MLZ(hi, lo);
# endif
    }
  }
}
#endif

# if defined(FPM_ARM)
void III_imdct_l(den_mad_fixed_t const [18], den_mad_fixed_t [36], unsigned int);
# else
/*
 * NAME:        imdct36
 * DESCRIPTION: perform X[18]->x[36] IMDCT
 */
#  if defined(CPU_COLDFIRE)
/* emac optimized imdct36, it is very ugly and i hope to replace it soon.
 * for now it is actually somewhat faster than the stock implementation. 
 */
static inline
void imdct36(den_mad_fixed_t const X[18], den_mad_fixed_t x[36])
{
  den_mad_fixed_t t[16];
  /* assumes FRACBITS = 28 */
  asm volatile (
  /* DENMAD_F_ML0(hi, lo, X[4],  DENMAD_F(0x0ec835e8)); */
  /* DENMAD_F_MLA(hi, lo, X[13], DENMAD_F(0x061f78aa)); */
  /* t6 = DENMAD_F_MLZ(hi, lo);                      */
    "move.l (4*4, %[X]), %%d0\n"
    "move.l #0x0ec835e8, %%d1\n"
    "move.l #0x061f78aa, %%d2\n"
    "mac.l %%d1, %%d0, (13*4, %[X]), %%d0, %%acc0\n"
    "mac.l %%d2, %%d0, ( 1*4, %[X]), %%d0, %%acc0\n"
    "move.l %%acc0, %%d7\n"
    "asl.l #3, %%d7\n"
    "move.l %%d7, (6*4, %[t])\n"

  /* DENMAD_F_ML0(hi, lo, (t14 = X[1] - X[10]), -DENMAD_F(0x0ec835e8)); */
  /* DENMAD_F_MLA(hi, lo, (t15 = X[7] + X[16]),  DENMAD_F(0x061f78aa)); */
  /* t4 = DENMAD_F_MLZ(hi, lo);                                      */
  /* DENMAD_F_MLA(hi, lo, t14, -DENMAD_F(0x061f78aa));                  */
  /* DENMAD_F_MLA(hi, lo, t15, -DENMAD_F(0x0ec835e8));                  */ 
  /* t0 = DENMAD_F_MLZ(hi, lo);                                      */
    "sub.l (10*4, %[X]), %%d0\n" /* t14 */
    "msac.l %%d0, %%d1,                    %%acc1\n"
    "msac.l %%d0, %%d2, (7*4, %[X]), %%d5, %%acc0\n"
    "add.l (16*4, %[X]), %%d5\n" /* t15 */
    "mac.l  %%d5, %%d2,                    %%acc1\n"
    "msac.l %%d5, %%d1, (     %[X]), %%d5, %%acc0\n"
    "movclr.l %%acc1, %%d6\n"
    "asl.l #3, %%d6\n" /* t4 */
    "move.l %%d6, (4*4, %[t])\n"
    "move.l %%acc0, %%d0\n"
    "asl.l #3, %%d0\n" /* t0 */
    "move.l %%d0, (0*4, %[t])\n"
    
  /* DENMAD_F_MLA(hi, lo, (t8 =X[0]-X[11]-X[12]),  DENMAD_F(0x0216a2a2)); */
  /* DENMAD_F_MLA(hi, lo, (t9 =X[2]-X[ 9]-X[14]),  DENMAD_F(0x09bd7ca0)); */
  /* DENMAD_F_MLA(hi, lo, (t10=X[3]-X[ 8]-X[15]), -DENMAD_F(0x0cb19346)); */
  /* DENMAD_F_MLA(hi, lo, (t11=X[5]-X[ 6]-X[17]), -DENMAD_F(0x0fdcf549)); */
  /* x[10] = -(x[7] = DENMAD_F_MLZ(hi, lo)); */

  /* DENMAD_F_ML0(hi, lo, t8,  -DENMAD_F(0x0cb19346)); */
  /* DENMAD_F_MLA(hi, lo, t9,   DENMAD_F(0x0fdcf549)); */
  /* DENMAD_F_MLA(hi, lo, t10,  DENMAD_F(0x0216a2a2)); */
  /* DENMAD_F_MLA(hi, lo, t11, -DENMAD_F(0x09bd7ca0)); */
  /* x[19] = x[34] = DENMAD_F_MLZ(hi, lo) - t0; */

  /* DENMAD_F_ML0(hi, lo, t8,   DENMAD_F(0x09bd7ca0)); */
  /* DENMAD_F_MLA(hi, lo, t9,  -DENMAD_F(0x0216a2a2)); */
  /* DENMAD_F_MLA(hi, lo, t10,  DENMAD_F(0x0fdcf549)); */
  /* DENMAD_F_MLA(hi, lo, t11, -DENMAD_F(0x0cb19346)); */
  /* x[ 1] = DENMAD_F_MLZ(hi, lo); */

  /* DENMAD_F_ML0(hi, lo, t8,  -DENMAD_F(0x0fdcf549)); */
  /* DENMAD_F_MLA(hi, lo, t9,  -DENMAD_F(0x0cb19346)); */
  /* DENMAD_F_MLA(hi, lo, t10, -DENMAD_F(0x09bd7ca0)); */
  /* DENMAD_F_MLA(hi, lo, t11, -DENMAD_F(0x0216a2a2)); */
  /* x[25] = DENMAD_F_MLZ(hi, lo); */

  /* t12 = t8 - t10; */
  /* t13 = t9 + t11; */
    "move.l #0x0216a2a2, %%d1\n"
    "move.l #0x0cb19346, %%d2\n"
    "move.l #0x09bd7ca0, %%d3\n"
    "move.l #0x0fdcf549, %%d4\n"
    "sub.l (11*4, %[X]), %%d5\n"
    "sub.l (12*4, %[X]), %%d5\n"
    "mac.l  %%d1, %%d5,                    %%acc0\n"
    "msac.l %%d2, %%d5,                    %%acc1\n"
    "mac.l  %%d3, %%d5,                    %%acc2\n"
    "msac.l %%d4, %%d5, (2*4, %[X]), %%d6, %%acc3\n"
    "sub.l ( 9*4, %[X]), %%d6\n"
    "sub.l (14*4, %[X]), %%d6\n"
    "mac.l  %%d3, %%d6,                    %%acc0\n"
    "mac.l  %%d4, %%d6,                    %%acc1\n"
    "msac.l %%d1, %%d6,                    %%acc2\n"
    "msac.l %%d2, %%d6, (3*4, %[X]), %%d7, %%acc3\n"
    "sub.l ( 8*4, %[X]), %%d7\n"
    "sub.l (15*4, %[X]), %%d7\n"
    "sub.l %%d7, %%d5\n" /* d5: t12 */
    "move.l %%d5, (12*4, %[t])\n"
    "msac.l %%d2, %%d7,                    %%acc0\n"
    "mac.l  %%d1, %%d7,                    %%acc1\n"
    "mac.l  %%d4, %%d7,                    %%acc2\n"
    "msac.l %%d3, %%d7, (5*4, %[X]), %%d7, %%acc3\n"
    "sub.l ( 6*4, %[X]), %%d7\n"
    "sub.l (17*4, %[X]), %%d7\n"
    "add.l %%d7, %%d6\n" /* d6: t13 */
    "move.l %%d6, (13*4, %[t])\n"
    "msac.l %%d4, %%d7,                    %%acc0\n"
    "msac.l %%d3, %%d7,                    %%acc1\n"
    "msac.l %%d2, %%d7,                    %%acc2\n"
    "msac.l %%d1, %%d7, (1*4, %[X]), %%d5, %%acc3\n"
    
    "movclr.l %%acc0, %%d7\n"
    "asl.l #3, %%d7\n"
    "move.l %%d7, (7*4, %[x])\n"
    "neg.l %%d7\n"
    "move.l %%d7, (10*4, %[x])\n"

    "movclr.l %%acc1, %%d7\n"
    "asl.l #3, %%d7\n"
    "sub.l %%d0, %%d7\n"
    "move.l %%d7, (19*4, %[x])\n"
    "move.l %%d7, (34*4, %[x])\n"
    
    "movclr.l %%acc2, %%d7\n"
    "asl.l #3, %%d7\n"
    "move.l %%d7, ( 1*4, %[x])\n"
    
    "movclr.l %%acc3, %%d7\n"
    "asl.l #3, %%d7\n"
    "move.l %%d7, (25*4, %[x])\n"
    
  /* DENMAD_F_ML0(hi, lo, X[1],  -DENMAD_F(0x09bd7ca0)); */
  /* DENMAD_F_MLA(hi, lo, X[7],   DENMAD_F(0x0216a2a2)); */
  /* DENMAD_F_MLA(hi, lo, X[10], -DENMAD_F(0x0fdcf549)); */
  /* DENMAD_F_MLA(hi, lo, X[16],  DENMAD_F(0x0cb19346)); */
  /* t1 = DENMAD_F_MLZ(hi, lo) + t6; */
  
  /* DENMAD_F_ML0(hi, lo, X[1],  -DENMAD_F(0x0216a2a2)); */
  /* DENMAD_F_MLA(hi, lo, X[7],  -DENMAD_F(0x09bd7ca0)); */
  /* DENMAD_F_MLA(hi, lo, X[10],  DENMAD_F(0x0cb19346)); */
  /* DENMAD_F_MLA(hi, lo, X[16],  DENMAD_F(0x0fdcf549)); */
  /* t3 = DENMAD_F_MLZ(hi, lo); */

  /* DENMAD_F_ML0(hi, lo, X[1],  -DENMAD_F(0x0fdcf549)); */
  /* DENMAD_F_MLA(hi, lo, X[7],  -DENMAD_F(0x0cb19346)); */
  /* DENMAD_F_MLA(hi, lo, X[10], -DENMAD_F(0x09bd7ca0)); */
  /* DENMAD_F_MLA(hi, lo, X[16], -DENMAD_F(0x0216a2a2)); */
  /* t5 = DENMAD_F_MLZ(hi, lo) - t6; */
    "msac.l %%d3, %%d5,                     %%acc0\n"
    "msac.l %%d1, %%d5,                     %%acc1\n"
    "msac.l %%d4, %%d5, ( 7*4, %[X]), %%d5, %%acc2\n"
    "mac.l  %%d1, %%d5,                     %%acc0\n"
    "msac.l %%d3, %%d5,                     %%acc1\n"
    "msac.l %%d2, %%d5, (10*4, %[X]), %%d5, %%acc2\n"
    "msac.l %%d4, %%d5,                     %%acc0\n"
    "mac.l  %%d2, %%d5,                     %%acc1\n"
    "msac.l %%d3, %%d5, (16*4, %[X]), %%d5, %%acc2\n"
    "mac.l  %%d2, %%d5,                     %%acc0\n"
    "mac.l  %%d4, %%d5,                     %%acc1\n"
    "msac.l %%d1, %%d5, ( 0*4, %[X]), %%d0, %%acc2\n"

    "movclr.l %%acc0, %%d7\n"
    "asl.l #3, %%d7\n"
    "add.l (6*4, %[t]), %%d7\n" /* t1 */
    
    "movclr.l %%acc1, %%d5\n"
    "asl.l #3, %%d5\n"          /* t3 */
    
    "movclr.l %%acc2, %%d6\n"
    "asl.l #3, %%d6\n"
    "sub.l (6*4, %[t]), %%d6\n" /* t5 */
    "move.l %%d6, (5*4, %[t])\n"

  /* DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0f9ee890)); */
  /* x[11] = -(x[6] = DENMAD_F_MLZ(hi, lo) + t1); */
  /* DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x04cfb0e2)); */
  /* x[23] = x[30] = DENMAD_F_MLZ(hi, lo) + t1; */
  /* DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0acf37ad)); */
  /* x[18] = x[35] = DENMAD_F_MLZ(hi, lo) - t1; */
    "move.l #0x03768962, %%d1\n"
    "move.l #0x0f426cb5, %%d2\n"
    "move.l #0x0bcbe352, %%d3\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, (11*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "mac.l  %%d1, %%d0, (12*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, ( 2*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0e313245, %%d1\n"
    "move.l #0x00b2aa3e, %%d2\n"
    "move.l #0x0d7e8807, %%d3\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "mac.l  %%d3, %%d0, ( 9*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d3, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, (14*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "mac.l  %%d1, %%d0, ( 3*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0ffc19fd, %%d1\n"
    "move.l #0x0898c779, %%d2\n"
    "move.l #0x07635284, %%d3\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, ( 8*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, (15*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, ( 5*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0acf37ad, %%d1\n"
    "move.l #0x0f9ee890, %%d2\n"
    "move.l #0x04cfb0e2, %%d3\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "mac.l  %%d3, %%d0, ( 6*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, (17*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 4*4, %[X]), %%d0, %%acc2\n"

    "movclr.l %%acc0, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d7, %%d6\n"
    "move.l %%d6, (6*4, %[x])\n"
    "neg.l %%d6\n"
    "move.l %%d6, (11*4, %[x])\n"
    
    "movclr.l %%acc1, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d7, %%d6\n"
    "move.l %%d6, (23*4, %[x])\n"
    "move.l %%d6, (30*4, %[x])\n"
    
    "movclr.l %%acc2, %%d6\n"
    "asl.l #3, %%d6\n"
    "sub.l %%d7, %%d6\n"
    "move.l %%d6, (18*4, %[x])\n"
    "move.l %%d6, (35*4, %[x])\n"
    
  /* DENMAD_F_ML0(hi, lo, X[4],   DENMAD_F(0x061f78aa)); */
  /* DENMAD_F_MLA(hi, lo, X[13], -DENMAD_F(0x0ec835e8)); */
  /* t3 += (t7 = DENMAD_F_MLZ(hi, lo)); */
  /* t4 -= t7; */
    "move.l #0x061f78aa, %%d1\n"
    "mac.l %%d1, %%d0, (13*4, %[X]), %%d0, %%acc0\n"
    "move.l #0x0ec835e8, %%d1\n"
    "msac.l %%d1, %%d0, (1*4, %[X]), %%d0, %%acc0\n"
    "move.l %%acc0, %%d6\n"
    "asl.l #3, %%d6\n"   /* t7 */
    "add.l %%d6, %%d5\n" /* t3 */
    "move.l (4*4, %[t]), %%d1\n"
    "sub.l %%d6, %%d1\n" /* t4 */
    "move.l %%d1, (4*4, %[t])\n"
    
  /* DENMAD_F_MLA(hi, lo, X[1],  -DENMAD_F(0x0cb19346)); */
  /* DENMAD_F_MLA(hi, lo, X[7],   DENMAD_F(0x0fdcf549)); */
  /* DENMAD_F_MLA(hi, lo, X[10],  DENMAD_F(0x0216a2a2)); */
  /* DENMAD_F_MLA(hi, lo, X[16], -DENMAD_F(0x09bd7ca0)); */
  /* t2 = DENMAD_F_MLZ(hi, lo); */
    "move.l #0x0cb19346, %%d1\n"
    "msac.l %%d1, %%d0, ( 7*4, %[X]), %%d0, %%acc0\n"
    "move.l #0x0fdcf549, %%d1\n"
    "mac.l  %%d1, %%d0, (10*4, %[X]), %%d0, %%acc0\n"
    "move.l #0x0216a2a2, %%d1\n"
    "mac.l  %%d1, %%d0, (16*4, %[X]), %%d0, %%acc0\n"
    "move.l #0x09bd7ca0, %%d1\n"
    "msac.l %%d1, %%d0, (      %[X]), %%d0, %%acc0\n"
    "move.l %%acc0, %%d7\n"
    "asl.l #3, %%d7\n" /* t2 */
    
  /* DENMAD_F_MLA(hi, lo, X[0],   DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x0f426cb5)); */
  /* x[12] = -(x[5] = DENMAD_F_MLZ(hi, lo)); */
  /* DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0bcbe352)); */
  /* x[17] = -(x[0] = DENMAD_F_MLZ(hi, lo) + t2); */
  /* DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x03768962)); */
  /* x[24] = x[29] = DENMAD_F_MLZ(hi, lo) + t2; */
    "move.l #0x0acf37ad, %%d1\n"
    "move.l #0x0f9ee890, %%d2\n"
    "move.l #0x04cfb0e2, %%d3\n"
    "mac.l  %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, (11*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, (12*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 2*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0ffc19fd, %%d1\n"
    "move.l #0x0898c779, %%d2\n"
    "move.l #0x07635284, %%d3\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, ( 9*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d3, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, (14*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 3*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0e313245, %%d1\n"
    "move.l #0x00b2aa3e, %%d2\n"
    "move.l #0x0d7e8807, %%d3\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, ( 8*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "mac.l  %%d3, %%d0, (15*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 5*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x03768962, %%d1\n"
    "move.l #0x0f426cb5, %%d2\n"
    "move.l #0x0bcbe352, %%d3\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "mac.l  %%d3, %%d0, ( 6*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, (17*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, (      %[X]), %%d0, %%acc2\n"

    "movclr.l %%acc0, %%d6\n"
    "asl.l #3, %%d6\n"
    "move.l %%d6, ( 5*4, %[x])\n"
    "neg.l %%d6\n"
    "move.l %%d6, (12*4, %[x])\n"
    
    "movclr.l %%acc1, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d7, %%d6\n"
    "move.l %%d6, (      %[x])\n"
    "neg.l %%d6\n"
    "move.l %%d6, (17*4, %[x])\n"
    
    "movclr.l %%acc2, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d7, %%d6\n"
    "move.l %%d6, (24*4, %[x])\n"
    "move.l %%d6, (29*4, %[x])\n"

  /* DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0ffc19fd)); */
  /* x[9] = -(x[8] = DENMAD_F_MLZ(hi, lo) + t3); */

  /* DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x07635284)); */
  /* x[21] = x[32] = DENMAD_F_MLZ(hi, lo) + t3; */

  /* DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0898c779)); */
  /* x[20] = x[33] = DENMAD_F_MLZ(hi, lo) - t3; */
    "move.l #0x0e313245, %%d1\n"
    "move.l #0x00b2aa3e, %%d2\n"
    "move.l #0x0d7e8807, %%d3\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, (11*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, (12*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, ( 2*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x03768962, %%d1\n"
    "move.l #0x0f426cb5, %%d2\n"
    "move.l #0x0bcbe352, %%d3\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, ( 9*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "mac.l  %%d1, %%d0, (14*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "mac.l  %%d3, %%d0, ( 3*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0acf37ad, %%d1\n"
    "move.l #0x0f9ee890, %%d2\n"
    "move.l #0x04cfb0e2, %%d3\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "mac.l  %%d1, %%d0, ( 8*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "mac.l  %%d2, %%d0, (15*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, ( 5*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0ffc19fd, %%d1\n"
    "move.l #0x0898c779, %%d2\n"
    "move.l #0x07635284, %%d3\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 6*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, (17*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, (12*4, %[t]), %%d0, %%acc2\n"

    "movclr.l %%acc0, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d5, %%d6\n"
    "move.l %%d6, (8*4, %[x])\n"
    "neg.l %%d6\n"
    "move.l %%d6, (9*4, %[x])\n"
    
    "movclr.l %%acc1, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d5, %%d6\n"
    "move.l %%d6, (21*4, %[x])\n"
    "move.l %%d6, (32*4, %[x])\n"
    
    "movclr.l %%acc2, %%d6\n"
    "asl.l #3, %%d6\n"
    "sub.l %%d5, %%d6\n"
    "move.l %%d6, (20*4, %[x])\n"
    "move.l %%d6, (33*4, %[x])\n"
    
  /* DENMAD_F_ML0(hi, lo, t12, -DENMAD_F(0x0ec835e8)); */
  /* DENMAD_F_MLA(hi, lo, t13,  DENMAD_F(0x061f78aa)); */
  /* x[22] = x[31] = DENMAD_F_MLZ(hi, lo) + t0; */
    "move.l #0x0ec835e8, %%d1\n"
    "move.l #0x061f78aa, %%d2\n"
    "msac.l %%d1, %%d0, (13*4, %[t]), %%d3, %%acc0\n"
    "mac.l  %%d2, %%d3, ( 1*4, %[x]), %%d4, %%acc0\n"
    "movclr.l %%acc0, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l (0*4, %[t]), %%d6\n"
    "move.l %%d6, (22*4, %[x])\n"
    "move.l %%d6, (31*4, %[x])\n"
    
  /* DENMAD_F_ML0(hi, lo, t12, DENMAD_F(0x061f78aa)); */
  /* DENMAD_F_MLA(hi, lo, t13, DENMAD_F(0x0ec835e8)); */
  /* x[13] = -(x[4] = DENMAD_F_MLZ(hi, lo) + t4); */
  /* x[16] = -(x[1] = x[1]              + t4); */
  /* x[25] =  x[28] = x[25]             + t4;  */
    "mac.l  %%d2, %%d0, (4*4, %[t]), %%d2, %%acc0\n"
    "mac.l  %%d1, %%d3, (     %[X]), %%d0, %%acc0\n"
    "movclr.l %%acc0, %%d6\n"
    "asl.l #3, %%d6\n"
    "add.l %%d2, %%d6\n"
    "move.l %%d6, ( 4*4, %[x])\n"
    "neg.l %%d6\n"
    "move.l %%d6, (13*4, %[x])\n"

    "add.l %%d2, %%d4\n"
    "move.l %%d4, ( 1*4, %[x])\n"
    "neg.l %%d4\n"
    "move.l %%d4, (16*4, %[x])\n"

    "move.l (25*4, %[x]), %%d4\n"
    "add.l %%d2, %%d4\n"
    "move.l %%d4, (25*4, %[x])\n"
    "move.l %%d4, (28*4, %[x])\n"

  /* DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0d7e8807)); */
  /* x[15] = -(x[2] = DENMAD_F_MLZ(hi, lo) + t5); */
  /* DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x00b2aa3e)); */
  /* DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x0e313245)); */
  /* x[14] = -(x[3] = DENMAD_F_MLZ(hi, lo) + t5); */
  /* DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0ffc19fd)); */
  /* DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x0f9ee890)); */
  /* DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x0f426cb5)); */
  /* DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0e313245)); */
  /* DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x0d7e8807)); */
  /* DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0bcbe352)); */
  /* DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0acf37ad)); */
  /* DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0898c779)); */
  /* DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x07635284)); */
  /* DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x04cfb0e2)); */
  /* DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x03768962)); */
  /* DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x00b2aa3e)); */
  /* x[26] = x[27] = DENMAD_F_MLZ(hi, lo) + t5; */
    "move.l #0x0ffc19fd, %%d1\n"
    "move.l #0x0898c779, %%d2\n"
    "move.l #0x07635284, %%d3\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, (11*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, (12*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, ( 2*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0acf37ad, %%d1\n"
    "move.l #0x0f9ee890, %%d2\n"
    "move.l #0x04cfb0e2, %%d3\n"
    "mac.l  %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, ( 9*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, (14*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, ( 3*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x03768962, %%d1\n"
    "move.l #0x0f426cb5, %%d2\n"
    "move.l #0x0bcbe352, %%d3\n"
    "mac.l  %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, ( 8*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d1, %%d0,                     %%acc0\n"
    "mac.l  %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, (15*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "msac.l %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 5*4, %[X]), %%d0, %%acc2\n"
    "move.l #0x0e313245, %%d1\n"
    "move.l #0x00b2aa3e, %%d2\n"
    "move.l #0x0d7e8807, %%d3\n"
    "mac.l  %%d2, %%d0,                     %%acc0\n"
    "mac.l  %%d3, %%d0,                     %%acc1\n"
    "msac.l %%d1, %%d0, ( 6*4, %[X]), %%d0, %%acc2\n"
    "mac.l  %%d1, %%d0,                     %%acc0\n"
    "msac.l %%d2, %%d0,                     %%acc1\n"
    "msac.l %%d3, %%d0, (17*4, %[X]), %%d0, %%acc2\n"
    "msac.l %%d3, %%d0,                     %%acc0\n"
    "mac.l  %%d1, %%d0,                     %%acc1\n"
    "msac.l %%d2, %%d0, ( 5*4, %[t]), %%d6, %%acc2\n"
    "movclr.l %%acc0, %%d7\n"
    "asl.l #3, %%d7\n"
    "add.l %%d6, %%d7\n"
    "move.l %%d7, (2*4, %[x])\n"
    "neg.l %%d7\n"
    "move.l %%d7, (15*4, %[x])\n"
    
    "movclr.l %%acc1, %%d7\n"
    "asl.l #3, %%d7\n"
    "add.l %%d6, %%d7\n"
    "move.l %%d7, (3*4, %[x])\n"
    "neg.l %%d7\n"
    "move.l %%d7, (14*4, %[x])\n"
    
    "movclr.l %%acc2, %%d7\n"
    "asl.l #3, %%d7\n"
    "add.l %%d6, %%d7\n"
    "move.l %%d7, (26*4, %[x])\n"
    "move.l %%d7, (27*4, %[x])\n"

    : : [X] "a" (X), [x] "a" (x), [t] "a" (t) 
    : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7");
  /* pfew */
}

#  else /* if defined(CPU_COLDFIRE) */

static inline
void imdct36(den_mad_fixed_t const X[18], den_mad_fixed_t x[36])
{
  den_mad_fixed_t t0, t1, t2,  t3,  t4,  t5,  t6,  t7;
  den_mad_fixed_t t8, t9, t10, t11, t12, t13, t14, t15;
  register den_mad_fixed64hi_t hi;
  register den_mad_fixed64lo_t lo;

  DENMAD_F_ML0(hi, lo, (t14 = X[1] - X[10]), -DENMAD_F(0x0ec835e8));
  DENMAD_F_MLA(hi, lo, (t15 = X[7] + X[16]),  DENMAD_F(0x061f78aa));
  t4 = DENMAD_F_MLZ(hi, lo);

  DENMAD_F_ML0(hi, lo, X[4],  DENMAD_F(0x0ec835e8));
  DENMAD_F_MLA(hi, lo, X[13], DENMAD_F(0x061f78aa));
  t6 = DENMAD_F_MLZ(hi, lo);

  DENMAD_F_MLA(hi, lo, t14, -DENMAD_F(0x061f78aa));
  DENMAD_F_MLA(hi, lo, t15, -DENMAD_F(0x0ec835e8));
  t0 = DENMAD_F_MLZ(hi, lo);

  DENMAD_F_MLA(hi, lo, (t8 =X[0]-X[11]-X[12]),  DENMAD_F(0x0216a2a2));
  DENMAD_F_MLA(hi, lo, (t9 =X[2]-X[ 9]-X[14]),  DENMAD_F(0x09bd7ca0));
  DENMAD_F_MLA(hi, lo, (t10=X[3]-X[ 8]-X[15]), -DENMAD_F(0x0cb19346));
  DENMAD_F_MLA(hi, lo, (t11=X[5]-X[ 6]-X[17]), -DENMAD_F(0x0fdcf549));
  x[10] = -(x[7] = DENMAD_F_MLZ(hi, lo));

  DENMAD_F_ML0(hi, lo, t8,  -DENMAD_F(0x0cb19346));
  DENMAD_F_MLA(hi, lo, t9,   DENMAD_F(0x0fdcf549));
  DENMAD_F_MLA(hi, lo, t10,  DENMAD_F(0x0216a2a2));
  DENMAD_F_MLA(hi, lo, t11, -DENMAD_F(0x09bd7ca0));
  x[19] = x[34] = DENMAD_F_MLZ(hi, lo) - t0;

  DENMAD_F_ML0(hi, lo, t8,   DENMAD_F(0x09bd7ca0));
  DENMAD_F_MLA(hi, lo, t9,  -DENMAD_F(0x0216a2a2));
  DENMAD_F_MLA(hi, lo, t10,  DENMAD_F(0x0fdcf549));
  DENMAD_F_MLA(hi, lo, t11, -DENMAD_F(0x0cb19346));
  x[ 1] = DENMAD_F_MLZ(hi, lo);

  DENMAD_F_ML0(hi, lo, t8,  -DENMAD_F(0x0fdcf549));
  DENMAD_F_MLA(hi, lo, t9,  -DENMAD_F(0x0cb19346));
  DENMAD_F_MLA(hi, lo, t10, -DENMAD_F(0x09bd7ca0));
  DENMAD_F_MLA(hi, lo, t11, -DENMAD_F(0x0216a2a2));
  x[25] = DENMAD_F_MLZ(hi, lo);

  t12 = t8 - t10;
  t13 = t9 + t11;

  DENMAD_F_ML0(hi, lo, X[1],  -DENMAD_F(0x09bd7ca0));
  DENMAD_F_MLA(hi, lo, X[7],   DENMAD_F(0x0216a2a2));
  DENMAD_F_MLA(hi, lo, X[10], -DENMAD_F(0x0fdcf549));
  DENMAD_F_MLA(hi, lo, X[16],  DENMAD_F(0x0cb19346));
  t1 = DENMAD_F_MLZ(hi, lo) + t6;

  DENMAD_F_ML0(hi, lo, X[1],  -DENMAD_F(0x0216a2a2));
  DENMAD_F_MLA(hi, lo, X[7],  -DENMAD_F(0x09bd7ca0));
  DENMAD_F_MLA(hi, lo, X[10],  DENMAD_F(0x0cb19346));
  DENMAD_F_MLA(hi, lo, X[16],  DENMAD_F(0x0fdcf549));
  t3 = DENMAD_F_MLZ(hi, lo);

  DENMAD_F_ML0(hi, lo, X[1],  -DENMAD_F(0x0fdcf549));
  DENMAD_F_MLA(hi, lo, X[7],  -DENMAD_F(0x0cb19346));
  DENMAD_F_MLA(hi, lo, X[10], -DENMAD_F(0x09bd7ca0));
  DENMAD_F_MLA(hi, lo, X[16], -DENMAD_F(0x0216a2a2));
  t5 = DENMAD_F_MLZ(hi, lo) - t6;

  DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0f9ee890));
  x[11] = -(x[6] = DENMAD_F_MLZ(hi, lo) + t1);

  DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x04cfb0e2));
  x[23] = x[30] = DENMAD_F_MLZ(hi, lo) + t1;

  DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0acf37ad));
  x[18] = x[35] = DENMAD_F_MLZ(hi, lo) - t1;

  DENMAD_F_ML0(hi, lo, X[4],   DENMAD_F(0x061f78aa));
  DENMAD_F_MLA(hi, lo, X[13], -DENMAD_F(0x0ec835e8));
  t3+= (t7 = DENMAD_F_MLZ(hi, lo));
  t4-= t7;

  DENMAD_F_MLA(hi, lo, X[1],  -DENMAD_F(0x0cb19346));
  DENMAD_F_MLA(hi, lo, X[7],   DENMAD_F(0x0fdcf549));
  DENMAD_F_MLA(hi, lo, X[10],  DENMAD_F(0x0216a2a2));
  DENMAD_F_MLA(hi, lo, X[16], -DENMAD_F(0x09bd7ca0));
  t2 = DENMAD_F_MLZ(hi, lo);

  DENMAD_F_MLA(hi, lo, X[0],   DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x0f426cb5));
  x[12] = -(x[5] = DENMAD_F_MLZ(hi, lo));

  DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0bcbe352));
  x[17] = -(x[0] = DENMAD_F_MLZ(hi, lo) + t2);

  DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x03768962));
  x[24] = x[29] = DENMAD_F_MLZ(hi, lo) + t2;

  DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0ffc19fd));
  x[9] = -(x[8] = DENMAD_F_MLZ(hi, lo) + t3);

  DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x07635284));
  x[21] = x[32] = DENMAD_F_MLZ(hi, lo) + t3;

  DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0898c779));
  x[20] = x[33] = DENMAD_F_MLZ(hi, lo) - t3;

  DENMAD_F_ML0(hi, lo, t12, -DENMAD_F(0x0ec835e8));
  DENMAD_F_MLA(hi, lo, t13,  DENMAD_F(0x061f78aa));
  x[22] = x[31] = DENMAD_F_MLZ(hi, lo) + t0;

  DENMAD_F_ML0(hi, lo, t12, DENMAD_F(0x061f78aa));
  DENMAD_F_MLA(hi, lo, t13, DENMAD_F(0x0ec835e8));
  x[13] = -(x[4] = DENMAD_F_MLZ(hi, lo) + t4);
  x[16] = -(x[1] = x[1]              + t4);
  x[25] =  x[28] = x[25]             + t4;

  DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[6],   DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[9],   DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[12],  DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[15],  DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x0d7e8807));
  x[15] = -(x[2] = DENMAD_F_MLZ(hi, lo) + t5);

  DENMAD_F_ML0(hi, lo, X[0],   DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[2],   DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[3],   DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[5],   DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x00b2aa3e));
  DENMAD_F_MLA(hi, lo, X[8],   DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[11],  DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[14],  DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[17],  DENMAD_F(0x0e313245));
  x[14] = -(x[3] = DENMAD_F_MLZ(hi, lo) + t5);

  DENMAD_F_ML0(hi, lo, X[0],  -DENMAD_F(0x0ffc19fd));
  DENMAD_F_MLA(hi, lo, X[2],  -DENMAD_F(0x0f9ee890));
  DENMAD_F_MLA(hi, lo, X[3],  -DENMAD_F(0x0f426cb5));
  DENMAD_F_MLA(hi, lo, X[5],  -DENMAD_F(0x0e313245));
  DENMAD_F_MLA(hi, lo, X[6],  -DENMAD_F(0x0d7e8807));
  DENMAD_F_MLA(hi, lo, X[8],  -DENMAD_F(0x0bcbe352));
  DENMAD_F_MLA(hi, lo, X[9],  -DENMAD_F(0x0acf37ad));
  DENMAD_F_MLA(hi, lo, X[11], -DENMAD_F(0x0898c779));
  DENMAD_F_MLA(hi, lo, X[12], -DENMAD_F(0x07635284));
  DENMAD_F_MLA(hi, lo, X[14], -DENMAD_F(0x04cfb0e2));
  DENMAD_F_MLA(hi, lo, X[15], -DENMAD_F(0x03768962));
  DENMAD_F_MLA(hi, lo, X[17], -DENMAD_F(0x00b2aa3e));
  x[26] = x[27] = DENMAD_F_MLZ(hi, lo) + t5;
}
#  endif /* CPU_COLDFIRE */

/*
 * NAME:        III_imdct_l()
 * DESCRIPTION: perform IMDCT and windowing for long blocks
 */
static
void III_imdct_l(den_mad_fixed_t const X[18], den_mad_fixed_t z[36],
                 unsigned int block_type)
{
  unsigned int i;

  /* IMDCT */

  imdct36(X, z);

  /* windowing */

  switch (block_type) {
  case 0:  /* normal window */
# if 1
    /* loop unrolled implementation */
    for (i = 0; i < 36; i += 4) {
      z[i + 0] = den_mad_f_mul(z[i + 0], window_l[i + 0]);
      z[i + 1] = den_mad_f_mul(z[i + 1], window_l[i + 1]);
      z[i + 2] = den_mad_f_mul(z[i + 2], window_l[i + 2]);
      z[i + 3] = den_mad_f_mul(z[i + 3], window_l[i + 3]);
    }
# else
    /* reference implementation */
    for (i =  0; i < 36; ++i) z[i] = den_mad_f_mul(z[i], window_l[i]);
# endif
    break;

  case 1:  /* start block */
    for (i =  0; i < 18; i += 3) {
      z[i + 0] = den_mad_f_mul(z[i + 0], window_l[i + 0]);
      z[i + 1] = den_mad_f_mul(z[i + 1], window_l[i + 1]);
      z[i + 2] = den_mad_f_mul(z[i + 2], window_l[i + 2]);
    }
    /*  (i = 18; i < 24; ++i) z[i] unchanged */
    for (i = 24; i < 30; ++i) z[i] = den_mad_f_mul(z[i], window_s[i - 18]);
    for (i = 30; i < 36; ++i) z[i] = 0;
    break;

  case 3:  /* stop block */
    for (i =  0; i <  6; ++i) z[i] = 0;
    for (i =  6; i < 12; ++i) z[i] = den_mad_f_mul(z[i], window_s[i - 6]);
    /*  (i = 12; i < 18; ++i) z[i] unchanged */
    for (i = 18; i < 36; i += 3) {
      z[i + 0] = den_mad_f_mul(z[i + 0], window_l[i + 0]);
      z[i + 1] = den_mad_f_mul(z[i + 1], window_l[i + 1]);
      z[i + 2] = den_mad_f_mul(z[i + 2], window_l[i + 2]);
    }
    break;
  }
}
# endif  /* FPM_ARM */

/*
 * NAME:        III_imdct_s()
 * DESCRIPTION: perform IMDCT and windowing for short blocks
 */

# if defined(CPU_COLDFIRE)
void III_imdct_s(den_mad_fixed_t const X[18], den_mad_fixed_t z[36]);
#else

static
void III_imdct_s(den_mad_fixed_t const X[18], den_mad_fixed_t z[36])
{
  den_mad_fixed_t y[36], *yptr;
  den_mad_fixed_t const *wptr;
  int w, i;
  register den_mad_fixed64hi_t hi;
  register den_mad_fixed64lo_t lo;

  /* IMDCT */

  yptr = &y[0];

  for (w = 0; w < 3; ++w) {
    register den_mad_fixed_t const (*s)[6];

    s = imdct_s;

    for (i = 0; i < 3; ++i) {
      DENMAD_F_ML0(hi, lo, X[0], (*s)[0]);
      DENMAD_F_MLA(hi, lo, X[1], (*s)[1]);
      DENMAD_F_MLA(hi, lo, X[2], (*s)[2]);
      DENMAD_F_MLA(hi, lo, X[3], (*s)[3]);
      DENMAD_F_MLA(hi, lo, X[4], (*s)[4]);
      DENMAD_F_MLA(hi, lo, X[5], (*s)[5]);

      yptr[i + 0] = DENMAD_F_MLZ(hi, lo);
      yptr[5 - i] = -yptr[i + 0];

      ++s;

      DENMAD_F_ML0(hi, lo, X[0], (*s)[0]);
      DENMAD_F_MLA(hi, lo, X[1], (*s)[1]);
      DENMAD_F_MLA(hi, lo, X[2], (*s)[2]);
      DENMAD_F_MLA(hi, lo, X[3], (*s)[3]);
      DENMAD_F_MLA(hi, lo, X[4], (*s)[4]);
      DENMAD_F_MLA(hi, lo, X[5], (*s)[5]);

      yptr[ i + 6] = DENMAD_F_MLZ(hi, lo);
      yptr[11 - i] = yptr[i + 6];

      ++s;
    }

    yptr += 12;
    X    += 6;
  }

  /* windowing, overlapping and concatenation */

  yptr = &y[0];
  wptr = &window_s[0];

  for (i = 0; i < 6; ++i) {
    z[i +  0] = 0;
    z[i +  6] = den_mad_f_mul(yptr[ 0 + 0], wptr[0]);

    DENMAD_F_ML0(hi, lo, yptr[ 0 + 6], wptr[6]);
    DENMAD_F_MLA(hi, lo, yptr[12 + 0], wptr[0]);

    z[i + 12] = DENMAD_F_MLZ(hi, lo);

    DENMAD_F_ML0(hi, lo, yptr[12 + 6], wptr[6]);
    DENMAD_F_MLA(hi, lo, yptr[24 + 0], wptr[0]);

    z[i + 18] = DENMAD_F_MLZ(hi, lo);

    z[i + 24] = den_mad_f_mul(yptr[24 + 6], wptr[6]);
    z[i + 30] = 0;

    ++yptr;
    ++wptr;
  }
}

#endif

#if defined(CPU_ARM_CLASSIC)
void III_overlap(den_mad_fixed_t const output[36], den_mad_fixed_t overlap[18],
                 den_mad_fixed_t sample[18][32], unsigned int sb);
#else

/*
 * NAME:        III_overlap()
 * DESCRIPTION: perform overlap-add of windowed IMDCT outputs
 */
static
void III_overlap(den_mad_fixed_t const output[36], den_mad_fixed_t overlap[18],
                 den_mad_fixed_t sample[18][32], unsigned int sb)
{
  unsigned int i;
  for (i = 0; i < 18; ++i) {
    sample[i][sb] = output[i +  0] + overlap[i];
    overlap[i]    = output[i + 18];
  }
}
#endif

/*
 * NAME:        III_overlap_z()
 * DESCRIPTION: perform "overlap-add" of zero IMDCT outputs
 */
static inline
void III_overlap_z(den_mad_fixed_t overlap[18],
                   den_mad_fixed_t sample[18][32], unsigned int sb)
{
  unsigned int i;
  for (i = 0; i < 18; ++i) {
    sample[i][sb] = overlap[i];
    overlap[i]    = 0;
  }
}

/*
 * NAME:        III_freqinver()
 * DESCRIPTION: perform subband frequency inversion for odd sample lines
 */
static
void III_freqinver(den_mad_fixed_t sample[18][32], unsigned int sb)
{
  unsigned int i;
   for (i = 1; i < 18; i += 2)
     sample[i][sb] = -sample[i][sb];
}

/*
 * NAME:        III_decode()
 * DESCRIPTION: decode frame main_data
 */
static
den_mad_error III_decode(struct den_mad_bitptr *ptr, struct den_mad_frame *frame,
                          struct den_mad_sideinfo *si, unsigned int nch)
{
  struct den_mad_header *header = &frame->header;
  unsigned int sfreqi, ngr, gr;

  {
    unsigned int sfreq;

    sfreq = header->samplerate;
    if (header->flags & DENMAD_FLAG_MPEG_2_5_EXT)
      sfreq *= 2;

    /* 48000 => 0, 44100 => 1, 32000 => 2,
       24000 => 3, 22050 => 4, 16000 => 5 */
    sfreqi = ((sfreq >>  7) & 0x000f) +
             ((sfreq >> 15) & 0x0001) - 8;

    if (header->flags & DENMAD_FLAG_MPEG_2_5_EXT)
      sfreqi += 3;
  }

  /* scalefactors, Huffman decoding, requantization */

  ngr = (header->flags & DENMAD_FLAG_LSF_EXT) ? 1 : 2;

  for (gr = 0; gr < ngr; ++gr) {
    struct den_mad_granule *granule = &si->gr[gr];
    unsigned char const *sfbwidth[2];
    den_mad_fixed_t xr[2][576];
    unsigned int ch;
    den_mad_error error;

    for (ch = 0; ch < nch; ++ch) {
      struct den_mad_channel *channel = &granule->ch[ch];
      unsigned int part2_length;

      sfbwidth[ch] = sfbwidth_table[sfreqi].l;
      if (channel->block_type == 2) {
        sfbwidth[ch] = (channel->flags & mixed_block_flag) ?
          sfbwidth_table[sfreqi].m : sfbwidth_table[sfreqi].s;
      }

      if (header->flags & DENMAD_FLAG_LSF_EXT) {
        part2_length = III_scalefactors_lsf(ptr, channel,
                                            ch == 0 ? 0 : &si->gr[1].ch[1],
                                            (int)header->mode_extension);
      }
      else {
        part2_length = III_scalefactors(ptr, channel, &si->gr[0].ch[ch],
                                        gr == 0 ? 0 : si->scfsi[ch]);
      }

      error = III_huffdecode(ptr, xr[ch], channel, sfbwidth[ch], part2_length);
      if (error)
        return error;
    }

    /* joint stereo processing */

    if (header->mode == DENMAD_MODE_JOINT_STEREO && header->mode_extension) {
      error = III_stereo(xr, granule, header, sfbwidth[0]);
      if (error)
        return error;
    }

    /* reordering, alias reduction, IMDCT, overlap-add, frequency inversion */

    for (ch = 0; ch < nch; ++ch) {
      struct den_mad_channel const *channel = &granule->ch[ch];
      den_mad_fixed_t (*sample)[32] = &((*frame->sbsample)[ch][18 * gr]);
      unsigned int sb, l, i, sblimit;
      den_mad_fixed_t output[36];

      if (channel->block_type == 2) {
        III_reorder(xr[ch], channel, sfbwidth[ch]);

# if !defined(OPT_STRICT)
        /*
         * According to ISO/IEC 11172-3, "Alias reduction is not applied for
         * granules with block_type == 2 (short block)." However, other
         * sources suggest alias reduction should indeed be performed on the
         * lower two subbands of mixed blocks. Most other implementations do
         * this, so by default we will too.
         */
        if (channel->flags & mixed_block_flag)
          III_aliasreduce(xr[ch], 36);
# endif
      }
      else
        III_aliasreduce(xr[ch], 576);

      l = 0;

      /* subbands 0-1 */

      if (channel->block_type != 2 || (channel->flags & mixed_block_flag)) {
        unsigned int block_type;

        block_type = channel->block_type;
        if (channel->flags & mixed_block_flag)
          block_type = 0;

        /* long blocks */
        for (sb = 0; sb < 2; ++sb, l += 18) {
          III_imdct_l(&xr[ch][l], output, block_type);
          III_overlap(output, (*frame->overlap)[ch][sb], sample, sb);
        }
      }
      else {
        /* short blocks */
        for (sb = 0; sb < 2; ++sb, l += 18) {
          III_imdct_s(&xr[ch][l], output);
          III_overlap(output, (*frame->overlap)[ch][sb], sample, sb);
        }
      }

      III_freqinver(sample, 1);

      /* (nonzero) subbands 2-31 */

/*
      i = 576;
      while (i > 36 && xr[ch][i - 1] == 0)
        --i;
*/

      {
          /* saves ~600k cycles */
          den_mad_fixed_t *p = &xr[ch][576];
          den_mad_fixed_t tmp = xr[ch][35];
          xr[ch][35] = 1;
          while (!*--p);
          xr[ch][35] = tmp;
          i = (unsigned int)(p - &xr[ch][0] + 1);
      }
      sblimit = 32 - (576 - i) / 18;

      if (channel->block_type != 2) {
        /* long blocks */
        for (sb = 2; sb < sblimit; ++sb, l += 18) {
          III_imdct_l(&xr[ch][l], output, channel->block_type);
          III_overlap(output, (*frame->overlap)[ch][sb], sample, sb);

          if (sb & 1)
            III_freqinver(sample, sb);
        }
      }
      else {
        /* short blocks */
        for (sb = 2; sb < sblimit; ++sb, l += 18) {
          III_imdct_s(&xr[ch][l], output);
          III_overlap(output, (*frame->overlap)[ch][sb], sample, sb);

          if (sb & 1)
            III_freqinver(sample, sb);
        }
      }

      /* remaining (zero) subbands */

      for (sb = sblimit; sb < 32; ++sb) {
        III_overlap_z((*frame->overlap)[ch][sb], sample, sb);

        if (sb & 1)
          III_freqinver(sample, sb);
      }
    }
  }

  return DENMAD_ERROR_NONE;
}

/*
 * NAME:        layer->III()
 * DESCRIPTION: decode a single Layer III frame
 */
int den_mad_layer_III(struct den_mad_stream *stream, struct den_mad_frame *frame)
{
  struct den_mad_header *header = &frame->header;
  unsigned int nch, priv_bitlen, next_md_begin = 0;
  unsigned int si_len, data_bitlen, md_len;
  unsigned int frame_space, frame_used, frame_free;
  struct den_mad_bitptr ptr;
  struct den_mad_sideinfo si;
  den_mad_error error;
  int result = 0;

#if 0 /* rockbox: do not allocate */
  /* allocate Layer III dynamic structures */
  /* rockbox: not used. Both pointers are linked to an array in
   * ../mpa.c before calling this. */
  if (stream->main_data == 0) {
    stream->main_data = malloc(DENMAD_BUFFER_MDLEN);
    if (stream->main_data == 0) {
      stream->error = DENMAD_ERROR_NOMEM;
      return -1;
    }
  }

  if (frame->overlap == 0) {
    frame->overlap = calloc(2 * 32 * 18, sizeof(den_mad_fixed_t));
    if (frame->overlap == 0) {
      stream->error = DENMAD_ERROR_NOMEM;
      return -1;
    }
  }
#else
  /* rockbox: This should not happen. Return with error. */
  if ((stream->main_data == 0) || (frame->overlap == 0)) {
      stream->error = DENMAD_ERROR_NOMEM;
      return -1;
  }
#endif /* rockbox */

  nch = DENMAD_NCHANNELS(header);
  si_len = (header->flags & DENMAD_FLAG_LSF_EXT) ?
    (nch == 1 ? 9 : 17) : (nch == 1 ? 17 : 32);

  /* check frame sanity */

  if (stream->next_frame - den_mad_bit_nextbyte(&stream->ptr) <
      (signed int) si_len) {
    stream->error = DENMAD_ERROR_BADFRAMELEN;
    stream->md_len = 0;
    return -1;
  }

  /* check CRC word */

  if (header->flags & DENMAD_FLAG_PROTECTION) {
    header->crc_check =
      den_mad_bit_crc(stream->ptr, si_len * CHAR_BIT, header->crc_check);

    if (header->crc_check != header->crc_target &&
        !(frame->options & DENMAD_OPTION_IGNORECRC)) {
      stream->error = DENMAD_ERROR_BADCRC;
      result = -1;
    }
  }

  /* decode frame side information */

  error = III_sideinfo(&stream->ptr, nch, header->flags & DENMAD_FLAG_LSF_EXT,
                       &si, &data_bitlen, &priv_bitlen);
  if (error && result == 0) {
    stream->error = error;
    result = -1;
  }

  header->flags        = (int)((unsigned int)header->flags | priv_bitlen);
  header->private_bits = (int)((unsigned int)header->private_bits |
                               si.private_bits);

  /* find main_data of next frame */

  {
    struct den_mad_bitptr peek;
    unsigned long peek_header;

    den_mad_bit_init(&peek, stream->next_frame);

    peek_header = den_mad_bit_read(&peek, 32);
    if ((peek_header & 0xffe60000L) /* syncword | layer */ == 0xffe20000L) {
      if (!(peek_header & 0x00010000L))  /* protection_bit */
        den_mad_bit_skip(&peek, 16);  /* crc_check */

      next_md_begin =
        den_mad_bit_read(&peek, (peek_header & 0x00080000L) /* ID */ ? 9 : 8);
    }

    den_mad_bit_finish(&peek);
  }

  /* find main_data of this frame */

  frame_space = (unsigned int)(stream->next_frame -
                               den_mad_bit_nextbyte(&stream->ptr));

  if (next_md_begin > si.main_data_begin + frame_space)
    next_md_begin = 0;

  md_len = si.main_data_begin + frame_space - next_md_begin;

  frame_used = 0;

  if (si.main_data_begin == 0) {
    ptr = stream->ptr;
    stream->md_len = 0;

    frame_used = md_len;
  }
  else {
    if (si.main_data_begin > stream->md_len) {
      if (result == 0) {
        stream->error = DENMAD_ERROR_BADDATAPTR;
        result = -1;
      }
    }
    else {
      den_mad_bit_init(&ptr,
                   *stream->main_data + stream->md_len - si.main_data_begin);

      if (md_len > si.main_data_begin) {
        assert(stream->md_len + md_len -
               si.main_data_begin <= DENMAD_BUFFER_MDLEN);

        memcpy(*stream->main_data + stream->md_len,
               den_mad_bit_nextbyte(&stream->ptr),
               frame_used = md_len - si.main_data_begin);
        stream->md_len += frame_used;
      }
    }
  }

  frame_free = frame_space - frame_used;

  /* decode main_data */

  if (result == 0) {
    error = III_decode(&ptr, frame, &si, nch);
    if (error) {
      stream->error = error;
      result = -1;
    }

    /* designate ancillary bits */

    stream->anc_ptr    = ptr;
    stream->anc_bitlen = md_len * CHAR_BIT - data_bitlen;
  }

# if 0 && defined(DEBUG)
  fprintf(stderr,
          "main_data_begin:%u, md_len:%u, frame_free:%u, "
          "data_bitlen:%u, anc_bitlen: %u\n",
          si.main_data_begin, md_len, frame_free,
          data_bitlen, stream->anc_bitlen);
# endif

  /* preload main_data buffer with up to 511 bytes for next frame(s) */

  if (frame_free >= next_md_begin) {
    memcpy(*stream->main_data,
           stream->next_frame - next_md_begin, next_md_begin);
    stream->md_len = next_md_begin;
  }
  else {
    if (md_len < si.main_data_begin) {
      unsigned int extra;

      extra = si.main_data_begin - md_len;
      if (extra + frame_free > next_md_begin)
        extra = next_md_begin - frame_free;

      if (extra < stream->md_len) {
        memmove(*stream->main_data,
                *stream->main_data + stream->md_len - extra, extra);
        stream->md_len = extra;
      }
    }
    else
      stream->md_len = 0;

    memcpy(*stream->main_data + stream->md_len,
           stream->next_frame - frame_free, frame_free);
    stream->md_len += frame_free;
  }

  return result;
}


/* ===== synth.c, ported ===== */

/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

# ifdef HAVE_CONFIG_H
# endif



/*
 * NAME:        synth->init()
 * DESCRIPTION: initialize synth struct
 */
void den_mad_synth_init(struct den_mad_synth *synth)
{
  den_mad_synth_mute(synth);

  synth->phase = 0;

  synth->pcm.samplerate = 0;
  synth->pcm.channels   = 0;
  synth->pcm.length     = 0;
  #if defined(CPU_COLDFIRE)
  /* init the emac unit here, since this function should always be called
     before using libmad */
  coldfire_set_macsr(EMAC_FRACTIONAL | EMAC_SATURATE | EMAC_ROUND);
  #endif
}

/*
 * NAME:        synth->mute()
 * DESCRIPTION: zero all polyphase filterbank values, resetting synthesis
 */
void den_mad_synth_mute(struct den_mad_synth *synth)
{
  memset(synth->filter, 0, sizeof(synth->filter));
}

#if 0 /* dct32 asm implementation is slower on current arm systems */
/* #ifdef FPM_ARM */

void dct32(den_mad_fixed_t const in[32], unsigned int slot,
           den_mad_fixed_t lo[16][8], den_mad_fixed_t hi[16][8]);

#else

/*
 * An optional optimization called here the Subband Synthesis Optimization
 * (SSO) improves the performance of subband synthesis at the expense of
 * accuracy.
 *
 * The idea is to simplify 32x32->64-bit multiplication to 32x32->32 such
 * that extra scaling and rounding are not necessary. This often allows the
 * compiler to use faster 32-bit multiply-accumulate instructions instead of
 * explicit 64-bit multiply, shift, and add instructions.
 *
 * SSO works like this: a full 32x32->64-bit multiply of two den_mad_fixed_t
 * values requires the result to be right-shifted 28 bits to be properly
 * scaled to the same fixed-point format. Right shifts can be applied at any
 * time to either operand or to the result, so the optimization involves
 * careful placement of these shifts to minimize the loss of accuracy.
 *
 * First, a 14-bit shift is applied with rounding at compile-time to the D[]
 * table of coefficients for the subband synthesis window. This only loses 2
 * bits of accuracy because the lower 12 bits are always zero. A second
 * 12-bit shift occurs after the DCT calculation. This loses 12 bits of
 * accuracy. Finally, a third 2-bit shift occurs just before the sample is
 * saved in the PCM buffer. 14 + 12 + 2 == 28 bits.
 */

/* FPM_DEFAULT without OPT_SSO will actually not work. */
# if defined(FPM_DEFAULT) && !defined(OPT_SSO)
#  define OPT_SSO
# endif

/* second SSO shift, with rounding */
# if defined(OPT_SSO)
#  define SHIFT(x)  (((x) + (1L << 11)) >> 12)
# else
#  define SHIFT(x)  (x)
# endif

/* possible DCT speed optimization */
# if defined(FPM_COLDFIRE_EMAC)
/* This is a Coldfire version of the OPT_SPEED optimisation below, but in the
   case of Coldfire it does not loose additional precision. */
#  define MUL(x, y) \
    ({ \
       den_mad_fixed64hi_t hi; \
       asm volatile("mac.l %[a], %[b], %%acc0\n\t" \
                    "movclr.l %%acc0, %[hi]" \
                    : [hi] "=r" (hi) \
                    : [a] "r" ((x)), [b] "r" ((y))); \
       hi; \
     })
# elif defined(FPM_ARM)
/* This is an ARM version of the OPT_SPEED optimisation below. This
   implementation will loose 1 bit of accuracy. */
#  define MUL(x, y) \
    ({ \
       den_mad_fixed64lo_t lo; \
       den_mad_fixed64hi_t hi; \
       asm volatile ( \
          "smull %[lo], %[hi], %[a], %[b]\n\t" /* hi = result */ \
          "mov %[hi], %[hi], lsl #1"   /* hi <<= 1 */ \
          : [lo]"=&r"(lo), [hi]"=&r"(hi) \
          : [a]"r"(x), [b]"r"(y)); \
       hi; \
    })
# elif defined(OPT_SPEED) && defined(DENMAD_F_MLX)
#  define MUL(x, y)  \
    ({ den_mad_fixed64hi_t hi;  \
       den_mad_fixed64lo_t lo;  \
       DENMAD_F_MLX(hi, lo, (x), (y));  \
       hi << (32 - DENMAD_F_SCALEBITS - 3);  \
    })
# else
#  define MUL(x, y)  den_mad_f_mul((x), (y>>3))
# endif

/*
 * NAME:        dct32()
 * DESCRIPTION: perform fast in[32]->out[32] DCT
 */
static
void dct32(den_mad_fixed_t const in[32], unsigned int slot,
           den_mad_fixed_t lo[16][8], den_mad_fixed_t hi[16][8])
{
  den_mad_fixed_t t0,   t1,   t2,   t3,   t4,   t5,   t6,   t7;
  den_mad_fixed_t t8,   t9,   t10,  t11,  t12,  t13,  t14,  t15;
  den_mad_fixed_t t16,  t17,  t18,  t19,  t20,  t21,  t22,  t23;
  den_mad_fixed_t t24,  t25,  t26,  t27,  t28,  t29,  t30,  t31;
  den_mad_fixed_t t32,  t33,  t34,  t35,  t36,  t37,  t38,  t39;
  den_mad_fixed_t t40,  t41,  t42,  t43,  t44,  t45,  t46,  t47;
  den_mad_fixed_t t48,  t49,  t50,  t51,  t52,  t53,  t54,  t55;
  den_mad_fixed_t t56,  t57,  t58,  t59,  t60,  t61,  t62,  t63;
  den_mad_fixed_t t64,  t65,  t66,  t67,  t68,  t69,  t70,  t71;
  den_mad_fixed_t t72,  t73,  t74,  t75,  t76,  t77,  t78,  t79;
  den_mad_fixed_t t80,  t81,  t82,  t83,  t84,  t85,  t86,  t87;
  den_mad_fixed_t t88,  t89,  t90,  t91,  t92,  t93,  t94,  t95;
  den_mad_fixed_t t96,  t97,  t98,  t99,  t100, t101, t102, t103;
  den_mad_fixed_t t104, t105, t106, t107, t108, t109, t110, t111;
  den_mad_fixed_t t112, t113, t114, t115, t116, t117, t118, t119;
  den_mad_fixed_t t120, t121, t122, t123, t124, t125, t126, t127;
  den_mad_fixed_t t128, t129, t130, t131, t132, t133, t134, t135;
  den_mad_fixed_t t136, t137, t138, t139, t140, t141, t142, t143;
  den_mad_fixed_t t144, t145, t146, t147, t148, t149, t150, t151;
  den_mad_fixed_t t152, t153, t154, t155, t156, t157, t158, t159;
  den_mad_fixed_t t160, t161, t162, t163, t164, t165, t166, t167;
  den_mad_fixed_t t168, t169, t170, t171, t172, t173, t174, t175;
  den_mad_fixed_t t176;

  /* costab[i] = cos(PI / (2 * 32) * i) */
#define costab1   DENMAD_F(0x7fd8878e) /* 0.998795456 */
#define costab2   DENMAD_F(0x7f62368f) /* 0.995184727 */
#define costab3   DENMAD_F(0x7e9d55fc) /* 0.989176510 */
#define costab4   DENMAD_F(0x7d8a5f40) /* 0.980785280 */
#define costab5   DENMAD_F(0x7c29fbee) /* 0.970031253 */
#define costab6   DENMAD_F(0x7a7d055b) /* 0.956940336 */
#define costab7   DENMAD_F(0x78848414) /* 0.941544065 */
#define costab8   DENMAD_F(0x7641af3d) /* 0.923879533 */
#define costab9   DENMAD_F(0x73b5ebd1) /* 0.903989293 */
#define costab10  DENMAD_F(0x70e2cbc6) /* 0.881921264 */
#define costab11  DENMAD_F(0x6dca0d14) /* 0.857728610 */
#define costab12  DENMAD_F(0x6a5d98a4) /* 0.831469612 */
#define costab13  DENMAD_F(0x66cf8120) /* 0.803207531 */
#define costab14  DENMAD_F(0x62f201ac) /* 0.773010453 */
#define costab15  DENMAD_F(0x5ed77c8a) /* 0.740951125 */
#define costab16  DENMAD_F(0x5a82799a) /* 0.707106781 */
#define costab17  DENMAD_F(0x55f5a4d2) /* 0.671558955 */
#define costab18  DENMAD_F(0x5133cc94) /* 0.634393284 */
#define costab19  DENMAD_F(0x4c3fdff4) /* 0.595699304 */
#define costab20  DENMAD_F(0x471cece7) /* 0.555570233 */
#define costab21  DENMAD_F(0x41ce1e65) /* 0.514102744 */
#define costab22  DENMAD_F(0x3c56ba70) /* 0.471396737 */
#define costab23  DENMAD_F(0x36ba2014) /* 0.427555093 */
#define costab24  DENMAD_F(0x30fbc54d) /* 0.382683432 */
#define costab25  DENMAD_F(0x2b1f34eb) /* 0.336889853 */
#define costab26  DENMAD_F(0x25280c5e) /* 0.290284677 */
#define costab27  DENMAD_F(0x1f19f97b) /* 0.242980180 */
#define costab28  DENMAD_F(0x18f8b83c) /* 0.195090322 */
#define costab29  DENMAD_F(0x12c8106f) /* 0.146730474 */
#define costab30  DENMAD_F(0x0c8bd35e) /* 0.098017140 */
#define costab31  DENMAD_F(0x0647d97c) /* 0.049067674 */

  t0   = in[0]  + in[31];  t16  = MUL(in[0]  - in[31], costab1);
  t1   = in[15] + in[16];  t17  = MUL(in[15] - in[16], costab31);

  t41  = t16 + t17;
  t59  = MUL(t16 - t17, costab2);
  t33  = t0  + t1;
  t50  = MUL(t0  - t1,  costab2);

  t2   = in[7]  + in[24];  t18  = MUL(in[7]  - in[24], costab15);
  t3   = in[8]  + in[23];  t19  = MUL(in[8]  - in[23], costab17);

  t42  = t18 + t19;
  t60  = MUL(t18 - t19, costab30);
  t34  = t2  + t3;
  t51  = MUL(t2  - t3,  costab30);

  t4   = in[3]  + in[28];  t20  = MUL(in[3]  - in[28], costab7);
  t5   = in[12] + in[19];  t21  = MUL(in[12] - in[19], costab25);

  t43  = t20 + t21;
  t61  = MUL(t20 - t21, costab14);
  t35  = t4  + t5;
  t52  = MUL(t4  - t5,  costab14);

  t6   = in[4]  + in[27];  t22  = MUL(in[4]  - in[27], costab9);
  t7   = in[11] + in[20];  t23  = MUL(in[11] - in[20], costab23);

  t44  = t22 + t23;
  t62  = MUL(t22 - t23, costab18);
  t36  = t6  + t7;
  t53  = MUL(t6  - t7,  costab18);

  t8   = in[1]  + in[30];  t24  = MUL(in[1]  - in[30], costab3);
  t9   = in[14] + in[17];  t25  = MUL(in[14] - in[17], costab29);

  t45  = t24 + t25;
  t63  = MUL(t24 - t25, costab6);
  t37  = t8  + t9;
  t54  = MUL(t8  - t9,  costab6);

  t10  = in[6]  + in[25];  t26  = MUL(in[6]  - in[25], costab13);
  t11  = in[9]  + in[22];  t27  = MUL(in[9]  - in[22], costab19);

  t46  = t26 + t27;
  t64  = MUL(t26 - t27, costab26);
  t38  = t10 + t11;
  t55  = MUL(t10 - t11, costab26);

  t12  = in[2]  + in[29];  t28  = MUL(in[2]  - in[29], costab5);
  t13  = in[13] + in[18];  t29  = MUL(in[13] - in[18], costab27);

  t47  = t28 + t29;
  t65  = MUL(t28 - t29, costab10);
  t39  = t12 + t13;
  t56  = MUL(t12 - t13, costab10);

  t14  = in[5]  + in[26];  t30  = MUL(in[5]  - in[26], costab11);
  t15  = in[10] + in[21];  t31  = MUL(in[10] - in[21], costab21);

  t48  = t30 + t31;
  t66  = MUL(t30 - t31, costab22);
  t40  = t14 + t15;
  t57  = MUL(t14 - t15, costab22);

  t69  = t33 + t34;  t89  = MUL(t33 - t34, costab4);
  t70  = t35 + t36;  t90  = MUL(t35 - t36, costab28);
  t71  = t37 + t38;  t91  = MUL(t37 - t38, costab12);
  t72  = t39 + t40;  t92  = MUL(t39 - t40, costab20);
  t73  = t41 + t42;  t94  = MUL(t41 - t42, costab4);
  t74  = t43 + t44;  t95  = MUL(t43 - t44, costab28);
  t75  = t45 + t46;  t96  = MUL(t45 - t46, costab12);
  t76  = t47 + t48;  t97  = MUL(t47 - t48, costab20);

  t78  = t50 + t51;  t100 = MUL(t50 - t51, costab4);
  t79  = t52 + t53;  t101 = MUL(t52 - t53, costab28);
  t80  = t54 + t55;  t102 = MUL(t54 - t55, costab12);
  t81  = t56 + t57;  t103 = MUL(t56 - t57, costab20);

  t83  = t59 + t60;  t106 = MUL(t59 - t60, costab4);
  t84  = t61 + t62;  t107 = MUL(t61 - t62, costab28);
  t85  = t63 + t64;  t108 = MUL(t63 - t64, costab12);
  t86  = t65 + t66;  t109 = MUL(t65 - t66, costab20);

  t113 = t69  + t70;
  t114 = t71  + t72;

  /*  0 */ hi[15][slot] = SHIFT(t113 + t114);
  /* 16 */ lo[ 0][slot] = SHIFT(MUL(t113 - t114, costab16));

  t115 = t73  + t74;
  t116 = t75  + t76;

  t32  = t115 + t116;

  /*  1 */ hi[14][slot] = SHIFT(t32);

  t118 = t78  + t79;
  t119 = t80  + t81;

  t58  = t118 + t119;

  /*  2 */ hi[13][slot] = SHIFT(t58);

  t121 = t83  + t84;
  t122 = t85  + t86;

  t67  = t121 + t122;

  t49  = (t67 * 2) - t32;

  /*  3 */ hi[12][slot] = SHIFT(t49);

  t125 = t89  + t90;
  t126 = t91  + t92;

  t93  = t125 + t126;

  /*  4 */ hi[11][slot] = SHIFT(t93);

  t128 = t94  + t95;
  t129 = t96  + t97;

  t98  = t128 + t129;

  t68  = (t98 * 2) - t49;

  /*  5 */ hi[10][slot] = SHIFT(t68);

  t132 = t100 + t101;
  t133 = t102 + t103;

  t104 = t132 + t133;

  t82  = (t104 * 2) - t58;

  /*  6 */ hi[ 9][slot] = SHIFT(t82);

  t136 = t106 + t107;
  t137 = t108 + t109;

  t110 = t136 + t137;

  t87  = (t110 * 2) - t67;

  t77  = (t87 * 2) - t68;

  /*  7 */ hi[ 8][slot] = SHIFT(t77);

  t141 = MUL(t69 - t70, costab8);
  t142 = MUL(t71 - t72, costab24);
  t143 = t141 + t142;

  /*  8 */ hi[ 7][slot] = SHIFT(t143);
  /* 24 */ lo[ 8][slot] =
             SHIFT((MUL(t141 - t142, costab16) * 2) - t143);

  t144 = MUL(t73 - t74, costab8);
  t145 = MUL(t75 - t76, costab24);
  t146 = t144 + t145;

  t88  = (t146 * 2) - t77;

  /*  9 */ hi[ 6][slot] = SHIFT(t88);

  t148 = MUL(t78 - t79, costab8);
  t149 = MUL(t80 - t81, costab24);
  t150 = t148 + t149;

  t105 = (t150 * 2) - t82;

  /* 10 */ hi[ 5][slot] = SHIFT(t105);

  t152 = MUL(t83 - t84, costab8);
  t153 = MUL(t85 - t86, costab24);
  t154 = t152 + t153;

  t111 = (t154 * 2) - t87;

  t99  = (t111 * 2) - t88;

  /* 11 */ hi[ 4][slot] = SHIFT(t99);

  t157 = MUL(t89 - t90, costab8);
  t158 = MUL(t91 - t92, costab24);
  t159 = t157 + t158;

  t127 = (t159 * 2) - t93;

  /* 12 */ hi[ 3][slot] = SHIFT(t127);

  t160 = (MUL(t125 - t126, costab16) * 2) - t127;

  /* 20 */ lo[ 4][slot] = SHIFT(t160);
  /* 28 */ lo[12][slot] =
             SHIFT((((MUL(t157 - t158, costab16) * 2) - t159) * 2) - t160);

  t161 = MUL(t94 - t95, costab8);
  t162 = MUL(t96 - t97, costab24);
  t163 = t161 + t162;

  t130 = (t163 * 2) - t98;

  t112 = (t130 * 2) - t99;

  /* 13 */ hi[ 2][slot] = SHIFT(t112);

  t164 = (MUL(t128 - t129, costab16) * 2) - t130;

  t166 = MUL(t100 - t101, costab8);
  t167 = MUL(t102 - t103, costab24);
  t168 = t166 + t167;

  t134 = (t168 * 2) - t104;

  t120 = (t134 * 2) - t105;

  /* 14 */ hi[ 1][slot] = SHIFT(t120);

  t135 = (MUL(t118 - t119, costab16) * 2) - t120;

  /* 18 */ lo[ 2][slot] = SHIFT(t135);

  t169 = (MUL(t132 - t133, costab16) * 2) - t134;

  t151 = (t169 * 2) - t135;

  /* 22 */ lo[ 6][slot] = SHIFT(t151);

  t170 = (((MUL(t148 - t149, costab16) * 2) - t150) * 2) - t151;

  /* 26 */ lo[10][slot] = SHIFT(t170);
  /* 30 */ lo[14][slot] =
             SHIFT((((((MUL(t166 - t167, costab16) * 2) -
                       t168) * 2) - t169) * 2) - t170);

  t171 = MUL(t106 - t107, costab8);
  t172 = MUL(t108 - t109, costab24);
  t173 = t171 + t172;

  t138 = (t173 * 2) - t110;

  t123 = (t138 * 2) - t111;

  t139 = (MUL(t121 - t122, costab16) * 2) - t123;

  t117 = (t123 * 2) - t112;

  /* 15 */ hi[ 0][slot] = SHIFT(t117);

  t124 = (MUL(t115 - t116, costab16) * 2) - t117;

  /* 17 */ lo[ 1][slot] = SHIFT(t124);

  t131 = (t139 * 2) - t124;

  /* 19 */ lo[ 3][slot] = SHIFT(t131);

  t140 = (t164 * 2) - t131;

  /* 21 */ lo[ 5][slot] = SHIFT(t140);

  t174 = (MUL(t136 - t137, costab16) * 2) - t138;

  t155 = (t174 * 2) - t139;

  t147 = (t155 * 2) - t140;

  /* 23 */ lo[ 7][slot] = SHIFT(t147);

  t156 = (((MUL(t144 - t145, costab16) * 2) - t146) * 2) - t147;

  /* 25 */ lo[ 9][slot] = SHIFT(t156);

  t175 = (((MUL(t152 - t153, costab16) * 2) - t154) * 2) - t155;

  t165 = (t175 * 2) - t156;

  /* 27 */ lo[11][slot] = SHIFT(t165);

  t176 = (((((MUL(t161 - t162, costab16) * 2) -
             t163) * 2) - t164) * 2) - t165;

  /* 29 */ lo[13][slot] = SHIFT(t176);
  /* 31 */ lo[15][slot] =
             SHIFT((((((((MUL(t171 - t172, costab16) * 2) -
                         t173) * 2) - t174) * 2) - t175) * 2) - t176);

  /*
   * Totals:
   *  80 multiplies
   *  80 additions
   * 119 subtractions
   *  49 shifts (not counting SSO)
   */
}

# undef MUL
# undef SHIFT

#endif

/* third SSO shift and/or D[] optimization preshift */

# if defined(OPT_SSO)
#  if DENMAD_F_FRACBITS != 28
#   error "DENMAD_F_FRACBITS must be 28 to use OPT_SSO"
#  endif
#  define ML0(hi, lo, x, y)     ((lo)  = (x) * (y))
#  define MLA(hi, lo, x, y)     ((lo) += (x) * (y))
#  define MLN(hi, lo)           ((lo)  = -(lo))
#  define MLZ(hi, lo)           ((void) (hi), (den_mad_fixed_t) (lo))
#  define SHIFT(x)              ((x) >> 2)
#  define PRESHIFT(x)           ((DENMAD_F(x) + (1L << 13)) >> 14)
# else
#  define ML0(hi, lo, x, y)     DENMAD_F_ML0((hi), (lo), (x), (y))
#  define MLA(hi, lo, x, y)     DENMAD_F_MLA((hi), (lo), (x), (y))
#  define MLN(hi, lo)           DENMAD_F_MLN((hi), (lo))
#  define MLZ(hi, lo)           DENMAD_F_MLZ((hi), (lo))
#  define SHIFT(x)              (x)
#  if defined(DENMAD_F_SCALEBITS)
#   undef  DENMAD_F_SCALEBITS
#   define DENMAD_F_SCALEBITS      (DENMAD_F_FRACBITS - 12)
#   define PRESHIFT(x)          (DENMAD_F(x) >> 12)
#  else
#   define PRESHIFT(x)          DENMAD_F(x)
#  endif
# endif

/* ARMv5E and later have 32x16-bit multiplies, used with a 16-bit copy of
   the window (see synth_full() below) */
# if defined(FPM_ARM) && ARM_ARCH >= 5
#  define SYNTH_ARMV5E
# endif

# ifndef SYNTH_ARMV5E
static
den_mad_fixed_t const D[17][32] ICONST_ATTR MEM_ALIGN_ATTR = {
/*
 * libmad - MPEG audio decoder library
 * Copyright (C) 2000-2004 Underbit Technologies, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

/*
 * These are the coefficients for the subband synthesis window. This is a
 * reordered version of Table B.3 from ISO/IEC 11172-3.
 *
 * Every value is parameterized so that shift optimizations can be made at
 * compile-time. For example, every value can be right-shifted 12 bits to
 * minimize multiply instruction times without any loss of accuracy.
 */

  {  PRESHIFT(0x00000000) /*  0.000000000 */,   /*  0 */
    -PRESHIFT(0x0001d000) /* -0.000442505 */,
     PRESHIFT(0x000d5000) /*  0.003250122 */,
    -PRESHIFT(0x001cb000) /* -0.007003784 */,
     PRESHIFT(0x007f5000) /*  0.031082153 */,
    -PRESHIFT(0x01421000) /* -0.078628540 */,
     PRESHIFT(0x019ae000) /*  0.100311279 */,
    -PRESHIFT(0x09271000) /* -0.572036743 */,
     PRESHIFT(0x1251e000) /*  1.144989014 */,
     PRESHIFT(0x09271000) /*  0.572036743 */,
     PRESHIFT(0x019ae000) /*  0.100311279 */,
     PRESHIFT(0x01421000) /*  0.078628540 */,
     PRESHIFT(0x007f5000) /*  0.031082153 */,
     PRESHIFT(0x001cb000) /*  0.007003784 */,
     PRESHIFT(0x000d5000) /*  0.003250122 */,
     PRESHIFT(0x0001d000) /*  0.000442505 */,

     PRESHIFT(0x00000000) /*  0.000000000 */,
    -PRESHIFT(0x0001d000) /* -0.000442505 */,
     PRESHIFT(0x000d5000) /*  0.003250122 */,
    -PRESHIFT(0x001cb000) /* -0.007003784 */,
     PRESHIFT(0x007f5000) /*  0.031082153 */,
    -PRESHIFT(0x01421000) /* -0.078628540 */,
     PRESHIFT(0x019ae000) /*  0.100311279 */,
    -PRESHIFT(0x09271000) /* -0.572036743 */,
     PRESHIFT(0x1251e000) /*  1.144989014 */,
     PRESHIFT(0x09271000) /*  0.572036743 */,
     PRESHIFT(0x019ae000) /*  0.100311279 */,
     PRESHIFT(0x01421000) /*  0.078628540 */,
     PRESHIFT(0x007f5000) /*  0.031082153 */,
     PRESHIFT(0x001cb000) /*  0.007003784 */,
     PRESHIFT(0x000d5000) /*  0.003250122 */,
     PRESHIFT(0x0001d000) /*  0.000442505 */ },

  { -PRESHIFT(0x00001000) /* -0.000015259 */,   /*  1 */
    -PRESHIFT(0x0001f000) /* -0.000473022 */,
     PRESHIFT(0x000da000) /*  0.003326416 */,
    -PRESHIFT(0x00207000) /* -0.007919312 */,
     PRESHIFT(0x007d0000) /*  0.030517578 */,
    -PRESHIFT(0x0158d000) /* -0.084182739 */,
     PRESHIFT(0x01747000) /*  0.090927124 */,
    -PRESHIFT(0x099a8000) /* -0.600219727 */,
     PRESHIFT(0x124f0000) /*  1.144287109 */,
     PRESHIFT(0x08b38000) /*  0.543823242 */,
     PRESHIFT(0x01bde000) /*  0.108856201 */,
     PRESHIFT(0x012b4000) /*  0.073059082 */,
     PRESHIFT(0x0080f000) /*  0.031478882 */,
     PRESHIFT(0x00191000) /*  0.006118774 */,
     PRESHIFT(0x000d0000) /*  0.003173828 */,
     PRESHIFT(0x0001a000) /*  0.000396729 */,

    -PRESHIFT(0x00001000) /* -0.000015259 */,
    -PRESHIFT(0x0001f000) /* -0.000473022 */,
     PRESHIFT(0x000da000) /*  0.003326416 */,
    -PRESHIFT(0x00207000) /* -0.007919312 */,
     PRESHIFT(0x007d0000) /*  0.030517578 */,
    -PRESHIFT(0x0158d000) /* -0.084182739 */,
     PRESHIFT(0x01747000) /*  0.090927124 */,
    -PRESHIFT(0x099a8000) /* -0.600219727 */,
     PRESHIFT(0x124f0000) /*  1.144287109 */,
     PRESHIFT(0x08b38000) /*  0.543823242 */,
     PRESHIFT(0x01bde000) /*  0.108856201 */,
     PRESHIFT(0x012b4000) /*  0.073059082 */,
     PRESHIFT(0x0080f000) /*  0.031478882 */,
     PRESHIFT(0x00191000) /*  0.006118774 */,
     PRESHIFT(0x000d0000) /*  0.003173828 */,
     PRESHIFT(0x0001a000) /*  0.000396729 */ },

  { -PRESHIFT(0x00001000) /* -0.000015259 */,   /*  2 */
    -PRESHIFT(0x00023000) /* -0.000534058 */,
     PRESHIFT(0x000de000) /*  0.003387451 */,
    -PRESHIFT(0x00245000) /* -0.008865356 */,
     PRESHIFT(0x007a0000) /*  0.029785156 */,
    -PRESHIFT(0x016f7000) /* -0.089706421 */,
     PRESHIFT(0x014a8000) /*  0.080688477 */,
    -PRESHIFT(0x0a0d8000) /* -0.628295898 */,
     PRESHIFT(0x12468000) /*  1.142211914 */,
     PRESHIFT(0x083ff000) /*  0.515609741 */,
     PRESHIFT(0x01dd8000) /*  0.116577148 */,
     PRESHIFT(0x01149000) /*  0.067520142 */,
     PRESHIFT(0x00820000) /*  0.031738281 */,
     PRESHIFT(0x0015b000) /*  0.005294800 */,
     PRESHIFT(0x000ca000) /*  0.003082275 */,
     PRESHIFT(0x00018000) /*  0.000366211 */,

    -PRESHIFT(0x00001000) /* -0.000015259 */,
    -PRESHIFT(0x00023000) /* -0.000534058 */,
     PRESHIFT(0x000de000) /*  0.003387451 */,
    -PRESHIFT(0x00245000) /* -0.008865356 */,
     PRESHIFT(0x007a0000) /*  0.029785156 */,
    -PRESHIFT(0x016f7000) /* -0.089706421 */,
     PRESHIFT(0x014a8000) /*  0.080688477 */,
    -PRESHIFT(0x0a0d8000) /* -0.628295898 */,
     PRESHIFT(0x12468000) /*  1.142211914 */,
     PRESHIFT(0x083ff000) /*  0.515609741 */,
     PRESHIFT(0x01dd8000) /*  0.116577148 */,
     PRESHIFT(0x01149000) /*  0.067520142 */,
     PRESHIFT(0x00820000) /*  0.031738281 */,
     PRESHIFT(0x0015b000) /*  0.005294800 */,
     PRESHIFT(0x000ca000) /*  0.003082275 */,
     PRESHIFT(0x00018000) /*  0.000366211 */ },

  { -PRESHIFT(0x00001000) /* -0.000015259 */,   /*  3 */
    -PRESHIFT(0x00026000) /* -0.000579834 */,
     PRESHIFT(0x000e1000) /*  0.003433228 */,
    -PRESHIFT(0x00285000) /* -0.009841919 */,
     PRESHIFT(0x00765000) /*  0.028884888 */,
    -PRESHIFT(0x0185d000) /* -0.095169067 */,
     PRESHIFT(0x011d1000) /*  0.069595337 */,
    -PRESHIFT(0x0a7fe000) /* -0.656219482 */,
     PRESHIFT(0x12386000) /*  1.138763428 */,
     PRESHIFT(0x07ccb000) /*  0.487472534 */,
     PRESHIFT(0x01f9c000) /*  0.123474121 */,
     PRESHIFT(0x00fdf000) /*  0.061996460 */,
     PRESHIFT(0x00827000) /*  0.031845093 */,
     PRESHIFT(0x00126000) /*  0.004486084 */,
     PRESHIFT(0x000c4000) /*  0.002990723 */,
     PRESHIFT(0x00015000) /*  0.000320435 */,

    -PRESHIFT(0x00001000) /* -0.000015259 */,
    -PRESHIFT(0x00026000) /* -0.000579834 */,
     PRESHIFT(0x000e1000) /*  0.003433228 */,
    -PRESHIFT(0x00285000) /* -0.009841919 */,
     PRESHIFT(0x00765000) /*  0.028884888 */,
    -PRESHIFT(0x0185d000) /* -0.095169067 */,
     PRESHIFT(0x011d1000) /*  0.069595337 */,
    -PRESHIFT(0x0a7fe000) /* -0.656219482 */,
     PRESHIFT(0x12386000) /*  1.138763428 */,
     PRESHIFT(0x07ccb000) /*  0.487472534 */,
     PRESHIFT(0x01f9c000) /*  0.123474121 */,
     PRESHIFT(0x00fdf000) /*  0.061996460 */,
     PRESHIFT(0x00827000) /*  0.031845093 */,
     PRESHIFT(0x00126000) /*  0.004486084 */,
     PRESHIFT(0x000c4000) /*  0.002990723 */,
     PRESHIFT(0x00015000) /*  0.000320435 */ },

  { -PRESHIFT(0x00001000) /* -0.000015259 */,   /*  4 */
    -PRESHIFT(0x00029000) /* -0.000625610 */,
     PRESHIFT(0x000e3000) /*  0.003463745 */,
    -PRESHIFT(0x002c7000) /* -0.010848999 */,
     PRESHIFT(0x0071e000) /*  0.027801514 */,
    -PRESHIFT(0x019bd000) /* -0.100540161 */,
     PRESHIFT(0x00ec0000) /*  0.057617187 */,
    -PRESHIFT(0x0af15000) /* -0.683914185 */,
     PRESHIFT(0x12249000) /*  1.133926392 */,
     PRESHIFT(0x075a0000) /*  0.459472656 */,
     PRESHIFT(0x0212c000) /*  0.129577637 */,
     PRESHIFT(0x00e79000) /*  0.056533813 */,
     PRESHIFT(0x00825000) /*  0.031814575 */,
     PRESHIFT(0x000f4000) /*  0.003723145 */,
     PRESHIFT(0x000be000) /*  0.002899170 */,
     PRESHIFT(0x00013000) /*  0.000289917 */,

    -PRESHIFT(0x00001000) /* -0.000015259 */,
    -PRESHIFT(0x00029000) /* -0.000625610 */,
     PRESHIFT(0x000e3000) /*  0.003463745 */,
    -PRESHIFT(0x002c7000) /* -0.010848999 */,
     PRESHIFT(0x0071e000) /*  0.027801514 */,
    -PRESHIFT(0x019bd000) /* -0.100540161 */,
     PRESHIFT(0x00ec0000) /*  0.057617187 */,
    -PRESHIFT(0x0af15000) /* -0.683914185 */,
     PRESHIFT(0x12249000) /*  1.133926392 */,
     PRESHIFT(0x075a0000) /*  0.459472656 */,
     PRESHIFT(0x0212c000) /*  0.129577637 */,
     PRESHIFT(0x00e79000) /*  0.056533813 */,
     PRESHIFT(0x00825000) /*  0.031814575 */,
     PRESHIFT(0x000f4000) /*  0.003723145 */,
     PRESHIFT(0x000be000) /*  0.002899170 */,
     PRESHIFT(0x00013000) /*  0.000289917 */ },

  { -PRESHIFT(0x00001000) /* -0.000015259 */,   /*  5 */
    -PRESHIFT(0x0002d000) /* -0.000686646 */,
     PRESHIFT(0x000e4000) /*  0.003479004 */,
    -PRESHIFT(0x0030b000) /* -0.011886597 */,
     PRESHIFT(0x006cb000) /*  0.026535034 */,
    -PRESHIFT(0x01b17000) /* -0.105819702 */,
     PRESHIFT(0x00b77000) /*  0.044784546 */,
    -PRESHIFT(0x0b619000) /* -0.711318970 */,
     PRESHIFT(0x120b4000) /*  1.127746582 */,
     PRESHIFT(0x06e81000) /*  0.431655884 */,
     PRESHIFT(0x02288000) /*  0.134887695 */,
     PRESHIFT(0x00d17000) /*  0.051132202 */,
     PRESHIFT(0x0081b000) /*  0.031661987 */,
     PRESHIFT(0x000c5000) /*  0.003005981 */,
     PRESHIFT(0x000b7000) /*  0.002792358 */,
     PRESHIFT(0x00011000) /*  0.000259399 */,

    -PRESHIFT(0x00001000) /* -0.000015259 */,
    -PRESHIFT(0x0002d000) /* -0.000686646 */,
     PRESHIFT(0x000e4000) /*  0.003479004 */,
    -PRESHIFT(0x0030b000) /* -0.011886597 */,
     PRESHIFT(0x006cb000) /*  0.026535034 */,
    -PRESHIFT(0x01b17000) /* -0.105819702 */,
     PRESHIFT(0x00b77000) /*  0.044784546 */,
    -PRESHIFT(0x0b619000) /* -0.711318970 */,
     PRESHIFT(0x120b4000) /*  1.127746582 */,
     PRESHIFT(0x06e81000) /*  0.431655884 */,
     PRESHIFT(0x02288000) /*  0.134887695 */,
     PRESHIFT(0x00d17000) /*  0.051132202 */,
     PRESHIFT(0x0081b000) /*  0.031661987 */,
     PRESHIFT(0x000c5000) /*  0.003005981 */,
     PRESHIFT(0x000b7000) /*  0.002792358 */,
     PRESHIFT(0x00011000) /*  0.000259399 */ },

  { -PRESHIFT(0x00001000) /* -0.000015259 */,   /*  6 */
    -PRESHIFT(0x00031000) /* -0.000747681 */,
     PRESHIFT(0x000e4000) /*  0.003479004 */,
    -PRESHIFT(0x00350000) /* -0.012939453 */,
     PRESHIFT(0x0066c000) /*  0.025085449 */,
    -PRESHIFT(0x01c67000) /* -0.110946655 */,
     PRESHIFT(0x007f5000) /*  0.031082153 */,
    -PRESHIFT(0x0bd06000) /* -0.738372803 */,
     PRESHIFT(0x11ec7000) /*  1.120223999 */,
     PRESHIFT(0x06772000) /*  0.404083252 */,
     PRESHIFT(0x023b3000) /*  0.139450073 */,
     PRESHIFT(0x00bbc000) /*  0.045837402 */,
     PRESHIFT(0x00809000) /*  0.031387329 */,
     PRESHIFT(0x00099000) /*  0.002334595 */,
     PRESHIFT(0x000b0000) /*  0.002685547 */,
     PRESHIFT(0x00010000) /*  0.000244141 */,

    -PRESHIFT(0x00001000) /* -0.000015259 */,
    -PRESHIFT(0x00031000) /* -0.000747681 */,
     PRESHIFT(0x000e4000) /*  0.003479004 */,
    -PRESHIFT(0x00350000) /* -0.012939453 */,
     PRESHIFT(0x0066c000) /*  0.025085449 */,
    -PRESHIFT(0x01c67000) /* -0.110946655 */,
     PRESHIFT(0x007f5000) /*  0.031082153 */,
    -PRESHIFT(0x0bd06000) /* -0.738372803 */,
     PRESHIFT(0x11ec7000) /*  1.120223999 */,
     PRESHIFT(0x06772000) /*  0.404083252 */,
     PRESHIFT(0x023b3000) /*  0.139450073 */,
     PRESHIFT(0x00bbc000) /*  0.045837402 */,
     PRESHIFT(0x00809000) /*  0.031387329 */,
     PRESHIFT(0x00099000) /*  0.002334595 */,
     PRESHIFT(0x000b0000) /*  0.002685547 */,
     PRESHIFT(0x00010000) /*  0.000244141 */ },

  { -PRESHIFT(0x00002000) /* -0.000030518 */,   /*  7 */
    -PRESHIFT(0x00035000) /* -0.000808716 */,
     PRESHIFT(0x000e3000) /*  0.003463745 */,
    -PRESHIFT(0x00397000) /* -0.014022827 */,
     PRESHIFT(0x005ff000) /*  0.023422241 */,
    -PRESHIFT(0x01dad000) /* -0.115921021 */,
     PRESHIFT(0x0043a000) /*  0.016510010 */,
    -PRESHIFT(0x0c3d9000) /* -0.765029907 */,
     PRESHIFT(0x11c83000) /*  1.111373901 */,
     PRESHIFT(0x06076000) /*  0.376800537 */,
     PRESHIFT(0x024ad000) /*  0.143264771 */,
     PRESHIFT(0x00a67000) /*  0.040634155 */,
     PRESHIFT(0x007f0000) /*  0.031005859 */,
     PRESHIFT(0x0006f000) /*  0.001693726 */,
     PRESHIFT(0x000a9000) /*  0.002578735 */,
     PRESHIFT(0x0000e000) /*  0.000213623 */,

    -PRESHIFT(0x00002000) /* -0.000030518 */,
    -PRESHIFT(0x00035000) /* -0.000808716 */,
     PRESHIFT(0x000e3000) /*  0.003463745 */,
    -PRESHIFT(0x00397000) /* -0.014022827 */,
     PRESHIFT(0x005ff000) /*  0.023422241 */,
    -PRESHIFT(0x01dad000) /* -0.115921021 */,
     PRESHIFT(0x0043a000) /*  0.016510010 */,
    -PRESHIFT(0x0c3d9000) /* -0.765029907 */,
     PRESHIFT(0x11c83000) /*  1.111373901 */,
     PRESHIFT(0x06076000) /*  0.376800537 */,
     PRESHIFT(0x024ad000) /*  0.143264771 */,
     PRESHIFT(0x00a67000) /*  0.040634155 */,
     PRESHIFT(0x007f0000) /*  0.031005859 */,
     PRESHIFT(0x0006f000) /*  0.001693726 */,
     PRESHIFT(0x000a9000) /*  0.002578735 */,
     PRESHIFT(0x0000e000) /*  0.000213623 */ },

  { -PRESHIFT(0x00002000) /* -0.000030518 */,   /*  8 */
    -PRESHIFT(0x0003a000) /* -0.000885010 */,
     PRESHIFT(0x000e0000) /*  0.003417969 */,
    -PRESHIFT(0x003df000) /* -0.015121460 */,
     PRESHIFT(0x00586000) /*  0.021575928 */,
    -PRESHIFT(0x01ee6000) /* -0.120697021 */,
     PRESHIFT(0x00046000) /*  0.001068115 */,
    -PRESHIFT(0x0ca8d000) /* -0.791213989 */,
     PRESHIFT(0x119e9000) /*  1.101211548 */,
     PRESHIFT(0x05991000) /*  0.349868774 */,
     PRESHIFT(0x02578000) /*  0.146362305 */,
     PRESHIFT(0x0091a000) /*  0.035552979 */,
     PRESHIFT(0x007d1000) /*  0.030532837 */,
     PRESHIFT(0x00048000) /*  0.001098633 */,
     PRESHIFT(0x000a1000) /*  0.002456665 */,
     PRESHIFT(0x0000d000) /*  0.000198364 */,

    -PRESHIFT(0x00002000) /* -0.000030518 */,
    -PRESHIFT(0x0003a000) /* -0.000885010 */,
     PRESHIFT(0x000e0000) /*  0.003417969 */,
    -PRESHIFT(0x003df000) /* -0.015121460 */,
     PRESHIFT(0x00586000) /*  0.021575928 */,
    -PRESHIFT(0x01ee6000) /* -0.120697021 */,
     PRESHIFT(0x00046000) /*  0.001068115 */,
    -PRESHIFT(0x0ca8d000) /* -0.791213989 */,
     PRESHIFT(0x119e9000) /*  1.101211548 */,
     PRESHIFT(0x05991000) /*  0.349868774 */,
     PRESHIFT(0x02578000) /*  0.146362305 */,
     PRESHIFT(0x0091a000) /*  0.035552979 */,
     PRESHIFT(0x007d1000) /*  0.030532837 */,
     PRESHIFT(0x00048000) /*  0.001098633 */,
     PRESHIFT(0x000a1000) /*  0.002456665 */,
     PRESHIFT(0x0000d000) /*  0.000198364 */ },

  { -PRESHIFT(0x00002000) /* -0.000030518 */,   /*  9 */
    -PRESHIFT(0x0003f000) /* -0.000961304 */,
     PRESHIFT(0x000dd000) /*  0.003372192 */,
    -PRESHIFT(0x00428000) /* -0.016235352 */,
     PRESHIFT(0x00500000) /*  0.019531250 */,
    -PRESHIFT(0x02011000) /* -0.125259399 */,
    -PRESHIFT(0x003e6000) /* -0.015228271 */,
    -PRESHIFT(0x0d11e000) /* -0.816864014 */,
     PRESHIFT(0x116fc000) /*  1.089782715 */,
     PRESHIFT(0x052c5000) /*  0.323318481 */,
     PRESHIFT(0x02616000) /*  0.148773193 */,
     PRESHIFT(0x007d6000) /*  0.030609131 */,
     PRESHIFT(0x007aa000) /*  0.029937744 */,
     PRESHIFT(0x00024000) /*  0.000549316 */,
     PRESHIFT(0x0009a000) /*  0.002349854 */,
     PRESHIFT(0x0000b000) /*  0.000167847 */,

    -PRESHIFT(0x00002000) /* -0.000030518 */,
    -PRESHIFT(0x0003f000) /* -0.000961304 */,
     PRESHIFT(0x000dd000) /*  0.003372192 */,
    -PRESHIFT(0x00428000) /* -0.016235352 */,
     PRESHIFT(0x00500000) /*  0.019531250 */,
    -PRESHIFT(0x02011000) /* -0.125259399 */,
    -PRESHIFT(0x003e6000) /* -0.015228271 */,
    -PRESHIFT(0x0d11e000) /* -0.816864014 */,
     PRESHIFT(0x116fc000) /*  1.089782715 */,
     PRESHIFT(0x052c5000) /*  0.323318481 */,
     PRESHIFT(0x02616000) /*  0.148773193 */,
     PRESHIFT(0x007d6000) /*  0.030609131 */,
     PRESHIFT(0x007aa000) /*  0.029937744 */,
     PRESHIFT(0x00024000) /*  0.000549316 */,
     PRESHIFT(0x0009a000) /*  0.002349854 */,
     PRESHIFT(0x0000b000) /*  0.000167847 */ },

  { -PRESHIFT(0x00002000) /* -0.000030518 */,   /* 10 */
    -PRESHIFT(0x00044000) /* -0.001037598 */,
     PRESHIFT(0x000d7000) /*  0.003280640 */,
    -PRESHIFT(0x00471000) /* -0.017349243 */,
     PRESHIFT(0x0046b000) /*  0.017257690 */,
    -PRESHIFT(0x0212b000) /* -0.129562378 */,
    -PRESHIFT(0x0084a000) /* -0.032379150 */,
    -PRESHIFT(0x0d78a000) /* -0.841949463 */,
     PRESHIFT(0x113be000) /*  1.077117920 */,
     PRESHIFT(0x04c16000) /*  0.297210693 */,
     PRESHIFT(0x02687000) /*  0.150497437 */,
     PRESHIFT(0x0069c000) /*  0.025817871 */,
     PRESHIFT(0x0077f000) /*  0.029281616 */,
     PRESHIFT(0x00002000) /*  0.000030518 */,
     PRESHIFT(0x00093000) /*  0.002243042 */,
     PRESHIFT(0x0000a000) /*  0.000152588 */,

    -PRESHIFT(0x00002000) /* -0.000030518 */,
    -PRESHIFT(0x00044000) /* -0.001037598 */,
     PRESHIFT(0x000d7000) /*  0.003280640 */,
    -PRESHIFT(0x00471000) /* -0.017349243 */,
     PRESHIFT(0x0046b000) /*  0.017257690 */,
    -PRESHIFT(0x0212b000) /* -0.129562378 */,
    -PRESHIFT(0x0084a000) /* -0.032379150 */,
    -PRESHIFT(0x0d78a000) /* -0.841949463 */,
     PRESHIFT(0x113be000) /*  1.077117920 */,
     PRESHIFT(0x04c16000) /*  0.297210693 */,
     PRESHIFT(0x02687000) /*  0.150497437 */,
     PRESHIFT(0x0069c000) /*  0.025817871 */,
     PRESHIFT(0x0077f000) /*  0.029281616 */,
     PRESHIFT(0x00002000) /*  0.000030518 */,
     PRESHIFT(0x00093000) /*  0.002243042 */,
     PRESHIFT(0x0000a000) /*  0.000152588 */ },

  { -PRESHIFT(0x00003000) /* -0.000045776 */,   /* 11 */
    -PRESHIFT(0x00049000) /* -0.001113892 */,
     PRESHIFT(0x000d0000) /*  0.003173828 */,
    -PRESHIFT(0x004ba000) /* -0.018463135 */,
     PRESHIFT(0x003ca000) /*  0.014801025 */,
    -PRESHIFT(0x02233000) /* -0.133590698 */,
    -PRESHIFT(0x00ce4000) /* -0.050354004 */,
    -PRESHIFT(0x0ddca000) /* -0.866363525 */,
     PRESHIFT(0x1102f000) /*  1.063217163 */,
     PRESHIFT(0x04587000) /*  0.271591187 */,
     PRESHIFT(0x026cf000) /*  0.151596069 */,
     PRESHIFT(0x0056c000) /*  0.021179199 */,
     PRESHIFT(0x0074e000) /*  0.028533936 */,
    -PRESHIFT(0x0001d000) /* -0.000442505 */,
     PRESHIFT(0x0008b000) /*  0.002120972 */,
     PRESHIFT(0x00009000) /*  0.000137329 */,

    -PRESHIFT(0x00003000) /* -0.000045776 */,
    -PRESHIFT(0x00049000) /* -0.001113892 */,
     PRESHIFT(0x000d0000) /*  0.003173828 */,
    -PRESHIFT(0x004ba000) /* -0.018463135 */,
     PRESHIFT(0x003ca000) /*  0.014801025 */,
    -PRESHIFT(0x02233000) /* -0.133590698 */,
    -PRESHIFT(0x00ce4000) /* -0.050354004 */,
    -PRESHIFT(0x0ddca000) /* -0.866363525 */,
     PRESHIFT(0x1102f000) /*  1.063217163 */,
     PRESHIFT(0x04587000) /*  0.271591187 */,
     PRESHIFT(0x026cf000) /*  0.151596069 */,
     PRESHIFT(0x0056c000) /*  0.021179199 */,
     PRESHIFT(0x0074e000) /*  0.028533936 */,
    -PRESHIFT(0x0001d000) /* -0.000442505 */,
     PRESHIFT(0x0008b000) /*  0.002120972 */,
     PRESHIFT(0x00009000) /*  0.000137329 */ },

  { -PRESHIFT(0x00003000) /* -0.000045776 */,   /* 12 */
    -PRESHIFT(0x0004f000) /* -0.001205444 */,
     PRESHIFT(0x000c8000) /*  0.003051758 */,
    -PRESHIFT(0x00503000) /* -0.019577026 */,
     PRESHIFT(0x0031a000) /*  0.012115479 */,
    -PRESHIFT(0x02326000) /* -0.137298584 */,
    -PRESHIFT(0x011b5000) /* -0.069168091 */,
    -PRESHIFT(0x0e3dd000) /* -0.890090942 */,
     PRESHIFT(0x10c54000) /*  1.048156738 */,
     PRESHIFT(0x03f1b000) /*  0.246505737 */,
     PRESHIFT(0x026ee000) /*  0.152069092 */,
     PRESHIFT(0x00447000) /*  0.016708374 */,
     PRESHIFT(0x00719000) /*  0.027725220 */,
    -PRESHIFT(0x00039000) /* -0.000869751 */,
     PRESHIFT(0x00084000) /*  0.002014160 */,
     PRESHIFT(0x00008000) /*  0.000122070 */,

    -PRESHIFT(0x00003000) /* -0.000045776 */,
    -PRESHIFT(0x0004f000) /* -0.001205444 */,
     PRESHIFT(0x000c8000) /*  0.003051758 */,
    -PRESHIFT(0x00503000) /* -0.019577026 */,
     PRESHIFT(0x0031a000) /*  0.012115479 */,
    -PRESHIFT(0x02326000) /* -0.137298584 */,
    -PRESHIFT(0x011b5000) /* -0.069168091 */,
    -PRESHIFT(0x0e3dd000) /* -0.890090942 */,
     PRESHIFT(0x10c54000) /*  1.048156738 */,
     PRESHIFT(0x03f1b000) /*  0.246505737 */,
     PRESHIFT(0x026ee000) /*  0.152069092 */,
     PRESHIFT(0x00447000) /*  0.016708374 */,
     PRESHIFT(0x00719000) /*  0.027725220 */,
    -PRESHIFT(0x00039000) /* -0.000869751 */,
     PRESHIFT(0x00084000) /*  0.002014160 */,
     PRESHIFT(0x00008000) /*  0.000122070 */ },

  { -PRESHIFT(0x00004000) /* -0.000061035 */,   /* 13 */
    -PRESHIFT(0x00055000) /* -0.001296997 */,
     PRESHIFT(0x000bd000) /*  0.002883911 */,
    -PRESHIFT(0x0054c000) /* -0.020690918 */,
     PRESHIFT(0x0025d000) /*  0.009231567 */,
    -PRESHIFT(0x02403000) /* -0.140670776 */,
    -PRESHIFT(0x016ba000) /* -0.088775635 */,
    -PRESHIFT(0x0e9be000) /* -0.913055420 */,
     PRESHIFT(0x1082d000) /*  1.031936646 */,
     PRESHIFT(0x038d4000) /*  0.221984863 */,
     PRESHIFT(0x026e7000) /*  0.151962280 */,
     PRESHIFT(0x0032e000) /*  0.012420654 */,
     PRESHIFT(0x006df000) /*  0.026840210 */,
    -PRESHIFT(0x00053000) /* -0.001266479 */,
     PRESHIFT(0x0007d000) /*  0.001907349 */,
     PRESHIFT(0x00007000) /*  0.000106812 */,

    -PRESHIFT(0x00004000) /* -0.000061035 */,
    -PRESHIFT(0x00055000) /* -0.001296997 */,
     PRESHIFT(0x000bd000) /*  0.002883911 */,
    -PRESHIFT(0x0054c000) /* -0.020690918 */,
     PRESHIFT(0x0025d000) /*  0.009231567 */,
    -PRESHIFT(0x02403000) /* -0.140670776 */,
    -PRESHIFT(0x016ba000) /* -0.088775635 */,
    -PRESHIFT(0x0e9be000) /* -0.913055420 */,
     PRESHIFT(0x1082d000) /*  1.031936646 */,
     PRESHIFT(0x038d4000) /*  0.221984863 */,
     PRESHIFT(0x026e7000) /*  0.151962280 */,
     PRESHIFT(0x0032e000) /*  0.012420654 */,
     PRESHIFT(0x006df000) /*  0.026840210 */,
    -PRESHIFT(0x00053000) /* -0.001266479 */,
     PRESHIFT(0x0007d000) /*  0.001907349 */,
     PRESHIFT(0x00007000) /*  0.000106812 */ },

  { -PRESHIFT(0x00004000) /* -0.000061035 */,   /* 14 */
    -PRESHIFT(0x0005b000) /* -0.001388550 */,
     PRESHIFT(0x000b1000) /*  0.002700806 */,
    -PRESHIFT(0x00594000) /* -0.021789551 */,
     PRESHIFT(0x00192000) /*  0.006134033 */,
    -PRESHIFT(0x024c8000) /* -0.143676758 */,
    -PRESHIFT(0x01bf2000) /* -0.109161377 */,
    -PRESHIFT(0x0ef69000) /* -0.935195923 */,
     PRESHIFT(0x103be000) /*  1.014617920 */,
     PRESHIFT(0x032b4000) /*  0.198059082 */,
     PRESHIFT(0x026bc000) /*  0.151306152 */,
     PRESHIFT(0x00221000) /*  0.008316040 */,
     PRESHIFT(0x006a2000) /*  0.025909424 */,
    -PRESHIFT(0x0006a000) /* -0.001617432 */,
     PRESHIFT(0x00075000) /*  0.001785278 */,
     PRESHIFT(0x00007000) /*  0.000106812 */,

    -PRESHIFT(0x00004000) /* -0.000061035 */,
    -PRESHIFT(0x0005b000) /* -0.001388550 */,
     PRESHIFT(0x000b1000) /*  0.002700806 */,
    -PRESHIFT(0x00594000) /* -0.021789551 */,
     PRESHIFT(0x00192000) /*  0.006134033 */,
    -PRESHIFT(0x024c8000) /* -0.143676758 */,
    -PRESHIFT(0x01bf2000) /* -0.109161377 */,
    -PRESHIFT(0x0ef69000) /* -0.935195923 */,
     PRESHIFT(0x103be000) /*  1.014617920 */,
     PRESHIFT(0x032b4000) /*  0.198059082 */,
     PRESHIFT(0x026bc000) /*  0.151306152 */,
     PRESHIFT(0x00221000) /*  0.008316040 */,
     PRESHIFT(0x006a2000) /*  0.025909424 */,
    -PRESHIFT(0x0006a000) /* -0.001617432 */,
     PRESHIFT(0x00075000) /*  0.001785278 */,
     PRESHIFT(0x00007000) /*  0.000106812 */ },

  { -PRESHIFT(0x00005000) /* -0.000076294 */,   /* 15 */
    -PRESHIFT(0x00061000) /* -0.001480103 */,
     PRESHIFT(0x000a3000) /*  0.002487183 */,
    -PRESHIFT(0x005da000) /* -0.022857666 */,
     PRESHIFT(0x000b9000) /*  0.002822876 */,
    -PRESHIFT(0x02571000) /* -0.146255493 */,
    -PRESHIFT(0x0215c000) /* -0.130310059 */,
    -PRESHIFT(0x0f4dc000) /* -0.956481934 */,
     PRESHIFT(0x0ff0a000) /*  0.996246338 */,
     PRESHIFT(0x02cbf000) /*  0.174789429 */,
     PRESHIFT(0x0266e000) /*  0.150115967 */,
     PRESHIFT(0x00120000) /*  0.004394531 */,
     PRESHIFT(0x00662000) /*  0.024932861 */,
    -PRESHIFT(0x0007f000) /* -0.001937866 */,
     PRESHIFT(0x0006f000) /*  0.001693726 */,
     PRESHIFT(0x00006000) /*  0.000091553 */,

    -PRESHIFT(0x00005000) /* -0.000076294 */,
    -PRESHIFT(0x00061000) /* -0.001480103 */,
     PRESHIFT(0x000a3000) /*  0.002487183 */,
    -PRESHIFT(0x005da000) /* -0.022857666 */,
     PRESHIFT(0x000b9000) /*  0.002822876 */,
    -PRESHIFT(0x02571000) /* -0.146255493 */,
    -PRESHIFT(0x0215c000) /* -0.130310059 */,
    -PRESHIFT(0x0f4dc000) /* -0.956481934 */,
     PRESHIFT(0x0ff0a000) /*  0.996246338 */,
     PRESHIFT(0x02cbf000) /*  0.174789429 */,
     PRESHIFT(0x0266e000) /*  0.150115967 */,
     PRESHIFT(0x00120000) /*  0.004394531 */,
     PRESHIFT(0x00662000) /*  0.024932861 */,
    -PRESHIFT(0x0007f000) /* -0.001937866 */,
     PRESHIFT(0x0006f000) /*  0.001693726 */,
     PRESHIFT(0x00006000) /*  0.000091553 */ },

  { -PRESHIFT(0x00005000) /* -0.000076294 */,   /* 16 */
    -PRESHIFT(0x00068000) /* -0.001586914 */,
     PRESHIFT(0x00092000) /*  0.002227783 */,
    -PRESHIFT(0x0061f000) /* -0.023910522 */,
    -PRESHIFT(0x0002d000) /* -0.000686646 */,
    -PRESHIFT(0x025ff000) /* -0.148422241 */,
    -PRESHIFT(0x026f7000) /* -0.152206421 */,
    -PRESHIFT(0x0fa13000) /* -0.976852417 */,
     PRESHIFT(0x0fa13000) /*  0.976852417 */,
     PRESHIFT(0x026f7000) /*  0.152206421 */,
     PRESHIFT(0x025ff000) /*  0.148422241 */,
     PRESHIFT(0x0002d000) /*  0.000686646 */,
     PRESHIFT(0x0061f000) /*  0.023910522 */,
    -PRESHIFT(0x00092000) /* -0.002227783 */,
     PRESHIFT(0x00068000) /*  0.001586914 */,
     PRESHIFT(0x00005000) /*  0.000076294 */,

    -PRESHIFT(0x00005000) /* -0.000076294 */,
    -PRESHIFT(0x00068000) /* -0.001586914 */,
     PRESHIFT(0x00092000) /*  0.002227783 */,
    -PRESHIFT(0x0061f000) /* -0.023910522 */,
    -PRESHIFT(0x0002d000) /* -0.000686646 */,
    -PRESHIFT(0x025ff000) /* -0.148422241 */,
    -PRESHIFT(0x026f7000) /* -0.152206421 */,
    -PRESHIFT(0x0fa13000) /* -0.976852417 */,
     PRESHIFT(0x0fa13000) /*  0.976852417 */,
     PRESHIFT(0x026f7000) /*  0.152206421 */,
     PRESHIFT(0x025ff000) /*  0.148422241 */,
     PRESHIFT(0x0002d000) /*  0.000686646 */,
     PRESHIFT(0x0061f000) /*  0.023910522 */,
    -PRESHIFT(0x00092000) /* -0.002227783 */,
     PRESHIFT(0x00068000) /*  0.001586914 */,
     PRESHIFT(0x00005000) /*  0.000076294 */ }

};
# endif

/*
 * NAME:        synth->full()
 * DESCRIPTION: perform full frequency PCM synthesis
 */
/* optimised version of synth_full */
# ifdef FPM_COLDFIRE_EMAC

#define SYNTH_EMAC1(res, f1, pD) \
    asm volatile( \
    "movem.l (%0), %%d0-%%d7               \n\t" \
    "move.l (%1), %%a5                     \n\t" \
    "mac.l %%d0, %%a5, 56(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d1, %%a5, 48(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d2, %%a5, 40(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d3, %%a5, 32(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d4, %%a5, 24(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d5, %%a5, 16(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d6, %%a5,  8(%1), %%a5, %%acc0\n\t" \
    "mac.l %%d7, %%a5,               %%acc0\n\t" \
    : \
    : "a" (*f1), "a" (*pD) \
    : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "a5"); \
    asm volatile ( \
    "movclr.l %%acc0, %0                   \n\t" \
    : "=d" (res));
    
#define SYNTH_EMAC2(res, f1, f2, pD) \
    asm volatile( \
    "movem.l (%0), %%d0-%%d7                \n\t" \
    "move.l 4(%1), %%a5                     \n\t" \
    "msac.l %%d0, %%a5, 60(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d1, %%a5, 52(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d2, %%a5, 44(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d3, %%a5, 36(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d4, %%a5, 28(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d5, %%a5, 20(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d6, %%a5, 12(%1), %%a5, %%acc0\n\t" \
    "msac.l %%d7, %%a5,   (%1), %%a5, %%acc0\n\t" \
    "movem.l (%2), %%d0-%%d7                \n\t" \
    "mac.l  %%d0, %%a5, 56(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d1, %%a5, 48(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d2, %%a5, 40(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d3, %%a5, 32(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d4, %%a5, 24(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d5, %%a5, 16(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d6, %%a5,  8(%1), %%a5, %%acc0\n\t" \
    "mac.l  %%d7, %%a5,               %%acc0\n\t" \
    : \
    : "a" (*f1), "a" (*pD), "a" (*f2) \
    : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "a5", "memory"); \
    asm volatile ( \
    "movclr.l %%acc0, %0                    \n\t" \
    : "=d" (res));
    
#define SYNTH_EMAC_ODD_SBSAMPLE(f1, f2, pD1, pD2, res1, res2) \
    asm volatile ( \
    "movem.l (%0), %%d0-%%d7                 \n\t" \
    "move.l 4(%2), %%a5                      \n\t" \
    "msac.l %%d0, %%a5,  60(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d1, %%a5,  52(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d2, %%a5,  44(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d3, %%a5,  36(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d4, %%a5,  28(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d5, %%a5,  20(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d6, %%a5,  12(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d7, %%a5, 112(%3), %%a5, %%acc0\n\t" \
    "mac.l  %%d7, %%a5, 104(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d6, %%a5,  96(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d5, %%a5,  88(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d4, %%a5,  80(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d3, %%a5,  72(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d2, %%a5,  64(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d1, %%a5, 120(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d0, %%a5,   8(%2), %%a5, %%acc1\n\t" \
    "movem.l (%1), %%d0-%%d7                 \n\t" \
    "mac.l  %%d7, %%a5,  16(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d6, %%a5,  24(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d5, %%a5,  32(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d4, %%a5,  40(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d3, %%a5,  48(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d2, %%a5,  56(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d1, %%a5,    (%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d0, %%a5,  60(%3), %%a5, %%acc0\n\t" \
    "mac.l  %%d0, %%a5,  68(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d1, %%a5,  76(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d2, %%a5,  84(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d3, %%a5,  92(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d4, %%a5, 100(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d5, %%a5, 108(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d6, %%a5, 116(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d7, %%a5,                %%acc1\n\t" \
    :                                              \
    : "a" (*f1), "a" (*f2), "a" (*pD1), "a" (*pD2) \
    : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "a5", "memory"); \
    asm volatile( \
    "movclr.l %%acc0, %0\n\t" \
    "movclr.l %%acc1, %1\n\t" \
    : "=d" (res1), "=d" (res2) );
    
#define SYNTH_EMAC_EVEN_SBSAMPLE(f1, f2, pD1, pD2, res1, res2) \
    asm volatile ( \
    "movem.l (%0), %%d0-%%d7                 \n\t" \
    "move.l (%2), %%a5                       \n\t" \
    "msac.l %%d0, %%a5,  56(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d1, %%a5,  48(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d2, %%a5,  40(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d3, %%a5,  32(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d4, %%a5,  24(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d5, %%a5,  16(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d6, %%a5,   8(%2), %%a5, %%acc0\n\t" \
    "msac.l %%d7, %%a5, 116(%3), %%a5, %%acc0\n\t" \
    "mac.l  %%d7, %%a5, 108(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d6, %%a5, 100(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d5, %%a5,  92(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d4, %%a5,  84(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d3, %%a5,  76(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d2, %%a5,  68(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d1, %%a5,  60(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d0, %%a5,  12(%2), %%a5, %%acc1\n\t" \
    "movem.l (%1), %%d0-%%d7                 \n\t" \
    "mac.l  %%d7, %%a5,  20(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d6, %%a5,  28(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d5, %%a5,  36(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d4, %%a5,  44(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d3, %%a5,  52(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d2, %%a5,  60(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d1, %%a5,   4(%2), %%a5, %%acc0\n\t" \
    "mac.l  %%d0, %%a5, 120(%3), %%a5, %%acc0\n\t" \
    "mac.l  %%d0, %%a5,  64(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d1, %%a5,  72(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d2, %%a5,  80(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d3, %%a5,  88(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d4, %%a5,  96(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d5, %%a5, 104(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d6, %%a5, 112(%3), %%a5, %%acc1\n\t" \
    "mac.l  %%d7, %%a5,                %%acc1\n\t" \
    :                                              \
    : "a" (*f1), "a" (*f2), "a" (*pD1), "a" (*pD2) \
    : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "a5", "memory"); \
    asm volatile( \
    "movclr.l %%acc0, %0\n\t" \
    "movclr.l %%acc1, %1\n\t" \
    : "=d" (res1), "=d" (res2) );

static
void synth_full(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns)
{
  int sb;
  unsigned int phase, ch, s, p;
  den_mad_fixed_t *pcm, (*filter)[2][2][16][8];
  den_mad_fixed_t (*sbsample)[36][32];
  den_mad_fixed_t (*fe)[8], (*fx)[8], (*fo)[8];
  den_mad_fixed_t const (*D0ptr)[32];
  den_mad_fixed_t const (*D1ptr)[32];
  den_mad_fixed64hi_t hi0, hi1;

  for (ch = 0; ch < nch; ++ch) {
    sbsample = &(*frame->sbsample_prev)[ch];
    filter   = &synth->filter[ch];
    phase    = synth->phase;
    pcm      = synth->pcm.samples[ch];

    for (s = 0; s < ns; ++s) {
      dct32((*sbsample)[s], phase >> 1,
            (*filter)[0][phase & 1], (*filter)[1][phase & 1]);

      p = (phase - 1) & 0xf;

      /* calculate 32 samples */
      fe = &(*filter)[0][ phase & 1][0];
      fx = &(*filter)[0][~phase & 1][0];
      fo = &(*filter)[1][~phase & 1][0];

      D0ptr = (den_mad_fixed_t const (*)[32])(D[0]+p);
      D1ptr = (den_mad_fixed_t const (*)[32])(D[0]-p);

      if(s & 1)
      {
        SYNTH_EMAC2(hi0, fx, fe, D0ptr);
        pcm[0] = hi0 << 3; /* shift result to libmad's fixed point format */
        pcm   += 16;

        for (sb = 15; sb; sb--, fo++) {
          ++fe;
          ++D0ptr;
          ++D1ptr;

          /* D[32 - sb][i] == -D[sb][31 - i] */
          SYNTH_EMAC_ODD_SBSAMPLE(fo, fe, D0ptr, D1ptr, hi0, hi1);
          pcm[-sb] = hi0 << 3;
          pcm[ sb] = hi1 << 3;
        }

        ++D0ptr;
        SYNTH_EMAC1(hi0, fo, D0ptr+1);
        pcm[0] = -(hi0 << 3);
      }
      else
      {
        SYNTH_EMAC2(hi0, fe, fx, D0ptr);
        pcm[0] = -(hi0 << 3); /* shift result to libmad's fixed point format */
        pcm   += 16;

        for (sb = 15; sb; sb--, fo++) {
          ++fe;
          ++D0ptr;
          ++D1ptr;

          /* D[32 - sb][i] == -D[sb][31 - i] */
          SYNTH_EMAC_EVEN_SBSAMPLE(fo, fe, D0ptr, D1ptr, hi0, hi1);
          pcm[-sb] = hi0 << 3;
          pcm[ sb] = hi1 << 3;
        }

        ++D0ptr;
        SYNTH_EMAC1(hi0, fo, D0ptr);
        pcm[0] = -(hi0 << 3);
      }
      pcm  += 16;
      phase = (phase + 1) % 16;
    }
  }
}

#elif defined(SYNTH_ARMV5E)

/*
 * Each output sample is the sum of 16 products of filter values and window
 * coefficients, taken as two dot products of eight.  Here the coefficients
 * are rounded to 14 fractional bits and stored by D_armv5e.dat so that the
 * eight of each dot product are consecutive halfwords: one load fetches two
 * of them and smlaw{b,t} multiplies by either half in one cycle.  smlaw
 * keeps the top 32 bits of the 48-bit product, so the sums have 26
 * fractional bits and are shifted up by 2 at the end.
 */
static
int16_t const Dpk[17][4][16] ICONST_ATTR MEM_ALIGN_ATTR = {
};

/* tables within a row of Dpk */
#define DPK_O  0
#define DPK_E  1
#define DPK_RO 2
#define DPK_RE 3
#define DPK_ROW_WORDS (4 * 16 / 2)

#define SMULW(x, acc, f, d) \
    asm ("smulw" #x " %0, %1, %2" : "=r" (acc) : "r" (f), "r" (d))
#define SMLAW(x, acc, f, d) \
    asm ("smlaw" #x " %0, %1, %2, %0" : "+r" (acc) : "r" (f), "r" (d))

/* acc (+)= f * halfword q of w; first, q are constants */
static inline __attribute__((always_inline))
int32_t synth_mac(int32_t acc, int first, den_mad_fixed_t f,
                  uint32_t const *w, int q)
{
  uint32_t d = w[q >> 1];

  if (first) {
    if (q & 1) SMULW(t, acc, f, d); else SMULW(b, acc, f, d);
  }
  else {
    if (q & 1) SMLAW(t, acc, f, d); else SMLAW(b, acc, f, d);
  }
  return acc;
}

/*
 * Dot product of f[0..7] with the eight coefficients c[i] at halfword h + i
 * of w.  fwd pairs f[0] with c[0] and f[k] with c[8 - k], as PROD_O and
 * PROD_A do; otherwise f[k] is paired with c[7 - k].
 */
#define SYNTH_IDX(k)  (fwd ? ((8 - (k)) & 7) : 7 - (k))
#define SYNTH_MAC(k)  acc = synth_mac(acc, first && (k) == 0, f[k], w, \
                                      h + SYNTH_IDX(k))
static inline __attribute__((always_inline))
int32_t synth_dot(int32_t acc, int first, den_mad_fixed_t const *f,
                  uint32_t const *w, int h, int fwd)
{
  SYNTH_MAC(0); SYNTH_MAC(1); SYNTH_MAC(2); SYNTH_MAC(3);
  SYNTH_MAC(4); SYNTH_MAC(5); SYNTH_MAC(6); SYNTH_MAC(7);
  return acc;
}
#undef SYNTH_MAC
#undef SYNTH_IDX

/*
 * One time slot: the 32 samples at pcm.  o is the phase's parity and al the
 * parity of a = p / 2, both constants.  For window row r, the original
 * code's D[r][p + k] (odd p + k) is -O[a + k / 2], its D[r][p + k] (even
 * p + k) is E[a + k / 2 + (1 - o)], and its D[r][k - p] are Ro[a ...] and
 * Re[a + (1 - o) ...].  dp points at row 0 of Dpk, halfword a - al.
 */
#define SYNTH_GRP(row, tbl, d) \
  ((row) + (tbl) * 8 + ((al + (d)) >> 1)), ((al + (d)) & 1)
/* synth_full_armv5e.S: the loop over sb of synth_slot() for each value of
   phase & 3, which fixes o and al */
typedef void synth_loop_fn(den_mad_fixed_t *pcm, den_mad_fixed_t const *fo,
                           den_mad_fixed_t const *fe, uint32_t const *dp);
synth_loop_fn synth_full_armv5e_0, synth_full_armv5e_1,
              synth_full_armv5e_2, synth_full_armv5e_3;

static inline __attribute__((always_inline))
void synth_slot(den_mad_fixed_t *pcm, den_mad_fixed_t (*fe)[8],
                den_mad_fixed_t (*fx)[8], den_mad_fixed_t (*fo)[8],
                uint32_t const *dp, int o, int al, synth_loop_fn *loop)
{
  int32_t acc;
  int const de = !o;  /* E and Re start one halfword later for even phases */

  /* O holds the window negated */
  acc = synth_dot(0, 1, *fx, SYNTH_GRP(dp, DPK_O, 0), 1);
  acc = synth_dot(acc, 0, *fe, SYNTH_GRP(dp, DPK_E, de), 1);
  pcm[0] = acc << 2;
  pcm   += 16;

  /* pcm[-sb] and pcm[sb] for sb = 15..1, from window rows 1..15 */
  loop(pcm - 16, *fo, *(fe + 1), dp + DPK_ROW_WORDS);
  fo += 15;

  dp += 16 * DPK_ROW_WORDS;
  acc = synth_dot(0, 1, *fo, SYNTH_GRP(dp, DPK_O, 0), 1);
  pcm[0] = acc << 2;
}
#undef SYNTH_GRP

static
void synth_full(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns) ICODE_ATTR_MPA_SYNTH;
static
void synth_full(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns)
{
  unsigned int phase, ch, s, p;
  den_mad_fixed_t *pcm, (*filter)[2][2][16][8];
  den_mad_fixed_t (*sbsample)[36][32];
  den_mad_fixed_t (*fe)[8], (*fx)[8], (*fo)[8];
  uint32_t const *dp;

  for (ch = 0; ch < nch; ++ch) {
    sbsample = &(*frame->sbsample_prev)[ch];
    filter   = &synth->filter[ch];
    phase    = synth->phase;
    pcm      = synth->pcm.samples[ch];

    for (s = 0; s < ns; ++s) {
      dct32((*sbsample)[s], phase >> 1,
            (*filter)[0][phase & 1], (*filter)[1][phase & 1]);

      p = (phase - 1) & 0xf;

      /* calculate 32 samples */
      fe = &(*filter)[0][ phase & 1][0];
      fx = &(*filter)[0][~phase & 1][0];
      fo = &(*filter)[1][~phase & 1][0];

      /* the word holding halfword (p / 2) & ~1 of row 0 */
      dp = (uint32_t const *)Dpk + (p >> 2);

      /* The other implementations choose by s & 1, which equals phase & 1
         since every frame has an even number of slots.  phase & 3 also
         gives the alignment, which s & 3 does not: MPEG-2 layer III frames
         have 18 slots. */
      switch (phase & 3) {
      case 0: synth_slot(pcm, fe, fx, fo, dp, 0, 1, synth_full_armv5e_0);
              break;
      case 1: synth_slot(pcm, fe, fx, fo, dp, 1, 0, synth_full_armv5e_1);
              break;
      case 2: synth_slot(pcm, fe, fx, fo, dp, 0, 0, synth_full_armv5e_2);
              break;
      case 3: synth_slot(pcm, fe, fx, fo, dp, 1, 1, synth_full_armv5e_3);
              break;
      }

      pcm  += 32;
      phase = (phase + 1) % 16;
    }
  }
}

#elif defined(FPM_ARM)

#define PROD_O(hi, lo, f, ptr) \
  ({                             \
    den_mad_fixed_t *__p = (f);        \
    asm("ldmia   %2!, {r0, r1, r2, r3}\n\t" \
        "ldr     r4, [%3,  #0]\n\t"   \
        "ldr     r12, [%3, #56]\n\t"   \
        "smull   %0, %1, r0, r4\n\t"  \
        "ldr     r4, [%3, #48]\n\t"   \
        "smlal   %0, %1, r1, r12\n\t"  \
        "ldr     r12, [%3, #40]\n\t"   \
        "smlal   %0, %1, r2, r4\n\t"  \
        "smlal   %0, %1, r3, r12\n\t"  \
        "ldmia   %2, {r0, r1, r2, r3}\n\t" \
        "ldr     r4, [%3, #32]\n\t"   \
        "ldr     r12, [%3, #24]\n\t"   \
        "smlal   %0, %1, r0, r4\n\t"  \
        "ldr     r4, [%3, #16]\n\t"   \
        "smlal   %0, %1, r1, r12\n\t"  \
        "ldr     r12, [%3, #8]\n\t"    \
        "smlal   %0, %1, r2, r4\n\t"  \
        "smlal   %0, %1, r3, r12\n\t"  \
        : "=&r" (lo), "=&r" (hi), "+r" (__p) \
        : "r" (ptr)     \
        : "r0", "r1", "r2", "r3", "r4", "r12"); \
  })

#define PROD_A(hi, lo, f, ptr) \
  ({                             \
    den_mad_fixed_t *__p = (f);        \
    asm("ldmia   %2!, {r0, r1, r2, r3}\n\t" \
        "ldr     r4, [%3,  #0]\n\t"   \
        "ldr     r12, [%3, #56]\n\t"   \
        "smlal   %0, %1, r0, r4\n\t"  \
        "ldr     r4, [%3, #48]\n\t"   \
        "smlal   %0, %1, r1, r12\n\t"  \
        "ldr     r12, [%3, #40]\n\t"   \
        "smlal   %0, %1, r2, r4\n\t"  \
        "smlal   %0, %1, r3, r12\n\t"  \
        "ldmia   %2, {r0, r1, r2, r3}\n\t" \
        "ldr     r4, [%3, #32]\n\t"   \
        "ldr     r12, [%3, #24]\n\t"   \
        "smlal   %0, %1, r0, r4\n\t"  \
        "ldr     r4, [%3, #16]\n\t"   \
        "smlal   %0, %1, r1, r12\n\t"  \
        "ldr     r12, [%3, #8]\n\t"    \
        "smlal   %0, %1, r2, r4\n\t"  \
        "smlal   %0, %1, r3, r12\n\t"  \
        : "+r" (lo), "+r" (hi), "+r" (__p) \
        : "r" (ptr)     \
        : "r0", "r1", "r2", "r3", "r4", "r12"); \
  })

void synth_full_odd_sbsample (den_mad_fixed_t *pcm,
                              den_mad_fixed_t (*fo)[8],
                              den_mad_fixed_t (*fe)[8],
                              den_mad_fixed_t const (*D0ptr)[32],
                              den_mad_fixed_t const (*D1ptr)[32]);
void synth_full_even_sbsample(den_mad_fixed_t *pcm,
                              den_mad_fixed_t (*fo)[8],
                              den_mad_fixed_t (*fe)[8],
                              den_mad_fixed_t const (*D0ptr)[32],
                              den_mad_fixed_t const (*D1ptr)[32]);

static
void synth_full(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns) ICODE_ATTR_MPA_SYNTH;
static
void synth_full(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns)
{
  int          p;
  unsigned int phase, ch, s;
  den_mad_fixed_t *pcm, (*filter)[2][2][16][8];
  den_mad_fixed_t  (*sbsample)[36][32];
  den_mad_fixed_t (*fe)[8], (*fx)[8], (*fo)[8];
  den_mad_fixed_t const (*D0ptr)[32], *ptr;
  den_mad_fixed_t const (*D1ptr)[32];
  den_mad_fixed64hi_t hi;
  den_mad_fixed64lo_t lo;

  for (ch = 0; ch < nch; ++ch) {
    sbsample = &(*frame->sbsample_prev)[ch];
    filter   = &synth->filter[ch];
    phase    = synth->phase;
    pcm      = synth->pcm.samples[ch];

    for (s = 0; s < ns; ++s) {
      dct32((*sbsample)[s], phase >> 1,
            (*filter)[0][phase & 1], (*filter)[1][phase & 1]);

      p = (phase - 1) & 0xf;

      /* calculate 32 samples */
      fe = &(*filter)[0][ phase & 1][0];
      fx = &(*filter)[0][~phase & 1][0];
      fo = &(*filter)[1][~phase & 1][0];

      D0ptr = (den_mad_fixed_t const (*)[32])(D[0]+p);
      D1ptr = (den_mad_fixed_t const (*)[32])(D[0]-p);

      if(s & 1)
      {
        ptr = *D0ptr;
        PROD_O(hi, lo, *fx, ptr+1);
        MLN(hi, lo);
        PROD_A(hi, lo, *fe, ptr);
        pcm[0] = SHIFT(MLZ(hi, lo));
        pcm   += 16;

        synth_full_odd_sbsample(pcm, fo, fe, D0ptr, D1ptr);
        D0ptr += 15;
        D1ptr += 15;
        fo += 15;
        fe += 15;

        ptr = *(D0ptr + 1);
        PROD_O(hi, lo, *fo, ptr+1);
        pcm[0] = SHIFT(-MLZ(hi, lo));
      }
      else
      {
        ptr = *D0ptr;
        PROD_O(hi, lo, *fx, ptr);
        MLN(hi, lo);
        PROD_A(hi, lo, *fe, ptr+1);
        pcm[0] = SHIFT(MLZ(hi, lo));
        pcm   += 16;

        synth_full_even_sbsample(pcm, fo, fe, D0ptr, D1ptr);
        D0ptr += 15;
        D1ptr += 15;
        fo += 15;
        fe += 15;

        ptr = *(D0ptr + 1);
        PROD_O(hi, lo, *fo, ptr);
        pcm[0] = SHIFT(-MLZ(hi, lo));
      }

      pcm  += 16;
      phase = (phase + 1) % 16;
    }
  }
}

# else /* not FPM_COLDFIRE_EMAC and not FPM_ARM */

#define PROD_O(hi, lo, f, ptr, offset) \
        ML0(hi, lo, (*f)[0], ptr[ 0+offset]); \
        MLA(hi, lo, (*f)[1], ptr[14+offset]); \
        MLA(hi, lo, (*f)[2], ptr[12+offset]); \
        MLA(hi, lo, (*f)[3], ptr[10+offset]); \
        MLA(hi, lo, (*f)[4], ptr[ 8+offset]); \
        MLA(hi, lo, (*f)[5], ptr[ 6+offset]); \
        MLA(hi, lo, (*f)[6], ptr[ 4+offset]); \
        MLA(hi, lo, (*f)[7], ptr[ 2+offset]);
        
#define PROD_A(hi, lo, f, ptr, offset) \
        MLA(hi, lo, (*f)[0], ptr[ 0+offset]); \
        MLA(hi, lo, (*f)[1], ptr[14+offset]); \
        MLA(hi, lo, (*f)[2], ptr[12+offset]); \
        MLA(hi, lo, (*f)[3], ptr[10+offset]); \
        MLA(hi, lo, (*f)[4], ptr[ 8+offset]); \
        MLA(hi, lo, (*f)[5], ptr[ 6+offset]); \
        MLA(hi, lo, (*f)[6], ptr[ 4+offset]); \
        MLA(hi, lo, (*f)[7], ptr[ 2+offset]);

static
den_mad_fixed64lo_t prod_sb(den_mad_fixed_t (*fe)[8], den_mad_fixed_t (*fo)[8],
             den_mad_fixed_t const *ptr, int offset, int first_idx, int last_idx)
{
    den_mad_fixed64lo_t lo;
    ML0(0, lo, (*fe)[0], ptr[first_idx]);
    MLA(0, lo, (*fe)[1], ptr[16+offset]);
    MLA(0, lo, (*fe)[2], ptr[18+offset]);
    MLA(0, lo, (*fe)[3], ptr[20+offset]);
    MLA(0, lo, (*fe)[4], ptr[22+offset]);
    MLA(0, lo, (*fe)[5], ptr[24+offset]);
    MLA(0, lo, (*fe)[6], ptr[26+offset]);
    MLA(0, lo, (*fe)[7], ptr[28+offset]);
    MLA(0, lo, (*fo)[7], ptr[29-offset]);
    MLA(0, lo, (*fo)[6], ptr[27-offset]);
    MLA(0, lo, (*fo)[5], ptr[25-offset]);
    MLA(0, lo, (*fo)[4], ptr[23-offset]);
    MLA(0, lo, (*fo)[3], ptr[21-offset]);
    MLA(0, lo, (*fo)[2], ptr[19-offset]);
    MLA(0, lo, (*fo)[1], ptr[17-offset]);
    MLA(0, lo, (*fo)[0], ptr[last_idx ]);
    return lo;
}

static
void synth_full(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns)
{
  int          p, sb;
  unsigned int phase, ch, s;
  den_mad_fixed_t *pcm, (*filter)[2][2][16][8];
  den_mad_fixed_t (*sbsample)[36][32];
  den_mad_fixed_t (*fe)[8], (*fx)[8], (*fo)[8];
  den_mad_fixed_t const (*D0ptr)[32], *ptr;
  den_mad_fixed_t const (*D1ptr)[32];
  den_mad_fixed64hi_t hi;
  den_mad_fixed64lo_t lo;

  for (ch = 0; ch < nch; ++ch) {
    sbsample = &(*frame->sbsample_prev)[ch];
    filter   = &synth->filter[ch];
    phase    = synth->phase;
    pcm      = synth->pcm.samples[ch];

    for (s = 0; s < ns; ++s) {
      dct32((*sbsample)[s], phase >> 1,
            (*filter)[0][phase & 1], (*filter)[1][phase & 1]);

      p = (phase - 1) & 0xf;

      /* calculate 32 samples */
      fe = &(*filter)[0][ phase & 1][0];
      fx = &(*filter)[0][~phase & 1][0];
      fo = &(*filter)[1][~phase & 1][0];

      D0ptr = (den_mad_fixed_t const (*)[32])(D[0]+p);
      D1ptr = (den_mad_fixed_t const (*)[32])(D[0]-p);
      /* D1ptr is -p -(0-0xF) PROD_SB adds offsets that point to valid memory */

      if(s & 1)
      {
        ptr = *D0ptr;
        PROD_O(hi, lo, fx, ptr, 1)
        MLN(hi, lo);
        PROD_A(hi, lo, fe, ptr, 0)
        pcm[0] = SHIFT(MLZ(hi, lo));
        pcm   += 16;

        for (sb = 15; sb; sb--, fo++)
        {
          ++fe;
          ++D0ptr;
          ++D1ptr;

          /* D[32 - sb][i] == -D[sb][31 - i] */
          ptr = *D0ptr;
          PROD_O(hi, lo, fo, ptr, 1)
          MLN(hi, lo);
          PROD_A(hi, lo, fe, ptr, 0)
          pcm[-sb] = SHIFT(MLZ(hi, lo));

          ptr = *D1ptr;
          lo = prod_sb(fe, fo, ptr, 1, 15, 30);
          pcm[sb] = SHIFT(MLZ(hi, lo));
        }

        ptr = *(D0ptr + 1);
        PROD_O(hi, lo, fo, ptr, 1)
        pcm[0] = SHIFT(-MLZ(hi, lo));
      }
      else
      {
        ptr = *D0ptr;
        PROD_O(hi, lo, fx, ptr, 0)
        MLN(hi, lo);
        PROD_A(hi, lo, fe, ptr, 1)
        pcm[0] = SHIFT(MLZ(hi, lo));
        pcm   += 16;

        for (sb = 15; sb; sb--, fo++)
        {
          ++fe;
          ++D0ptr;
          ++D1ptr;

          /* D[32 - sb][i] == -D[sb][31 - i] */
          ptr = *D0ptr;
          PROD_O(hi, lo, fo, ptr, 0)
          MLN(hi, lo);
          PROD_A(hi, lo, fe, ptr, 1)
          pcm[-sb] = SHIFT(MLZ(hi, lo));

          ptr = *D1ptr;
          lo = prod_sb(fe, fo, ptr, 0, 30, 15);
          pcm[sb] = SHIFT(MLZ(hi, lo));
        }

        ptr = *(D0ptr + 1);
        PROD_O(hi, lo, fo, ptr, 0)
        pcm[0] = SHIFT(-MLZ(hi, lo));
      }

      pcm  += 16;
      phase = (phase + 1) % 16;
    }
  }
}
# endif /* FPM_COLDFIRE_EMAC, FPM_ARM */

#if 0 /* rockbox: unused */
/*
 * NAME:        synth->half()
 * DESCRIPTION: perform half frequency PCM synthesis
 */
static
void synth_half(struct den_mad_synth *synth, struct den_mad_frame const *frame,
                unsigned int nch, unsigned int ns)
{
  unsigned int phase, ch, s, sb, pe, po;
  den_mad_fixed_t *pcm1, *pcm2, (*filter)[2][2][16][8];
  den_mad_fixed_t  (*sbsample)[36][32];
  register den_mad_fixed_t (*fe)[8], (*fx)[8], (*fo)[8];
  register den_mad_fixed_t const (*Dptr)[32], *ptr;
  register den_mad_fixed64hi_t hi;
  register den_mad_fixed64lo_t lo;

  for (ch = 0; ch < nch; ++ch) {
    sbsample = &(*frame->sbsample_prev)[ch];
    filter   = &synth->filter[ch];
    phase    = synth->phase;
    pcm1     = synth->pcm.samples[ch];

    for (s = 0; s < ns; ++s) {
      dct32((*sbsample)[s], phase >> 1,
            (*filter)[0][phase & 1], (*filter)[1][phase & 1]);

      pe = phase & ~1;
      po = ((phase - 1) & 0xf) | 1;

      /* calculate 16 samples */

      fe = &(*filter)[0][ phase & 1][0];
      fx = &(*filter)[0][~phase & 1][0];
      fo = &(*filter)[1][~phase & 1][0];

      Dptr = &D[0];

      ptr = *Dptr + po;
      ML0(hi, lo, (*fx)[0], ptr[ 0]);
      MLA(hi, lo, (*fx)[1], ptr[14]);
      MLA(hi, lo, (*fx)[2], ptr[12]);
      MLA(hi, lo, (*fx)[3], ptr[10]);
      MLA(hi, lo, (*fx)[4], ptr[ 8]);
      MLA(hi, lo, (*fx)[5], ptr[ 6]);
      MLA(hi, lo, (*fx)[6], ptr[ 4]);
      MLA(hi, lo, (*fx)[7], ptr[ 2]);
      MLN(hi, lo);

      ptr = *Dptr + pe;
      MLA(hi, lo, (*fe)[0], ptr[ 0]);
      MLA(hi, lo, (*fe)[1], ptr[14]);
      MLA(hi, lo, (*fe)[2], ptr[12]);
      MLA(hi, lo, (*fe)[3], ptr[10]);
      MLA(hi, lo, (*fe)[4], ptr[ 8]);
      MLA(hi, lo, (*fe)[5], ptr[ 6]);
      MLA(hi, lo, (*fe)[6], ptr[ 4]);
      MLA(hi, lo, (*fe)[7], ptr[ 2]);

      *pcm1++ = SHIFT(MLZ(hi, lo));

      pcm2 = pcm1 + 14;

      for (sb = 1; sb < 16; ++sb) {
        ++fe;
        ++Dptr;

        /* D[32 - sb][i] == -D[sb][31 - i] */

        if (!(sb & 1)) {
          ptr = *Dptr + po;
          ML0(hi, lo, (*fo)[0], ptr[ 0]);
          MLA(hi, lo, (*fo)[1], ptr[14]);
          MLA(hi, lo, (*fo)[2], ptr[12]);
          MLA(hi, lo, (*fo)[3], ptr[10]);
          MLA(hi, lo, (*fo)[4], ptr[ 8]);
          MLA(hi, lo, (*fo)[5], ptr[ 6]);
          MLA(hi, lo, (*fo)[6], ptr[ 4]);
          MLA(hi, lo, (*fo)[7], ptr[ 2]);
          MLN(hi, lo);

          ptr = *Dptr + pe;
          MLA(hi, lo, (*fe)[7], ptr[ 2]);
          MLA(hi, lo, (*fe)[6], ptr[ 4]);
          MLA(hi, lo, (*fe)[5], ptr[ 6]);
          MLA(hi, lo, (*fe)[4], ptr[ 8]);
          MLA(hi, lo, (*fe)[3], ptr[10]);
          MLA(hi, lo, (*fe)[2], ptr[12]);
          MLA(hi, lo, (*fe)[1], ptr[14]);
          MLA(hi, lo, (*fe)[0], ptr[ 0]);

          *pcm1++ = SHIFT(MLZ(hi, lo));

          ptr = *Dptr - po;
          ML0(hi, lo, (*fo)[7], ptr[31 -  2]);
          MLA(hi, lo, (*fo)[6], ptr[31 -  4]);
          MLA(hi, lo, (*fo)[5], ptr[31 -  6]);
          MLA(hi, lo, (*fo)[4], ptr[31 -  8]);
          MLA(hi, lo, (*fo)[3], ptr[31 - 10]);
          MLA(hi, lo, (*fo)[2], ptr[31 - 12]);
          MLA(hi, lo, (*fo)[1], ptr[31 - 14]);
          MLA(hi, lo, (*fo)[0], ptr[31 - 16]);

          ptr = *Dptr - pe;
          MLA(hi, lo, (*fe)[0], ptr[31 - 16]);
          MLA(hi, lo, (*fe)[1], ptr[31 - 14]);
          MLA(hi, lo, (*fe)[2], ptr[31 - 12]);
          MLA(hi, lo, (*fe)[3], ptr[31 - 10]);
          MLA(hi, lo, (*fe)[4], ptr[31 -  8]);
          MLA(hi, lo, (*fe)[5], ptr[31 -  6]);
          MLA(hi, lo, (*fe)[6], ptr[31 -  4]);
          MLA(hi, lo, (*fe)[7], ptr[31 -  2]);

          *pcm2-- = SHIFT(MLZ(hi, lo));
        }

        ++fo;
      }

      ++Dptr;

      ptr = *Dptr + po;
      ML0(hi, lo, (*fo)[0], ptr[ 0]);
      MLA(hi, lo, (*fo)[1], ptr[14]);
      MLA(hi, lo, (*fo)[2], ptr[12]);
      MLA(hi, lo, (*fo)[3], ptr[10]);
      MLA(hi, lo, (*fo)[4], ptr[ 8]);
      MLA(hi, lo, (*fo)[5], ptr[ 6]);
      MLA(hi, lo, (*fo)[6], ptr[ 4]);
      MLA(hi, lo, (*fo)[7], ptr[ 2]);

      *pcm1 = SHIFT(-MLZ(hi, lo));
      pcm1 += 8;

      phase = (phase + 1) % 16;
    }
  }
}
#endif /* unused */

/*
 * NAME:        synth->frame()
 * DESCRIPTION: perform PCM synthesis of frame subband samples
 */
void den_mad_synth_frame(struct den_mad_synth *synth, struct den_mad_frame const *frame)
{
  unsigned int nch, ns;
#if 0 /* rockbox: unused */
  void (*synth_frame)(struct den_mad_synth *, struct den_mad_frame const *,
                      unsigned int, unsigned int);
#endif

  nch = DENMAD_NCHANNELS(&frame->header);
  ns  = DENMAD_NSBSAMPLES(&frame->header);

  synth->pcm.samplerate = frame->header.samplerate;
  synth->pcm.channels   = (unsigned short)nch;
  synth->pcm.length     = (unsigned short)(32u * ns);

#if 0 /* rockbox: unused */
  synth_frame = synth_full;

  if (frame->options & DENMAD_OPTION_HALFSAMPLERATE) {
    synth->pcm.samplerate /= 2;
    synth->pcm.length     /= 2;

    synth_frame = synth_half;
  }
  
  synth_frame(synth, frame, nch, ns);
#else
  synth_full(synth, frame, nch, ns);
#endif

  synth->phase = (synth->phase + ns) % 16;
}


/* --- the seam -------------------------------------------------------------
 * Rockbox's mpa.c owns the decode loop: request bytes, decode one frame,
 * synth it, hand the previous frame's PCM to the buffer, skip the encoder's
 * lead-in, and cut the tail. Here that loop is a state machine that consumes
 * one window and stages one frame of pairs. The frame itself is decoded from
 * a private copy, because libmad's bit reader works on 32-bit words and its
 * frame walk needs eight bytes past the frame; the caller's window is only
 * read.
 */

static uint32_t den_mp3_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Index of the first 0xffe sync at or after p[0], or len when there is none.
 * This is stream.c's scan, with the bound explicit. */
static uint32_t den_mp3_find_sync(const uint8_t *p, uint32_t len)
{
    uint32_t i;

    for (i = 0u; (i + 1u) < len; ++i)
    {
        if (p[i] == 0xffu && ((p[i + 1u] & 0xe0u) == 0xe0u))
        {
            return i;
        }
    }
    return len;
}

typedef struct
{
    uint32_t frame_bytes;
    uint32_t bitrate;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t mode;
    uint32_t padding;
} den_mp3_header;

/* The header checks that turn "a file the sync accepted" into "a stream this
 * decoder can play" (§11.3, §11.5). frame.c is still the decoder; this is the
 * gate in front of it, and it is where the named refusals come from. */
static int32_t den_mp3_header_parse(const uint8_t *p, den_mp3_header *h)
{
    static const uint32_t rates[3] = { 44100u, 48000u, 32000u };
    static const uint32_t kbps[16] = {
        0u, 32u, 40u, 48u, 56u, 64u, 80u, 96u,
        112u, 128u, 160u, 192u, 224u, 256u, 320u, 0u
    };
    uint32_t version;
    uint32_t layer;
    uint32_t index;
    uint32_t rate;

    if (p[0] != 0xffu || (p[1] & 0xe0u) != 0xe0u)
    {
        return DEN_MP3_BAD_HEADER;
    }

    version = ((uint32_t)p[1] >> 3) & 3u;
    layer = ((uint32_t)p[1] >> 1) & 3u;

    if (version == 1u)               /* reserved MPEG version */
    {
        return DEN_MP3_BAD_HEADER;
    }
    if (layer == 0u)                 /* reserved layer value */
    {
        return DEN_MP3_BAD_HEADER;
    }
    if (layer != 1u)                 /* 2 = Layer II, 3 = Layer I */
    {
        return DEN_MP3_BAD_LAYER;
    }

    index = ((uint32_t)p[2] >> 4) & 15u;
    if (index == 0u || index == 15u) /* free format, or forbidden */
    {
        return DEN_MP3_BAD_BITRATE;
    }

    index = ((uint32_t)p[2] >> 2) & 3u;
    if (index == 3u)                 /* reserved sample frequency */
    {
        return DEN_MP3_BAD_RATE;
    }

    rate = rates[index];
    if (version == 2u)               /* MPEG-2: half the MPEG-1 rate */
    {
        rate >>= 1;
    }
    else if (version == 0u)          /* MPEG-2.5: a quarter */
    {
        rate >>= 2;
    }
    if (rate != 32000u && rate != 44100u && rate != 48000u)
    {
        return DEN_MP3_BAD_RATE;
    }

    h->mode = ((uint32_t)p[3] >> 6) & 3u;
    h->channels = (h->mode == 3u) ? 1u : 2u;
    if (h->channels != 1u && h->channels != 2u)
    {
        return DEN_MP3_BAD_CHANNELS;
    }

    h->sample_rate = rate;
    h->bitrate = kbps[((uint32_t)p[2] >> 4) & 15u] * 1000u;
    h->padding = ((uint32_t)p[2] >> 1) & 1u;
    h->frame_bytes = den_mad_frame_bytes(h->bitrate, rate, h->padding);
    if (h->frame_bytes < 4u || h->frame_bytes > DEN_MP3_MAX_FRAME)
    {
        return DEN_MP3_BAD_HEADER;
    }

    return DEN_MP3_OK;
}

/* The Xing/Info header and the LAME tag, from mp3data.c's get_xing_info():
 * the flags' fields are skipped by their sizes, then the encoder delay and
 * padding are the three bytes at LAME-tag offset 21. The 529-sample decoder
 * latency and the bounds are Rockbox's. The "LAME" string is this port's
 * stricter condition (see the provenance above). */
static void den_mp3_parse_xing(den_mp3 *m, const uint8_t *p,
                               const den_mp3_header *h)
{
    uint32_t side_info = (h->channels == 1u) ? 17u : 32u;
    uint32_t tag = 4u + side_info;
    uint32_t flags;
    uint32_t i;
    uint32_t frames = 0u;
    uint32_t delay;
    uint32_t padding;
    int have_frames = 0;

    if ((tag + 8u) > h->frame_bytes)
    {
        return;
    }
    if (!(p[tag] == 'X' && p[tag + 1u] == 'i' && p[tag + 2u] == 'n' &&
          p[tag + 3u] == 'g') &&
        !(p[tag] == 'I' && p[tag + 1u] == 'n' && p[tag + 2u] == 'f' &&
          p[tag + 3u] == 'o'))
    {
        return;
    }

    m->has_xing = 1u;
    flags = den_mp3_be32(p + tag + 4u);
    i = tag + 8u;

    if ((flags & 1u) != 0u) /* frame count */
    {
        if ((i + 4u) <= h->frame_bytes)
        {
            frames = den_mp3_be32(p + i);
            have_frames = 1;
        }
        i += 4u;
    }
    if ((flags & 2u) != 0u) /* byte count */
    {
        i += 4u;
    }
    if ((flags & 4u) != 0u) /* seek table */
    {
        i += 100u;
    }
    if ((flags & 8u) != 0u) /* quality */
    {
        i += 4u;
    }

    /* the LAME extension: nine bytes of encoder string, then the fields whose
     * delay/padding pair sits 21 bytes in */
    if ((i + 24u) > h->frame_bytes)
    {
        return;
    }
    if (!(p[i] == 'L' && p[i + 1u] == 'A' && p[i + 2u] == 'M' &&
          p[i + 3u] == 'E'))
    {
        return;
    }

    delay = ((uint32_t)p[i + 21u] << 4) | ((uint32_t)p[i + 22u] >> 4);
    padding = (((uint32_t)p[i + 22u] & 15u) << 8) | (uint32_t)p[i + 23u];

    if (delay > 2880u || padding > 2304u) /* mp3data.c's sanity bounds */
    {
        return;
    }

    m->has_timing = 1u;
    m->decoder_delay = delay;
    m->padding = padding;
    m->lead_skip = delay + 529u; /* mpeg_latency[MAD_LAYER_III] */
    m->tail_skip = (padding > 529u) ? (padding - 529u) : 0u;

    if (have_frames != 0 && frames > 0u)
    {
        uint64_t total = (uint64_t)frames * (uint64_t)DEN_MP3_MAX_SAMPLES;
        uint64_t skip = (uint64_t)m->lead_skip + (uint64_t)m->tail_skip;

        if (total > skip)
        {
            m->total_declared = 1u;
            m->total_samples = (uint32_t)(total - skip);
        }
        else
        {
            /* the tag contradicts itself; play as decoded, not bent to it */
            m->has_timing = 0u;
            m->lead_skip = 0u;
            m->tail_skip = 0u;
        }
    }
}

/* Rockbox's DSP handoff: the codec emits 28-bit samples with the encoder's
 * depth, and sample_output applies `(sample + (1 << 12)) >> 13` and
 * clip_sample_16. The dither stage is after the decoder and optional, so it
 * is not part of this module's output (§11.2's claim is about the samples the
 * decoder produces). */
static int16_t den_mp3_round_sample(den_mad_fixed_t sample)
{
    int32_t value = (int32_t)((sample + 4096) >> 13);

    if (value > 32767)
    {
        value = 32767;
    }
    else if (value < -32768)
    {
        value = -32768;
    }
    return (int16_t)value;
}

/* The tail holdback: a pair goes into the ring, and everything older than the
 * declared padding comes out. When the tag declares the total as well, this
 * drops exactly `tail_skip` samples at the end; when it does not, `finish`
 * drops whatever the ring holds, which is the same number. */
static void den_mp3_hold_push(den_mp3 *m, int16_t left, int16_t right)
{
    uint32_t slot;

    if (m->hold_len < DEN_MP3_HOLD_SLOTS)
    {
        slot = m->hold_head + m->hold_len;
        if (slot >= DEN_MP3_HOLD_SLOTS)
        {
            slot -= DEN_MP3_HOLD_SLOTS;
        }
        m->hold[2u * slot] = left;
        m->hold[2u * slot + 1u] = right;
        m->hold_len++;
    }

    if (m->hold_len > m->tail_skip)
    {
        m->out[2u * m->frame_samples] = m->hold[2u * m->hold_head];
        m->out[2u * m->frame_samples + 1u] = m->hold[2u * m->hold_head + 1u];
        m->frame_samples++;
        m->hold_head++;
        if (m->hold_head >= DEN_MP3_HOLD_SLOTS)
        {
            m->hold_head -= DEN_MP3_HOLD_SLOTS;
        }
        m->hold_len--;
        m->samples_out++;
    }
}

/* Stage one synthesized frame, minus the lead-in that is still being skipped.
 * Mono's second channel is the first, as pull does for every decoder here. */
static void den_mp3_emit(den_mp3 *m, uint32_t skip)
{
    struct den_mad_pcm const *pcm = &m->synth.pcm;
    uint32_t i;

    m->frame_samples = 0u;
    m->frame_offset = 0u;

    for (i = skip; i < pcm->length; ++i)
    {
        int16_t left = den_mp3_round_sample(pcm->samples[0][i]);
        int16_t right = (m->channels == 1u)
                            ? left
                            : den_mp3_round_sample(pcm->samples[1][i]);
        den_mp3_hold_push(m, left, right);
    }

    m->has_frame = (m->frame_samples > 0u) ? 1u : 0u;
}

/* End of the stream: whatever the tail ring still holds is the encoder's
 * padding (§11.8). */
static void den_mp3_eof(den_mp3 *m)
{
    m->hold_len = 0u;
    m->hold_head = 0u;
    if (m->total_declared == 0u)
    {
        m->total_samples = m->samples_out;
    }
    m->complete = 1u;
}

/* One frame, from the private copy. Returns 1 when it decoded, 0 when the
 * frame was thrown away (§11.14), and -1 when the copy could not be made
 * complete — the caller decides whether that is MORE or truncation. */
static int32_t den_mp3_decode_frame(den_mp3 *m, const uint8_t *bytes,
                                    uint32_t len, uint32_t frame_bytes)
{
    uint32_t need = frame_bytes + DEN_MP3_INPUT_PADDING;
    uint32_t have = (len < need) ? len : need;
    uint32_t skipped = 0u;

    if (have < need)
    {
        if (m->finished == 0u)
        {
            return -1;
        }
        /* the last frame of a finished file: the eight guard bytes are zero,
         * exactly as the oracle's whole-file buffer appends them */
    }

    den_mad_memcpy(m->in, bytes, (size_t)have);
    if (have < need)
    {
        den_mad_memset(m->in + have, 0, (size_t)(need - have));
    }

    /* The lead-in is counted in samples, not frames: a frame that was thrown
     * away produced no samples, so `decoded_samples` is the only honest
     * position to cut at. */
    if (m->lead_skip > m->decoded_samples)
    {
        skipped = m->lead_skip - m->decoded_samples;
        if (skipped > DEN_MP3_MAX_SAMPLES)
        {
            skipped = DEN_MP3_MAX_SAMPLES;
        }
    }

    m->stream.error = 0;
    den_mad_stream_buffer(&m->stream, m->in,
                          (unsigned long)need);
    if (den_mad_frame_decode(&m->frame, &m->stream) != 0)
    {
        return 0;
    }

    if (m->pending_bad != 0u)
    {
        /* a header was refused and a frame has now survived it: that is one
         * frame thrown away, not a trailing tag */
        m->bad_frames++;
        m->pending_bad = 0u;
    }
    m->frames++;
    m->resyncing = 0u;
    den_mad_synth_frame(&m->synth, &m->frame);
    m->decoded_samples += m->synth.pcm.length;
    den_mp3_emit(m, skipped);

    if (m->total_declared != 0u && m->samples_out >= m->total_samples)
    {
        m->complete = 1u;
    }

    return 1;
}

void den_mp3_init(den_mp3 *m)
{
    if (m == 0)
    {
        return;
    }

    den_mad_memset(m, 0, sizeof(*m));

    m->state = (uint8_t)DEN_MP3_S_SCAN;
    m->has_frame = 0u;
    m->finished = 0u;
    m->first_frame = 1u;
    m->frame_samples = 0u;
    m->frame_offset = 0u;

    m->frame.sbsample = &m->sbsample;
    m->frame.sbsample_prev = &m->sbsample; /* Rockbox's single-core shape */
    m->frame.overlap = &m->overlap;
    m->stream.main_data = &m->main_data;

    den_mad_stream_init(&m->stream);
    den_mad_frame_init(&m->frame);
    den_mad_synth_init(&m->synth);
}

int32_t den_mp3_feed(den_mp3 *m, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed)
{
    den_mp3_header h;
    uint32_t limit;
    uint32_t off;
    int32_t status;

    if (consumed == 0)
    {
        return DEN_MP3_BAD_HEADER;
    }
    *consumed = 0u;
    if (m == 0)
    {
        return DEN_MP3_BAD_HEADER;
    }
    if (bytes == 0 && len != 0u)
    {
        return DEN_MP3_BAD_HEADER;
    }
    if (m->complete != 0u)
    {
        return DEN_MP3_DONE;
    }

    if (len == 0u)
    {
        if (m->finished == 0u)
        {
            return DEN_MP3_MORE;
        }
        if (m->frames == 0u && m->has_xing == 0u)
        {
            return DEN_MP3_BAD_HEADER;
        }
        den_mp3_eof(m);
        return DEN_MP3_DONE;
    }

    /* --- finding the first frame: leading tags and junk are not damage --- */
    if (m->state == (uint8_t)DEN_MP3_S_SCAN)
    {
        limit = (len < DEN_MP3_RESYNC_CHUNK) ? len : DEN_MP3_RESYNC_CHUNK;
        if (limit < 2u)
        {
            if (m->finished != 0u)
            {
                return DEN_MP3_BAD_HEADER;
            }
            return DEN_MP3_MORE; /* a sync word is two bytes */
        }
        off = den_mp3_find_sync(bytes, limit);

        if (off == limit)
        {
            /* keep the last byte: a sync word may straddle the boundary */
            *consumed = limit - 1u;
            return DEN_MP3_OK;
        }
        if (off > 0u)
        {
            *consumed = off;
            return DEN_MP3_OK;
        }
        if (len < 4u)
        {
            if (m->finished != 0u)
            {
                return DEN_MP3_BAD_TRUNCATED;
            }
            return DEN_MP3_MORE;
        }

        status = den_mp3_header_parse(bytes, &h);
        if (status < 0)
        {
            if (status != DEN_MP3_BAD_HEADER)
            {
                return status; /* a real header this decoder refuses */
            }
            *consumed = 1u;
            if (m->finished != 0u && len == 1u)
            {
                return DEN_MP3_BAD_HEADER;
            }
            return DEN_MP3_OK;
        }

        m->sample_rate = h.sample_rate;
        m->channels = (uint16_t)h.channels;
        m->bitrate = h.bitrate;
        m->state = (uint8_t)DEN_MP3_S_FRAME;
        /* fall through to the frame just validated */
    }

    /* --- a frame is expected at the front of the window --- */
    if (len < 4u)
    {
        if (m->finished == 0u)
        {
            return DEN_MP3_MORE;
        }
        if (m->frames == 0u)
        {
            return DEN_MP3_BAD_TRUNCATED;
        }
        m->bad_frames++;
        den_mp3_eof(m);
        return DEN_MP3_DONE;
    }

    status = den_mp3_header_parse(bytes, &h);
    if (status < 0)
    {
        if (status != DEN_MP3_BAD_HEADER)
        {
            return status; /* the stream changed into something refused */
        }
        if (m->resyncing == 0u)
        {
            /* Count it when a later frame proves the stream resumed: a
             * trailing ID3v1/APE tag is junk, not a lost frame. */
            m->pending_bad = 1u;
            m->resyncing = 1u;
        }
        *consumed = 1u;
        if (m->finished != 0u && len == 1u)
        {
            den_mp3_eof(m);
            return DEN_MP3_DONE;
        }
        return DEN_MP3_OK;
    }

    if (h.sample_rate != m->sample_rate || h.channels != m->channels)
    {
        return DEN_MP3_BAD_HEADER; /* a stream cannot change mid-track */
    }

    if (h.frame_bytes > len)
    {
        if (m->finished == 0u)
        {
            return DEN_MP3_MORE;
        }
        if (m->frames == 0u)
        {
            return DEN_MP3_BAD_TRUNCATED;
        }
        m->bad_frames++;
        den_mp3_eof(m);
        return DEN_MP3_DONE;
    }

    /* The first frame may be a Xing/Info header frame, which carries no audio
     * and is skipped whole — mp3data.c's "we want to skip the Xing frame". */
    if (m->first_frame != 0u)
    {
        uint32_t side_info = (h.channels == 1u) ? 17u : 32u;
        uint32_t tag = 4u + side_info;

        m->first_frame = 0u;
        if (m->frames == 0u && m->has_xing == 0u &&
            (tag + 4u) <= h.frame_bytes &&
            ((bytes[tag] == 'X' && bytes[tag + 1u] == 'i' &&
              bytes[tag + 2u] == 'n' && bytes[tag + 3u] == 'g') ||
             (bytes[tag] == 'I' && bytes[tag + 1u] == 'n' &&
              bytes[tag + 2u] == 'f' && bytes[tag + 3u] == 'o') ||
             (bytes[tag] == 'V' && bytes[tag + 1u] == 'B' &&
              bytes[tag + 2u] == 'R' && bytes[tag + 3u] == 'I')))
        {
            if (bytes[tag] != 'V')
            {
                den_mp3_parse_xing(m, bytes, &h);
            }
            *consumed = h.frame_bytes;
            return DEN_MP3_OK;
        }
    }

    status = den_mp3_decode_frame(m, bytes, len, h.frame_bytes);
    if (status < 0)
    {
        return DEN_MP3_MORE; /* the frame is not all here yet */
    }
    *consumed = h.frame_bytes;

    if (status == 0)
    {
        m->bad_frames++;
        m->resyncing = 1u;
        return DEN_MP3_OK;
    }

    return DEN_MP3_OK;
}

void den_mp3_finish(den_mp3 *m)
{
    if (m == 0)
    {
        return;
    }

    /* The holdback is not dropped here: the last frame has not been decoded
     * yet, and the padding it carries is only the padding once it has. The
     * ring is emptied by den_mp3_eof(), after that frame. */
    m->finished = 1u;
}

int32_t den_mp3_pull(den_mp3 *m, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs)
{
    uint32_t remaining;
    uint32_t n;
    uint32_t i;

    if (pairs != 0)
    {
        *pairs = 0u;
    }
    if (m == 0 || m->has_frame == 0u || out == 0 || max_pairs == 0u)
    {
        return 0;
    }

    remaining = m->frame_samples - m->frame_offset;
    n = (max_pairs < remaining) ? max_pairs : remaining;
    for (i = 0u; i < n; ++i)
    {
        out[2u * i] = m->out[2u * (m->frame_offset + i)];
        out[2u * i + 1u] = m->out[2u * (m->frame_offset + i) + 1u];
    }

    m->frame_offset += n;
    if (m->frame_offset == m->frame_samples)
    {
        m->has_frame = 0u;
        m->frame_offset = 0u;
    }
    if (pairs != 0)
    {
        *pairs = n;
    }
    return 1;
}
