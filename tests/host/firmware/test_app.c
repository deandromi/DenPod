/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_app.c — the firmware's one suite: §10.8's order, the gaps it leaves, and
 * §12.11's loop.
 *
 * Everything below runs the device's own sources against the models in
 * ../fake/, so a green line is a statement about the firmware and not about a
 * copy of it (§12.17). What it does not prove is what a device does: the clock
 * is the suite's, the panel is a model, and no image has been on hardware
 * (§14.5 — tested, not run).
 *
 * The cases are the four things this program can get wrong:
 *
 *   the order     the panel comes up inside §10.8's first group, the light is
 *                 last, and the loop does not run before the sequence ends
 *   the gaps      every §10.8 step this image does not run is named, and the
 *                 index still opens after the panel
 *   the refusal   a panel that will not come up stops the sequence instead of
 *                 entering the loop dark
 *   the loop      one band per pass, an idle pass touches nothing, and the
 *                 declared slice is a declaration (zero would be a slip)
 */
#include <stddef.h>
#include <string.h>

#include "den_app.h"
#include "den_board_6g.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_gaps.h"
#include "den_pattern.h"
#include "den_test.h"

/* A level the suite can tell apart from its neighbours. Not a product setting:
 * §5.5 owns brightness, and this number exists only here. */
#define TEST_LEVEL 0x80u

static den_app       app;
static den_pmu       pmu;
static den_backlight light;

/* A cold board with a model in place of every chip. The framebuffer and the
 * descriptor arena are registered with the DMA model first, because that model
 * is told where "DRAM" is by address and not by pointer. */
static void fresh(void)
{
    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H, 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    memset(&app, 0, sizeof app);
    memset(&pmu, 0, sizeof pmu);
    memset(&light, 0, sizeof light);
    fp_register_region(app.bringup.pixels, (uint32_t)sizeof app.bringup.pixels);
    fp_register_region(app.bringup.lli, (uint32_t)sizeof app.bringup.lli);
}

/* §10.8's PMU and light, in the order main.c does them: bind the chip, program
 * the driver, leave the light off. */
static den_err wire_light(void)
{
    if (den_pmu_init(&pmu) != DEN_OK) {
        return DEN_ERR_STATE;
    }
    return den_backlight_init(&light, &pmu, (uint8_t)TEST_LEVEL);
}

/* Poll until §10.8's sequence has finished or refused. The bound is the suite's,
 * not the program's: a boot that needs more than this many polls is a boot that
 * is not finishing, and the case fails on the status rather than hanging. */
static den_status_t boot(void)
{
    uint32_t i;
    den_status_t status = DEN_BUSY;

    for (i = 0u; i < 16u; i++) {
        status = den_app_poll(&app);
        if (status != DEN_BUSY) {
            return status;
        }
    }
    return status;
}

/* Poll until the loop has no work left: no row waiting and no sequence in
 * flight. Returns the number of passes it took, so a case can say whether the
 * loop was sliced. Zero means the loop was already idle. */
static uint32_t flush_to_idle(void)
{
    uint32_t passes = 0u;

    while (((den_fb_dirty_rows(&app.bringup.fb) != 0u)
            || (app.flushing != 0u)) && (passes < 32u)) {
        (void)den_app_poll(&app);
        passes++;
    }
    return passes;
}

/* --- the gaps ------------------------------------------------------------- */

static int case_gaps(void)
{
    static const char *const steps[] = {
        "wheel up",
        "state partition opened",
        "index opened",
        "audio initialised",
        "playback",
        "self-test promotion",
    };
    static const uint8_t groups[] = { 0u, 0u, 1u, 2u, 3u, DEN_GAP_NO_GROUP };
    uint32_t i;

    CHECK_EQ(den_gap_count(), sizeof steps / sizeof steps[0]);
    CHECK(den_gap_at(den_gap_count()) == NULL);

    for (i = 0u; i < den_gap_count(); i++) {
        const den_gap *gap = den_gap_at(i);

        CHECK(gap != NULL);
        CHECK_STR(gap->step, steps[i]);
        CHECK_EQ(gap->group, groups[i]);
        /* A gap with no section or no owner is a gap nobody can route. */
        CHECK(gap->section != NULL && gap->section[0] != '\0');
        CHECK(gap->owner != NULL && gap->owner[0] != '\0');
        CHECK(gap->reason != NULL && gap->reason[0] != '\0');
    }
    return 0;
}

/* --- the order ------------------------------------------------------------ */

static int case_boot(void)
{
    const fp_state *panel;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light), DEN_OK);

    /* The claim is about the order, so the state before the poll matters: the
     * loop has not run, and the light is off. */
    CHECK_EQ(den_sched_passes(&app.sched), 0u);
    CHECK_EQ(fp_get()->light_on, 0u);
    CHECK_EQ(fp_get()->display_on, 0u);

    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    CHECK_EQ(app.refused, 0u);
    CHECK_EQ(app.outcome, DEN_START_OK);
    CHECK_EQ(app.panel_error, DEN_OK);
    CHECK(den_startup_failed_step(&app.startup) == NULL);
    CHECK_EQ(app.startup.polls, 1u);

    panel = fp_get();
    CHECK_EQ(panel->display_on, 1u);
    CHECK_EQ(panel->light_on, 1u);
    /* §10.7 in one counter: the light never came on over an empty panel, and
     * the panel never slept lit. */
    CHECK_EQ(panel->faults_light_before_picture, 0u);
    CHECK_EQ(panel->faults_lit_without_frame, 0u);
    CHECK_EQ(panel->faults_slept_lit, 0u);
    CHECK_EQ(panel->rows_covered, 240u);
    CHECK_EQ(panel->pixels_written, DEN_FB_PIXELS);

    /* The self-test report, as the page will read it: eight of the display
     * service's nine bring-up steps ran. DEN_SELFTEST_DIRTY_ROW is set by
     * nothing in the display service, and this image will not set it after
     * display-on without making the report's stated order a lie — reported, not
     * patched. */
    CHECK_EQ(den_selftest_passed(&app.bringup.report), 8u);
    CHECK_EQ(den_selftest_failed(&app.bringup.report), 0u);
    CHECK_EQ(app.bringup.report.step[DEN_SELFTEST_DIRTY_ROW], DEN_STEP_NOT_RUN);
    CHECK_EQ(app.bringup.report.panel_type, 0u);

    /* The page was painted and not pushed: the boot wrote exactly one frame, so
     * the second picture is the loop's work and not the boot's. */
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), DEN_FB_H);
    CHECK_EQ(app.bringup.fb.stat.flushes, 1u);

    /* §10.8's order finished before §12.11's loop began. */
    CHECK_EQ(den_sched_passes(&app.sched), 0u);
    return 0;
}

static int case_registered_steps(void)
{
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light), DEN_OK);

    /* One step, one participant, and the count of what is missing on the same
     * struct. If a module lands without its gap leaving den_gaps.c, this case
     * is the one that notices. */
    CHECK_EQ(app.startup.count, 1u);
    CHECK_EQ(app.panel.step.group, 0u);
    CHECK_EQ(app.panel.step.on_expiry, DEN_START_REFUSE);
    CHECK(app.panel.step.timeout_us != 0u);
    CHECK_EQ(den_sched_count(&app.sched), 1u);
    CHECK_STR(den_sched_name_of(&app.sched, 0u), "display");
    CHECK(app.display.part.slice_us != 0u);
    CHECK_EQ(app.unbuilt, den_gap_count());

    /* §10.8's deliberate rule: the index opens only after the panel has a
     * picture. In the order's data that is a later group, and it is checked
     * rather than described. den_gaps.c puts the index in group 1. */
    CHECK(den_gap_at(2u)->group > app.panel.step.group);
    return 0;
}

/* --- the refusal ---------------------------------------------------------- */

static int case_refuse_without_panel(void)
{
    const fp_state *panel;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, NULL, &light), DEN_OK);

    CHECK_EQ(den_app_poll(&app), DEN_ERR_TIMEOUT);
    CHECK_EQ(app.refused, 1u);
    CHECK_EQ(app.booted, 0u);
    CHECK_EQ(app.outcome, DEN_START_REFUSED);
    /* The reason survives, and it is the display service's own vocabulary. */
    CHECK_EQ(app.panel_error, DEN_ERR_ARGUMENT);
    CHECK_STR(den_startup_failed_step(&app.startup), "panel");

    /* Sticky: calling again does not restart the sequence and does not enter
     * the loop. */
    CHECK_EQ(den_app_poll(&app), DEN_ERR_TIMEOUT);
    CHECK_EQ(app.booted, 0u);
    CHECK_EQ(den_sched_passes(&app.sched), 0u);
    CHECK_EQ(app.bringup.fb.stat.flushes, 0u);

    panel = fp_get();
    CHECK_EQ(panel->display_on, 0u);
    CHECK_EQ(panel->light_on, 0u);
    CHECK_EQ(panel->pixels_written, 0u);
    CHECK_EQ(panel->faults_light_before_picture, 0u);
    return 0;
}

/* --- the loop ------------------------------------------------------------- */

static int case_loop_one_band_per_pass(void)
{
    uint32_t bands;
    uint32_t passes;
    uint32_t sched_before;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);

    /* The page first, so the case starts from an idle loop with a clean mask. */
    (void)flush_to_idle();
    CHECK_EQ(app.flushing, 0u);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 0u);
    CHECK_EQ(app.bringup.fb.stat.flushes, 2u); /* the first frame, then the page */
    sched_before = den_sched_passes(&app.sched);

    /* Two dirty rows, far apart, is two bands — and a push is not instant in
     * the model, so a participant that looped until done would start both in
     * one pass. */
    den_pattern_row_cursor(&app.bringup.fb, 20u, 200u,
                           (den_rgb565)DEN_RGB565_BLACK,
                           (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 2u);
    bands = app.bringup.fb.stat.bands;

    CHECK_EQ(den_app_poll(&app), DEN_OK);
    /* One band started, one row still waiting, and the sequence still in
     * flight: that is the yield at the boundary the file declares. */
    CHECK_EQ(app.bringup.fb.stat.bands, bands + 1u);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 1u);
    CHECK_EQ(app.flushing, 1u);

    passes = 1u + flush_to_idle();
    CHECK(passes > 2u); /* a band's transfer is longer than one pass */
    CHECK_EQ(app.flushing, 0u);
    CHECK_EQ(app.bringup.fb.stat.bands, bands + 2u);
    CHECK_EQ(app.bringup.fb.stat.flushes, 3u); /* frame, page, and these rows */
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 0u);
    CHECK_EQ(app.display_faults, 0u);

    /* Every pass was a pass, and nothing was reported: a slice of zero would be
     * a slip on the very first one (§12.11), so this also proves the
     * declaration is real. */
    CHECK_EQ(den_sched_passes(&app.sched), sched_before + passes);
    CHECK_EQ(den_watchdog_total(&app.watchdog), 0u);
    return 0;
}

static int case_loop_idle_touches_nothing(void)
{
    uint32_t pixels;
    uint32_t transfers;
    uint32_t windows;
    uint32_t commands;
    uint32_t passes;
    uint32_t i;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    (void)flush_to_idle();
    CHECK_EQ(app.flushing, 0u);

    pixels = fp_get()->pixels_written;
    transfers = fp_get()->dma_transfers;
    windows = fp_get()->windows;
    commands = fp_get()->cmd_writes;
    passes = den_sched_passes(&app.sched);

    for (i = 0u; i < 3u; i++) {
        CHECK_EQ(den_app_poll(&app), DEN_OK);
    }

    /* An idle pass is a dirty-mask read and nothing else: no window, no DMA, no
     * command, and the loop still counts the pass. */
    CHECK_EQ(fp_get()->pixels_written, pixels);
    CHECK_EQ(fp_get()->dma_transfers, transfers);
    CHECK_EQ(fp_get()->windows, windows);
    CHECK_EQ(fp_get()->cmd_writes, commands);
    CHECK_EQ(den_sched_passes(&app.sched), passes + 3u);
    CHECK_EQ(den_watchdog_total(&app.watchdog), 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"the gaps are named", case_gaps},
    {"the order, and the light last", case_boot},
    {"the steps this image registers", case_registered_steps},
    {"a panel that will not come up", case_refuse_without_panel},
    {"one band per pass", case_loop_one_band_per_pass},
    {"an idle pass touches nothing", case_loop_idle_touches_nothing},
};

int main(void)
{
    return den_test_run("firmware", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
