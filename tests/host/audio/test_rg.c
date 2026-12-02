/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_test.h"

#include "den_audio_eq.h"
#include "den_audio_rg.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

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
    /* ID3v2.3 header */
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
    {
        uint32_t tsz = pos - 10u;
        buf[6] = (uint8_t)((tsz >> 21) & 0x7Fu);
        buf[7] = (uint8_t)((tsz >> 14) & 0x7Fu);
        buf[8] = (uint8_t)((tsz >> 7) & 0x7Fu);
        buf[9] = (uint8_t)(tsz & 0x7Fu);
    }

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
        const char *nm = "replaygain_track_gain";
        const char *dt = "-4.10 dB";
        uint32_t nm_box = 12u + (uint32_t)strlen(nm);
        uint32_t dt_box = 16u + (uint32_t)strlen(dt);
        uint32_t ff_box = 8u + nm_box + dt_box;
        uint32_t ilst_box = 8u + ff_box;
        uint32_t meta_box = 12u + ilst_box;
        uint32_t udta_box = 8u + meta_box;
        uint32_t moov_box = 8u + udta_box;
        uint32_t q = 0u;

        memset(mp4, 0, sizeof(mp4));
        mp4[q + 3] = (uint8_t)moov_box; memcpy(mp4 + q + 4, "moov", 4u); q += 8u;
        mp4[q + 3] = (uint8_t)udta_box; memcpy(mp4 + q + 4, "udta", 4u); q += 8u;
        mp4[q + 3] = (uint8_t)meta_box; memcpy(mp4 + q + 4, "meta", 4u); q += 12u;
        mp4[q + 3] = (uint8_t)ilst_box; memcpy(mp4 + q + 4, "ilst", 4u); q += 8u;
        mp4[q + 3] = (uint8_t)ff_box;   memcpy(mp4 + q + 4, "----", 4u); q += 8u;
        mp4[q + 3] = (uint8_t)nm_box;   memcpy(mp4 + q + 4, "name", 4u);
        memcpy(mp4 + q + 12, nm, strlen(nm)); q += nm_box;
        mp4[q + 3] = (uint8_t)dt_box;   memcpy(mp4 + q + 4, "data", 4u);
        mp4[q + 11] = 1u;
        memcpy(mp4 + q + 16, dt, strlen(dt)); q += dt_box;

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
        wav[16] = (uint8_t)id3_len;
        memcpy(wav + 20, "ID3\x03\x00\x00", 6u);
        wav[29] = (uint8_t)(10u + tlen);
        memcpy(wav + 30, "TXXX", 4u);
        wav[37] = (uint8_t)tlen;
        memcpy(wav + 40, txxx, tlen);

        den_audio_rg_scan_header(wav, 20u + id3_len, &rg);
        CHECK(rg.has_album == 1u);
        CHECK_EQ(rg.album_db_x100, -275);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    { "db_table_accuracy", case_db_table_accuracy },
    { "parse_db_strings",  case_parse_db_strings  },
    { "id3v2_scan",        case_id3v2_scan        },
    { "flac_mp4_wav_scan", case_flac_mp4_wav_scan },
};

int main(void)
{
    return den_test_run("audio rg", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
