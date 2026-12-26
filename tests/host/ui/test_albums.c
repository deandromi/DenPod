/* test_albums.c — host suite for den_ui_albums (A2) and den_ui_album_info (B2). */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_album_info.h"
#include "den_ui_albums.h"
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

static int test_albums_guards_and_empty(void)
{
    den_ui_frame unbound;
    den_ui_albums albums;
    uint32_t idx = 99u;

    unbound.fb = NULL;
    den_ui_albums_init(&albums, NULL, 0u);
    CHECK_EQ(den_ui_albums_draw(&unbound, &albums), DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_albums_draw(&frame, NULL), DEN_ERR_ARGUMENT);

    albums.count = 1u;
    albums.items = NULL;
    CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_ERR_ARGUMENT);

    den_ui_albums_init(&albums, NULL, 0u);
    CHECK_EQ(den_ui_albums_press_center(&albums, &idx), 0u);
    CHECK_EQ(idx, 99u);
    CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_OK);
    return 0;
}

static int test_albums_grid_scroll_and_select(void)
{
    static const den_ui_album_item items[8] = {
        { "Kind of Blue", "Miles Davis", NULL, 0u },
        { "A Love Supreme", "John Coltrane", NULL, 1u },
        { "Blue Train", "John Coltrane", NULL, 2u },
        { "Homogenic", "Bjork", NULL, 3u },
        { "Time Out", "Dave Brubeck", NULL, 4u },
        { "Chet", "Chet Baker", NULL, 5u },
        { "In a Silent Way", "Miles Davis", NULL, 0u },
        { "Giant Steps", "John Coltrane", NULL, 1u }
    };
    den_ui_albums albums;
    uint32_t chosen = 0u;

    den_ui_albums_init(&albums, items, 8u);
    CHECK_EQ(albums.selected, 0u);
    CHECK_EQ(albums.first_row, 0u);

    den_ui_albums_move(&albums, -3);
    CHECK_EQ(albums.selected, 0u);
    CHECK_EQ(albums.first_row, 0u);

    den_ui_albums_move(&albums, 5);
    CHECK_EQ(albums.selected, 5u);
    CHECK_EQ(albums.first_row, 0u);

    den_ui_albums_move(&albums, 1);
    CHECK_EQ(albums.selected, 6u);
    CHECK_EQ(albums.first_row, 1u);

    den_ui_albums_move(&albums, 10);
    CHECK_EQ(albums.selected, 7u);
    CHECK_EQ(albums.first_row, 1u);

    CHECK_EQ(den_ui_albums_press_center(&albums, &chosen), 1u);
    CHECK_EQ(chosen, 7u);

    den_ui_albums_select(&albums, 1u);
    CHECK_EQ(albums.selected, 1u);
    CHECK_EQ(albums.first_row, 0u);

    den_ui_albums_select(&albums, 99u);
    CHECK_EQ(albums.selected, 7u);
    CHECK_EQ(albums.first_row, 1u);
    return 0;
}

static int test_albums_draw_ring_and_covers(void)
{
    static den_rgb565 custom_cover[DEN_UI_ALBUMS_COVER_SIZE *
                                   DEN_UI_ALBUMS_COVER_SIZE];
    den_ui_album_item items[4];
    den_ui_albums albums;
    uint32_t i;

    for (i = 0u; i < (DEN_UI_ALBUMS_COVER_SIZE * DEN_UI_ALBUMS_COVER_SIZE); i++)
    {
        custom_cover[i] = 0x1234u;
    }
    items[0].title = "Kind of Blue";
    items[0].artist = "Miles Davis";
    items[0].cover_68 = custom_cover;
    items[0].cover_kind = 0u;

    items[1].title = "A Love Supreme";
    items[1].artist = "John Coltrane";
    items[1].cover_68 = NULL;
    items[1].cover_kind = 1u;

    items[2].title = "Blue Train";
    items[2].artist = "John Coltrane";
    items[2].cover_68 = NULL;
    items[2].cover_kind = 2u;

    items[3].title = "Time Out";
    items[3].artist = "Dave Brubeck";
    items[3].cover_68 = NULL;
    items[3].cover_kind = 4u;

    setup_frame();
    den_ui_albums_init(&albums, items, 4u);
    albums.count_text = "4";
    albums.room_state = DEN_UI_ROOM_PLAYING;

    CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_OK);
    /* Custom cover pixel at (12, 42), accent ring at (10, 40), A-Z rail at (286, 60) */
    CHECK_EQ(pixel_at(12u, 42u), 0x1234u);
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(100u, 40u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(286u, 60u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    /* Move selection to item 1: ring shifts to (100, 40) */
    den_ui_albums_move(&albums, 1);
    CHECK_EQ(den_ui_albums_draw(&frame, &albums), DEN_OK);
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(100u, 40u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static int test_album_info_guards_and_scroll(void)
{
    static const den_ui_album_track tracks[6] = {
        { "1", "So What", "9:22" },
        { "2", "Freddie Freeloader", "9:46" },
        { "3", "Blue in Green", "5:37" },
        { "4", "All Blues", "11:33" },
        { "5", "Flamenco Sketches", "9:26" },
        { "6", "Flamenco Sketches (Alternate)", "9:32" }
    };
    den_ui_album_meta meta = {
        "Kind of Blue",
        "Miles Davis",
        "1959 - 6 tracks - 55:16",
        "FLAC 24/96 - Columbia",
        NULL,
        0u
    };
    den_ui_album_info info;
    den_ui_frame unbound;
    uint32_t chosen = 0u;

    unbound.fb = NULL;
    den_ui_album_info_init(&info, &meta, tracks, 6u);
    CHECK_EQ(den_ui_album_info_draw(&unbound, &info), DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_album_info_draw(&frame, NULL), DEN_ERR_ARGUMENT);

    den_ui_album_info_move(&info, -2);
    CHECK_EQ(info.selected, 0u);
    CHECK_EQ(info.first, 0u);

    den_ui_album_info_move(&info, 4);
    CHECK_EQ(info.selected, 4u);
    CHECK_EQ(info.first, 1u);

    den_ui_album_info_move(&info, 5);
    CHECK_EQ(info.selected, 5u);
    CHECK_EQ(info.first, 2u);

    CHECK_EQ(den_ui_album_info_press_center(&info, &chosen), 1u);
    CHECK_EQ(chosen, 5u);

    den_ui_album_info_select(&info, 0u);
    CHECK_EQ(info.selected, 0u);
    CHECK_EQ(info.first, 0u);
    return 0;
}

static int test_album_info_draw_editorial_and_tracks(void)
{
    static const den_ui_album_track tracks[5] = {
        { "1", "So What", "9:22" },
        { "2", "Freddie Freeloader", "9:46" },
        { "3", "Blue in Green", "5:37" },
        { "4", "All Blues", "11:33" },
        { "5", "Flamenco Sketches", "9:26" }
    };
    den_ui_album_meta meta = {
        "Kind of Blue",
        "Miles Davis",
        "1959 - 5 tracks - 45:44",
        "FLAC 24/96 - Columbia",
        NULL,
        0u
    };
    den_ui_album_info info;

    setup_frame();
    den_ui_album_info_init(&info, &meta, tracks, 5u);
    info.room_state = DEN_UI_ROOM_PLAYING;

    CHECK_EQ(den_ui_album_info_draw(&frame, &info), DEN_OK);
    /* Hairline at y = 120, x = 12 */
    CHECK_EQ(pixel_at(12u, 120u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    /* Accent edge mark on row 0 (y = 128 + 3 = 131) */
    CHECK_EQ(pixel_at(1u, 134u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(1u, 160u), palette.rgb[DEN_UI_GROUND]);

    den_ui_album_info_move(&info, 1);
    CHECK_EQ(den_ui_album_info_draw(&frame, &info), DEN_OK);
    CHECK_EQ(pixel_at(1u, 134u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(1u, 160u), palette.rgb[DEN_UI_ACCENT]);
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

/* Pixels in [x0, x1) x [0, 32) that differ from the saved reference
 * render (same title, room and battery state, but no right meta).
 * Anything the meta drew outside its allowed slot shows up here. */
static uint32_t meta_diffs_in(uint32_t x0, uint32_t x1)
{
    uint32_t x;
    uint32_t y;
    uint32_t diffs = 0u;

    for (y = 0u; y < 32u; y++)
    {
        for (x = x0; x < x1; x++)
        {
            if (pixel_at((uint16_t)x, (uint16_t)y) !=
                ref_pixels[(y * DEN_FB_W) + x])
            {
                diffs++;
            }
        }
    }
    return diffs;
}

static int test_albums_header_long_meta_clipped(void)
{
    /* 60 characters: far wider than the slot beside the title. */
    static const char long_meta[] =
        "1234567890" "1234567890" "1234567890"
        "1234567890" "1234567890" "1234567890";
    uint32_t title_end =
        12u + den_ui_type_width(DEN_UI_NAME, "Albums");

    /* With the battery icon visible the meta ends at 247: no meta
     * pixel may land at x >= 255 (the battery), at x >= 284 (the
     * room logo) or over the title, but some must land in its slot. */
    setup_frame();
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    frame.battery_visible = 1u;
    frame.battery_percent_255 = 255u;
    frame.battery_charging = 0u;
    den_ui_albums_draw_header(&frame, "Albums", NULL, DEN_UI_ROOM_QUIET);
    save_ref_pixels();

    setup_frame();
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    frame.battery_visible = 1u;
    frame.battery_percent_255 = 255u;
    frame.battery_charging = 0u;
    den_ui_albums_draw_header(&frame, "Albums", long_meta,
                              DEN_UI_ROOM_QUIET);
    CHECK_EQ(meta_diffs_in(255u, DEN_FB_W), 0u);
    CHECK_EQ(meta_diffs_in(284u, DEN_FB_W), 0u);
    CHECK_EQ(meta_diffs_in(0u, title_end), 0u);
    CHECK(meta_diffs_in(title_end, 247u) > 0u);

    /* Without the icon the meta ends at 276, still clear of the
     * room logo at x >= 284 and of the title. */
    setup_frame();
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(&frame, "Albums", NULL, DEN_UI_ROOM_QUIET);
    save_ref_pixels();

    setup_frame();
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(&frame, "Albums", long_meta,
                              DEN_UI_ROOM_QUIET);
    CHECK_EQ(meta_diffs_in(284u, DEN_FB_W), 0u);
    CHECK_EQ(meta_diffs_in(0u, title_end), 0u);
    CHECK(meta_diffs_in(title_end, 276u) > 0u);
    return 0;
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

static int test_albums_az_rail_uses_unsigned_initial_bytes(void)
{
    /* UTF-8 for "Édith": the first byte is 0xC3, not a negative char. */
    static const char non_ascii[] = {
        (char)0xC3, (char)0x89, 'd', 'i', 't', 'h', '\0'
    };

    setup_frame();
    den_ui_albums_draw_az_rail(&frame, non_ascii);
    save_ref_pixels();

    /* Unsigned comparison puts a high-bit leading byte above 'Z', just as
     * it does on the device; signed-char hosts used to select 'A' instead. */
    setup_frame();
    den_ui_albums_draw_az_rail(&frame, "Z");
    CHECK_EQ(frame_mismatches(), 0u);

    setup_frame();
    den_ui_albums_draw_az_rail(&frame, "A");
    CHECK(frame_mismatches() > 0u);

    /* ASCII case folding is unchanged by the byte-width fix. */
    setup_frame();
    den_ui_albums_draw_az_rail(&frame, "a");
    save_ref_pixels();
    setup_frame();
    den_ui_albums_draw_az_rail(&frame, "A");
    CHECK_EQ(frame_mismatches(), 0u);
    return 0;
}

static int test_albums_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "Kind of Blue", "A Love Supreme", "Blue Train", "Homogenic"
    };
    den_ui_album_item window_items[32];
    den_ui_album_item plain_items[6];
    den_ui_albums windowed;
    den_ui_albums plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_items[i].title = titles[i & 3u];
        window_items[i].artist = "Miles Davis";
        window_items[i].cover_68 = NULL;
        window_items[i].cover_kind = (uint8_t)(i & 3u);
    }
    for (i = 0u; i < 6u; i++)
    {
        plain_items[i] = window_items[i];
    }

    setup_frame();
    den_ui_albums_init(&windowed, window_items, 200000u);
    CHECK_EQ(windowed.items_base, 0u);
    CHECK_EQ(windowed.items_window, 0u);
    windowed.selected = 199995u;
    windowed.first_row = 66664u;
    windowed.items_base = 199992u;
    windowed.items_window = 32u;
    windowed.count_text = "200000";
    CHECK_EQ(den_ui_albums_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_albums_init(&plain, plain_items, 6u);
    plain.selected = 3u;
    plain.first_row = 0u;
    plain.count_text = "200000";
    CHECK_EQ(den_ui_albums_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);
    return 0;
}

static int test_albums_sliding_window_out_of_window(void)
{
    den_ui_album_item window_items[32];
    den_ui_albums windowed;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_items[i].title = "Kind of Blue";
        window_items[i].artist = "Miles Davis";
        window_items[i].cover_68 = NULL;
        window_items[i].cover_kind = 0u;
    }

    /* Selected (5) is below items_base; visible page is inside the window.
     * The rail lookup must treat the selected item as missing, not read
     * items[5] as a logical index, and no ring may be drawn. */
    setup_frame();
    den_ui_albums_init(&windowed, window_items, 200000u);
    windowed.selected = 5u;
    windowed.first_row = 66664u;
    windowed.items_base = 199992u;
    windowed.items_window = 32u;
    CHECK_EQ(den_ui_albums_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_GROUND]);

    /* Every visible index is at or past items_base + items_window (when the
     * window is anchored at 0): every cell is skipped, nothing is read. */
    setup_frame();
    windowed.selected = 199995u;
    windowed.items_base = 0u;
    windowed.items_window = 32u;
    CHECK_EQ(den_ui_albums_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(12u, 42u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_GROUND]);

    /* Every visible index is below items_base: likewise skipped cleanly. */
    setup_frame();
    windowed.items_base = 199998u;
    windowed.items_window = 32u;
    CHECK_EQ(den_ui_albums_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(12u, 42u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_album_info_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "So What", "Freddie Freeloader", "Blue in Green", "All Blues"
    };
    static const char *const numbers[4] = { "1", "2", "3", "4" };
    den_ui_album_track window_tracks[32];
    den_ui_album_track plain_tracks[4];
    den_ui_album_meta meta = {
        "Kind of Blue",
        "Miles Davis",
        "1959 - 6 tracks - 55:16",
        "FLAC 24/96 - Columbia",
        NULL,
        0u
    };
    den_ui_album_info windowed;
    den_ui_album_info plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_tracks[i].number = numbers[i & 3u];
        window_tracks[i].title = titles[i & 3u];
        window_tracks[i].duration = "9:22";
    }
    for (i = 0u; i < 4u; i++)
    {
        plain_tracks[i] = window_tracks[4u + i];
    }

    setup_frame();
    den_ui_album_info_init(&windowed, &meta, window_tracks, 512u);
    CHECK_EQ(windowed.tracks_base, 0u);
    CHECK_EQ(windowed.tracks_window, 0u);
    windowed.selected = 506u;
    windowed.first = 504u;
    windowed.tracks_base = 500u;
    windowed.tracks_window = 32u;
    CHECK_EQ(den_ui_album_info_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_album_info_init(&plain, &meta, plain_tracks, 4u);
    plain.selected = 2u;
    plain.first = 0u;
    CHECK_EQ(den_ui_album_info_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: rows skipped, no read. */
    setup_frame();
    windowed.tracks_base = 0u;
    windowed.tracks_window = 32u;
    CHECK_EQ(den_ui_album_info_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(1u, 134u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_title_motion(void)
{
    den_ui_album_item items[] = {
        {"  The Hobbit  ", "Hidden artist", NULL, 0u},
        {"A very long album title with accents and spaces", "Artist", NULL, 1u}
    };
    den_ui_albums albums;
    uint16_t x, y, left = 320u, right = 0u;
    setup_frame();
    den_ui_albums_init(&albums,items,2u);
    CHECK_EQ(den_ui_albums_draw(&frame,&albums),DEN_OK);
    for (y=111u;y<133u;y++)
        for (x=0u;x<95u;x++)
            if (pixel_at(x,y) != palette.rgb[DEN_UI_GROUND])
            {
                if (x<left) left=x;
                if (x>right) right=x;
            }
    CHECK(left+right == 91u || left+right == 90u);
    CHECK_EQ(den_ui_albums_tick(&albums,1199999u),0);
    CHECK_EQ(den_ui_albums_tick(&albums,60001u),1);
    CHECK_EQ(albums.title_step,0u);
    CHECK_EQ(den_ui_albums_tick(&albums,60000u),1);
    CHECK_EQ(den_ui_albums_tick(&albums,2000000u),0);
    den_ui_albums_move(&albums,1);
    CHECK_EQ(den_ui_albums_draw(&frame,&albums),DEN_OK);
    save_ref_pixels();
    CHECK_EQ(den_ui_albums_tick(&albums,1199999u),0);
    CHECK_EQ(den_ui_albums_tick(&albums,1u),1);
    for (x=0;x<130u;x++) (void)den_ui_albums_tick(&albums,50000u);
    CHECK_EQ(den_ui_albums_draw(&frame,&albums),DEN_OK);
    CHECK(frame_mismatches()>0u);
    for (y=111u;y<133u;y++)
        for (x=0;x<280u;x++)
            if (x<102u || x>=170u)
                CHECK_EQ(pixel_at(x,y),ref_pixels[(unsigned)y*320u+x]);
    den_ui_albums_move(&albums,-1);
    CHECK_EQ(albums.title_step,0u);
    den_ui_albums_move(&albums,1);
    CHECK_EQ(den_ui_albums_draw(&frame,&albums),DEN_OK);
    CHECK_EQ(frame_mismatches(),0u);
    return 0;
}

static int test_marquee_elapsed_remainder(void)
{
    den_ui_album_item item = { "An album title that needs to scroll", NULL, NULL, 0u };
    den_ui_albums albums;
    den_ui_albums_init(&albums, &item, 1u);
    CHECK_EQ(den_ui_albums_tick(&albums, 1199999u), 0);
    CHECK_EQ(albums.title_step, 0u);
    CHECK_EQ(den_ui_albums_tick(&albums, 1u), 1);
    CHECK_EQ(albums.title_step, 1u);
    (void)den_ui_albums_tick(&albums, 149999u);
    CHECK_EQ(albums.title_step, 3u);
    CHECK_EQ(albums.title_wait_us, 49999u);
    for (unsigned i = 0u; i < 10u; ++i)
        CHECK_EQ(den_ui_albums_tick(&albums, 0u), 0);
    CHECK_EQ(den_ui_albums_tick(&albums, 1u), 1);
    CHECK_EQ(albums.title_step, 4u);
    CHECK_EQ(albums.title_wait_us, 0u);
    CHECK_EQ(den_ui_albums_tick(&albums, 175000u), 1);
    CHECK_EQ(albums.title_step, 7u);
    CHECK_EQ(albums.title_wait_us, 25000u);
    (void)den_ui_albums_tick(&albums, 24999u);
    CHECK_EQ(albums.title_step, 7u);
    CHECK_EQ(den_ui_albums_tick(&albums, 1u), 1);
    CHECK_EQ(albums.title_step, 8u);

    item.title = "Short";
    CHECK_EQ(den_ui_albums_tick(&albums, 1u), 0);
    CHECK_EQ(albums.title_step, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"title_motion", test_title_motion},
    {"marquee depends on elapsed time and carries remainder", test_marquee_elapsed_remainder},
    { "albums_guards_and_empty", test_albums_guards_and_empty },
    { "albums_grid_scroll_and_select", test_albums_grid_scroll_and_select },
    { "albums_draw_ring_and_covers", test_albums_draw_ring_and_covers },
    { "album_info_guards_and_scroll", test_album_info_guards_and_scroll },
    { "album_info_draw_editorial_and_tracks",
      test_album_info_draw_editorial_and_tracks },
    { "albums_header_long_meta_clipped",
      test_albums_header_long_meta_clipped },
    { "albums_az_rail_uses_unsigned_initial_bytes",
      test_albums_az_rail_uses_unsigned_initial_bytes },
    { "albums_sliding_window_matches_full",
      test_albums_sliding_window_matches_full },
    { "albums_sliding_window_out_of_window",
      test_albums_sliding_window_out_of_window },
    { "album_info_sliding_window_matches_full",
      test_album_info_sliding_window_matches_full }
};

int main(void)
{
    return den_test_run("albums", cases, sizeof(cases) / sizeof(cases[0]));
}
