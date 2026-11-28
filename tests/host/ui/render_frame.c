/* render_frame.c — two diagnostic sheets, written as PPM.
 *
 * This is a test pattern, not a screen (§3.2). Nothing here is a design: the
 * sheets exist so that §5.4's arithmetic can be looked at instead of trusted,
 * and so that the palette of §5.6 can be seen on the panel's own 5-6-5 values
 * rather than on a mockup's.
 *
 *   grid   the 4 px base grid, and the 12 px margin that makes the 296 px
 *          column. If the grid is off by a pixel, this sheet shows it.
 *   rows   eight 26 px rows from a 12 px top margin, and the ninth cut by the
 *          bottom edge — the scroll cue of §5.4, which is a feature and
 *          therefore worth a picture.
 *
 * The PPM is P6 with the 5-6-5 bits replicated to eight, which is what the panel
 * does with them; a PNG is a viewer's business and `make ui-render` asks sips.
 */
#include <stdio.h>

#include "den_fb.h"
#include "den_ui_frame.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static void begin(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static void sheet_grid(void)
{
    uint16_t v;

    begin();
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    for (v = 0u; v < DEN_FB_W; v = (uint16_t)(v + DEN_UI_GRID))
    {
        (void)den_ui_fill(&frame,
                          (den_ui_rect){v, 0u, 1u, (uint16_t)DEN_FB_H},
                          DEN_UI_HAIRLINE_ROLE);
    }
    for (v = 0u; v < DEN_FB_H; v = (uint16_t)(v + DEN_UI_GRID))
    {
        (void)den_ui_fill(&frame,
                          (den_ui_rect){0u, v, (uint16_t)DEN_FB_W, 1u},
                          DEN_UI_HAIRLINE_ROLE);
    }
    /* The column: 12 px in, 296 px wide, so its last pixel is 307. */
    (void)den_ui_fill(&frame,
                      (den_ui_rect){(uint16_t)(DEN_UI_MARGIN - 1u), 0u, 1u,
                                    (uint16_t)DEN_FB_H},
                      DEN_UI_MUTED);
    (void)den_ui_fill(&frame,
                      (den_ui_rect){(uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN),
                                    0u, 1u, (uint16_t)DEN_FB_H},
                      DEN_UI_MUTED);
}

static void sheet_rows(void)
{
    uint32_t row;

    begin();
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    for (row = 0u; row < (uint32_t)DEN_UI_ROWS; row++)
    {
        den_ui_rect band;

        band.x = (uint16_t)DEN_UI_MARGIN;
        band.y = den_ui_row_top((uint16_t)DEN_UI_MARGIN, row);
        band.w = (uint16_t)DEN_UI_COLUMN;
        band.h = den_ui_row_visible((uint16_t)DEN_UI_MARGIN, row, 0u,
                                    (uint16_t)DEN_FB_H);
        if ((row & 1u) == 0u)
        {
            (void)den_ui_fill(&frame, band, DEN_UI_HAIRLINE_ROLE);
        }
    }

    /* The ninth row, cut by the bottom edge: the cue, in a role borrowed for a
     * test pattern. */
    {
        uint16_t top = den_ui_row_top((uint16_t)DEN_UI_MARGIN, DEN_UI_ROWS);
        uint16_t visible = den_ui_row_visible((uint16_t)DEN_UI_MARGIN,
                                              DEN_UI_ROWS, 0u,
                                              (uint16_t)DEN_FB_H);

        if (visible != 0u)
        {
            den_ui_rect cut;

            cut.x = (uint16_t)DEN_UI_MARGIN;
            cut.y = top;
            cut.w = (uint16_t)DEN_UI_COLUMN;
            cut.h = visible;
            (void)den_ui_fill(&frame, cut, DEN_UI_MUTED);
        }
    }

    /* §5.4's one hairline: under the block, never between rows. The block's
     * last pixel is MARGIN + BLOCK_H - 1, so the rule sits on the first pixel
     * after it. */
    (void)den_ui_hairline(&frame, (uint16_t)DEN_UI_MARGIN,
                          (uint16_t)(DEN_UI_MARGIN + DEN_UI_BLOCK_H),
                          (uint16_t)DEN_UI_COLUMN);
}

static int write_ppm(const char *path)
{
    FILE *out;
    uint32_t i;

    out = fopen(path, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "render_frame: cannot write %s\n", path);
        return 1;
    }
    (void)fprintf(out, "P6\n%u %u\n255\n", (unsigned)DEN_FB_W,
                  (unsigned)DEN_FB_H);
    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        den_rgb565 v = pixels[i];
        unsigned char rgb[3];

        rgb[0] = (unsigned char)((((v >> 11) & 0x1Fu) * 255u) / 31u);
        rgb[1] = (unsigned char)((((v >> 5) & 0x3Fu) * 255u) / 63u);
        rgb[2] = (unsigned char)(((v & 0x1Fu) * 255u) / 31u);
        (void)fwrite(rgb, 1u, 3u, out);
    }
    if (fclose(out) != 0)
    {
        fprintf(stderr, "render_frame: cannot close %s\n", path);
        return 1;
    }
    printf("%s\n", path);
    return 0;
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    char path[512];

    sheet_grid();
    (void)snprintf(path, sizeof path, "%s/frame-grid.ppm", dir);
    if (write_ppm(path) != 0)
    {
        return 1;
    }

    sheet_rows();
    (void)snprintf(path, sizeof path, "%s/frame-rows.ppm", dir);
    if (write_ppm(path) != 0)
    {
        return 1;
    }
    return 0;
}
