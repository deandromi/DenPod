/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_prefs.c — §9.5's state partition as the firmware's settings store.
 *
 * The medium is a byte array (state_media.h), and the store under test is the
 * device's own firmware/den_prefs.c. What this suite proves is the half the
 * firmware owns: one record, the last one wins, and a partition that was never
 * formatted is refused rather than written.
 *
 * What it cannot say is what a 6G does: no ATA transport is involved here and
 * no partition window is bound on a device yet (§14.5 — tested, not run).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_crc32c.h"
#include "den_prefs.h"
#include "den_prefs_otg.h"
#include "den_state_log.h"
#include "den_test.h"
#include "den_ui_connect4.h"
#include "den_ui_frame.h"
#include "den_ui_memory.h"
#include "den_ui_minesweeper.h"
#include "den_ui_now_playing.h"
#include "den_ui_othello.h"
#include "den_ui_snake.h"
#include "den_ui_solitaire.h"
#include "den_ui_tetris.h"
#include "state_media.h"

static den_prefs prefs;
static den_prefs prefs_again;

static int formatted_store(void)
{
    struct den_state_media handle = tsm_handle();

    if (tsm_format() != 0)
        return 1;
    CHECK_EQ(den_prefs_open_media(&prefs, &handle), DEN_OK);
    return 0;
}

static int case_unformatted_is_refused(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t accent = 0u;

    tsm_reset();
    CHECK_EQ(den_prefs_open_media(&prefs, &handle), DEN_ERR_STATE);
    CHECK_EQ(prefs.open, 0u);
    CHECK_EQ(den_prefs_load_accent(&prefs, &accent), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_save_accent(&prefs, 1u), DEN_ERR_STATE);
    /* The refusal wrote nothing: formatting is never a surprise (§9.4). */
    CHECK_EQ(tsm.writes, 0u);
    return 0;
}

static int case_accent_round_trips(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t accent = 0xFFu;

    if (formatted_store() != 0)
        return 1;

    /* Nothing stored yet: the caller keeps §5.6's default. */
    CHECK_EQ(den_prefs_load_accent(&prefs, &accent), DEN_ERR_STATE);

    CHECK_EQ(den_prefs_save_accent(&prefs, (uint8_t)DEN_UI_ACCENT_BLUE),
             DEN_OK);
    CHECK_EQ(prefs.writes, 1u);
    CHECK(tsm.writes != 0u);

    CHECK_EQ(den_prefs_load_accent(&prefs, &accent), DEN_OK);
    CHECK_EQ(accent, DEN_UI_ACCENT_BLUE);

    /* A reboot is a second handle on the same medium. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_accent(&prefs_again, &accent), DEN_OK);
    CHECK_EQ(accent, DEN_UI_ACCENT_BLUE);
    return 0;
}

static int case_last_record_wins(void)
{
    uint8_t accent = 0u;

    if (formatted_store() != 0)
        return 1;

    CHECK_EQ(den_prefs_save_accent(&prefs, (uint8_t)DEN_UI_ACCENT_BLUE),
             DEN_OK);
    CHECK_EQ(den_prefs_save_accent(&prefs, (uint8_t)DEN_UI_ACCENT_GREEN),
             DEN_OK);
    CHECK_EQ(den_prefs_save_accent(&prefs, (uint8_t)DEN_UI_ACCENT_RED), DEN_OK);
    CHECK_EQ(prefs.writes, 3u);

    /* The log's live set is the last record for (type, key); the store reads
     * the stream in order and keeps the last, so an append-only log answers
     * exactly what a compacted one would. */
    CHECK_EQ(den_prefs_load_accent(&prefs, &accent), DEN_OK);
    CHECK_EQ(accent, DEN_UI_ACCENT_RED);
    return 0;
}

static int case_corrupt_log_is_not_reformatted(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t accent = 0u;
    uint32_t writes;

    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_save_accent(&prefs, (uint8_t)DEN_UI_ACCENT_BLUE),
             DEN_OK);

    /* Neither bank header can be believed. */
    memset(tsm.bytes, 0, DEN_BANK_HEADER_BYTES);
    memset(tsm.bytes + DEN_STATE_BANK_BYTES, 0, DEN_BANK_HEADER_BYTES);
    writes = tsm.writes;

    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_ERR_STATE);
    CHECK_EQ(prefs_again.open, 0u);
    CHECK_EQ(den_prefs_load_accent(&prefs_again, &accent), DEN_ERR_STATE);
    CHECK_EQ(tsm.writes, writes);
    return 0;
}

static int case_backlight_round_trips(void)
{
    uint8_t index = 0xFFu;

    if (formatted_store() != 0)
        return 1;

    /* Nothing stored yet: the caller keeps the router's 15 s. */
    CHECK_EQ(den_prefs_load_backlight(&prefs, &index), DEN_ERR_STATE);

    CHECK_EQ(den_prefs_save_backlight(&prefs, 3u), DEN_OK);
    CHECK_EQ(prefs.writes, 1u);
    CHECK_EQ(den_prefs_load_backlight(&prefs, &index), DEN_OK);
    CHECK_EQ(index, 3u);

    /* Both settings are independent keys in one log. */
    CHECK_EQ(den_prefs_save_accent(&prefs, (uint8_t)DEN_UI_ACCENT_GREEN),
             DEN_OK);
    CHECK_EQ(den_prefs_save_backlight(&prefs, 4u), DEN_OK);
    CHECK_EQ(den_prefs_load_backlight(&prefs, &index), DEN_OK);
    CHECK_EQ(index, 4u);
    {
        uint8_t accent = 0u;

        CHECK_EQ(den_prefs_load_accent(&prefs, &accent), DEN_OK);
        CHECK_EQ(accent, DEN_UI_ACCENT_GREEN);
    }

    /* A reboot keeps both. */
    {
        struct den_state_media handle = tsm_handle();

        CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
        CHECK_EQ(den_prefs_load_backlight(&prefs_again, &index), DEN_OK);
        CHECK_EQ(index, 4u);
    }
    return 0;
}

/* The five settings §4.7 and §4.4 added on 2026-12-02: each is one byte under
 * its own key, and each survives a second handle on the same partition. One
 * case rather than five, because the shape they share is the claim: a setting
 * is a key and a byte, and the module does not need a new format for a new
 * row. */
static int case_settings_round_trip(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t value = 0xFFu;

    if (formatted_store() != 0)
        return 1;

    /* Nothing stored yet: every loader answers STATE and leaves the byte. */
    CHECK_EQ(den_prefs_load_shuffle(&prefs, &value), DEN_ERR_STATE);
    CHECK_EQ(value, 0xFFu);
    CHECK_EQ(den_prefs_load_repeat(&prefs, &value), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_volume_limit(&prefs, &value), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_eq_preset(&prefs, &value), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_volume(&prefs, &value), DEN_ERR_STATE);

    CHECK_EQ(den_prefs_save_shuffle(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_prefs_save_repeat(&prefs, (uint8_t)DEN_UI_NP_REPEAT_ALL),
             DEN_OK);
    CHECK_EQ(den_prefs_save_volume_limit(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_prefs_save_eq_preset(&prefs, 4u), DEN_OK);
    CHECK_EQ(den_prefs_save_volume(&prefs, 160u), DEN_OK);
    CHECK_EQ(prefs.writes, 5u);

    /* A different handle sees all five, and the two older settings are still
     * independent of them. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_shuffle(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 1u);
    CHECK_EQ(den_prefs_load_repeat(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, (uint8_t)DEN_UI_NP_REPEAT_ALL);
    CHECK_EQ(den_prefs_load_volume_limit(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 1u);
    CHECK_EQ(den_prefs_load_eq_preset(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 4u);
    CHECK_EQ(den_prefs_load_volume(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 160u);

    /* Rewriting one setting leaves the other six alone: the live set is per
     * (type, key). */
    CHECK_EQ(den_prefs_save_volume(&prefs_again, 32u), DEN_OK);
    CHECK_EQ(den_prefs_load_volume(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 32u);
    CHECK_EQ(den_prefs_load_shuffle(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 1u);
    return 0;
}

/* A spoken track's position is 12 bytes: the hash's high word beside the low
 * word the log's key holds, then the milliseconds. Two tracks whose hashes
 * share a low word are the case the payload exists for. */
static den_state_status verify_resume_padding_visitor(void *context,
                                                      uint16_t type,
                                                      uint32_t key,
                                                      const void *payload,
                                                      uint32_t length)
{
    uint32_t *checked = (uint32_t *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    (void)key;
    if ((type == DEN_PREFS_TYPE_RESUME) && (length == DEN_PREFS_RESUME_BYTES)
        && (payload != NULL))
    {
        if ((bytes[8] == 0u) && (bytes[9] == 0u) && (bytes[10] == 0u)
            && (bytes[11] == 0u))
        {
            (*checked)++;
        }
    }
    return DEN_STATE_OK;
}

static int case_resume_round_trips_and_does_not_collide(void)
{
    struct den_state_media handle = tsm_handle();
    uint32_t elapsed = 0xFFFFFFFFu;
    uint32_t checked = 0u;
    const uint64_t first = 0x1111111122222222ull;
    const uint64_t second = 0x3333333322222222ull;

    if (formatted_store() != 0)
        return 1;

    CHECK_EQ(den_prefs_load_resume(&prefs, first, &elapsed), DEN_ERR_STATE);
    CHECK_EQ(elapsed, 0xFFFFFFFFu);

    CHECK_EQ(den_prefs_save_resume(&prefs, first, 61000u), DEN_OK);
    CHECK_EQ(den_prefs_save_resume(&prefs, second, 9000u), DEN_OK);
    CHECK_EQ(den_prefs_save_resume(&prefs, first, 61500u), DEN_OK);
    CHECK_EQ(prefs.writes, 3u);

    /* Reserved tail bytes 8..11 must be deterministically zeroed in every
     * serialized 12-byte resume record. */
    CHECK_EQ(den_state_log_read(&prefs.log, prefs.scratch,
                                (uint32_t)sizeof prefs.scratch,
                                verify_resume_padding_visitor, &checked),
             DEN_STATE_OK);
    CHECK_EQ(checked, 3u);

    /* The last record for the (type, key) pair is the live one. */
    CHECK_EQ(den_prefs_load_resume(&prefs, first, &elapsed), DEN_OK);
    CHECK_EQ(elapsed, 61500u);
    CHECK_EQ(den_prefs_load_resume(&prefs, second, &elapsed), DEN_OK);
    CHECK_EQ(elapsed, 9000u);

    /* A third hash with the same low word as the first and a different high
     * word is not the first track: the payload's high word is compared. */
    CHECK_EQ(den_prefs_load_resume(&prefs, 0x5555555522222222ull, &elapsed),
             DEN_ERR_STATE);

    /* And a reboot keeps both. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_resume(&prefs_again, first, &elapsed), DEN_OK);
    CHECK_EQ(elapsed, 61500u);
    CHECK_EQ(den_prefs_load_resume(&prefs_again, second, &elapsed), DEN_OK);
    CHECK_EQ(elapsed, 9000u);

    /* The record is exactly the 12 bytes the header documents. */
    CHECK_EQ(DEN_PREFS_RESUME_BYTES, 12u);
    return 0;
}

/* The scrobble record is the companion's 0xDF copy as well as the device's
 * history, so its bytes are a promise: 24, little-endian, in the order
 * den_prefs.h names. A round-trip would pass a swapped pair of fields; this
 * visitor reads the frame the log actually wrote. */
static den_state_status verify_scrobble_layout_visitor(void *context,
                                                       uint16_t type,
                                                       uint32_t key,
                                                       const void *payload,
                                                       uint32_t length)
{
    uint32_t *checked = (uint32_t *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    if ((type == DEN_PREFS_TYPE_SCROBBLE)
        && (length == DEN_PREFS_SCROBBLE_BYTES) && (payload != NULL))
    {
        if ((key == 0u) && (bytes[0] == 0x11u) && (bytes[1] == 0x22u)
            && (bytes[2] == 0x33u) && (bytes[3] == 0x44u)
            && (bytes[4] == 0x55u) && (bytes[5] == 0x66u)
            && (bytes[6] == 0x77u) && (bytes[7] == 0x88u)
            && (bytes[8] == 0x01u) && (bytes[9] == 0x02u)
            && (bytes[10] == 0x03u) && (bytes[11] == 0x04u)
            && (bytes[12] == 0x05u) && (bytes[13] == 0x06u)
            && (bytes[14] == 0x07u) && (bytes[15] == 0x08u)
            && (bytes[16] == 0x01u) && (bytes[17] == 0x00u)
            && (bytes[18] == 0x00u) && (bytes[19] == 0x00u)
            && (bytes[20] == 0x09u) && (bytes[21] == 0x0Au)
            && (bytes[22] == 0x0Bu) && (bytes[23] == 0x0Cu))
        {
            (*checked)++;
        }
    }
    return DEN_STATE_OK;
}

static int case_scrobble_payload_is_little_endian(void)
{
    uint32_t checked = 0u;

    if (formatted_store() != 0)
        return 1;

    CHECK_EQ(den_prefs_log_scrobble(&prefs, 0x8877665544332211ull,
                                    0x04030201u, 0x08070605u, 0x0C0B0A09u),
             DEN_OK);
    CHECK_EQ(den_state_log_read(&prefs.log, prefs.scratch,
                                (uint32_t)sizeof prefs.scratch,
                                verify_scrobble_layout_visitor, &checked),
             DEN_STATE_OK);
    CHECK_EQ(checked, 1u);
    CHECK_EQ(DEN_PREFS_SCROBBLE_BYTES, 24u);
    return 0;
}

static int case_scrobble_round_trips(void)
{
    den_prefs_scrobble_record out[DEN_PREFS_SCROBBLE_RING_SLOTS];
    const uint64_t first = 0x1111222233334444ull;
    const uint64_t second = 0x5555666677778888ull;
    uint32_t count = 0xFFu;

    if (formatted_store() != 0)
        return 1;

    /* An empty ring is an answer, not an error. */
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, 0u);

    CHECK_EQ(den_prefs_log_scrobble(&prefs, first, 120000u, 240000u,
                                    DEN_PREFS_SCROBBLE_FLAG_SPOKEN),
             DEN_OK);
    CHECK_EQ(den_prefs_log_scrobble(&prefs, second, 180000u, 200000u, 0u),
             DEN_OK);
    CHECK_EQ(prefs.writes, 2u);

    count = 0u;
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, 2u);
    CHECK_EQ(out[0].content_hash, first);
    CHECK_EQ(out[0].played_ms, 120000u);
    CHECK_EQ(out[0].duration_ms, 240000u);
    CHECK_EQ(out[0].sequence, 1u);
    CHECK_EQ(out[0].flags, DEN_PREFS_SCROBBLE_FLAG_SPOKEN);
    CHECK_EQ(out[1].content_hash, second);
    CHECK_EQ(out[1].played_ms, 180000u);
    CHECK_EQ(out[1].duration_ms, 200000u);
    CHECK_EQ(out[1].sequence, 2u);
    CHECK_EQ(out[1].flags, 0u);

    /* A smaller capacity returns the oldest and still says how many. */
    count = 0u;
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out, 1u, &count), DEN_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(out[0].sequence, 1u);
    return 0;
}

static int case_scrobble_sequence_survives_reopen(void)
{
    struct den_state_media handle = tsm_handle();
    den_prefs_scrobble_record out[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint32_t count = 0u;

    if (formatted_store() != 0)
        return 1;

    CHECK_EQ(den_prefs_log_scrobble(&prefs, 0xA1u, 1000u, 200000u, 0u),
             DEN_OK);
    CHECK_EQ(den_prefs_log_scrobble(&prefs, 0xA2u, 2000u, 200000u, 0u),
             DEN_OK);
    CHECK_EQ(den_prefs_log_scrobble(&prefs, 0xA3u, 3000u, 200000u, 0u),
             DEN_OK);
    CHECK_EQ(prefs.scrobble_next_seq, 4u);
    CHECK_EQ(prefs.scrobble_seq_loaded, 1u);

    /* A reboot is a second handle; the first append after it recovers the
     * highest sequence the log holds rather than restarting at one. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(prefs_again.scrobble_seq_loaded, 0u);
    CHECK_EQ(den_prefs_log_scrobble(&prefs_again, 0xA4u, 4000u, 200000u, 0u),
             DEN_OK);
    CHECK_EQ(prefs_again.scrobble_next_seq, 5u);

    CHECK_EQ(den_prefs_load_scrobbles(&prefs_again, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, 4u);
    CHECK_EQ(out[0].sequence, 1u);
    CHECK_EQ(out[1].sequence, 2u);
    CHECK_EQ(out[2].sequence, 3u);
    CHECK_EQ(out[3].sequence, 4u);
    CHECK_EQ(out[3].content_hash, 0xA4u);
    return 0;
}

static int case_scrobble_ring_keeps_the_last_32(void)
{
    den_prefs_scrobble_record out[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint32_t count = 0u;
    uint32_t i;

    if (formatted_store() != 0)
        return 1;
    for (i = 1u; i <= 40u; ++i)
    {
        CHECK_EQ(den_prefs_log_scrobble(&prefs, 0x1000u + i, i * 1000u,
                                        200000u, 0u),
                 DEN_OK);
    }

    /* Sequences 9..40 survive: the ring has 32 keys and each append reuses
     * (sequence - 1) mod 32. */
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, DEN_PREFS_SCROBBLE_RING_SLOTS);
    for (i = 0u; i < count; ++i)
    {
        CHECK_EQ(out[i].sequence, i + 9u);
        CHECK_EQ(out[i].content_hash, 0x1000u + i + 9u);
    }

    /* Compaction keeps one record per key, so the ring is still 32 and the
     * index of 128 slots has room for it. */
    CHECK_EQ(den_state_log_compact(&prefs.log, prefs.scratch,
                                   (uint32_t)sizeof prefs.scratch),
             DEN_STATE_OK);
    count = 0u;
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, DEN_PREFS_SCROBBLE_RING_SLOTS);
    CHECK_EQ(out[0].sequence, 9u);
    CHECK_EQ(out[31].sequence, 40u);

    /* And the next record continues the numbering, dropping the oldest. */
    CHECK_EQ(den_prefs_log_scrobble(&prefs, 0x2000u, 41000u, 200000u, 0u),
             DEN_OK);
    count = 0u;
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, DEN_PREFS_SCROBBLE_RING_SLOTS);
    CHECK_EQ(out[0].sequence, 10u);
    CHECK_EQ(out[31].sequence, 41u);
    return 0;
}

static int case_scrobble_zero_hash_is_refused(void)
{
    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_log_scrobble(&prefs, 0u, 1u, 2u, 0u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(prefs.writes, 0u);
    return 0;
}

static int case_null_arguments(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t accent = 0u;
    uint8_t index = 0u;
    uint32_t elapsed = 0u;
    den_prefs_scrobble_record scrobble;
    uint32_t scrobble_count = 0u;

    CHECK_EQ(den_prefs_open_media(NULL, &handle), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_open_media(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_accent(NULL, &accent), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_accent(NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_backlight(NULL, &index), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_backlight(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_backlight(NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_shuffle(NULL, &index), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_shuffle(NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_resume(NULL, 1u, &elapsed), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_resume(&prefs, 1u, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_resume(NULL, 1u, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_log_scrobble(NULL, 1u, 0u, 0u, 0u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_scrobbles(NULL, &scrobble, 1u, &scrobble_count),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, NULL, 1u, &scrobble_count),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_scrobbles(&prefs, &scrobble, 1u, NULL),
             DEN_ERR_ARGUMENT);
    return 0;
}

static int case_audio_preferences_and_settings_bin(void)
{
    struct den_state_media medium = tsm_handle();
    uint8_t bytes[DEN_PREFS_SETTINGS_BIN_BYTES] = { 'D', 'N', 'S', 'T', 1u };
    den_prefs_settings_bin out;
    uint8_t value;

    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_load_playback_speed(&prefs, &value), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_save_playback_speed(&prefs, 4u), DEN_OK);
    CHECK_EQ(den_prefs_save_playback_speed(&prefs, 5u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_volume_limit(&prefs, 5u), DEN_OK);
    CHECK_EQ(den_prefs_save_volume_limit(&prefs, 6u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &medium), DEN_OK);
    CHECK_EQ(den_prefs_load_playback_speed(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 4u);
    CHECK_EQ(den_prefs_load_volume_limit(&prefs_again, &value), DEN_OK);
    CHECK_EQ(value, 5u);

    bytes[12] = 1u;
    den_prefs_put32(&bytes[60], den_crc32c(0u, bytes, 60u));
    CHECK_EQ(den_prefs_decode_settings_bin(bytes, sizeof bytes, &out), DEN_OK);
    CHECK_EQ(out.playback_speed, 0u);
    CHECK_EQ(out.volume_limit, 1u);

    bytes[36] = 4u;
    den_prefs_put32(&bytes[60], den_crc32c(0u, bytes, 60u));
    CHECK_EQ(den_prefs_decode_settings_bin(bytes, sizeof bytes, &out), DEN_OK);
    CHECK_EQ(out.playback_speed, 4u);
    CHECK_EQ(out.volume_limit, 1u);

    bytes[36] = 5u;
    den_prefs_put32(&bytes[60], den_crc32c(0u, bytes, 60u));
    CHECK_EQ(den_prefs_decode_settings_bin(bytes, sizeof bytes, &out), DEN_ERR_ARGUMENT);
    CHECK_EQ(out.playback_speed, 4u);
    bytes[36] = 0u;

    /* Byte 12 is the volume limit level: all six levels are accepted
     * (0=Off, 1=80% legacy On, 2=60%, 3=70%, 4=85%, 5=90%) and 6 is
     * refused, so a companion writing any level round-trips. */
    for (uint8_t level = 0u; level < 6u; ++level)
    {
        bytes[12] = level;
        den_prefs_put32(&bytes[60], den_crc32c(0u, bytes, 60u));
        CHECK_EQ(den_prefs_decode_settings_bin(bytes, sizeof bytes, &out), DEN_OK);
        CHECK_EQ(out.volume_limit, level);
    }
    bytes[12] = 6u;
    den_prefs_put32(&bytes[60], den_crc32c(0u, bytes, 60u));
    CHECK_EQ(den_prefs_decode_settings_bin(bytes, sizeof bytes, &out), DEN_ERR_ARGUMENT);
    CHECK_EQ(out.volume_limit, 5u);
    return 0;
}

static den_state_status verify_otg_layout(void *context, uint16_t type,
                                          uint32_t key, const void *payload,
                                          uint32_t length)
{
    static const uint8_t prefix[] = {
        1u, 0u, 0u, 0u, 120u, 0u, 0u, 0u,
        0x01u, 0x23u, 0x45u, 0x67u, 0x89u, 0xabu, 0xcdu, 0xefu
    };
    uint8_t *matched = context;

    if (type == 10u && key == 1u && length == 968u &&
        memcmp(payload, prefix, sizeof prefix) == 0)
        *matched = 1u;
    return DEN_STATE_OK;
}

static int case_otg_wire_layout_and_clear(void)
{
    struct den_state_media medium = tsm_handle();
    den_prefs_otg list, out;
    const uint8_t bad_version[8] = { 2u };
    uint8_t matched = 0u;

    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_load_otg(&prefs, &out), DEN_OK);
    CHECK_EQ(out.count, 0u);
    list.count = DEN_PREFS_OTG_MAX_TRACKS;
    for (uint32_t i = 0u; i < list.count; ++i)
        list.hashes[i] = 0xefcdab8967452301ull + i;
    CHECK_EQ(den_prefs_save_otg(&prefs, &list), DEN_OK);
    CHECK_EQ(den_prefs_read_log(&prefs, verify_otg_layout, &matched), DEN_OK);
    CHECK_EQ(matched, 1u);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &medium), DEN_OK);
    CHECK_EQ(den_prefs_load_otg(&prefs_again, &out), DEN_OK);
    CHECK_EQ(out.count, list.count);
    for (uint32_t i = 0u; i < list.count; ++i)
        CHECK_EQ(out.hashes[i], list.hashes[i]);

    list.count++;
    CHECK_EQ(den_prefs_save_otg(&prefs_again, &list), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_append(&prefs_again, DEN_PREFS_TYPE_OTG, DEN_PREFS_KEY_OTG,
                             bad_version, sizeof bad_version), DEN_OK);
    CHECK_EQ(den_prefs_load_otg(&prefs_again, &out), DEN_ERR_STATE);
    CHECK_EQ(out.count, DEN_PREFS_OTG_MAX_TRACKS);

    list.count = 0u;
    CHECK_EQ(den_prefs_save_otg(&prefs_again, &list), DEN_OK);
    CHECK_EQ(den_prefs_open_media(&prefs, &medium), DEN_OK);
    CHECK_EQ(den_prefs_load_otg(&prefs, &out), DEN_OK);
    CHECK_EQ(out.count, 0u);
    return 0;
}

static int case_brightness_and_settings_bin_byte23(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t idx = 0xFFu;
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    den_prefs_settings_bin out;
    uint32_t crc;
    uint32_t i;

    if (formatted_store() != 0)
        return 1;

    CHECK_EQ(den_prefs_load_brightness(&prefs, &idx), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_save_brightness(&prefs, 4u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_brightness(&prefs, 2u), DEN_OK);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_brightness(&prefs_again, &idx), DEN_OK);
    CHECK_EQ(idx, 2u);

    CHECK_EQ(den_prefs_load_brightness(NULL, &idx), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_brightness(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_brightness(NULL, 1u), DEN_ERR_ARGUMENT);

    for (i = 0u; i <= 5u; ++i)
    {
        uint32_t bit;
        size_t b;

        memset(bin, 0, sizeof bin);
        bin[0] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_MAGIC & 0xFFu);
        bin[1] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 8) & 0xFFu);
        bin[2] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 16) & 0xFFu);
        bin[3] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 24) & 0xFFu);
        bin[4] = (uint8_t)DEN_PREFS_SETTINGS_BIN_VERSION;
        bin[23] = (uint8_t)i;
        crc = 0xFFFFFFFFu;
        for (b = 0u; b < 60u; ++b)
        {
            crc ^= (uint32_t)bin[b];
            for (bit = 0u; bit < 8u; ++bit)
                crc = (crc >> 1) ^ ((crc & 1u) ? 0x82F63B78u : 0u);
        }
        crc = ~crc;
        bin[60] = (uint8_t)(crc & 0xFFu);
        bin[61] = (uint8_t)((crc >> 8) & 0xFFu);
        bin[62] = (uint8_t)((crc >> 16) & 0xFFu);
        bin[63] = (uint8_t)((crc >> 24) & 0xFFu);

        if (i == 0u)
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_OK);
            CHECK_EQ(out.brightness_index, 1u);
        }
        else if (i <= 4u)
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_OK);
            CHECK_EQ(out.brightness_index, (uint8_t)(i - 1u));
        }
        else
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_ERR_ARGUMENT);
        }
    }
    return 0;
}

/* The companion sleep timer: minutes under key 14 in the log, and byte 32
 * of settings.bin. Byte 32 was reserved zero before the setting existed,
 * so 0 is both the legacy value and Off; any byte outside the offered set
 * is refused, mirroring brightness byte 23. */
static int case_sleep_timer_round_trips_and_settings_bin_byte32(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t minutes = 0xFFu;
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    den_prefs_settings_bin out;
    uint32_t crc;
    uint32_t i;
    static const struct
    {
        uint8_t byte;
        uint8_t accepted;
    } table[] = {
        { 0u, 1u }, { 15u, 1u }, { 30u, 1u }, { 45u, 1u }, { 60u, 1u },
        { 1u, 0u }, { 14u, 0u }, { 16u, 0u }, { 44u, 0u }, { 61u, 0u },
        { 255u, 0u }
    };

    if (formatted_store() != 0)
        return 1;

    /* Nothing stored yet: the caller keeps the timer off. */
    CHECK_EQ(den_prefs_load_sleep_timer(&prefs, &minutes), DEN_ERR_STATE);
    CHECK_EQ(minutes, 0xFFu);

    /* A value outside the offered set is refused and writes nothing. */
    CHECK_EQ(den_prefs_save_sleep_timer(&prefs, 21u), DEN_ERR_ARGUMENT);
    CHECK_EQ(prefs.writes, 0u);

    CHECK_EQ(den_prefs_save_sleep_timer(&prefs, 45u), DEN_OK);
    CHECK_EQ(prefs.writes, 1u);
    CHECK_EQ(den_prefs_load_sleep_timer(&prefs, &minutes), DEN_OK);
    CHECK_EQ(minutes, 45u);

    /* A reboot keeps it, and off is a value like any other. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_timer(&prefs_again, &minutes), DEN_OK);
    CHECK_EQ(minutes, 45u);
    CHECK_EQ(den_prefs_save_sleep_timer(&prefs_again, 0u), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_timer(&prefs_again, &minutes), DEN_OK);
    CHECK_EQ(minutes, 0u);

    CHECK_EQ(den_prefs_load_sleep_timer(NULL, &minutes), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_sleep_timer(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_sleep_timer(NULL, 15u), DEN_ERR_ARGUMENT);

    for (i = 0u; i < (uint32_t)(sizeof table / sizeof table[0]); ++i)
    {
        uint32_t bit;
        size_t b;

        memset(bin, 0, sizeof bin);
        bin[0] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_MAGIC & 0xFFu);
        bin[1] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 8) & 0xFFu);
        bin[2] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 16) & 0xFFu);
        bin[3] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 24) & 0xFFu);
        bin[4] = (uint8_t)DEN_PREFS_SETTINGS_BIN_VERSION;
        bin[32] = table[i].byte;
        crc = 0xFFFFFFFFu;
        for (b = 0u; b < 60u; ++b)
        {
            crc ^= (uint32_t)bin[b];
            for (bit = 0u; bit < 8u; ++bit)
                crc = (crc >> 1) ^ ((crc & 1u) ? 0x82F63B78u : 0u);
        }
        crc = ~crc;
        bin[60] = (uint8_t)(crc & 0xFFu);
        bin[61] = (uint8_t)((crc >> 8) & 0xFFu);
        bin[62] = (uint8_t)((crc >> 16) & 0xFFu);
        bin[63] = (uint8_t)((crc >> 24) & 0xFFu);

        if (table[i].accepted != 0u)
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_OK);
            CHECK_EQ(out.sleep_timer_minutes, table[i].byte);
        }
        else
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_ERR_ARGUMENT);
        }
    }
    return 0;
}

/* The header battery icon: key 15 in the log, byte 33 of settings.bin.
 * Byte 33 was reserved zero before the setting existed, so 0 is both the
 * legacy value and "only while plugged"; anything above 1 is refused. */
static int case_battery_icon_round_trips_and_settings_bin_byte33(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t visible = 0xFFu;
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    den_prefs_settings_bin out;
    uint32_t crc;
    uint32_t i;
    static const struct
    {
        uint8_t byte;
        uint8_t accepted;
    } table[] = {
        { 0u, 1u }, { 1u, 1u }, { 2u, 0u }, { 255u, 0u }
    };

    if (formatted_store() != 0)
        return 1;

    CHECK_EQ(den_prefs_load_battery_icon(&prefs, &visible), DEN_ERR_STATE);
    CHECK_EQ(visible, 0xFFu);
    CHECK_EQ(den_prefs_save_battery_icon(&prefs, 2u), DEN_ERR_ARGUMENT);
    CHECK_EQ(prefs.writes, 0u);
    CHECK_EQ(den_prefs_save_battery_icon(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_prefs_load_battery_icon(&prefs, &visible), DEN_OK);
    CHECK_EQ(visible, 1u);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_battery_icon(&prefs_again, &visible), DEN_OK);
    CHECK_EQ(visible, 1u);
    CHECK_EQ(den_prefs_load_battery_icon(NULL, &visible), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_battery_icon(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_battery_icon(NULL, 1u), DEN_ERR_ARGUMENT);

    for (i = 0u; i < (uint32_t)(sizeof table / sizeof table[0]); ++i)
    {
        uint32_t bit;
        size_t b;

        memset(bin, 0, sizeof bin);
        bin[0] = (uint8_t)(DEN_PREFS_SETTINGS_BIN_MAGIC & 0xFFu);
        bin[1] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 8) & 0xFFu);
        bin[2] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 16) & 0xFFu);
        bin[3] = (uint8_t)((DEN_PREFS_SETTINGS_BIN_MAGIC >> 24) & 0xFFu);
        bin[4] = (uint8_t)DEN_PREFS_SETTINGS_BIN_VERSION;
        bin[33] = table[i].byte;
        crc = 0xFFFFFFFFu;
        for (b = 0u; b < 60u; ++b)
        {
            crc ^= (uint32_t)bin[b];
            for (bit = 0u; bit < 8u; ++bit)
                crc = (crc >> 1) ^ ((crc & 1u) ? 0x82F63B78u : 0u);
        }
        crc = ~crc;
        bin[60] = (uint8_t)(crc & 0xFFu);
        bin[61] = (uint8_t)((crc >> 8) & 0xFFu);
        bin[62] = (uint8_t)((crc >> 16) & 0xFFu);
        bin[63] = (uint8_t)((crc >> 24) & 0xFFu);

        if (table[i].accepted != 0u)
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_OK);
            CHECK_EQ(out.battery_always_visible, table[i].byte);
        }
        else
        {
            CHECK_EQ(den_prefs_decode_settings_bin(bin, sizeof bin, &out),
                     DEN_ERR_ARGUMENT);
        }
    }
    return 0;
}

/* The unified sleep timer's End-of-album flag is a separate boolean record so
 * settings.bin byte 32 stays minutes-only. */
static int case_sleep_album_flag_round_trips(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t active = 0xFFu;

    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_load_sleep_album(&prefs, &active), DEN_ERR_STATE);
    CHECK_EQ(active, 0xFFu);
    CHECK_EQ(den_prefs_save_sleep_album(&prefs, 2u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_sleep_album(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&prefs, &active), DEN_OK);
    CHECK_EQ(active, 1u);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&prefs_again, &active), DEN_OK);
    CHECK_EQ(active, 1u);
    CHECK_EQ(den_prefs_save_sleep_album(&prefs_again, 0u), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&prefs_again, &active), DEN_OK);
    CHECK_EQ(active, 0u);
    CHECK_EQ(den_prefs_load_sleep_album(NULL, &active), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_sleep_album(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_sleep_album(NULL, 1u), DEN_ERR_ARGUMENT);
    return 0;
}

/* The two game snapshots: one fixed-width record each under type 7, keys 1
 * and 2, independent of the settings.bin layout. */
static int case_game_snapshots_round_trip(void)
{
    struct den_state_media handle = tsm_handle();
    den_prefs_game2048_record g2048;
    den_prefs_game_sudoku_record gs;
    den_prefs_game2048_record out2048;
    den_prefs_game_sudoku_record outs;
    uint32_t i;

    if (formatted_store() != 0)
        return 1;
    memset(&g2048, 0, sizeof g2048);
    memset(&gs, 0, sizeof gs);
    CHECK_EQ(den_prefs_load_game2048(&prefs, &out2048), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_game_sudoku(&prefs, &outs), DEN_ERR_STATE);

    for (i = 0u; i < 16u; ++i)
        g2048.tiles[i] = (uint8_t)(i & 15u);
    g2048.score = 4321u;
    g2048.best = 9876u;
    g2048.aim = 2u;
    g2048.over = 0u;
    g2048.won = 1u;
    g2048.keep_going = 1u;
    g2048.rng_state = 0xCAFEBABEu;
    g2048.opening_seed = 0x89ABCDEFu;
    for (i = 0u; i < DEN_PREFS_GAME_SUDOKU_CELLS; ++i)
        gs.entries[i] = (uint8_t)(i % 10u);
    gs.cursor = 55u;
    gs.puzzle = 3u;
    gs.solved = 0u;

    CHECK_EQ(den_prefs_save_game2048(&prefs, &g2048), DEN_OK);
    CHECK_EQ(den_prefs_save_game_sudoku(&prefs, &gs), DEN_OK);

    /* A second handle on the same medium, as the next boot sees it. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_game2048(&prefs_again, &out2048), DEN_OK);
    CHECK(memcmp(out2048.tiles, g2048.tiles, 16u) == 0);
    CHECK_EQ(out2048.score, g2048.score);
    CHECK_EQ(out2048.best, g2048.best);
    CHECK_EQ(out2048.aim, g2048.aim);
    CHECK_EQ(out2048.over, g2048.over);
    CHECK_EQ(out2048.won, g2048.won);
    CHECK_EQ(out2048.keep_going, g2048.keep_going);
    CHECK_EQ(out2048.rng_state, g2048.rng_state);
    CHECK_EQ(out2048.opening_seed, g2048.opening_seed);
    CHECK_EQ(den_prefs_load_game_sudoku(&prefs_again, &outs), DEN_OK);
    CHECK(memcmp(outs.entries, gs.entries, DEN_PREFS_GAME_SUDOKU_CELLS) == 0);
    CHECK_EQ(outs.cursor, gs.cursor);
    CHECK_EQ(outs.puzzle, gs.puzzle);
    CHECK_EQ(outs.solved, gs.solved);

    /* Last record wins per (type, key). */
    g2048.score = 4444u;
    gs.solved = 1u;
    CHECK_EQ(den_prefs_save_game2048(&prefs, &g2048), DEN_OK);
    CHECK_EQ(den_prefs_save_game_sudoku(&prefs, &gs), DEN_OK);
    CHECK_EQ(den_prefs_load_game2048(&prefs, &out2048), DEN_OK);
    CHECK_EQ(out2048.score, 4444u);
    CHECK_EQ(den_prefs_load_game_sudoku(&prefs, &outs), DEN_OK);
    CHECK_EQ(outs.solved, 1u);

    CHECK_EQ(den_prefs_load_game2048(NULL, &out2048), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_game2048(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_game2048(NULL, &g2048), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_game2048(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_game_sudoku(NULL, &outs), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_game_sudoku(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_game_sudoku(NULL, &gs), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_game_sudoku(&prefs, NULL), DEN_ERR_ARGUMENT);
    return 0;
}

/* --- the three click-wheel game snapshots (keys 7..9) ---------------------- */

static int case_wheel_game_snapshots_round_trip(void)
{
    struct den_state_media handle = tsm_handle();
    den_ui_solitaire sol;
    den_ui_minesweeper mines;
    den_ui_othello othello;
    den_ui_solitaire_snapshot sol_snap, sol_out;
    den_ui_minesweeper_snapshot mines_snap, mines_out;
    den_ui_othello_snapshot ot_snap, ot_out;

    if (formatted_store() != 0)
        return 1;

    /* Nothing stored yet: every load refuses. */
    CHECK_EQ(den_prefs_load_solitaire(&prefs, (uint8_t *)&sol_out,
                                      (uint32_t)sizeof sol_out),
             DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_minesweeper(&prefs, (uint8_t *)&mines_out,
                                        (uint32_t)sizeof mines_out),
             DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_othello(&prefs, (uint8_t *)&ot_out,
                                    (uint32_t)sizeof ot_out),
             DEN_ERR_STATE);

    /* Play each game a little, then export. */
    den_ui_solitaire_init(&sol, 42u);
    sol.draw_three = 1u;
    den_ui_solitaire_press_center(&sol); /* draw from the stock */
    den_ui_solitaire_export(&sol, &sol_snap);

    den_ui_minesweeper_init(&mines, 7u);
    (void)den_ui_minesweeper_set_difficulty(&mines, DEN_UI_MINES_MEDIUM);
    mines.cursor = 13u;
    den_ui_minesweeper_press_center(&mines); /* first click: mines placed */
    den_ui_minesweeper_export(&mines, &mines_snap);

    den_ui_othello_init(&othello, 5u);
    (void)den_ui_othello_set_opponent(&othello, DEN_UI_OTHELLO_MEDIUM);
    den_ui_othello_press_center(&othello); /* Black, then the AI answers */
    den_ui_othello_export(&othello, &ot_snap);

    CHECK_EQ(den_prefs_save_solitaire(&prefs, (const uint8_t *)&sol_snap,
                                      (uint32_t)sizeof sol_snap), DEN_OK);
    CHECK_EQ(den_prefs_save_minesweeper(&prefs, (const uint8_t *)&mines_snap,
                                        (uint32_t)sizeof mines_snap), DEN_OK);
    CHECK_EQ(den_prefs_save_othello(&prefs, (const uint8_t *)&ot_snap,
                                    (uint32_t)sizeof ot_snap), DEN_OK);

    /* A second handle on the same medium, as the next boot sees it. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    memset(&sol_out, 0, sizeof sol_out);
    memset(&mines_out, 0, sizeof mines_out);
    memset(&ot_out, 0, sizeof ot_out);
    CHECK_EQ(den_prefs_load_solitaire(&prefs_again, (uint8_t *)&sol_out,
                                      (uint32_t)sizeof sol_out), DEN_OK);
    CHECK_EQ(den_prefs_load_minesweeper(&prefs_again, (uint8_t *)&mines_out,
                                        (uint32_t)sizeof mines_out), DEN_OK);
    CHECK_EQ(den_prefs_load_othello(&prefs_again, (uint8_t *)&ot_out,
                                    (uint32_t)sizeof ot_out), DEN_OK);
    CHECK(memcmp(&sol_out, &sol_snap, sizeof sol_snap) == 0);
    CHECK(memcmp(&mines_out, &mines_snap, sizeof mines_snap) == 0);
    CHECK(memcmp(&ot_out, &ot_snap, sizeof ot_snap) == 0);

    /* The restored snapshots validate through the UI modules. */
    {
        den_ui_solitaire sol2;
        den_ui_minesweeper mines2;
        den_ui_othello ot2;
        den_ui_solitaire_init(&sol2, 1u);
        den_ui_minesweeper_init(&mines2, 1u);
        den_ui_othello_init(&ot2, 1u);
        CHECK_EQ(den_ui_solitaire_restore(&sol2, &sol_out), 1u);
        CHECK_EQ(den_ui_minesweeper_restore(&mines2, &mines_out), 1u);
        CHECK_EQ(den_ui_othello_restore(&ot2, &ot_out), 1u);
        CHECK_EQ(sol2.draw_three, 1u);
        CHECK_EQ(mines2.difficulty, (uint8_t)DEN_UI_MINES_MEDIUM);
        CHECK_EQ(mines2.started, 1u);
        CHECK_EQ(ot2.opponent, (uint8_t)DEN_UI_OTHELLO_MEDIUM);
    }

    /* Wrong length is refused. */
    CHECK_EQ(den_prefs_save_solitaire(&prefs, (const uint8_t *)&sol_snap,
                                      (uint32_t)sizeof sol_snap - 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_solitaire(&prefs, (uint8_t *)&sol_out,
                                      (uint32_t)sizeof sol_out - 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_minesweeper(&prefs, (const uint8_t *)&mines_snap,
                                        (uint32_t)sizeof mines_snap + 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_othello(&prefs, (uint8_t *)&ot_out,
                                    (uint32_t)sizeof ot_out + 1u),
             DEN_ERR_ARGUMENT);

    /* NULL arguments are refused. */
    CHECK_EQ(den_prefs_load_solitaire(NULL, (uint8_t *)&sol_out,
                                      (uint32_t)sizeof sol_out),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_solitaire(&prefs, NULL,
                                      (uint32_t)sizeof sol_snap),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_minesweeper(NULL, (uint8_t *)&mines_out,
                                        (uint32_t)sizeof mines_out),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_othello(NULL, (const uint8_t *)&ot_snap,
                                    (uint32_t)sizeof ot_snap),
             DEN_ERR_ARGUMENT);
    return 0;
}

/* --- the four post-Othello game snapshots (keys 10..13) ------------------- */

static int case_extra_game_snapshots_round_trip(void)
{
    struct den_state_media handle = tsm_handle();
    den_ui_snake snake;
    den_ui_connect4 connect4;
    den_ui_tetris tetris;
    den_ui_memory memory;
    den_ui_snake_snapshot snake_snap, snake_out;
    den_ui_connect4_snapshot c4_snap, c4_out;
    den_ui_tetris_snapshot tet_snap, tet_out;
    den_ui_memory_snapshot mem_snap, mem_out;

    if (formatted_store() != 0)
        return 1;

    /* Nothing stored yet: every load refuses. */
    CHECK_EQ(den_prefs_load_snake(&prefs, (uint8_t *)&snake_out,
                                  (uint32_t)sizeof snake_out),
             DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_connect4(&prefs, (uint8_t *)&c4_out,
                                     (uint32_t)sizeof c4_out),
             DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_tetris(&prefs, (uint8_t *)&tet_out,
                                   (uint32_t)sizeof tet_out),
             DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_memory(&prefs, (uint8_t *)&mem_out,
                                   (uint32_t)sizeof mem_out),
             DEN_ERR_STATE);

    /* Play each game a little, then export. */
    den_ui_snake_init(&snake, 42u);
    (void)den_ui_snake_set_wrap(&snake, 1u);
    den_ui_snake_wheel(&snake, 1);
    (void)den_ui_snake_tick(&snake, 200u);
    den_ui_snake_export(&snake, &snake_snap);

    den_ui_connect4_init(&connect4, 7u);
    (void)den_ui_connect4_set_opponent(&connect4, DEN_UI_CONNECT4_MEDIUM);
    den_ui_connect4_press_center(&connect4);
    den_ui_connect4_export(&connect4, &c4_snap);

    den_ui_tetris_init(&tetris, 5u);
    (void)den_ui_tetris_set_ghost(&tetris, 0u);
    den_ui_tetris_wheel(&tetris, -1);
    (void)den_ui_tetris_tick(&tetris, 500u);
    den_ui_tetris_export(&tetris, &tet_snap);

    den_ui_memory_init(&memory, 11u);
    (void)den_ui_memory_set_mode(&memory, DEN_UI_MEMORY_MODE_12);
    den_ui_memory_press_center(&memory);
    den_ui_memory_export(&memory, &mem_snap);

    CHECK_EQ(den_prefs_save_snake(&prefs, (const uint8_t *)&snake_snap,
                                  (uint32_t)sizeof snake_snap), DEN_OK);
    CHECK_EQ(den_prefs_save_connect4(&prefs, (const uint8_t *)&c4_snap,
                                     (uint32_t)sizeof c4_snap), DEN_OK);
    CHECK_EQ(den_prefs_save_tetris(&prefs, (const uint8_t *)&tet_snap,
                                   (uint32_t)sizeof tet_snap), DEN_OK);
    CHECK_EQ(den_prefs_save_memory(&prefs, (const uint8_t *)&mem_snap,
                                   (uint32_t)sizeof mem_snap), DEN_OK);

    /* A second handle on the same medium, as the next boot sees it. */
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    memset(&snake_out, 0, sizeof snake_out);
    memset(&c4_out, 0, sizeof c4_out);
    memset(&tet_out, 0, sizeof tet_out);
    memset(&mem_out, 0, sizeof mem_out);
    CHECK_EQ(den_prefs_load_snake(&prefs_again, (uint8_t *)&snake_out,
                                  (uint32_t)sizeof snake_out), DEN_OK);
    CHECK_EQ(den_prefs_load_connect4(&prefs_again, (uint8_t *)&c4_out,
                                     (uint32_t)sizeof c4_out), DEN_OK);
    CHECK_EQ(den_prefs_load_tetris(&prefs_again, (uint8_t *)&tet_out,
                                   (uint32_t)sizeof tet_out), DEN_OK);
    CHECK_EQ(den_prefs_load_memory(&prefs_again, (uint8_t *)&mem_out,
                                   (uint32_t)sizeof mem_out), DEN_OK);
    CHECK(memcmp(&snake_out, &snake_snap, sizeof snake_snap) == 0);
    CHECK(memcmp(&c4_out, &c4_snap, sizeof c4_snap) == 0);
    CHECK(memcmp(&tet_out, &tet_snap, sizeof tet_snap) == 0);
    CHECK(memcmp(&mem_out, &mem_snap, sizeof mem_snap) == 0);

    /* The restored snapshots validate through the UI modules. */
    {
        den_ui_snake snake2;
        den_ui_connect4 c42;
        den_ui_tetris tet2;
        den_ui_memory mem2;
        den_ui_snake_init(&snake2, 1u);
        den_ui_connect4_init(&c42, 1u);
        den_ui_tetris_init(&tet2, 1u);
        den_ui_memory_init(&mem2, 1u);
        CHECK_EQ(den_ui_snake_restore(&snake2, &snake_out), 1u);
        CHECK_EQ(den_ui_connect4_restore(&c42, &c4_out), 1u);
        CHECK_EQ(den_ui_tetris_restore(&tet2, &tet_out), 1u);
        CHECK_EQ(den_ui_memory_restore(&mem2, &mem_out), 1u);
        CHECK_EQ(snake2.wrap_walls, 1u);
        CHECK_EQ(c42.opponent, (uint8_t)DEN_UI_CONNECT4_MEDIUM);
        CHECK_EQ(tet2.ghost, 0u);
        CHECK_EQ(mem2.mode, (uint8_t)DEN_UI_MEMORY_MODE_12);
    }

    /* Wrong length is refused. */
    CHECK_EQ(den_prefs_save_snake(&prefs, (const uint8_t *)&snake_snap,
                                  (uint32_t)sizeof snake_snap - 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_connect4(&prefs, (uint8_t *)&c4_out,
                                     (uint32_t)sizeof c4_out + 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_tetris(&prefs, (const uint8_t *)&tet_snap,
                                   (uint32_t)sizeof tet_snap - 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_memory(&prefs, (uint8_t *)&mem_out,
                                   (uint32_t)sizeof mem_out + 1u),
             DEN_ERR_ARGUMENT);

    /* NULL arguments are refused. */
    CHECK_EQ(den_prefs_load_snake(NULL, (uint8_t *)&snake_out,
                                  (uint32_t)sizeof snake_out),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_connect4(&prefs, NULL,
                                     (uint32_t)sizeof c4_snap),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_tetris(NULL, (uint8_t *)&tet_out,
                                   (uint32_t)sizeof tet_out),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_memory(NULL, (const uint8_t *)&mem_snap,
                                   (uint32_t)sizeof mem_snap),
             DEN_ERR_ARGUMENT);
    return 0;
}

/* --- the chunked queue (1024 tracks, 120 per state record) ---------------- */

static den_prefs_queue_record queue_in;
static den_prefs_queue_record queue_out;

static uint64_t queue_hash(uint64_t base, uint32_t i)
{
    return base + (((uint64_t)i) * 0x9E3779B97F4A7C15ull);
}

static void fill_queue(den_prefs_queue_record *q, uint16_t count,
                       uint16_t cursor, uint32_t elapsed_ms, uint64_t base)
{
    uint32_t i;

    q->count = count;
    q->cursor = cursor;
    q->elapsed_ms = elapsed_ms;
    for (i = 0u; i < (uint32_t)count; ++i)
    {
        q->hashes[i] = queue_hash(base, i);
    }
}

static int check_queue(const den_prefs_queue_record *q, uint16_t count,
                       uint16_t cursor, uint32_t elapsed_ms, uint64_t base)
{
    uint32_t i;

    CHECK_EQ(q->count, count);
    CHECK_EQ(q->cursor, cursor);
    CHECK_EQ(q->elapsed_ms, elapsed_ms);
    for (i = 0u; i < (uint32_t)count; ++i)
    {
        CHECK_EQ(q->hashes[i], queue_hash(base, i));
    }
    return 0;
}

static int queue_matches(const den_prefs_queue_record *q, uint16_t count,
                         uint16_t cursor, uint32_t elapsed_ms, uint64_t base)
{
    uint32_t i;

    if ((q->count != count) || (q->cursor != cursor)
        || (q->elapsed_ms != elapsed_ms))
    {
        return 0;
    }
    for (i = 0u; i < (uint32_t)count; ++i)
    {
        if (q->hashes[i] != queue_hash(base, i))
        {
            return 0;
        }
    }
    return 1;
}

static void put_le16(uint8_t *at, uint16_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void put_le32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
    at[2] = (uint8_t)((value >> 16) & 0xFFu);
    at[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void put_le64(uint8_t *at, uint64_t value)
{
    put_le32(at, (uint32_t)(value & 0xFFFFFFFFu));
    put_le32(at + 4, (uint32_t)(value >> 32));
}

/* One legacy single-record queue appended by hand, the way an older firmware
 * wrote it — this is the record the chunked loader must keep reading. */
static int append_legacy_queue(uint16_t count, uint16_t cursor,
                               uint32_t elapsed_ms, uint64_t base)
{
    uint8_t payload[DEN_PREFS_QUEUE_HEADER_BYTES
                    + (DEN_PREFS_QUEUE_CHUNK_TRACKS * 8u)];
    uint32_t i;

    put_le16(&payload[0], count);
    put_le16(&payload[2], cursor);
    put_le32(&payload[4], elapsed_ms);
    for (i = 0u; i < (uint32_t)count; ++i)
    {
        put_le64(&payload[DEN_PREFS_QUEUE_HEADER_BYTES + (i * 8u)],
                 queue_hash(base, i));
    }
    CHECK_EQ(den_state_log_append(&prefs.log, DEN_PREFS_TYPE_QUEUE,
                                  DEN_PREFS_KEY_QUEUE_STATE, payload,
                                  DEN_PREFS_QUEUE_HEADER_BYTES
                                      + ((uint32_t)count * 8u)),
             DEN_STATE_OK);
    return 0;
}

static int case_queue_counts_round_trip(void)
{
    static const struct
    {
        uint16_t count;
        uint32_t writes; /* 1 legacy record, or manifest + chunks */
    } table[] = {
        { 0u, 1u }, { 120u, 1u }, { 121u, 3u }, { 500u, 6u },
        { 1024u, 10u }
    };
    struct den_state_media handle = tsm_handle();
    uint32_t t;

    for (t = 0u; t < (uint32_t)(sizeof table / sizeof table[0]); ++t)
    {
        uint16_t count = table[t].count;
        uint16_t cursor = (count > 0u) ? (uint16_t)(count - 1u) : 0u;
        uint64_t base = 0x1000000000000000ull + ((uint64_t)t << 32);

        if (formatted_store() != 0)
            return 1;
        fill_queue(&queue_in, count, cursor, 61000u + t, base);
        CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_OK);
        CHECK_EQ(prefs.writes, table[t].writes);
        CHECK_EQ(den_prefs_load_queue(&prefs, &queue_out), DEN_OK);
        if (check_queue(&queue_out, count, cursor, 61000u + t, base) != 0)
            return 1;

        /* And across a reboot, a second handle on the same medium. */
        CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
        CHECK_EQ(den_prefs_load_queue(&prefs_again, &queue_out), DEN_OK);
        if (check_queue(&queue_out, count, cursor, 61000u + t, base) != 0)
            return 1;
    }

    /* One past the maximum is refused and writes nothing. */
    if (formatted_store() != 0)
        return 1;
    fill_queue(&queue_in, 1024u, 0u, 0u, 0x2000u);
    queue_in.count = 1025u;
    CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_queue(NULL, &queue_in), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_queue(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_queue(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(prefs.writes, 0u);
    return 0;
}

static int case_queue_legacy_record_loads(void)
{
    if (formatted_store() != 0)
        return 1;

    /* A hand-appended legacy record (37 tracks, older firmware's format):
     * the chunked loader reads it as the whole queue. */
    if (append_legacy_queue(37u, 5u, 12345u, 0x3000u) != 0)
        return 1;
    CHECK_EQ(den_prefs_load_queue(&prefs, &queue_out), DEN_OK);
    if (check_queue(&queue_out, 37u, 5u, 12345u, 0x3000u) != 0)
        return 1;

    /* A legacy record supersedes an earlier chunked queue whole: its stale
     * chunk records still live in the log, but the live manifest is a
     * complete single record and they are not its tail. */
    if (formatted_store() != 0)
        return 1;
    fill_queue(&queue_in, 500u, 499u, 777u, 0x4000u);
    CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_OK);
    if (append_legacy_queue(10u, 3u, 999u, 0x5000u) != 0)
        return 1;
    CHECK_EQ(den_prefs_load_queue(&prefs, &queue_out), DEN_OK);
    if (check_queue(&queue_out, 10u, 3u, 999u, 0x5000u) != 0)
        return 1;
    return 0;
}

static int case_queue_chunked_overwrite_and_compaction(void)
{
    if (formatted_store() != 0)
        return 1;

    /* 1024 tracks, then a smaller chunked queue over it: the smaller
     * manifest's total is what its chunks answer to, so the bigger
     * queue's leftover chunks cannot splice into it. */
    fill_queue(&queue_in, 1024u, 1023u, 1000u, 0x6000u);
    CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_OK);
    fill_queue(&queue_in, 500u, 250u, 2000u, 0x7000u);
    CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_OK);
    CHECK_EQ(den_prefs_load_queue(&prefs, &queue_out), DEN_OK);
    if (check_queue(&queue_out, 500u, 250u, 2000u, 0x7000u) != 0)
        return 1;

    /* Compaction keeps one record per (type, key) in log order; the live
     * manifest still precedes its live chunks, and the queue survives. */
    CHECK_EQ(den_state_log_compact(&prefs.log, prefs.scratch,
                                   (uint32_t)sizeof prefs.scratch),
             DEN_STATE_OK);
    CHECK_EQ(den_prefs_load_queue(&prefs, &queue_out), DEN_OK);
    if (check_queue(&queue_out, 500u, 250u, 2000u, 0x7000u) != 0)
        return 1;

    /* And a full 1024-track queue over the compacted log round-trips. */
    fill_queue(&queue_in, 1024u, 17u, 3000u, 0x8000u);
    CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_OK);
    CHECK_EQ(den_prefs_load_queue(&prefs, &queue_out), DEN_OK);
    if (check_queue(&queue_out, 1024u, 17u, 3000u, 0x8000u) != 0)
        return 1;
    return 0;
}

static int case_queue_interrupted_save_preserves_complete_generation(void)
{
    uint32_t cut;

    for (cut = 0u; cut < 32u; ++cut)
    {
        struct den_state_media handle = tsm_handle();
        den_err err;
        int old_ok;
        int new_ok;

        if (formatted_store() != 0)
            return 1;
        fill_queue(&queue_in, 500u, 250u, 2000u, 0x6000u);
        CHECK_EQ(den_prefs_save_queue(&prefs, &queue_in), DEN_OK);
        fill_queue(&queue_in, 500u, 251u, 3000u, 0x7000u);

        /* Same total, different hashes: a splice cannot hide behind the
         * old format's total-only chunk identity. */
        tsm.fail_after = cut;
        tsm.fail_writes = UINT32_MAX;
        err = den_prefs_save_queue(&prefs, &queue_in);
        tsm.fail_after = 0u;
        tsm.fail_writes = 0u;

        CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
        CHECK_EQ(den_prefs_load_queue(&prefs_again, &queue_out), DEN_OK);
        old_ok = queue_matches(&queue_out, 500u, 250u, 2000u, 0x6000u);
        new_ok = queue_matches(&queue_out, 500u, 251u, 3000u, 0x7000u);
        CHECK(old_ok || new_ok);
        if (err == DEN_OK)
        {
            CHECK(new_ok);
            CHECK(!old_ok);
        }
        else
        {
            CHECK(old_ok);
            CHECK(!new_ok);
        }

        /* The next save reuses any uncommitted generation and commits the
         * complete new queue, without a manual repair of the log. */
        CHECK_EQ(den_prefs_save_queue(&prefs_again, &queue_in), DEN_OK);
        CHECK_EQ(den_prefs_load_queue(&prefs_again, &queue_out), DEN_OK);
        CHECK(queue_matches(&queue_out, 500u, 251u, 3000u, 0x7000u));
    }
    return 0;
}

static den_state_status verify_pin_wire(void *context, uint16_t type,
                                        uint32_t key, const void *payload,
                                        uint32_t length)
{
    static const uint8_t expected[] = {
        0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u, 0x88u,
        0x01u, 0x02u, 0x03u, 0x04u, 0x01u, 0u, 0u, 0u, 0x01u, 0u, 0u, 0u
    };
    uint32_t *seen = context;
    if (type == 8u && key == 0u && length == sizeof expected &&
        memcmp(payload, expected, sizeof expected) == 0)
        ++*seen;
    return DEN_STATE_OK;
}

static int case_pin_ring_and_crc(void)
{
    struct den_state_media handle = tsm_handle();
    den_prefs_pin_record pins[DEN_PREFS_PIN_RING_SLOTS];
    uint32_t count = 0u;
    uint32_t seen = 0u;
    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_log_pin(&prefs, 0u, 0u, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_pins(&prefs, NULL, 0u, &count), DEN_OK);
    CHECK_EQ(count, 0u);
    CHECK_EQ(den_prefs_log_pin(&prefs, 0x8877665544332211ull,
                              0x04030201u, DEN_PREFS_PIN_FLAG_SPOKEN), DEN_OK);
    CHECK_EQ(den_state_log_read(&prefs.log, prefs.scratch, sizeof prefs.scratch,
                                verify_pin_wire, &seen), DEN_STATE_OK);
    CHECK_EQ(seen, 1u);

    for (uint32_t i = 2u; i <= 70u; ++i)
        CHECK_EQ(den_prefs_log_pin(&prefs, 0x1000u + i, 100u * i, i & 1u), DEN_OK);
    CHECK_EQ(den_state_log_compact(&prefs.log, prefs.scratch, sizeof prefs.scratch),
             DEN_STATE_OK);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_pins(&prefs_again, pins, 64u, &count), DEN_OK);
    CHECK_EQ(count, 64u);
    for (uint32_t i = 0u; i < count; ++i)
    {
        CHECK_EQ(pins[i].sequence, i + 7u);
        CHECK_EQ(pins[i].content_hash, 0x1000u + i + 7u);
        CHECK_EQ(pins[i].position_ms, (i + 7u) * 100u);
        CHECK_EQ(pins[i].flags, (i + 7u) & 1u);
    }

    CHECK_EQ(den_prefs_log_pin(&prefs_again, 0x2000u, 7100u, 0u), DEN_OK);
    CHECK_EQ(den_prefs_load_pins(&prefs_again, pins, 64u, &count), DEN_OK);
    CHECK_EQ(pins[0].sequence, 8u);
    CHECK_EQ(pins[63].sequence, 71u);
    /* A damaged tail does not become a live pin or advance the next sequence. */
    tsm.bytes[prefs_again.log.bank + prefs_again.log.used - 1u] ^= 0x80u;
    CHECK_EQ(den_prefs_open_media(&prefs, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_pins(&prefs, pins, 2u, &count), DEN_OK);
    CHECK_EQ(count, 2u);
    CHECK_EQ(pins[0].sequence, 7u);
    CHECK_EQ(den_prefs_log_pin(&prefs, 0x2001u, 1700u, 1u), DEN_OK);
    CHECK_EQ(den_prefs_load_pins(&prefs, pins, 64u, &count), DEN_OK);
    CHECK_EQ(pins[63].sequence, 71u);
    CHECK_EQ(pins[63].content_hash, 0x2001u);
    return 0;
}

static int case_room_snapshots_are_independent(void)
{
    struct den_state_media handle = tsm_handle();
    den_prefs_room_record room;
    uint8_t active;
    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_load_active_room(&prefs, &active), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_room(&prefs, 0u, &room), DEN_OK);
    CHECK_EQ(room.count, 0u);
    CHECK_EQ(room.volume, DEN_PREFS_DEFAULT_VOLUME);
    CHECK_EQ(room.brightness, 1u);
    room.count = DEN_PREFS_ROOM_MAX_TRACKS;
    room.cursor = 37u;
    room.elapsed_ms = 246813u;
    room.volume = 66u;
    room.eq_preset = 6u;
    room.shuffle = 1u;
    room.repeat = 2u;
    room.brightness = 3u;
    for (uint32_t i = 0u; i < room.count; ++i)
        room.hashes[i] = 0x67893412ABCDEF00ull + i;
    CHECK_EQ(den_prefs_save_room(&prefs, 0u, &room), DEN_OK);
    room.cursor = room.count;
    CHECK_EQ(den_prefs_save_room(&prefs, 0u, &room), DEN_ERR_ARGUMENT);
    room.count = 1u;
    room.cursor = 0u;
    room.volume = 98u;
    CHECK_EQ(den_prefs_save_room(&prefs, 2u, &room), DEN_OK);
    CHECK_EQ(den_prefs_save_active_room(&prefs, 2u), DEN_OK);
    CHECK_EQ(den_prefs_save_active_room(&prefs, 3u), DEN_ERR_ARGUMENT);

    tsm.fail_after = 1u;
    tsm.fail_writes = UINT32_MAX;
    room.volume = 99u;
    CHECK_EQ(den_prefs_save_room(&prefs, 2u, &room), DEN_ERR_STATE);
    tsm.fail_writes = 0u;
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_active_room(&prefs_again, &active), DEN_OK);
    CHECK_EQ(active, 2u);
    CHECK_EQ(den_prefs_load_room(&prefs_again, 2u, &room), DEN_OK);
    CHECK_EQ(room.count, 1u);
    CHECK_EQ(room.volume, 98u);
    CHECK_EQ(den_prefs_load_room(&prefs_again, 1u, &room), DEN_OK);
    CHECK_EQ(room.count, 0u);
    CHECK_EQ(den_prefs_load_room(&prefs_again, 0u, &room), DEN_OK);
    CHECK_EQ(room.count, 120u);
    CHECK_EQ(room.cursor, 37u);
    CHECK_EQ(room.elapsed_ms, 246813u);
    CHECK_EQ(room.volume, 66u);
    CHECK_EQ(room.eq_preset, 6u);
    CHECK_EQ(room.shuffle, 1u);
    CHECK_EQ(room.repeat, 2u);
    CHECK_EQ(room.brightness, 3u);
    CHECK_EQ(room.hashes[119], 0x67893412ABCDEF77ull);
    return 0;
}

static int case_closed_prefs_refuses_old_writes(void)
{
    if (formatted_store() != 0)
        return 1;
    uint32_t writes = tsm.writes;
    den_prefs_close(&prefs);
    CHECK_EQ(den_prefs_log_failure(&prefs, DEN_PREFS_FAIL_SRC_FIRMWARE,
                                    9u, 1u, 0u), DEN_ERR_STATE);
    CHECK_EQ(prefs.open, 0u);
    CHECK(prefs.state.media.context == NULL);
    CHECK_EQ(tsm.writes, writes);
    return 0;
}

static int case_invalid_latest_room_refuses_older_snapshot(void)
{
    den_prefs_room_record room = { 0 };
    uint8_t active = 0u;
    uint8_t invalid = UINT8_MAX;

    if (formatted_store() != 0)
        return 1;
    CHECK_EQ(den_prefs_save_room(&prefs, 1u, &room), DEN_OK);
    CHECK_EQ(den_prefs_save_active_room(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_state_log_append(&prefs.log, DEN_PREFS_TYPE_ROOM, 1u,
                                   &invalid, sizeof invalid), DEN_STATE_OK);
    CHECK_EQ(den_state_log_append(&prefs.log, DEN_PREFS_TYPE_ROOM,
                                   DEN_PREFS_ROOM_COUNT, &invalid,
                                   sizeof invalid), DEN_STATE_OK);
    CHECK_EQ(den_prefs_load_room(&prefs, 1u, &room), DEN_ERR_STATE);
    CHECK_EQ(den_prefs_load_active_room(&prefs, &active), DEN_ERR_STATE);
    CHECK_EQ(active, 0u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "closed preferences cannot log through the old medium",
          case_closed_prefs_refuses_old_writes },
        { "invalid latest room record refuses stale state",
          case_invalid_latest_room_refuses_older_snapshot },
        { "pins preserve their wire format, ring order and sequence after CRC failure",
          case_pin_ring_and_crc },
        { "rooms save independent atomic queue and settings records",
          case_room_snapshots_are_independent },
        { "an unformatted partition is refused", case_unformatted_is_refused },
        { "the accent round-trips across a reboot", case_accent_round_trips },
        { "the last record wins", case_last_record_wins },
        { "a corrupt log is not reformatted", case_corrupt_log_is_not_reformatted },
        { "the backlight index round-trips", case_backlight_round_trips },
        { "the five new settings round-trip", case_settings_round_trip },
        { "speed and limit survive reboot and DNST byte 12 stays boolean",
          case_audio_preferences_and_settings_bin },
        { "On-the-Go records keep 120 hashes, refuse a bad version and clear",
          case_otg_wire_layout_and_clear },
        { "brightness and settings.bin byte 23 round-trip and refuse >4",
          case_brightness_and_settings_bin_byte23 },
        { "sleep timer round-trips and settings.bin byte 32 refuses the rest",
          case_sleep_timer_round_trips_and_settings_bin_byte32 },
        { "battery icon round-trips and settings.bin byte 33 refuses >1",
          case_battery_icon_round_trips_and_settings_bin_byte33 },
        { "sleep album flag round-trips", case_sleep_album_flag_round_trips },
        { "game snapshots round-trip across a reboot",
          case_game_snapshots_round_trip },
        { "wheel game snapshots round-trip across a reboot",
          case_wheel_game_snapshots_round_trip },
        { "extra game snapshots round-trip across a reboot",
          case_extra_game_snapshots_round_trip },
        { "a resume position is per track, not per key word",
          case_resume_round_trips_and_does_not_collide },
        { "a scrobble round-trips", case_scrobble_round_trips },
        { "the scrobble payload is little-endian",
          case_scrobble_payload_is_little_endian },
        { "scrobble sequences survive a reboot",
          case_scrobble_sequence_survives_reopen },
        { "the scrobble ring keeps the last 32",
          case_scrobble_ring_keeps_the_last_32 },
        { "a zero scrobble hash is refused",
          case_scrobble_zero_hash_is_refused },
        { "queue counts 0, 120, 121, 500 and 1024 round-trip",
          case_queue_counts_round_trip },
        { "a legacy <=120-track queue record loads",
          case_queue_legacy_record_loads },
        { "a chunked queue overwrites and survives compaction",
          case_queue_chunked_overwrite_and_compaction },
        { "an interrupted queue save preserves a complete generation",
          case_queue_interrupted_save_preserves_complete_generation },
        { "null arguments are refused", case_null_arguments }
    };

    if (tsm_init() != 0)
        return 1;
    return den_test_run("prefs", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
