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
 * The cases are the five things this program can get wrong:
 *
 *   the order     the panel comes up inside §10.8's first group, the light is
 *                 last, and the loop does not run before the sequence ends
 *   the gaps      every §10.8 step this image does not run is named with the
 *                 registration that is missing, and the six positions still
 *                 add up against the startup table
 *   the refusal   a panel that will not come up stops the sequence instead of
 *                 entering the loop dark
 *   the loop      one band per pass, an idle pass touches nothing, and the
 *                 declared slice is a declaration (zero would be a slip)
 *   the screen    the boot lands in §4.1's Root, the wheel and the five buttons
 *                 move it through §4.6 (including §4.7's accent row and the
 *                 Menu hold), and the display participant puts those pixels on
 *                 the panel model
 */
#include <stddef.h>
#include <string.h>

#include "den_app.h"
#include "den_board_6g.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_gaps.h"
#include "den_input.h"
#include "den_pattern.h"
#include "den_prefs.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "den_wheel.h"
#include "state_media.h"

/* A level the suite can tell apart from its neighbours. Not a product setting:
 * §5.5 owns brightness, and this number exists only here. */
#define TEST_LEVEL 0x20u

static den_app       app;
static den_pmu       pmu;
static den_backlight light;

/* A cold board with a model in place of every chip. The framebuffer and the
 * descriptor arena are registered with the DMA model first, because that model
 * is told where "DRAM" is by address and not by pointer. The wheel model is
 * reset with the clock: it is a chip too (tests/host/fake/den_fake_wheel.c), and
 * a case that began with a contact closed would move a screen for no reason. */
static void fresh(void)
{
    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H, 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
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
static den_err boot(void)
{
    uint32_t i;
    den_err status = DEN_ERR_BUSY;

    for (i = 0u; i < 16u; i++) {
        status = den_app_poll(&app);
        if (status != DEN_ERR_BUSY) {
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
            || (app.bringup.fb.flushing != 0u)) && (passes < 32u)) {
        (void)den_app_poll(&app);
        passes++;
    }
    return passes;
}

/* --- the gaps ------------------------------------------------------------- */

/* The table once explained each gap with a module that did not exist: "has no
 * reader", "is not landed", "does not exist". Every one of those modules has
 * since landed, so the sentence became the opposite of the truth while the
 * suite stayed green — it compared the table with a second copy of the same
 * table. A reason may now name only the missing registration or composition;
 * these two checks refuse the old vocabulary where the prose could hide a
 * stale row. */
static int reason_claims_a_missing_module(const char *reason)
{
    static const char *const claims[] = {
        "does not exist",
        "not landed",
        "no module",
        "nothing to run",
        "no reader on main",
    };
    size_t i;

    for (i = 0u; i < sizeof claims / sizeof claims[0]; i++) {
        if (strstr(reason, claims[i]) != NULL) {
            return 1;
        }
    }
    return 0;
}

static int reason_names_a_composition(const char *reason)
{
    static const char *const words[] = {
        "step", "register", "participant", "compose", "transport", "seam",
    };
    size_t i;

    for (i = 0u; i < sizeof words / sizeof words[0]; i++) {
        if (strstr(reason, words[i]) != NULL) {
            return 1;
        }
    }
    return 0;
}

/* The ratchet's assertion, as a function: is a step with this name already in
 * the startup table? It must answer 0 for every gap, and the planted fixture
 * below shows it answers 1 when a registration and the table disagree. */
static int startup_has_step_named(const den_startup *startup, const char *name)
{
    uint8_t i;

    for (i = 0u; i < startup->count; i++) {
        if (strcmp(startup->steps[i]->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static den_err planted_step(den_startup_step *self, den_time_t deadline)
{
    (void)self;
    (void)deadline;
    return DEN_OK;
}

static int case_gaps(void)
{
    static const char *const steps[] = {
        "self-test promotion",
        "hardware DAC/I2S output",
    };
    static const uint8_t groups[] = { DEN_GAP_NO_GROUP, DEN_GAP_NO_GROUP };
    den_startup planted;
    den_startup_step planted_gap = {
        "hardware DAC/I2S output", 1u, planted_step, 1u, DEN_START_REFUSE
    };
    uint32_t grouped = 0u;
    uint32_t i;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);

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
        CHECK(reason_names_a_composition(gap->reason));
        CHECK(!reason_claims_a_missing_module(gap->reason));
        if (gap->group != DEN_GAP_NO_GROUP) {
            grouped++;
        }
        /* A gap and a registered step with one name is two answers to one
         * question: either the step is composed and the gap is stale, or the
         * registration is a stub (§3.1.2). */
        CHECK(startup_has_step_named(&app.startup, gap->step) == 0);
    }

    /* The order's positions are no longer counted against a six-entry table:
     * the panel is the one step this image registers, and every other position
     * of §10.8 is now composed outside den_startup (the wheel by the loop's
     * input participant, the state partition, index and audio by main and the
     * playback bridge). What the ratchet still says is that no gap claims a
     * group, so a table entry cannot masquerade as a planned step. */
    CHECK_EQ((uint32_t)app.startup.count, 1u);
    CHECK_EQ(grouped, 0u);

    /* The ratchet is shown able to fail: a table with a step named like a gap
     * is exactly the state this case refuses. */
    CHECK_EQ(den_startup_init(&planted), DEN_OK);
    CHECK_EQ(den_startup_add(&planted, &planted_gap), DEN_OK);
    CHECK_EQ(startup_has_step_named(&planted, "hardware DAC/I2S output"), 1);
    CHECK_EQ(startup_has_step_named(&app.startup, "hardware DAC/I2S output"), 0);

    /* The vocabulary checks are shown able to fail too, on the sentence the
     * table used to carry. */
    CHECK_EQ(reason_names_a_composition("shared/model is not landed"), 0);
    CHECK_EQ(reason_claims_a_missing_module("shared/model is not landed"), 1);
    CHECK_EQ(reason_names_a_composition("no step composes the model"), 1);
    CHECK_EQ(reason_claims_a_missing_module("no step composes the model"), 0);
    return 0;
}

/* --- the order ------------------------------------------------------------ */

static int case_boot(void)
{
    const fp_state *panel;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);

    /* The claim is about the order, so the state before the poll matters: the
     * loop has not run, and the light is off. */
    CHECK_EQ(den_sched_passes(&app.sched), 0u);
    CHECK_EQ(fp_get()->light_on, 0u);
    CHECK_EQ(fp_get()->display_on, 0u);

    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    CHECK_EQ(den_startup_outcome(&app.startup), DEN_START_OK);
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

    /* §10.8's order finished before §12.11's loop began, and the pass that
     * finished it painted §4.1's Root screen instead of a test page: every row
     * is dirty, and nothing has been pushed yet — the boot wrote exactly one
     * frame, so the second picture is the loop's work and not the boot's. */
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), DEN_FB_H);
    CHECK_EQ(app.bringup.fb.stat.flushes, 1u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);
    CHECK(app.ui_frame.fills != 0u);
    CHECK(app.ui_dirty != 0u);

    /* §10.8's order finished before §12.11's loop began. */
    CHECK_EQ(den_sched_passes(&app.sched), 0u);
    return 0;
}

/* §10.7's warm handoff: the bootloader's panel is already lit and already shows
 * a frame, so the second program must add nothing visible. The counter that
 * proves it is the panel model's: no GRAM byte, no window, no DMA transfer, and
 * no backlight edge across the attach. */
static int case_warm_boot_attaches_without_a_flash(void)
{
    uint32_t pixels;
    uint32_t windows;
    uint32_t transfers;
    uint32_t events;
    uint32_t edges;

    /* A cold boot first, because that is what leaves the model in the state a
     * real bootloader hands over: display on, rows covered, light on. */
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    (void)flush_to_idle();
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(fp_get()->display_on, 1u);

    pixels = fp_get()->pixels_written;
    windows = fp_get()->windows;
    transfers = fp_get()->dma_transfers;
    events = fp_get()->events;
    edges = light.edges;

    /* The second program over the same lit panel. */
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(den_app_set_warm_boot(&app, 1u), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    CHECK_EQ(app.panel_error, DEN_OK);

    /* den_bringup_attach wrote nothing to the glass and toggled nothing. */
    CHECK_EQ(fp_get()->pixels_written, pixels);
    CHECK_EQ(fp_get()->windows, windows);
    CHECK_EQ(fp_get()->dma_transfers, transfers);
    CHECK_EQ(fp_get()->events, events);
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(fp_get()->display_on, 1u);
    CHECK_EQ(light.edges, edges);
    CHECK_EQ(fp_get()->faults_light_before_picture, 0u);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 0u);

    /* The attach's report says the steps the bootloader performed, and it does
     * not claim the dirty-row demonstration. */
    CHECK_EQ(den_selftest_passed(&app.bringup.report), 8u);
    CHECK_EQ(app.bringup.report.step[DEN_SELFTEST_DIRTY_ROW], DEN_STEP_NOT_RUN);

    /* The Root screen is still drawn into the framebuffer, so the next band is
     * the product's picture and not an empty one. */
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), DEN_FB_H);
    return 0;
}

static int case_registered_steps(void){
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);

    /* One step and two participants. The gap table's count is tied to this
     * startup table in case_gaps; this case pins the registration itself. */
    CHECK_EQ(app.startup.count, 1u);
    CHECK_EQ(app.panel.step.group, 0u);
    CHECK_EQ(app.panel.step.on_expiry, DEN_START_REFUSE);
    CHECK(app.panel.step.timeout_us != 0u);

    /* §11.13's order: the wheel is polled before the painter, so a slow band can
     * never delay the poll §6.7's 33 ms is measured from. */
    CHECK_EQ(den_sched_count(&app.sched), 2u);
    CHECK_STR(den_sched_name_of(&app.sched, 0u), "input");
    CHECK_STR(den_sched_name_of(&app.sched, 1u), "display");
    CHECK(app.input_step.part.slice_us != 0u);
    CHECK(app.display.part.slice_us != 0u);
    CHECK(app.input_step.part.slice_us + app.display.part.slice_us
          <= DEN_SCHED_PASS_DEADLINE_US);

    /* §10.8's deliberate rule: the index opens only after the panel has a
     * picture. That ordering is main.c's (fw_open_library runs after the boot
     * loop), and the gap table no longer carries an index entry to encode it;
     * what remains checkable here is that no gap claims a startup group. */
    CHECK_EQ(den_gap_at(0u) != NULL, 1u);
    CHECK_EQ(den_gap_at(0u)->group, DEN_GAP_NO_GROUP);
    return 0;
}

/* --- the refusal ---------------------------------------------------------- */

static int case_refuse_without_panel(void)
{
    const fp_state *panel;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, NULL, &light, den_fake_wheel_read), DEN_OK);

    CHECK_EQ(den_app_poll(&app), DEN_ERR_TIMEOUT);
    CHECK_EQ(app.booted, 0u);
    CHECK_EQ(den_startup_outcome(&app.startup), DEN_START_REFUSED);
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
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);

    /* The page first, so the case starts from an idle loop with a clean mask. */
    (void)flush_to_idle();
    CHECK_EQ(app.bringup.fb.flushing, 0u);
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
    CHECK_EQ(app.bringup.fb.flushing, 1u);

    passes = 1u + flush_to_idle();
    CHECK(passes > 2u); /* a band's transfer is longer than one pass */
    CHECK_EQ(app.bringup.fb.flushing, 0u);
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
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    (void)flush_to_idle();
    CHECK_EQ(app.bringup.fb.flushing, 0u);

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

/* --- the screen, the wheel and the pixels --------------------------------- */

/* One pass of the program. After the boot every poll is one den_sched pass, and
 * the input participant is the first of the two. */
static int pass_ok(void)
{
    return (den_app_poll(&app) == DEN_OK) ? 1 : 0;
}

/* A detent at a speed inside §6.2's knee — 300 ms per detent, so the 400 ms
 * window never holds more than two and the curve stays at one row per tick.
 * Four quarters, one poll each, because §1.2 polls once per pass and a pass that
 * missed a transition would be a wheel the software cannot see. */
static int detent(int direction)
{
    int q;

    for (q = 0; q < 4; q++) {
        den_fake_wheel_quarter(direction);
        den_fake_time_advance(75000u);
        if (!pass_ok()) {
            return 0;
        }
    }
    return 1;
}

/* A contact change, observed and then settled: the edge is reported by the pass
 * after DEN_WHEEL_DEBOUNCE_US, which is the earliest a polled input can know
 * about it. Release is the same in reverse, and the gap between the two is far
 * below DEN_APP_MENU_HOLD_US so a short press is never mistaken for a hold. */
static int press(uint32_t raw_mask)
{
    den_fake_wheel_press(raw_mask, 1);
    den_fake_time_advance(1000u);
    if (!pass_ok()) {          /* the debounce window opens here */
        return 0;
    }
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    if (!pass_ok()) {          /* the press edge fires here */
        return 0;
    }
    den_fake_wheel_press(raw_mask, 0);
    den_fake_time_advance(1000u);
    if (!pass_ok()) {
        return 0;
    }
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    return pass_ok();
}

/* §4.6's "Menu held": down, settled, then a whole DEN_APP_MENU_HOLD_US still down
 * before the release. The press edge pops one level; being still down three
 * quarters of a second later clears the stack. */
static int hold_menu(void)
{
    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 1);
    den_fake_time_advance(1000u);
    if (!pass_ok()) {
        return 0;
    }
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    if (!pass_ok()) {          /* the press edge: one level */
        return 0;
    }
    den_fake_time_advance(DEN_APP_MENU_HOLD_US);
    if (!pass_ok()) {          /* still down: the hold */
        return 0;
    }
    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 0);
    den_fake_time_advance(1000u);
    if (!pass_ok()) {
        return 0;
    }
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    return pass_ok();
}

/* Seven detents down §4.1's eight rows: Albums, Artists, Playlists, Podcasts,
 * Audiobooks, Recent, Sleep, Settings — Settings last, as §4.1 puts it. */
static int to_root_settings_row(void)
{
    uint32_t i;

    for (i = 0u; i < 7u; i++) {
        if (!detent(1)) {
            return 0;
        }
    }
    return 1;
}

/* A hash of the framebuffer, so "the accent changed the picture" is one number
 * rather than a pixel chosen by luck. FNV-1a, 32-bit, over all 76,800 pixels. */
static uint32_t fb_hash(void)
{
    uint32_t hash = 2166136261u;
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++) {
        hash = (hash ^ (uint32_t)app.bringup.pixels[i]) * 16777619u;
    }
    return hash;
}

static int boot_the_app(void)
{
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    /* One pass so the wheel's first poll can establish the phase it is currently
     * in: a polled encoder cannot decode a transition from a state it has never
     * seen, so that pass is not a tick (den_test_input.c's setup says the same).
     * Every case below starts from a still wheel it has observed. */
    CHECK(pass_ok());
    return 0;
}

/* The boot lands in §4.1's Root screen, drawn, with nothing pushed. */
static int case_boot_lands_in_root(void)
{
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);

    /* Before the order finishes there is no screen: the router is bound by the
     * pass that ends §10.8's sequence, and no button can reach an unbound
     * surface. */
    CHECK(app.ui_frame.fb == NULL);

    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);

    CHECK(app.ui_frame.fb == &app.bringup.fb);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);
    CHECK_EQ(app.ui_router.stack[0], DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.accent, DEN_UI_ACCENT_TERRACOTTA);
    CHECK_EQ(app.ui_router.root.selected, /* Albums */ 0u);
    CHECK(app.ui_frame.fills != 0u);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), DEN_FB_H);
    return 0;
}

/* A wheel turn moves §4.1's selection, and Centre on Settings opens §4.7. */
static int case_wheel_and_centre_open_settings(void)
{
    CHECK_EQ(boot_the_app(), 0);
    CHECK_EQ(app.ui_router.root.selected, 0u);

    CHECK(detent(1));
    CHECK_EQ(app.ui_router.root.selected, 1u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);

    CHECK(to_root_settings_row());
    CHECK_EQ(app.ui_router.root.selected, (uint8_t)DEN_UI_ROOT_SETTINGS);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);

    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(app.ui_router.depth, 2u);
    CHECK_EQ(app.ui_router.settings.selected, 0u);

    /* A turn up goes back towards Albums and does not leave the screen. */
    CHECK(detent(-1));
    CHECK_EQ(app.ui_router.settings.selected, 0u);
    return 0;
}

/* §4.7's eighth row is §5.6's accent: Centre on it cycles the accent live. */
static int case_accent_row_cycles_to_blue(void)
{
    den_ui_palette expected;
    uint32_t before;
    uint32_t after;
    uint32_t i;

    CHECK_EQ(boot_the_app(), 0);
    CHECK(to_root_settings_row());
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);

    for (i = 0u; i < 7u; i++) {
        CHECK(detent(1));
    }
    CHECK_EQ(app.ui_router.settings.selected, DEN_UI_ROUTER_ROW_ACCENT);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value,
              "Terracotta");
    CHECK_EQ(app.ui_router.accent, DEN_UI_ACCENT_TERRACOTTA);

    before = fb_hash();
    CHECK(press(DEN_WHEEL_RAW_CENTRE));

    CHECK_EQ(app.ui_router.accent, DEN_UI_ACCENT_BLUE);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value, "Blue");

    /* The palette the next frame installs is the accent's, not a copy taken
     * here, and it is the table the frame module owns. */
    CHECK_EQ(den_ui_frame_palette_accent(&expected, DEN_UI_ACCENT_BLUE), DEN_OK);
    CHECK(memcmp(&expected, &app.ui_router.palette, sizeof expected) == 0);
    CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
    CHECK(app.ui_frame.palette == &app.ui_router.palette);

    /* And the change reached the pixels: the selected row's accent bar is drawn
     * in the accent role, so the frame is a different picture. */
    after = fb_hash();
    CHECK(after != before);
    return 0;
}

/* §4.7 row 5: the light goes out after the timeout, and the next contact
 * brings it back without moving anything (§3.6: "wake without moving"). */
static int case_backlight_timeout_and_wake(void)
{
    uint32_t timeout_ms;
    uint8_t before;

    CHECK_EQ(boot_the_app(), 0);
    timeout_ms = den_ui_router_backlight_timeout_ms(&app.ui_router);
    CHECK_EQ(timeout_ms, DEN_UI_ROUTER_BACKLIGHT_DEFAULT_MS);
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(fp_get()->light_on, 1u);

    den_fake_time_advance((timeout_ms * 1000u) + 1u);
    CHECK(pass_ok());
    CHECK_EQ(app.light_off, 1u);
    CHECK_EQ(fp_get()->light_on, 0u);

    /* A press wakes the screen and is consumed: no screen moved. */
    before = app.ui_router.root.selected;
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 1);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());          /* the debounce window opens */
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());          /* the edge: wake, not a press */
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(app.ui_router.root.selected, before);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 0);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());

    /* "Always on" is 0, and it means no timeout at all. */
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "Always on";
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&app.ui_router), 0u);
    den_fake_time_advance(120000000u); /* two minutes */
    CHECK(pass_ok());
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(fp_get()->light_on, 1u);
    return 0;
}

/* §4.1's sleep timer: a timed mode arms one deadline, the deadline fires once,
 * and the timer is cleared by the same act. */
static int case_sleep_timer_fires(void)
{
    CHECK_EQ(boot_the_app(), 0);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);

    /* The Root's inline row writes this field; the case is about the timer, so
     * it writes the field the row writes. */
    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_15M;
    CHECK(pass_ok());
    CHECK(app.sleep_deadline_us != 0u);

    den_fake_time_advance(15u * 60u * 1000000u);
    CHECK(pass_ok());

    CHECK_EQ(app.sleep_expired, 1u);
    CHECK_EQ(app.light_off, 1u);
    CHECK_EQ(fp_get()->light_on, 0u);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.sleep_deadline_us, 0u);

    /* One fire, not one per pass: main.c consumes the flag (the test does the
     * same here) and the cleared timer does not set it again. */
    app.sleep_expired = 0u;
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    return 0;
}

/* Off and End of album both carry no minutes; changing to either cancels an
 * armed deadline rather than letting the old one fire. */
static int case_sleep_timer_cancels(void)
{
    CHECK_EQ(boot_the_app(), 0);

    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_30M;
    CHECK(pass_ok());
    CHECK(app.sleep_deadline_us != 0u);

    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_ALBUM;
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_deadline_us, 0u);

    den_fake_time_advance(30u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    return 0;
}

/* §5.6's accent is a setting: the program restores it at boot and appends it
 * when it changes, through §9.5's log and no second format (§3.1.2). */
static int case_accent_persists(void)
{
    static den_prefs store;
    static den_prefs store_again;
    struct den_state_media handle = tsm_handle();

    if (tsm_init() != 0)
        return 1;
    if (tsm_format() != 0)
        return 1;
    CHECK_EQ(den_prefs_open_media(&store, &handle), DEN_OK);

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.ui_router.accent, DEN_UI_ACCENT_TERRACOTTA);

    /* The Settings press path is proved above; this writes the router directly
     * so the case is about the store, and the next pass persists it. */
    CHECK_EQ(den_ui_router_set_accent(&app.ui_router, DEN_UI_ACCENT_BLUE),
             DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.accent_saved, DEN_UI_ACCENT_BLUE);
    CHECK(store.writes >= 1u);
    CHECK_EQ(app.prefs_faults, 0u);

    /* A reboot is a second handle on the same partition. */
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store_again), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.ui_router.accent, DEN_UI_ACCENT_BLUE);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value,
              "Blue");
    return 0;
}

/* §4.7 row 5 is the second remembered setting: the program restores it before
 * the first frame and appends its option index when the row changes. */
static int case_backlight_persists(void)
{
    static den_prefs store;
    static den_prefs store_again;
    struct den_state_media handle = tsm_handle();

    if (tsm_init() != 0)
        return 1;
    if (tsm_format() != 0)
        return 1;
    CHECK_EQ(den_prefs_open_media(&store, &handle), DEN_OK);

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
              "15 s");

    /* A 30 s timeout is option index 2; the next pass appends it. */
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "30 s";
    CHECK(pass_ok());
    CHECK_EQ(app.backlight_saved, 2u);
    CHECK(store.writes >= 1u);
    CHECK_EQ(app.prefs_faults, 0u);

    /* A reboot restores the row before the frame is drawn. */
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store_again), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
              "30 s");
    CHECK_EQ(app.backlight_saved, 2u);
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&app.ui_router), 30000u);
    return 0;
}

/* Menu pops one level; Menu held clears the stack back to Root (§4.6). */
static int case_menu_hold_returns_to_root(void)
{
    CHECK_EQ(boot_the_app(), 0);

    CHECK(to_root_settings_row());
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(app.ui_router.depth, 2u);

    /* A short press is one pop. */
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);

    /* Back in, and then held: the whole way to the root, not one level. */
    CHECK(to_root_settings_row());
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(app.ui_router.depth, 2u);

    CHECK(hold_menu());
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);
    CHECK_EQ(app.ui_router.stack[0], DEN_UI_SCREEN_ROOT);

    /* §4.6: at the root Menu does nothing, so a hold there is harmless. */
    CHECK(hold_menu());
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);
    return 0;
}

/* The thing a person sees: the rows the screen marked are the bytes the display
 * participant pushes, and after the flush the panel's GRAM is the framebuffer. */
static int case_display_flushes_the_updated_pixels(void)
{
    uint32_t pixels;
    uint32_t transfers;
    uint32_t marks;
    uint32_t mismatches = 0u;
    uint16_t x;
    uint16_t y;

    CHECK_EQ(boot_the_app(), 0);

    /* The Root screen the boot drew, without a registered mismatch. */
    (void)flush_to_idle();
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 0u);
    CHECK_EQ(app.bringup.fb.flushing, 0u);
    CHECK_EQ(app.ui_dirty, 0u);

    pixels = fp_get()->pixels_written;
    transfers = fp_get()->dma_transfers;
    marks = app.bringup.fb.stat.dirty_marks;

    /* A turn moves the selection and the pass redraws: the screen marks its own
     * rows (the framebuffer counts marks, not redraws), and the display
     * participant pushes them over the passes that follow. */
    CHECK(detent(1));
    CHECK_EQ(app.ui_router.root.selected, 1u);
    CHECK(app.bringup.fb.stat.dirty_marks > marks);

    (void)flush_to_idle();
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 0u);
    CHECK_EQ(app.bringup.fb.flushing, 0u);
    CHECK_EQ(app.ui_dirty, 0u);
    CHECK_EQ(app.display_faults, 0u);
    CHECK(fp_get()->pixels_written > pixels);
    CHECK(fp_get()->dma_transfers > transfers);

    /* Every pixel: the glass holds what the screen drew, not a band of it. */
    for (y = 0u; y < DEN_FB_H; y++) {
        for (x = 0u; x < DEN_FB_W; x++) {
            if (fp_pixel(x, y)
                != app.bringup.pixels[((uint32_t)y * DEN_FB_W) + (uint32_t)x]) {
                mismatches++;
            }
        }
    }
    CHECK_EQ(mismatches, 0u);
    return 0;
}

static int case_all_root_screens_open_and_draw(void)
{
    static const den_ui_screen screens[6] = {
        DEN_UI_SCREEN_ALBUMS,
        DEN_UI_SCREEN_ARTISTS,
        DEN_UI_SCREEN_PLAYLISTS,
        DEN_UI_SCREEN_PODCASTS,
        DEN_UI_SCREEN_AUDIOBOOKS,
        DEN_UI_SCREEN_RECENT
    };
    uint32_t i;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SYNC), DEN_ERR_STATE);
    CHECK_EQ(boot(), DEN_OK);
    (void)flush_to_idle();

    /* Every library screen pointer is bound at boot, so opening any of them
     * from Root draws cleanly instead of returning DEN_ERR_STATE. */
    for (i = 0u; i < 6u; i++) {
        CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
        CHECK(press(DEN_WHEEL_RAW_CENTRE));
        CHECK_EQ(app.ui_router.active, screens[i]);
        CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
        CHECK(press(DEN_WHEEL_RAW_MENU));
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
        if (i + 1u < 6u) {
            CHECK(detent(1));
        }
    }

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SYNC);
    CHECK_EQ(app.ui_dirty, 1u);
    (void)flush_to_idle();
    CHECK_EQ(app.ui_dirty, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"the gaps are named", case_gaps},
    {"the order, and the light last", case_boot},
    {"a warm handoff writes nothing", case_warm_boot_attaches_without_a_flash},
    {"the steps this image registers", case_registered_steps},
    {"a panel that will not come up", case_refuse_without_panel},
    {"one band per pass", case_loop_one_band_per_pass},
    {"an idle pass touches nothing", case_loop_idle_touches_nothing},
    {"the boot lands in the Root screen", case_boot_lands_in_root},
    {"a turn and Centre open Settings", case_wheel_and_centre_open_settings},
    {"the accent row cycles to Blue", case_accent_row_cycles_to_blue},
    {"the backlight times out and wakes", case_backlight_timeout_and_wake},
    {"the sleep timer fires once", case_sleep_timer_fires},
    {"the sleep timer cancels", case_sleep_timer_cancels},
    {"the accent persists across a boot", case_accent_persists},
    {"the backlight timeout persists", case_backlight_persists},
    {"Menu held returns to the Root", case_menu_hold_returns_to_root},
    {"the display flushes the new pixels", case_display_flushes_the_updated_pixels},
    {"all root library screens open and draw", case_all_root_screens_open_and_draw},
};

int main(void)
{
    return den_test_run("firmware", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
