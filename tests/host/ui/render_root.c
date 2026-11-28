/* render_root.c — Grow and Selected cover, refined to the pixel.
 *
 * These are the two root variants the owner asked to take further. Both keep
 * §5.4's screen: the white ground, the 12-pixel margin, the 296-pixel column,
 * Playfair 17 at a 26-pixel row, the mark on the selected row and the
 * now-playing line on the wordmark's baseline. They differ in where the selected
 * row's object lives.
 *
 *   Grow            the selected row is 40 pixels: the title keeps its baseline,
 *                   a 24x24 cover sits at the right of the title line and one
 *                   11-pixel line sits under the title. The rows below shift by
 *                   14, and the last row keeps 12 visible — a real half-row cue
 *                   without taking the first row's air above the rule.
 *
 *   Selected cover  one 92x92 object in a right-hand column at x=216. The list
 *                   keeps its full width because the longest root label,
 *                   "Recently added", ends at 124. The object is centred on the
 *                   selected row, snapped to the 4-pixel grid, and clamped to
 *                   the list's band (32..148), so it never leaves the screen.
 *
 * The edge cases are frames too: the first row, the last row and the longest
 * title. A cover is a flat placeholder, not album art: the study is about where
 * the object sits, not what it shows.
 *
 * Every number here is §5.4's or derived from it; the renderer is a study and
 * not a screen, so it draws the rows itself rather than extending the list API.
 */
#include <stdio.h>

#include "den_fb.h"
#include "den_ui_frame.h"
#include "den_ui_type.h"
#include "ppm.h"

#define TOP 32u
#define ROW 26u
#define GROW 40u
#define MARGIN 12u
#define COLUMN 296u
#define RIGHT (MARGIN + COLUMN)
#define OBJECT_X 216u
#define OBJECT_SIZE 92u
#define THUMB 24u
#define THUMB_X (RIGHT - THUMB)

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

/* A cover is a placeholder; the two tones are neutral and never the accent. */
#define COVER_LIGHT 0xDE98u /* the hairline role's value */
#define COVER_DARK 0xC5F5u  /* a mid beige, not a palette role */

static const char *const titles[8] = {
    "Albums", "Artists", "Playlists", "Podcasts",
    "Audiobooks", "Recently added", "Sleep timer", "Settings"
};

typedef enum
{
    COVER_NONE = 0,
    COVER_MOSAIC,
    COVER_SINGLE
} cover_kind;

static void begin(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    (void)den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_TERRACOTTA);
    den_ui_frame_set_palette(&frame, &palette);
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
}

static void header(void)
{
    const char *status = "So What \xC2\xB7 Miles Davis";
    const uint32_t width = den_ui_type_width(DEN_UI_META, status);

    (void)den_ui_type_draw_tracked(&frame, DEN_UI_NAME, MARGIN, 24, "DenPod",
                                   DEN_UI_MUTED, 1u);
    (void)den_ui_type_draw(&frame, DEN_UI_META,
                           (uint16_t)(RIGHT - width), 24, status,
                           DEN_UI_MUTED);
    (void)den_ui_hairline(&frame, MARGIN, 31, COLUMN);
}

/* A flat placeholder. Mosaic is the playlist shape; single is one album. */
static void cover(uint16_t x, uint16_t y, uint16_t size, cover_kind kind)
{
    const uint16_t half = (uint16_t)(size / 2u);

    den_fb_fill_rect(&fb, x, y, size, size, COVER_LIGHT);
    if (kind == COVER_MOSAIC)
    {
        den_fb_fill_rect(&fb, (uint16_t)(x + half), y, half, half, COVER_DARK);
        den_fb_fill_rect(&fb, x, (uint16_t)(y + half), half, half, COVER_DARK);
    }
    else if (kind == COVER_SINGLE)
    {
        den_fb_fill_rect(&fb, (uint16_t)(x + half), (uint16_t)(y + half),
                         half, half, COVER_DARK);
    }
}

/* The name baseline is a function of the atlas's cap height, not a number that
 * survives a family change: Playfair's cap 10 gives 18 in a 26-pixel row, and a
 * font with cap 12 needs 19. The renderer computes it so a trial family is not
 * judged against another family's baseline. */
static uint16_t name_baseline(uint16_t top)
{
    const den_ui_font *font = den_ui_type_font(DEN_UI_NAME);
    const uint16_t cap = (font != NULL) ? (uint16_t)font->cap : 10u;

    return (uint16_t)(top + ((uint16_t)(ROW - cap) / 2u) + cap);
}

/* One row. `height` is 26 normally and 40 for the selected row in Grow. */
static void row(uint16_t top, uint8_t selected, uint8_t height,
                uint8_t index, cover_kind kind, const char *desc)
{
    const den_ui_role role = (selected != 0u) ? DEN_UI_ACCENT : DEN_UI_INK;

    if (selected != 0u)
    {
        den_ui_rect bar;

        bar.x = 0u;
        bar.y = top;
        bar.w = 3u;
        bar.h = height;
        (void)den_ui_fill(&frame, bar, DEN_UI_ACCENT);
    }

    (void)den_ui_type_draw(&frame, DEN_UI_NAME, MARGIN,
                           (int16_t)name_baseline(top), titles[index], role);

    if ((selected != 0u) && (height > (uint8_t)ROW))
    {
        if (kind != COVER_NONE)
        {
            cover(THUMB_X, (uint16_t)(top + 1u), THUMB, kind);
        }
        (void)den_ui_type_draw(&frame, DEN_UI_META, MARGIN,
                               (int16_t)(top + 34u), desc, DEN_UI_MUTED);
    }
}

static void write_ppm(const char *dir, const char *name)
{
    char path[512];

    (void)snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    (void)den_test_ppm_write(path, pixels);
}

/* Grow: `first` is the first row drawn (whole-row scrolling at the bottom),
 * `scroll` is the pixel offset that shows the cut last row without clipping a
 * title. */
static void grow(const char *dir, const char *name, uint32_t selected,
                 uint8_t first, uint16_t scroll, cover_kind kind,
                 const char *desc)
{
    uint16_t tops[8];
    uint16_t y = (uint16_t)TOP;
    uint32_t i;

    for (i = 0u; i < 8u; i++)
    {
        tops[i] = y;
        y = (uint16_t)(y + ((i == selected) ? (uint16_t)GROW : (uint16_t)ROW));
    }

    begin();
    header();
    den_ui_frame_set_clip(&frame, 0u, (uint16_t)TOP, (uint16_t)DEN_FB_W,
                          (uint16_t)(DEN_FB_H - TOP));

    for (i = (uint32_t)first; i < 8u; i++)
    {
        const uint16_t top = (uint16_t)(tops[i] - scroll);

        if (top >= (uint16_t)DEN_FB_H)
        {
            break;
        }
        row(top, (uint8_t)(i == selected),
            (uint8_t)((i == selected) ? (uint16_t)GROW : (uint16_t)ROW),
            (uint8_t)i, kind, desc);
    }
    write_ppm(dir, name);
}

/* Selected cover: full-width list, one object in the right-hand column. */
static void selected_cover(const char *dir, const char *name, uint32_t selected,
                           cover_kind kind)
{
    int32_t y;
    uint32_t i;

    begin();
    header();
    for (i = 0u; i < 8u; i++)
    {
        row((uint16_t)(TOP + (i * (uint32_t)ROW)),
            (uint8_t)(i == selected), (uint8_t)ROW, (uint8_t)i,
            COVER_NONE, NULL);
    }

    if (kind != COVER_NONE)
    {
        y = (int32_t)(TOP + (selected * (uint32_t)ROW)) - 33;
        if (y < ((int32_t)TOP + 4))
        {
            y = (int32_t)TOP + 4; /* 4 pixels of air under the header rule */
        }
        if (y > ((int32_t)DEN_FB_H - (int32_t)OBJECT_SIZE - 4))
        {
            y = (int32_t)DEN_FB_H - (int32_t)OBJECT_SIZE - 4;
        }
        y = (y + 2) & ~(int32_t)3; /* the 4-pixel grid, nearest line */
        cover(OBJECT_X, (uint16_t)y, OBJECT_SIZE, kind);
    }
    write_ppm(dir, name);
}

/* One object at a size and a place, with the list untouched. */
static void right_sel(const char *dir, const char *name, uint16_t size,
                      uint16_t x, uint16_t y, uint32_t selected)
{
    uint32_t i;

    begin();
    header();
    for (i = 0u; i < 8u; i++)
    {
        row((uint16_t)(TOP + (i * (uint32_t)ROW)),
            (uint8_t)(i == selected), (uint8_t)ROW, (uint8_t)i,
            COVER_NONE, NULL);
    }
    cover(x, y, size, COVER_MOSAIC);
    write_ppm(dir, name);
}

static void right(const char *dir, const char *name, uint16_t size,
                  uint16_t x, uint16_t y)
{
    right_sel(dir, name, size, x, y, 2u);
}

/* The shelf: two 92s fill the column, 24 pixels apart. */
static void right_shelf(const char *dir)
{
    uint32_t i;

    begin();
    header();
    for (i = 0u; i < 8u; i++)
    {
        row((uint16_t)(TOP + (i * (uint32_t)ROW)), (uint8_t)(i == 2u),
            (uint8_t)ROW, (uint8_t)i, COVER_NONE, NULL);
    }
    cover(216u, 32u, 92u, COVER_MOSAIC);
    cover(216u, 148u, 92u, COVER_MOSAIC);
    write_ppm(dir, "right-shelf");
}

/* The strip: three 64s fill the column with 8-pixel gaps. */
static void right_strip(const char *dir)
{
    uint32_t i;

    begin();
    header();
    for (i = 0u; i < 8u; i++)
    {
        row((uint16_t)(TOP + (i * (uint32_t)ROW)), (uint8_t)(i == 2u),
            (uint8_t)ROW, (uint8_t)i, COVER_NONE, NULL);
    }
    cover(244u, 32u, 64u, COVER_MOSAIC);
    cover(244u, 104u, 64u, COVER_MOSAIC);
    cover(244u, 176u, 64u, COVER_MOSAIC);
    write_ppm(dir, "right-strip");
}

/* The 160 with a single count under it. */
static void right_caption(const char *dir)
{
    uint32_t i;

    begin();
    header();
    for (i = 0u; i < 8u; i++)
    {
        row((uint16_t)(TOP + (i * (uint32_t)ROW)), (uint8_t)(i == 2u),
            (uint8_t)ROW, (uint8_t)i, COVER_NONE, NULL);
    }
    cover(148u, 56u, 160u, COVER_MOSAIC);
    (void)den_ui_type_draw(&frame, DEN_UI_META, 148u, 232,
                           "12 playlists", DEN_UI_MUTED);
    write_ppm(dir, "right-caption");
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";

    grow(dir, "root-grow-playlists", 2u, 0u, 0u, COVER_MOSAIC,
         "12 playlists \xC2\xB7 340 tracks");
    grow(dir, "root-grow-albums", 0u, 0u, 0u, COVER_SINGLE,
         "87 albums \xC2\xB7 1,204 songs");
    grow(dir, "root-grow-recently", 5u, 0u, 0u, COVER_MOSAIC, "24 this week");
    grow(dir, "root-grow-settings", 7u, 1u, 26u, COVER_NONE, "7 settings");

    selected_cover(dir, "root-cover-playlists", 2u, COVER_MOSAIC);
    selected_cover(dir, "root-cover-albums", 0u, COVER_SINGLE);
    selected_cover(dir, "root-cover-sleep", 6u, COVER_NONE);

    right(dir, "right-92", 92u, 216u, 52u);
    right(dir, "right-128", 128u, 180u, 72u);
    right(dir, "right-160", 160u, 148u, 56u);
    right(dir, "right-160-low", 160u, 148u, 80u);
    right(dir, "right-180", 180u, 128u, 48u);
    right_shelf(dir);
    right_strip(dir);
    right_caption(dir);

    /* The sizes just above 128: row-centred where the row allows it, and the
     * same sizes band-centred for the comparison. */
    right_sel(dir, "small-132-row", 132u, 176u, 32u, 2u);
    right_sel(dir, "small-136-row", 136u, 172u, 32u, 2u);
    right_sel(dir, "small-144-row", 144u, 164u, 32u, 2u);
    right_sel(dir, "small-144-band", 144u, 164u, 64u, 2u);
    right_sel(dir, "small-144-row-podcasts", 144u, 164u, 51u, 3u);
    right_sel(dir, "small-152-band", 152u, 156u, 60u, 2u);

    /* 138, and its left shifts inside the right area; 140 and 144 are the
     * 4-pixel-grid neighbours. */
    right_sel(dir, "small-138-right", 138u, 170u, 67u, 2u);
    right_sel(dir, "small-138-158", 138u, 158u, 67u, 2u);
    right_sel(dir, "small-138-149", 138u, 149u, 67u, 2u);
    right_sel(dir, "small-138-141", 138u, 141u, 67u, 2u);
    right_sel(dir, "small-140-grid", 140u, 148u, 68u, 2u);
    right_sel(dir, "small-144-left", 144u, 144u, 64u, 2u);
    return 0;
}
