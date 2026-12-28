/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_test.h"

#include "den_audio_eq.h"
#include "den_audio_rg.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static void rg_put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void rg_put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void rg_put_syncsafe(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)((value >> 21) & 0x7Fu);
    p[1] = (uint8_t)((value >> 14) & 0x7Fu);
    p[2] = (uint8_t)((value >> 7) & 0x7Fu);
    p[3] = (uint8_t)(value & 0x7Fu);
}

static uint32_t rg_build_id3(uint8_t *out, uint8_t version,
                             uint32_t apic_body, const char *txxx,
                             uint32_t tlen)
{
    uint32_t tag_body = 10u + apic_body + 10u + tlen;
    uint32_t frame;

    memset(out, 0, 10u + tag_body);
    memcpy(out, "ID3", 3u);
    out[3] = version;
    /* Tag size is synchsafe in v2.3 (§3.1) and v2.4 alike; only the frame
     * sizes below differ (BE32 for v2.3, synchsafe for v2.4). */
    rg_put_syncsafe(out + 6u, tag_body);
    memcpy(out + 10u, "APIC", 4u);
    if (version == 4u)
    {
        rg_put_syncsafe(out + 14u, apic_body);
    }
    else
    {
        rg_put_be32(out + 14u, apic_body);
    }
    frame = 10u + 10u + apic_body;
    memcpy(out + frame, "TXXX", 4u);
    if (version == 4u)
    {
        rg_put_syncsafe(out + frame + 4u, tlen);
    }
    else
    {
        rg_put_be32(out + frame + 4u, tlen);
    }
    memcpy(out + frame + 10u, txxx, tlen);
    return 10u + tag_body;
}

static uint32_t rg_build_id3_txxx(uint8_t *out, uint8_t version,
                                  const char *txxx, uint32_t tlen)
{
    uint32_t tag_body = 10u + tlen;

    memset(out, 0, 10u + tag_body);
    memcpy(out, "ID3", 3u);
    out[3] = version;
    rg_put_syncsafe(out + 6u, tag_body);
    memcpy(out + 10u, "TXXX", 4u);
    if (version == 4u)
    {
        rg_put_syncsafe(out + 14u, tlen);
    }
    else
    {
        rg_put_be32(out + 14u, tlen);
    }
    memcpy(out + 20u, txxx, tlen);
    return 10u + tag_body;
}

static uint32_t rg_build_mp4(uint8_t *out, uint32_t cover_body)
{
    static const char nm[] = "replaygain_track_gain";
    static const char dt[] = "-4.10 dB";
    uint32_t nm_box = 12u + (uint32_t)strlen(nm);
    uint32_t dt_box = 16u + (uint32_t)strlen(dt);
    uint32_t ff_box = 8u + nm_box + dt_box;
    uint32_t covr_box = 8u + cover_body;
    uint32_t ilst_box = 8u + covr_box + ff_box;
    uint32_t meta_box = 12u + ilst_box;
    uint32_t udta_box = 8u + meta_box;
    uint32_t moov_box = 8u + udta_box;
    uint32_t p = 0u;

    memset(out, 0, moov_box);
    rg_put_be32(out + p, moov_box);
    memcpy(out + p + 4u, "moov", 4u);
    p += 8u;
    rg_put_be32(out + p, udta_box);
    memcpy(out + p + 4u, "udta", 4u);
    p += 8u;
    rg_put_be32(out + p, meta_box);
    memcpy(out + p + 4u, "meta", 4u);
    p += 12u;
    rg_put_be32(out + p, ilst_box);
    memcpy(out + p + 4u, "ilst", 4u);
    p += 8u;
    rg_put_be32(out + p, covr_box);
    memcpy(out + p + 4u, "covr", 4u);
    p += covr_box;
    rg_put_be32(out + p, ff_box);
    memcpy(out + p + 4u, "----", 4u);
    p += 8u;
    rg_put_be32(out + p, nm_box);
    memcpy(out + p + 4u, "name", 4u);
    memcpy(out + p + 12u, nm, strlen(nm));
    p += nm_box;
    rg_put_be32(out + p, dt_box);
    memcpy(out + p + 4u, "data", 4u);
    out[p + 11u] = 1u;
    memcpy(out + p + 16u, dt, strlen(dt));
    p += dt_box;
    return p;
}

static int case_db_table_accuracy(void)
{
    int32_t db;

    for (db = -2400; db <= 1200; db += 25)
    {
        int32_t q29 = den_audio_rg_db_x100_to_q29(db);
        double expected = pow(10.0, ((double)db / 100.0) / 20.0) * 536870912.0;
        double actual = (double)q29;
        double rel_err = fabs(actual - expected) / expected;

        CHECK(q29 >= DEN_AUDIO_RG_MIN_Q29);
        CHECK(q29 <= DEN_AUDIO_RG_MAX_Q29);
        CHECK(rel_err < 0.0001); /* strictly better than 0.001 dB */
    }

    CHECK_EQ(den_audio_rg_db_x100_to_q29(0), DEN_AUDIO_RG_UNITY_Q29);
    CHECK_EQ(den_audio_rg_db_x100_to_q29(-3000), DEN_AUDIO_RG_MIN_Q29);
    CHECK_EQ(den_audio_rg_db_x100_to_q29(2400), DEN_AUDIO_RG_MAX_Q29);
    return 0;
}

static int case_parse_db_strings(void)
{
    int32_t db = 0;
    int32_t q29 = 0;

    CHECK(den_audio_rg_parse_db("-6.50 dB", 8u, &db, &q29) == 1);
    CHECK_EQ(db, -650);

    CHECK(den_audio_rg_parse_db("  +3.2 dB", 9u, &db, &q29) == 1);
    CHECK_EQ(db, 320);

    CHECK(den_audio_rg_parse_db("0", 1u, &db, &q29) == 1);
    CHECK_EQ(db, 0);
    CHECK_EQ(q29, DEN_AUDIO_RG_UNITY_Q29);

    CHECK(den_audio_rg_parse_db("-30.00 dB", 9u, &db, &q29) == 1);
    CHECK_EQ(db, DEN_AUDIO_RG_MIN_DB_X100);
    CHECK_EQ(q29, DEN_AUDIO_RG_MIN_Q29);

    CHECK(den_audio_rg_parse_db("not-a-number", 12u, &db, &q29) == 0);
    CHECK(den_audio_rg_parse_db("", 0u, &db, &q29) == 0);
    return 0;
}

static int case_id3v2_scan(void)
{
    uint8_t buf[256];
    uint32_t pos = 10u;
    den_audio_rg rg;
    den_audio_eq eq;

    memset(buf, 0, sizeof(buf));
    /* ID3v2.3 header: its tag size is synchsafe (§3.1), like v2.4; only the
     * frame sizes below are plain big-endian in v2.3. */
    memcpy(buf, "ID3\x03\x00\x00", 6u);
    /* TXXX Latin-1: REPLAYGAIN_TRACK_GAIN\0-7.45 dB */
    {
        const char body[] = "\x00REPLAYGAIN_TRACK_GAIN\0-7.45 dB";
        uint32_t blen = (uint32_t)(sizeof(body) - 1u);
        memcpy(buf + pos, "TXXX", 4u);
        buf[pos + 4u] = 0u;
        buf[pos + 5u] = 0u;
        buf[pos + 6u] = 0u;
        buf[pos + 7u] = (uint8_t)blen;
        memcpy(buf + pos + 10u, body, blen);
        pos += 10u + blen;
    }
    /* TXXX UTF-16LE with BOM: replaygain_album_gain -> +1.50 dB */
    {
        const uint8_t key[] = {
            0x01u, 0xFFu, 0xFEu,
            'r', 0, 'e', 0, 'p', 0, 'l', 0, 'a', 0, 'y', 0, 'g', 0,
            'a', 0, 'i', 0, 'n', 0, '_', 0, 'a', 0, 'l', 0, 'b', 0,
            'u', 0, 'm', 0, '_', 0, 'g', 0, 'a', 0, 'i', 0, 'n', 0,
            0, 0,
            0xFFu, 0xFEu,
            '+', 0, '1', 0, '.', 0, '5', 0, '0', 0
        };
        uint32_t blen = (uint32_t)sizeof(key);
        memcpy(buf + pos, "TXXX", 4u);
        buf[pos + 7u] = (uint8_t)blen;
        memcpy(buf + pos + 10u, key, blen);
        pos += 10u + blen;
    }
    rg_put_syncsafe(buf + 6u, pos - 10u);

    den_audio_rg_scan_header(buf, pos, &rg);
    CHECK(rg.has_track == 1u);
    CHECK(rg.has_album == 1u);
    CHECK_EQ(rg.track_db_x100, -745);
    CHECK_EQ(rg.album_db_x100, 150);

    /* Forward directly to EQ stage (§11.12). */
    CHECK(den_audio_eq_init(&eq, 44100u) == 1);
    CHECK(den_audio_eq_set_enabled(&eq, 1u) == 1);
    CHECK(den_audio_eq_set_replaygain(&eq, rg.track_q29, 1u) == 1);
    CHECK(den_audio_eq_set_replaygain(&eq, rg.album_q29, 1u) == 1);
    return 0;
}

static int case_flac_mp4_wav_scan(void)
{
    /* FLAC VorbisComment block (type 4, last=1) */
    uint8_t flac_buf[128];
    const char *vendor = "denpod";
    const char *vc1 = "REPLAYGAIN_TRACK_GAIN=-5.25 dB";
    const char *vc2 = "replaygain_album_gain=-6.00 dB";
    uint32_t p = 8u;
    den_audio_rg rg;

    memset(flac_buf, 0, sizeof(flac_buf));
    memcpy(flac_buf, "fLaC", 4u);
    flac_buf[p++] = 6u; flac_buf[p++] = 0; flac_buf[p++] = 0; flac_buf[p++] = 0;
    memcpy(flac_buf + p, vendor, 6u); p += 6u;
    flac_buf[p++] = 2u; flac_buf[p++] = 0; flac_buf[p++] = 0; flac_buf[p++] = 0;
    {
        uint32_t l1 = (uint32_t)strlen(vc1);
        uint32_t l2 = (uint32_t)strlen(vc2);
        flac_buf[p++] = (uint8_t)l1; flac_buf[p++] = 0; flac_buf[p++] = 0; flac_buf[p++] = 0;
        memcpy(flac_buf + p, vc1, l1); p += l1;
        flac_buf[p++] = (uint8_t)l2; flac_buf[p++] = 0; flac_buf[p++] = 0; flac_buf[p++] = 0;
        memcpy(flac_buf + p, vc2, l2); p += l2;
    }
    flac_buf[4] = 0x84u; /* last + type 4 */
    flac_buf[5] = 0u;
    flac_buf[6] = 0u;
    flac_buf[7] = (uint8_t)(p - 8u);

    den_audio_rg_scan_header(flac_buf, p, &rg);
    CHECK(rg.has_track == 1u);
    CHECK(rg.has_album == 1u);
    CHECK_EQ(rg.track_db_x100, -525);
    CHECK_EQ(rg.album_db_x100, -600);

    /* MP4 moov -> udta -> meta -> ilst -> ---- (name + data) */
    {
        uint8_t mp4[256];
        uint32_t q = rg_build_mp4(mp4, 0u);

        den_audio_rg_scan_header(mp4, q, &rg);
        CHECK(rg.has_track == 1u);
        CHECK_EQ(rg.track_db_x100, -410);
    }

    /* RIFF WAVE with an id3  chunk */
    {
        uint8_t wav[128];
        const char txxx[] = "\x00REPLAYGAIN_ALBUM_GAIN\0-2.75 dB";
        uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
        uint32_t id3_len = 20u + tlen;

        memset(wav, 0, sizeof(wav));
        memcpy(wav, "RIFF", 4u);
        memcpy(wav + 8, "WAVE", 4u);
        memcpy(wav + 12, "id3 ", 4u);
        rg_put_le32(wav + 16u, id3_len);
        memcpy(wav + 20, "ID3\x03\x00\x00", 6u);
        rg_put_syncsafe(wav + 26u, 10u + tlen);
        memcpy(wav + 30, "TXXX", 4u);
        rg_put_be32(wav + 34u, tlen);
        memcpy(wav + 40, txxx, tlen);

        den_audio_rg_scan_header(wav, 20u + id3_len, &rg);
        CHECK(rg.has_album == 1u);
        CHECK_EQ(rg.album_db_x100, -275);
    }
    return 0;
}

struct rg_mem
{
    const uint8_t *bytes;
    uint32_t size;
    uint64_t limit;
    uint32_t reads;
    uint64_t max_end;
    uint8_t over_limit;
};

static int rg_mem_read(void *context, uint64_t offset, void *buffer,
                       uint32_t length)
{
    struct rg_mem *m = (struct rg_mem *)context;

    if ((offset > (uint64_t)m->size)
        || ((uint64_t)length > (uint64_t)m->size - offset))
    {
        return -1;
    }
    if ((m->limit != 0u)
        && ((offset > m->limit)
            || ((uint64_t)length > (m->limit - offset))))
    {
        m->over_limit = 1u;
    }
    if (m->reads < 0xFFFFFFFFu)
    {
        m->reads++;
    }
    if ((offset + (uint64_t)length) > m->max_end)
    {
        m->max_end = offset + (uint64_t)length;
    }
    memcpy(buffer, m->bytes + (size_t)offset, length);
    return 0;
}

static int case_stream_scan_beyond_64k(void)
{
    static uint8_t big_id3[80000];
    static uint8_t big_mp4[80000];
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-6.50 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t total;
    uint32_t frame;
    uint32_t p;
    uint8_t scratch[128];
    den_audio_rg rg;
    struct rg_mem mem;

    /* ID3v2.3 tag: a 70,000-byte APIC body pushes TXXX beyond 64 KiB. The
     * v2.3 tag size is synchsafe (§3.1); the APIC/TXXX frame sizes written by
     * rg_build_id3 stay plain big-endian for v2.3. */
    total = rg_build_id3(big_id3, 3u, 70000u, txxx, tlen);
    den_audio_rg_scan_header(big_id3, 65536u, &rg);
    CHECK_EQ(rg.has_track, 0u);
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, 65536u), 1);
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, total), 0);
    memset(&mem, 0, sizeof mem);
    mem.bytes = big_id3;
    mem.size = total;
    mem.limit = total;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, total,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -650);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)total);
    CHECK(mem.reads <= DEN_AUDIO_RG_SCAN_MAX_READS);

    /* Zero padding before a frame is skipped too. */
    memset(big_id3, 0, sizeof big_id3);
    memcpy(big_id3, "ID3\x03\x00\x00", 6u);
    {
        uint32_t pad_body = 70000u + 10u + tlen;
        uint32_t pad_total = 10u + pad_body;

        rg_put_syncsafe(big_id3 + 6u, pad_body);
        frame = 10u + 70000u;
        memcpy(big_id3 + frame, "TXXX", 4u);
        rg_put_be32(big_id3 + frame + 4u, tlen);
        memcpy(big_id3 + frame + 10u, txxx, tlen);
        den_audio_rg_init(&rg);
        memset(&mem, 0, sizeof mem);
        mem.bytes = big_id3;
        mem.size = pad_total;
        mem.limit = pad_total;
        CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, pad_total,
                                          DEN_AUDIO_RG_SCAN_LIMIT_BYTES,
                                          scratch, (uint32_t)sizeof scratch),
                 1);
        CHECK_EQ(rg.has_track, 1u);
        CHECK_EQ(rg.track_db_x100, -650);
        CHECK_EQ(mem.over_limit, 0u);
        CHECK(mem.max_end <= (uint64_t)pad_total);
    }

    /* MP4 moov/udta/meta/ilst: a 70,000-byte covr atom before the freeform
     * ---- pushes the ReplayGain tag beyond 64 KiB. */
    p = rg_build_mp4(big_mp4, 70000u);
    den_audio_rg_scan_header(big_mp4, 65536u, &rg);
    CHECK_EQ(rg.has_track, 0u);
    CHECK_EQ(den_audio_rg_header_needs_more(big_mp4, 65536u), 1);
    memset(&mem, 0, sizeof mem);
    mem.bytes = big_mp4;
    mem.size = p;
    mem.limit = p;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, p,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -410);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)p);
    return 0;
}

static int case_id3v2_4_syncsafe_beyond_64k(void)
{
    static uint8_t big_id3[80000];
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-5.75 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t total = rg_build_id3(big_id3, 4u, 70000u, txxx, tlen);
    uint8_t scratch[128];
    den_audio_rg rg;
    struct rg_mem mem;

    /* The same 70,000-byte APIC + TXXX layout with a v2.4 syncsafe tag and
     * frame size: beyond 64 KiB must scan and apply identically. */
    den_audio_rg_scan_header(big_id3, 65536u, &rg);
    CHECK_EQ(rg.has_track, 0u);
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, 65536u), 1);
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, total), 0);
    memset(&mem, 0, sizeof mem);
    mem.bytes = big_id3;
    mem.size = total;
    mem.limit = total;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, total,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -575);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)total);
    return 0;
}

static int case_id3v2_3_syncsafe_tag_boundary(void)
{
    static uint8_t big_id3[80000];
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-6.50 dB";
    static const char fake[] = "\x00REPLAYGAIN_TRACK_GAIN\0-1.00 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t flen = (uint32_t)(sizeof(fake) - 1u);
    uint32_t total = rg_build_id3(big_id3, 3u, 70000u, txxx, tlen);
    uint32_t extended;
    uint8_t scratch[128];
    den_audio_rg rg;
    struct rg_mem mem;

    /* Valid v2.3: synchsafe tag size (rg_build_id3), BE32 frame sizes, and a
     * 70,000-byte APIC before the real TXXX. Decoding the tag size as BE32
     * overestimates it (BE >= synchsafe), so a prefix holding exactly the
     * declared tag was falsely reported as needing the stream scan. */
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, 65536u), 1);
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, total), 0);

    den_audio_rg_scan_header(big_id3, total, &rg);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -650);

    /* Bytes just past the declared tag end that merely look like a TXXX
     * frame must not be walked: the BE32 overestimate extended the scan
     * end past `total` and overwrote the real gain with the fake one. */
    memset(big_id3 + total, 0, 10u + flen);
    memcpy(big_id3 + total, "TXXX", 4u);
    rg_put_be32(big_id3 + total + 4u, flen); /* v2.3 frame size is BE32 */
    memcpy(big_id3 + total + 10u, fake, flen);
    extended = total + 10u + flen;

    den_audio_rg_scan_header(big_id3, extended, &rg);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -650);
    CHECK_EQ(den_audio_rg_header_needs_more(big_id3, extended), 0);

    /* The streaming path enforces the same declared boundary. */
    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = big_id3;
    mem.size = extended;
    mem.limit = extended;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, extended,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -650);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)extended);
    CHECK(mem.reads <= DEN_AUDIO_RG_SCAN_MAX_READS);

    /* Without the trailing fake, the stream scan still reaches the real
     * TXXX past the 64 KiB window. */
    total = rg_build_id3(big_id3, 3u, 70000u, txxx, tlen);
    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = big_id3;
    mem.size = total;
    mem.limit = total;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, total,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -650);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)total);
    return 0;
}

static uint32_t rg_build_flac_vorbis(uint8_t *out, uint32_t pad_entries)
{
    static const char vendor[] = "denpod";
    static const char tag[] = "REPLAYGAIN_TRACK_GAIN=-6.50 dB";
    uint32_t at = 0u;
    uint32_t block_len;
    uint32_t i;

    memset(out, 0, 1024u);
    memcpy(out, "fLaC", 4u);
    rg_put_le32(out + 8u + at, (uint32_t)sizeof(vendor) - 1u);
    at += 4u;
    memcpy(out + 8u + at, vendor, sizeof(vendor) - 1u);
    at += (uint32_t)sizeof(vendor) - 1u;
    rg_put_le32(out + 8u + at, pad_entries + 1u);
    at += 4u;
    for (i = 0u; i < pad_entries; i++)
    {
        rg_put_le32(out + 8u + at, 40u);
        at += 4u;
        memset(out + 8u + at, (int)('A' + (i & 7u)), 40u);
        at += 40u;
    }
    rg_put_le32(out + 8u + at, (uint32_t)sizeof(tag) - 1u);
    at += 4u;
    memcpy(out + 8u + at, tag, sizeof(tag) - 1u);
    at += (uint32_t)sizeof(tag) - 1u;
    block_len = at;
    out[4] = 0x84u; /* last + type 4 */
    out[5] = (uint8_t)((block_len >> 16) & 0xFFu);
    out[6] = (uint8_t)((block_len >> 8) & 0xFFu);
    out[7] = (uint8_t)(block_len & 0xFFu);
    return 8u + block_len;
}

static int case_stream_scan_respects_max_bytes(void)
{
    static uint8_t flac[1024];
    static uint8_t mp4[80000];
    uint8_t scratch[128];
    den_audio_rg rg;
    struct rg_mem mem;
    uint32_t flac_size = rg_build_flac_vorbis(flac, 4u);
    uint32_t mp4_size = rg_build_mp4(mp4, 70000u);
    uint32_t ff_limit = 70064u; /* cuts through the freeform name box */

    /* Four 40-byte entries put the tag at offset 194: a 170-byte cap cuts
     * inside the last padding entry and must neither read past 170 nor parse
     * the tag beyond it. */
    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = flac;
    mem.size = flac_size;
    mem.limit = 170u;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, flac_size,
                                      170u, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 0u);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.reads > 0u);
    CHECK(mem.max_end <= 170u);
    CHECK(mem.reads <= DEN_AUDIO_RG_SCAN_MAX_READS);

    /* The same FLAC scanned whole still finds its tag. */
    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = flac;
    mem.size = flac_size;
    mem.limit = flac_size;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, flac_size,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -650);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)flac_size);

    /* The MP4 freeform atom starts at 70044. A cap cutting inside its name
     * box must not read the name/data past the cap or record the tag. */
    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = mp4;
    mem.size = mp4_size;
    mem.limit = ff_limit;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, mp4_size,
                                      ff_limit, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 0u);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.reads > 0u);
    CHECK(mem.max_end <= (uint64_t)ff_limit);
    CHECK(mem.reads <= DEN_AUDIO_RG_SCAN_MAX_READS);

    /* With the whole freeform atom under the cap, the tag is found. */
    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = mp4;
    mem.size = mp4_size;
    mem.limit = mp4_size;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, mp4_size,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -410);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)mp4_size);
    return 0;
}

static int case_wav_tag_after_data(void)
{
    static uint8_t wav[80000];
    static uint8_t small[256];
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-3.25 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t tag_total = 10u + 10u + tlen;
    uint32_t data_len = 70000u;
    uint32_t total;
    uint8_t scratch[128];
    den_audio_rg rg;
    struct rg_mem mem;
    uint32_t data_at;
    uint32_t id3_at;

    /* WAV with a 70,000-byte data chunk before the id3 chunk: the tag starts
     * past 64 KiB, so the first window cannot see it and needs_more must ask
     * for the bounded stream scan, which skips data by offset. */
    memset(wav, 0, sizeof wav);
    memcpy(wav, "RIFF", 4u);
    memcpy(wav + 8u, "WAVE", 4u);
    memcpy(wav + 12u, "fmt ", 4u);
    rg_put_le32(wav + 16u, 16u);
    wav[20] = 1u; /* PCM */
    wav[22] = 2u; /* stereo */
    rg_put_le32(wav + 24u, 44100u);
    rg_put_le32(wav + 28u, 176400u);
    wav[32] = 4u;
    wav[34] = 16u;
    data_at = 36u;
    memcpy(wav + data_at, "data", 4u);
    rg_put_le32(wav + data_at + 4u, data_len);
    id3_at = data_at + 8u + data_len;
    memcpy(wav + id3_at, "id3 ", 4u);
    rg_put_le32(wav + id3_at + 4u, tag_total);
    (void)rg_build_id3_txxx(wav + id3_at + 8u, 3u, txxx, tlen);
    total = id3_at + 8u + ((tag_total + 1u) & ~1u);
    rg_put_le32(wav + 4u, total - 8u);

    den_audio_rg_scan_header(wav, 65536u, &rg);
    CHECK_EQ(rg.has_track, 0u);
    CHECK_EQ(den_audio_rg_header_needs_more(wav, 65536u), 1);
    CHECK_EQ(den_audio_rg_header_needs_more(wav, total), 0);

    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = wav;
    mem.size = total;
    mem.limit = total;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, total,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -325);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)total);
    CHECK(mem.reads <= DEN_AUDIO_RG_SCAN_MAX_READS);

    /* A full header scan also skips the data body by size. */
    den_audio_rg_scan_header(wav, total, &rg);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -325);

    /* A small data chunk that fits does not stop needs_more early: it keeps
     * scanning subsequent chunks, and the id3 chunk after it is found. */
    memset(small, 0, sizeof small);
    memcpy(small, "RIFF", 4u);
    memcpy(small + 8u, "WAVE", 4u);
    memcpy(small + 12u, "fmt ", 4u);
    rg_put_le32(small + 16u, 16u);
    small[20] = 1u;
    small[22] = 2u;
    rg_put_le32(small + 24u, 44100u);
    rg_put_le32(small + 28u, 176400u);
    small[32] = 4u;
    small[34] = 16u;
    memcpy(small + 36u, "data", 4u);
    rg_put_le32(small + 40u, 4u);
    id3_at = 48u;
    memcpy(small + id3_at, "id3 ", 4u);
    rg_put_le32(small + id3_at + 4u, tag_total);
    (void)rg_build_id3_txxx(small + id3_at + 8u, 3u, txxx, tlen);
    total = id3_at + 8u + ((tag_total + 1u) & ~1u);
    rg_put_le32(small + 4u, total - 8u);
    CHECK_EQ(den_audio_rg_header_needs_more(small, total), 0);
    CHECK_EQ(den_audio_rg_header_needs_more(small, 56u), 1);
    den_audio_rg_scan_header(small, total, &rg);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -325);
    return 0;
}

static int case_wav_data_ends_at_window_boundary(void)
{
    static uint8_t wav[70000];
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-4.25 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t tag_total = 10u + 10u + tlen;
    uint32_t data_at = 36u;
    uint32_t data_len = 65536u - (data_at + 8u);
    uint32_t id3_at = 65536u;
    uint32_t total;
    uint8_t scratch[128];
    den_audio_rg rg;
    struct rg_mem mem;

    memset(wav, 0, sizeof wav);
    memcpy(wav, "RIFF", 4u);
    memcpy(wav + 8u, "WAVE", 4u);
    memcpy(wav + 12u, "fmt ", 4u);
    rg_put_le32(wav + 16u, 16u);
    wav[20] = 1u;
    wav[22] = 2u;
    rg_put_le32(wav + 24u, 44100u);
    rg_put_le32(wav + 28u, 176400u);
    wav[32] = 4u;
    wav[34] = 16u;
    memcpy(wav + data_at, "data", 4u);
    rg_put_le32(wav + data_at + 4u, data_len);
    /* The data chunk body ends exactly at the 64 KiB window boundary. */
    memcpy(wav + id3_at, "id3 ", 4u);
    rg_put_le32(wav + id3_at + 4u, tag_total);
    (void)rg_build_id3_txxx(wav + id3_at + 8u, 3u, txxx, tlen);
    total = id3_at + 8u + ((tag_total + 1u) & ~1u);
    rg_put_le32(wav + 4u, total - 8u);

    CHECK_EQ(data_at + 8u + data_len, 65536u);
    den_audio_rg_scan_header(wav, 65536u, &rg);
    CHECK_EQ(rg.has_track, 0u);
    /* At a chunk boundary the declared RIFF size says the id3 chunk follows,
     * so the first window asks for the bounded stream scan. */
    CHECK_EQ(den_audio_rg_header_needs_more(wav, 65536u), 1);
    CHECK_EQ(den_audio_rg_header_needs_more(wav, total), 0);

    /* A complete WAV with no trailing chunk and data ending on the same
     * boundary needs no further scan. */
    rg_put_le32(wav + 4u, 65536u - 8u);
    CHECK_EQ(den_audio_rg_header_needs_more(wav, 65536u), 0);
    rg_put_le32(wav + 4u, total - 8u);

    den_audio_rg_init(&rg);
    memset(&mem, 0, sizeof mem);
    mem.bytes = wav;
    mem.size = total;
    mem.limit = total;
    CHECK_EQ(den_audio_rg_scan_stream(&rg, rg_mem_read, &mem, total,
                                      DEN_AUDIO_RG_SCAN_LIMIT_BYTES, scratch,
                                      (uint32_t)sizeof scratch),
             1);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -425);
    CHECK_EQ(mem.over_limit, 0u);
    CHECK(mem.max_end <= (uint64_t)total);
    CHECK(mem.reads <= DEN_AUDIO_RG_SCAN_MAX_READS);

    den_audio_rg_scan_header(wav, total, &rg);
    CHECK_EQ(rg.has_track, 1u);
    CHECK_EQ(rg.track_db_x100, -425);
    return 0;
}

/* --- the v2.3 extended-header size wrap ------------------------------------ */
/* The prefix scanner computed the v2.3 extended-header skip as be32 + 4 in
 * 32 bits, so a size of 0xFFFFFFFC..0xFFFFFFFF wrapped to 0..3 and the frame
 * walk started inside the extended header itself — missing the real tags or
 * accepting fabricated ones. The skip is now computed in 64 bits, as the
 * stream scanner already did, and an extended header that does not fit the
 * tag refuses the walk. */
static int case_id3v2_3_extended_header_wrap(void)
{
    uint8_t buf[128];
    den_audio_rg rg;
    uint32_t pos;

    /* a crafted tag: extended-header flag set, size field 0xFFFFFFFC.
     * The correct skip is 0x100000000, far past the tag — refuse the walk.
     * The wrapped skip was 0, starting the walk at offset 10 inside the
     * size field, where a planted frame could be believed. */
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "ID3\x03\x00\x00", 6u);
    buf[5] = 0x40u;                   /* extended header present */
    buf[10] = 0xffu;
    buf[11] = 0xffu;                  /* size 0xFFFFFFFC */
    buf[12] = 0xffu;
    buf[13] = 0xfcu;
    /* what the wrapped walk read as a frame at 10: id FF FF FF FC, size
     * at 14..17 = 2, advancing it to 22 — where a TXXX is planted */
    buf[17] = 2u;
    pos = 22u;
    {
        const char body[] = "\x00REPLAYGAIN_TRACK_GAIN\0-7.45 dB";
        uint32_t blen = (uint32_t)(sizeof(body) - 1u);
        memcpy(buf + pos, "TXXX", 4u);
        buf[pos + 7u] = (uint8_t)blen;
        memcpy(buf + pos + 10u, body, blen);
        pos += 10u + blen;
    }
    rg_put_syncsafe(buf + 6u, pos - 10u);

    den_audio_rg_scan_header(buf, pos, &rg);
    /* the oversized extended header refuses the walk: no tag is found,
     * and nothing planted inside it is believed */
    CHECK(rg.has_track == 0u);
    CHECK(rg.has_album == 0u);

    /* control: a well-formed v2.3 extended header (size 6, skip 10) still
     * walks to the frames behind it */
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "ID3\x03\x00\x00", 6u);
    buf[5] = 0x40u;
    buf[13] = 6u;                     /* size 6 → skip 10 → frames at 20 */
    pos = 20u;
    {
        const char body[] = "\x00REPLAYGAIN_TRACK_GAIN\0-7.45 dB";
        uint32_t blen = (uint32_t)(sizeof(body) - 1u);
        memcpy(buf + pos, "TXXX", 4u);
        buf[pos + 7u] = (uint8_t)blen;
        memcpy(buf + pos + 10u, body, blen);
        pos += 10u + blen;
    }
    rg_put_syncsafe(buf + 6u, pos - 10u);

    den_audio_rg_scan_header(buf, pos, &rg);
    CHECK(rg.has_track == 1u);
    CHECK_EQ(rg.track_db_x100, -745);

    return 0;
}

static const struct den_test_case cases[] = {
    { "db_table_accuracy", case_db_table_accuracy },
    { "parse_db_strings",  case_parse_db_strings  },
    { "id3v2_scan",        case_id3v2_scan        },
    { "flac_mp4_wav_scan", case_flac_mp4_wav_scan },
    { "stream_scan_beyond_64k", case_stream_scan_beyond_64k },
    { "id3v2_4_syncsafe_beyond_64k",
      case_id3v2_4_syncsafe_beyond_64k },
    { "id3v2_3_syncsafe_tag_boundary",
      case_id3v2_3_syncsafe_tag_boundary },
    { "id3v2_3_extended_header_wrap",
      case_id3v2_3_extended_header_wrap },
    { "stream_scan_respects_max_bytes",
      case_stream_scan_respects_max_bytes },
    { "wav_tag_after_data", case_wav_tag_after_data },
    { "wav_data_ends_at_window_boundary",
      case_wav_data_ends_at_window_boundary },
};

int main(void)
{
    return den_test_run("audio rg", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
