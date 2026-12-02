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

#include "den_prefs.h"
#include "den_state_log.h"
#include "den_test.h"
#include "den_ui_frame.h"
#include "den_ui_now_playing.h"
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

static int case_null_arguments(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t accent = 0u;
    uint8_t index = 0u;
    uint32_t elapsed = 0u;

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
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "an unformatted partition is refused", case_unformatted_is_refused },
        { "the accent round-trips across a reboot", case_accent_round_trips },
        { "the last record wins", case_last_record_wins },
        { "a corrupt log is not reformatted", case_corrupt_log_is_not_reformatted },
        { "the backlight index round-trips", case_backlight_round_trips },
        { "the five new settings round-trip", case_settings_round_trip },
        { "a resume position is per track, not per key word",
          case_resume_round_trips_and_does_not_collide },
        { "null arguments are refused", case_null_arguments }
    };

    if (tsm_init() != 0)
        return 1;
    return den_test_run("prefs", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
