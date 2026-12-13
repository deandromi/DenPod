/* test_playlists.c — host suite for den_ui_playlists (PL3) and
 * den_ui_playlist_detail (PD1). */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_frame.h"
#include "den_ui_playlist_detail.h"
#include "den_ui_playlists.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;
static den_rgb565 custom_cover_68[68u * 68u];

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

static int test_playlists_guards_and_empty(void)
{
    den_ui_frame unbound;
    den_ui_playlists playlists;
    uint32_t idx = 99u;

    unbound.fb = NULL;
    den_ui_playlists_init(&playlists, NULL, 0u);
    CHECK_EQ(den_ui_playlists_draw(&unbound, &playlists), DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_playlists_draw(&frame, NULL), DEN_ERR_ARGUMENT);

    playlists.count = 1u;
    playlists.items = NULL;
    CHECK_EQ(den_ui_playlists_draw(&frame, &playlists), DEN_ERR_ARGUMENT);

    den_ui_playlists_init(&playlists, NULL, 0u);
    CHECK_EQ(den_ui_playlists_press_center(&playlists, &idx), 0u);
    CHECK_EQ(den_ui_playlists_draw(&frame, &playlists), DEN_OK);
    return 0;
}

static int test_playlists_grid_custom_cover_and_mosaic(void)
{
    static const den_ui_playlist_item items[7] = {
        { "Late Night Jazz", "24 tracks", custom_cover_68, { 0u, 1u, 2u, 3u } },
        { "Sunday Morning", "18 tracks", NULL, { 2u, 3u, 4u, 5u } },
        { "Tokyo Rain", "31 tracks", NULL, { 4u, 0u, 1u, 2u } },
        { "Analog Warmth", "14 tracks", NULL, { 1u, 2u, 3u, 4u } },
        { "Walk Home", "42 tracks", NULL, { 3u, 4u, 5u, 0u } },
        { "Blue Note 59", "16 tracks", NULL, { 5u, 0u, 1u, 2u } },
        { "After Hours", "12 tracks", NULL, { 0u, 2u, 4u, 1u } }
    };
    den_ui_playlists playlists;
    uint32_t chosen = 0u;
    uint32_t i;

    for (i = 0u; i < (68u * 68u); i++)
    {
        custom_cover_68[i] = 0x1234u;
    }

    setup_frame();
    den_ui_playlists_init(&playlists, items, 7u);
    playlists.count_text = "7 lists";
    playlists.room_state = DEN_UI_ROOM_PLAYING;

    CHECK_EQ(den_ui_playlists_draw(&frame, &playlists), DEN_OK);
    /* Tile 0 at (12, 42) uses custom_cover_68 -> exact pixel 0x1234. */
    CHECK_EQ(pixel_at(20u, 50u), 0x1234u);
    /* 2 px accent selection ring around tile 0 at (10, 40). */
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_ACCENT]);
    /* Tile 1 at (114, 42) uses 2x2 mosaic -> hairline gap at x = 147. */
    CHECK_EQ(pixel_at(147u, 42u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    /* Moving to index 6 scrolls first_row to 1. */
    den_ui_playlists_move(&playlists, 6);
    CHECK_EQ(playlists.selected, 6u);
    CHECK_EQ(playlists.first_row, 1u);
    CHECK_EQ(den_ui_playlists_press_center(&playlists, &chosen), 1u);
    CHECK_EQ(chosen, 6u);

    den_ui_playlists_select(&playlists, 1u);
    CHECK_EQ(playlists.selected, 1u);
    CHECK_EQ(playlists.first_row, 0u);
    return 0;
}

static int test_playlist_detail_guards_and_empty(void)
{
    den_ui_playlist_meta meta = {
        "Empty List", "0 tracks", "FLAC", NULL, { 0u, 1u, 2u, 3u }
    };
    den_ui_playlist_detail detail;
    uint32_t chosen = 0u;

    setup_frame();
    den_ui_playlist_detail_init(&detail, &meta, NULL, 0u);
    CHECK_EQ(den_ui_playlist_detail_press_center(&detail, &chosen), 0u);
    CHECK_EQ(den_ui_playlist_detail_draw(&frame, &detail), DEN_OK);
    CHECK_EQ(den_ui_playlist_detail_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_playlist_detail_header_tracks_and_scroll(void)
{
    static const den_ui_playlist_track tracks[5] = {
        { "01", "So What", "Miles Davis - 9:22" },
        { "02", "Naima", "John Coltrane - 4:21" },
        { "03", "Autumn Leaves", "Bill Evans - 6:00" },
        { "04", "Goodbye Pork Pie Hat", "Charles Mingus - 5:44" },
        { "05", "In a Sentimental Mood", "Duke Ellington - 4:15" }
    };
    den_ui_playlist_meta meta = {
        "Late Night Jazz",
        "24 tracks - 1h 42m",
        "Curated - FLAC 24/96",
        custom_cover_68,
        { 0u, 1u, 2u, 3u }
    };
    den_ui_playlist_detail detail;
    uint32_t chosen = 0u;
    uint32_t i;

    for (i = 0u; i < (68u * 68u); i++)
    {
        custom_cover_68[i] = 0x5678u;
    }

    setup_frame();
    den_ui_playlist_detail_init(&detail, &meta, tracks, 5u);
    detail.count_text = "1 / 5";
    detail.room_state = DEN_UI_ROOM_PLAYING;

    CHECK_EQ(den_ui_playlist_detail_draw(&frame, &detail), DEN_OK);
    /* Custom 68x68 cover drawn at (12, 42). */
    CHECK_EQ(pixel_at(20u, 50u), 0x5678u);
    /* 1 px hairline divider at y = 120. */
    CHECK_EQ(pixel_at(160u, 120u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    /* 3 px accent bar on row 0 at (1, 130). */
    CHECK_EQ(pixel_at(1u, 130u), palette.rgb[DEN_UI_ACCENT]);

    den_ui_playlist_detail_move(&detail, 4);
    CHECK_EQ(detail.selected, 4u);
    CHECK_EQ(detail.first, 1u);
    CHECK_EQ(den_ui_playlist_detail_press_center(&detail, &chosen), 1u);
    CHECK_EQ(chosen, 4u);
    CHECK_EQ(den_ui_playlist_detail_draw(&frame, &detail), DEN_OK);
    return 0;
}

static den_rgb565 ref_pixels[DEN_FB_PIXELS];

static void save_ref_pixels(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        ref_pixels[i] = pixels[i];
    }
}

static uint32_t frame_mismatches(void)
{
    uint32_t i;
    uint32_t mismatches = 0u;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        if (pixels[i] != ref_pixels[i])
        {
            mismatches++;
        }
    }
    return mismatches;
}

static int test_playlists_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "Late Night Jazz", "Sunday Morning", "Tokyo Rain", "Analog Warmth"
    };
    den_ui_playlist_item window_items[32];
    den_ui_playlist_item plain_items[6];
    den_ui_playlists windowed;
    den_ui_playlists plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_items[i].title = titles[i & 3u];
        window_items[i].meta = "24 tracks";
        window_items[i].cover_68 = NULL;
        window_items[i].mosaic_kinds[0] = (uint8_t)(i & 3u);
        window_items[i].mosaic_kinds[1] = (uint8_t)((i + 1u) & 3u);
        window_items[i].mosaic_kinds[2] = (uint8_t)((i + 2u) & 3u);
        window_items[i].mosaic_kinds[3] = (uint8_t)((i + 3u) & 3u);
    }
    for (i = 0u; i < 6u; i++)
    {
        plain_items[i] = window_items[3u + i];
    }

    setup_frame();
    den_ui_playlists_init(&windowed, window_items, 1000u);
    CHECK_EQ(windowed.items_base, 0u);
    CHECK_EQ(windowed.items_window, 0u);
    windowed.selected = 605u;
    windowed.first_row = 201u; /* visible 603..608, local 3..8 */
    windowed.items_base = 600u;
    windowed.items_window = 32u;
    windowed.count_text = "1000 lists";
    CHECK_EQ(den_ui_playlists_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_playlists_init(&plain, plain_items, 6u);
    plain.selected = 2u;
    plain.first_row = 0u;
    plain.count_text = "1000 lists";
    CHECK_EQ(den_ui_playlists_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: cells skipped, no read. */
    setup_frame();
    windowed.items_base = 0u;
    windowed.items_window = 32u;
    CHECK_EQ(den_ui_playlists_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(12u, 42u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_playlist_detail_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "So What", "Naima", "Autumn Leaves", "Goodbye Pork Pie Hat"
    };
    den_ui_playlist_track window_tracks[32];
    den_ui_playlist_track plain_tracks[5];
    den_ui_playlist_meta meta = {
        "Late Night Jazz", "24 tracks - 1h 42m", "Curated - FLAC 24/96", NULL,
        { 0u, 1u, 2u, 3u }
    };
    den_ui_playlist_detail windowed;
    den_ui_playlist_detail plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_tracks[i].number = "01";
        window_tracks[i].title = titles[i & 3u];
        window_tracks[i].meta = "Miles Davis - 9:22";
    }
    for (i = 0u; i < 5u; i++)
    {
        plain_tracks[i] = window_tracks[4u + i];
    }

    setup_frame();
    den_ui_playlist_detail_init(&windowed, &meta, window_tracks, 512u);
    CHECK_EQ(windowed.tracks_base, 0u);
    CHECK_EQ(windowed.tracks_window, 0u);
    windowed.selected = 506u;
    windowed.first = 504u;
    windowed.tracks_base = 500u;
    windowed.tracks_window = 32u;
    windowed.count_text = "1 / 24";
    CHECK_EQ(den_ui_playlist_detail_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_playlist_detail_init(&plain, &meta, plain_tracks, 5u);
    plain.selected = 2u;
    plain.first = 0u;
    plain.count_text = "1 / 24";
    CHECK_EQ(den_ui_playlist_detail_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: rows skipped, no read. */
    setup_frame();
    windowed.tracks_base = 0u;
    windowed.tracks_window = 32u;
    CHECK_EQ(den_ui_playlist_detail_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(1u, 130u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static const struct den_test_case cases[] = {
    { "playlists_guards_and_empty", test_playlists_guards_and_empty },
    { "playlists_grid_custom_cover_and_mosaic",
      test_playlists_grid_custom_cover_and_mosaic },
    { "playlist_detail_guards_and_empty",
      test_playlist_detail_guards_and_empty },
    { "playlist_detail_header_tracks_and_scroll",
      test_playlist_detail_header_tracks_and_scroll },
    { "playlists_sliding_window_matches_full",
      test_playlists_sliding_window_matches_full },
    { "playlist_detail_sliding_window_matches_full",
      test_playlist_detail_sliding_window_matches_full }
};

int main(void)
{
    return den_test_run("playlists", cases, sizeof(cases) / sizeof(cases[0]));
}
