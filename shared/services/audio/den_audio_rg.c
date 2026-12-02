/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_audio_rg.h"

#include "den_audio_fixed.h"

/* Exact rounded Q29(10^(d/20)) for integer d in -24..+12. */
static const int32_t s_rg_int_q29[37] = {
    33874264,   38007550,   42645172,   47848670,   53687091,   60237907,
    67588043,   75835032,   85088305,   95470649,   107119830,  120190426,
    134855876,  151310781,  169773489,  190488988,  213732160,  239811427,
    269072847,  301904700,  338742645,  380075499,  426451724,  478486704,
    536870912,  602379071,  675880434,  758350320,  850883054,  954706489,
    1071198299, 1201904259, 1348558759, 1513107815, 1697734891, 1904889879,
    2137321597
};

/* Exact rounded Q30(10^(t/200)) for t in 0..9 tenths of a dB. */
static const int32_t s_rg_tenth_q30[10] = {
    1073741824, 1086175168, 1098752484, 1111475438, 1124345717,
    1137365027, 1150535093, 1163857662, 1177334498, 1190967389
};

/* Exact rounded Q30(10^(h/2000)) for h in 0..9 hundredths of a dB. */
static const int32_t s_rg_hund_q30[10] = {
    1073741824, 1074978727, 1076217055, 1077456809, 1078697991,
    1079940603, 1081184647, 1082430123, 1083677035, 1084925383
};

static uint32_t rg_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t rg_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rg_syncsafe(const uint8_t *p)
{
    return (((uint32_t)(p[0] & 0x7Fu)) << 21) |
           (((uint32_t)(p[1] & 0x7Fu)) << 14) |
           (((uint32_t)(p[2] & 0x7Fu)) << 7) |
           ((uint32_t)(p[3] & 0x7Fu));
}

static uint8_t rg_upper(uint8_t c)
{
    if ((c >= (uint8_t)'a') && (c <= (uint8_t)'z'))
    {
        return (uint8_t)(c - (uint8_t)'a' + (uint8_t)'A');
    }
    return c;
}

static int32_t rg_ci_eq(const char *a, uint32_t a_len, const char *b)
{
    uint32_t i = 0u;

    while ((i < a_len) && (b[i] != '\0'))
    {
        if (rg_upper((uint8_t)a[i]) != rg_upper((uint8_t)b[i]))
        {
            return 0;
        }
        i++;
    }
    return (i == a_len) && (b[i] == '\0');
}

static int32_t rg_ci_prefix(const char *a, uint32_t a_len, const char *prefix,
                            uint32_t *out_prefix_len)
{
    uint32_t i = 0u;

    while (prefix[i] != '\0')
    {
        if (i >= a_len)
        {
            return 0;
        }
        if (rg_upper((uint8_t)a[i]) != rg_upper((uint8_t)prefix[i]))
        {
            return 0;
        }
        i++;
    }
    if (out_prefix_len != 0)
    {
        *out_prefix_len = i;
    }
    return 1;
}

static void rg_record_tag(den_audio_rg *out, const char *key, uint32_t key_len,
                          const char *val, uint32_t val_len)
{
    int32_t db = 0;
    int32_t q29 = 0;

    if ((out == 0) || (key == 0) || (val == 0) || (val_len == 0u))
    {
        return;
    }
    if (rg_ci_eq(key, key_len, "REPLAYGAIN_TRACK_GAIN") != 0)
    {
        if (den_audio_rg_parse_db(val, val_len, &db, &q29) != 0)
        {
            out->has_track = 1u;
            out->track_db_x100 = db;
            out->track_q29 = q29;
        }
    }
    else if (rg_ci_eq(key, key_len, "REPLAYGAIN_ALBUM_GAIN") != 0)
    {
        if (den_audio_rg_parse_db(val, val_len, &db, &q29) != 0)
        {
            out->has_album = 1u;
            out->album_db_x100 = db;
            out->album_q29 = q29;
        }
    }
}

void den_audio_rg_init(den_audio_rg *rg)
{
    if (rg == 0)
    {
        return;
    }
    rg->has_track = 0u;
    rg->has_album = 0u;
    rg->track_db_x100 = 0;
    rg->album_db_x100 = 0;
    rg->track_q29 = DEN_AUDIO_RG_UNITY_Q29;
    rg->album_q29 = DEN_AUDIO_RG_UNITY_Q29;
}

int32_t den_audio_rg_db_x100_to_q29(int32_t db_x100)
{
    int32_t shifted;
    int32_t whole_idx = 0;
    int32_t tenth = 0;
    int32_t hund;
    int64_t g;

    if (db_x100 <= DEN_AUDIO_RG_MIN_DB_X100)
    {
        return DEN_AUDIO_RG_MIN_Q29;
    }
    if (db_x100 >= DEN_AUDIO_RG_MAX_DB_X100)
    {
        return DEN_AUDIO_RG_MAX_Q29;
    }

    shifted = db_x100 - DEN_AUDIO_RG_MIN_DB_X100; /* 0..3600 */
    while (shifted >= 100)
    {
        shifted -= 100;
        whole_idx++;
    }
    hund = shifted;
    while (hund >= 10)
    {
        hund -= 10;
        tenth++;
    }

    g = (int64_t)s_rg_int_q29[whole_idx];
    if (tenth != 0)
    {
        g = den_audio_round_shift64(g * (int64_t)s_rg_tenth_q30[tenth], 30u);
    }
    if (hund != 0)
    {
        g = den_audio_round_shift64(g * (int64_t)s_rg_hund_q30[hund], 30u);
    }
    if (g < (int64_t)DEN_AUDIO_RG_MIN_Q29)
    {
        return DEN_AUDIO_RG_MIN_Q29;
    }
    if (g > (int64_t)DEN_AUDIO_RG_MAX_Q29)
    {
        return DEN_AUDIO_RG_MAX_Q29;
    }
    return (int32_t)g;
}

int32_t den_audio_rg_parse_db(const char *text, uint32_t len,
                              int32_t *out_db_x100, int32_t *out_q29)
{
    uint32_t i = 0u;
    int32_t sign = 1;
    int32_t whole = 0;
    int32_t frac = 0;
    int32_t frac_digits = 0;
    int32_t have_digit = 0;
    int32_t db_x100;

    if ((text == 0) || (len == 0u))
    {
        return 0;
    }
    while ((i < len) &&
           ((text[i] == ' ') || (text[i] == '\t') || (text[i] == '\0')))
    {
        i++;
    }
    if ((i < len) && ((text[i] == '-') || (text[i] == '+')))
    {
        if (text[i] == '-')
        {
            sign = -1;
        }
        i++;
    }
    while ((i < len) && (text[i] >= '0') && (text[i] <= '9'))
    {
        have_digit = 1;
        if (whole < 100)
        {
            whole = (whole * 10) + (int32_t)(text[i] - '0');
        }
        i++;
    }
    if ((i < len) && (text[i] == '.'))
    {
        i++;
        while ((i < len) && (text[i] >= '0') && (text[i] <= '9'))
        {
            have_digit = 1;
            if (frac_digits == 0)
            {
                frac = (int32_t)(text[i] - '0') * 10;
            }
            else if (frac_digits == 1)
            {
                frac += (int32_t)(text[i] - '0');
            }
            frac_digits++;
            i++;
        }
    }
    if (have_digit == 0)
    {
        return 0;
    }

    db_x100 = sign * ((whole * 100) + frac);
    if (db_x100 < DEN_AUDIO_RG_MIN_DB_X100)
    {
        db_x100 = DEN_AUDIO_RG_MIN_DB_X100;
    }
    else if (db_x100 > DEN_AUDIO_RG_MAX_DB_X100)
    {
        db_x100 = DEN_AUDIO_RG_MAX_DB_X100;
    }
    if (out_db_x100 != 0)
    {
        *out_db_x100 = db_x100;
    }
    if (out_q29 != 0)
    {
        *out_q29 = den_audio_rg_db_x100_to_q29(db_x100);
    }
    return 1;
}

static uint32_t rg_decode_text(const uint8_t *src, uint32_t src_len,
                               uint8_t encoding, char *dst, uint32_t dst_cap,
                               uint32_t *out_next_src)
{
    uint32_t out_len = 0u;
    uint32_t i = 0u;

    if ((encoding == 0u) || (encoding == 3u))
    {
        while ((i < src_len) && (src[i] != 0u))
        {
            if (out_len < dst_cap)
            {
                dst[out_len++] = (char)src[i];
            }
            i++;
        }
        if ((i < src_len) && (src[i] == 0u))
        {
            i++;
        }
        if (out_next_src != 0)
        {
            *out_next_src = i;
        }
        return out_len;
    }

    /* UTF-16 (enc 1 with optional BOM, enc 2 big endian, enc 1..2 little/big). */
    if ((src_len >= 2u) &&
        (((src[0] == 0xFFu) && (src[1] == 0xFEu)) ||
         ((src[0] == 0xFEu) && (src[1] == 0xFFu))))
    {
        uint8_t le = (src[0] == 0xFFu) ? 1u : 0u;
        i = 2u;
        while ((i + 1u) < src_len)
        {
            uint16_t u = le ? (uint16_t)((uint16_t)src[i] |
                                         ((uint16_t)src[i + 1u] << 8))
                            : (uint16_t)(((uint16_t)src[i] << 8) |
                                         (uint16_t)src[i + 1u]);
            i += 2u;
            if (u == 0u)
            {
                break;
            }
            if ((u < 128u) && (out_len < dst_cap))
            {
                dst[out_len++] = (char)(uint8_t)u;
            }
        }
        if (out_next_src != 0)
        {
            *out_next_src = i;
        }
        return out_len;
    }

    while ((i + 1u) < src_len)
    {
        uint16_t u = (encoding == 2u)
                         ? (uint16_t)(((uint16_t)src[i] << 8) |
                                      (uint16_t)src[i + 1u])
                         : (uint16_t)((uint16_t)src[i] |
                                      ((uint16_t)src[i + 1u] << 8));
        i += 2u;
        if (u == 0u)
        {
            break;
        }
        if ((u < 128u) && (out_len < dst_cap))
        {
            dst[out_len++] = (char)(uint8_t)u;
        }
    }
    if (out_next_src != 0)
    {
        *out_next_src = i;
    }
    return out_len;
}

static void rg_scan_id3v2(const uint8_t *buf, uint32_t len, den_audio_rg *out)
{
    uint8_t ver;
    uint8_t flags;
    uint32_t tag_size;
    uint32_t pos = 10u;
    uint32_t end;

    if (len < 10u)
    {
        return;
    }
    if ((buf[0] != (uint8_t)'I') || (buf[1] != (uint8_t)'D') ||
        (buf[2] != (uint8_t)'3'))
    {
        return;
    }
    ver = buf[3];
    if ((ver != 3u) && (ver != 4u))
    {
        return;
    }
    flags = buf[5];
    tag_size = rg_syncsafe(buf + 6u);
    end = (tag_size <= (len - 10u)) ? (10u + tag_size) : len;

    if ((flags & 0x40u) != 0u)
    {
        uint32_t ext;
        if ((pos + 4u) > end)
        {
            return;
        }
        ext = (ver == 4u) ? rg_syncsafe(buf + pos) : (rg_be32(buf + pos) + 4u);
        if (ext > (end - pos))
        {
            return;
        }
        pos += ext;
    }

    while ((pos + 10u) <= end)
    {
        uint32_t fsize;
        uint32_t body_pos;

        if (buf[pos] == 0u)
        {
            break;
        }
        fsize = (ver == 4u) ? rg_syncsafe(buf + pos + 4u)
                            : rg_be32(buf + pos + 4u);
        body_pos = pos + 10u;
        if ((fsize == 0u) || (fsize > (end - body_pos)))
        {
            break;
        }
        if ((buf[pos] == (uint8_t)'T') && (buf[pos + 1u] == (uint8_t)'X') &&
            (buf[pos + 2u] == (uint8_t)'X') && (buf[pos + 3u] == (uint8_t)'X') &&
            (fsize >= 2u))
        {
            uint8_t enc = buf[body_pos];
            char key[48];
            char val[48];
            uint32_t next_off = 0u;
            uint32_t klen = rg_decode_text(buf + body_pos + 1u, fsize - 1u,
                                           enc, key, (uint32_t)sizeof(key),
                                           &next_off);
            uint32_t vlen = 0u;

            if (next_off < (fsize - 1u))
            {
                vlen = rg_decode_text(buf + body_pos + 1u + next_off,
                                      (fsize - 1u) - next_off, enc,
                                      val, (uint32_t)sizeof(val), 0);
            }
            rg_record_tag(out, key, klen, val, vlen);
        }
        pos = body_pos + fsize;
    }
}

static void rg_scan_vorbis(const uint8_t *buf, uint32_t len, den_audio_rg *out)
{
    uint32_t pos = 0u;
    uint32_t vlen;
    uint32_t count;
    uint32_t i;

    if (len < 8u)
    {
        return;
    }
    vlen = rg_le32(buf);
    pos = 4u;
    if (vlen > (len - pos))
    {
        return;
    }
    pos += vlen;
    if ((len - pos) < 4u)
    {
        return;
    }
    count = rg_le32(buf + pos);
    pos += 4u;
    if (count > 256u)
    {
        count = 256u;
    }

    for (i = 0u; (i < count) && ((pos + 4u) <= len); i++)
    {
        uint32_t clen = rg_le32(buf + pos);
        const char *entry;
        uint32_t plen = 0u;

        pos += 4u;
        if (clen > (len - pos))
        {
            break;
        }
        entry = (const char *)(const void *)(buf + pos);
        if (rg_ci_prefix(entry, clen, "REPLAYGAIN_TRACK_GAIN=", &plen) != 0)
        {
            int32_t db = 0;
            int32_t q29 = 0;
            if (den_audio_rg_parse_db(entry + plen, clen - plen, &db, &q29) != 0)
            {
                out->has_track = 1u;
                out->track_db_x100 = db;
                out->track_q29 = q29;
            }
        }
        else if (rg_ci_prefix(entry, clen, "REPLAYGAIN_ALBUM_GAIN=", &plen) != 0)
        {
            int32_t db = 0;
            int32_t q29 = 0;
            if (den_audio_rg_parse_db(entry + plen, clen - plen, &db, &q29) != 0)
            {
                out->has_album = 1u;
                out->album_db_x100 = db;
                out->album_q29 = q29;
            }
        }
        pos += clen;
    }
}

static void rg_scan_flac(const uint8_t *buf, uint32_t len, den_audio_rg *out)
{
    uint32_t pos = 4u;

    if ((len < 8u) || (buf[0] != (uint8_t)'f') || (buf[1] != (uint8_t)'L') ||
        (buf[2] != (uint8_t)'a') || (buf[3] != (uint8_t)'C'))
    {
        return;
    }
    while ((pos + 4u) <= len)
    {
        uint8_t last = (buf[pos] & 0x80u) != 0u ? 1u : 0u;
        uint8_t type = (uint8_t)(buf[pos] & 0x7Fu);
        uint32_t blen = ((uint32_t)buf[pos + 1u] << 16) |
                        ((uint32_t)buf[pos + 2u] << 8) |
                        (uint32_t)buf[pos + 3u];
        pos += 4u;
        if (blen > (len - pos))
        {
            break;
        }
        if (type == 4u)
        {
            rg_scan_vorbis(buf + pos, blen, out);
        }
        pos += blen;
        if (last != 0u)
        {
            break;
        }
    }
}

static void rg_scan_mp4_freeform(const uint8_t *buf, uint32_t len,
                                 den_audio_rg *out)
{
    uint32_t pos = 0u;
    const char *name = 0;
    uint32_t name_len = 0u;
    const char *data = 0;
    uint32_t data_len = 0u;

    while ((pos + 8u) <= len)
    {
        uint32_t asize = rg_be32(buf + pos);
        uint32_t atype = rg_be32(buf + pos + 4u);

        if ((asize < 8u) || (asize > (len - pos)))
        {
            break;
        }
        if ((atype == 0x6E616D65u) && (asize > 12u)) /* 'name' */
        {
            name = (const char *)(const void *)(buf + pos + 12u);
            name_len = asize - 12u;
        }
        else if ((atype == 0x64617461u) && (asize > 16u)) /* 'data' */
        {
            data = (const char *)(const void *)(buf + pos + 16u);
            data_len = asize - 16u;
        }
        pos += asize;
    }
    if ((name != 0) && (data != 0))
    {
        rg_record_tag(out, name, name_len, data, data_len);
    }
}

static void rg_scan_mp4_atoms(const uint8_t *buf, uint32_t len,
                              den_audio_rg *out)
{
    /* Bounded iterative walk over moov/udta/meta/ilst without recursion (§13.5). */
    uint32_t stack_start[6];
    uint32_t stack_end[6];
    uint32_t depth = 1u;

    stack_start[0] = 0u;
    stack_end[0] = len;

    while (depth > 0u)
    {
        uint32_t pos = stack_start[depth - 1u];
        uint32_t end = stack_end[depth - 1u];
        uint32_t asize;
        uint32_t atype;
        uint32_t body;

        if ((pos + 8u) > end)
        {
            depth--;
            continue;
        }
        asize = rg_be32(buf + pos);
        atype = rg_be32(buf + pos + 4u);
        if ((asize < 8u) || (asize > (end - pos)))
        {
            depth--;
            continue;
        }
        stack_start[depth - 1u] = pos + asize;
        body = pos + 8u;

        if (atype == 0x2D2D2D2Du) /* '----' */
        {
            rg_scan_mp4_freeform(buf + body, asize - 8u, out);
            continue;
        }
        if ((atype == 0x6D6F6F76u) || (atype == 0x75647461u) ||
            (atype == 0x696C7374u)) /* 'moov', 'udta', 'ilst' */
        {
            if (depth < 6u)
            {
                stack_start[depth] = body;
                stack_end[depth] = pos + asize;
                depth++;
            }
        }
        else if (atype == 0x6D657461u) /* 'meta' (4-byte full-box flags) */
        {
            if ((asize > 12u) && (depth < 6u))
            {
                stack_start[depth] = body + 4u;
                stack_end[depth] = pos + asize;
                depth++;
            }
        }
    }
}

static void rg_scan_wav(const uint8_t *buf, uint32_t len, den_audio_rg *out)
{
    uint32_t pos = 12u;

    if ((len < 20u) || (buf[0] != (uint8_t)'R') || (buf[1] != (uint8_t)'I') ||
        (buf[2] != (uint8_t)'F') || (buf[3] != (uint8_t)'F') ||
        (buf[8] != (uint8_t)'W') || (buf[9] != (uint8_t)'A') ||
        (buf[10] != (uint8_t)'V') || (buf[11] != (uint8_t)'E'))
    {
        return;
    }
    while ((pos + 8u) <= len)
    {
        uint32_t csize = rg_le32(buf + pos + 4u);
        uint32_t body = pos + 8u;
        uint32_t step;

        if ((buf[pos] == (uint8_t)'i') && (buf[pos + 1u] == (uint8_t)'d') &&
            (buf[pos + 2u] == (uint8_t)'3') && (buf[pos + 3u] == (uint8_t)' '))
        {
            uint32_t avail = len - body;
            rg_scan_id3v2(buf + body, (csize < avail) ? csize : avail, out);
        }
        step = csize + (csize & 1u);
        if (step > (len - body))
        {
            break;
        }
        pos = body + step;
    }
}

void den_audio_rg_scan_header(const uint8_t *buf, uint32_t len,
                              den_audio_rg *out)
{
    if ((buf == 0) || (out == 0) || (len == 0u))
    {
        return;
    }
    den_audio_rg_init(out);

    if ((len >= 10u) && (buf[0] == (uint8_t)'I') &&
        (buf[1] == (uint8_t)'D') && (buf[2] == (uint8_t)'3'))
    {
        rg_scan_id3v2(buf, len, out);
    }
    else if ((len >= 4u) && (buf[0] == (uint8_t)'f') &&
             (buf[1] == (uint8_t)'L') && (buf[2] == (uint8_t)'a') &&
             (buf[3] == (uint8_t)'C'))
    {
        rg_scan_flac(buf, len, out);
    }
    else if ((len >= 12u) && (buf[0] == (uint8_t)'R') &&
             (buf[1] == (uint8_t)'I') && (buf[2] == (uint8_t)'F') &&
             (buf[3] == (uint8_t)'F'))
    {
        rg_scan_wav(buf, len, out);
    }
    else if (len >= 12u)
    {
        rg_scan_mp4_atoms(buf, len, out);
    }
}
