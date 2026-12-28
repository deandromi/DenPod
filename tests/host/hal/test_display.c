/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_display.c — the suites for the panel, the framebuffer and the wake.
 *
 * Every check runs the device's own source against the model in ../fake/, so a
 * green line here is a statement about the firmware and not about a copy of it
 * (§12.17). The numbers printed by the measurement case are exact counts of
 * work — bytes, descriptors, cache lines, window setups — because the fill time
 * itself needs a device (§14.5: tested is not run).
 */
#include <string.h>

#include "den_backlight.h"
#include "den_board_6g.h"
#include "den_bringup.h"
#include "den_clock.h"
#include "den_hw.h"
#include "den_fake_clock.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_pmu.h"
#include "den_test.h"
#include "den_time.h"

static den_bringup b;
static den_pmu g_pmu;
static den_backlight g_light;

/* A level the tests can tell apart from its neighbours — and, because LEDOUT is
 * six bits, inside 0x00..0x3F. Not a product setting: §5.5 owns how bright the
 * screen is, and this number exists only here. */
#define TEST_LEVEL 0x20u

static void fresh(uint16_t type, uint16_t cmd_width, uint8_t sleep_powers_off)
{
    fp_configure(type, cmd_width, (uint16_t)FP_W, (uint16_t)FP_H,
                 sleep_powers_off);
    fp_i2c_reset();
    memset(&b, 0, sizeof b);
    memset(&g_pmu, 0, sizeof g_pmu);
    memset(&g_light, 0, sizeof g_light);
    /* Where the DMA model will find DRAM. */
    fp_register_region(b.pixels, (uint32_t)sizeof b.pixels);
    fp_register_region(b.lli, (uint32_t)sizeof b.lli);
}

/* Boot with the light wired, which is what the firmware does: the PMU is up
 * before the panel (§10.8), and the light is the last thing in the boot. */
static den_err boot_with_light(void)
{
    if (den_pmu_init(&g_pmu) != DEN_OK) {
        return DEN_ERR_STATE;
    }
    if (den_backlight_init(&g_light, &g_pmu, (uint8_t)TEST_LEVEL) != DEN_OK) {
        return DEN_ERR_STATE;
    }
    return den_bringup_boot(&b, den_board_6g_panel(), &g_light);
}

/* --- patterns -------------------------------------------------------------- */

static int case_patterns(void)
{
    den_fb fb;
    den_lcd lcd;
    den_bar bar;
    static den_rgb565 pixels[DEN_FB_PIXELS];

    memset(&lcd, 0, sizeof lcd);
    den_fb_bind(&fb, pixels, &lcd);

    den_fb_fill_all(&fb, (den_rgb565)DEN_RGB565_RED);
    CHECK_EQ(DEN_FB_BYTES, 153600u);
    CHECK_EQ(DEN_FB_ROW_BYTES, 640u);
    CHECK_EQ(pixels[0], DEN_RGB565_RED);
    CHECK_EQ(pixels[DEN_FB_PIXELS - 1u], DEN_RGB565_RED);
    CHECK_EQ(den_fb_dirty_rows(&fb), DEN_FB_H);

    den_pattern_checker(&fb, (den_rgb565)DEN_RGB565_BLACK,
                        (den_rgb565)DEN_RGB565_WHITE, 16u);
    CHECK_EQ(pixels[0], DEN_RGB565_BLACK);
    CHECK_EQ(pixels[16], DEN_RGB565_WHITE);
    CHECK_EQ(pixels[16u * DEN_FB_W], DEN_RGB565_WHITE);
    CHECK_EQ(pixels[(16u * DEN_FB_W) + 16u], DEN_RGB565_BLACK);

    den_fb_fill_all(&fb, (den_rgb565)DEN_RGB565_BLACK);
    den_bar_init(&bar, 0u, 8u);
    den_pattern_bar(&fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 1u);
    CHECK_EQ(pixels[0], DEN_RGB565_BLACK);
    CHECK_EQ(pixels[1], DEN_RGB565_WHITE);
    CHECK_EQ(pixels[8], DEN_RGB565_WHITE);

    den_pattern_bar(&fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 2u);
    CHECK_EQ(pixels[1], DEN_RGB565_BLACK);
    CHECK_EQ(pixels[9], DEN_RGB565_WHITE);

    /* A full-height bar dirties every row: the tearing pattern is the worst
     * case for redrawing, and that is why it is the one that shows tearing. */
    CHECK_EQ(den_fb_dirty_rows(&fb), DEN_FB_H);

    den_bar_init(&bar, 312u, 8u);
    den_pattern_bar(&fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 0u);
    return 0;
}

/* --- the first picture ----------------------------------------------------- */

static int case_first_frame(void)
{
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    st = fp_get();
    CHECK_EQ(st->faults_lit_without_frame, 0u);
    CHECK_EQ(st->display_on, 1u);
    CHECK_EQ(st->rows_covered, 240u);
    CHECK_EQ(st->pixels_written, DEN_FB_PIXELS);
    CHECK_EQ(st->dma_transfers, 1u);
    CHECK_EQ(st->dma_llis, 19u);
    CHECK_EQ(st->windows, 1u);
    CHECK_EQ(b.lcd.has_frame, 1u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_GPIO), 1);

    CHECK_EQ(b.lcd.stat.bytes, DEN_FB_BYTES);
    CHECK_EQ(b.lcd.stat.llis, 19u);
    CHECK_EQ(b.lcd.stat.pixels, DEN_FB_PIXELS);
    CHECK_EQ(den_selftest_passed(&b.report), 8u);
    CHECK_EQ(den_selftest_failed(&b.report), 0u);

    /* The descriptor arithmetic, read back off the chain the driver built. */
    {
        uint32_t i;
        uint32_t sum = 0u;

        for (i = 0u; i < b.lcd.chunk; i++)
        {
            uint32_t count = b.lcd.lli[i].control & 0xFFFu;

            sum += count;
            CHECK(count != 0u);
            CHECK(count <= 4095u);
            if (i + 1u < b.lcd.chunk)
            {
                CHECK_EQ(b.lcd.lli[i].link,
                         (uint32_t)(size_t)&b.lcd.lli[i + 1u]);
                /* Only the chain's last descriptor asks for a terminal
                 * count: an intermediate one would ask per chunk for a
                 * transfer that is not finished. */
                CHECK_EQ(b.lcd.lli[i].control & (1u << 31), 0u);
            }
            else
            {
                CHECK_EQ(b.lcd.lli[i].link, 0u);
                /* And the last one must, or the PL080 raises no terminal
                 * count, DMACRawIntTCSTS never latches, and the frame never
                 * completes on hardware (PL080 DMACCxControl.I). */
                CHECK_EQ(b.lcd.lli[i].control & (1u << 31), (1u << 31));
            }
        }
        CHECK_EQ(sum, DEN_FB_PIXELS);
    }
    return 0;
}

/* --- a channel that is not instant is not a hung framebuffer ---------------- */

static int case_a_slow_channel_still_completes(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    /* 200 polls per transfer, which is more than the 64-step flush budget that
     * stood here, and closer to a real channel than the model's default of 1.
     * The boot must still finish, and the framebuffer must not be left with a
     * flush in flight: `flushing = 1` refuses every later draw and flush. */
    fp_set_dma_polls(200u);
    CHECK_EQ(boot_with_light(), DEN_OK);
    CHECK_EQ(b.fb.flushing, 0u);
    CHECK_EQ(fp_get()->dma_transfers, 1u);
    CHECK_EQ(b.lcd.stat.llis, 19u);
    CHECK_EQ(fp_get()->rows_covered, 240u);
    return 0;
}

static int case_light_before_picture(void)
{
    const den_lcd_panel *panel = den_board_6g_panel();

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_fb_bind(&b.fb, b.pixels, &b.lcd);
    CHECK_EQ(den_lcd_probe(&b.lcd, panel, b.lli, DEN_LCD_MAX_LLI), DEN_OK);
    CHECK_EQ(den_lcd_power_on(&b.lcd), DEN_OK);
    CHECK_EQ(den_lcd_init_panel(&b.lcd), DEN_OK);

    /* The driver refuses, because nothing has been through a push yet. */
    CHECK_EQ(den_lcd_display_on(&b.lcd), DEN_ERR_STATE);
    CHECK_EQ(fp_get()->display_on, 0u);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 0u);

    /* And if a future caller went round the driver, the model would catch it. */
    fp_write(0x38300004u, 0x29u);   /* display on, straight to the panel */
    CHECK_EQ(fp_get()->faults_lit_without_frame, 1u);
    return 0;
}

/* --- dirty rows ------------------------------------------------------------ */

static int case_measure_redraw(void)
{
    uint32_t bytes_before;
    uint32_t lines_before;
    uint32_t pixels_before;
    uint32_t row_bytes;
    uint32_t row_lines;
    uint32_t highlight_bytes;
    uint32_t highlight_lines;
    uint32_t writes_before;
    uint32_t row_writes;
    uint32_t highlight_writes;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    bytes_before = b.lcd.stat.bytes;
    lines_before = b.lcd.stat.cache_lines;
    pixels_before = fp_get()->pixels_written;
    writes_before = b.lcd.stat.cmd_writes;

    /* One row changes in place: the smallest redraw the design claims. */
    den_fb_fill_rect(&b.fb, 0u, 100u, (uint16_t)DEN_FB_W, 1u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_bringup_flush(&b), DEN_OK);

    row_bytes = b.lcd.stat.bytes - bytes_before;
    row_lines = b.lcd.stat.cache_lines - lines_before;
    row_writes = b.lcd.stat.cmd_writes - writes_before;

    CHECK_EQ(row_bytes, DEN_FB_ROW_BYTES);
    CHECK_EQ(row_lines, 21u);   /* 20 data lines + 1 descriptor line */
    CHECK_EQ(fp_get()->pixels_written - pixels_before, DEN_FB_W);
    CHECK_EQ(fp_pixel(0u, 100u), DEN_RGB565_WHITE);
    CHECK_EQ(fp_pixel(0u, 99u), DEN_RGB565_BLACK);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 0u);

    /* And the moving highlight: a cursor that steps one row changes two. */
    {
        uint32_t bytes_at = b.lcd.stat.bytes;
        uint32_t lines_at = b.lcd.stat.cache_lines;
        uint32_t writes_at = b.lcd.stat.cmd_writes;

        CHECK_EQ(den_bringup_row_step(&b, 101u), DEN_OK);
        highlight_bytes = b.lcd.stat.bytes - bytes_at;
        highlight_lines = b.lcd.stat.cache_lines - lines_at;
        highlight_writes = b.lcd.stat.cmd_writes - writes_at;
    }

    /* The point of this table is the last column: the setup cost is identical,
     * so everything a dirty row saves is bytes and cache lines. */
    printf("  measure  full frame   %6u bytes  19 descriptors  4810 lines  %2u writes\n",
           (unsigned)DEN_FB_BYTES, (unsigned)row_writes);
    printf("  measure  one row      %6u bytes   1 descriptor   %2u lines  %2u writes\n",
           (unsigned)row_bytes, (unsigned)row_lines, (unsigned)row_writes);
    printf("  measure  a highlight  %6u bytes   1 descriptor   %2u lines  %2u writes\n",
           (unsigned)highlight_bytes, (unsigned)highlight_lines,
           (unsigned)highlight_writes);
    CHECK_EQ(row_writes, highlight_writes);   /* 11 for the 8-bit command set */
    CHECK_EQ(highlight_bytes, 2u * DEN_FB_ROW_BYTES);
    return 0;
}

static int case_bands(void)
{
    uint32_t bands_before;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    bands_before = b.fb.stat.bands;
    den_fb_fill_rect(&b.fb, 0u, 10u, (uint16_t)DEN_FB_W, 10u,
                     (den_rgb565)DEN_RGB565_GREEN);
    den_fb_fill_rect(&b.fb, 0u, 30u, (uint16_t)DEN_FB_W, 10u,
                     (den_rgb565)DEN_RGB565_BLUE);
    CHECK_EQ(den_bringup_flush(&b), DEN_OK);

    CHECK_EQ(b.fb.stat.bands - bands_before, 2u);
    CHECK_EQ(fp_pixel(0u, 10u), DEN_RGB565_GREEN);
    CHECK_EQ(fp_pixel(0u, 39u), DEN_RGB565_BLUE);
    CHECK_EQ(fp_pixel(0u, 20u), DEN_RGB565_BLACK);
    return 0;
}

/* --- sleep and wake -------------------------------------------------------- */

static int case_wake_keeps_gram(void)
{
    uint32_t hash_before;
    uint32_t transfers_before;
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);
    CHECK_EQ(den_bringup_solid(&b, (den_rgb565)DEN_RGB565_RED), DEN_OK);

    hash_before = fp_hash();
    CHECK_EQ(den_bringup_sleep(&b), DEN_OK);
    CHECK_EQ(fp_get()->display_on, 0u);
    CHECK_EQ(fp_get()->asleep, 1u);
    /* The 8-bit panels keep their supply: the frame in GRAM is still the
     * framebuffer's, so has_frame survives and the wake must not repaint. */
    CHECK_EQ(b.lcd.has_frame, 1u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 0);

    transfers_before = fp_get()->dma_transfers;
    CHECK_EQ(den_bringup_wake(&b), DEN_OK);

    st = fp_get();
    CHECK_EQ(st->display_on, 1u);
    CHECK_EQ(st->asleep, 0u);
    CHECK_EQ(st->dma_transfers, transfers_before);  /* nothing was repainted */
    CHECK_EQ(fp_hash(), hash_before);
    CHECK_EQ(st->faults_lit_without_frame, 0u);     /* no flash */
    CHECK_EQ(st->faults_gram_while_asleep, 0u);
    CHECK_EQ(b.lcd.has_frame, 1u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_GPIO), 1);

    CHECK_EQ(den_bringup_sleep(&b), DEN_OK);
    den_fb_fill_rect(&b.fb, 0u, 10u, (uint16_t)DEN_FB_W, 1u,
                     (den_rgb565)DEN_RGB565_BLUE);
    CHECK_EQ(den_bringup_wake(&b), DEN_OK);
    CHECK_EQ(fp_get()->dma_transfers, transfers_before + 1u);
    CHECK_EQ(fp_pixel(0u, 10u), DEN_RGB565_BLUE);
    CHECK_EQ(fp_pixel(0u, 11u), DEN_RGB565_RED);
    CHECK_EQ(fp_get()->faults_gram_while_asleep, 0u);
    return 0;
}

static int case_wake_repaints_when_gram_is_gone(void)
{
    uint32_t transfers_before;
    const fp_state *st;

    fresh(2u, (uint16_t)DEN_LCD_CMD_16, 1u);
    CHECK_EQ(boot_with_light(), DEN_OK);
    CHECK_EQ(den_bringup_solid(&b, (den_rgb565)DEN_RGB565_BLUE), DEN_OK);

    CHECK_EQ(den_bringup_sleep(&b), DEN_OK);
    st = fp_get();
    CHECK_EQ(st->powered, 0u);
    CHECK_EQ(st->rows_covered, 0u);
    /* The sleep cut the supply, so the panel's GRAM is gone. That is one fact,
     * and it lives in the driver now: has_frame is clear, so display_on cannot
     * be reached without a repaint. */
    CHECK_EQ(b.lcd.has_frame, 0u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 0);

    transfers_before = st->dma_transfers;
    CHECK_EQ(den_bringup_wake(&b), DEN_OK);
    st = fp_get();
    CHECK_EQ(st->dma_transfers, transfers_before + 1u);
    CHECK_EQ(st->display_on, 1u);
    CHECK_EQ(st->faults_lit_without_frame, 0u);
    CHECK_EQ(fp_pixel(0u, 0u), DEN_RGB565_BLUE);
    CHECK_EQ(b.lcd.has_frame, 1u);
    /* The wake re-ran this panel's init table, whose deep-standby release is
     * six 1280 µs delays. The exact count is asserted in the deep-standby
     * case below; this one only has to be above those 7,680 µs. */
    CHECK(st->wait_us >= 7680u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_GPIO), 1);
    return 0;
}

/* --- the deep-standby release ---------------------------------------------
 *
 * The panel's init table opens with six NOPs and six 1280 µs delays. The
 * sequence encoding carries a delay in eight bits, so a single U(1280) was
 * truncated to zero — six NOPs and no wait, on the one sequence that runs after
 * the panel has had no power at all. This case measures the table instead of
 * reading it: 6 × 1280 µs plus the table's own 30 + 60 + 150 ms settles.
 */

static int case_deep_standby_release(void)
{
    uint32_t before;
    uint32_t delta;

    fresh(2u, (uint16_t)DEN_LCD_CMD_16, 1u);
    den_fb_bind(&b.fb, b.pixels, &b.lcd);
    CHECK_EQ(den_lcd_probe(&b.lcd, den_board_6g_panel(), b.lli,
                           DEN_LCD_MAX_LLI), DEN_OK);

    before = fp_get()->wait_us;
    CHECK_EQ(den_lcd_power_on(&b.lcd), DEN_OK);
    CHECK_EQ(den_lcd_init_panel(&b.lcd), DEN_OK);
    delta = fp_get()->wait_us - before;

    /* 240,000 µs of settles are in the table already; the release is the
     * 7,680 on top. Truncated, this case measured 240,000-odd and failed. */
    CHECK(delta >= 247680u);
    CHECK((delta - 240000u) >= 7680u);
    return 0;
}

static int case_wake_after_power_cut_can_flash(void)
{
    /* §10.7's mistake, made deliberately: a wake after a supply cut, lit with
     * no repaint. The driver now refuses it because has_frame cleared with the
     * supply; the model is the second opinion, so this case injects the one
     * thing a broken driver would have: a set has_frame over empty GRAM. */
    fresh(2u, (uint16_t)DEN_LCD_CMD_16, 1u);
    CHECK_EQ(boot_with_light(), DEN_OK);
    CHECK_EQ(den_bringup_sleep(&b), DEN_OK);
    CHECK_EQ(den_lcd_wake_prepare(&b.lcd), DEN_OK);
    CHECK_EQ(b.lcd.has_frame, 0u);
    CHECK_EQ(den_lcd_display_on(&b.lcd), DEN_ERR_STATE);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 0u);

    b.lcd.has_frame = 1u; /* the mistake: GRAM is empty and the driver lies */
    CHECK_EQ(den_lcd_display_on(&b.lcd), DEN_OK);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 1u);
    return 0;
}

/* --- the light ------------------------------------------------------------
 *
 * §10.7 and §6.6 in four cases: the light is on only while a finished frame is
 * on the panel, it goes off before the panel sleeps, both mistakes are caught
 * by the panel model, and a device with no PMU still boots.
 */

static int case_light_comes_after_the_picture(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 1u);
    CHECK_EQ(fp_get()->faults_light_before_picture, 0u);
    CHECK_EQ(fp_get()->display_on, 1u);

    /* Nine steps, eight of them passed at this point: the ninth is the dirty
     * row, which this case never draws. The light's own step is the eighth. */
    CHECK_EQ(den_selftest_passed(&b.report), 8u);
    CHECK_EQ(b.report.step[DEN_SELFTEST_BACKLIGHT], DEN_STEP_PASS);
    return 0;
}

static int case_light_before_the_picture_is_caught(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_backlight_init(&g_light, &g_pmu, (uint8_t)TEST_LEVEL), DEN_OK);

    /* The mistake, made deliberately: switch the light on over a dark panel.
     * Nothing in the driver refuses it — the driver cannot see the panel — so
     * the model is what has to notice, and it does. */
    CHECK_EQ(den_backlight_on(&g_light), DEN_OK);
    CHECK_EQ(fp_get()->faults_light_before_picture, 1u);
    CHECK_EQ(fp_get()->display_on, 0u);
    return 0;
}

static int case_sleep_darkens_first(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    CHECK_EQ(den_bringup_sleep(&b), DEN_OK);
    CHECK_EQ(fp_get()->light_on, 0u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 0u);
    CHECK_EQ(fp_get()->faults_slept_lit, 0u);

    CHECK_EQ(den_bringup_wake(&b), DEN_OK);
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(fp_get()->faults_light_before_picture, 0u);
    CHECK_EQ(fp_get()->faults_slept_lit, 0u);
    return 0;
}

static int case_sleep_while_lit_is_caught(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    /* The other mistake: sleep the panel and leave the light on. The bring-up
     * never does this — it turns the light off first — so the case calls the
     * panel directly to prove the model would have said so. */
    CHECK_EQ(den_lcd_sleep(&b.lcd), DEN_OK);
    CHECK_EQ(fp_get()->faults_slept_lit, 1u);
    CHECK_EQ(fp_get()->light_on, 1u);
    return 0;
}

static int case_no_pmu_still_boots(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);

    /* A build with no PMU: the panel is brought up, the light is not attempted,
     * and the report says so instead of claiming a step nobody ran. */
    CHECK_EQ(den_bringup_boot(&b, den_board_6g_panel(), NULL), DEN_OK);
    CHECK_EQ(b.report.step[DEN_SELFTEST_BACKLIGHT], DEN_STEP_NOT_RUN);
    CHECK_EQ(den_selftest_passed(&b.report), 7u);
    CHECK_EQ(fp_get()->faults_light_before_picture, 0u);
    return 0;
}

/* --- the self-test page ---------------------------------------------------- */

static den_selftest_report sunk;

static void sink(const den_selftest_report *report)
{
    sunk = *report;
}

static int case_selftest_page(void)
{
    uint32_t i;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    den_selftest_init(&b.report);
    b.report.panel_type = 2u;
    for (i = 0u; i < 6u; i++)
    {
        den_selftest_set(&b.report, (den_selftest_step)i, DEN_STEP_PASS);
    }
    den_selftest_set(&b.report, DEN_SELFTEST_DIRTY_ROW, DEN_STEP_FAIL);
    CHECK_EQ(den_bringup_selftest_page(&b), DEN_OK);

    /* Step cells: 24 px squares on a 32 px stride, from (16,16). */
    CHECK_EQ(fp_pixel(20u, 20u), DEN_RGB565_GREEN);
    CHECK_EQ(fp_pixel(16u + (6u * 32u) + 4u, 20u), DEN_RGB565_RED);
    CHECK_EQ(fp_pixel(16u + (7u * 32u) + 4u, 20u), DEN_RGB565_GREY);
    CHECK_EQ(fp_pixel(160u, 60u), DEN_RGB565_RED);          /* verdict bar */

    /* The panel type as a unary count of lamps: type 2 is three. */
    CHECK_EQ(fp_pixel(20u, 84u), DEN_RGB565_WHITE);
    CHECK_EQ(fp_pixel(52u, 84u), DEN_RGB565_WHITE);
    CHECK_EQ(fp_pixel(84u, 84u), DEN_RGB565_WHITE);
    CHECK_EQ(fp_pixel(116u, 84u), DEN_RGB565_BLACK);

    /* All eight passed: the bar turns green. */
    den_selftest_set(&b.report, DEN_SELFTEST_DIRTY_ROW, DEN_STEP_PASS);
    den_selftest_set(&b.report, DEN_SELFTEST_DISPLAY_ON, DEN_STEP_PASS);
    den_selftest_set(&b.report, DEN_SELFTEST_BACKLIGHT, DEN_STEP_PASS);
    CHECK_EQ(den_bringup_selftest_page(&b), DEN_OK);
    CHECK_EQ(fp_pixel(160u, 60u), DEN_RGB565_GREEN);

    /* The same report, unchanged, to the other destination. */
    memset(&sunk, 0, sizeof sunk);
    den_selftest_write(&b.report, sink);
    CHECK_EQ(memcmp(&sunk, &b.report, sizeof sunk), 0);
    return 0;
}

static int case_no_drawing_during_a_flush(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_OK);
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_ERR_BUSY);

    /* A draw in the middle of a flush is refused, because its rows would never
     * reach the panel: the state machine has already walked past them. */
    den_fb_fill_rect(&b.fb, 0u, 10u, 8u, 1u, (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 0u);
    CHECK_EQ(fp_pixel(0u, 10u), DEN_RGB565_BLACK);

    /* The checker writes pixels directly rather than through fill_rect; it
     * must honor the same in-flight contract. */
    den_pattern_checker(&b.fb, (den_rgb565)DEN_RGB565_WHITE,
                        (den_rgb565)DEN_RGB565_BLACK, 8u);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 0u);
    CHECK_EQ(fp_pixel(0u, 0u), DEN_RGB565_BLACK);
    CHECK_EQ(fp_pixel(0u, 10u), DEN_RGB565_BLACK);
    return 0;
}

/* --- H4 regression: the bar holds its position while a flush is in flight -- */

static int case_bar_holds_position_during_a_flush(void)
{
    den_bar bar;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);
    den_fb_fill_all(&b.fb, (den_rgb565)DEN_RGB565_BLACK);

    /* One ordinary step outside any flush: erase at 40, draw at 41. */
    den_bar_init(&bar, 40u, 8u);
    den_pattern_bar(&b.fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 41u);
    CHECK_EQ(b.fb.pixels[40u], DEN_RGB565_BLACK);
    CHECK_EQ(b.fb.pixels[41u], DEN_RGB565_WHITE);
    CHECK_EQ(b.fb.pixels[48u], DEN_RGB565_WHITE);
    CHECK_EQ(b.fb.pixels[49u], DEN_RGB565_BLACK);

    /* A flush in flight refuses every draw (den_fb.h's contract), so the
     * pattern must refuse with it rather than step a position nothing was
     * drawn at. Pre-fix the two calls below walked bar.x to 43 while both
     * fill_rects were no-ops: the panel kept showing the bar at 41 while the
     * model had walked on, and the next real step erased columns nothing had
     * drawn, stranding the old bar's pixels on the panel. */
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_OK);
    den_pattern_bar(&b.fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 41u);
    den_pattern_bar(&b.fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 41u);
    CHECK_EQ(b.fb.pixels[40u], DEN_RGB565_BLACK);
    CHECK_EQ(b.fb.pixels[41u], DEN_RGB565_WHITE);
    CHECK_EQ(b.fb.pixels[48u], DEN_RGB565_WHITE);

    /* The flush completes, and the bar resumes from where it stood. */
    CHECK_EQ(den_bringup_flush(&b), DEN_OK);
    CHECK_EQ(b.fb.flushing, 0u);
    den_pattern_bar(&b.fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(bar.x, 42u);
    CHECK_EQ(b.fb.pixels[41u], DEN_RGB565_BLACK);
    CHECK_EQ(b.fb.pixels[42u], DEN_RGB565_WHITE);
    CHECK_EQ(b.fb.pixels[49u], DEN_RGB565_WHITE);
    return 0;
}

/* --- the controller's clock, one gate and one address ---------------------- */

static int case_the_controller_clock_is_one_gate(void)
{
    const den_lcd_panel *panel = den_board_6g_panel();

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_fb_bind(&b.fb, b.pixels, &b.lcd);

    /* Nothing has touched the clock block yet. */
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 0);
    CHECK_EQ(den_lcd_probe(&b.lcd, panel, b.lli, DEN_LCD_MAX_LLI), DEN_OK);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 0);

    /* The driver owns gate 1 at PWRCON0; the model decodes the address and
     * aborts on anything that is not a PWRCON word. */
    CHECK_EQ(den_lcd_power_on(&b.lcd), DEN_OK);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);
    CHECK_EQ(den_lcd_power_on(&b.lcd), DEN_OK); /* idempotent */
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);

    CHECK_EQ(den_lcd_init_panel(&b.lcd), DEN_OK);
    den_fb_fill_all(&b.fb, (den_rgb565)DEN_RGB565_BLACK);
    CHECK_EQ(den_bringup_flush(&b), DEN_OK);
    CHECK_EQ(den_lcd_display_on(&b.lcd), DEN_OK);
    return 0;
}

/* --- the time counter, and what it can and cannot say ---------------------- */

static int case_clock_arithmetic(void)
{
    uint8_t done = 0u;
    uint32_t guard;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_fake_time_reset();
    CHECK_EQ(den_time_init(den_fake_time_read), DEN_OK);
    CHECK_EQ(boot_with_light(), DEN_OK);

    den_fb_fill_rect(&b.fb, 0u, 100u, (uint16_t)DEN_FB_W, 1u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_OK);

    /* One step starts the band and stamps it; the clock runs between the
     * start and the completion, as it does on the device. The numbers below
     * are the fake clock's: this case proves the wiring, not the fill time. */
    CHECK_EQ(den_fb_flush_step(&b.fb, &done), DEN_OK);
    CHECK_EQ(done, 0u);
    den_fake_time_advance(7u);
    for (guard = 0u; (guard < 8u) && (done == 0u); guard++)
    {
        CHECK_EQ(den_fb_flush_step(&b.fb, &done), DEN_OK);
    }
    CHECK_EQ(done, 1u);

    CHECK_EQ(b.lcd.stat.us_last, 7u);
    CHECK_EQ(b.lcd.stat.us_max, 7u);

    printf("  measure  fill time       not measured: no device has run this "
           "code (§14.5)\n");
    return 0;
}

/* --- guards ---------------------------------------------------------------- */

static int case_guards(void)
{
    const den_lcd_panel *panel = den_board_6g_panel();

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_fb_bind(&b.fb, b.pixels, &b.lcd);

    CHECK_EQ(den_lcd_probe(&b.lcd, panel, b.lli, 3u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_probe(&b.lcd, panel, b.lli, DEN_LCD_MAX_LLI), DEN_OK);
    CHECK_EQ(den_lcd_push_start(&b.lcd, b.pixels, DEN_FB_PIXELS),
             DEN_ERR_STATE);
    CHECK_EQ(den_lcd_power_on(&b.lcd), DEN_OK);
    CHECK_EQ(den_lcd_init_panel(&b.lcd), DEN_OK);
    CHECK_EQ(den_lcd_init_panel(&b.lcd), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_window(&b.lcd, 0u, 0u, 321u, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_window(&b.lcd, 0u, 0u, 0u, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_push_start(&b.lcd, b.pixels, 0u), DEN_ERR_ARGUMENT);

    /* A mark with no framebuffer is a no-op, not a dereference: the rows are
     * the framebuffer's, and there is nothing to mark them on. */
    den_fb_mark_row(NULL, 0u);
    den_fb_mark_all(NULL);
    return 0;
}

static int case_board_preinit(void)
{
    den_pmu uninit;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    memset(&uninit, 0, sizeof uninit);

    CHECK_EQ(den_board_6g_preinit(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_board_6g_preinit(&uninit), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_board_6g_ata_power(NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_board_6g_ata_power(&uninit, 1u), DEN_ERR_ARGUMENT);

    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    /* A cold boot, as the OF leaves it: GPIO3 configured as an output and the
     * COLDBOOT bit set. Both are read before the preinit table clears them. */
    fp_i2c_set_register(0x16u, 0x07u);
    fp_i2c_set_register(0x0Cu, 0x08u);
    CHECK_EQ(den_board_6g_preinit(&g_pmu), DEN_OK);

    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_SMX), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_SM1), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_GPIO), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_TIMER), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);
    CHECK_EQ(fp_i2c_register(0x31u), 0x15u); /* LDO3OUT: 3000 mV */
    CHECK_EQ(fp_i2c_register(0x32u), 0x01u); /* LDO3ENA: on for LCD */
    CHECK_EQ(fp_i2c_register(0x17u), 0x01u); /* GPOCFG: LED NFET drive */
    CHECK_EQ(fp_i2c_register(0x23u), 0x01u); /* DOWN2ENA: on for SDRAM */
    CHECK_EQ(fp_i2c_register(0x20u), 0x02u); /* DOWN1CTL: 30 us DVM step */
    CHECK_EQ(fp_i2c_register(0x27u), 0x01u); /* MEMLDOENA: on for SDRAM */
    CHECK_EQ(fp_i2c_register(0x1Bu), 0x00u); /* AUTOENA: HDD off initially */

    CHECK_EQ(den_board_6g_ata_power(&g_pmu, 1u), DEN_OK);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0x01u);
    CHECK_EQ(den_board_6g_ata_power(&g_pmu, 0u), DEN_OK);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0x00u);

    CHECK_EQ(den_board_6g_wheel_init(), DEN_OK);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_CWHEEL), 1);
    CHECK_EQ(den_board_6g_wheel_read(), 0u);
    /* Touch at 95, move across zero, lift, land at 42, then reverse. */
    den_hw_write32(0x3C200018u, 0xC05F001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 0u);
    den_hw_write32(0x3C200018u, 0xC000001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 2u);
    den_hw_write32(0x3C200018u, 0x8000001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 2u);
    den_hw_write32(0x3C200018u, 0xC02A001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 2u);
    den_hw_write32(0x3C200018u, 0xC029001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 0u);
    /* Reverse before the eight pending positions have drained. */
    den_hw_write32(0x3C200018u, 0xC032001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 2u);
    den_hw_write32(0x3C200018u, 0xC031001Au);
    CHECK_EQ(den_board_6g_wheel_read(), 0u);
    CHECK_EQ(den_board_6g_wheel_read(), 0u);
    return 0;
}

/* --- the PMU's standby/power-off ------------------------------------------ */

static int case_board_power_off(void)
{
    den_pmu uninit;
    uint32_t writes_before;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    memset(&uninit, 0, sizeof uninit);

    CHECK_EQ(den_board_6g_power_off(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_board_6g_power_off(&uninit), DEN_ERR_ARGUMENT);

    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    fp_i2c_set_register(0x1Bu, 0x01u);  /* AUTOENA: the disk is running */
    fp_i2c_set_register(0x0Du, 0xDFu);  /* OOCWAKE: the cold-boot table's value */
    fp_i2c_set_register(0x0Cu, 0x08u);  /* OOCSHDWN: COLDBOOT set */

    writes_before = fp_i2c_get()->register_writes;
    CHECK_EQ(den_board_6g_power_off(&g_pmu), DEN_OK);

    /* Exactly the three writes, in this order and with these values: the disk
     * rail off, EXTON1|EXTON2 armed as the wake source, then GOSTDBY. */
    CHECK_EQ(fp_i2c_get()->register_writes - writes_before, 3u);
    CHECK_EQ(fp_i2c_register(0x1Bu), 0x00u);
    CHECK_EQ(fp_i2c_register(0x0Du), 0x06u);
    CHECK_EQ(fp_i2c_register(0x0Cu), 0x01u);
    return 0;
}

/* --- hold switch and USB current pins ------------------------------------- */

static int case_board_hold_and_usb_power(void)
{
    den_pmu uninit;
    uint8_t held = 0u;
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    memset(&uninit, 0, sizeof uninit);

    CHECK_EQ(den_board_6g_hold(NULL, &held), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_board_6g_hold(&uninit, &held), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_board_6g_hold(&g_pmu, NULL), DEN_ERR_ARGUMENT);

    /* GPIOSTAT GPIO2 is active-low: set is released, clear is held. */
    fp_i2c_set_register(0x87u, 0x02u);
    CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_OK);
    CHECK_EQ(held, 0u);
    fp_i2c_set_register(0x87u, 0x00u);
    CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_OK);
    CHECK_EQ(held, 1u);

    /* SUSP, HPWR, charge-disable — 100 mA, then 500 mA. */
    den_board_6g_usb_power(0u, 0u);
    st = fp_get();
    CHECK_EQ(st->gpiocmd_writes, 3u);
    CHECK_EQ(st->gpiocmd_hist[0], 0xb070eu);
    CHECK_EQ(st->gpiocmd_hist[1], 0xb060eu);
    CHECK_EQ(st->gpiocmd_hist[2], 0xc010fu);

    den_board_6g_usb_power(1u, 1u);
    st = fp_get();
    CHECK_EQ(st->gpiocmd_writes, 6u);
    CHECK_EQ(st->gpiocmd_hist[3], 0xb070fu);
    CHECK_EQ(st->gpiocmd_hist[4], 0xb060fu);
    CHECK_EQ(st->gpiocmd_hist[5], 0xc010eu);
    return 0;
}

/* --- the warm handoff: attach must not touch what is already showing ------ */

static int case_backlight_attach(void)
{
    uint32_t writes_before;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);

    /* The bootloader's state: the light is on at a known brightness. */
    fp_i2c_set_register(DEN_PMU_REG_LIGHT_ON, 1u);
    fp_i2c_set_register(DEN_PMU_REG_BRIGHTNESS, 0x11u);
    writes_before = fp_i2c_get()->register_writes;

    CHECK_EQ(den_backlight_attach(NULL, &g_pmu, (uint8_t)TEST_LEVEL),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_attach(&g_light, NULL, (uint8_t)TEST_LEVEL),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_attach(&g_light, &g_pmu,
                                  (uint8_t)(DEN_BACKLIGHT_LEVEL_MAX + 1u)),
             DEN_ERR_ARGUMENT);

    CHECK_EQ(den_backlight_attach(&g_light, &g_pmu, (uint8_t)TEST_LEVEL),
             DEN_OK);
    CHECK_EQ(g_light.initialised, 1u);
    CHECK_EQ(g_light.on, 1u);
    CHECK_EQ(g_light.level, (uint8_t)TEST_LEVEL);
    CHECK(g_light.pmu == &g_pmu);

    /* Not one byte on the bus, and the PMU still says what the bootloader
     * said: an OFF write here is the black flash this path exists to avoid. */
    CHECK_EQ(fp_i2c_get()->register_writes, writes_before);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 1u);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x11u);
    return 0;
}

static int case_lcd_attach(void)
{
    den_lcd lcd;
    const den_lcd_panel *panel = den_board_6g_panel();
    uint32_t hash;
    uint32_t transfers;
    uint32_t pixels;
    uint32_t waits;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    hash = fp_hash();
    transfers = fp_get()->dma_transfers;
    pixels = fp_get()->pixels_written;
    waits = fp_get()->wait_us;

    memset(&lcd, 0, sizeof lcd);
    CHECK_EQ(den_lcd_attach(NULL, panel, b.lli, DEN_LCD_MAX_LLI),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_attach(&lcd, NULL, b.lli, DEN_LCD_MAX_LLI),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_attach(&lcd, panel, NULL, DEN_LCD_MAX_LLI),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_attach(&lcd, panel, b.lli, 3u), DEN_ERR_ARGUMENT);

    CHECK_EQ(den_lcd_attach(&lcd, panel, b.lli, DEN_LCD_MAX_LLI), DEN_OK);
    CHECK_EQ(lcd.initialised, 1u);
    CHECK_EQ(lcd.display_on, 1u);
    CHECK_EQ(lcd.powered, 1u);
    CHECK_EQ(lcd.has_frame, 1u);
    CHECK(lcd.panel == panel);

    /* The panel's init sequence did not run — the only delay is the one
     * microsecond lcd_set_mode needs between the ready bit and the mode write;
     * a cold init would be hundreds of milliseconds. GRAM was not written and
     * no transfer was started: the bootloader's picture survived. */
    CHECK((fp_get()->wait_us - waits) <= 1u);
    CHECK_EQ(fp_hash(), hash);
    CHECK_EQ(fp_get()->dma_transfers, transfers);
    CHECK_EQ(fp_get()->pixels_written, pixels);
    CHECK_EQ(fp_get()->display_on, 1u);
    CHECK_EQ(fp_get()->light_on, 1u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);
    return 0;
}

static int case_bringup_attach(void)
{
    uint32_t hash;
    uint32_t writes_before;
    uint32_t transfers;
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    hash = fp_hash();
    transfers = fp_get()->dma_transfers;
    writes_before = fp_i2c_get()->register_writes;

    CHECK_EQ(den_bringup_attach(NULL, den_board_6g_panel(), &g_light),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_bringup_attach(&b, NULL, &g_light), DEN_ERR_ARGUMENT);

    CHECK_EQ(den_bringup_attach(&b, den_board_6g_panel(), &g_light), DEN_OK);

    st = fp_get();
    /* Nothing was written to the panel or the PMU, and the glass is unchanged. */
    CHECK_EQ(fp_hash(), hash);
    CHECK_EQ(st->dma_transfers, transfers);
    CHECK_EQ(st->pixels_written, DEN_FB_PIXELS);
    CHECK_EQ(fp_i2c_get()->register_writes, writes_before);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 1u);
    CHECK_EQ(st->display_on, 1u);
    CHECK_EQ(st->light_on, 1u);
    CHECK_EQ(st->faults_lit_without_frame, 0u);
    CHECK_EQ(st->faults_light_before_picture, 0u);

    /* The report claims exactly the steps the bootloader performed and no
     * others; the dirty-row demonstration is still this program's to run. */
    CHECK_EQ(b.report.panel_type, den_board_6g_panel()->type);
    CHECK_EQ(den_selftest_passed(&b.report), 8u);
    CHECK_EQ(den_selftest_failed(&b.report), 0u);
    CHECK_EQ(b.report.step[DEN_SELFTEST_DIRTY_ROW], DEN_STEP_NOT_RUN);
    CHECK_EQ(b.report.step[DEN_SELFTEST_BACKLIGHT], DEN_STEP_PASS);
    CHECK_EQ(b.lcd.has_frame, 1u);
    CHECK_EQ(b.lcd.initialised, 1u);
    CHECK_EQ(b.lcd.display_on, 1u);
    CHECK_EQ(b.light, &g_light);
    return 0;
}

static int case_wedged_dma_times_out_and_keeps_rows_dirty(void)
{
    uint32_t step;
    uint8_t done = 0u;
    uint8_t saw_draining = 0u;
    den_err err = DEN_OK;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    den_fb_fill_rect(&b.fb, 0u, 20u, (uint16_t)DEN_FB_W, 4u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 4u);

    fp_set_dma_polls(0xFFFFFFFFu);
    fp_set_dma_disable_polls(3u);
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_OK);

    for (step = 0u; step < DEN_BRINGUP_MAX_FLUSH_STEPS; step++)
    {
        err = den_fb_flush_step(&b.fb, &done);
        if ((b.lcd.push_error != DEN_OK) && (b.lcd.push_pending != 0u))
        {
            /* The timeout is known, but ACTIVE has not fallen: the source is
             * still owned by DMA and a second push must be refused. */
            saw_draining = 1u;
            CHECK_EQ(err, DEN_OK);
            CHECK_EQ(done, 0u);
            CHECK_EQ(den_lcd_push_start(&b.lcd, b.pixels, 1u), DEN_ERR_BUSY);
        }
        if (err != DEN_OK)
        {
            break;
        }
    }

    CHECK_EQ(saw_draining, 1u);
    CHECK_EQ(err, DEN_ERR_TIMEOUT);
    CHECK_EQ(done, 0u); /* den_fb reports a failed flush, not a free buffer */
    CHECK_EQ(b.fb.flushing, 0u);
    CHECK_EQ(b.lcd.push_pending, 0u);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 4u);

    /* UI drawing must still be accepted after timeout, and a working channel
     * must deliver all 5 dirty rows to GRAM. */
    den_fb_fill_rect(&b.fb, 0u, 24u, (uint16_t)DEN_FB_W, 1u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 5u);

    fp_set_dma_polls(1u);
    CHECK_EQ(den_bringup_flush(&b), DEN_OK);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 0u);
    CHECK_EQ(fp_pixel(0u, 20u), DEN_RGB565_WHITE);
    CHECK_EQ(fp_pixel(0u, 24u), DEN_RGB565_WHITE);
    return 0;
}

static int case_dma_bus_error_preserves_dirty_rows(void)
{
    uint8_t done = 0u;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    den_fb_fill_rect(&b.fb, 0u, 40u, (uint16_t)DEN_FB_W, 4u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 4u);

    fp_set_dma_error(1u);
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_OK);
    CHECK_EQ(den_fb_flush_step(&b.fb, &done), DEN_OK);
    CHECK_EQ(done, 0u);
    CHECK_EQ(den_fb_flush_step(&b.fb, &done), DEN_ERR_STATE);

    CHECK_EQ(b.fb.flushing, 0u);
    CHECK_EQ(b.lcd.push_pending, 0u);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 4u);
    CHECK_EQ(fp_pixel(0u, 40u), DEN_RGB565_BLACK);

    CHECK_EQ(den_bringup_flush(&b), DEN_OK);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 0u);
    CHECK_EQ(fp_pixel(0u, 40u), DEN_RGB565_WHITE);
    return 0;
}

/* --- HAL-02: step exhaustion drains the in-flight push --------------------- */

static int case_step_exhaustion_drains_push(void)
{
    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    /* Two bands, each transfer slow enough that neither band reaches
     * DEN_LCD_POLL_LIMIT on its own, but together they exhaust the bring-up
     * flush-step budget (DEN_BRINGUP_MAX_FLUSH_STEPS) in the second band:
     * each band takes ~60,002 steps, the budget is 100,256. */
    fp_set_dma_polls(60000u);
    den_fb_fill_rect(&b.fb, 0u, 10u, (uint16_t)DEN_FB_W, 4u,
                     (den_rgb565)DEN_RGB565_GREEN);
    den_fb_fill_rect(&b.fb, 0u, 30u, (uint16_t)DEN_FB_W, 4u,
                     (den_rgb565)DEN_RGB565_BLUE);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 8u);

    /* Step exhaustion must drain the in-flight DMA push before re-marking
     * the band dirty and clearing the flush state, leaving a clean idle LCD. */
    CHECK_EQ(den_bringup_flush(&b), DEN_ERR_TIMEOUT);
    CHECK_EQ(b.lcd.push_pending, 0u);
    CHECK_EQ(b.fb.flushing, 0u);
    CHECK_EQ(b.fb.band_active, 0u);
    /* The first band completed before exhaustion; the second is re-marked. */
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 4u);

    /* A following flush on the now-idle channel delivers the remaining band. */
    fp_set_dma_polls(1u);
    CHECK_EQ(den_bringup_flush(&b), DEN_OK);
    CHECK_EQ(den_fb_dirty_rows(&b.fb), 0u);
    CHECK_EQ(b.lcd.push_pending, 0u);
    CHECK_EQ(fp_pixel(0u, 10u), DEN_RGB565_GREEN);
    CHECK_EQ(fp_pixel(0u, 30u), DEN_RGB565_BLUE);
    return 0;
}

/* --- HAL-03: NULL is refused, never dereferenced --------------------------- */

static int case_null_guards(void)
{
    const den_lcd_panel *panel = den_board_6g_panel();
    den_lcd unprobed;
    uint8_t done = 0u;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    memset(&unprobed, 0, sizeof unprobed);

    /* NULL lcd is DEN_ERR_ARGUMENT, matching den_lcd_probe and
     * den_lcd_push_poll, and is checked before lcd->panel is touched. */
    CHECK_EQ(den_lcd_power_on(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_init_panel(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_display_on(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_display_off(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_window(NULL, 0u, 0u, 1u, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_push_start(NULL, b.pixels, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_push_poll(NULL, &done), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_sleep(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_lcd_wake_prepare(NULL), DEN_ERR_ARGUMENT);

    /* A valid lcd with no panel probed keeps the existing DEN_ERR_STATE. */
    CHECK_EQ(den_lcd_power_on(&unprobed), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_init_panel(&unprobed), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_display_on(&unprobed), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_display_off(&unprobed), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_window(&unprobed, 0u, 0u, 1u, 1u), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_push_start(&unprobed, b.pixels, 1u), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_sleep(&unprobed), DEN_ERR_STATE);
    CHECK_EQ(den_lcd_wake_prepare(&unprobed), DEN_ERR_STATE);

    CHECK_EQ(den_fb_dirty_rows(NULL), 0u);

    CHECK_EQ(den_bringup_boot(NULL, panel, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_bringup_boot(&b, NULL, NULL), DEN_ERR_ARGUMENT);
    return 0;
}

/* --- HAL-04: wake_prepare refuses while a push is in flight ---------------- */

static int case_wake_prepare_while_push_pending(void)
{
    uint8_t done = 0u;
    uint32_t guard;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    fp_set_dma_polls(100u);
    den_fb_fill_rect(&b.fb, 0u, 10u, (uint16_t)DEN_FB_W, 1u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK_EQ(den_fb_flush_begin(&b.fb), DEN_OK);
    CHECK_EQ(den_fb_flush_step(&b.fb, &done), DEN_OK);
    CHECK_EQ(done, 0u);
    CHECK_EQ(b.lcd.push_pending, 1u);

    /* Like display_on/off, window, push_start and sleep, wake_prepare must
     * refuse with DEN_ERR_BUSY rather than power on over a running DMA. */
    CHECK_EQ(den_lcd_wake_prepare(&b.lcd), DEN_ERR_BUSY);
    CHECK_EQ(b.lcd.push_pending, 1u);

    for (guard = 0u; (guard < 200u) && (done == 0u); guard++)
    {
        CHECK_EQ(den_fb_flush_step(&b.fb, &done), DEN_OK);
    }
    CHECK_EQ(done, 1u);
    CHECK_EQ(b.lcd.push_pending, 0u);
    return 0;
}

/* --- H1 regression: the sticky-error drain is bounded --------------------- */

static int case_sticky_error_drain_is_bounded(void)
{
    uint8_t done = 0u;
    den_err err = DEN_OK;
    uint32_t guard;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK_EQ(boot_with_light(), DEN_OK);

    /* The DMA never completes on its own (timeout) and ACTIVE never falls
     * after the disable (wedged controller). */
    fp_set_dma_polls(0xFFFFFFFFu);
    fp_set_dma_disable_polls(0xFFFFFFFFu);

    CHECK_EQ(den_lcd_push_start(&b.lcd, b.pixels, 64u), DEN_OK);
    CHECK_EQ(b.lcd.push_pending, 1u);

    /* Poll until the timeout latches the sticky error. The first
     * DEN_LCD_POLL_LIMIT polls are the transfer wait; the timeout then
     * disables the channel and latches DEN_ERR_TIMEOUT. */
    for (guard = 0u; (guard < 200000u) && (b.lcd.push_error == DEN_OK); guard++)
    {
        err = den_lcd_push_poll(&b.lcd, &done);
    }
    CHECK_EQ(b.lcd.push_error, DEN_ERR_TIMEOUT);
    CHECK_EQ(b.lcd.push_pending, 1u); /* still draining: ACTIVE never fell */

    /* Now the drain: each poll returns DEN_OK with done==0 while ACTIVE is
     * up, but the drain is bounded by DEN_LCD_POLL_LIMIT. After that bound
     * the driver force-retires and returns the saved error with done==1 —
     * it must not return DEN_OK forever with the source still DMA-owned. */
    done = 0u;
    err = DEN_OK;
    for (guard = 0u; (guard < 200000u) && (done == 0u); guard++)
    {
        err = den_lcd_push_poll(&b.lcd, &done);
        if (done == 0u)
        {
            CHECK_EQ(err, DEN_OK);
        }
    }

    /* The drain terminated inside the bound, with the saved error. */
    CHECK_EQ(done, 1u);
    CHECK_EQ(err, DEN_ERR_TIMEOUT);
    CHECK_EQ(b.lcd.push_pending, 0u);
    CHECK_EQ(b.lcd.push_error, DEN_OK);

    /* The drain took no more than DEN_LCD_POLL_LIMIT polls after the error
     * was latched (plus the one poll that latched it). */
    CHECK(guard <= 100001u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "patterns", case_patterns },
        { "first frame", case_first_frame },
        { "a slow channel still completes", case_a_slow_channel_still_completes },
        { "the controller clock is one gate", case_the_controller_clock_is_one_gate },
        { "light before picture", case_light_before_picture },
        { "measure redraw", case_measure_redraw },
        { "dirty bands", case_bands },
        { "wake keeps gram", case_wake_keeps_gram },
        { "wake repaints after a supply cut", case_wake_repaints_when_gram_is_gone },
        { "deep-standby release waits", case_deep_standby_release },
        { "wake without a repaint would flash", case_wake_after_power_cut_can_flash },
        { "light comes after the picture", case_light_comes_after_the_picture },
        { "light before the picture is caught", case_light_before_the_picture_is_caught },
        { "sleep darkens first", case_sleep_darkens_first },
        { "sleeping while lit is caught", case_sleep_while_lit_is_caught },
        { "no PMU still boots", case_no_pmu_still_boots },
        { "self-test page", case_selftest_page },
        { "no drawing during a flush", case_no_drawing_during_a_flush },
        { "the bar holds its position during a flush",
          case_bar_holds_position_during_a_flush },
        { "clock arithmetic", case_clock_arithmetic },
        { "guards", case_guards },
        { "6G cold-boot preinit and ATA rail", case_board_preinit },
        { "6G standby power-off", case_board_power_off },
        { "6G hold switch and USB power pins", case_board_hold_and_usb_power },
        { "warm backlight attach", case_backlight_attach },
        { "warm panel attach", case_lcd_attach },
        { "warm bring-up attach", case_bringup_attach },
        { "wedged DMA times out and keeps rows dirty",
          case_wedged_dma_times_out_and_keeps_rows_dirty },
        { "DMA bus error preserves dirty rows",
          case_dma_bus_error_preserves_dirty_rows },
        { "step exhaustion drains in-flight push",
          case_step_exhaustion_drains_push },
        { "NULL arguments are refused without a dereference",
          case_null_guards },
        { "wake prepare refuses while a push is pending",
          case_wake_prepare_while_push_pending },
        { "sticky-error drain is bounded",
          case_sticky_error_drain_is_bounded }
    };

    return den_test_run("hal/panel",
                        cases, (int)(sizeof cases / sizeof cases[0]));
}
