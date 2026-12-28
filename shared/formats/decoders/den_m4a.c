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
 *
 * The module is two translation units, and this is the one that walks a window
 * and yields: the fed state machine, the one slice skeleton every table shares,
 * and the packet path. The atom helpers — the big-endian reads, one atom
 * header, the container stack, the `esds` descriptor walk, the sample entry and
 * iTunSMPB — are in "m4a/den_m4a_atom.c", behind "m4a/den_m4a_atom.h". The
 * split is a split and not a rewrite: no function changed shape, and mk/audio.mk
 * names both objects and offers both to the export check.
 */

#include "den_m4a.h"

/* The atom helpers this file calls, from the module's other translation unit.
 * Internal: den_m4a.h is what a caller includes, and it stays four verbs. */
#include "m4a/den_m4a_atom.h"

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
#define DEN_M4A_EDTS DEN_M4A_CC('e', 'd', 't', 's')
#define DEN_M4A_ELST DEN_M4A_CC('e', 'l', 's', 't')
#define DEN_M4A_MVHD DEN_M4A_CC('m', 'v', 'h', 'd')
#define DEN_M4A_MDHD DEN_M4A_CC('m', 'd', 'h', 'd')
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

/* One bounded slice of whichever table the walk is reading. The four tables
 * are the same loop — take as many whole entries as the window, the per-table
 * slice cap and the entries left allow, then read each one — and they were four
 * copies that had drifted apart. The one that mattered was the refusal path:
 * `*pos` had already advanced past every accepted entry, and the copy added
 * their width a second time, so `*consumed` named bytes the walk never read.
 * Here `*pos` advances only after an entry has been accepted.
 *
 * Returns 1 when entries were accepted, 0 when the window holds no whole entry,
 * and the named refusal of the entry that failed; the failing entry is not
 * consumed and its table is not mutated. */
static int32_t den_m4a_slice(den_m4a *m, const uint8_t *w, uint32_t len,
                             uint32_t *pos)
{
    uint32_t width;
    uint32_t cap;
    uint32_t take;
    uint32_t i;

    switch (m->state)
    {
    case DEN_M4A_S_STTS:
        width = 8u;
        cap = DEN_M4A_STTS_SLICE;
        take = (len - *pos) >> 3;
        break;
    case DEN_M4A_S_STSC:
        width = 12u;
        cap = DEN_M4A_STSC_SLICE;
        take = (len - *pos) / 12u;
        break;
    case DEN_M4A_S_STCO:
        width = 4u;
        cap = DEN_M4A_STCO_SLICE;
        take = (len - *pos) >> 2;
        break;
    case DEN_M4A_S_STSZ:
        width = 4u;
        cap = DEN_M4A_STSZ_SLICE;
        take = (len - *pos) >> 2;
        break;
    default:
        return DEN_M4A_BAD;
    }

    if (take == 0u)
    {
        return 0;
    }
    if (take > cap)
    {
        take = cap;
    }
    if (take > m->table_left)
    {
        take = m->table_left;
    }

    for (i = 0u; i < take; i++)
    {
        switch (m->state)
        {
        case DEN_M4A_S_STTS:
        {
            uint64_t samples = den_m4a_be32(w + *pos);
            uint64_t duration = den_m4a_be32(w + *pos + 4u);
            uint64_t sum = samples * duration;

            if ((m->table_sum > 0xffffffffull) ||
                (sum > (0xffffffffull - m->table_sum)))
            {
                return DEN_M4A_BAD_LAYOUT;
            }
            m->table_sum += sum;
            break;
        }
        case DEN_M4A_S_STSC:
        {
            uint32_t first = den_m4a_be32(w + *pos);
            uint32_t samples = den_m4a_be32(w + *pos + 4u);

            if ((first == 0u) ||
                ((m->stsc_count > 0u) &&
                 (first <= m->stsc_first[m->stsc_count - 1u])) ||
                (samples == 0u))
            {
                return DEN_M4A_BAD_LAYOUT;
            }
            m->stsc_first[m->stsc_count] = first;
            m->stsc_samples[m->stsc_count] = samples;
            m->stsc_count += 1u;
            break;
        }
        case DEN_M4A_S_STCO:
            m->chunk_offset[m->table_index] =
                (uint64_t)den_m4a_be32(w + *pos);
            break;
        default: /* DEN_M4A_S_STSZ */
        {
            uint32_t packet_size = den_m4a_be32(w + *pos);

            if (packet_size > DEN_M4A_MAX_PACKET)
            {
                return DEN_M4A_BAD_PACKET;
            }
            m->packet_sizes[m->table_index] = (uint16_t)packet_size;
            break;
        }
        }
        m->table_index += 1u;
        *pos += width;
    }

    m->table_left -= take;
    return 1;
}

/* The window ended before a whole entry. Every table gives the same answer, and
 * a finished input is a truncated table rather than a reason to keep asking. */
static int32_t den_m4a_short(const den_m4a *m)
{
    return (m->finished != 0u) ? DEN_M4A_BAD_LAYOUT : DEN_M4A_MORE;
}

/* --- the edit list and the two timescales ------------------------------ */

/* Reads the timescale at its version's offset (16 bytes of dates in v1,
 * 8 in v0, after the version/flags word). 0 when the body does not hold
 * one, which the fallback reads as refused rather than as a guess. */
static uint32_t den_m4a_timescale(const uint8_t *body, uint32_t len)
{
    uint32_t off;

    if (len < 4u)
    {
        return 0u;
    }
    if (body[0] == 1u)
    {
        off = 20u;
    }
    else if (body[0] == 0u)
    {
        off = 12u;
    }
    else
    {
        return 0u;
    }
    if ((off + 4u) > len)
    {
        return 0u;
    }
    return den_m4a_be32(body + off);
}

/* One edit list, in the trak being walked. Only the single-entry,
 * non-empty, normal-rate shape qualifies; anything else is recorded as
 * seen-and-bad so the fallback stays off instead of guessing which of
 * several edits, or which fraction of a rate, the file meant. */
static void den_m4a_parse_elst(den_m4a *m, const uint8_t *body, uint32_t len)
{
    uint32_t count;
    uint32_t entry_bytes;
    const uint8_t *entry;
    uint64_t segment;
    int64_t media;
    int32_t rate_int;
    uint32_t rate_frac;

    m->trak_elst_seen = 1u;
    m->trak_elst_bad = 1u;
    if (len < 8u)
    {
        return;
    }
    if (body[0] == 1u)
    {
        entry_bytes = 20u;
    }
    else if (body[0] == 0u)
    {
        entry_bytes = 12u;
    }
    else
    {
        return;
    }
    count = den_m4a_be32(body + 4u);
    if ((count != 1u) || (len < (8u + entry_bytes)))
    {
        return;
    }
    entry = body + 8u;
    if (body[0] == 1u)
    {
        segment = ((uint64_t)den_m4a_be32(entry) << 32) |
                  (uint64_t)den_m4a_be32(entry + 4u);
        media = (int64_t)(((uint64_t)den_m4a_be32(entry + 8u) << 32) |
                          (uint64_t)den_m4a_be32(entry + 12u));
        rate_int = (int32_t)(int16_t)(((uint32_t)entry[16] << 8) |
                                      (uint32_t)entry[17]);
        rate_frac = ((uint32_t)entry[18] << 8) | (uint32_t)entry[19];
    }
    else
    {
        segment = (uint64_t)den_m4a_be32(entry);
        media = (int64_t)(int32_t)den_m4a_be32(entry + 4u);
        rate_int = (int32_t)(int16_t)(((uint32_t)entry[8] << 8) |
                                      (uint32_t)entry[9]);
        rate_frac = ((uint32_t)entry[10] << 8) | (uint32_t)entry[11];
    }
    if ((segment == 0u) || (media < 0) || (rate_int != 1) ||
        (rate_frac != 0u))
    {
        return;
    }
    m->trak_elst_seg = segment;
    m->trak_elst_media = media;
    m->trak_elst_bad = 0u;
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
    m->have_elst = 0u;
    m->trak_has_audio = 0u;
    m->trak_elst_seen = 0u;
    m->trak_elst_bad = 0u;
    m->trak_media_seen = 0u;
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
    m->elst_priming = 0u;
    m->elst_valid = 0u;
    m->movie_timescale = 0u;
    m->trak_media_ts = 0u;
    m->trak_elst_seg = 0u;
    m->trak_elst_media = 0;
    m->packet_count = 0u;
    m->packet_index = 0u;
    m->packet_bytes = 0u;
    m->fixed_size = 0u;
    m->config_len = 0u;
    m->state = (uint8_t)DEN_M4A_S_HEADER;
    m->file_pos = 0u;
    m->mdat_body = 0u;
    m->mdat_end = 0u;
    m->skip_left = 0u;
    m->table_left = 0u;
    m->table_index = 0u;
    m->table_sum = 0u;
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
            m->have_cookie = 1u;
            pos += DEN_M4A_MAX_COOKIE;
            m->state = (uint8_t)DEN_M4A_S_HEADER;
            continue;
        }

        if (m->state == DEN_M4A_S_STTS)
        {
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
            {
                int32_t got = den_m4a_slice(m, bytes, len, &pos);

                if (got < 0)
                {
                    DEN_M4A_LEAVE(got);
                }
                if (got == 0)
                {
                    DEN_M4A_LEAVE(den_m4a_short(m));
                }
            }
            if (m->table_left != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_OK);
            }
            continue;
        }

        if (m->state == DEN_M4A_S_STSC)
        {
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
            {
                int32_t got = den_m4a_slice(m, bytes, len, &pos);

                if (got < 0)
                {
                    DEN_M4A_LEAVE(got);
                }
                if (got == 0)
                {
                    DEN_M4A_LEAVE(den_m4a_short(m));
                }
            }
            if (m->table_left != 0u)
            {
                DEN_M4A_LEAVE(DEN_M4A_OK);
            }
            continue;
        }

        if ((m->state == DEN_M4A_S_STCO) || (m->state == DEN_M4A_S_STSZ))
        {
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
            {
                int32_t got = den_m4a_slice(m, bytes, len, &pos);

                if (got < 0)
                {
                    DEN_M4A_LEAVE(got);
                }
                if (got == 0)
                {
                    DEN_M4A_LEAVE(den_m4a_short(m));
                }
            }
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

        if ((type == DEN_M4A_MOOV) || (type == DEN_M4A_TRAK) ||
            (type == DEN_M4A_MDIA) || (type == DEN_M4A_MINF) ||
            (type == DEN_M4A_STBL) || (type == DEN_M4A_UDTA) ||
            (type == DEN_M4A_EDTS) || (type == DEN_M4A_ILST) ||
            (type == DEN_M4A_DASHES))
        {
            if (m->atom_depth >= DEN_M4A_MAX_DEPTH)
            {
                DEN_M4A_LEAVE(DEN_M4A_BAD_LAYOUT);
            }
            if (type == DEN_M4A_TRAK)
            {
                /* A new trak starts with no edit list and no media
                 * timescale of its own; what an earlier trak recorded
                 * belongs to that trak and is never carried over. */
                m->trak_has_audio = 0u;
                m->trak_elst_seen = 0u;
                m->trak_elst_bad = 0u;
                m->trak_elst_seg = 0u;
                m->trak_elst_media = 0;
                m->trak_media_ts = 0u;
                m->trak_media_seen = 0u;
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
                m->trak_has_audio = 1u;
            }
            else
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
            }
            pos += body;
            continue;
        }

        if ((type == DEN_M4A_ELST) || (type == DEN_M4A_MVHD) ||
            (type == DEN_M4A_MDHD))
        {
            uint64_t body64 = size - (uint64_t)header;
            uint32_t body;

            if (body64 > 512u)
            {
                if (type == DEN_M4A_ELST)
                {
                    m->trak_elst_seen = 1u;
                    m->trak_elst_bad = 1u;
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
            if (type == DEN_M4A_ELST)
            {
                den_m4a_parse_elst(m, bytes + pos, body);
            }
            else if (type == DEN_M4A_MVHD)
            {
                uint32_t timescale = den_m4a_timescale(bytes + pos, body);

                if (timescale != 0u)
                {
                    if ((m->movie_timescale != 0u) &&
                        (m->movie_timescale != timescale))
                    {
                        m->movie_timescale = 0u; /* two movies: no guess */
                    }
                    else
                    {
                        m->movie_timescale = timescale;
                    }
                }
            }
            else
            {
                uint32_t timescale = den_m4a_timescale(bytes + pos, body);

                if (timescale == 0u)
                {
                    m->trak_media_seen = 0u;
                }
                else if ((m->trak_media_seen != 0u) &&
                         (m->trak_media_ts != timescale))
                {
                    m->trak_media_seen = 0u; /* two media clocks: no guess */
                }
                else
                {
                    m->trak_media_ts = timescale;
                    m->trak_media_seen = 1u;
                }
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
            /* The edit-list fallback qualifies only whole: the accepted
             * audio trak's single normal-rate entry, equal and non-zero
             * movie/media timescales that are also the sample rate (so
             * the segment is already in samples and no divide is asked
             * for), and priming plus valid inside the stts window.
             * Anything else leaves have_elst at 0 and the file plays as
             * it did: iTunSMPB when present, else stts. */
            m->have_elst = 0u;
            m->elst_priming = 0u;
            m->elst_valid = 0u;
            if ((m->codec == DEN_M4A_CODEC_AAC) &&
                (m->trak_has_audio != 0u) &&
                (m->trak_elst_seen != 0u) && (m->trak_elst_bad == 0u) &&
                (m->movie_timescale != 0u) &&
                (m->trak_media_seen != 0u) &&
                (m->trak_media_ts == m->movie_timescale) &&
                (m->trak_media_ts == m->sample_rate) &&
                (m->trak_elst_seg != 0u) &&
                (m->trak_elst_media >= 0) &&
                (m->trak_elst_seg <= (uint64_t)m->stts_total) &&
                ((uint64_t)m->trak_elst_media <=
                 (uint64_t)m->stts_total - m->trak_elst_seg))
            {
                m->have_elst = 1u;
                m->elst_priming = (uint32_t)m->trak_elst_media;
                m->elst_valid = (uint32_t)m->trak_elst_seg;
            }
            /* iTunSMPB is honoured only when its whole window fits the
             * sample table: priming plus valid no larger than stts,
             * compared in 64 bits so an oversized hex field cannot wrap
             * past the check (the edit-list fallback above makes the same
             * containment demand). A record that fails is dropped here,
             * once, so the container's total, the AAC stage, the feed
             * termination and the seek all see the same answer and fall
             * back together instead of disagreeing about the window. */
            if ((m->have_smpb != 0u) &&
                (((uint64_t)m->smpb_priming + (uint64_t)m->smpb_valid) >
                 (uint64_t)m->stts_total))
            {
                m->have_smpb = 0u;
            }
            m->total_samples = m->stts_total;
            if ((m->have_smpb != 0u) && (m->smpb_valid != 0u))
            {
                m->total_samples = m->smpb_valid;
            }
            else if (m->have_elst != 0u)
            {
                m->total_samples = m->elst_valid;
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

int32_t den_m4a_seek_packet(den_m4a *m, uint32_t target_packet,
                            uint64_t *out_file_offset)
{
    uint32_t pkt = 0u;
    uint32_t c = 0u;
    uint32_t spc = 0u;
    uint32_t frame_in_chunk = 0u;
    uint64_t in_chunk_bytes = 0u;
    uint32_t i;

    if ((m == 0) || (out_file_offset == 0) || (m->audio_started == 0u) ||
        (m->have_stco == 0u) || (m->have_stsc == 0u) || (m->have_stsz == 0u))
    {
        return DEN_M4A_BAD_LAYOUT;
    }
    if (target_packet >= m->packet_count)
    {
        m->packet_index = m->packet_count;
        m->chunk_index = m->chunk_count;
        m->samples_in_chunk = 0u;
        m->frame_in_chunk = 0u;
        m->packet_ready = 0u;
        m->finished = 0u;
        m->file_pos = m->mdat_end;
        m->state = (uint8_t)DEN_M4A_S_AUDIO;
        *out_file_offset = m->mdat_end;
        return DEN_M4A_OK;
    }

    while (c < m->chunk_count)
    {
        spc = den_m4a_stsc_samples(m, c + 1u);
        if (spc > (m->packet_count - pkt))
        {
            spc = m->packet_count - pkt;
        }
        if ((spc != 0u) && (target_packet < (pkt + spc)))
        {
            break;
        }
        pkt += spc;
        c += 1u;
    }
    if ((c >= m->chunk_count) || (spc == 0u))
    {
        return DEN_M4A_BAD_LAYOUT;
    }

    frame_in_chunk = target_packet - pkt;
    if (m->fixed_size != 0u)
    {
        in_chunk_bytes = (uint64_t)m->fixed_size * (uint64_t)frame_in_chunk;
    }
    else
    {
        for (i = pkt; i < target_packet; i++)
        {
            in_chunk_bytes += (uint64_t)m->packet_sizes[i];
        }
    }

    *out_file_offset = m->chunk_offset[c] + in_chunk_bytes;
    m->chunk_index = c;
    m->samples_in_chunk = spc;
    m->frame_in_chunk = frame_in_chunk;
    m->packet_index = target_packet;
    m->file_pos = *out_file_offset;
    m->packet_ready = 0u;
    m->finished = 0u;
    m->state = (uint8_t)DEN_M4A_S_AUDIO;
    return DEN_M4A_OK;
}
