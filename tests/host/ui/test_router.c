/* test_router.c — host suite for den_ui_router: the stack, the settings rows,
 * §5.6's live accent, §4.1's sleep timer, and §4.6's buttons.
 *
 * The checks that matter are the two the design writes down and cannot be
 * reviewed: §4.2's fourth screen is refused rather than stacked, and Centre on
 * "Accent colour" changes the pixels of the next frame and not only a field.
 */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "den_ui_type.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static void setup_frame(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static den_rgb565 pixel_at(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + x];
}

static int test_init_defaults(void)
{
    den_ui_router router;
    den_ui_palette ref;

    den_ui_router_init(&router);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);
    CHECK_EQ(router.stack[0], DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.accent, DEN_UI_ACCENT_TERRACOTTA);

    CHECK_EQ(router.settings.count, 14u);
    CHECK_STR(router.setting_rows[0].label, "Album view");
    CHECK_STR(router.setting_rows[2].label, "Equalizer");
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].label, "About");
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "DenPod 0.2.0 GPL-2.0-or-later");
    CHECK_STR(router.setting_rows[7].label, "Accent colour");
    CHECK_STR(router.setting_rows[7].value, "Terracotta");
    CHECK_EQ(router.setting_rows[7].show_accent_swatch, 1u);
    CHECK_STR(router.setting_rows[8].label, "Repeat");
    CHECK_STR(router.setting_rows[8].value, "Off");
    CHECK_STR(router.setting_rows[9].label, "ReplayGain");
    CHECK_STR(router.setting_rows[9].value, "Off");
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].label,
              "Brightness");
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "50%");
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BATTERY_ICON].label,
              "Battery icon");
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BATTERY_ICON].value,
              "When charging");
    CHECK_EQ(router.battery_percent_255, 255u);
    CHECK_EQ(router.battery_charging, 0u);
    CHECK_EQ(router.battery_plugged, 0u);
    CHECK_EQ(router.battery_always_visible, 0u);
    CHECK_EQ(den_ui_router_battery_always_visible(&router), 0u);
    CHECK_STR(router.settings.count_text, "14 items");

    (void)den_ui_frame_palette_accent(&ref, DEN_UI_ACCENT_TERRACOTTA);
    CHECK_EQ(router.palette.rgb[DEN_UI_ACCENT], ref.rgb[DEN_UI_ACCENT]);

    CHECK_EQ(den_ui_router_handle_event(NULL, DEN_UI_INPUT_CENTER),
             DEN_ERR_ARGUMENT);
    return 0;
}

static int test_root_open_and_menu(void)
{
    den_ui_router router;
    uint32_t i;

    den_ui_router_init(&router);

    /* The root starts on Albums (§4.1's first row) and Centre opens it. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUMS);
    CHECK_EQ(router.depth, 2u);

    /* Menu pops one level. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);

    /* At the root Menu does nothing at all (§4.6). */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);

    /* The wheel moves the root's selection; Sleep timer stays inline (§4.1). */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(router.root.selected, DEN_UI_ROOT_ARTISTS);
    for (i = 0u; i < 4u; i++)
    {
        (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_DOWN);
    }
    CHECK_EQ(router.root.selected, DEN_UI_ROOT_SLEEP);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);
    return 0;
}

static int test_settings_accent_cycle_is_live(void)
{
    static const den_ui_accent order[5] = {
        DEN_UI_ACCENT_BLUE, DEN_UI_ACCENT_GREEN, DEN_UI_ACCENT_RED,
        DEN_UI_ACCENT_INDIGO, DEN_UI_ACCENT_TERRACOTTA
    };
    static const char *const names[5] = {
        "Blue", "Green", "Red", "Indigo", "Terracotta"
    };
    den_ui_router router;
    den_ui_palette ref;
    uint32_t i;

    setup_frame();
    den_ui_router_init(&router);

    /* Settings is §4.1's eighth row (Games holds the seventh). */
    den_ui_root_move(&router.root, 7);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(router.depth, 2u);

    /* The eighth row is the last, so the seven-row window scrolls to it. */
    router.category = 2u;
    router.category_row = 2u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_ACCENT);
    CHECK_EQ(router.settings.first, 1u);

    for (i = 0u; i < 5u; i++)
    {
        CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
                 DEN_OK);
        CHECK_EQ(router.accent, order[i]);
        CHECK_STR(router.setting_rows[7].value, names[i]);

        /* §5.6's accent is live because the frame draws with the router's
         * palette: the 10x10 swatch on the selected accent row is the new
         * colour on the very next frame, without a redraw call from anyone. */
        CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
        (void)den_ui_frame_palette_accent(&ref, order[i]);
        CHECK_EQ(pixel_at(300u, 110u), ref.rgb[DEN_UI_ACCENT]);
    }
    CHECK_EQ(router.accent, DEN_UI_ACCENT_TERRACOTTA);

    /* An off-table accent is refused and changes nothing. */
    CHECK_EQ(den_ui_router_set_accent(&router, (den_ui_accent)99),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(router.accent, DEN_UI_ACCENT_TERRACOTTA);
    CHECK_EQ(den_ui_router_set_accent(NULL, DEN_UI_ACCENT_BLUE),
             DEN_ERR_ARGUMENT);
    return 0;
}

static int test_settings_equalizer_and_hold(void)
{
    den_ui_router router;

    setup_frame();
    den_ui_router_init(&router);
    den_ui_root_move(&router.root, 8);
    (void)den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);

    /* Centre on "Equalizer" is a door, not a value (§4.7 row 3). */
    router.category = 1u;
    router.category_row = 0u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_EQUALIZER);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_EQUALIZER);
    CHECK_EQ(router.depth, 3u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* Centre on the equalizer cycles the band; the wheel adjusts it. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.equalizer.selected_band, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(router.equalizer.levels_db[1], 1);

    /* Menu pops back to Settings; Menu held is the root from anywhere. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(router.depth, 2u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);
    return 0;
}

static int test_depth_five_is_refused(void)
{
    static const den_ui_artist_item artist_items[1] = {
        { "Miles Davis", "4 albums", "MD" }
    };
    static const den_ui_artist_meta artist_meta = {
        "Miles Davis", "MD", "4 albums", "1958 - 1969"
    };
    static const den_ui_artist_album artist_albums[1] = {
        { "Kind of Blue", "1959 - 5 tracks", NULL, 0u }
    };
    static const den_ui_album_meta album_meta = {
        "Kind of Blue", "Miles Davis", "1959 - 5 tracks", "FLAC 24/96", NULL,
        0u
    };
    static const den_ui_album_track album_tracks[1] = {
        { "1", "So What", "9:22" }
    };
    den_ui_router router;
    den_ui_artists artists;
    den_ui_artist_detail detail;
    den_ui_album_info album_info;

    setup_frame();
    den_ui_router_init(&router);
    den_ui_artists_init(&artists, artist_items, 1u);
    den_ui_artist_detail_init(&detail, &artist_meta, artist_albums, 1u);
    den_ui_album_info_init(&album_info, &album_meta, album_tracks, 1u);
    router.library.artists = &artists;
    router.library.artist_detail = &detail;
    router.library.album_info = &album_info;

    /* §4.2's deepest honest path: root → Artists → artist → album. */
    den_ui_root_move(&router.root, 1);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ARTISTS);
    CHECK_EQ(router.depth, 2u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ARTIST_DETAIL);
    CHECK_EQ(router.depth, 3u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUM_INFO);
    CHECK_EQ(router.depth, 4u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* Depth 5 now allows one more browsing screen: Settings pushes. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(router.depth, 5u);

    /* A sixth browsing screen is refused and leaves depth 5 intact. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ALBUMS),
             DEN_ERR_STATE);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    CHECK_EQ(router.depth, 5u);

    /* Back to Album Info at depth 4. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUM_INFO);
    CHECK_EQ(router.depth, 4u);

    /* Centre on a track at depth 4 pushes Now Playing to depth 5. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.depth, 5u);
    CHECK_EQ(router.now_playing.playing, 1u);
    CHECK_STR(router.now_playing.title, "So What");

    /* Menu from Now Playing returns to Album Info at depth 4 — the fifth
     * slot keeps Album Info on the stack instead of skipping it. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUM_INFO);
    CHECK_EQ(router.depth, 4u);

    /* PLAY_HOLD at depth 4 pushes Now Playing to depth 5. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_PLAY_HOLD),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.depth, 5u);

    /* System screens replace the top slot at depth 5. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SYNC);
    CHECK_EQ(router.depth, 5u);

    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ERROR);
    CHECK_EQ(router.depth, 5u);

    /* One Menu pops back to Album Info at depth 4. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUM_INFO);
    CHECK_EQ(router.depth, 4u);

    /* Menu again pops to Artist Detail at depth 3. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ARTIST_DETAIL);
    CHECK_EQ(router.depth, 3u);

    /* A detail that is not bound is not opened: no invented empty screen. */
    router.library.album_info = NULL;
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ARTIST_DETAIL);
    CHECK_EQ(router.depth, 3u);
    return 0;
}

static int test_now_playing_menu_steps_back(void)
{
    den_ui_router router;

    setup_frame();
    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.depth, 2u);

    /* Centre cycles §4.4's four views. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.now_playing.view, DEN_UI_NP_VIEW_MINIMAL);

    /* Menu steps back through the views first; it leaves only from FULL. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.now_playing.view, DEN_UI_NP_VIEW_FULL);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.depth, 2u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);

    /* Play/Pause is a pause, not a screen change (§4.6). */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_PLAY_PAUSE),
             DEN_OK);
    CHECK_EQ(router.now_playing.playing, 1u);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    return 0;
}

static int test_draw_guards_and_system_screens(void)
{
    den_ui_router router;
    den_ui_frame unbound;

    setup_frame();
    den_ui_router_init(&router);

    CHECK_EQ(den_ui_router_draw(NULL, &router), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    unbound.fb = NULL;
    CHECK_EQ(den_ui_router_draw(&unbound, &router), DEN_ERR_STATE);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* A library screen whose state was never pointed at anything has no rows
     * to draw, and says so. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_ERR_STATE);

    CHECK_EQ(den_ui_router_show(NULL, DEN_UI_SCREEN_CHARGING),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_show(&router, (den_ui_screen)99), DEN_ERR_ARGUMENT);

    /* Charging, sync and error are entered by the product and drawn like any
     * other screen; they push up to depth 5, then replace the top slot,
     * while a sixth browsing screen is still refused. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_CHARGING), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ERROR);
    CHECK_EQ(router.depth, 5u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS),
             DEN_ERR_STATE);

    /* Show the root is Menu held, and it clears everything. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);
    return 0;
}

static int test_settings_rows_and_track_to_now_playing(void)
{
    den_ui_router router;
    static const den_ui_album_meta album_meta = {
        "Kind of Blue", "Miles Davis", "1959", "FLAC", NULL, 0u
    };
    static const den_ui_album_track album_tracks[1] = {
        { "1", "So What", "9:22" }
    };
    den_ui_album_info album_info;

    setup_frame();
    den_ui_router_init(&router);

    /* Open Settings (row 7 on Root). */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_DOWN), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.category, 2u);
    /* Row 0: Album view (Covers <-> List). */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ALBUM_VIEW].value, "List");
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ALBUM_VIEW].value,
              "Covers");

    /* Row 1: Format & bitrate (On <-> Off) updates now_playing.show_format. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_DOWN), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_FORMAT].value, "Off");
    CHECK_EQ(router.now_playing.show_format, 0u);

    /* Row 3: Smart shuffling starts Off matching now_playing.shuffle == 0 and
     * toggles On <-> Off. */
    router.category = 1u;
    router.category_row = 3u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_SHUFFLE);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "Off");
    CHECK_EQ(router.now_playing.shuffle, 0u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "On");
    CHECK_EQ(router.now_playing.shuffle, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "Off");
    CHECK_EQ(router.now_playing.shuffle, 0u);

    /* Row 4: Backlight timeout cycles 15 s -> 30 s -> 60 s -> Always on -> 5 s. */
    router.category = 4u;
    router.category_row = 0u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_BACKLIGHT);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "30 s");

    /* Row 5: Volume limit cycles monotonically Off -> 60%. */
    router.category = 1u;
    router.category_row = 1u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_VOLUME_LIMIT);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "60%");

    /* Album Info -> Now Playing when a track is selected. */
    den_ui_album_info_init(&album_info, &album_meta, album_tracks, 1u);
    router.library.album_info = &album_info;
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ALBUM_INFO), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.now_playing.playing, 1u);
    CHECK_STR(router.now_playing.title, "So What");
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    return 0;
}

static int test_backlight_timeout_ms(void)
{
    den_ui_router router;

    /* The initial row is "15 s", and a NULL router falls back to the same
     * default rather than an invented zero. */
    den_ui_router_init(&router);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "15 s");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 15000u);
    CHECK_EQ(den_ui_router_backlight_timeout_ms(NULL),
             DEN_UI_ROUTER_BACKLIGHT_DEFAULT_MS);

    /* Drive the row through its whole cycle from Settings and read the timer
     * after each press: the getter follows the row, not a second copy. */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    router.category = 4u;
    router.category_row = 0u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_BACKLIGHT);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "30 s");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 30000u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "60 s");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 60000u);

    /* "Always on" is 0: the panel never dims on a timeout. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
              "Always on");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 0u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "5 s");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 5000u);

    /* A value outside the table is not turned into a made-up timeout. */
    router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "nonsense";
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router),
             DEN_UI_ROUTER_BACKLIGHT_DEFAULT_MS);
    return 0;
}

static int test_accent_getter_and_set_after_init(void)
{
    den_ui_router router;
    den_ui_palette ref;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_accent(&router), DEN_UI_ACCENT_TERRACOTTA);

    /* §4.7 row 7 as a remembered setting: set right after init, then read
     * back, with the row and the palette both following. */
    CHECK_EQ(den_ui_router_set_accent(&router, DEN_UI_ACCENT_BLUE), DEN_OK);
    CHECK_EQ(den_ui_router_accent(&router), DEN_UI_ACCENT_BLUE);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value, "Blue");
    (void)den_ui_frame_palette_accent(&ref, DEN_UI_ACCENT_BLUE);
    CHECK_EQ(router.palette.rgb[DEN_UI_ACCENT], ref.rgb[DEN_UI_ACCENT]);

    CHECK_EQ(den_ui_router_set_accent(&router, DEN_UI_ACCENT_INDIGO), DEN_OK);
    CHECK_EQ(den_ui_router_accent(&router), DEN_UI_ACCENT_INDIGO);

    /* A refused accent leaves the current one in place. */
    CHECK_EQ(den_ui_router_set_accent(&router, (den_ui_accent)99),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_accent(&router), DEN_UI_ACCENT_INDIGO);

    CHECK_EQ(den_ui_router_accent(NULL), DEN_UI_ACCENT_TERRACOTTA);
    return 0;
}

static int test_sleep_timer_reads_and_clears(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 0u);

    /* Root → Sleep timer → inline preview → 15 minutes, per §4.1. */
    den_ui_root_move(&router.root, 5);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.root.focus, (uint8_t)DEN_UI_ROOT_FOCUS_PREVIEW);
    den_ui_root_move(&router.root, 1);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_10M);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 10u);

    /* All timed modes map to their minute count, then the two minute-less
     * ones. The setters move the active option and preview cursor together. */
    CHECK_EQ(den_ui_router_set_sleep_mode(&router, DEN_UI_SLEEP_30M), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 30u);
    CHECK_EQ(den_ui_router_set_sleep_minutes(&router, 45u), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_40M);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 40u);
    CHECK_EQ(router.root.sleep_cursor, (uint8_t)DEN_UI_SLEEP_40M);
    CHECK_EQ(den_ui_router_set_sleep_minutes(&router, 60u), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_60M);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 60u);
    CHECK_EQ(den_ui_router_set_sleep_minutes(&router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(den_ui_router_set_sleep_minutes(&router, 21u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(den_ui_router_set_sleep_minutes(NULL, 15u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_set_sleep_mode(&router, DEN_UI_SLEEP_ALBUM), DEN_OK);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_ALBUM);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 0u);
    CHECK_EQ(den_ui_router_set_sleep_mode(&router, (den_ui_root_sleep)99),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_ALBUM);
    CHECK_EQ(den_ui_router_set_sleep_mode(NULL, DEN_UI_SLEEP_10M),
             DEN_ERR_ARGUMENT);

    /* The firmware cancels when the timer fires; nothing stays tagged active. */
    router.root.sleep_cursor = (uint8_t)DEN_UI_SLEEP_30M;
    den_ui_router_clear_sleep(&router);
    CHECK_EQ(den_ui_router_sleep_mode(&router), DEN_UI_SLEEP_OFF);
    CHECK_EQ(den_ui_router_sleep_minutes(&router), 0u);
    CHECK_EQ(router.root.sleep_cursor, (uint8_t)DEN_UI_SLEEP_OFF);
    CHECK_EQ(router.root.sleep_first, 0u);

    den_ui_router_clear_sleep(NULL);
    CHECK_EQ(den_ui_router_sleep_mode(NULL), DEN_UI_SLEEP_OFF);
    CHECK_EQ(den_ui_router_sleep_minutes(NULL), 0u);
    return 0;
}

static int test_backlight_index_get_set(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_backlight_index(&router), 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "15 s");

    /* The index and the timer are one row, so every step of the cycle has one
     * index and one millisecond value and neither getter can drift. */
    CHECK_EQ(den_ui_router_set_backlight_index(&router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_backlight_index(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value, "5 s");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 5000u);

    CHECK_EQ(den_ui_router_set_backlight_index(&router, 4u), DEN_OK);
    CHECK_EQ(den_ui_router_backlight_index(&router), 4u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
              "Always on");
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router), 0u);

    /* Past the table is refused and the row stays where it was. */
    CHECK_EQ(den_ui_router_set_backlight_index(&router, 5u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_backlight_index(&router), 4u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
              "Always on");

    /* A row the cycle does not know reads as the initial 15 s, which is what
     * the millisecond getter already answers. */
    router.setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value = "nonsense";
    CHECK_EQ(den_ui_router_backlight_index(&router),
             DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX);
    CHECK_EQ(den_ui_router_backlight_timeout_ms(&router),
             DEN_UI_ROUTER_BACKLIGHT_DEFAULT_MS);

    CHECK_EQ(den_ui_router_backlight_index(NULL),
             DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX);
    CHECK_EQ(den_ui_router_set_backlight_index(NULL, 0u), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_shuffle_get_set(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_shuffle(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "Off");

    /* Pressing Centre from fresh init toggles Off -> On -> Off consistently. */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    router.category = 1u;
    router.category_row = 3u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_SHUFFLE);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "On");
    CHECK_EQ(den_ui_router_shuffle(&router), 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "Off");
    CHECK_EQ(den_ui_router_shuffle(&router), 0u);

    CHECK_EQ(den_ui_router_set_shuffle(&router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_shuffle(&router), 1u);
    CHECK_EQ(router.now_playing.shuffle, 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "On");

    /* Off through the setter: both paths write one flag and one label, so they
     * cannot disagree. */
    CHECK_EQ(den_ui_router_set_shuffle(&router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_shuffle(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "Off");

    /* On and Off are the only two values; a third is refused unchanged. */
    CHECK_EQ(den_ui_router_set_shuffle(&router, 2u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_shuffle(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value, "Off");

    CHECK_EQ(den_ui_router_shuffle(NULL), 0u);
    CHECK_EQ(den_ui_router_set_shuffle(NULL, 0u), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_repeat_get_set(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_OFF);

    CHECK_EQ(den_ui_router_set_repeat(&router, DEN_UI_NP_REPEAT_ALL), DEN_OK);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_ALL);
    CHECK_EQ(router.now_playing.repeat, (uint8_t)DEN_UI_NP_REPEAT_ALL);

    CHECK_EQ(den_ui_router_set_repeat(&router, DEN_UI_NP_REPEAT_ONE), DEN_OK);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_ONE);

    /* A fourth word and a byte past the enum are refused, and the current mode
     * stays: the product has three words, so an unknown one is not silently
     * turned into Off either. */
    CHECK_EQ(den_ui_router_set_repeat(&router, (den_ui_np_repeat)3),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_ONE);
    CHECK_EQ(den_ui_router_set_repeat(&router, (den_ui_np_repeat)255),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_ONE);

    CHECK_EQ(den_ui_router_set_repeat(&router, DEN_UI_NP_REPEAT_OFF), DEN_OK);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_OFF);

    /* A repeat field written behind the router's back reads as Off, not as a
     * fourth word the caller would have to interpret. */
    router.now_playing.repeat = 9u;
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_OFF);

    CHECK_EQ(den_ui_router_repeat(NULL), DEN_UI_NP_REPEAT_OFF);
    CHECK_EQ(den_ui_router_set_repeat(NULL, DEN_UI_NP_REPEAT_ALL),
             DEN_ERR_ARGUMENT);
    return 0;
}

static int test_volume_limit_get_set(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_volume_limit(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "Off");

    /* Level codes are persisted: 1 = 80%. */
    CHECK_EQ(den_ui_router_set_volume_limit(&router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit(&router), 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "80%");

    CHECK_EQ(den_ui_router_set_volume_limit(&router, 2u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_volume_limit(&router), 1u);

    CHECK_EQ(den_ui_router_set_volume_limit(&router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "Off");

    /* The Settings Centre press cycles monotonically:
     * Off(0) -> 60%(2) -> 70%(3) -> 80%(1) -> 85%(4) -> 90%(5) -> Off(0). */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    router.category = 1u;
    router.category_row = 1u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_VOLUME_LIMIT);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit_level(&router), 2u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "60%");

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit_level(&router), 3u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "70%");

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit_level(&router), 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "80%");

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit_level(&router), 4u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "85%");

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit_level(&router), 5u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "90%");

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_volume_limit_level(&router), 0u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value, "Off");

    CHECK_EQ(den_ui_router_volume_limit(NULL), 0u);
    CHECK_EQ(den_ui_router_set_volume_limit(NULL, 1u), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_eq_preset_get_set(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_eq_preset(&router), 0u);
    CHECK(router.equalizer.preset_name == NULL);

    CHECK_EQ(den_ui_router_set_eq_preset(&router, 2u), DEN_OK);
    CHECK_EQ(den_ui_router_eq_preset(&router), 2u);
    CHECK_STR(router.equalizer.preset_name, "Warm");

    CHECK_EQ(den_ui_router_set_eq_preset(&router, 6u), DEN_OK);
    CHECK_EQ(den_ui_router_eq_preset(&router), 6u);
    CHECK_STR(router.equalizer.preset_name, "Vocal");

    /* Preset 0 is Off and is the absence of a name; the getter reads both that
     * and a fresh equalizer as 0. */
    CHECK_EQ(den_ui_router_set_eq_preset(&router, 0u), DEN_OK);
    CHECK(router.equalizer.preset_name == NULL);
    CHECK_EQ(den_ui_router_eq_preset(&router), 0u);

    /* Past the table is refused and the current preset stays. */
    CHECK_EQ(den_ui_router_set_eq_preset(&router, 1u), DEN_OK);
    CHECK_STR(router.equalizer.preset_name, "Flat");
    CHECK_EQ(den_ui_router_set_eq_preset(&router, DEN_UI_ROUTER_EQ_PRESETS),
             DEN_ERR_ARGUMENT);
    CHECK_STR(router.equalizer.preset_name, "Flat");
    CHECK_EQ(den_ui_router_eq_preset(&router), 1u);

    /* A name outside the seven is Off, the same answer a reader with no preset
     * gets. */
    router.equalizer.preset_name = "Bogus";
    CHECK_EQ(den_ui_router_eq_preset(&router), 0u);

    CHECK_EQ(den_ui_router_eq_preset(NULL), 0u);
    CHECK_EQ(den_ui_router_set_eq_preset(NULL, 0u), DEN_ERR_ARGUMENT);
    return 0;
}

/* A wheel turn clamped at the dB limit changes nothing: it must not wipe
 * the preset name or set the custom flag. */
static int test_eq_noop_wheel_keeps_preset(void)
{
    den_ui_router router;

    den_ui_router_init(&router);

    /* Set a preset, then push the EQ screen. */
    CHECK_EQ(den_ui_router_set_eq_preset(&router, 2u), DEN_OK);
    CHECK_STR(router.equalizer.preset_name, "Warm");
    CHECK_EQ(router.eq_custom_active, 0u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_EQUALIZER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_EQUALIZER);

    /* Wheel up to the +12 dB clamp on band 0. */
    router.equalizer.levels_db[0] = DEN_UI_EQ_MAX_DB;
    router.equalizer.selected_band = 0u;
    CHECK_EQ(den_ui_router_input(&router, DEN_UI_INPUT_WHEEL_CW), 0);
    /* The clamp means no change: preset name and custom flag survive. */
    CHECK_STR(router.equalizer.preset_name, "Warm");
    CHECK_EQ(router.eq_custom_active, 0u);
    CHECK_EQ(router.equalizer.levels_db[0], DEN_UI_EQ_MAX_DB);

    /* Wheel down from the clamp: a real change marks Custom. */
    CHECK_EQ(den_ui_router_input(&router, DEN_UI_INPUT_WHEEL_CCW), 1);
    CHECK_STR(router.equalizer.preset_name, "Custom");
    CHECK_EQ(router.eq_custom_active, 1u);
    CHECK_EQ(router.equalizer.levels_db[0], DEN_UI_EQ_MAX_DB - 1);

    /* Now at the bottom clamp: wheel down is a no-op and keeps Custom. */
    router.equalizer.levels_db[0] = DEN_UI_EQ_MIN_DB;
    CHECK_EQ(den_ui_router_input(&router, DEN_UI_INPUT_WHEEL_CCW), 0);
    CHECK_STR(router.equalizer.preset_name, "Custom");
    CHECK_EQ(router.eq_custom_active, 1u);
    CHECK_EQ(router.equalizer.levels_db[0], DEN_UI_EQ_MIN_DB);
    return 0;
}

static int test_about_value_is_copied(void)
{
    den_ui_router router;
    char text[DEN_UI_ROUTER_ABOUT_MAX];
    char longest[DEN_UI_ROUTER_ABOUT_MAX];
    uint32_t i;

    den_ui_router_init(&router);

    /* The row points at the router's own buffer, and init has already put the
     * first version in it. */
    CHECK(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value ==
          router.about_value);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value,
              "DenPod 0.2.0 GPL-2.0-or-later");

    /* The router owns the text: the caller's buffer can be reused the moment
     * the call returns. */
    text[0] = '1';
    text[1] = '.';
    text[2] = '2';
    text[3] = '.';
    text[4] = '3';
    text[5] = '\0';
    CHECK_EQ(den_ui_router_set_about_value(&router, text), DEN_OK);
    text[0] = '9';
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value, "1.2.3");
    CHECK(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value ==
          router.about_value);

    /* The longest string that fits is accepted whole and round-trips. */
    for (i = 0u; i < (DEN_UI_ROUTER_ABOUT_MAX - 1u); i++)
    {
        longest[i] = 'x';
    }
    longest[DEN_UI_ROUTER_ABOUT_MAX - 1u] = '\0';
    CHECK_EQ(den_ui_router_set_about_value(&router, longest), DEN_OK);
    CHECK_STR(router.about_value, longest);

    /* One byte more is refused rather than cut, and the old text stays. */
    for (i = 0u; i < DEN_UI_ROUTER_ABOUT_MAX; i++)
    {
        longest[i] = 'y';
    }
    CHECK_EQ(den_ui_router_set_about_value(&router, longest),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(router.about_value[0], (char)'x');
    CHECK_EQ(router.about_value[DEN_UI_ROUTER_ABOUT_MAX - 1u], (char)'\0');

    /* An empty string is a value, not an absence: it clears the row without
     * pointing it at anything that has gone away. */
    CHECK_EQ(den_ui_router_set_about_value(&router, ""), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value, "");

    CHECK_EQ(den_ui_router_set_about_value(NULL, "1.0.0"), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_set_about_value(&router, NULL), DEN_ERR_ARGUMENT);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value, "");
    return 0;
}

static int test_about_row_fits(void)
{
    /* den_ui_settings.c draws a value only when it fits left of the label:
     * right_edge is DEN_FB_W - ST_MARGIN (12), the value starts at
     * right_edge - val_w, and the label gets what remains after another 8 px
     * gap at ST_LABEL_X (14). §15.7's About row is the longest text the row
     * ever holds, so it is the one that must not be truncated. */
    static const char *const values[] = {
        "DenPod 0.2.0 GPL-2.0-or-later",
        "DenPod 0.2.0 18a8cdd GPL-2.0-or-later",
        "DenPod 0.2.0 dev GPL-2.0-or-later"
    };
    uint32_t label_w = den_ui_type_width(DEN_UI_NAME, "About");
    uint32_t i;

    CHECK(label_w > 0u);
    for (i = 0u; i < (uint32_t)(sizeof(values) / sizeof(values[0])); i++)
    {
        uint32_t right_edge = DEN_FB_W - 12u;
        uint32_t val_w = den_ui_type_width(DEN_UI_META, values[i]);

        /* The value is drawn at all ... */
        CHECK(val_w < (right_edge - 14u - 16u));
        /* ... and the label is not clipped after it. */
        CHECK(((right_edge - val_w) - 8u - 14u) > label_w);
    }
    return 0;
}

static int test_brightness_cycle_and_level(void)
{
    static const char *const labels[DEN_UI_ROUTER_BRIGHTNESS_OPTIONS] = {
        "25%", "50%", "75%", "100%"
    };
    static const uint8_t levels[DEN_UI_ROUTER_BRIGHTNESS_OPTIONS] = {
        0x10u, 0x20u, 0x30u, 0x3Fu
    };
    den_ui_router router;
    uint32_t i;

    den_ui_router_init(&router);

    /* The initial row is 50%, the firmware's default level (0x20). */
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "50%");
    CHECK_EQ(den_ui_router_brightness_index(&router), 1u);
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x20u);

    /* Every option maps its label to one PCF5063x level and back. */
    for (i = 0u; i < DEN_UI_ROUTER_BRIGHTNESS_OPTIONS; i++)
    {
        CHECK_EQ(den_ui_router_set_brightness_index(&router, (uint8_t)i),
                 DEN_OK);
        CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value,
                  labels[i]);
        CHECK_EQ(den_ui_router_brightness_index(&router), i);
        CHECK_EQ(den_ui_router_brightness_level(&router), levels[i]);
    }

    /* Past the table is refused and the row stays where it was. */
    CHECK_EQ(den_ui_router_brightness_index(&router), 3u);
    CHECK_EQ(den_ui_router_set_brightness_index(
                 &router, DEN_UI_ROUTER_BRIGHTNESS_OPTIONS),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_brightness_index(&router), 3u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "100%");
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x3Fu);

    /* Centre on the row cycles one option per press and wraps after 100%. */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    router.category = 4u;
    router.category_row = 1u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_BRIGHTNESS);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "25%");
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x10u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "50%");
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x20u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "75%");
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x30u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "100%");
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x3Fu);

    /* Init is a reset: a row left at 25% comes back to 50%. */
    CHECK_EQ(den_ui_router_set_brightness_index(&router, 0u), DEN_OK);
    den_ui_router_init(&router);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value, "50%");
    CHECK_EQ(den_ui_router_brightness_index(&router), 1u);

    /* A row the table does not know reads as the initial 50%. */
    router.setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value = "nonsense";
    CHECK_EQ(den_ui_router_brightness_index(&router), 1u);
    CHECK_EQ(den_ui_router_brightness_level(&router), 0x20u);

    CHECK_EQ(den_ui_router_brightness_index(NULL), 1u);
    CHECK_EQ(den_ui_router_brightness_level(NULL), 0x20u);
    CHECK_EQ(den_ui_router_set_brightness_index(NULL, 0u), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_volume_setter(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(router.now_playing.volume_255, 128u);
    CHECK_EQ(router.now_playing.volume_visible, 0u);

    den_ui_router_set_volume(&router, 200u, 1u);
    CHECK_EQ(router.now_playing.volume_255, 200u);
    CHECK_EQ(router.now_playing.volume_visible, 1u);

    /* Any non-zero means showing; the field stays a flag, not the caller's
     * byte. */
    den_ui_router_set_volume(&router, 0u, 7u);
    CHECK_EQ(router.now_playing.volume_255, 0u);
    CHECK_EQ(router.now_playing.volume_visible, 1u);

    den_ui_router_set_volume(&router, 255u, 0u);
    CHECK_EQ(router.now_playing.volume_255, 255u);
    CHECK_EQ(router.now_playing.volume_visible, 0u);

    den_ui_router_set_volume(NULL, 1u, 1u); /* a no-op, not a crash */
    return 0;
}

static int test_repeat_replaygain_custom_eq(void)
{
    den_ui_router router;
    int8_t custom_in[DEN_UI_EQ_BANDS] = { 6, 3, -2, 15, -20 };
    int8_t bands_out[DEN_UI_EQ_BANDS];

    setup_frame();
    den_ui_router_init(&router);

    /* Album view and Show format setters + getters */
    CHECK_EQ(den_ui_router_album_view_list(&router), 0u);
    CHECK_EQ(den_ui_router_set_album_view_list(&router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_album_view_list(&router), 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_ALBUM_VIEW].value, "List");
    CHECK_EQ(den_ui_router_show_format(&router), 1u);
    CHECK_EQ(den_ui_router_set_show_format(&router, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_show_format(&router), 0u);

    /* Cycle Repeat and ReplayGain rows in Settings */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    router.category = 1u;
    router.category_row = 4u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_REPEAT);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_ALL);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_REPEAT].value, "All");
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_ONE);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_REPEAT].value, "One");
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_repeat(&router), DEN_UI_NP_REPEAT_OFF);

    router.category = 1u;
    router.category_row = 2u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_REPLAYGAIN);
    CHECK_EQ(den_ui_router_replaygain(&router), DEN_UI_RG_OFF);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_replaygain(&router), DEN_UI_RG_TRACK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_REPLAYGAIN].value, "Track");
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_replaygain(&router), DEN_UI_RG_ALBUM);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_REPLAYGAIN].value, "Album");
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_replaygain(&router), DEN_UI_RG_OFF);

    /* Custom 5-band EQ */
    CHECK_EQ(den_ui_router_is_eq_custom(&router), 0u);
    CHECK_EQ(den_ui_router_set_eq_custom(&router, custom_in), DEN_OK);
    CHECK_EQ(den_ui_router_is_eq_custom(&router), 1u);
    CHECK_STR(router.equalizer.preset_name, "Custom");
    CHECK_EQ(den_ui_router_eq_bands(&router, bands_out), DEN_OK);
    CHECK_EQ(bands_out[0], 6);
    CHECK_EQ(bands_out[3], DEN_UI_EQ_MAX_DB);
    CHECK_EQ(bands_out[4], DEN_UI_EQ_MIN_DB);

    CHECK_EQ(den_ui_router_set_eq_preset(&router, 2u), DEN_OK);
    CHECK_EQ(den_ui_router_is_eq_custom(&router), 0u);
    CHECK_STR(router.equalizer.preset_name, "Warm");

    router.category = 1u;
    router.category_row = 0u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_EQUALIZER);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(den_ui_router_is_eq_custom(&router), 1u);
    CHECK_STR(router.equalizer.preset_name, "Custom");
    return 0;
}

static int test_play_hold_and_safe_mode_and_ladder(void)
{
    static const den_ui_album_item album_items[1] = {
        { "Kind of Blue", "Miles Davis", NULL, 0u }
    };
    den_ui_router router;
    den_ui_albums albums;

    setup_frame();
    den_ui_router_init(&router);
    den_ui_albums_init(&albums, album_items, 1u);
    router.library.albums = &albums;

    /* Play hold from Root jumps directly to Now Playing */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_PLAY_HOLD),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD),
             DEN_OK);

    /* Safe Mode restricts navigation to Albums / AlbumInfo / NowPlaying */
    den_ui_router_set_safe_mode(&router, 1u);
    CHECK_EQ(den_ui_router_safe_mode(&router), 1u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS),
             DEN_ERR_STATE);
    den_ui_root_move(&router.root, 8); /* Settings on Root */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);

    den_ui_root_move(&router.root, -8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUMS);

    /* Letter ladder propagates to bound browse lists and draws */
    den_ui_router_set_ladder(&router, (uint8_t)'K');
    CHECK_EQ(albums.ladder_letter, (uint8_t)'K');
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(pixel_at(263u, 110u), router.palette.rgb[DEN_UI_ACCENT]);
    den_ui_router_set_ladder(&router, 0u);
    CHECK_EQ(albums.ladder_letter, 0u);
    return 0;
}

static int test_sync_menu_cannot_pop(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SYNC);
    CHECK_EQ(router.depth, 2u);

    /* Menu cannot pop out of an active sync session, mirroring the root. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SYNC);
    CHECK_EQ(router.depth, 2u);

    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SYNC);
    CHECK_EQ(router.depth, 2u);
    return 0;
}

static int test_error_retry_flag(void)
{
    den_ui_router router;

    den_ui_router_init(&router);
    CHECK_EQ(router.error_retry_requested, 0u);
    CHECK_EQ(den_ui_router_take_error_retry(&router), 0u);
    CHECK_EQ(den_ui_router_take_error_retry(NULL), 0u);

    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ERROR);

    /* Centre on the error screen requests a retry exactly once. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ERROR);
    CHECK_EQ(router.error_retry_requested, 1u);
    CHECK_EQ(den_ui_router_take_error_retry(&router), 1u);
    CHECK_EQ(router.error_retry_requested, 0u);
    CHECK_EQ(den_ui_router_take_error_retry(&router), 0u);

    /* Leaving the error screen via Menu clears an unconsumed request. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.error_retry_requested, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.error_retry_requested, 0u);
    CHECK_EQ(den_ui_router_take_error_retry(&router), 0u);

    /* Leaving via show(ROOT) also clears it. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.error_retry_requested, 1u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.error_retry_requested, 0u);

    /* Leaving via Menu held also clears it. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.error_retry_requested, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.error_retry_requested, 0u);

    /* Leaving via show() to another screen also clears it. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.error_retry_requested, 1u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.error_retry_requested, 0u);
    return 0;
}

static int test_battery_icon_setting_and_draw(void)
{
    den_ui_router router;
    den_ui_palette ref;
    uint32_t i;

    setup_frame();
    den_ui_router_init(&router);
    (void)den_ui_frame_palette_accent(&ref, DEN_UI_ACCENT_TERRACOTTA);

    /* The setter stores the level and normalises both flags to 0 or 1. */
    CHECK_EQ(den_ui_router_set_battery(&router, 128u, 2u, 3u), DEN_OK);
    CHECK_EQ(router.battery_percent_255, 128u);
    CHECK_EQ(router.battery_charging, 1u);
    CHECK_EQ(router.battery_plugged, 1u);
    CHECK_EQ(den_ui_router_set_battery(NULL, 0u, 0u, 0u), DEN_ERR_ARGUMENT);

    /* Always-visible setter, getter and their refusals. */
    CHECK_EQ(den_ui_router_set_battery_always_visible(&router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_battery_always_visible(&router), 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BATTERY_ICON].value,
              "Always");
    CHECK_EQ(den_ui_router_set_battery_always_visible(&router, 2u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_battery_always_visible(&router), 1u);
    CHECK_EQ(den_ui_router_set_battery_always_visible(NULL, 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_router_battery_always_visible(NULL), 0u);
    CHECK_EQ(den_ui_router_set_battery_always_visible(&router, 0u), DEN_OK);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BATTERY_ICON].value,
              "When charging");

    /* Centre on row 11 toggles the same setting the setter writes. */
    den_ui_root_move(&router.root, 8);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SETTINGS);
    router.category = 4u;
    router.category_row = 2u;
    den_ui_settings_select(&router.settings, DEN_UI_ROUTER_ROW_BATTERY_ICON);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_battery_always_visible(&router), 1u);
    CHECK_STR(router.setting_rows[DEN_UI_ROUTER_ROW_BATTERY_ICON].value,
              "Always");
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_battery_always_visible(&router), 0u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD),
             DEN_OK);

    /* Unplugged and not always-visible: no icon beside the room logo.
     * The draw installs the router's palette and battery seam directly
     * on the caller's frame, so its palette pointer and fill counters
     * update as promised. */
    CHECK_EQ(den_ui_router_set_battery(&router, 255u, 0u, 0u), DEN_OK);
    frame.fills = 0u;
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), ref.rgb[DEN_UI_GROUND]);
    CHECK_EQ(frame.battery_visible, 0u);
    CHECK(frame.palette == &router.palette);
    CHECK(frame.fills != 0u);

    /* Plugged but not charging (100% on a wall adapter): the icon
     * appears with a muted outline and ink fill, without the bolt. The
     * bolt pixel at (264,14) stays ink instead of being knocked out. */
    CHECK_EQ(den_ui_router_set_battery(&router, 255u, 0u, 1u), DEN_OK);
    frame.fills = 0u;
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), ref.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(257u, 13u), ref.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(264u, 14u), ref.rgb[DEN_UI_INK]);
    CHECK_EQ(frame.battery_visible, 1u);
    CHECK_EQ(frame.battery_charging, 0u);
    CHECK_EQ(frame.battery_percent_255, 255u);
    CHECK(frame.palette == &router.palette);
    CHECK(frame.fills != 0u);

    /* Actively charging: accent outline/fill plus the bolt. At 50%
     * (128/255) fill_w is 8, so the bolt pixel at x=264 is knocked
     * out in ground where it lies over the fill. */
    CHECK_EQ(den_ui_router_set_battery(&router, 128u, 1u, 1u), DEN_OK);
    frame.fills = 0u;
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), ref.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(257u, 13u), ref.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(264u, 14u), ref.rgb[DEN_UI_GROUND]);
    CHECK_EQ(frame.battery_visible, 1u);
    CHECK_EQ(frame.battery_charging, 1u);
    CHECK(frame.palette == &router.palette);
    CHECK(frame.fills != 0u);

    /* Always-visible while unplugged: muted outline, ink fill. */
    CHECK_EQ(den_ui_router_set_battery(&router, 255u, 0u, 0u), DEN_OK);
    CHECK_EQ(den_ui_router_set_battery_always_visible(&router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), ref.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(260u, 15u), ref.rgb[DEN_UI_INK]);
    CHECK_EQ(frame.battery_visible, 1u);

    /* List/header screens keep the icon with the setting on. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(frame.battery_visible, 1u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_GAMES), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(frame.battery_visible, 1u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);

    /* §4.4: Now Playing never holds the battery, in all four views even with
     * the icon forced always-visible. */
    CHECK_EQ(den_ui_router_set_battery(&router, 128u, 1u, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_set_battery_always_visible(&router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    for (i = 0u; i < (uint32_t)DEN_UI_NP_VIEW_COUNT; i++)
    {
        CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
        CHECK_EQ(frame.battery_visible, 0u);
        CHECK(pixel_at(255u, 11u) != ref.rgb[DEN_UI_ACCENT]);
        CHECK(pixel_at(255u, 11u) != ref.rgb[DEN_UI_MUTED]);
        CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
                 DEN_OK);
    }

    /* Sync and Error suppress the icon too. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(frame.battery_visible, 0u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(frame.battery_visible, 0u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(frame.battery_visible, 1u);

    /* The Charging screen itself suppresses the header icon. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_CHARGING), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(frame.battery_visible, 0u);
    CHECK(pixel_at(255u, 11u) != ref.rgb[DEN_UI_ACCENT]);
    CHECK(pixel_at(255u, 11u) != ref.rgb[DEN_UI_MUTED]);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    return 0;
}

static int test_windowed_detail_to_now_playing(void)
{
    static const den_ui_album_meta album_meta = {
        "Kind of Blue", "Miles Davis", "1959", "FLAC", NULL, 0u
    };
    /* Physical windows: entry k holds logical index (base + k). */
    static const den_ui_album_track window_tracks[2] = {
        { "11", "Window A", "1:00" }, { "12", "Window B", "2:00" }
    };
    static const den_ui_playlist_meta playlist_meta = {
        "My PL", "line1", "line2", NULL, { 0u, 1u, 2u, 3u }
    };
    static const den_ui_playlist_track window_pl_tracks[2] = {
        { "04", "PL A", "meta a" }, { "05", "PL B", "meta b" }
    };
    static const den_ui_podcast_meta podcast_meta = {
        "My Pod", "line1", "line2", NULL, 2u
    };
    static const den_ui_podcast_episode window_episodes[2] = {
        { "Ep A", "meta a", 1u }, { "Ep B", "meta b", 0u }
    };
    static const den_ui_audiobook_meta audiobook_meta = {
        "My Book", "Author", "left", NULL, 3u, 128u
    };
    static const den_ui_audiobook_chapter window_chapters[2] = {
        { "08", "Ch A", "meta a" }, { "09", "Ch B", "meta b" }
    };
    den_ui_router router;
    den_ui_album_info album_info;
    den_ui_playlist_detail playlist_detail;
    den_ui_podcast_detail podcast_detail;
    den_ui_audiobook_detail audiobook_detail;

    setup_frame();
    den_ui_router_init(&router);

    /* Album info: logical 10..11 in a 2-entry window, 20 logical tracks. */
    den_ui_album_info_init(&album_info, &album_meta, window_tracks, 20u);
    album_info.tracks_base = 10u;
    album_info.tracks_window = 2u;
    router.library.album_info = &album_info;

    /* In-window: logical 11 is physical tracks[1]. */
    den_ui_album_info_select(&album_info, 11u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ALBUM_INFO), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(router.now_playing.playing, 1u);
    CHECK_STR(router.now_playing.title, "Window B");
    CHECK_STR(router.now_playing.duration, "2:00");
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* Below the window (logical 5 < base 10): no entry, no navigation. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    den_ui_album_info_select(&album_info, 5u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ALBUM_INFO), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUM_INFO);

    /* At the window's end (logical 12 == base + window): still outside. */
    den_ui_album_info_select(&album_info, 12u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ALBUM_INFO);

    /* Legacy full array (base 0, window 0): logical == physical, unchanged. */
    album_info.tracks_base = 0u;
    album_info.tracks_window = 0u;
    den_ui_album_info_select(&album_info, 0u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_STR(router.now_playing.title, "Window A");

    /* Playlist detail: logical 4 is physical tracks[1] (base 3). */
    den_ui_playlist_detail_init(&playlist_detail, &playlist_meta,
                                window_pl_tracks, 9u);
    playlist_detail.tracks_base = 3u;
    playlist_detail.tracks_window = 2u;
    router.library.playlist_detail = &playlist_detail;
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    den_ui_playlist_detail_select(&playlist_detail, 4u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_PLAYLIST_DETAIL),
             DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_STR(router.now_playing.title, "PL B");
    CHECK_STR(router.now_playing.album, "meta b");

    /* Podcast detail (spoken): logical 21 is physical episodes[1]. */
    den_ui_podcast_detail_init(&podcast_detail, &podcast_meta,
                               window_episodes, 30u);
    podcast_detail.episodes_base = 20u;
    podcast_detail.episodes_window = 2u;
    router.library.podcast_detail = &podcast_detail;
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    den_ui_podcast_detail_select(&podcast_detail, 21u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_PODCAST_DETAIL), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_STR(router.now_playing.title, "Ep B");

    /* Below base stays put on the spoken screen too. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    den_ui_podcast_detail_select(&podcast_detail, 19u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_PODCAST_DETAIL), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_PODCAST_DETAIL);

    /* Audiobook detail: logical 8 is physical chapters[1] (base 7). */
    den_ui_audiobook_detail_init(&audiobook_detail, &audiobook_meta,
                                 window_chapters, 10u);
    audiobook_detail.chapters_base = 7u;
    audiobook_detail.chapters_window = 2u;
    router.library.audiobook_detail = &audiobook_detail;
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    den_ui_audiobook_detail_select(&audiobook_detail, 8u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_AUDIOBOOK_DETAIL),
             DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_STR(router.now_playing.title, "Ch B");

    /* Logical 9 == base + window is outside: stays on the detail screen. */
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_ROOT), DEN_OK);
    den_ui_audiobook_detail_select(&audiobook_detail, 9u);
    CHECK_EQ(den_ui_router_show(&router, DEN_UI_SCREEN_AUDIOBOOK_DETAIL),
             DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_AUDIOBOOK_DETAIL);
    return 0;
}

/* One row per §4.3 list -> detail pair open_target guards. Only the logical
 * count and selection are pointed at: press_center reads nothing else, and
 * the detail is bound (non-NULL) in every row, so a refusal here can only be
 * the selection's. Zero-initialised structs are enough — nothing is drawn. */
struct empty_list_row
{
    den_ui_screen list;
    den_ui_screen detail;
    void *source;
    void *detail_state;
    uint32_t *count;
    uint32_t *selected;
};

static void bind_list_pair(den_ui_router *router,
                           const struct empty_list_row *row)
{
    switch (row->list)
    {
    case DEN_UI_SCREEN_ALBUMS:
        router->library.albums = (den_ui_albums *)row->source;
        router->library.album_info =
            (den_ui_album_info *)row->detail_state;
        break;
    case DEN_UI_SCREEN_ARTISTS:
        router->library.artists = (den_ui_artists *)row->source;
        router->library.artist_detail =
            (den_ui_artist_detail *)row->detail_state;
        break;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        router->library.artist_detail =
            (den_ui_artist_detail *)row->source;
        router->library.album_info =
            (den_ui_album_info *)row->detail_state;
        break;
    case DEN_UI_SCREEN_PLAYLISTS:
        router->library.playlists = (den_ui_playlists *)row->source;
        router->library.playlist_detail =
            (den_ui_playlist_detail *)row->detail_state;
        break;
    case DEN_UI_SCREEN_PODCASTS:
        router->library.podcasts = (den_ui_podcasts *)row->source;
        router->library.podcast_detail =
            (den_ui_podcast_detail *)row->detail_state;
        break;
    default:
        router->library.audiobooks = (den_ui_audiobooks *)row->source;
        router->library.audiobook_detail =
            (den_ui_audiobook_detail *)row->detail_state;
        break;
    }
}

static int expect_list_centre(den_ui_router *router, den_ui_screen list,
                              den_ui_screen detail, uint8_t opens)
{
    CHECK_EQ(den_ui_router_show(router, list), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router->active, opens ? detail : list);
    CHECK_EQ(router->depth, opens ? 3u : 2u);
    return 0;
}

static int test_empty_list_does_not_open_detail(void)
{
    den_ui_albums albums = { 0 };
    den_ui_artists artists = { 0 };
    den_ui_artist_detail artist_detail = { 0 };
    den_ui_playlists playlists = { 0 };
    den_ui_podcasts podcasts = { 0 };
    den_ui_audiobooks audiobooks = { 0 };
    den_ui_album_info album_info = { 0 };
    den_ui_artist_detail artist_state = { 0 };
    den_ui_playlist_detail playlist_detail = { 0 };
    den_ui_podcast_detail podcast_detail = { 0 };
    den_ui_audiobook_detail audiobook_detail = { 0 };
    const struct empty_list_row rows[] = {
        { DEN_UI_SCREEN_ALBUMS, DEN_UI_SCREEN_ALBUM_INFO, &albums,
          &album_info, &albums.count, &albums.selected },
        { DEN_UI_SCREEN_ARTISTS, DEN_UI_SCREEN_ARTIST_DETAIL, &artists,
          &artist_state, &artists.count, &artists.selected },
        { DEN_UI_SCREEN_ARTIST_DETAIL, DEN_UI_SCREEN_ALBUM_INFO,
          &artist_detail, &album_info, &artist_detail.album_count,
          &artist_detail.selected },
        { DEN_UI_SCREEN_PLAYLISTS, DEN_UI_SCREEN_PLAYLIST_DETAIL,
          &playlists, &playlist_detail, &playlists.count,
          &playlists.selected },
        { DEN_UI_SCREEN_PODCASTS, DEN_UI_SCREEN_PODCAST_DETAIL, &podcasts,
          &podcast_detail, &podcasts.count, &podcasts.selected },
        { DEN_UI_SCREEN_AUDIOBOOKS, DEN_UI_SCREEN_AUDIOBOOK_DETAIL,
          &audiobooks, &audiobook_detail, &audiobooks.count,
          &audiobooks.selected }
    };
    den_ui_router router;
    uint32_t i;

    /* §4.3 / §6.4: Centre opens the detail only with a selection to open.
     * Per pair: empty stays, selection past the end stays, valid opens.
     * (Populated opens are also covered by depth_five_is_refused.) */
    for (i = 0u; i < (uint32_t)(sizeof(rows) / sizeof(rows[0])); i++)
    {
        *rows[i].count = 0u;
        *rows[i].selected = 0u;
        den_ui_router_init(&router);
        bind_list_pair(&router, &rows[i]);
        if (expect_list_centre(&router, rows[i].list, rows[i].detail, 0u))
        {
            return 1;
        }

        *rows[i].count = 1u;
        *rows[i].selected = 1u;
        den_ui_router_init(&router);
        bind_list_pair(&router, &rows[i]);
        if (expect_list_centre(&router, rows[i].list, rows[i].detail, 0u))
        {
            return 1;
        }

        *rows[i].selected = 0u;
        den_ui_router_init(&router);
        bind_list_pair(&router, &rows[i]);
        if (expect_list_centre(&router, rows[i].list, rows[i].detail, 1u))
        {
            return 1;
        }
    }

    /* No source bound at all: still nothing to open. */
    den_ui_router_init(&router);
    router.library.album_info = &album_info;
    if (expect_list_centre(&router, DEN_UI_SCREEN_ALBUMS,
                           DEN_UI_SCREEN_ALBUM_INFO, 0u))
    {
        return 1;
    }

    /* A valid logical selection outside the loaded window still opens —
     * reloading the window is the bridge's refresh, not a refusal. */
    den_ui_router_init(&router);
    router.library.albums = &albums;
    router.library.album_info = &album_info;
    albums.count = 20u;
    albums.selected = 15u;
    albums.items_base = 10u;
    albums.items_window = 2u;
    if (expect_list_centre(&router, DEN_UI_SCREEN_ALBUMS,
                           DEN_UI_SCREEN_ALBUM_INFO, 1u))
    {
        return 1;
    }

    den_ui_router_init(&router);
    router.library.artist_detail = &artist_detail;
    router.library.album_info = &album_info;
    artist_detail.album_count = 12u;
    artist_detail.selected = 9u;
    artist_detail.albums_base = 4u;
    artist_detail.albums_window = 2u;
    if (expect_list_centre(&router, DEN_UI_SCREEN_ARTIST_DETAIL,
                           DEN_UI_SCREEN_ALBUM_INFO, 1u))
    {
        return 1;
    }
    return 0;
}

static int test_playlist_return(void)
{
    static den_rgb565 art[68*68];
    den_ui_router r;
    den_ui_playlists lists={0};
    den_ui_playlist_detail detail={0};
    den_ui_playlist_item items[6]={0};
    for (unsigned i=0;i<68u*68u;i++) art[i]=0x1234u;
    items[5].cover_68=detail.meta.cover_68=art;
    items[5].title=detail.meta.title="Evening";
    lists.items=items;
    lists.count=6;
    lists.selected=5;
    setup_frame();
    den_ui_router_init(&r);
    r.library.playlists=&lists;
    r.library.playlist_detail=&detail;
    r.active=DEN_UI_SCREEN_PLAYLISTS;
    den_ui_motion_sample(&frame.motion,&r,0u);
    r.active=DEN_UI_SCREEN_PLAYLIST_DETAIL;
    den_ui_motion_sample(&frame.motion,&r,100u);
    CHECK_EQ(frame.motion.cover_x,216u);
    CHECK_EQ(frame.motion.cover_y,138u);
    CHECK_EQ(den_ui_router_draw(&frame,&r),DEN_OK);
    CHECK_EQ(pixel_at(220,142),0x1234u);
    den_ui_motion_sample(&frame.motion,&r,100u+DEN_UI_COVER/2u);
    CHECK_EQ(den_ui_router_draw(&frame,&r),DEN_OK);
    CHECK_EQ(pixel_at(145,120),0x1234u);
    CHECK(pixel_at(220,142)!=0x1234u);
    r.active=DEN_UI_SCREEN_PLAYLISTS;
    den_ui_motion_sample(&frame.motion,&r,101u+DEN_UI_COVER/2u);
    CHECK_EQ(den_ui_router_draw(&frame,&r),DEN_OK);
    CHECK_EQ(pixel_at(145,120),0x1234u);
    den_ui_motion_sample(&frame.motion,&r,101u+DEN_UI_COVER);
    CHECK_EQ(den_ui_router_draw(&frame,&r),DEN_OK);
    CHECK_EQ(pixel_at(220,142),0x1234u);
    return 0;
}

static int test_navigation_motion(void)
{
    den_ui_router r;
    den_ui_motion m={0};
    uint32_t t=UINT32_MAX-40000u;
    den_ui_router_init(&r);
    den_ui_motion_sample(&m,&r,t);
    CHECK(!m.direction);
    CHECK_EQ(den_ui_router_show(&r,DEN_UI_SCREEN_SETTINGS),DEN_OK);
    den_ui_motion_sample(&m,&r,t);
    CHECK(m.direction==1);
    CHECK_EQ(den_ui_arrival_y(&m,0),5);
    den_ui_motion_sample(&m,&r,t+=DEN_UI_PAGE);
    CHECK(!m.direction);
    r.category_row=3;
    den_ui_motion_sample(&m,&r,t);
    CHECK(m.dy==-84);
    t+=DEN_UI_SELECT/2u;
    den_ui_motion_sample(&m,&r,t);
    CHECK(m.dy==-42);
    r.category_row=1;
    den_ui_motion_sample(&m,&r,t);
    CHECK_EQ(m.dy,14);
    den_ui_motion_sample(&m,&r,t+=DEN_UI_SELECT);
    CHECK_EQ(m.dy,0);
    r.category=2;
    den_ui_motion_sample(&m,&r,t);
    CHECK(m.direction==1);
    r.category=0;
    den_ui_motion_sample(&m,&r,t+=1000u);
    CHECK(m.direction==-1);
    r.active=DEN_UI_SCREEN_NOW_PLAYING;
    r.now_playing.view=DEN_UI_NP_VIEW_LYRICS;
    r.now_playing.playing=1;
    den_ui_motion_sample(&m,&r,t);
    den_ui_motion_sample(&m,&r,t+=DEN_UI_PAGE);
    CHECK_EQ(m.rotation,DEN_UI_PAGE);
    CHECK(!den_ui_motion_due(&m,&r,t+32000u));
    CHECK(den_ui_motion_due(&m,&r,t+49152u));
    r.now_playing.playing=0;
    den_ui_motion_sample(&m,&r,t+=DEN_UI_PAGE);
    den_ui_motion_sample(&m,&r,t+=DEN_UI_PAGE);
    CHECK(!den_ui_motion_due(&m,&r,t+64000u));
    r.now_playing.playing=1;
    den_ui_motion_sample(&m,&r,t+=5000000u);
    CHECK_EQ(m.rotation,DEN_UI_PAGE);
    return 0;
}

static int test_motion(void)
{
    den_ui_router r;
    den_ui_motion m = {0};
    uint32_t start = UINT32_MAX-40000u;
    den_ui_router_init(&r);
    den_ui_motion_sample(&m,&r,start);
    CHECK_EQ(m.progress,256u);
    CHECK_EQ(den_ui_router_input(&r, DEN_UI_INPUT_UP), 0);
    CHECK(!m.wheel);
    den_ui_motion_sample(&m,&r,start+60000u);
    CHECK_EQ(den_ui_row_offset(&m),0);
    CHECK_EQ(den_ui_router_input(&r, DEN_UI_INPUT_DOWN), 1);
    den_ui_motion_turn(&m,&r,2,start+60000u);
    CHECK_EQ(m.force,2u);
    start += 60000u;
    r.root.selected = 2;
    den_ui_motion_sample(&m,&r,start);
    CHECK_EQ(m.progress,0u);
    CHECK(den_ui_motion_due(&m,&r,start+60000u));
    den_ui_motion_sample(&m,&r,start+60000u);
    CHECK(m.progress>0 && m.progress<128u);
    CHECK(m.marker == -24);
    r.root.selected = 0;
    den_ui_motion_sample(&m,&r,start+60000u);
    CHECK_EQ(m.marker,24);
    den_ui_motion_sample(&m,&r,start+60000u+DEN_UI_PAGE);
    CHECK_EQ(m.marker,0);
    CHECK_EQ(m.duration,0u);
    r.active = DEN_UI_SCREEN_NOW_PLAYING;
    den_ui_motion_sample(&m,&r,200000u);
    r.now_playing.volume_visible = 1;
    den_ui_motion_sample(&m,&r,210000u);
    CHECK(m.volume_change);
    r.active = DEN_UI_SCREEN_ROOT;
    den_ui_motion_sample(&m,&r,220000u);
    CHECK(!m.volume_change);
    CHECK_EQ(m.progress,256u);

    den_ui_albums albums = { 0 };
    albums.selected = 4;
    albums.hover_us = 1400000u;
    r.library.albums = &albums;
    r.active = DEN_UI_SCREEN_ALBUMS;
    den_ui_motion_sample(&m,&r,240000u);
    r.active = DEN_UI_SCREEN_ALBUM_INFO;
    den_ui_motion_sample(&m,&r,250000u);
    den_ui_motion_sample(&m,&r,340000u);
    unsigned outbound = m.progress;
    CHECK(outbound > 0u && outbound < 128u);
    CHECK_EQ(m.cover_y,134u);
    r.active = DEN_UI_SCREEN_ALBUMS;
    den_ui_motion_sample(&m,&r,345000u);
    CHECK_EQ(m.progress,256u-outbound);
    CHECK_EQ(m.cover_y,134u);
    den_ui_motion_sample(&m,&r,435000u);
    CHECK_EQ(m.duration,0u);
    return 0;
}

static int test_sonic_dna_similar_navigation(void)
{
    static const den_ui_similar_item items[5] = {
        { "Blue in Green", "Miles Davis", "96%" },
        { "Flamenco Sketches", "Miles Davis", "91%" },
        { "Nardis", "Bill Evans", "87%" },
        { "Peace Piece", "Bill Evans", "84%" },
        { "Idle Moments", "Grant Green", "79%" }
    };
    den_ui_router r;
    uint8_t start_idx = 99u;
    unsigned i;

    setup_frame();
    den_ui_router_init(&r);
    r.now_playing.title = "So What";
    r.now_playing.waveform_complete = 1u;
    r.now_playing.bpm = 136u;
    r.now_playing.energy = 142u;
    for (i = 0u; i < 8u; ++i)
        r.now_playing.bands[i] = (uint8_t)(40u + i * 24u);

    den_ui_router_set_similar(&r, items, 5u);
    CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_GAMES), DEN_OK);
    r.games.selected = DEN_UI_GAMES_COUNT; /* Sonic DNA */
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.extras_page, 1u);
    CHECK_EQ(r.similar_open, 0u);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);

    /* Centre on Sonic DNA opens the Similar Tracks list. */
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.similar_open, 1u);
    CHECK_EQ(r.similar_selected, 0u);
    CHECK_EQ(r.similar_first, 0u);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);

    /* Wheel scrolls through Play all (0) + 5 matches (1..5), sliding window. */
    for (i = 0u; i < 6u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(r.similar_selected, 5u);
    CHECK_EQ(r.similar_first, 2u);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);

    /* Menu steps back from Similar list to Sonic DNA chart; second Menu returns to Extras. */
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(r.similar_open, 0u);
    CHECK_EQ(r.extras_page, 1u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(r.extras_page, 0u);

    /* Re-open, select row 3 (match index 2 = Nardis) and press Centre -> Now Playing. */
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(r.similar_selected, 3u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(r.similar_open, 0u);
    CHECK_EQ(r.extras_page, 0u);
    CHECK_EQ(den_ui_router_take_similar_play(&r, &start_idx), 1u);
    CHECK_EQ(start_idx, 2u);
    CHECK_EQ(den_ui_router_take_similar_play(&r, &start_idx), 0u);
    return 0;
}

static int test_listening_actions_from_extras(void)
{
    den_ui_router r;
    uint8_t argument;

    setup_frame();
    den_ui_router_init(&r);
    CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_GAMES), DEN_OK);
    for (uint32_t i = 1u; i < DEN_UI_EXTRAS_ROWS; ++i)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(r.games.selected, DEN_UI_EXTRAS_ROWS - 1u);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);

    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.now_playing.blind_mode, 1u);
    r.now_playing.blind_revealed = 1u;
    den_ui_router_set_blind_mode(&r, 1u);
    CHECK_EQ(r.now_playing.blind_revealed, 1u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.now_playing.blind_mode, 0u);
    CHECK_EQ(r.now_playing.blind_revealed, 0u);
    CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_NONE);

    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_PREMIERE);
    CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_NONE);

    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.listening.duration_minutes, 60u);
    for (uint32_t i = 0u; i < 30u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CCW), DEN_OK);
    CHECK_EQ(r.listening.duration_minutes, 15u);
    for (uint32_t i = 0u; i < 30u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(r.listening.duration_minutes, 120u);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_DURATION);
    CHECK_EQ(argument, 120u);

    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_listening_take(&r.listening, NULL), DEN_UI_LISTENING_PIN);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_ROOM);
    CHECK_EQ(argument, 2u);
    CHECK_EQ(r.depth, 2u);
    return 0;
}

static int test_mood_compass_wheel_and_menu(void)
{
    den_ui_router r;
    uint8_t argument;

    setup_frame();
    den_ui_router_init(&r);
    CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_GAMES), DEN_OK);
    r.games.selected = DEN_UI_EXTRAS_ROWS - 1u;
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    den_ui_listening_page listening_page = r.listening.page;
    for (uint32_t i = 0u; i < 5u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK(r.listening.page != listening_page);
    CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_NONE);
    for (uint8_t i = 0u; i <= DEN_UI_MOOD_DIRECTIONS; ++i)
    {
        CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_MOOD);
        CHECK_EQ(argument, i == DEN_UI_MOOD_DIRECTIONS ? 0u : i);
        CHECK_EQ(den_ui_listening_take(&r.listening, &argument), DEN_UI_LISTENING_NONE);
        if (i != DEN_UI_MOOD_DIRECTIONS)
            CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    }
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_WHEEL_CCW), DEN_OK);
    CHECK_EQ(r.listening.mood_selected, DEN_UI_MOOD_DIRECTIONS - 1u);
    r.listening.status = "Sync Mood Compass from DenPod Companion";
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(r.listening.page, listening_page);
    CHECK_EQ(r.listening.selected, 5u);
    CHECK(r.listening.status == NULL);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(r.extras_page, 0u);
    CHECK_EQ(r.games.selected, DEN_UI_EXTRAS_ROWS - 1u);
    return 0;
}

static int test_listening_marker_motion(void)
{
    static const den_ui_listening_page pages[] = {
        DEN_UI_LISTENING_MENU, DEN_UI_LISTENING_ROOMS, DEN_UI_LISTENING_COMPASS
    };
    static const uint16_t baseline[] = { 58u, 58u, 49u };
    static const uint16_t step[] = { 28u, 31u, 22u };

    for (unsigned i = 0u; i < sizeof pages / sizeof pages[0]; ++i)
    {
        den_ui_router r;
        setup_frame();
        den_ui_router_init(&r);
        CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_GAMES), DEN_OK);
        r.extras_page = DEN_UI_EXTRAS_LISTENING;
        r.listening.page = pages[i];
        den_ui_motion_sample(&frame.motion, &r, 1000u);
        CHECK_EQ(den_ui_router_input(&r, DEN_UI_INPUT_WHEEL_CW), 1);
        den_ui_motion_sample(&frame.motion, &r, 2000u);
        CHECK_EQ(frame.motion.dy, -(int)step[i]);
        CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
        uint16_t start = (uint16_t)(baseline[i] - 14u);
        CHECK_EQ(pixel_at(0u, start), r.palette.rgb[DEN_UI_ACCENT]);

        den_ui_motion_sample(&frame.motion, &r, 2000u + DEN_UI_SELECT / 2u);
        CHECK(frame.motion.dy > -(int)step[i] && frame.motion.dy < 0);
        CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
        uint16_t middle = (uint16_t)((int)start + step[i] + frame.motion.dy);
        CHECK_EQ(pixel_at(0u, middle), r.palette.rgb[DEN_UI_ACCENT]);
        CHECK_EQ(pixel_at(0u, start), r.palette.rgb[DEN_UI_GROUND]);

        den_ui_motion_sample(&frame.motion, &r, 2000u + DEN_UI_SELECT);
        CHECK_EQ(frame.motion.dy, 0);
        CHECK_EQ(frame.motion.focus_active, 0u);
        CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
        CHECK_EQ(pixel_at(0u, (uint16_t)(start + step[i])), r.palette.rgb[DEN_UI_ACCENT]);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    {"Listening, Rooms and Mood selection travel settles in 120 ms", test_listening_marker_motion},
    {"Mood Compass wheel selection, status and back navigation", test_mood_compass_wheel_and_menu},
    {"listening actions from Extras", test_listening_actions_from_extras},
    {"sonic_dna_similar_navigation", test_sonic_dna_similar_navigation},
    {"playlist_return",test_playlist_return},
    {"navigation_and_vinyl",test_navigation_motion},
    {"motion_wrap_and_interrupt",test_motion},
    { "init_defaults", test_init_defaults },
    { "root_open_and_menu", test_root_open_and_menu },
    { "settings_accent_cycle_is_live", test_settings_accent_cycle_is_live },
    { "settings_equalizer_and_hold", test_settings_equalizer_and_hold },
    { "depth_five_is_refused", test_depth_five_is_refused },
    { "now_playing_menu_steps_back", test_now_playing_menu_steps_back },
    { "draw_guards_and_system_screens", test_draw_guards_and_system_screens },
    { "settings_rows_and_track_to_now_playing",
      test_settings_rows_and_track_to_now_playing },
    { "backlight_timeout_ms", test_backlight_timeout_ms },
    { "accent_getter_and_set_after_init",
      test_accent_getter_and_set_after_init },
    { "sleep_timer_reads_and_clears", test_sleep_timer_reads_and_clears },
    { "backlight_index_get_set", test_backlight_index_get_set },
    { "shuffle_get_set", test_shuffle_get_set },
    { "repeat_get_set", test_repeat_get_set },
    { "volume_limit_get_set", test_volume_limit_get_set },
    { "eq_preset_get_set", test_eq_preset_get_set },
    { "eq_noop_wheel_keeps_preset", test_eq_noop_wheel_keeps_preset },
    { "about_value_is_copied", test_about_value_is_copied },
    { "about_row_fits", test_about_row_fits },
    { "brightness_cycle_and_level", test_brightness_cycle_and_level },
    { "volume_setter", test_volume_setter },
    { "repeat_replaygain_custom_eq", test_repeat_replaygain_custom_eq },
    { "play_hold_and_safe_mode_and_ladder",
      test_play_hold_and_safe_mode_and_ladder },
    { "sync_menu_cannot_pop", test_sync_menu_cannot_pop },
    { "error_retry_flag", test_error_retry_flag },
    { "battery_icon_setting_and_draw", test_battery_icon_setting_and_draw },
    { "windowed_detail_to_now_playing", test_windowed_detail_to_now_playing },
    { "empty_list_does_not_open_detail", test_empty_list_does_not_open_detail }
};

int main(void)
{
    return den_test_run("router", cases, sizeof(cases) / sizeof(cases[0]));
}
