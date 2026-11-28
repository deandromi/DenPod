/* render_album.c — the album screen as a type specimen.
 *
 * Roon's detail pages are almost all type: a small label, a title at display
 * size, the composer or artist under it, a line of metadata, then the works.
 * That is the same hierarchy §5.4 already pays for — the 34-pixel cut exists
 * for exactly this screen — so the specimen is the place to see whether the
 * scale holds together when the title is the biggest thing on the panel.
 *
 * It is a specimen and not the screen: no interaction, no library, no cover.
 * The screen belongs to the owner (§3.2), and what this shows is the type.
 */
#include <stdio.h>

#include "den_fb.h"
#include "den_ui_frame.h"
#include "den_ui_list.h"
#include "den_ui_type.h"
#include "ppm.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static const den_ui_list_item tracks[4] = {
    {"Jóga", "3:05"},
    {"Unravel", "3:21"},
    {"Bachelorette", "5:12"},
    {"All Neon Like", "3:53"}
};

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

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    char path[512];
    den_ui_list list;

    begin();

    /* The label, the title, the artist, the facts — Roon's order, §5.4's sizes. */
    (void)den_ui_type_draw_tracked(&frame, DEN_UI_META,
                                   (uint16_t)DEN_UI_MARGIN, 24, "ALBUM",
                                   DEN_UI_MUTED, 1u);
    (void)den_ui_type_draw(&frame, DEN_UI_DISPLAY, (uint16_t)DEN_UI_MARGIN,
                           76, "Homogenic", DEN_UI_INK);
    (void)den_ui_type_draw(&frame, DEN_UI_INFO, (uint16_t)DEN_UI_MARGIN, 98,
                           "Björk", DEN_UI_INK);
    (void)den_ui_type_draw(&frame, DEN_UI_META, (uint16_t)DEN_UI_MARGIN, 116,
                           "1997 · 9 tracks · 43:12", DEN_UI_MUTED);

    (void)den_ui_hairline(&frame, (uint16_t)DEN_UI_MARGIN, 132,
                          (uint16_t)DEN_UI_COLUMN);

    den_ui_list_init(&list, tracks, 4u);
    list.top = 136u;
    list.selection = (uint8_t)DEN_UI_SELECT_MARK;
    (void)den_ui_list_draw(&frame, &list);

    (void)snprintf(path, sizeof path, "%s/album.ppm", dir);
    if (den_test_ppm_write(path, pixels) != 0)
    {
        return 1;
    }
    return 0;
}
