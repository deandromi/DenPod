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

static int case_null_arguments(void)
{
    struct den_state_media handle = tsm_handle();
    uint8_t accent = 0u;
    uint8_t index = 0u;

    CHECK_EQ(den_prefs_open_media(NULL, &handle), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_open_media(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_accent(NULL, &accent), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_accent(NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_backlight(NULL, &index), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_load_backlight(&prefs, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_prefs_save_backlight(NULL, 1u), DEN_ERR_ARGUMENT);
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
        { "null arguments are refused", case_null_arguments }
    };

    if (tsm_init() != 0)
        return 1;
    return den_test_run("prefs", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
