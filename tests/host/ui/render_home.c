/* render_home.c — §4.1's root, in the owner's colours.
 *
 * The home screen is the one screen the design already describes completely:
 * eight rows, no times, no labels, no covers. That makes it the first screen
 * that can be set without a single character of the sans, which is what the
 * owner asked for — and at this size the serif is doing all the work anyway.
 *
 * Two compositions, because the 32 pixels §5.4 leaves above the list can be
 * spent two ways:
 *
 *   header   the wordmark in the serif, a rule, and the eight rows from 32 to
 *            the bottom edge — the shape Roon gives its sidebar.
 *   plain    no header at all: eight rows between 16-pixel margins, which is
 *            the only arrangement that is symmetric at 240 pixels.
 *
 * The colours are the four §5.3 already gave the room (the only colours in the
 * document that are the owner's) plus the proposed accent, so the study is a
 * choice between values that already exist rather than a new palette.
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

static const den_ui_list_item root_items[8] = {
    {"Albums", NULL},
    {"Artists", NULL},
    {"Playlists", NULL},
    {"Podcasts", NULL},
    {"Audiobooks", NULL},
    {"Recently added", NULL},
    {"Sleep timer", NULL},
    {"Settings", NULL}
};

static void begin(den_rgb565 accent)
{
    uint32_t i;
    den_ui_palette palette;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    den_ui_frame_palette(&palette);
    if (accent != 0u)
    {
        palette.rgb[DEN_UI_ACCENT] = accent;
    }
    den_ui_frame_set_palette(&frame, &palette);
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
}

static void home(int header, den_ui_role wordmark, den_rgb565 accent,
                 const char *name, const char *dir)
{
    den_ui_list list;
    char path[512];

    begin(accent);

    if (header != 0)
    {
        /* The wordmark, not a page title: it is the same size as the rows and
         * tracked a pixel, the way Roon's own name sits at the top of its
         * sidebar. The rule under it is §5.4's one rule, doing structural work
         * rather than decorating. */
        (void)den_ui_type_draw_tracked(&frame, DEN_UI_NAME,
                                       (uint16_t)DEN_UI_MARGIN, 24, "DenPod",
                                       wordmark, 1u);
        (void)den_ui_hairline(&frame, (uint16_t)DEN_UI_MARGIN, 31,
                              (uint16_t)DEN_UI_COLUMN);
    }

    den_ui_list_init(&list, root_items, 8u);
    list.top = (header != 0) ? 32u : 16u;
    den_ui_list_select(&list, 2u);
    (void)den_ui_list_draw(&frame, &list);

    (void)snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    if (den_test_ppm_write(path, pixels) != 0)
    {
        return;
    }
}

int main(int argc, char **argv)
{
    static const struct
    {
        const char *name;
        den_rgb565 accent;
    } colours[6] = {
        {"home-terracotta", 0xB2A5u}, /* §5.6's proposed accent */
        {"home-blue", 0x3378u},       /* §5.3's error room */
        {"home-green", 0x4469u},      /* §5.3's syncing room */
        {"home-red", 0xC1C6u},        /* §5.3's empty room */
        {"home-indigo", 0x4A1Fu},     /* Roon's own accent, on a mark */
        {"home-plain", 0xB2A5u}       /* no header, 16-pixel margins */
    };
    const char *dir = (argc > 1) ? argv[1] : ".";
    uint32_t i;

    for (i = 0u; i < 6u; i++)
    {
        /* Every sheet but the last carries the wordmark; it is muted so that it
         * reads as the screen's name and not as a ninth row. */
        home((i == 5u) ? 0 : 1, DEN_UI_MUTED, colours[i].accent,
             colours[i].name, dir);
    }
    return 0;
}
