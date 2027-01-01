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
#include <stdio.h>
#include <string.h>

#include "den_app.h"
#include "den_board_6g.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_gaps.h"
#include "den_input.h"
#include "den_library_bridge.h"
#include "den_pattern.h"
#include "den_playback_bridge.h"
#include "den_prefs.h"
#include "den_power.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "den_wheel.h"
#include "index_fixture.h"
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
    den_startup planted;
    den_startup_step planted_gap = {
        "hardware DAC/I2S output", 1u, planted_step, 1u, DEN_START_REFUSE
    };

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);

    /* The list is empty, and the empty list is the claim: §10.8's promotion is
     * called from main.c after the program's self-test, and the hardware
     * DAC/I2S is composed by den_playback_bridge through den_codec and den_i2s.
     * Every index past the end is NULL, and there is no zero-length array. */
    CHECK_EQ(den_gap_count(), 0u);
    CHECK(den_gap_at(0u) == NULL);
    CHECK(den_gap_at(1u) == NULL);

    /* The ratchet still refuses the state it was built for: a step whose name
     * is a gap's is either a stale gap or a stub. With no gaps the comparison
     * is trivial, so the demonstration uses the planted table and the name the
     * table used to carry. */
    CHECK_EQ(den_startup_init(&planted), DEN_OK);
    CHECK_EQ(den_startup_add(&planted, &planted_gap), DEN_OK);
    CHECK_EQ(startup_has_step_named(&planted, "hardware DAC/I2S output"), 1);
    CHECK_EQ(startup_has_step_named(&app.startup, "hardware DAC/I2S output"), 0);
    CHECK_EQ((uint32_t)app.startup.count, 1u);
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
    /* The router draws on the caller's frame directly: its fills and its
     * installed palette pointer land on app.ui_frame. */
    CHECK(app.ui_frame.fills != 0u);
    CHECK(app.ui_frame.palette == &app.ui_router.palette);
    CHECK(app.bringup.fb.stat.dirty_marks != 0u);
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
    uint32_t writes;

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

    writes = fp_i2c_get()->register_writes;
    /* The second program over the same lit panel. */
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(den_app_set_warm_boot(&app, 1u), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    CHECK_EQ(app.panel_error, DEN_OK);

    CHECK_EQ(fp_i2c_get()->register_writes, writes);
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
    CHECK_EQ(app.panel.step.on_expiry, DEN_START_DEGRADE);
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
     * what remains checkable here is that the table is empty, so no step can
     * masquerade as a planned one. */
    CHECK_EQ(den_gap_count(), 0u);
    CHECK(den_gap_at(0u) == NULL);
    return 0;
}

/* --- the refusal ---------------------------------------------------------- */

/* The panel step degrades on failure rather than refusing the boot: a
 * slow panel (whose own init waits outrun the guessed limit) comes up
 * late instead of reset-looping. The failure is recorded, not hidden. */
static int case_degrade_without_panel(void)
{
    const fp_state *panel;

    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, NULL, &light, den_fake_wheel_read), DEN_OK);

    CHECK_EQ(den_app_poll(&app), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    CHECK_EQ(den_startup_outcome(&app.startup), DEN_START_DEGRADED);
    /* The reason survives, and it is the display service's own vocabulary. */
    CHECK_EQ(app.panel_error, DEN_ERR_ARGUMENT);
    CHECK_STR(den_startup_failed_step(&app.startup), "panel");

    panel = fp_get();
    CHECK_EQ(panel->display_on, 0u);
    CHECK_EQ(panel->light_on, 0u);
    CHECK_EQ(panel->pixels_written, 0u);
    CHECK_EQ(panel->faults_light_before_picture, 0u);
    return 0;
}

/* Warm-boot brightness: with no prefs partition to load a level from, the
 * boot completion still applies the router's level to the light, instead
 * of leaving it at whatever the light was initialised with. */
static int case_boot_applies_brightness_without_prefs(void)
{
    fresh();
    CHECK_EQ(den_pmu_init(&pmu), DEN_OK);
    CHECK_EQ(den_backlight_init(&light, &pmu, 0x3Fu), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    /* The router's default level (index 1, 0x20) reached the PMU. */
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS),
             den_ui_router_brightness_level(&app.ui_router));
    CHECK(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS) != 0x3Fu);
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
 * Audiobooks, Sleep timer, Games, Settings — Settings last, as §4.1 puts it
 * (Games holds the row Recently added held, §4.1 as amended 2026-12-11). */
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

/* The same boot, with the fake clock already near the 2^32 µs wrap when the
 * boot stamps its idle reference. fresh() resets the clock to zero, so the
 * set lands between it and den_app_init: every stamp the boot makes then
 * sits just before the wrap, and an advance crosses it. */
static int boot_the_app_at(uint32_t us)
{
    fresh();
    den_fake_time_set(us);
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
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
    /* The router draws on the caller's frame directly: its fills and its
     * installed palette pointer land on app.ui_frame. */
    CHECK(app.ui_frame.fills != 0u);
    CHECK(app.ui_frame.palette == &app.ui_router.palette);
    CHECK(app.bringup.fb.stat.dirty_marks != 0u);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), DEN_FB_H);
    return 0;
}

static int case_update_confirmation(void)
{
    CHECK_EQ(boot_the_app_at(0xFFFF0000u), 0);
    CHECK(app.ui_router.root.update_notice == NULL);
    den_app_confirm_update(&app);
    CHECK(pass_ok());
    CHECK(app.ui_router.root.update_notice != NULL);
    den_fake_time_advance(6000000u);
    CHECK(pass_ok());
    CHECK(app.ui_router.root.update_notice == NULL);
    den_app_confirm_update(&app);
    CHECK(detent(1));
    CHECK(app.ui_router.root.update_notice == NULL);
    CHECK_EQ(app.ui_router.root.selected, 1u);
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

    CHECK(detent(1));
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    for (i = 0u; i < 2u; i++) {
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
    {
        uint32_t marks;

        /* A draw while the LCD is flushing is refused by the framebuffer,
         * so quiesce first; the direct draw then marks rows. */
        (void)flush_to_idle();
        marks = app.bringup.fb.stat.dirty_marks;
        CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
        /* The router installs its palette on the caller's frame directly:
         * the palette pointer and the fill counters are the caller's. */
        CHECK(app.ui_frame.fills != 0u);
        CHECK(app.ui_frame.palette == &app.ui_router.palette);
        CHECK(app.bringup.fb.stat.dirty_marks > marks);
    }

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
    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_10M;
    CHECK(pass_ok());
    CHECK(app.sleep_deadline_us != 0u);

    den_fake_time_advance(10u * 60u * 1000000u);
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

/* The two long timed choices the unified timer added: 40 and 120 minutes, the
 * second counted by wrap-safe deltas across den_time_t's 32-bit wrap. */
static int case_sleep_timer_long_options_fire(void)
{
    CHECK_EQ(boot_the_app(), 0);
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "Always on";
    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_40M;
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_remaining_us, 40u * 60u * 1000000u);
    den_fake_time_advance(39u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.sleep_remaining_us, 60u * 1000000u);
    den_fake_time_advance(60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 1u);
    CHECK_EQ(app.light_off, 1u);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);

    /* 120 minutes starting near the wrap: arm, wrap, fire exactly once. */
    CHECK_EQ(boot_the_app(), 0);
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "Always on";
    den_fake_time_set(0xFFFF0000u);
    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_120M;
    CHECK(pass_ok());
    CHECK(app.sleep_remaining_us == 7200000000ULL);
    den_fake_time_advance(60u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK(app.sleep_remaining_us == 3600000000ULL);
    den_fake_time_advance(59u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.sleep_remaining_us, 60u * 1000000u);
    den_fake_time_advance(60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 1u);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);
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

/* While the Sync screen owns the cable the sleep timer is disarmed: its
 * deadline does not fire (powering the device off mid-sync), it does not fire
 * deferred on the first pass after the cable leaves either, and the selection
 * is cleared and persisted Off rather than left stale in Root or on the next
 * boot. */
static int case_sleep_timer_disarmed_while_sync(void)
{
    static den_prefs store;
    static den_prefs store_again;
    struct den_state_media handle = tsm_handle();
    uint8_t value = 99u;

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
    CHECK_EQ(app.booted, 1u);
    CHECK(pass_ok());

    /* Keep the backlight timeout out of this case: its 15 s would fire
     * during the long advance below and muddy the sleep assertion. */
    app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value =
        "Always on";
    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_10M;
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_remaining_us, 10u * 60u * 1000000u);
    CHECK(app.sleep_deadline_us != 0u);
    CHECK_EQ(app.prefs_faults, 0u);
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_timer(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 10u);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_deadline_us, 0u);
    CHECK_EQ(app.sleep_remaining_us, 0u);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.ui_router.root.sleep_active,
             (uint8_t)DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.ui_router.root.sleep_cursor,
             (uint8_t)DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.prefs_faults, 0u);
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_timer(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);
    CHECK_EQ(den_prefs_load_sleep_album(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);

    den_fake_time_advance(10u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(app.sleep_remaining_us, 0u);

    /* Leaving Sync into Root does not re-arm the cleared timer or restore a
     * stale selection; a new choice still arms a fresh countdown. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.ui_router.root.sleep_active,
             (uint8_t)DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.sleep_remaining_us, 0u);
    CHECK_EQ(app.sleep_deadline_us, 0u);
    den_fake_time_advance(10u * 60u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(app.sleep_remaining_us, 0u);

    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_10M;
    CHECK(pass_ok());
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_10M);
    CHECK_EQ(app.sleep_remaining_us, 10u * 60u * 1000000u);
    CHECK(app.sleep_deadline_us != 0u);

    /* End of album is a sleep-timer selection too: Sync clears it and the
     * persisted album flag alongside the minute space. */
    CHECK_EQ(den_ui_router_set_sleep_mode(&app.ui_router, DEN_UI_SLEEP_ALBUM),
             DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_ALBUM);
    CHECK_EQ(app.sleep_remaining_us, 0u);
    CHECK_EQ(app.prefs_faults, 0u);
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 1u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.ui_router.root.sleep_active,
             (uint8_t)DEN_UI_SLEEP_OFF);
    CHECK_EQ(app.sleep_remaining_us, 0u);
    CHECK_EQ(app.sleep_deadline_us, 0u);
    CHECK_EQ(app.prefs_faults, 0u);
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_sleep_album(&store_again, &value), DEN_OK);
    CHECK_EQ(value, 0u);
    return 0;
}

static int case_direct_game_keys(void)
{
    static const uint32_t keys[] = { DEN_WHEEL_RAW_MENU, DEN_WHEEL_RAW_NEXT,
                                     DEN_WHEEL_RAW_PLAY, DEN_WHEEL_RAW_PREV };
    static const uint8_t target[] = { 1u, 7u, 13u, 4u };
    uint8_t tiles[16] = { 0u };
    uint32_t i;
    den_ui_game2048 *g = &app.ui_router.game2048;
    CHECK_EQ(boot_the_app(), 0);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAME2048), DEN_OK);
    app.ui_router.now_playing.playing = 1u;
    tiles[5] = 6u;
    for (i = 0u; i < 4u; i++)
    {
        uint32_t rng;
        CHECK(den_ui_game2048_restore(g, tiles, 0u, 0u, 0u, 0u, 0u, 0u, 123u));
        den_fake_wheel_press(keys[i], 1);
        CHECK(pass_ok());
        den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
        CHECK(pass_ok());
        CHECK_EQ(g->tiles[target[i]], 6u);
        CHECK_EQ(g->motion, DEN_UI_GAME_STEPS);
        rng = g->rng.state;
        /* Release before the long wait: a Menu held 750 ms now leaves the
         * game for Root (case_menu_hold_inside_games_returns_to_root), so
         * the motion drain is watched with the key already up. */
        den_fake_wheel_press(keys[i], 0);
        CHECK(pass_ok());
        den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
        CHECK(pass_ok());
        den_fake_time_advance(1200000u);
        CHECK(pass_ok());
        CHECK_EQ(g->motion, 0u);
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_GAME2048);
        CHECK_EQ(app.ui_router.now_playing.playing, 1u);
        CHECK_EQ(g->rng.state, rng);
    }
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.game_options, 1u);
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK_EQ(app.ui_router.game_options, 0u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_CHESS), DEN_OK);
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 1);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_APP_CENTER_QUEUE_HOLD_US);
    CHECK(pass_ok());
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 0);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.ui_router.game_options, 1u);
    CHECK_EQ(app.ui_router.chess.from, 64u);
    CHECK(press(DEN_WHEEL_RAW_NEXT));
    CHECK_EQ(app.ui_router.game_options, 2u);
    CHECK(press(DEN_WHEEL_RAW_PREV));
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.game_options, 0u);
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK_EQ(app.ui_router.chess.cursor, 44u);
    CHECK(press(DEN_WHEEL_RAW_PREV));
    CHECK_EQ(app.ui_router.chess.cursor, 43u);
    CHECK(press(DEN_WHEEL_RAW_NEXT));
    CHECK(press(DEN_WHEEL_RAW_PLAY));
    CHECK_EQ(app.ui_router.chess.cursor, 52u);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(app.ui_router.chess.cursor, 52u);
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.chess.pos.board[36], 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SUDOKU), DEN_OK);
    CHECK(press(DEN_WHEEL_RAW_PLAY));
    CHECK_EQ(app.ui_router.game_options, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    return 0;
}

/* Menu held 750 ms inside a game dispatches DEN_UI_INPUT_MENU_HOLD and
 * returns to Root — from button games and real-time games alike — while a
 * short press keeps its in-game meaning (case_direct_game_keys). */
static int case_menu_hold_inside_games_returns_to_root(void)
{
    static const den_ui_screen direct[] = {
        DEN_UI_SCREEN_GAME2048, DEN_UI_SCREEN_SUDOKU, DEN_UI_SCREEN_CHESS
    };
    static const uint8_t hub[] = {
        DEN_UI_GAME_SNAKE, DEN_UI_GAME_TETRIS, DEN_UI_GAME_MEMORY
    };
    uint32_t i;

    CHECK_EQ(boot_the_app(), 0);
    for (i = 0u; i < (sizeof direct / sizeof direct[0]); ++i)
    {
        CHECK_EQ(den_app_show_screen(&app, direct[i]), DEN_OK);
        CHECK_EQ(app.ui_router.active, direct[i]);
        CHECK(hold_menu());
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
        CHECK_EQ(app.ui_router.depth, 1u);
    }
    for (i = 0u; i < (sizeof hub / sizeof hub[0]); ++i)
    {
        CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
        app.ui_router.games.selected = hub[i];
        CHECK(press(DEN_WHEEL_RAW_CENTRE));
        CHECK(app.ui_router.active >= DEN_UI_SCREEN_GAME2048);
        CHECK(hold_menu());
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
        CHECK_EQ(app.ui_router.depth, 1u);
    }
    return 0;
}

/* All five games persist through the preference log and resume on the next boot,
 * with the Games list's Best/Continue values pointing at the restored text. */
static int case_games_persist_across_reboot(void)
{
    static den_prefs store;
    static den_prefs store_again;
    struct den_state_media handle = tsm_handle();
    uint8_t tiles[16];
    uint8_t entries[DEN_UI_SUDOKU_CELLS];
    uint8_t puzzle;
    uint8_t blank = 0u;
    uint32_t expected_rng;
    uint32_t i;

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

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAME2048), DEN_OK);
    app.ui_router.recent[0][2][0] = 4;
    app.ui_router.recent[0][2][1] = 1;
    app.ui_router.game2048.score = 1234u;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK(detent(1));
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.rounds[0][0][0], 2u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);

    /* A 2048 board and a partially-filled Sudoku, as moves leave them. */
    for (i = 0u; i < 16u; i++)
        tiles[i] = 0u;
    tiles[0] = 1u;
    tiles[1] = 1u;
    tiles[4] = 2u;
    CHECK_EQ(den_ui_game2048_restore(&app.ui_router.game2048, tiles, 77u,
                                     345u, DEN_UI_2048_RIGHT, 0u, 0u, 0u,
                                     0x12345678u),
             1u);
    puzzle = app.ui_router.sudoku.puzzle;
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        entries[i] = app.ui_router.sudoku.entries[i];
        if ((app.ui_router.sudoku.givens[i] == 0u) && (blank == 0u))
            blank = (uint8_t)i;
    }
    CHECK(blank != 0u);
    entries[blank] = 4u;
    CHECK_EQ(den_ui_sudoku_restore(&app.ui_router.sudoku, puzzle, entries, 7u,
                                   0u),
             1u);
    CHECK_STR(app.ui_router.games.values[DEN_UI_GAME_2048], "Best 345");
    CHECK_STR(app.ui_router.games.values[DEN_UI_GAME_SUDOKU], "Continue");
    CHECK_EQ(app.ui_router.sudoku.in_progress, 1u);
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);

    app.ui_router.game2048.still = 1u;
    app.ui_router.sudoku.hide_conflicts = 1u;
    /* A 2048 move after the restore is appended on the next pass. */
    CHECK_EQ(den_ui_game2048_move(&app.ui_router.game2048, DEN_UI_2048_LEFT),
             1u);
    CHECK_EQ(app.ui_router.rounds[0][0][0], 2u);
    CHECK_EQ(app.ui_router.rounds[0][0][2], 210u);
    CHECK_EQ(app.ui_router.rounds[0][0][3], 4u);
    CHECK_EQ(app.ui_router.replay[0][0][2][0], 4u);
    CHECK_EQ(app.ui_router.replay[0][0][2][1], 1u);
    CHECK_EQ(app.ui_router.game2048.score, 81u);
    CHECK_EQ(app.ui_router.game2048.best, 345u);
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);
    expected_rng = app.ui_router.game2048.rng.state;
    app.ui_router.chess.pos.mode = 0u;
    app.ui_router.chess.hints = 0u;
    den_ui_chess_choose(&app.ui_router.chess);
    den_ui_chess_step(&app.ui_router.chess, 0, -1);
    den_ui_chess_step(&app.ui_router.chess, 0, -1);
    den_ui_chess_choose(&app.ui_router.chess);
    for (i = 0; i < 2; i++)
    {
        den_ui_music_game *q = &app.ui_router.quiz[i];
        q->save.count = 2u;
        q->save.hash[0] = 0x1122334455667788ull + i;
        q->save.hash[1] = 8u;
        den_ui_music_reset(q, (int)i, 0);
        den_ui_music_choose(q);
    }
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);

    /* A second handle is the next boot. */
    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store_again), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.ui_router.rounds[0][0][0], 2u);
    CHECK_EQ(app.ui_router.rounds[0][0][2], 210u);
    CHECK_EQ(app.ui_router.rounds[0][0][3], 4u);
    CHECK_EQ(app.ui_router.game2048.score, 81u);
    CHECK_EQ(app.ui_router.game2048.best, 345u);
    CHECK_EQ(app.ui_router.game2048.still, 1u);
    CHECK_EQ(app.ui_router.sudoku.hide_conflicts, 1u);
    CHECK_EQ(app.ui_router.sudoku.still, 0u);
    CHECK_EQ(app.ui_router.game2048.aim, DEN_UI_2048_RIGHT);
    CHECK_EQ(app.ui_router.game2048.rng.state, expected_rng);
    CHECK_EQ(app.ui_router.chess.pos.mode, 0u);
    CHECK_EQ(app.ui_router.chess.hints, 0u);
    CHECK_EQ(app.ui_router.chess.pos.board[36], 1u);
    CHECK_EQ(app.ui_router.chess.pos.ep, 44u);
    for (i = 0; i < 2; i++)
    {
        den_ui_music_game *q = &app.ui_router.quiz[i];
        CHECK(q->save.hash[0] == 0x1122334455667788ull + i);
        CHECK_EQ(q->save.stage, DEN_QUIZ_REVEAL);
        CHECK_EQ(q->save.used, i);
        CHECK_EQ(q->save.score, 1u);
        CHECK_EQ(q->restoring, 1u);
    }
    CHECK_EQ(app.ui_router.sudoku.puzzle, puzzle);
    CHECK_EQ(app.ui_router.sudoku.entries[blank], 4u);
    CHECK_EQ(app.ui_router.sudoku.cursor, 7u);
    CHECK_EQ(app.ui_router.sudoku.editing, 0u);
    CHECK_EQ(app.ui_router.sudoku.in_progress, 1u);
    CHECK_STR(app.ui_router.sudoku.value_text, "Continue");
    CHECK_STR(app.ui_router.games.values[DEN_UI_GAME_2048], "Best 345");
    CHECK_STR(app.ui_router.games.values[DEN_UI_GAME_SUDOKU], "Continue");
    return 0;
}

/* The three click-wheel games open from Root -> Games, play a move, and
 * persist their snapshots across a reboot through §9.5's log. */
static int case_wheel_games_persist_across_reboot(void)
{
    static den_prefs store;
    static den_prefs store_again;
    struct den_state_media handle = tsm_handle();
    uint32_t sol_score_before, mines_moves_before, ot_last_before;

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

    /* Open Solitaire from the Games list and draw a card. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_SOLITAIRE;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SOLITAIRE);
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* draw from the stock */
    CHECK_EQ(app.ui_router.solitaire.waste_count, 1u);
    sol_score_before = app.ui_router.solitaire.score;

    /* Back to Root, then Games, open Minesweeper, reveal the first cell. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_MINESWEEPER;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_MINESWEEPER);
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* first click: mines placed */
    CHECK_EQ(app.ui_router.minesweeper.started, 1u);
    mines_moves_before = app.ui_router.minesweeper.moves;

    /* Back to Root, then Games, open Othello, place the first disc. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_OTHELLO;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_OTHELLO);
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* place at the cursor */
    CHECK_EQ(app.ui_router.othello.last, 19u);
    ot_last_before = app.ui_router.othello.last;

    /* Let the persist pass run, then reboot on a second handle. */
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);

    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store_again), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);

    /* All three games restored their snapshots. */
    CHECK_EQ(app.ui_router.solitaire.waste_count, 1u);
    CHECK_EQ(app.ui_router.solitaire.score, sol_score_before);
    CHECK_EQ(app.ui_router.minesweeper.started, 1u);
    CHECK_EQ(app.ui_router.minesweeper.moves, mines_moves_before);
    CHECK_EQ(app.ui_router.othello.last, ot_last_before);
    CHECK_EQ(app.ui_router.othello.turn, 2u);
    return 0;
}

/* The four post-Othello games open from Root -> Games, play a move, advance
 * their real-time ticks, and persist their snapshots across a reboot. */
static int case_extra_games_persist_across_reboot(void)
{
    static den_prefs store;
    static den_prefs store_again;
    struct den_state_media handle = tsm_handle();
    uint32_t snake_score_before, c4_moves_before, tet_score_before;
    uint16_t mem_moves_before;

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

    /* Open Snake from the Games list, turn, and let the tick advance. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_SNAKE;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SNAKE);
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* pause toggles */
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* resume */
    den_fake_time_advance(200000u);     /* 200 ms: one movement step */
    CHECK(pass_ok());
    snake_score_before = app.ui_router.snake.score;

    /* Back to Root, then Games, open Connect Four, drop a disc. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_CONNECT4;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CONNECT4);
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* drop at the cursor */
    c4_moves_before = app.ui_router.connect4.moves;
    CHECK(c4_moves_before >= 1u);

    /* Back to Root, then Games, open Tetris, shift and tick. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_TETRIS;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_TETRIS);
    den_fake_time_advance(500000u);     /* 500 ms: gravity step */
    CHECK(pass_ok());
    tet_score_before = app.ui_router.tetris.score;

    /* Back to Root, then Games, open Cover Memory, flip a card. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_GAME_MEMORY;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_MEMORY);
    CHECK(press(DEN_WHEEL_RAW_CENTRE)); /* flip the cursor card */
    mem_moves_before = app.ui_router.memory.moves;

    /* Let the persist pass run, then reboot on a second handle. */
    CHECK(pass_ok());
    CHECK_EQ(app.prefs_faults, 0u);

    CHECK_EQ(den_prefs_open_media(&store_again, &handle), DEN_OK);
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store_again), DEN_OK);
    CHECK_EQ(boot(), DEN_OK);

    /* All four games restored their snapshots. */
    CHECK_EQ(app.ui_router.snake.score, snake_score_before);
    CHECK_EQ(app.ui_router.connect4.moves, c4_moves_before);
    CHECK_EQ(app.ui_router.tetris.score, tet_score_before);
    CHECK_EQ(app.ui_router.memory.moves, mem_moves_before);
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
    /* Rows 0..4. Row 5 is Sleep timer (inline, §4.1, covered by the sleep
     * cases); Recently added no longer has a root row (§4.1, amended
     * 2026-12-11) and Games is walked in the full-screen pass. */
    static const den_ui_screen screens[5] = {
        DEN_UI_SCREEN_ALBUMS,
        DEN_UI_SCREEN_ARTISTS,
        DEN_UI_SCREEN_PLAYLISTS,
        DEN_UI_SCREEN_PODCASTS,
        DEN_UI_SCREEN_AUDIOBOOKS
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
    for (i = 0u; i < 5u; i++) {
        CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
        CHECK(press(DEN_WHEEL_RAW_CENTRE));
        CHECK_EQ(app.ui_router.active, screens[i]);
        CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
        CHECK(press(DEN_WHEEL_RAW_MENU));
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
        if (i + 1u < 5u) {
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

/* --- Centre on a collection screen starts that collection ----------------- */

struct app_fixture_source
{
    const uint8_t *bytes;
    uint64_t size;
};

static struct app_fixture_source fixture_source;

static int app_fixture_read(void *context, uint64_t offset, void *buffer,
                            size_t length)
{
    struct app_fixture_source *s = (struct app_fixture_source *)context;

    if ((offset > s->size) || ((uint64_t)length > s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    return 0;
}

static den_model_track fixture_track(uint32_t position)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;

    (void)den_model_library_order_track(&app.library->library,
                                        DEN_MODEL_LIBRARY_ORDER_PATH, position,
                                        &track);
    return track;
}

static int add_fixture_spoken(den_model_track track, uint64_t hash,
                              const char *path, const char *album)
{
    den_library_spoken_source row;

    row.track = track;
    row.content_hash = hash;
    row.path = path;
    row.album = album;
    return (den_library_bridge_add_spoken(app.library, &row) == DEN_OK) ? 0
                                                                       : 1;
}

/* §4.3's three other drill-downs: Centre on the selected row pushes Now
 * Playing *and* tells the audio path which row it was. The file itself is
 * absent on the host, so the queue is the evidence. */
static int case_centre_on_a_collection_queues_its_run(void)
{
    struct index_fixture fixture;
    static den_library_bridge library;
    /* static, always: the bridge is ~33 MiB and no stack frame holds it. */
    static den_playback_bridge playback;
    den_model_track playing = DEN_MODEL_TRACK_NONE;
    char data[512];
    char path[128];
    uint32_t at = 0u;
    uint32_t i;

    CHECK_EQ(boot_the_app(), 0);
    memset(&library, 0, sizeof library);
    memset(&playback, 0, sizeof playback);
    den_library_bridge_init(&library, &app);
    if (index_fixture_build(&fixture, 60u, 0u, 0u) != 0)
        return 1;
    fixture_source.bytes = fixture.bytes;
    fixture_source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&library, app_fixture_read,
                                           &fixture_source, fixture_source.size),
             DEN_OK);
    /* The program is pointed at the open library before any of the case's rows
     * are built from it (fixture_track reads through app.library). */
    app.library = &library;

    for (i = 0u; i < 3u; ++i) {
        index_fixture_path(i, path, sizeof path);
        at += (uint32_t)snprintf(&data[at], sizeof data - at, "%s\n", path);
    }
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&library, "Run", data, at),
             DEN_OK);
    if (add_fixture_spoken(fixture_track(3u), 0xDEADBEEF00000001ull,
                           "Podcasts/Show/ep.mp3", "Show") != 0)
        return 1;
    if (add_fixture_spoken(fixture_track(4u), 0xDEADBEEF00000002ull,
                           "Audiobooks/Book/ch.mp3", "Book") != 0)
        return 1;

    den_playback_bridge_init(&playback, &app);
    den_playback_bridge_bind_library(&playback, &library);
    app.playback = &playback;

    /* A playlist: row 1 plays, and the playlist's rows are the queue. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_PLAYLIST_DETAIL), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.playlist_detail.track_count, 3u);
    app.playlist_detail.selected = 1u;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, fixture_track(1u));
    CHECK_EQ(playback.playing_number, 2u);
    CHECK_EQ(playback.current_spoken, 0u);

    /* A podcast: row 0 plays, and the run is spoken. The Root is one hold
     * away; §4.2's stack is four deep, so each collection starts from it. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_PODCAST_DETAIL), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.podcast_detail.episode_count, 1u);
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, fixture_track(3u));
    CHECK_EQ(playback.current_spoken, 1u);

    /* An audiobook: same door, its own list. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_AUDIOBOOK_DETAIL), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.audiobook_detail.chapter_count, 1u);
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, fixture_track(4u));
    CHECK_EQ(playback.current_spoken, 1u);

    app.library = NULL;
    app.playback = NULL;
    index_fixture_free(&fixture);
    return 0;
}

/* A prior short Menu press leaves a past timestamp if release does not clear it;
 * waking the dark screen with a short Menu press consumes the press edge and
 * must not treat the following held poll as an instant MENU_HOLD to Root. */
static int case_short_menu_after_wake_does_not_hold(void)
{
    uint32_t timeout_ms;

    CHECK_EQ(boot_the_app(), 0);
    timeout_ms = den_ui_router_backlight_timeout_ms(&app.ui_router);

    /* Root -> Settings -> Equalizer (depth 3). */
    CHECK(to_root_settings_row());
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.category, 1u);
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_EQUALIZER);

    /* Short Menu press & release, then return to Equalizer. */
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_EQUALIZER);

    /* Wait past the backlight timeout so the next Menu press wakes the glass. */
    den_fake_time_advance((timeout_ms * 1000u) + 1u);
    CHECK(pass_ok());
    CHECK_EQ(app.light_off, 1u);

    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 1);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.light_off, 0u);

    /* One more short poll while still holding Menu (< 750 ms): must stay on
     * Equalizer and must NOT jump to Root via a stale menu_down_at. */
    den_fake_time_advance(10000u);
    CHECK(pass_ok());
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_EQUALIZER);
    CHECK_EQ(app.menu_hold_fired, 0u);

    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 0);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_EQUALIZER);

    /* A subsequent normal short Menu press pops one level to Settings. */
    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    return 0;
}

/* Menu first pressed under Hold remains blocked after Hold comes off. The
 * flip and every later pass until the real release report down=0, so the app
 * must not adopt that blocked level as a fresh 750 ms hold-to-Root. A real
 * release followed by a fresh press still works normally. */
static int case_menu_pressed_under_hold_does_not_fire_after_release(void)
{
    CHECK_EQ(boot_the_app(), 0);
    CHECK(to_root_settings_row());
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);

    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 1);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.hold_active, 1u);

    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 1);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());

    /* Hold off while Menu is still physically down, then wait past the hold
     * threshold. The blocked Menu level must not arm menu_down_at here. */
    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 0);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_APP_MENU_HOLD_US + 50000u);
    CHECK(pass_ok());
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(app.menu_down, 0u);
    CHECK_EQ(app.menu_hold_fired, 0u);

    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 0);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(app.menu_hold_fired, 0u);

    CHECK(press(DEN_WHEEL_RAW_MENU));
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    return 0;
}

/* The live clock: with Now Playing in front and no input at all, a
 * changed second/progress/track redraws once (and resyncs the drawn
 * snapshot); an unchanged pass redraws nothing. */
static int case_poll_redraws_the_live_clock(void)
{
    static den_playback_bridge playback;
    uint32_t marks;

    CHECK_EQ(boot_the_app(), 0);
    memset(&playback, 0, sizeof playback);
    den_playback_bridge_init(&playback, &app);
    app.playback = &playback;
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);

    /* The playing picture moves: elapsed 3 s, progress, play state, and
     * a new track hash, none of it through input. */
    playback.current_hash = 0xABCDEFull;
    CHECK_EQ(den_model_playback_seek(&playback.playback, 3000u), 1);
    app.ui_router.now_playing.progress_255 = 200u;
    app.ui_router.now_playing.playing = 1u;
    marks = app.bringup.fb.stat.dirty_marks;
    CHECK(pass_ok());
    /* The poll's draw may land while the LCD is flushing (the
     * framebuffer refuses those fills); polling to idle lets the
     * draw_pending retry draw cleanly on a later pass, which is the
     * marks increase. */
    (void)flush_to_idle();
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK(app.bringup.fb.stat.dirty_marks > marks);
    CHECK_EQ(app.last_drawn_elapsed_s, 3u);
    CHECK_EQ(app.last_drawn_progress_255, 200u);
    CHECK_EQ(app.last_drawn_track_hash, 0xABCDEFull);

    /* Nothing moved: no redraw on the next passes. */
    marks = app.bringup.fb.stat.dirty_marks;
    CHECK(pass_ok());
    CHECK(pass_ok());
    CHECK_EQ(app.bringup.fb.stat.dirty_marks, marks);

    app.playback = NULL;
    return 0;
}

/* --- Wave 4: panel deep sleep, clock band, standby, governor -------------- */

struct lcd_clock_rec
{
    uint8_t calls;
    uint8_t last_on;
    uint8_t seen_off;
    uint8_t seen_on;
};

static void test_lcd_clock_cb(void *context, uint8_t on)
{
    struct lcd_clock_rec *rec = (struct lcd_clock_rec *)context;

    rec->calls++;
    rec->last_on = on;
    if (on != 0u)
    {
        rec->seen_on = 1u;
    }
    else
    {
        rec->seen_off = 1u;
    }
}

/* Light-off puts the panel to sleep behind the backlight at the user's own
 * timeout; the one-second Now Playing tick is then suppressed whole (no
 * framebuffer marks, ui_dirty clean), and the wake press repaints the
 * changed picture and relights without moving the selection. */
static int case_panel_sleep_suppresses_clock_and_wakes(void)
{
    static den_playback_bridge playback;
    struct lcd_clock_rec rec;
    uint32_t flushes;
    uint32_t marks;
    uint32_t clock_count;
    uint32_t timeout_ms;

    memset(&rec, 0, sizeof rec);
    CHECK_EQ(boot_the_app(), 0);
    memset(&playback, 0, sizeof playback);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);
    den_app_set_lcd_clock(&app, test_lcd_clock_cb, &rec);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);

    playback.current_hash = 0x1234u;
    CHECK_EQ(den_model_playback_seek(&playback.playback, 3000u), 1);
    app.ui_router.now_playing.progress_255 = 90u;
    app.ui_router.now_playing.playing = 1u;
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK_EQ(app.panel_asleep, 0u);
    CHECK_EQ(rec.calls, 0u);

    marks = app.bringup.fb.stat.dirty_marks;
    clock_count = app.draw_clock_only_count;
    timeout_ms = den_ui_router_backlight_timeout_ms(&app.ui_router);
    CHECK(timeout_ms != 0u);
    den_fake_time_advance((timeout_ms * 1000u) + 1u);
    CHECK(pass_ok());

    /* The transition: backlight off at the chosen timeout, panel asleep,
     * LCD clock gated — in that one pass and no earlier one. */
    CHECK_EQ(app.light_off, 1u);
    CHECK_EQ(app.panel_asleep, 1u);
    CHECK_EQ(rec.calls, 1u);
    CHECK_EQ(rec.last_on, 0u);
    CHECK(rec.seen_off != 0u);
    CHECK_EQ(fp_get()->light_on, 0u);
    CHECK_EQ(fp_get()->display_on, 0u);

    /* The clock ticks while dark: suppressed completely. */
    CHECK_EQ(den_model_playback_seek(&playback.playback, 8000u), 1);
    CHECK(pass_ok());
    CHECK(pass_ok());
    CHECK_EQ(app.bringup.fb.stat.dirty_marks, marks);
    CHECK_EQ(app.ui_dirty, 0u);
    CHECK_EQ(app.draw_clock_only_count, clock_count);
    CHECK_EQ(app.redraw_needed_on_wake, 1u);

    /* The wake press: clock restored, panel woken and repainted, light on,
     * selection untouched (the press is consumed by the wake). */
    flushes = app.bringup.fb.stat.flushes;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    (void)flush_to_idle();
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(app.panel_asleep, 0u);
    CHECK(rec.seen_on != 0u);
    CHECK_EQ(rec.last_on, 1u);
    CHECK(rec.calls >= 2u);
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(fp_get()->display_on, 1u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(app.redraw_needed_on_wake, 0u);
    CHECK_EQ(app.bringup.fb.stat.flushes, flushes + 1u);
    CHECK_EQ(app.last_drawn_elapsed_s, 8u);

    /* A refused wake leaves the light off until a successful retry. */
    den_fake_time_advance((timeout_ms * 1000u) + 1u);
    CHECK(pass_ok());
    CHECK_EQ(app.panel_asleep, 1u);
    app.bringup.lcd.initialised = 0u;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(fp_get()->light_on, 0u);
    CHECK_EQ(app.light_off, 1u);
    CHECK(app.display_faults != 0u);
    app.bringup.lcd.initialised = 1u;
    CHECK(press(DEN_WHEEL_RAW_CENTRE));
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(app.panel_asleep, 0u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);

    den_app_set_lcd_clock(&app, NULL, NULL);
    app.playback = NULL;
    return 0;
}

/* A lit FULL view whose only change is the elapsed second redraws the
 * clock band, not the screen: draw_clock_only_count is the count. */
static int case_clock_only_redraw_while_lit(void)
{
    static den_playback_bridge playback;
    uint32_t baseline;

    CHECK_EQ(boot_the_app(), 0);
    memset(&playback, 0, sizeof playback);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);

    playback.current_hash = 0x4321u;
    CHECK_EQ(den_model_playback_seek(&playback.playback, 3000u), 1);
    app.ui_router.now_playing.progress_255 = 140u;
    app.ui_router.now_playing.playing = 1u;
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK(pass_ok());
    (void)flush_to_idle();
    baseline = app.draw_clock_only_count;

    /* Only the second moves: no track, play state, cover or view change. */
    CHECK_EQ(den_model_playback_seek(&playback.playback, 4000u), 1);
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK(pass_ok());
    (void)flush_to_idle();

    CHECK_EQ(app.draw_clock_only_count, baseline + 1u);
    CHECK_EQ(app.last_drawn_elapsed_s, 4u);
    CHECK_EQ(app.light_off, 0u);

    app.playback = NULL;
    return 0;
}

static int case_np_policy_changes_force_full_draw(void)
{
    static den_playback_bridge playback;
    CHECK_EQ(boot_the_app(), 0);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    playback.current_hash = 0x1234u;
    CHECK_EQ(den_model_playback_seek(&playback.playback, 3000u), 1);
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK(pass_ok());
    (void)flush_to_idle();

    den_ui_now_playing *np = &app.ui_router.now_playing;
    uint32_t clock_count = app.draw_clock_only_count;
    for (uint32_t i = 0u; i < 5u; ++i)
    {
        uint32_t revision = np->revision;
        if (i == 0u)
            den_ui_router_set_blind_mode(&app.ui_router, 1u);
        else if (i == 1u)
            den_ui_now_playing_press_center(np);
        else if (i == 2u)
            np->premiere_mode = 1u;
        else if (i == 3u)
            den_ui_now_playing_set_liner_note(np, "Album notes");
        else
            den_ui_now_playing_set_liner_note(np, NULL);
        /* The liner note also forces a full redraw when the clock is still. */
        uint32_t seconds = i < 3u ? 4u + i : 6u;
        CHECK_EQ(den_model_playback_seek(&playback.playback, seconds * 1000u), 1);
        CHECK(pass_ok());
        (void)flush_to_idle();
        CHECK_EQ(app.draw_clock_only_count, clock_count);
        CHECK_EQ(np->revision, revision + 1u);
        CHECK_EQ(app.snap_now_playing.revision, np->revision);
        CHECK_EQ(app.last_drawn_elapsed_s, seconds);
    }
    app.playback = NULL;
    return 0;
}

/* §6.6's 90 s: paused and unplugged, standby comes due at the threshold
 * and not before. */
static int case_auto_standby_after_90s_paused(void)
{
    CHECK_EQ(boot_the_app(), 0);
    CHECK_EQ(app.auto_standby_due, 0u);
    CHECK_EQ(app.charging_active, 0u);

    den_fake_time_advance(89u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(2u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 1u);
    return 0;
}

/* Under Hold the same grace is 30 s, counted from engaging the switch. */
static int case_auto_standby_30s_under_hold(void)
{
    CHECK_EQ(boot_the_app(), 0);

    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 1);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.hold_active, 1u);

    den_fake_time_advance(29u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(2u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 1u);

    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 0);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    return 0;
}

/* The 90 s grace across the wrap: the boot stamps its idle reference
 * 65,536 µs before the 2^32 µs counter wraps, so the first advance crosses
 * it after 1 s. Dividing each timestamp to milliseconds before subtracting
 * read that span as ~49 days and fired standby at once; subtracted in
 * microseconds it is 1 s, and the full 90 s still has to elapse. */
static int case_auto_standby_90s_across_time_wrap(void)
{
    CHECK_EQ(boot_the_app_at(0xFFFF0000u), 0);
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(88u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(2000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 1u);
    return 0;
}

/* The 30 s Hold grace across the wrap, counted from engaging the switch
 * just before it: the same divided-timestamp fault fired it 1 s in. */
static int case_auto_standby_30s_under_hold_across_time_wrap(void)
{
    CHECK_EQ(boot_the_app_at(0xFFFF0000u), 0);

    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 1);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK(pass_ok());
    CHECK_EQ(app.hold_active, 1u);

    den_fake_time_advance(1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(28u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(2000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 1u);

    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 0);
    den_fake_time_advance(1000u);
    CHECK(pass_ok());
    return 0;
}

/* Playing never fires standby, pausing restarts the full grace (hours of
 * playback do not carry over), and charging blocks it outright. */
static int case_auto_standby_pause_reset_and_charging_guard(void)
{
    static den_playback_bridge playback;

    CHECK_EQ(boot_the_app(), 0);
    memset(&playback, 0, sizeof playback);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);

    playback.started = 1u;
    playback.refused = 0u;
    playback.running = 1u;
    playback.ui_playing = 1u;
    app.ui_router.now_playing.playing = 1u;
    CHECK(pass_ok());

    den_fake_time_advance(120u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(den_playback_bridge_is_playing(&playback), 1u);
    CHECK_EQ(app.auto_standby_due, 0u);

    /* The pause edge, through the UI bit as on the device. */
    app.ui_router.now_playing.playing = 0u;
    CHECK(pass_ok());
    CHECK_EQ(den_playback_bridge_is_playing(&playback), 0u);
    CHECK_EQ(app.auto_standby_due, 0u);

    den_fake_time_advance(89u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    app.charging_active = 1u;
    den_fake_time_advance(5u * 1000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);

    app.charging_active = 0u;
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 1u);

    app.playback = NULL;
    return 0;
}

/* The governor's pure answers: BOOST on USB/boost/active UI, NORMAL lit
 * idle, CRUISE dark with the disk asleep; the idle budgets 0/8/45/100 ms;
 * and the disk-sleep moments (dark immediate, lit 2 s, paused 4 s). */
static int case_power_governor_helpers(void)
{
    static den_playback_bridge playback;
    static den_library_bridge library;
    /* Two epochs on purpose, as in main.c: the governor's recent-input
     * window is den_time microseconds, the disk-sleep pair is accumulated
     * milliseconds. Mixing them is the fault these values guard against. */
    const uint32_t now_ms = 100000u;
    const uint32_t now_us = 100000000u;

    CHECK_EQ(boot_the_app(), 0);
    (void)flush_to_idle();
    memset(&playback, 0, sizeof playback);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);
    memset(&library, 0, sizeof library);
    library.open = 1u;

    app.bringup.fb.flushing = 0u;
    app.ui_dirty = 0u;
    app.draw_pending = 0u;

    CHECK_EQ(den_app_desired_cpu_perf(&app, 1u, 1u, 0u, now_us),
             DEN_BOARD_PERF_BOOST);
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 1u, now_us),
             DEN_BOARD_PERF_BOOST);

    app.last_input_us = now_us - 100000u;
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 0u, now_us),
             DEN_BOARD_PERF_BOOST);

    /* The 500 ms window across the wrap: a touch 4,096 µs before it is
     * still recent 100 ms after it, and no longer recent 600 ms after. */
    app.last_input_us = 0xFFFFF000u;
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 0u, 100000u),
             DEN_BOARD_PERF_BOOST);
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 0u, 600000u),
             DEN_BOARD_PERF_NORMAL);

    app.last_input_us = now_us - 5000000u;
    app.bringup.fb.flushing = 1u;
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 0u, now_us),
             DEN_BOARD_PERF_BOOST);
    app.bringup.fb.flushing = 0u;

    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 0u, now_us),
             DEN_BOARD_PERF_NORMAL);

    app.library = &library;
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 0u, 0u, now_us),
             DEN_BOARD_PERF_BOOST);
    app.library = NULL;

    app.light_off = 1u;
    CHECK_EQ(den_app_desired_cpu_perf(&app, 0u, 1u, 0u, now_us),
             DEN_BOARD_PERF_CRUISE);

    CHECK_EQ(den_app_desired_idle_us(&app, 1u, 0u), 0u);
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 1u), 0u);
    app.bringup.fb.flushing = 1u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 0u);
    app.bringup.fb.flushing = 0u;
    app.ui_dirty = 1u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 0u);
    app.ui_dirty = 0u;

    app.light_off = 0u;
    app.draw_pending = 1u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 0u);
    app.draw_pending = 0u;
    app.input.wheel.phase_valid = 1u;
    app.input.wheel.phase_since = den_time_now() - 32000u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 8000u);
    app.light_off = 1u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 50000u);
    app.input.wheel.phase_since = den_time_now();
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 4000u);
    app.input.wheel.quarter = 1;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 4000u);
    den_fake_time_advance(32000u);
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 50000u);
    app.input.wheel.quarter = 0;
    app.input.wheel.raw ^= 4u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 4000u);
    app.input.wheel.raw ^= 4u;

    playback.started = 1u;
    playback.refused = 0u;
    playback.running = 1u;
    CHECK_EQ(den_app_desired_idle_us(&app, 0u, 0u), 45000u);

    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 1u, now_ms, now_ms), 1u);
    app.light_off = 0u;
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 1u, now_ms - 1000u,
                                       now_ms),
             0u);
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 1u, now_ms - 2000u,
                                       now_ms),
             1u);
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 0u, now_ms - 10000u,
                                       now_ms),
             0u);

    playback.running = 0u;
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 0u, now_ms - 4000u,
                                       now_ms),
             1u);
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 0u, now_ms - 3000u,
                                       now_ms),
             0u);
    CHECK_EQ(den_app_should_sleep_disk(&app, 0u, 0u, 1u, now_ms - 4000u,
                                       now_ms),
             0u);
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 1u, 1u, now_ms - 4000u,
                                       now_ms),
             0u);

    /* The accumulated-millisecond pair across its own wrap (49 days):
     * 4,000 ms from just before it to just after it sleeps the disk,
     * 3,999 ms does not. Both arguments are fw_clock_ms values in main.c. */
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 0u, 0xFFFFFFF0u,
                                       3984u),
             1u);
    CHECK_EQ(den_app_should_sleep_disk(&app, 1u, 0u, 0u, 0xFFFFFFF0u,
                                       3983u),
             0u);

    app.light_off = 0u;
    app.playback = NULL;
    return 0;
}

static int case_charge_hold_pauses_and_wakes(void)
{
    static den_playback_bridge playback;
    den_battery_status battery = {3600u, 6u, 1u, 0u, 1u};
    uint8_t brightness;

    CHECK_EQ(boot_the_app(), 0);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);
    brightness = light.level;
    playback.started = 1u;
    playback.running = 1u;
    playback.ui_playing = 1u;
    playback.prefetch_filling = 1u;
    app.ui_router.now_playing.playing = 1u;
    app.sleep_expired = 1u;
    app.auto_standby_due = 1u;

    den_app_set_charge_hold(&app, 1u);
    CHECK_EQ(den_app_update_battery(&app, &battery, 0u), DEN_OK);
    (void)flush_to_idle();
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_STR(app.ui_router.charging.status_text, "Charging before playback");
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(playback.prefetch_filling, 0u);
    CHECK_EQ(playback.started, 1u);
    CHECK_EQ(app.sleep_expired, 0u);
    CHECK_EQ(app.auto_standby_due, 0u);
    CHECK_EQ(light.level, 4u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 4u);

    den_fake_time_advance(90000000u);
    CHECK(pass_ok());
    CHECK_EQ(app.auto_standby_due, 0u);
    CHECK_EQ(app.light_off, 1u);
    CHECK(press(DEN_WHEEL_RAW_PLAY));
    CHECK_EQ(app.light_off, 0u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(light.level, 4u);

    den_app_set_charge_hold(&app, 0u);
    battery.millivolts = DEN_POWER_RESUME_MV;
    battery.percent = 48u;
    CHECK_EQ(den_app_update_battery(&app, &battery, 0u), DEN_OK);
    CHECK_STR(app.ui_router.charging.status_text, "Charging");
    CHECK_EQ(light.level, brightness);
    CHECK_EQ(playback.running, 0u);
    return 0;
}

/* Model two seconds of disconnected input, with enough passes to service
 * any DMA the animation asks for. Count the transfer as well as RAM draws. */
static int check_idle_frames(const char *label)
{
    den_fb *fb = &app.bringup.fb;
    uint32_t flushes = fb->stat.flushes;
    uint32_t bytes = fb->stat.bytes;
    uint32_t marks = fb->stat.dirty_marks;

    for (unsigned i = 0u; i < 50u; ++i)
    {
        den_fake_time_advance(40000u);
        CHECK(pass_ok());
        CHECK(pass_ok());
        CHECK(pass_ok());
    }
    printf("    %s (2 s): %u flushes, %u DMA bytes\n", label,
           (unsigned)(fb->stat.flushes - flushes), (unsigned)(fb->stat.bytes - bytes));
    CHECK_EQ(fb->stat.flushes - flushes, 0u);
    CHECK_EQ(fb->stat.bytes - bytes, 0u);
    CHECK_EQ(fb->stat.dirty_marks - marks, 0u);
    CHECK(den_app_desired_idle_us(&app, 0u, 0u) > 0u);
    return 0;
}

static int case_idle_charging_has_no_frames(void)
{
    const den_battery_status battery = {3940u, 73u, 1u, 0u, 1u};

    CHECK_EQ(boot_the_app(), 0);
    (void)flush_to_idle();
    CHECK_EQ(den_app_update_battery(&app, &battery, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    (void)flush_to_idle();
    CHECK_EQ(den_app_update_battery(&app, &battery, 0u), DEN_OK);
    return check_idle_frames("static Charging");
}

static int case_paused_turntable_has_no_frames(void)
{
    uint32_t angle;

    CHECK_EQ(boot_the_app(), 0);
    (void)flush_to_idle();
    app.ui_router.now_playing.view = DEN_UI_NP_VIEW_LYRICS;
    app.ui_router.now_playing.playing = 1u;
    CHECK_EQ(den_ui_router_set_battery(&app.ui_router, 120u, 1u, 1u), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    (void)flush_to_idle();
    den_fake_time_advance(40000u);
    CHECK(pass_ok());
    (void)flush_to_idle();
    angle = app.ui_frame.motion.rotation;
    CHECK(angle > 0u);
    app.ui_router.now_playing.playing = 0u;
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    (void)flush_to_idle();
    den_fake_time_advance(1000000u);
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK_EQ(app.ui_frame.motion.rotation, angle);
    CHECK_EQ(check_idle_frames("paused turntable on external power"), 0);
    CHECK_EQ(app.ui_frame.motion.rotation, angle);
    return 0;
}

static int case_noop_input_has_no_frames(void)
{
    CHECK_EQ(boot_the_app(), 0);
    (void)flush_to_idle();
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    den_fake_time_advance(DEN_UI_PAGE);
    CHECK(pass_ok());
    (void)flush_to_idle();

    den_fb *fb = &app.bringup.fb;
    uint32_t flushes = fb->stat.flushes;
    uint32_t marks = fb->stat.dirty_marks;
    uint32_t bytes = fb->stat.bytes;
    for (unsigned i = 0u; i < 10u; ++i)
    {
        CHECK(detent(-1));
        (void)flush_to_idle();
        CHECK(press(DEN_WHEEL_RAW_PREV));
        (void)flush_to_idle();
    }
    printf("    10 edge detents and 10 ignored Prev presses: %u flushes, %u DMA bytes\n",
           (unsigned)(fb->stat.flushes - flushes), (unsigned)(fb->stat.bytes - bytes));
    CHECK_EQ(app.ui_router.category_row, 0u);
    CHECK_EQ(fb->stat.flushes, flushes);
    CHECK_EQ(fb->stat.dirty_marks, marks);

    CHECK(detent(1));
    (void)flush_to_idle();
    CHECK_EQ(app.ui_router.category_row, 1u);
    CHECK(fb->stat.flushes > flushes);
    return 0;
}

static int case_playing_turntable_caps_frames(void)
{
    CHECK_EQ(boot_the_app(), 0);
    (void)flush_to_idle();
    app.ui_router.now_playing.view = DEN_UI_NP_VIEW_LYRICS;
    app.ui_router.now_playing.playing = 1u;
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    den_fake_time_advance(DEN_UI_PAGE);
    CHECK(pass_ok());
    (void)flush_to_idle();

    den_fb *fb = &app.bringup.fb;
    uint32_t flushes = fb->stat.flushes;
    uint32_t bytes = fb->stat.bytes;
    for (unsigned i = 0u; i < 2000u; ++i)
    {
        den_fake_time_advance(1000u);
        CHECK(pass_ok());
        (void)flush_to_idle();
    }
    uint32_t frames = fb->stat.flushes - flushes;
    printf("    playing turntable (2 s at 1 ms polling): %u flushes, %u DMA bytes\n",
           (unsigned)frames, (unsigned)(fb->stat.bytes - bytes));
    CHECK_EQ(frames, 40u);
    return 0;
}

static int case_blank_display_defers_draw(void)
{
    uint32_t flushes;
    uint32_t marks;

    CHECK_EQ(boot_the_app(), 0);
    (void)flush_to_idle();
    flushes = app.bringup.fb.stat.flushes;
    marks = app.bringup.fb.stat.dirty_marks;
    CHECK_EQ(den_backlight_off(&light), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.bringup.fb.stat.flushes, flushes);
    CHECK_EQ(app.bringup.fb.stat.dirty_marks, marks);
    CHECK_EQ(app.redraw_needed_on_wake, 1u);

    /* With the LCD output disabled, even a logically on backlight is
     * insufficient to start a draw or transfer. */
    CHECK_EQ(den_backlight_on(&light), DEN_OK);
    app.bringup.lcd.display_on = 0u;
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK(pass_ok());
    CHECK_EQ(app.bringup.fb.stat.flushes, flushes);
    CHECK_EQ(app.bringup.fb.stat.dirty_marks, marks);

    app.bringup.lcd.display_on = 1u;
    CHECK(pass_ok());
    (void)flush_to_idle();
    CHECK_EQ(app.bringup.fb.stat.flushes, flushes + 1u);
    CHECK_EQ(app.redraw_needed_on_wake, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"the gaps are named", case_gaps},
    {"the order, and the light last", case_boot},
    {"a warm handoff writes nothing", case_warm_boot_attaches_without_a_flash},
    {"the steps this image registers", case_registered_steps},
    {"a panel that will not come up degrades", case_degrade_without_panel},
    {"boot applies brightness without prefs",
     case_boot_applies_brightness_without_prefs},
    {"one band per pass", case_loop_one_band_per_pass},
    {"an idle pass touches nothing", case_loop_idle_touches_nothing},
    {"update confirmation expires or yields to input", case_update_confirmation},
    {"the boot lands in the Root screen", case_boot_lands_in_root},
    {"a turn and Centre open Settings", case_wheel_and_centre_open_settings},
    {"the accent row cycles to Blue", case_accent_row_cycles_to_blue},
    {"the backlight times out and wakes", case_backlight_timeout_and_wake},
    {"the sleep timer fires once", case_sleep_timer_fires},
    {"the sleep timer handles 40 and 120 minutes",
     case_sleep_timer_long_options_fire},
    {"the sleep timer cancels", case_sleep_timer_cancels},
    {"the sleep timer is disarmed while syncing",
     case_sleep_timer_disarmed_while_sync},
    {"game keys move once without playback actions", case_direct_game_keys},
    {"Menu hold inside a game returns to Root",
     case_menu_hold_inside_games_returns_to_root},
    {"both games persist and resume across a boot",
     case_games_persist_across_reboot},
    {"the three wheel games persist across a boot",
     case_wheel_games_persist_across_reboot},
    {"the four extra games persist across a boot",
     case_extra_games_persist_across_reboot},
    {"the accent persists across a boot", case_accent_persists},
    {"the backlight timeout persists", case_backlight_persists},
    {"Menu held returns to the Root", case_menu_hold_returns_to_root},
    {"the display flushes the new pixels", case_display_flushes_the_updated_pixels},
    {"all root library screens open and draw", case_all_root_screens_open_and_draw},
    {"Centre on a collection queues its run",
     case_centre_on_a_collection_queues_its_run},
    {"short Menu after wake does not trigger hold",
     case_short_menu_after_wake_does_not_hold},
    {"Menu pressed under Hold does not fire after Hold release",
     case_menu_pressed_under_hold_does_not_fire_after_release},
    {"a poll redraws the live Now Playing clock",
     case_poll_redraws_the_live_clock},
    {"panel deep sleep suppresses and wakes",
     case_panel_sleep_suppresses_clock_and_wakes},
    {"the clock band redraws alone while lit", case_clock_only_redraw_while_lit},
    {"blind, premiere and liner note changes take a full redraw", case_np_policy_changes_force_full_draw},
    {"standby after 90 s paused", case_auto_standby_after_90s_paused},
    {"standby after 30 s under Hold", case_auto_standby_30s_under_hold},
    {"standby 90 s across the time wrap",
     case_auto_standby_90s_across_time_wrap},
    {"standby 30 s under Hold across the time wrap",
     case_auto_standby_30s_under_hold_across_time_wrap},
    {"standby resets on pause, never while charging",
     case_auto_standby_pause_reset_and_charging_guard},
    {"the power governor's pure answers", case_power_governor_helpers},
    {"charge hold pauses and dims, with wake-only input", case_charge_hold_pauses_and_wakes},
    {"edge detents and ignored buttons schedule no frames", case_noop_input_has_no_frames},
    {"steady turntable presents every third rotation step", case_playing_turntable_caps_frames},
    {"static Charging schedules no frames", case_idle_charging_has_no_frames},
    {"paused turntable schedules no frames", case_paused_turntable_has_no_frames},
    {"blank display defers rendering and DMA", case_blank_display_defers_draw},
};

int main(void)
{
    return den_test_run("firmware", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
