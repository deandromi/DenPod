/* SPDX-License-Identifier: GPL-2.0-or-later */
/* render_patterns.c — renders this session's patterns to PPM files.
 *
 * Not evidence that anything runs (§14.12: a screenshot is not evidence). It is
 * how a person checks that the page a panel would show is the page that was
 * intended, without a device and without a font.
 */
#include <stdio.h>
#include <string.h>

#include "den_board_6g.h"
#include "den_bringup.h"
#include "den_fake_panel.h"

static den_bringup g_b;

static void prepare(uint16_t type, uint16_t cmd_width, uint8_t powers_off)
{
    memset(&g_b, 0, sizeof g_b);
    fp_configure(type, cmd_width, (uint16_t)FP_W, (uint16_t)FP_H, powers_off);
    fp_register_region(g_b.pixels, (uint32_t)sizeof g_b.pixels);
    fp_register_region(g_b.lli, (uint32_t)sizeof g_b.lli);
}

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    uint32_t y;
    uint32_t x;

    if (f == NULL)
    {
        printf("cannot write %s\n", path);
        return;
    }
    fprintf(f, "P6\n%u %u\n255\n", DEN_FB_W, DEN_FB_H);
    for (y = 0u; y < DEN_FB_H; y++)
    {
        for (x = 0u; x < DEN_FB_W; x++)
        {
            den_rgb565 p = g_b.pixels[(y * DEN_FB_W) + x];
            unsigned char rgb[3];

            rgb[0] = (unsigned char)(((p >> 11) & 0x1Fu) * 255u / 31u);
            rgb[1] = (unsigned char)(((p >> 5) & 0x3Fu) * 255u / 63u);
            rgb[2] = (unsigned char)((p & 0x1Fu) * 255u / 31u);
            fwrite(rgb, 1u, 3u, f);
        }
    }
    fclose(f);
}

static void render_solid(const char *path, den_rgb565 colour)
{
    prepare(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    if (den_bringup_boot(&g_b, den_board_6g_panel(), NULL) != DEN_OK)
    {
        printf("boot failed\n");
        return;
    }
    den_pattern_solid(&g_b.fb, colour);
    write_ppm(path);
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    char path[512];
    uint32_t i;

    render_solid(strcat(strcpy(path, dir), "/pattern-red.ppm"),
                 (den_rgb565)DEN_RGB565_RED);
    render_solid(strcat(strcpy(path, dir), "/pattern-green.ppm"),
                 (den_rgb565)DEN_RGB565_GREEN);
    render_solid(strcat(strcpy(path, dir), "/pattern-blue.ppm"),
                 (den_rgb565)DEN_RGB565_BLUE);

    prepare(0u, (uint16_t)DEN_LCD_CMD_8, 0u);
    den_bringup_boot(&g_b, den_board_6g_panel(), NULL);
    den_pattern_checker(&g_b.fb, (den_rgb565)DEN_RGB565_BLACK,
                        (den_rgb565)DEN_RGB565_WHITE, 16u);
    write_ppm(strcat(strcpy(path, dir), "/pattern-checker.ppm"));

    den_pattern_bar(&g_b.fb, &g_b.bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    write_ppm(strcat(strcpy(path, dir), "/pattern-bar.ppm"));

    /* A page where everything worked, and one where the seventh step did not:
     * the two states a person has to be able to tell apart across a room. */
    den_selftest_init(&g_b.report);
    g_b.report.panel_type = 2u;
    for (i = 0u; i < DEN_SELFTEST_STEPS; i++)
    {
        den_selftest_set(&g_b.report, (den_selftest_step)i, DEN_STEP_PASS);
    }
    den_selftest_page(&g_b.fb, &g_b.report);
    write_ppm(strcat(strcpy(path, dir), "/selftest-all-pass.ppm"));

    den_selftest_set(&g_b.report, DEN_SELFTEST_DIRTY_ROW, DEN_STEP_FAIL);
    den_selftest_page(&g_b.fb, &g_b.report);
    write_ppm(strcat(strcpy(path, dir), "/selftest-one-fail.ppm"));

    printf("rendered into %s\n", dir);
    return 0;
}
