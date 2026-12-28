/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_m4a_atom.c — the atom walk: headers, the container stack, esds, iTunSMPB.
 *
 * This is one half of den_m4a, moved out of den_m4a.c without being rewritten.
 * §12.5's provenance applies unchanged, because it is the same code: Rockbox
 * master be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf, whose libm4a/demux.c and
 * libm4a/m4a.h are the knowledge of how an .m4a carries audio. The walk was
 * rewritten as a fed one in this repository (no file handle, no recursion); the
 * split into two translation units is the second change and it touches nothing
 * but which file a function is in.
 *
 * What is here: the big-endian reads, one atom header, the container stack that
 * pops when a position reaches an end, the descriptor walk of an `esds` box, the
 * AudioSampleEntry fields, and iTunSMPB's tag match and four hex fields.
 *
 * What stayed in den_m4a.c, deliberately: the fed state machine, the one slice
 * skeleton every table shares, and the packet path. Those are the parts that
 * advance a window and yield; these are the parts that read bytes.
 *
 * Declarations live in den_m4a_atom.h, which is internal — a caller includes
 * den_m4a.h and sees four verbs (§13.14). mk/audio.mk names this object
 * explicitly and offers both objects to the export check, so a helper that
 * becomes public by accident is a red build rather than a widening nobody sees.
 *
 * Constraints, unchanged by the move: no heap (§12.10: the caller owns the
 * struct), no recursion (§13.5: the atom containers are an explicit array of
 * ends), no floating point and no divide (§11.4; every field is an integer
 * read), C99 and fixed-width types at the boundary (§13.7).
 */

#include "den_m4a_atom.h"

/* --- big-endian reads, for the container only --------------------------- */

static uint16_t den_m4a_be16(const uint8_t *p)
{
    return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

uint32_t den_m4a_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t den_m4a_be64(const uint8_t *p)
{
    return ((uint64_t)den_m4a_be32(p) << 32) | (uint64_t)den_m4a_be32(p + 4);
}

/* --- one atom header ---------------------------------------------------- */

/* Returns >0 with the header length when the window has one, 0 when the
 * window is too short, -1 when the size is impossible. */
int32_t den_m4a_atom_header(const uint8_t *w, uint32_t avail,
                            uint64_t *size, uint32_t *type,
                            uint32_t *header)
{
    uint32_t first;

    if (avail < 8u)
    {
        return 0;
    }
    first = den_m4a_be32(w);
    *type = den_m4a_be32(w + 4u);
    if (first == 1u)
    {
        if (avail < 16u)
        {
            return 0;
        }
        *size = den_m4a_be64(w + 8u);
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

int den_m4a_probe(const uint8_t *bytes, uint32_t len)
{
    uint32_t i;

    if ((bytes == 0) || (len < 8u))
    {
        return 0;
    }
    if (den_m4a_be32(bytes) < 8u)
    {
        return 0;
    }
    for (i = 4u; i < 8u; i++)
    {
        if ((bytes[i] < 0x20u) || (bytes[i] > 0x7eu))
        {
            return 0;
        }
    }
    return 1;
}

/* Drops the containers the window position has reached. Returns 0 when the
 * stack is consistent, -1 when a position has run past a container's end. */
int32_t den_m4a_pop(den_m4a *m, uint64_t abs)
{
    while (m->atom_depth > 0u)
    {
        uint64_t end = m->atom_end[m->atom_depth - 1u];

        if (abs == end)
        {
            m->atom_depth = (uint8_t)(m->atom_depth - 1u);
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

/* --- the descriptor walk of an esds box -------------------------------- */

/* Reads a descriptor's variable-length size. Returns the header length, or 0
 * when the window does not hold it, or -1 when it is malformed. */
static int32_t den_m4a_desc_size(const uint8_t *p, uint32_t avail,
                                 uint32_t *size)
{
    uint32_t value = 0u;
    uint32_t i;

    for (i = 0u; i < 4u; i++)
    {
        if (i >= avail)
        {
            return 0;
        }
        value = (value << 7) | (uint32_t)(p[i] & 0x7fu);
        if ((p[i] & 0x80u) == 0u)
        {
            *size = value;
            return (int32_t)(i + 1u);
        }
    }
    return -1;
}

/* Copies the DecoderSpecificInfo out of an esds body. The descriptor tree is
 * two levels of interest and each level is a loop, so nothing recurses
 * (§13.5). Returns DEN_M4A_OK, DEN_M4A_BAD_CONFIG or DEN_M4A_BAD_CODEC. */
int32_t den_m4a_esds(den_m4a *m, const uint8_t *body, uint32_t len)
{
    uint32_t pos;
    const uint8_t *dcd = 0;
    uint32_t dcd_len = 0u;

    if (len < 5u)
    {
        return DEN_M4A_BAD_CONFIG;
    }

    /* Top level: find the ES_Descriptor (tag 3) or a bare
     * DecoderConfigDescriptor (tag 4). */
    pos = 4u;
    while ((pos + 2u) <= len)
    {
        uint32_t tag = body[pos];
        uint32_t dlen = 0u;
        int32_t hdr = den_m4a_desc_size(body + pos + 1u, len - pos - 1u,
                                        &dlen);
        uint32_t body_at;
        uint32_t body_end;

        if (hdr <= 0)
        {
            return DEN_M4A_BAD_CONFIG;
        }
        body_at = pos + 1u + (uint32_t)hdr;
        if (dlen > (len - body_at))
        {
            return DEN_M4A_BAD_CONFIG;
        }
        body_end = body_at + dlen;

        if (tag == 0x03u)
        {
            uint32_t flags;
            uint32_t q;

            if (dlen < 3u)
            {
                return DEN_M4A_BAD_CONFIG;
            }
            flags = body[body_at + 2u];
            q = body_at + 3u;
            if ((flags & 0x80u) != 0u)
            {
                q += 2u;
            }
            if ((flags & 0x40u) != 0u)
            {
                if (q >= body_end)
                {
                    return DEN_M4A_BAD_CONFIG;
                }
                q += 1u + (uint32_t)body[q];
            }
            if ((flags & 0x20u) != 0u)
            {
                q += 2u;
            }
            if ((q > body_end) || (q < body_at))
            {
                return DEN_M4A_BAD_CONFIG;
            }
            while ((q + 2u) <= body_end)
            {
                uint32_t inner = body[q];
                uint32_t ilen = 0u;
                int32_t ihdr = den_m4a_desc_size(body + q + 1u,
                                                 body_end - q - 1u, &ilen);
                uint32_t iat;

                if (ihdr <= 0)
                {
                    return DEN_M4A_BAD_CONFIG;
                }
                iat = q + 1u + (uint32_t)ihdr;
                if (ilen > (body_end - iat))
                {
                    return DEN_M4A_BAD_CONFIG;
                }
                if (inner == 0x04u)
                {
                    dcd = body + iat;
                    dcd_len = ilen;
                    break;
                }
                q = iat + ilen;
            }
            break;
        }
        if (tag == 0x04u)
        {
            dcd = body + body_at;
            dcd_len = dlen;
            break;
        }
        pos = body_end;
    }

    if ((dcd == 0) || (dcd_len < 13u))
    {
        return DEN_M4A_BAD_CONFIG;
    }
    if (dcd[0] != 0x40u)
    {
        return DEN_M4A_BAD_CODEC; /* not MPEG-4 audio */
    }

    /* The DCD payload is thirteen bytes before the nested descriptors. */
    pos = 13u;
    while ((pos + 2u) <= dcd_len)
    {
        uint32_t tag = dcd[pos];
        uint32_t dlen = 0u;
        int32_t hdr = den_m4a_desc_size(dcd + pos + 1u, dcd_len - pos - 1u,
                                        &dlen);
        uint32_t body_at;

        if (hdr <= 0)
        {
            return DEN_M4A_BAD_CONFIG;
        }
        body_at = pos + 1u + (uint32_t)hdr;
        if (dlen > (dcd_len - body_at))
        {
            return DEN_M4A_BAD_CONFIG;
        }
        if (tag == 0x05u)
        {
            uint32_t i;

            if ((dlen == 0u) || (dlen > DEN_M4A_MAX_CONFIG))
            {
                return DEN_M4A_BAD_CONFIG;
            }
            for (i = 0u; i < dlen; i++)
            {
                m->config[i] = dcd[body_at + i];
            }
            m->config_len = dlen;
            m->have_config = 1u;
            return DEN_M4A_OK;
        }
        pos = body_at + dlen;
    }

    return DEN_M4A_BAD_CONFIG;
}

/* --- the sample entry -------------------------------------------------- */

/* Reads the AudioSampleEntry fields that both codecs share. Returns 0 when
 * the body is too short or its version is not zero. */
int32_t den_m4a_sample_entry(den_m4a *m, const uint8_t *w,
                             uint32_t len, uint32_t pos,
                             uint32_t *channels, uint32_t *rate)
{
    (void)m;
    if ((len - pos) < 28u)
    {
        return 0;
    }
    if (den_m4a_be16(w + pos + 8u) != 0u)
    {
        return -1;
    }
    *channels = (uint32_t)den_m4a_be16(w + pos + 16u);
    *rate = den_m4a_be32(w + pos + 24u) >> 16;
    return 1;
}

/* --- iTunSMPB ---------------------------------------------------------- */

int32_t den_m4a_word_is(const uint8_t *text, uint32_t len,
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

/* The tag is four groups of hex: an unused first word, the encoder delay,
 * the end padding, and the valid sample count. CoreAudio and ffmpeg both
 * write that order; the ALAC decoder only ever used the fourth. */
void den_m4a_smpb(den_m4a *m, const uint8_t *text, uint32_t len)
{
    uint32_t fields[4] = { 0u, 0u, 0u, 0u };
    uint32_t field = 0u;
    uint32_t i;
    uint32_t digits = 0u;

    for (i = 0u; (i < len) && (field < 4u); i++)
    {
        uint8_t c = text[i];
        uint32_t digit;

        if ((c == (uint8_t)' ') || (c == 0u))
        {
            if (digits != 0u)
            {
                field += 1u;
                digits = 0u;
            }
            continue;
        }
        if ((c >= (uint8_t)'0') && (c <= (uint8_t)'9'))
        {
            digit = (uint32_t)(c - (uint8_t)'0');
        }
        else if ((c >= (uint8_t)'A') && (c <= (uint8_t)'F'))
        {
            digit = (uint32_t)(c - (uint8_t)'A') + 10u;
        }
        else if ((c >= (uint8_t)'a') && (c <= (uint8_t)'f'))
        {
            digit = (uint32_t)(c - (uint8_t)'a') + 10u;
        }
        else
        {
            break;
        }
        /* Eight significant hex digits fill a 32-bit field; a further
         * digit would shift nonzero bits out of the top and wrap modulo
         * 2^32, handing the layers below a value the tag never wrote.
         * Leading zeros are fine — encoders pad the valid count out to
         * sixteen digits — so the guard reads the accumulated value, not
         * the digit count. A field that would wrap refuses the record. */
        if (fields[field] > 0x0fffffffu)
        {
            return;
        }
        fields[field] = (fields[field] << 4) | digit;
        digits += 1u;
    }
    if (field < 3u)
    {
        return;
    }
    m->smpb_priming = fields[1];
    m->smpb_padding = fields[2];
    m->smpb_valid = fields[3];
    if (m->smpb_valid != 0u)
    {
        m->have_smpb = 1u;
    }
}
