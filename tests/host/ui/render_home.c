/* render_home.c — §4.1's root, and the evidence for the two questions the owner
 * asked on 2026-11-28.
 *
 * The first is the ground. §5.6's beige read as off-white rather than as white;
 * this sheet draws the same screen in the four near-whites a 5-6-5 panel can
 * actually make, so the choice is between pixels and not between hex values.
 *
 * The second is what the root could carry without becoming a dashboard. Two
 * candidates, both of them information rather than chrome:
 *
 *   counts   each section's size, right-aligned on the meta line the list
 *            already has. The screen stops being a menu and becomes a library.
 *   playing  the same right-aligned line in the header, on the wordmark's
 *            baseline, carrying what is playing. No row is spent and §5.6's
 *            "accent once per screen" is kept, because this line is muted.
 *
 * A cover on the root is not drawn: §5's one object at a time rules it out for
 * a screen whose eight rows are sections rather than albums, and a placeholder
 * square would be evidence of nothing.
 *
 * The accent values come from den_ui_frame.h's table, not from literals here:
 * the owner asked that every accent stay available for a future setting, and a
 * second copy in a renderer is exactly the drift §3.1.2 refuses.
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

/* The frame stores the address of the palette, so it may not be a local that
 * dies when a drawing helper returns. One palette for the life of the sheet. */
static den_ui_palette palette;

static const den_ui_list_item root_counts[8] = {
    {"Albums", "87"},
    {"Artists", "41"},
    {"Playlists", "12"},
    {"Podcasts", "3"},
    {"Audiobooks", "6"},
    {"Recently added", "24"},
    {"Sleep timer", "Off"},
    {"Settings", NULL}
};

static const den_ui_list_item root_plain[8] = {
    {"Albums", NULL},
    {"Artists", NULL},
    {"Playlists", NULL},
    {"Podcasts", NULL},
    {"Audiobooks", NULL},
    {"Recently added", NULL},
    {"Sleep timer", NULL},
    {"Settings", NULL}
};

typedef struct sheet
{
    const char *name;
    den_rgb565 ground;  /* 0 means §5.6's proposed ground */
    den_ui_accent accent;
    uint8_t header;     /* the wordmark and the one rule */
    uint8_t counts;     /* the right-hand meta line on every row */
    const char *status; /* the header's right-hand line, or NULL */
} sheet;

static void begin(den_rgb565 ground, den_ui_accent accent)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    (void)den_ui_frame_palette_accent(&palette, accent);
    if (ground != 0u)
    {
        palette.rgb[DEN_UI_GROUND] = ground;
    }
    den_ui_frame_set_palette(&frame, &palette);
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
}

static void home(const sheet *s, const char *dir)
{
    den_ui_list list;
    char path[512];

    begin(s->ground, s->accent);

    if (s->header != 0u)
    {
        const uint16_t right = (uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN);

        /* The wordmark, not a page title: it is the same size as the rows and
         * tracked a pixel, the way Roon's own name sits at the top of its
         * sidebar. The rule under it is §5.4's one rule, doing structural work
         * rather than decorating. */
        (void)den_ui_type_draw_tracked(&frame, DEN_UI_NAME,
                                       (uint16_t)DEN_UI_MARGIN, 24, "DenPod",
                                       DEN_UI_MUTED, 1u);
        if (s->status != NULL)
        {
            const uint32_t width = den_ui_type_width(DEN_UI_META, s->status);

            (void)den_ui_type_draw(&frame, DEN_UI_META,
                                   (uint16_t)(right - width), 24, s->status,
                                   DEN_UI_MUTED);
        }
        (void)den_ui_hairline(&frame, (uint16_t)DEN_UI_MARGIN, 31,
                              (uint16_t)DEN_UI_COLUMN);
    }

    den_ui_list_init(&list, (s->counts != 0u) ? root_counts : root_plain, 8u);
    list.top = (s->header != 0u) ? 32u : 16u;
    list.selection = (uint8_t)DEN_UI_SELECT_MARK;
    den_ui_list_select(&list, 2u);
    (void)den_ui_list_draw(&frame, &list);

    (void)snprintf(path, sizeof path, "%s/%s.ppm", dir, s->name);
    if (den_test_ppm_write(path, pixels) != 0)
    {
        return;
    }
}

int main(int argc, char **argv)
{
    /* §5.6's five accents, at the proposed ground. The first is the default. */
    static const sheet accents[5] = {
        {"home-terracotta", 0u, DEN_UI_ACCENT_TERRACOTTA, 1u, 0u, NULL},
        {"home-blue", 0u, DEN_UI_ACCENT_BLUE, 1u, 0u, NULL},
        {"home-green", 0u, DEN_UI_ACCENT_GREEN, 1u, 0u, NULL},
        {"home-red", 0u, DEN_UI_ACCENT_RED, 1u, 0u, NULL},
        {"home-indigo", 0u, DEN_UI_ACCENT_INDIGO, 1u, 0u, NULL}
    };

    /* What 5-6-5 can make around white. The values are the expanded panel
     * colours, not the source hex: these are the pixels the owner would see.
     *   beige    (239,239,231)  refused: not white
     *   soft     (247,247,239)  refused: still off-white
     *   neutral  (247,247,247)  refused: grey-white
     *   warm     (255,251,247)  refused on 2026-11-28: not white enough
     * The chosen ground is (255,255,255), which is home-terracotta above and
     * also home-ground-pure below: the panel's last step, neutral rather than
     * cold. */
    static const sheet grounds[4] = {
        {"home-ground-beige", 0xEF7Cu, DEN_UI_ACCENT_TERRACOTTA, 1u, 0u, NULL},
        {"home-ground-soft", 0xF7BDu, DEN_UI_ACCENT_TERRACOTTA, 1u, 0u, NULL},
        {"home-ground-neutral", 0xF7BEu, DEN_UI_ACCENT_TERRACOTTA, 1u, 0u, NULL},
        {"home-ground-pure", 0xFFFFu, DEN_UI_ACCENT_TERRACOTTA, 1u, 0u, NULL}
    };

    /* The two additions, each against the screen as it stands. */
    static const sheet additions[3] = {
        {"home-plain", 0u, DEN_UI_ACCENT_TERRACOTTA, 0u, 0u, NULL},
        {"home-counts", 0u, DEN_UI_ACCENT_TERRACOTTA, 1u, 1u, NULL},
        {"home-playing", 0u, DEN_UI_ACCENT_TERRACOTTA, 1u, 1u,
         "So What \xC2\xB7 Miles Davis"}
    };

    const char *dir = (argc > 1) ? argv[1] : ".";
    uint32_t i;

    for (i = 0u; i < 5u; i++)
    {
        home(&accents[i], dir);
    }
    for (i = 0u; i < 4u; i++)
    {
        home(&grounds[i], dir);
    }
    for (i = 0u; i < 3u; i++)
    {
        home(&additions[i], dir);
    }
    return 0;
}
