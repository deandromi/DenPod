/* test_artists.c — host suite for den_ui_artists (AR3) and den_ui_artist_detail. */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_artist_detail.h"
#include "den_ui_artists.h"
#include "den_ui_frame.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

static void setup_frame(void)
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
}

static den_rgb565 pixel_at(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + x];
}

static int test_artists_guards_and_empty(void)
{
    den_ui_frame unbound;
    den_ui_artists artists;
    uint32_t idx = 77u;

    unbound.fb = NULL;
    den_ui_artists_init(&artists, NULL, 0u);
    CHECK_EQ(den_ui_artists_draw(&unbound, &artists), DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_artists_draw(&frame, NULL), DEN_ERR_ARGUMENT);

    artists.count = 1u;
    artists.items = NULL;
    CHECK_EQ(den_ui_artists_draw(&frame, &artists), DEN_ERR_ARGUMENT);

    den_ui_artists_init(&artists, NULL, 0u);
    CHECK_EQ(den_ui_artists_press_center(&artists, &idx), 0u);
    CHECK_EQ(den_ui_artists_draw(&frame, &artists), DEN_OK);
    return 0;
}

static int test_artists_grid_scroll_and_rail(void)
{
    static const den_ui_artist_item items[7] = {
        { "Bill Evans", "3 albums", NULL },
        { "Bjork", "5 albums", "BJ" },
        { "Chet Baker", "4 albums", NULL },
        { "Dave Brubeck", "2 albums", NULL },
        { "John Coltrane", "6 albums", NULL },
        { "Miles Davis", "4 albums", NULL },
        { "Nina Simone", "3 albums", NULL }
    };
    den_ui_artists artists;
    uint32_t chosen = 0u;

    setup_frame();
    den_ui_artists_init(&artists, items, 7u);
    artists.count_text = "7";
    artists.room_state = DEN_UI_ROOM_PLAYING;

    den_ui_artists_move(&artists, 6);
    CHECK_EQ(artists.selected, 6u);
    CHECK_EQ(artists.first_row, 1u);
    CHECK_EQ(den_ui_artists_press_center(&artists, &chosen), 1u);
    CHECK_EQ(chosen, 6u);

    den_ui_artists_select(&artists, 0u);
    CHECK_EQ(artists.selected, 0u);
    CHECK_EQ(artists.first_row, 0u);

    CHECK_EQ(den_ui_artists_draw(&frame, &artists), DEN_OK);
    /* Selection ring at (10, 40), A-Z rail hairline at (286, 60) */
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(100u, 40u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(286u, 60u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    den_ui_artists_move(&artists, 1);
    CHECK_EQ(den_ui_artists_draw(&frame, &artists), DEN_OK);
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(100u, 40u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static int test_artist_detail_scroll_and_draw(void)
{
    static den_rgb565 mini_cover[400];
    den_ui_artist_album albums[5] = {
        { "Kind of Blue", "1959 - 5 tracks", NULL, 0u },
        { "In a Silent Way", "1969 - 2 tracks", NULL, 2u },
        { "Milestones", "1958 - 6 tracks", NULL, 4u },
        { "Sketches of Spain", "1960 - 5 tracks", NULL, 1u },
        { "Bitches Brew", "1970 - 6 tracks", NULL, 3u }
    };
    den_ui_artist_meta meta = {
        "Miles Davis",
        NULL,
        "5 albums - 24 tracks",
        "1958 - 1970 - FLAC 24/96"
    };
    den_ui_artist_detail detail;
    den_ui_frame unbound;
    uint32_t chosen = 0u;
    uint32_t i;

    for (i = 0u; i < 400u; i++)
    {
        mini_cover[i] = 0x2468u;
    }
    albums[0].cover_20 = mini_cover;

    unbound.fb = NULL;
    den_ui_artist_detail_init(&detail, &meta, albums, 5u);
    CHECK_EQ(den_ui_artist_detail_draw(&unbound, &detail), DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_artist_detail_draw(&frame, NULL), DEN_ERR_ARGUMENT);

    den_ui_artist_detail_move(&detail, 4);
    CHECK_EQ(detail.selected, 4u);
    CHECK_EQ(detail.first, 1u);
    CHECK_EQ(den_ui_artist_detail_press_center(&detail, &chosen), 1u);
    CHECK_EQ(chosen, 4u);

    den_ui_artist_detail_select(&detail, 0u);
    CHECK_EQ(detail.selected, 0u);
    CHECK_EQ(detail.first, 0u);

    CHECK_EQ(den_ui_artist_detail_draw(&frame, &detail), DEN_OK);
    CHECK_EQ(pixel_at(12u, 120u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    CHECK_EQ(pixel_at(12u, 128u), 0x2468u);
    CHECK_EQ(pixel_at(1u, 130u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(1u, 157u), palette.rgb[DEN_UI_GROUND]);

    /* Empty album list renders cleanly */
    detail.album_count = 0u;
    CHECK_EQ(den_ui_artist_detail_draw(&frame, &detail), DEN_OK);
    detail.album_count = 5u;

    den_ui_artist_detail_move(&detail, 1);
    CHECK_EQ(den_ui_artist_detail_draw(&frame, &detail), DEN_OK);
    CHECK_EQ(pixel_at(1u, 130u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(1u, 157u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static const struct den_test_case cases[] = {
    { "artists_guards_and_empty", test_artists_guards_and_empty },
    { "artists_grid_scroll_and_rail", test_artists_grid_scroll_and_rail },
    { "artist_detail_scroll_and_draw", test_artist_detail_scroll_and_draw }
};

int main(void)
{
    return den_test_run("artists", cases, sizeof(cases) / sizeof(cases[0]));
}
