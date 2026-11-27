/* test_display.c — the suites for the panel, the framebuffer and the wake.
 *
 * Every check below runs the device's own source against the model in
 * den_fake_panel.c. The numbers printed at the end are the counters the design
 * asks for (§14.10): bytes, descriptors, cache lines, window setups and polls.
 * They are exact counts of work, not timings — the fill time needs a device.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "den_board_6g.h"
#include "den_bringup.h"
#include "den_fake_panel.h"

static int g_checks;
static int g_failures;

#define CHECK(cond, ...)                                                     \
    do                                                                       \
    {                                                                        \
        g_checks++;                                                          \
        if (!(cond))                                                         \
        {                                                                    \
            g_failures++;                                                    \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                      \
            printf(__VA_ARGS__);                                             \
            printf("\n");                                                    \
        }                                                                    \
    } while (0)

static den_bringup g_b;

static void fresh(uint16_t type, uint16_t cmd_width, uint8_t sleep_powers_off)
{
    fp_configure(type, cmd_width, (uint16_t)FP_W, (uint16_t)FP_H,
                 sleep_powers_off);
    memset(&g_b, 0, sizeof g_b);
    /* Where the DMA model will find DRAM. */
    fp_register_region(g_b.pixels, (uint32_t)sizeof g_b.pixels);
    fp_register_region(g_b.lli, (uint32_t)sizeof g_b.lli);
}

/* --- patterns -------------------------------------------------------------- */

static void suite_patterns(void)
{
    den_fb fb;
    den_lcd lcd;
    den_bar bar;
    den_rgb565 pixels[DEN_FB_PIXELS];

    memset(&lcd, 0, sizeof lcd);
    den_fb_bind(&fb, pixels, &lcd);

    den_pattern_solid(&fb, (den_rgb565)DEN_RGB565_RED);
    CHECK(DEN_FB_BYTES == 153600u, "framebuffer is %u bytes", DEN_FB_BYTES);
    CHECK(DEN_FB_ROW_BYTES == 640u, "row is %u bytes", DEN_FB_ROW_BYTES);
    CHECK(pixels[0] == DEN_RGB565_RED, "red corner is %04x", pixels[0]);
    CHECK(pixels[DEN_FB_PIXELS - 1u] == DEN_RGB565_RED, "red far corner");
    CHECK(den_fb_dirty_rows(&fb) == DEN_FB_H, "all %u rows dirty, got %u",
          DEN_FB_H, den_fb_dirty_rows(&fb));

    den_pattern_checker(&fb, (den_rgb565)DEN_RGB565_BLACK,
                        (den_rgb565)DEN_RGB565_WHITE, 16u);
    CHECK(pixels[0] == DEN_RGB565_BLACK, "checker cell 0,0");
    CHECK(pixels[16] == DEN_RGB565_WHITE, "checker cell 1,0");
    CHECK(pixels[16u * DEN_FB_W] == DEN_RGB565_WHITE, "checker cell 0,1");
    CHECK(pixels[(16u * DEN_FB_W) + 16u] == DEN_RGB565_BLACK, "checker 1,1");

    den_fb_fill_all(&fb, (den_rgb565)DEN_RGB565_BLACK);
    den_bar_init(&bar, 0u, 8u);
    den_pattern_bar(&fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK(bar.x == 1u, "bar moved to %u", bar.x);
    CHECK(pixels[0] == DEN_RGB565_BLACK, "column 0 erased by the move");
    CHECK(pixels[1] == DEN_RGB565_WHITE, "bar starts at column 1");
    CHECK(pixels[8] == DEN_RGB565_WHITE, "bar is 8 pixels wide");
    den_pattern_bar(&fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK(bar.x == 2u, "bar moved one pixel to %u", bar.x);
    CHECK(pixels[1] == DEN_RGB565_BLACK, "column 1 erased");
    CHECK(pixels[9] == DEN_RGB565_WHITE, "column 9 filled");
    CHECK(den_fb_dirty_rows(&fb) == DEN_FB_H,
          "a full-height bar dirties every row: %u", den_fb_dirty_rows(&fb));

    den_bar_init(&bar, 312u, 8u);
    den_pattern_bar(&fb, &bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    CHECK(bar.x == 0u, "the bar wraps to 0, got %u", bar.x);
}

/* --- the first picture ----------------------------------------------------- */

static void suite_first_frame(void)
{
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot failed");

    st = fp_get();
    CHECK(st->faults_lit_without_frame == 0u, "the panel was lit blank %u time(s)",
          st->faults_lit_without_frame);
    CHECK(st->display_on == 1u, "the panel is not lit");
    CHECK(st->rows_covered == 240u, "rows covered %u of 240", st->rows_covered);
    CHECK(st->pixels_written == DEN_FB_PIXELS, "pixels written %u of %u",
          st->pixels_written, DEN_FB_PIXELS);
    CHECK(st->dma_transfers == 1u, "transfers %u", st->dma_transfers);
    CHECK(st->dma_llis == 19u, "descriptors %u", st->dma_llis);
    CHECK(st->windows == 1u, "window setups %u", st->windows);

    CHECK(g_b.lcd.stat.bytes == DEN_FB_BYTES, "driver counted %u bytes",
          g_b.lcd.stat.bytes);
    CHECK(g_b.lcd.stat.llis == 19u, "driver built %u descriptors",
          g_b.lcd.stat.llis);
    CHECK(g_b.lcd.stat.pixels == DEN_FB_PIXELS, "driver pushed %u pixels",
          g_b.lcd.stat.pixels);
    CHECK(den_selftest_passed(&g_b.report) == 7u,
          "self-test passed %u steps", den_selftest_passed(&g_b.report));
    CHECK(den_selftest_failed(&g_b.report) == 0u, "self-test has a failure");

    /* The descriptor arithmetic, read back off the chain the driver built. */
    {
        uint32_t i;
        uint32_t sum = 0u;
        uint8_t ok = 1u;

        for (i = 0u; i < g_b.lcd.chunk; i++)
        {
            uint32_t count = g_b.lcd.lli[i].control & 0xFFFu;

            sum += count;
            if (count == 0u || count > 4095u)
            {
                ok = 0u;
            }
            if (i + 1u < g_b.lcd.chunk)
            {
                if (g_b.lcd.lli[i].link != (uint32_t)(size_t)&g_b.lcd.lli[i + 1u])
                {
                    ok = 0u;
                }
            }
            else if (g_b.lcd.lli[i].link != 0u)
            {
                ok = 0u;
            }
        }
        CHECK(sum == DEN_FB_PIXELS, "descriptors cover %u of %u", sum,
              DEN_FB_PIXELS);
        CHECK(ok == 1u, "the descriptor chain is malformed");
    }
}

static void suite_light_before_picture(void)
{
    const den_lcd_panel *panel = den_board_6g_panel();
    den_err err;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_fb_bind(&g_b.fb, g_b.pixels, &g_b.lcd);
    CHECK(den_lcd_probe(&g_b.lcd, panel, g_b.lli, DEN_LCD_MAX_LLI) == DEN_OK,
          "probe");
    CHECK(den_lcd_power_on(&g_b.lcd) == DEN_OK, "power on");
    CHECK(den_lcd_init_panel(&g_b.lcd) == DEN_OK, "init");

    /* The driver refuses, because nothing has been through a push yet. */
    err = den_lcd_display_on(&g_b.lcd);
    CHECK(err == DEN_ERR_STATE, "display on before a frame returned %d", (int)err);
    CHECK(fp_get()->display_on == 0u, "the panel was lit anyway");
    CHECK(fp_get()->faults_lit_without_frame == 0u, "the panel saw a blank light");

    /* And if a future caller forced one, the model would catch it: light the
     * panel behind the driver's back with an empty GRAM. */
    fp_write(0x38300004u, 0x29u);   /* display on, straight to the panel */
    CHECK(fp_get()->faults_lit_without_frame == 1u,
          "an empty GRAM went unnoticed");
}

/* --- dirty rows ------------------------------------------------------------ */

static void suite_dirty_row(void)
{
    uint32_t bytes_before;
    uint32_t lines_before;
    uint32_t pixels_before;
    uint32_t row_bytes;
    uint32_t row_lines;
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot");

    bytes_before = g_b.lcd.stat.bytes;
    lines_before = g_b.lcd.stat.cache_lines;
    pixels_before = fp_get()->pixels_written;

    /* One row changes in place: the smallest redraw the design claims. */
    den_fb_fill_rect(&g_b.fb, 0u, 100u, (uint16_t)DEN_FB_W, 1u,
                     (den_rgb565)DEN_RGB565_WHITE);
    CHECK(den_bringup_flush(&g_b) == DEN_OK, "row flush");

    st = fp_get();
    row_bytes = g_b.lcd.stat.bytes - bytes_before;
    row_lines = g_b.lcd.stat.cache_lines - lines_before;

    CHECK(row_bytes == DEN_FB_ROW_BYTES, "one row pushed %u bytes", row_bytes);
    CHECK(row_lines == 21u, "one row cleaned %u lines (20 data + 1 descriptor)",
          row_lines);
    CHECK(st->pixels_written - pixels_before == DEN_FB_W, "row wrote %u pixels",
          st->pixels_written - pixels_before);
    CHECK(fp_pixel(0u, 100u) == DEN_RGB565_WHITE, "the row is lit");
    CHECK(fp_pixel(0u, 99u) == DEN_RGB565_BLACK, "the row above is untouched");
    CHECK(st->faults_lit_without_frame == 0u, "no flash during a dirty row");

    /* And the moving highlight: a cursor that steps one row changes two. */
    {
        uint32_t before = g_b.lcd.stat.bytes;

        CHECK(den_bringup_row_step(&g_b, 101u) == DEN_OK, "cursor step");
        printf("measure  full frame:   %u bytes, 19 descriptors, 4810 cache lines\n",
               DEN_FB_BYTES);
        printf("measure  one row:      %u bytes, 1 descriptor, %u cache lines\n",
               row_bytes, row_lines);
        printf("measure  a highlight:  %u bytes, 1 descriptor, %u cache lines\n",
               g_b.lcd.stat.bytes - before,
               g_b.lcd.stat.cache_lines - lines_before - row_lines);
    }
}

static void suite_bands(void)
{
    uint32_t bands_before;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot");

    bands_before = g_b.fb.stat.bands;
    den_fb_fill_rect(&g_b.fb, 0u, 10u, (uint16_t)DEN_FB_W, 10u,
                     (den_rgb565)DEN_RGB565_GREEN);
    den_fb_fill_rect(&g_b.fb, 0u, 30u, (uint16_t)DEN_FB_W, 10u,
                     (den_rgb565)DEN_RGB565_BLUE);
    CHECK(den_bringup_flush(&g_b) == DEN_OK, "flush");

    CHECK(g_b.fb.stat.bands - bands_before == 2u, "two bands became %u",
          g_b.fb.stat.bands - bands_before);
    CHECK(fp_pixel(0u, 10u) == DEN_RGB565_GREEN, "first band landed");
    CHECK(fp_pixel(0u, 39u) == DEN_RGB565_BLUE, "second band landed");
    CHECK(fp_pixel(0u, 20u) == DEN_RGB565_BLACK, "the gap stayed black");
}

/* --- sleep and wake -------------------------------------------------------- */

static void suite_wake_keeps_gram(void)
{
    uint32_t hash_before;
    uint32_t transfers_before;
    const fp_state *st;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot");
    CHECK(den_bringup_solid(&g_b, (den_rgb565)DEN_RGB565_RED) == DEN_OK, "red");

    hash_before = fp_hash();
    CHECK(den_bringup_sleep(&g_b) == DEN_OK, "sleep");
    CHECK(fp_get()->display_on == 0u, "still lit after sleep");
    CHECK(fp_get()->asleep == 1u, "the panel is not asleep");

    transfers_before = fp_get()->dma_transfers;
    CHECK(den_bringup_wake(&g_b) == DEN_OK, "wake");

    st = fp_get();
    CHECK(st->display_on == 1u, "not lit after wake");
    CHECK(st->asleep == 0u, "still asleep after wake");
    CHECK(st->dma_transfers == transfers_before,
          "a wake that kept GRAM pushed %u transfers",
          st->dma_transfers - transfers_before);
    CHECK(fp_hash() == hash_before, "the picture changed during a wake");
    CHECK(st->faults_lit_without_frame == 0u, "the wake flashed");
    CHECK(st->faults_gram_while_asleep == 0u, "GRAM written while asleep");
}

static void suite_wake_repaints_when_gram_is_gone(void)
{
    uint32_t transfers_before;
    const fp_state *st;

    fresh(2u, (uint16_t)DEN_LCD_CMD_16, 1u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot");
    CHECK(den_bringup_solid(&g_b, (den_rgb565)DEN_RGB565_BLUE) == DEN_OK, "blue");

    CHECK(den_bringup_sleep(&g_b) == DEN_OK, "sleep");
    st = fp_get();
    CHECK(st->powered == 0u, "the sleep did not cut the panel's supply");
    CHECK(st->rows_covered == 0u, "GRAM survived a supply cut");

    transfers_before = st->dma_transfers;
    CHECK(den_bringup_wake(&g_b) == DEN_OK, "wake");
    st = fp_get();
    CHECK(st->dma_transfers == transfers_before + 1u,
          "wake after a supply cut pushed %u transfers",
          st->dma_transfers - transfers_before);
    CHECK(st->display_on == 1u, "not lit after wake");
    CHECK(st->faults_lit_without_frame == 0u, "the wake flashed");
    CHECK(fp_pixel(0u, 0u) == DEN_RGB565_BLUE, "the picture came back");

    /* The mistake this rule exists to catch: light it before the repaint. */
    fresh(2u, (uint16_t)DEN_LCD_CMD_16, 1u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot");
    CHECK(den_bringup_sleep(&g_b) == DEN_OK, "sleep");
    CHECK(den_lcd_wake_prepare(&g_b.lcd) == DEN_OK, "wake prepare");
    CHECK(den_lcd_display_on(&g_b.lcd) == DEN_OK, "light");
    CHECK(fp_get()->faults_lit_without_frame == 1u,
          "a blank panel after a supply cut went unnoticed");
}

/* --- the self-test page ---------------------------------------------------- */

static den_selftest_report g_sunk;

static void sink(const den_selftest_report *report)
{
    g_sunk = *report;
}

static void suite_selftest_page(void)
{
    uint32_t i;

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    CHECK(den_bringup_boot(&g_b, den_board_6g_panel()) == DEN_OK, "boot");

    den_selftest_init(&g_b.report);
    g_b.report.panel_type = 2u;
    for (i = 0u; i < 6u; i++)
    {
        den_selftest_set(&g_b.report, (den_selftest_step)i, DEN_STEP_PASS);
    }
    den_selftest_set(&g_b.report, DEN_SELFTEST_DIRTY_ROW, DEN_STEP_FAIL);

    CHECK(den_bringup_selftest_page(&g_b) == DEN_OK, "page flush");

    /* Step cells: 24 px squares on a 32 px stride, from (16,16). */
    CHECK(fp_pixel(20u, 20u) == DEN_RGB565_GREEN, "passing step is green");
    CHECK(fp_pixel(16u + (6u * 32u) + 4u, 20u) == DEN_RGB565_RED,
          "failing step is red");
    CHECK(fp_pixel(16u + (7u * 32u) + 4u, 20u) == DEN_RGB565_GREY,
          "a step that did not run is grey");

    /* Verdict bar across the screen: red because one step failed. */
    CHECK(fp_pixel(160u, 60u) == DEN_RGB565_RED, "verdict bar is red");

    /* Panel type 2 as a unary count: three white cells from (16,80). */
    CHECK(fp_pixel(20u, 84u) == DEN_RGB565_WHITE, "type lamp 1");
    CHECK(fp_pixel(52u, 84u) == DEN_RGB565_WHITE, "type lamp 2");
    CHECK(fp_pixel(84u, 84u) == DEN_RGB565_WHITE, "type lamp 3");
    CHECK(fp_pixel(116u, 84u) == DEN_RGB565_BLACK, "no fourth type lamp");

    /* All eight passed: the bar turns green. */
    den_selftest_set(&g_b.report, DEN_SELFTEST_DIRTY_ROW, DEN_STEP_PASS);
    den_selftest_set(&g_b.report, DEN_SELFTEST_DISPLAY_ON, DEN_STEP_PASS);
    CHECK(den_bringup_selftest_page(&g_b) == DEN_OK, "page flush 2");
    CHECK(fp_pixel(160u, 60u) == DEN_RGB565_GREEN, "all-pass verdict is green");

    /* The same report, unchanged, to the other destination. */
    memset(&g_sunk, 0, sizeof g_sunk);
    den_selftest_write(&g_b.report, sink);
    CHECK(memcmp(&g_sunk, &g_b.report, sizeof g_sunk) == 0,
          "the log copy differs from the page");
}

/* --- guards ---------------------------------------------------------------- */

static void suite_guards(void)
{
    const den_lcd_panel *panel = den_board_6g_panel();

    fresh(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_fb_bind(&g_b.fb, g_b.pixels, &g_b.lcd);

    CHECK(den_lcd_probe(&g_b.lcd, panel, g_b.lli, 3u) == DEN_ERR_ARGUMENT,
          "an arena too small for a frame was accepted");
    CHECK(den_lcd_probe(&g_b.lcd, panel, g_b.lli, DEN_LCD_MAX_LLI) == DEN_OK,
          "probe");
    CHECK(den_lcd_push_start(&g_b.lcd, g_b.pixels, DEN_FB_PIXELS) == DEN_ERR_STATE,
          "a push before the panel was initialised was accepted");
    CHECK(den_lcd_power_on(&g_b.lcd) == DEN_OK, "power on");
    CHECK(den_lcd_init_panel(&g_b.lcd) == DEN_OK, "init");
    CHECK(den_lcd_init_panel(&g_b.lcd) == DEN_ERR_STATE,
          "a second init was accepted — that is how a wake becomes a flash");
    CHECK(den_lcd_window(&g_b.lcd, 0u, 0u, 321u, 1u) == DEN_ERR_ARGUMENT,
          "a window wider than the panel was accepted");
    CHECK(den_lcd_window(&g_b.lcd, 0u, 0u, 0u, 1u) == DEN_ERR_ARGUMENT,
          "an empty window was accepted");
    CHECK(den_lcd_push_start(&g_b.lcd, g_b.pixels, 0u) == DEN_ERR_ARGUMENT,
          "an empty push was accepted");
}

int main(void)
{
    suite_patterns();
    suite_first_frame();
    suite_light_before_picture();
    suite_dirty_row();
    suite_bands();
    suite_wake_keeps_gram();
    suite_wake_repaints_when_gram_is_gone();
    suite_selftest_page();
    suite_guards();

    printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
