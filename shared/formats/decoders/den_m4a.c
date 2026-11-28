/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_m4a.c — the MPEG-4 audio container walk, one module for two codecs.
 *
 * Provenance (§12.5: the decoders are the one place Rockbox's code is
 * carried; §3.1.2: one module, one implementation):
 *
 *   Rockbox master be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf, whose
 *   libm4a/demux.c and libm4a/m4a.h are the knowledge of how an .m4a carries
 *   audio. The atom walk (moov/trak/mdia/minf/stbl/stsd, the `alac`/`mp4a`
 *   sample entries, `esds`, and mdat) and the sample tables (stts, stsc,
 *   stco/co64, stsz) were rewritten here as a fed state machine with
 *   fixed-size tables. Rockbox's qtmovie_read owns a file handle and walks
 *   the atom tree recursively; §11.13 says a decoder owns no I/O, and §13.5
 *   bans recursion, so this is the knowledge rather than the stream API.
 *
 * Deviations, each a decision this repository made:
 *
 *   - moov before mdat only. A fed walk cannot seek back to a table it has
 *     passed, and guessing is worse than a refusal. CoreAudio's afconvert
 *     writes the optimized layout; the sync writes the same.
 *   - 32-bit chunk offsets only. A co64 table is refused with the layout
 *     error rather than truncated; a single 16-bit track larger than 4 GiB
 *     is six hours of audio.
 *   - One audio track. A second `stbl` or a second sample entry is refused:
 *     the device's index decides which file plays, not a muxer's alternate
 *     language track.
 *   - iTunSMPB's priming, padding and valid sample count are all exposed.
 *     ALAC uses the valid count and ignores the rest; AAC-LC needs the
 *     priming to drop the encoder's delay and the valid count to stop on the
 *     last real sample (§11.8, §11.3).
 *   - The AudioSpecificConfig is carried, not interpreted beyond object
 *     type, rate and channel count. HE-AAC is refused by den_aac, which owns
 *     that vocabulary.
 *
 * Constraints: no heap (§12.10: the caller owns the struct), no recursion
 * (§13.5: the atom containers are an explicit array of eight ends), no
 * floating point and no divide (§11.4; every table is an integer read), C99
 * and fixed-width types at the boundary (§13.7).
 */

#include "den_m4a.h"

/* --- the atom types this module reads, four bytes big endian as an int --- */

#define DEN_M4A_CC(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define DEN_M4A_MOOV DEN_M4A_CC('m', 'o', 'o', 'v')
#define DEN_M4A_TRAK DEN_M4A_CC('t', 'r', 'a', 'k')
#define DEN_M4A_MDIA DEN_M4A_CC('m', 'd', 'i', 'a')
#define DEN_M4A_MINF DEN_M4A_CC('m', 'i', 'n', 'f')
#define DEN_M4A_STBL DEN_M4A_CC('s', 't', 'b', 'l')
#define DEN_M4A_STSD DEN_M4A_CC('s', 't', 's', 'd')
#define DEN_M4A_STTS DEN_M4A_CC('s', 't', 't', 's')
#define DEN_M4A_STSC DEN_M4A_CC('s', 't', 's', 'c')
#define DEN_M4A_STCO DEN_M4A_CC('s', 't', 'c', 'o')
#define DEN_M4A_CO64 DEN_M4A_CC('c', 'o', '6', '4')
#define DEN_M4A_STSZ DEN_M4A_CC('s', 't', 's', 'z')
#define DEN_M4A_ALAC DEN_M4A_CC('a', 'l', 'a', 'c')
#define DEN_M4A_MP4A DEN_M4A_CC('m', 'p', '4', 'a')
#define DEN_M4A_ESDS DEN_M4A_CC('e', 's', 'd', 's')
#define DEN_M4A_MDAT DEN_M4A_CC('m', 'd', 'a', 't')
#define DEN_M4A_UDTA DEN_M4A_CC('u', 'd', 't', 'a')
#define DEN_M4A_META DEN_M4A_CC('m', 'e', 't', 'a')
#define DEN_M4A_ILST DEN_M4A_CC('i', 'l', 's', 't')
#define DEN_M4A_DASHES DEN_M4A_CC('-', '-', '-', '-')
#define DEN_M4A_NAME DEN_M4A_CC('n', 'a', 'm', 'e')
#define DEN_M4A_DATA DEN_M4A_CC('d', 'a', 't', 'a')

/* The feed state machine. */
#define DEN_M4A_S_HEADER 0u
#define DEN_M4A_S_SKIP 1u
#define DEN_M4A_S_COOKIE 2u
#define DEN_M4A_S_STTS 3u
#define DEN_M4A_S_STSC 4u
#define DEN_M4A_S_STCO 5u
#define DEN_M4A_S_STSZ 6u
#define DEN_M4A_S_AUDIO 7u

/* --- big-endian reads, for the container only --------------------------- */

static uint16_t den_m4a_be16(const uint8_t *p)
{
    return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static uint32_t den_m4a_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t den_m4a_be64(const uint8_t *p)
{
    return ((uint64_t)den_m4a_be32(p) << 32) | (uint64_t)den_m4a_be32(p + 4);
}

/* --- stsc is a run-length table ---------------------------------------- */

static uint32_t den_m4a_stsc_samples(const den_m4a *m, uint32_t chunk)
{
    uint32_t i;
    uint32_t samples = 0u;

    for (i = 0u; i < m->stsc_count; i++)
    {
        if (m->stsc_first[i] <= chunk)
        {
            samples = m->stsc_samples[i];
        }
        else
        {
            break;
        }
    }
    return samples;
}

/* --- one atom header ---------------------------------------------------- */

/* Returns >0 with the header length when the window has one, 0 when the
 * window is too short, -1 when the size is impossible. */
static int32_t den_m4a_atom_header(const uint8_t *w, uint32_t avail,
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

/* Drops the containers the window position has reached. Returns 0 when the
 * stack is consistent, -1 when a position has run past a container's end. */
static int32_t den_m4a_pop(den_m4a *m, uint64_t abs)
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
static int32_t den_m4a_esds(den_m4a *m, const uint8_t *body, uint32_t len)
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

/* --- the AudioSpecificConfig's first two fields ----------------------- */

/* The rate table is the MPEG-4 one; the three values §11.5 plays are marked
 * in den_aac. This module only reports what the file says. */
static const uint32_t den_m4a_rates[13] =
{
    96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u,
    22050u, 16000u, 12000u, 11025u, 8000u, 7350u
};

static void den_m4a_config_info(den_m4a *m)
{
    uint32_t bits;
    uint32_t object_type;
    uint32_t sf_index;
    uint32_t channels;

    if (m->config_len < 1u)
    {
        return;
    }
    bits = (uint32_t)m->config[0] << 8;
    if (m->config_len > 1u)
    {
        bits |= (uint32_t)m->config[1];
    }
    object_type = bits >> 11;
    sf_index = (bits >> 7) & 0x0fu;
    channels = (bits >> 3) & 0x0fu;
    m->bps = 16u;
    m->channels = (uint8_t)channels;
    if ((object_type == 5u) || (object_type == 29u))
    {
        /* The extension rate is signalled after the core rate; den_aac
         * refuses the object type, so the rate here is informational. */
        return;
    }
    if (sf_index < 13u)
    {
        m->sample_rate = den_m4a_rates[sf_index];
    }
}

/* --- the sample entry -------------------------------------------------- */

/* Reads the AudioSampleEntry fields that both codecs share. Returns 0 when
 * the body is too short or its version is not zero. */
static int32_t den_m4a_sample_entry(den_m4a *m, const uint8_t *w,
                                    uint32_t len, uint32_t pos,
                                    uint32_t *channels, uint32_t *rate)
{
    if ((len - pos) < 10u)
    {
        return 0;
    }
    if (den_m4a_be16(w + pos + 8u) != 0u)
    {
        return -1;
    }
    *channels = (uint32_t)den_m4a_be16(w + pos + 16u);
    *rate = den_m4a_be32(w + pos + 24u) >> 16;
    (void)m;
    return 1;
}

/* --- the packet handoff ------------------------------------------------- */

static int32_t den_m4a_feed_packet(den_m4a *m, const uint8_t *w, uint32_t len,
                                   uint32_t *pos)
{
    for (;;)
    {
        uint64_t here;
        uint64_t target;
        uint32_t size;
        uint32_t avail;
        uint32_t i;

        if (m->packet_index >= m->packet_count)
        {
            return DEN_M4A_DONE;
        }
        if (m->chunk_index >= m->chunk_count)
        {
            return DEN_M4A_BAD_LAYOUT; /* the chunk map does not reach stsz */
        }

        here = m->file_pos + (uint64_t)(*pos);
        target = m->chunk_offset[m->chunk_index];

        if (m->frame_in_chunk == 0u)
        {
            if ((target < m->mdat_body) ||
                ((m->mdat_end != 0u) && (target >= m->mdat_end)))
            {
                return DEN_M4A_BAD_LAYOUT;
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
                return (m->finished != 0u) ? DEN_M4A_BAD_LAYOUT : DEN_M4A_MORE;
            }
            if (here > target)
            {
                return DEN_M4A_BAD_LAYOUT;
            }

            m->samples_in_chunk = den_m4a_stsc_samples(m,
                                                       m->chunk_index + 1u);
            if (m->samples_in_chunk > (m->packet_count - m->packet_index))
            {
                m->samples_in_chunk = m->packet_count - m->packet_index;
            }
            if (m->samples_in_chunk == 0u)
            {
                m->chunk_index += 1u;
                continue;
            }
        }

        size = (m->fixed_size != 0u) ? m->fixed_size
                                     : (uint32_t)m->packet_sizes[m->packet_index];
        if ((size == 0u) || (size > DEN_M4A_MAX_PACKET))
        {
            return DEN_M4A_BAD_PACKET;
        }
        avail = len - *pos;
        if (avail < size)
        {
            return (m->finished != 0u) ? DEN_M4A_BAD_LAYOUT : DEN_M4A_MORE;
        }

        for (i = 0u; i < size; i++)
        {
            m->packet[i] = w[*pos + i];
        }
        for (i = 0u; i < DEN_M4A_INPUT_PADDING; i++)
        {
            m->packet[size + i] = 0u;
        }

        *pos += size;
        m->packet_bytes = size;
        m->packet_ready = 1u;
        m->packet_index += 1u;
        m->frame_in_chunk += 1u;
        if (m->frame_in_chunk == m->samples_in_chunk)
        {
            m->chunk_index += 1u;
            m->frame_in_chunk = 0u;
        }
        return DEN_M4A_OK;
    }
}

/* Skips `n` bytes of the window, or as much as it holds. Returns 1 when the
 * whole skip is done, 0 when the window ended first. */
static int32_t den_m4a_skip(den_m4a *m, uint32_t len, uint32_t *pos,
                            uint64_t n)
{
    uint32_t avail = len - *pos;
    uint32_t take = (n < (uint64_t)avail) ? (uint32_t)n : avail;

    *pos += take;
    m->skip_left -= (uint64_t)take;
    return (m->skip_left == 0u) ? 1 : 0;
}

/* --- iTunSMPB ---------------------------------------------------------- */

static int32_t den_m4a_word_is(const uint8_t *text, uint32_t len,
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
static void den_m4a_smpb(den_m4a *m, const uint8_t *text, uint32_t len)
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

/* --- the public seam --------------------------------------------------- */

void den_m4a_init(den_m4a *m)
{
    if (m == 0)
    {
        return;
    }
    m->codec = (uint8_t)DEN_M4A_CODEC_NONE;
    m->channels = 0u;
    m->bps = 0u;
    m->finished = 0u;
    m->packet_ready = 0u;
    m->have_cookie = 0u;
    m->have_config = 0u;
    m->have_stts = 0u;
    m->have_stsc = 0u;
    m->have_stco = 0u;
    m->have_stsz = 0u;
    m->have_smpb = 0u;
    m->want_smpb = 0u;
    m->atom_depth = 0u;
    m->seen_stbl = 0u;
    m->audio_started = 0u;
    m->sample_rate = 0u;
    m->total_samples = 0u;
    m->stts_total = 0u;
    m->smpb_priming = 0u;
    m->smpb_padding = 0u;
    m->smpb_valid = 0u;
    m->packet_count = 0u;
    m->packet_index = 0u;
    m->packet_bytes = 0u;
    m->fixed_size = 0u;
    m->cookie_len = 0u;
    m->config_len = 0u;
    m->state = (uint8_t)DEN_M4A_S_HEADER;
    m->file_pos = 0u;
    m->mdat_body = 0u;
    m->mdat_end = 0u;
    m->skip_left = 0u;
    m->table_left = 0u;
    m->table_index = 0u;
    m->table_sum = 0u;
    m->atom_type = 0u;
    m->chunk_index = 0u;
    m->chunk_count = 0u;
    m->samples_in_chunk = 0u;
    m->frame_in_chunk = 0u;
    m->stsc_count = 0u;
}

int32_t den_m4a_feed(den_m4a *m, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed)
{
    uint32_t pos = 0u;
    uint64_t abs;
    uint64_t size;
    uint32_t type;
    uint32_t header;

#define DEN_M4A_LEAVE(status)        \
    do                                \
    {                                 \
        *consumed = pos;              \
        m->file_pos += (uint64_t)pos; \
        return (status);              \
    } while (0)

    if (consumed == 0)
    {
        return DEN_M4A_BAD;
    }
    *consumed = 0u;
    if ((m == 0) || ((bytes == 0) && (len != 0u)))
    {
        return DEN_M4A_BAD;
    }
    m->packet_ready = 0u;

    for (;;)
    {
        abs = m->file_pos + (uint64_t)pos;

        if (m->state == DEN_M4A_S_AUDIO)
        {
            int32_t status = den_m4a_feed_packet(m, bytes, len, &pos);

            DEN_M4A_LEAVE(status);
        }

        if (m->state == DEN_M4A_S_SKIP)
        {
            if (den_m4a_skip(m, len, &pos, m->skip_left) == 0)
            {
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            m->state = (uint8_t)DEN_M4A_S_HEADER;
            continue;
        }

        if (m->state == DEN_M4A_S_COOKIE)
        {
            uint32_t i;

            if ((len - pos) < DEN_M4A_MAX_COOKIE)
            {
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            for (i = 0u; i < DEN_M4A_MAX_COOKIE; i++)
            {
                m->cookie[i] = bytes[pos + i];
            }
            m->cookie_len = DEN_M4A_MAX_COOKIE;
            m->have_cookie = 1u;
            pos += DEN_M4A_MAX_COOKIE;
            m->state = (uint8_t)DEN_M4A_S_HEADER;
            continue;
        }

        if (m->state == DEN_M4A_S_STTS)
        {
            uint32_t take;

            if (m->table_left == 0u)
            {
                if ((m->table_sum == 0u) || (m->table_sum > 0xffffffffu))
                {
                    DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                }
                m->stts_total = (uint32_t)m->table_sum;
                m->have_stts = 1u;
                m->state = (uint8_t)DEN_M4A_S_HEADER;
                continue;
            }
            take = (len - pos) / 8u;
            if (take == 0u)
            {
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (take > DEN_M4A_STTS_SLICE)
            {
                take = DEN_M4A_STTS_SLICE;
            }
            if (take > m->table_left)
            {
                take = m->table_left;
            }
            {
                uint32_t i;

                for (i = 0u; i < take; i++)
                {
                    uint64_t samples = den_m4a_be32(bytes + pos);
                    uint64_t duration = den_m4a_be32(bytes + pos + 4u);
                    uint64_t sum = samples * duration;

                    m->table_sum += sum;
                    if (m->table_sum > 0xffffffffu)
                    {
                        pos += 8u * i;
                        DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                    }
                    pos += 8u;
                }
            }
            m->table_left -= take;
            if (m->table_left != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_OK);
            }
            continue;
        }

        if (m->state == DEN_M4A_S_STSC)
        {
            uint32_t take;

            if (m->table_left == 0u)
            {
                if (m->stsc_count == 0u)
                {
                    DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                }
                m->have_stsc = 1u;
                m->state = (uint8_t)DEN_M4A_S_HEADER;
                continue;
            }
            take = (len - pos) / 12u;
            if (take == 0u)
            {
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (take > DEN_M4A_STSC_SLICE)
            {
                take = DEN_M4A_STSC_SLICE;
            }
            if (take > m->table_left)
            {
                take = m->table_left;
            }
            {
                uint32_t i;

                for (i = 0u; i < take; i++)
                {
                    uint32_t first = den_m4a_be32(bytes + pos);
                    uint32_t samples = den_m4a_be32(bytes + pos + 4u);

                    if ((first == 0u) ||
                        ((m->stsc_count > 0u) &&
                         (first <= m->stsc_first[m->stsc_count - 1u])) ||
                        (samples == 0u))
                    {
                        pos += 12u * i;
                        DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                    }
                    m->stsc_first[m->stsc_count] = first;
                    m->stsc_samples[m->stsc_count] = samples;
                    m->stsc_count += 1u;
                    pos += 12u;
                }
            }
            m->table_left -= take;
            if (m->table_left != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_OK);
            }
            continue;
        }

        if ((m->state == DEN_M4A_S_STCO) || (m->state == DEN_M4A_S_STSZ))
        {
            uint32_t take;

            if (m->table_left == 0u)
            {
                if (m->state == DEN_M4A_S_STCO)
                {
                    if (m->chunk_count == 0u)
                    {
                        DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                    }
                    m->have_stco = 1u;
                }
                else
                {
                    if (m->packet_count == 0u)
                    {
                        DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                    }
                    m->have_stsz = 1u;
                }
                m->state = (uint8_t)DEN_M4A_S_HEADER;
                continue;
            }
            take = (len - pos) / 4u;
            if (take == 0u)
            {
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (take > ((m->state == DEN_M4A_S_STCO) ? DEN_M4A_STCO_SLICE
                                                     : DEN_M4A_STSZ_SLICE))
            {
                take = (m->state == DEN_M4A_S_STCO) ? DEN_M4A_STCO_SLICE
                                                    : DEN_M4A_STSZ_SLICE;
            }
            if (take > m->table_left)
            {
                take = m->table_left;
            }
            {
                uint32_t i;

                for (i = 0u; i < take; i++)
                {
                    if (m->state == DEN_M4A_S_STCO)
                    {
                        m->chunk_offset[m->table_index] =
                            (uint64_t)den_m4a_be32(bytes + pos);
                    }
                    else
                    {
                        uint32_t packet_size = den_m4a_be32(bytes + pos);

                        if (packet_size > DEN_M4A_MAX_PACKET)
                        {
                            pos += 4u * i;
                            DEN_M4A_LEAVE(DEN_M4A_BAD_PACKET);
                        }
                        m->packet_sizes[m->table_index] =
                            (uint16_t)packet_size;
                    }
                    m->table_index += 1u;
                    pos += 4u;
                }
            }
            m->table_left -= take;
            if (m->table_left != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_OK);
            }
            continue;
        }

        /* --- the atom header ------------------------------------------- */
        if (m->state != DEN_M4A_S_HEADER)
        {
            DEN_M4A_LEAVE(DEN_M4A_BAD);
        }

        if (den_m4a_pop(m, abs) != 0)
        {
            DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
        }
        abs = m->file_pos + (uint64_t)pos;
        if (m->atom_depth > 0u)
        {
            uint64_t end = m->atom_end[m->atom_depth - 1u];

            if ((end > abs) && ((end - abs) < 8u))
            {
                uint32_t take = (uint32_t)(end - abs);

                if ((len - pos) < take)
                {
                    DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                      : DEN_M4A_MORE);
                }
                pos += take;
                continue; /* pop at the top of the loop */
            }
        }

        {
            int32_t got = den_m4a_atom_header(bytes + pos, len - pos, &size,
                                              &type, &header);

            if (got == 0)
            {
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (got < 0)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
        }
        if (size == 0u)
        {
            if (m->atom_depth == 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            size = m->atom_end[m->atom_depth - 1u] - abs;
            if ((size == 0u) || (size < (uint64_t)header))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
        }
        if ((m->atom_depth > 0u) &&
            ((abs + size) > m->atom_end[m->atom_depth - 1u]))
        {
            DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
        }

        pos += header;
        m->atom_type = type;

        if ((type == DEN_M4A_MOOV) || (type == DEN_M4A_TRAK) ||
            (type == DEN_M4A_MDIA) || (type == DEN_M4A_MINF) ||
            (type == DEN_M4A_STBL) || (type == DEN_M4A_UDTA) ||
            (type == DEN_M4A_ILST) || (type == DEN_M4A_DASHES))
        {
            if (m->atom_depth >= DEN_M4A_MAX_DEPTH)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if (type == DEN_M4A_STBL)
            {
                if (m->seen_stbl != 0u)
                {
                    DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
                }
                m->seen_stbl = 1u;
            }
            m->atom_end[m->atom_depth] = abs + size;
            m->atom_depth = (uint8_t)(m->atom_depth + 1u);
            continue;
        }

        if (type == DEN_M4A_META)
        {
            if (m->atom_depth >= DEN_M4A_MAX_DEPTH)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->atom_end[m->atom_depth] = abs + size;
            m->atom_depth = (uint8_t)(m->atom_depth + 1u);
            m->skip_left = 4u; /* version/flags, then the item list */
            m->state = (uint8_t)DEN_M4A_S_SKIP;
            continue;
        }

        if ((type == DEN_M4A_NAME) || (type == DEN_M4A_DATA))
        {
            uint64_t body64 = size - (uint64_t)header;
            uint32_t body;

            if (body64 > 512u)
            {
                if (type == DEN_M4A_DATA)
                {
                    m->want_smpb = 0u;
                }
                m->skip_left = body64;
                m->state = (uint8_t)DEN_M4A_S_SKIP;
                continue;
            }
            body = (uint32_t)body64;
            if ((len - pos) < body)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (type == DEN_M4A_NAME)
            {
                m->want_smpb = (body >= 12u) &&
                               (den_m4a_word_is(bytes + pos + 4u,
                                                body - 4u, "iTunSMPB"));
            }
            else if (m->want_smpb != 0u)
            {
                if (body > 8u)
                {
                    den_m4a_smpb(m, bytes + pos + 8u, body - 8u);
                }
                m->want_smpb = 0u;
            }
            pos += body;
            continue;
        }

        if (type == DEN_M4A_STSD)
        {
            if (m->atom_depth >= DEN_M4A_MAX_DEPTH)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->atom_end[m->atom_depth] = abs + size;
            m->atom_depth = (uint8_t)(m->atom_depth + 1u);
            m->skip_left = 8u; /* version/flags + entry count */
            m->state = (uint8_t)DEN_M4A_S_SKIP;
            continue;
        }

        if ((type == DEN_M4A_ALAC) || (type == DEN_M4A_MP4A))
        {
            uint32_t channels = 0u;
            uint32_t rate = 0u;
            int32_t entry;

            if ((type == DEN_M4A_ALAC) && (size == 36u))
            {
                m->state = (uint8_t)DEN_M4A_S_COOKIE;
                continue;
            }
            if (size < 36u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if (m->atom_depth >= DEN_M4A_MAX_DEPTH)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if ((len - pos) < 28u)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            entry = den_m4a_sample_entry(m, bytes, len, pos, &channels,
                                         &rate);
            if (entry < 0)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if (m->codec == DEN_M4A_CODEC_NONE)
            {
                m->codec = (type == DEN_M4A_ALAC) ? (uint8_t)DEN_M4A_CODEC_ALAC
                                                 : (uint8_t)DEN_M4A_CODEC_AAC;
                m->channels = (uint8_t)channels;
                m->sample_rate = rate;
                m->bps = 16u;
            }
            else if (((type == DEN_M4A_ALAC) &&
                      (m->codec != DEN_M4A_CODEC_ALAC)) ||
                     ((type == DEN_M4A_MP4A) &&
                      (m->codec != DEN_M4A_CODEC_AAC)))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_CODEC);
            }
            m->atom_end[m->atom_depth] = abs + size;
            m->atom_depth = (uint8_t)(m->atom_depth + 1u);
            m->skip_left = 28u;
            m->state = (uint8_t)DEN_M4A_S_SKIP;
            continue;
        }

        if (type == DEN_M4A_ESDS)
        {
            uint64_t body64 = size - (uint64_t)header;
            uint32_t body;

            if (body64 > 512u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_CONFIG);
            }
            body = (uint32_t)body64;
            if ((len - pos) < body)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            {
                int32_t status = den_m4a_esds(m, bytes + pos, body);

                if (status != DEN_M4A_OK)
                {
                    pos += body;
                    DEN_M4A_LEAVE(status);
                }
                den_m4a_config_info(m);
            }
            pos += body;
            continue;
        }

        if (type == DEN_M4A_STTS)
        {
            if ((len - pos) < 8u)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (m->have_stts != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->table_left = den_m4a_be32(bytes + pos + 4u);
            m->table_index = 0u;
            m->table_sum = 0u;
            pos += 8u;
            if (m->table_left == 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->state = (uint8_t)DEN_M4A_S_STTS;
            continue;
        }

        if (type == DEN_M4A_STSC)
        {
            if ((len - pos) < 8u)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (m->have_stsc != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->stsc_count = 0u;
            m->table_left = den_m4a_be32(bytes + pos + 4u);
            m->table_index = 0u;
            pos += 8u;
            if ((m->table_left == 0u) || (m->table_left > DEN_M4A_MAX_STSC))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->state = (uint8_t)DEN_M4A_S_STSC;
            continue;
        }

        if ((type == DEN_M4A_STCO) || (type == DEN_M4A_CO64))
        {
            if ((len - pos) < 8u)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (m->have_stco != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->chunk_count = den_m4a_be32(bytes + pos + 4u);
            m->table_left = m->chunk_count;
            m->table_index = 0u;
            m->chunk_index = 0u;
            pos += 8u;
            if ((m->chunk_count == 0u) ||
                (m->chunk_count > DEN_M4A_MAX_CHUNKS))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if (type == DEN_M4A_CO64)
            {
                /* co64 entries are 8 bytes; this walk carries 32-bit file
                 * positions, so the table is refused rather than truncated. */
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->state = (uint8_t)DEN_M4A_S_STCO;
            continue;
        }

        if (type == DEN_M4A_STSZ)
        {
            uint32_t fixed;
            uint32_t count;

            if ((len - pos) < 12u)
            {
                pos -= header;
                DEN_M4A_LEAVE((m->finished != 0u) ? DEN_M4A_BAD_LAYOUT
                                                  : DEN_M4A_MORE);
            }
            if (m->have_stsz != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            fixed = den_m4a_be32(bytes + pos + 4u);
            count = den_m4a_be32(bytes + pos + 8u);
            pos += 12u;
            if ((count == 0u) || (count > DEN_M4A_MAX_PACKETS))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_PACKETS);
            }
            m->packet_count = count;
            m->fixed_size = fixed;
            m->table_index = 0u;
            if (fixed != 0u)
            {
                if (fixed > DEN_M4A_MAX_PACKET)
                {
                    DEN_M4A_LEAVE(DEN_M4A_BAD_PACKET);
                }
                m->table_left = 0u;
                m->have_stsz = 1u;
                m->state = (uint8_t)DEN_M4A_S_HEADER;
            }
            else
            {
                m->table_left = count;
                m->state = (uint8_t)DEN_M4A_S_STSZ;
            }
            continue;
        }

        if (type == DEN_M4A_MDAT)
        {
            if ((m->codec == DEN_M4A_CODEC_NONE) ||
                (m->have_stts == 0u) || (m->have_stsc == 0u) ||
                (m->have_stco == 0u) || (m->have_stsz == 0u))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if ((m->codec == DEN_M4A_CODEC_ALAC) && (m->have_cookie == 0u))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_CONFIG);
            }
            if ((m->codec == DEN_M4A_CODEC_AAC) && (m->have_config == 0u))
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_CONFIG);
            }
            m->total_samples = m->stts_total;
            if ((m->have_smpb != 0u) && (m->smpb_valid != 0u) &&
                (m->smpb_valid <= m->stts_total))
            {
                m->total_samples = m->smpb_valid;
            }
            if (m->total_samples == 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            m->mdat_body = abs + (uint64_t)header;
            m->mdat_end = abs + size;
            m->audio_started = 1u;
            m->state = (uint8_t)DEN_M4A_S_AUDIO;
            continue;
        }

        /* every other atom is skipped whole */
        if (size > (uint64_t)header)
        {
            m->skip_left = size - (uint64_t)header;
            m->state = (uint8_t)DEN_M4A_S_SKIP;
        }
        continue;
    }

#undef DEN_M4A_LEAVE
}

void den_m4a_finish(den_m4a *m)
{
    if (m == 0)
    {
        return;
    }
    m->finished = 1u;
}
