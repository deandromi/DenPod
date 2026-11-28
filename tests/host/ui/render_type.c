/* render_type.c — the type specimen: the five sizes §5.4 names, on §5.6's
 * ground, at the panel's own 5-6-5 values.
 *
 * This is a specimen and not a screen (§3.2). The strings are chosen to stress
 * the atlas — Björk's ö, Guns N' Roses' apostrophe, AC/DC's slash, Ágætis
 * byrjun's æ and ð — because a typeface that cannot set a real library is a
 * typeface that will be discovered in the firmware instead of here.
 *
 * The list sheet puts the 17-pixel name and the 11-pixel meta on one baseline
 * in §5.4's 296-pixel column, with the selection inverted exactly as §5.4 says
 * a selection is: the whole row. The display sheet is the other end of the
 * scale, alone, because 34 pixels of Playfair black is a picture and not a
 * measurement.
 */
#include <stdio.h>

#include "den_fb.h"
#include "den_ui_frame.h"
#include "den_ui_type.h"
#include "ppm.h"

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
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
}

static void left_text(den_ui_style style, uint16_t x, int16_t baseline,
                      const char *text, den_ui_role role)
{
    (void)den_ui_type_draw(&frame, style, x, baseline, text, role);
}

static void right_text(den_ui_style style, uint16_t right, int16_t baseline,
                       const char *text, den_ui_role role)
{
    const uint32_t width = den_ui_type_width(style, text);
    const uint32_t x = ((uint32_t)right > width) ? ((uint32_t)right - width) : 0u;

    (void)den_ui_type_draw(&frame, style, (uint16_t)x, baseline, text, role);
}

static void centre_text(den_ui_style style, int16_t baseline, const char *text,
                        den_ui_role role)
{
    const uint32_t width = den_ui_type_width(style, text);
    const uint32_t x = ((uint32_t)DEN_FB_W > width)
                           ? (((uint32_t)DEN_FB_W - width) >> 1)
                           : 0u;

    (void)den_ui_type_draw(&frame, style, (uint16_t)x, baseline, text, role);
}

/* The list sheet has one open question in it, and it is the owner's: §5.4
 * spends 32 of the 240 pixels on "the margins and the eyebrow" and does not say
 * which part is which. Two readings, both arithmetically exact:
 *
 *   a  eyebrow in the top margin, rows from 12, the block's rule at 220 and 20
 *      pixels left below it — where a ninth row would be cut, the scroll cue.
 *   b  margin 12 plus a 20-pixel eyebrow band, rows from 32 to the bottom edge,
 *      no rule because the block runs off the screen.
 *
 * Rendering both is not a design decision; it is the question asked in the only
 * form that can be answered (§3.2).
 */
static void sheet_list(uint16_t top, int16_t eyebrow, uint8_t rule,
                       const char *name)
{
    static const char *const names[8] = {
        "Björk · Homogenic",
        "Guns N' Roses",
        "AC/DC · Back in Black",
        "Sigur Rós · Ágætis byrjun",
        "Motörhead · Ace of Spades",
        "Mötley Crüe · Dr. Feelgood",
        "Jóga",
        "Sinéad O'Connor"
    };
    static const char *const times[8] = {
        "4:07", "5:12", "4:15", "7:32", "2:48", "4:50", "3:05", "5:33"
    };
    const uint16_t column_right = (uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN);
    uint32_t row;

    begin();
    left_text(DEN_UI_META, (uint16_t)DEN_UI_MARGIN, eyebrow, "ALBUMS",
              DEN_UI_MUTED);

    for (row = 0u; row < 8u; row++)
    {
        const uint16_t row_top = den_ui_row_top(top, row);
        const int16_t baseline = (int16_t)(row_top + 18u);
        const uint8_t selected = (uint8_t)(row == 2u);
        den_ui_role ink = selected ? DEN_UI_GROUND : DEN_UI_INK;
        den_ui_role meta = selected ? DEN_UI_GROUND : DEN_UI_MUTED;

        if (selected != 0u)
        {
            den_ui_rect band;

            band.x = (uint16_t)DEN_UI_MARGIN;
            band.y = row_top;
            band.w = (uint16_t)DEN_UI_COLUMN;
            band.h = (uint16_t)DEN_UI_ROW;
            (void)den_ui_fill(&frame, band, DEN_UI_INK);
        }
        left_text(DEN_UI_NAME, (uint16_t)DEN_UI_MARGIN, baseline, names[row],
                  ink);
        right_text(DEN_UI_META, column_right, baseline, times[row], meta);
    }

    if (rule != 0u)
    {
        (void)den_ui_hairline(&frame, (uint16_t)DEN_UI_MARGIN,
                              (uint16_t)(top + DEN_UI_BLOCK_H),
                              (uint16_t)DEN_UI_COLUMN);
    }
    (void)name;
}

static void sheet_display(void)
{
    begin();
    centre_text(DEN_UI_DISPLAY, 118, "Homogenic", DEN_UI_INK);
    centre_text(DEN_UI_META, 138, "BJÖRK · 1997", DEN_UI_MUTED);
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    char path[512];

    sheet_list((uint16_t)DEN_UI_MARGIN, 10, 1u, "a");
    (void)snprintf(path, sizeof path, "%s/type-list-a.ppm", dir);
    if (den_test_ppm_write(path, pixels) != 0)
    {
        return 1;
    }

    sheet_list(32u, 24, 0u, "b");
    (void)snprintf(path, sizeof path, "%s/type-list-b.ppm", dir);
    if (den_test_ppm_write(path, pixels) != 0)
    {
        return 1;
    }

    sheet_display();
    (void)snprintf(path, sizeof path, "%s/type-display.ppm", dir);
    if (den_test_ppm_write(path, pixels) != 0)
    {
        return 1;
    }
    return 0;
}
