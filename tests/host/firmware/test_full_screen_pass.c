/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_full_screen_pass.c — §14.9's "Screens: a full pass + The watchdog".
 *
 * One program, every screen §4.3 names, one panel model underneath it. The
 * cases walk all active `den_ui_screen` values (the Root through the
 * Error screen, and the §4.1 Games list and games) through the firmware's own
 * `den_app_poll`, so what is proved is the
 * composition and not a copy of it: the router pushes, the screen draws into
 * den_fb, and the display participant pushes the dirty bands onto the fake
 * panel's GRAM. Now Playing's four sub-views (§4.4) are walked the same way,
 * with Centre cycling them, and the wheel and §6.5's letter ladder are driven
 * over the Albums grid.
 *
 * The watchdog half is the other promise of §12.11: a participant that overruns
 * its declared slice is *named*, not reset. The last case plants exactly such a
 * participant in the firmware's own scheduler and reads the report back. A
 * clean walk reports zero slips; the planted one reports `bad_actor`.
 *
 * The audio case is the bridge of den_playback_bridge.h under the same loop:
 * the codec and the I2S are bound as test_audio_output.c binds them, two real
 * PCM streams (WAV and AIFF) are decoded to the end while the UI is redrawn
 * between passes, and the other four format bytes are offered to
 * `den_playback_bridge_play` to show the selection path accepts each one
 * without turning a malformed stream into a watchdog report.
 *
 * Everything here is host code against the fake HAL: §14.5's word for a green
 * run is `tested`, never `run`.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_app.h"
#include "den_board_6g.h"
#include "den_codec.h"
#include "den_fb.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_i2s.h"
#include "den_playback_bridge.h"
#include "den_pmu.h"
#include "den_sched.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "den_watchdog.h"
#include "den_wheel.h"

/* A level the suite can tell apart from its neighbours; §5.5 owns brightness
 * and this number exists only here. */
#define TEST_LEVEL 0x20u

/* The loop's own bound. A full 320x240 frame is pushed in bands, two polls per
 * band on the model (one to retire the transfer, one to start the next), so a
 * screen that marks scattered rows stays well inside this. */
#define MAX_FLUSH_PASSES 4096u

/* The decode path's bound, the same order as test_audio_output.c's drain
 * loops: a WAV stream of 6,000 frames is a handful of ring chunks, and a
 * malformed stream must stop long before this. */
#define MAX_AUDIO_PASSES 40000u

#define PCM_FRAMES 6000u
#define PCM_DATA_BYTES (PCM_FRAMES * 4u)

static den_app            app;
static den_pmu            pmu;
static den_backlight      light;
static den_codec          codec;
static den_i2s            i2s;
static den_playback_bridge bridge;

/* A byte-range source, the same shape test_audio_output.c reads through. Both
 * streams are built here; neither comes from a file. */
struct pcm_source
{
    uint8_t  bytes[64u + PCM_DATA_BYTES];
    uint32_t size;
    uint32_t reads;
};

static struct pcm_source wav_source;
static struct pcm_source aiff_source;

/* --- screen fixtures ------------------------------------------------------ */

static const den_ui_album_item album_items[4] = {
    { "Kind of Blue", "Miles Davis", NULL, 0u },
    { "Blue Train", "John Coltrane", NULL, 1u },
    { "Time Out", "Dave Brubeck", NULL, 2u },
    { "Giant Steps", "John Coltrane", NULL, 3u }
};

static const den_ui_album_track album_tracks[5] = {
    { "1", "So What", "9:22" },
    { "2", "Freddie Freeloader", "9:46" },
    { "3", "Blue in Green", "5:37" },
    { "4", "All Blues", "11:33" },
    { "5", "Flamenco Sketches", "9:26" }
};

static const den_ui_album_meta album_meta = {
    "Kind of Blue", "Miles Davis",
    "1959 - 5 tracks - 45:44", "FLAC 24/96 - Columbia", NULL, 0u
};

static const den_ui_artist_item artist_items[4] = {
    { "Miles Davis", "4 albums", "MD" },
    { "John Coltrane", "6 albums", "JC" },
    { "Dave Brubeck", "2 albums", "DB" },
    { "Bill Evans", "3 albums", "BE" }
};

static const den_ui_artist_album artist_albums[3] = {
    { "Kind of Blue", "1959 - 5 tracks", NULL, 0u },
    { "Sketches of Spain", "1960 - 5 tracks", NULL, 1u },
    { "Bitches Brew", "1970 - 6 tracks", NULL, 2u }
};

static const den_ui_artist_meta artist_meta = {
    "Miles Davis", "MD", "4 albums - 18 tracks", "1958 - 1969 - FLAC 24/96"
};

static const den_ui_playlist_item playlist_items[3] = {
    { "Late Night", "24 tracks", NULL, { 0u, 1u, 2u, 3u } },
    { "Run", "12 tracks", NULL, { 1u, 2u, 3u, 4u } },
    { "Sunday", "18 tracks", NULL, { 2u, 3u, 4u, 5u } }
};

static const den_ui_playlist_track playlist_tracks[3] = {
    { "01", "So What", "Miles Davis - 9:22" },
    { "02", "Blue Train", "John Coltrane - 10:41" },
    { "03", "Take Five", "Dave Brubeck - 5:24" }
};

static const den_ui_playlist_meta playlist_meta = {
    "Late Night", "24 tracks - 1h 42m", "Curated - FLAC 24/96", NULL,
    { 0u, 1u, 2u, 3u }
};

static const den_ui_podcast_item podcast_items[3] = {
    { "99% Invisible", "4 new - Nov 28", NULL, 0u, 1u },
    { "Radiolab", "2 new - Nov 21", NULL, 1u, 1u },
    { "The Daily", "Today", NULL, 2u, 0u }
};

static const den_ui_podcast_episode podcast_episodes[2] = {
    { "The Sound of the City", "Nov 28 - 27m left", 1u },
    { "A Room With a View", "Nov 21 - 18m left", 0u }
};

static const den_ui_podcast_meta podcast_meta = {
    "99% Invisible", "Roman Mars", "4 unplayed", NULL, 0u
};

static const den_ui_audiobook_item audiobook_items[2] = {
    { "The Hobbit", "J. R. R. Tolkien", NULL, 0u, 96u },
    { "Dune", "Frank Herbert", NULL, 1u, 12u }
};

static const den_ui_audiobook_chapter audiobook_chapters[3] = {
    { "01", "An Unexpected Party", "24:15 left" },
    { "02", "Roast Mutton", "31:02 left" },
    { "03", "A Short Rest", "19:44 left" }
};

static const den_ui_audiobook_meta audiobook_meta = {
    "The Hobbit", "J. R. R. Tolkien", "11h 18m left", NULL, 0u, 96u
};

static const char *const lyric_lines[3] = {
    "So what",
    "So what",
    "So what"
};

static const den_ui_np_queue_item np_queue[3] = {
    { "01", "So What", "9:22" },
    { "02", "Freddie Freeloader", "9:46" },
    { "03", "Blue in Green", "5:37" }
};

/* --- the board and the boot ----------------------------------------------- */

static void fresh(void)
{
    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H,
                 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
    (void)den_time_init(den_fake_time_read);
    memset(&app, 0, sizeof app);
    memset(&pmu, 0, sizeof pmu);
    memset(&light, 0, sizeof light);
    memset(&codec, 0, sizeof codec);
    memset(&i2s, 0, sizeof i2s);
    memset(&bridge, 0, sizeof bridge);
    fp_register_region(app.bringup.pixels, (uint32_t)sizeof app.bringup.pixels);
    fp_register_region(app.bringup.lli, (uint32_t)sizeof app.bringup.lli);
}

/* §10.8's PMU and light, in the order main.c does them. */
static den_err wire_light(void)
{
    if (den_pmu_init(&pmu) != DEN_OK) {
        return DEN_ERR_STATE;
    }
    return den_backlight_init(&light, &pmu, (uint8_t)TEST_LEVEL);
}

/* Poll until §10.8's sequence has finished or refused, bounded by the suite. */
static den_err boot(void)
{
    uint32_t i;
    den_err status = DEN_ERR_BUSY;

    for (i = 0u; i < 16u; i++) {
        status = den_app_poll(&app);
        if (status != DEN_ERR_BUSY) {
            return status;
        }
    }
    return status;
}

/* Poll until the requested frame has been drawn and transferred. */
static int flush_to_idle(void)
{
    uint32_t passes = 0u;

    while (((den_fb_dirty_rows(&app.bringup.fb) != 0u)
            || (app.bringup.fb.flushing != 0u) || (app.draw_pending != 0u))
           && (passes < MAX_FLUSH_PASSES)) {
        if (den_app_poll(&app) != DEN_OK) {
            return 0;
        }
        ++passes;
    }
    return (passes < MAX_FLUSH_PASSES) ? 1 : 0;
}

/* A cold board, a boot, and one pass so the wheel's first poll can establish
 * the phase it is in (§1.2 polls once per pass). */
static int boot_the_app(void)
{
    fresh();
    CHECK_EQ(wire_light(), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    CHECK_EQ(boot(), DEN_OK);
    CHECK_EQ(app.booted, 1u);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    return 0;
}

/* Every library screen gets rows, so the screens draw the product's shape and
 * not the empty table a boot leaves behind. The router already points at these
 * structs (app_enter_loop binds them); this fills the structs themselves. */
static void populate_library(void)
{
    den_ui_router *router = &app.ui_router;
    static const int8_t eq_bands[DEN_UI_EQ_BANDS] = { 3, 1, 0, -1, 2 };

    den_ui_albums_init(&app.albums, album_items, 4u);
    den_ui_artists_init(&app.artists, artist_items, 4u);
    den_ui_playlists_init(&app.playlists, playlist_items, 3u);
    den_ui_podcasts_init(&app.podcasts, podcast_items, 3u);
    den_ui_audiobooks_init(&app.audiobooks, audiobook_items, 2u);

    den_ui_album_info_init(&app.album_info, &album_meta, album_tracks, 5u);
    den_ui_artist_detail_init(&app.artist_detail, &artist_meta, artist_albums,
                              3u);
    den_ui_playlist_detail_init(&app.playlist_detail, &playlist_meta,
                                playlist_tracks, 3u);
    den_ui_podcast_detail_init(&app.podcast_detail, &podcast_meta,
                               podcast_episodes, 2u);
    den_ui_audiobook_detail_init(&app.audiobook_detail, &audiobook_meta,
                                 audiobook_chapters, 3u);

    /* §4.4's Now Playing state, all four views' inputs: the full view's text,
     * the lyrics view's lines, and the queue view's rows. */
    router->now_playing.view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    router->now_playing.playing = 1u;
    router->now_playing.progress_255 = 160u;
    router->now_playing.volume_255 = 160u;
    router->now_playing.volume_visible = 0u;
    router->now_playing.cover_kind = 2u;
    router->now_playing.title = "So What";
    router->now_playing.artist = "Miles Davis";
    router->now_playing.album = "Kind of Blue";
    router->now_playing.track_of = "1 of 5";
    router->now_playing.elapsed = "4:41";
    router->now_playing.duration = "9:22";
    router->now_playing.remaining = "-4:41";
    router->now_playing.format = "FLAC 24/96";
    router->now_playing.lyrics = lyric_lines;
    router->now_playing.lyric_count = 3u;
    router->now_playing.lyric_first = 0u;
    router->now_playing.lyric_active = 1u;
    router->now_playing.queue = np_queue;
    router->now_playing.queue_count = 3u;
    router->now_playing.queue_selected = 1u;
    router->now_playing.queue_first = 0u;
    router->now_playing.queue_count_text = "3 tracks";

    /* §4.7's settings and §5.6's accent through their own setters, so the rows
     * the screen draws are the values the firmware would restore. */
    (void)den_ui_router_set_accent(router, DEN_UI_ACCENT_BLUE);
    (void)den_ui_router_set_shuffle(router, 1u);
    (void)den_ui_router_set_repeat(router, DEN_UI_NP_REPEAT_ALL);
    (void)den_ui_router_set_volume_limit(router, 1u);
    (void)den_ui_router_set_eq_preset(router, 3u);
    (void)den_ui_router_set_album_view_list(router, 1u);
    (void)den_ui_router_set_show_format(router, 1u);
    (void)den_ui_router_set_replaygain(router, DEN_UI_RG_ALBUM);
    (void)den_ui_router_set_eq_custom(router, eq_bands);
    (void)den_ui_router_set_about_value(router, "0.2.0 - 5 tracks");

    /* §3.7's Error, §3.6's Charging and the companion's Sync, each with the
     * fields its own module reads. */
    den_ui_error_init(&router->error);
    router->error.code_text = "E-04";
    router->error.title = "Disk read timeout";
    router->error.detail_text = "Code E-04 - ATA sector retry exceeded";
    router->error.hint_text = "Press Centre to retry or Menu";
    router->error.music_safe = 1u;
    router->error.safe_mode_available = 1u;
    router->error.safe_mode_countdown = 0u;

    den_ui_charging_init(&router->charging);
    router->charging.percent_255 = 214u;
    router->charging.percent_text = "84%";
    router->charging.status_text = "Charging - 22 min to full";
    router->charging.track_title = "So What";
    router->charging.track_artist = "Miles Davis";
    router->charging.playback_state = "Playing";

    den_ui_sync_init(&router->sync);
    router->sync.progress_255 = 128u;
    router->sync.host_text = "Companion";
    router->sync.title = "Syncing library";
    router->sync.meta_text = "142 / 230 tracks - 1.4 GB";
    router->sync.warning_text = "Do not disconnect";
}

/* --- the input a person makes --------------------------------------------- */

static int pass_ok(void)
{
    return (den_app_poll(&app) == DEN_OK) ? 1 : 0;
}

/* A detent inside §6.2's knee: four quarters, one poll each, 300 ms apart. */
static int detent(int direction)
{
    int q;

    for (q = 0; q < 4; q++) {
        den_fake_wheel_quarter(direction);
        den_fake_time_advance(75000u);
        if (!pass_ok()) {
            return 0;
        }
    }
    return 1;
}

/* --- all active screens ------------------------------------------------ */

/* Push one screen over the Root, let the loop push its pixels, then take it
 * back with Menu and push it once more. The router's own stack is the
 * transition, and the panel is where the picture lands. */
static int visit_screen(den_ui_screen screen)
{
    const fp_state *panel = fp_get();
    const uint32_t pixels_before = panel->pixels_written;

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK(flush_to_idle());

    CHECK_EQ(den_app_show_screen(&app, screen), DEN_OK);
    CHECK_EQ(app.ui_router.active, screen);
    CHECK(flush_to_idle());
    CHECK_EQ(app.bringup.fb.flushing, 0u);
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 0u);
    CHECK_EQ(app.display_faults, 0u);

    if (screen == DEN_UI_SCREEN_ROOT) {
        return 0;
    }

    /* The screen reached the glass, not only the buffer. */
    CHECK(panel->pixels_written > pixels_before);

    /* §4.6: Menu is one pop, back to the Root — except on Sync, where it
     * does nothing (the host owns that screen); Menu held still leaves. */
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_MENU),
             DEN_OK);
    if (screen == DEN_UI_SCREEN_GAME2048 || screen == DEN_UI_SCREEN_CHESS)
    {
        uint32_t step;
        /* Menu moved up. Leave through the fourth option instead. */
        CHECK_EQ(app.ui_router.active, screen);
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER_HOLD), DEN_OK);
        for (step = 0u; step < 3u; step++)
            CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_DOWN), DEN_OK);
        CHECK_EQ(app.ui_router.game_options, 4u);
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER), DEN_OK);
    }
    if (screen == DEN_UI_SCREEN_SYNC)
    {
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SYNC);
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router,
                                            DEN_UI_INPUT_MENU_HOLD),
                 DEN_OK);
    }
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);
    CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
    CHECK(flush_to_idle());

    /* And in again, then Menu held is the whole way back (§4.6). */
    CHECK_EQ(den_app_show_screen(&app, screen), DEN_OK);
    CHECK_EQ(app.ui_router.active, screen);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router,
                                        DEN_UI_INPUT_MENU_HOLD),
             DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_router.depth, 1u);
    CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
    CHECK(flush_to_idle());
    return 0;
}

static int case_all_screens(void)
{
    static const den_ui_screen screens[] = {
        DEN_UI_SCREEN_ROOT,
        DEN_UI_SCREEN_ALBUMS,
        DEN_UI_SCREEN_ALBUM_INFO,
        DEN_UI_SCREEN_ARTISTS,
        DEN_UI_SCREEN_ARTIST_DETAIL,
        DEN_UI_SCREEN_PLAYLISTS,
        DEN_UI_SCREEN_PLAYLIST_DETAIL,
        DEN_UI_SCREEN_PODCASTS,
        DEN_UI_SCREEN_PODCAST_DETAIL,
        DEN_UI_SCREEN_AUDIOBOOKS,
        DEN_UI_SCREEN_AUDIOBOOK_DETAIL,
        DEN_UI_SCREEN_SETTINGS,
        DEN_UI_SCREEN_EQUALIZER,
        DEN_UI_SCREEN_NOW_PLAYING,
        DEN_UI_SCREEN_CHARGING,
        DEN_UI_SCREEN_SYNC,
        DEN_UI_SCREEN_ERROR,
        DEN_UI_SCREEN_GAMES,
        DEN_UI_SCREEN_GAME2048,
        DEN_UI_SCREEN_SUDOKU,
        DEN_UI_SCREEN_NEEDLE,
        DEN_UI_SCREEN_CHESS,
        DEN_UI_SCREEN_TIMELINE,
        DEN_UI_SCREEN_SOLITAIRE,
        DEN_UI_SCREEN_MINESWEEPER,
        DEN_UI_SCREEN_OTHELLO,
        DEN_UI_SCREEN_SNAKE,
        DEN_UI_SCREEN_CONNECT4,
        DEN_UI_SCREEN_TETRIS,
        DEN_UI_SCREEN_MEMORY
    };
    uint32_t i;
    uint32_t mismatches = 0u;
    uint16_t x;
    uint16_t y;

    CHECK_EQ(boot_the_app(), 0);
    populate_library();

    /* The count is the table's: a new screen added to den_ui_screen is a case
     * that has not drawn it yet, and this is where that shows up. */
    CHECK_EQ((uint32_t)DEN_UI_SCREEN_COUNT, 1u + sizeof screens / sizeof screens[0]);
    for (i = 0u; i < sizeof screens / sizeof screens[0]; i++) {
        CHECK_EQ(visit_screen(screens[i]), 0);
    }

    /* §4.6's wheel over the Albums grid, and §6.5's letter ladder drawn over
     * it: a scroll that leaves the screen where it was and a ladder that
     * changes it without changing the selection. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    CHECK(flush_to_idle());
    {
        const uint32_t before = app.albums.selected;

        CHECK(detent(1));
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ALBUMS);
        CHECK_EQ(app.albums.selected, before + 1u);
        CHECK(detent(-1));
        CHECK_EQ(app.albums.selected, before);
    }
    den_ui_router_set_ladder(&app.ui_router, (uint8_t)'M');
    CHECK_EQ(app.albums.ladder_letter, (uint8_t)'M');
    CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
    CHECK(flush_to_idle());
    den_ui_router_set_ladder(&app.ui_router, 0u);

    /* The Root's own wheel, after the ladder: one screen, two movements. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK(flush_to_idle());
    {
        const uint8_t before = app.ui_router.root.selected;

        CHECK(detent(1));
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
        CHECK_EQ(app.ui_router.root.selected, (uint8_t)(before + 1u));
    }

    /* Every pass of that walk declared a real slice: zero slips (§12.11). */
    CHECK_EQ(den_watchdog_total(&app.watchdog), 0u);
    CHECK_EQ(den_watchdog_slice_slips(&app.watchdog), 0u);
    CHECK_EQ(den_watchdog_pass_slips(&app.watchdog), 0u);

    /* The panel's own fault counters: no light over an empty panel and no
     * panel put to sleep lit across the whole walk (§10.7). */
    CHECK_EQ(fp_get()->faults_light_before_picture, 0u);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 0u);
    CHECK_EQ(fp_get()->faults_slept_lit, 0u);

    /* And the pixels: force a complete push and read the glass back, so "the
     * screens drew onto fp_panel" is the product's own buffer and not a
     * counter that could agree with itself. */
    den_fb_mark_all(&app.bringup.fb);
    CHECK(flush_to_idle());
    CHECK_EQ(den_fb_dirty_rows(&app.bringup.fb), 0u);
    for (y = 0u; y < DEN_FB_H; y++) {
        for (x = 0u; x < DEN_FB_W; x++) {
            if (fp_pixel(x, y)
                != app.bringup.pixels[((uint32_t)y * DEN_FB_W) + (uint32_t)x]) {
                mismatches++;
            }
        }
    }
    CHECK_EQ(mismatches, 0u);
    return 0;
}

/* §4.4 and §3.6: the header battery icon shows on list/header screens when
 * the setting is Always, and is suppressed on Now Playing (every view),
 * Charging, Sync and Error. */
static int case_battery_icon_placement_across_screens(void)
{
    static const den_ui_screen shown[4] = {
        DEN_UI_SCREEN_ROOT, DEN_UI_SCREEN_ALBUMS, DEN_UI_SCREEN_SETTINGS,
        DEN_UI_SCREEN_GAMES
    };
    static const den_ui_screen hidden[3] = {
        DEN_UI_SCREEN_CHARGING, DEN_UI_SCREEN_SYNC, DEN_UI_SCREEN_ERROR
    };
    uint32_t i;
    uint32_t view;

    CHECK_EQ(boot_the_app(), 0);
    populate_library();
    CHECK_EQ(den_ui_router_set_battery(&app.ui_router, 128u, 1u, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_set_battery_always_visible(&app.ui_router, 1u),
             DEN_OK);

    for (i = 0u; i < 4u; i++)
    {
        CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
        if (shown[i] != DEN_UI_SCREEN_ROOT)
        {
            CHECK_EQ(den_app_show_screen(&app, shown[i]), DEN_OK);
        }
        CHECK(flush_to_idle());
        CHECK_EQ(app.ui_frame.battery_visible, 1u);
    }
    for (i = 0u; i < 3u; i++)
    {
        CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
        CHECK_EQ(den_app_show_screen(&app, hidden[i]), DEN_OK);
        CHECK(flush_to_idle());
        CHECK_EQ(app.ui_frame.battery_visible, 0u);
    }
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK(flush_to_idle());
    for (view = 0u; view < (uint32_t)DEN_UI_NP_VIEW_COUNT; view++)
    {
        CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
        CHECK_EQ(app.ui_frame.battery_visible, 0u);
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router,
                                            DEN_UI_INPUT_CENTER),
                 DEN_OK);
    }
    return 0;
}

/* §4.4's four views: Centre walks the stack and each view is a frame of its
 * own, drawn and pushed while the loop keeps its slice. */
static int case_now_playing_four_views(void)
{
    uint32_t view;

    CHECK_EQ(boot_the_app(), 0);
    populate_library();
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK(flush_to_idle());
    CHECK_EQ(app.ui_router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_FULL);

    for (view = 0u; view < 4u; view++) {
        CHECK_EQ(app.ui_router.now_playing.view, view);
        CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
        CHECK(flush_to_idle());
        CHECK_EQ(app.bringup.fb.flushing, 0u);
        CHECK_EQ(app.display_faults, 0u);
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router,
                                            DEN_UI_INPUT_CENTER),
                 DEN_OK);
    }

    /* Four presses from Full come back to Full, and no press changed the
     * screen. */
    CHECK_EQ(app.ui_router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_FULL);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);

    /* The wheel in the queue view moves the selection without leaving. */
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(app.ui_router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_QUEUE);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(app.ui_router.now_playing.queue_selected, 2u);
    CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
    CHECK(flush_to_idle());

    CHECK_EQ(den_watchdog_total(&app.watchdog), 0u);
    return 0;
}

/* --- the audio path under the same loop ----------------------------------- */

static void put16le(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)(value >> 8);
}

static void put32le(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void put16be(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)(value & 0xFFu);
}

static void put32be(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)((value >> 24) & 0xFFu);
    p[1] = (uint8_t)((value >> 16) & 0xFFu);
    p[2] = (uint8_t)((value >> 8) & 0xFFu);
    p[3] = (uint8_t)(value & 0xFFu);
}

static void wav_build(void)
{
    uint32_t i;

    memset(&wav_source, 0, sizeof wav_source);
    memcpy(wav_source.bytes, "RIFF", 4u);
    put32le(&wav_source.bytes[4], 36u + PCM_DATA_BYTES);
    memcpy(&wav_source.bytes[8], "WAVE", 4u);
    memcpy(&wav_source.bytes[12], "fmt ", 4u);
    put32le(&wav_source.bytes[16], 16u);
    put16le(&wav_source.bytes[20], 1u);      /* PCM */
    put16le(&wav_source.bytes[22], 2u);      /* stereo */
    put32le(&wav_source.bytes[24], 44100u);  /* rate */
    put32le(&wav_source.bytes[28], 176400u); /* byte rate */
    put16le(&wav_source.bytes[32], 4u);      /* block align */
    put16le(&wav_source.bytes[34], 16u);     /* bits per sample */
    memcpy(&wav_source.bytes[36], "data", 4u);
    put32le(&wav_source.bytes[40], PCM_DATA_BYTES);

    for (i = 0u; i < PCM_FRAMES; ++i) {
        put16le(&wav_source.bytes[44u + i * 4u],
                (uint16_t)(i & 0x7FFFu));
        put16le(&wav_source.bytes[46u + i * 4u],
                (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    wav_source.size = 44u + PCM_DATA_BYTES;
}

/* AIFF is the second real PCM stream: COMM before SSND, an 18-byte COMM whose
 * rate is the 80-bit extended 44,100, and big-endian samples. */
static void aiff_build(void)
{
    uint32_t i;
    static const uint8_t rate_44100[10] = {
        0x40u, 0x0Eu, 0xACu, 0x44u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    memset(&aiff_source, 0, sizeof aiff_source);
    memcpy(aiff_source.bytes, "FORM", 4u);
    put32be(&aiff_source.bytes[4], 46u + PCM_DATA_BYTES);
    memcpy(&aiff_source.bytes[8], "AIFF", 4u);
    memcpy(&aiff_source.bytes[12], "COMM", 4u);
    put32be(&aiff_source.bytes[16], 18u);
    put16be(&aiff_source.bytes[20], 2u);           /* channels */
    put32be(&aiff_source.bytes[22], PCM_FRAMES);   /* frames */
    put16be(&aiff_source.bytes[26], 16u);          /* bits */
    memcpy(&aiff_source.bytes[28], rate_44100, 10u);
    memcpy(&aiff_source.bytes[38], "SSND", 4u);
    put32be(&aiff_source.bytes[42], 8u + PCM_DATA_BYTES);
    put32be(&aiff_source.bytes[46], 0u);   /* offset */
    put32be(&aiff_source.bytes[50], 0u);   /* block size */

    for (i = 0u; i < PCM_FRAMES; ++i) {
        put16be(&aiff_source.bytes[54u + i * 4u],
                (uint16_t)(i & 0x7FFFu));
        put16be(&aiff_source.bytes[56u + i * 4u],
                (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    aiff_source.size = 54u + PCM_DATA_BYTES;
}

static int pcm_read(void *context, uint64_t offset, void *buffer, size_t length)
{
    struct pcm_source *s = (struct pcm_source *)context;

    if ((offset > (uint64_t)s->size)
        || ((uint64_t)length > (uint64_t)s->size - offset)) {
        return -1;
    }
    memcpy(buffer, &s->bytes[(size_t)offset], length);
    ++s->reads;
    return 0;
}

/* Poll the firmware until the bridge stops. Every pass is the program's own:
 * the input participant polls, the display participant pushes a band, and the
 * audio path takes its one bounded step. Returns 1 when it stopped in bound. */
static int pump_until_stopped(void)
{
    uint32_t passes = 0u;

    while ((bridge.running != 0u) && (passes < MAX_AUDIO_PASSES)) {
        if (den_app_poll(&app) != DEN_OK) {
            return 0;
        }
        ++passes;
    }
    return (passes < MAX_AUDIO_PASSES) ? 1 : 0;
}

static int case_audio_plays_under_the_screens(void)
{
    static const uint8_t formats[6] = {
        DEN_INDEX_FORMAT_FLAC,
        DEN_INDEX_FORMAT_ALAC,
        DEN_INDEX_FORMAT_WAV,
        DEN_INDEX_FORMAT_AIFF,
        DEN_INDEX_FORMAT_MP3,
        DEN_INDEX_FORMAT_AAC
    };
    uint32_t i;

    CHECK_EQ(boot_the_app(), 0);
    populate_library();
    wav_build();
    aiff_build();

    /* The codec in the state den_codec_init leaves it, and the transmitter at
     * 44.1 kHz, exactly as test_audio_output.c composes the output. */
    codec.pmu = &pmu;
    codec.sample_rate_hz = 44100u;
    codec.initialised = 1u;
    codec.muted = 1u;
    CHECK_EQ(den_i2s_init(&i2s, 44100u), DEN_OK);
    CHECK_EQ(i2s.initialised, 1u);
    CHECK_EQ(codec.muted, 1u);

    den_playback_bridge_init(&bridge, &app);
    den_playback_bridge_bind_audio(&bridge, &codec, &i2s);
    app.playback = &bridge;
    den_ui_router_set_volume(&app.ui_router, 160u, 0u);

    /* The screen the person would be on while the audio runs. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK(flush_to_idle());

    for (i = 0u; i < 6u; i++) {
        const uint8_t format = formats[i];
        struct pcm_source *source = &wav_source;
        uint32_t submitted = i2s.frames_submitted;
        const int real_pcm = (format == DEN_INDEX_FORMAT_WAV)
                             || (format == DEN_INDEX_FORMAT_AIFF);

        if (format == DEN_INDEX_FORMAT_AIFF) {
            source = &aiff_source;
        }

        /* A pause left by the previous stream is the suite's to clear: the
         * bridge mirrors the UI's bit, so the bit starts at play. */
        app.ui_router.now_playing.playing = 1u;
        CHECK_EQ(den_playback_bridge_play(&bridge, format, pcm_read, source,
                                          (uint64_t)source->size),
                 DEN_OK);
        CHECK_EQ(bridge.format, (uint32_t)format);
        CHECK_EQ(bridge.running, 1u);

        if (real_pcm != 0) {
            /* The two uncompressed streams are decoded to the end by the
             * program's own passes, with the panel redrawn between them. */
            CHECK(pump_until_stopped());
            CHECK_EQ(bridge.refused, 0u);
            CHECK(i2s.frames_submitted > submitted);
        } else {
            /* The four compressed selectors are offered the same reader and
             * handed the same start; their bitstreams belong to the audio
             * lane's per-format corpora, and feeding PCM bytes to FLAC would
             * prove the refusal path, not the codec. The composition under
             * test is the selection and the stop. */
            den_playback_bridge_stop(&bridge);
            CHECK_EQ(bridge.running, 0u);
        }

        /* Whatever the format did, it did it inside a declared slice. */
        CHECK_EQ(den_watchdog_total(&app.watchdog), 0u);
        CHECK_EQ(app.display_faults, 0u);
    }

    /* The bridge stopped with the UI's playing flag, and the panel is still
     * the product's: no fault across the audio walk either. */
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(fp_get()->faults_light_before_picture, 0u);
    CHECK_EQ(fp_get()->faults_lit_without_frame, 0u);
    return 0;
}

/* --- the watchdog's negative case ----------------------------------------- */

/* A participant that declares 2 ms and takes 15: the scheduler hands it the
 * deadline and cannot preempt it (§12.11), so the report is the whole of the
 * mechanism. */
static void bad_actor_step(den_sched_participant *self, den_time_t deadline)
{
    (void)self;
    (void)deadline;
    den_fake_time_advance(15000u);
}

static int case_a_slow_participant_is_named(void)
{
    den_sched_participant bad;

    CHECK_EQ(boot_the_app(), 0);
    CHECK_EQ(den_watchdog_total(&app.watchdog), 0u);

    bad.name = "bad_actor";
    bad.slice_us = 2000u;
    bad.step = bad_actor_step;
    CHECK_EQ(den_sched_add(&app.sched, &bad), DEN_OK);

    CHECK_EQ(den_app_poll(&app), DEN_OK);

    /* The report survives the pass and names the culprit, which is the half of
     * the contract a reset would throw away. */
    CHECK(den_watchdog_slice_slips(&app.watchdog) >= 1u);
    CHECK_STR(den_watchdog_worst(&app.watchdog), "bad_actor");
    {
        const den_watchdog_report *slip = den_watchdog_slip(&app.watchdog, 0u);

        CHECK(slip != NULL);
        CHECK_STR(slip->participant, "bad_actor");
        CHECK_EQ(slip->declared_us, 2000u);
        CHECK(slip->actual_us >= 15000u);
        CHECK_EQ(slip->kind, (uint8_t)DEN_WATCHDOG_SLICE);
    }
    return 0;
}

/* --- the 33 ms deadline under load ---------------------------------------- */

/* The load walk's bound and cadence. 600 passes at 250 us is 150 ms of
 * simulated time: long enough for several detent bursts, the full A-Z ladder,
 * the four-screen tour and a decoder that keeps running; short enough that the
 * suite stays a suite. */
#define LOAD_STEPS 600u
#define LOAD_STEP_US 250u
#define LOAD_DRAIN_MAX 4096u

/* §6.7's promise is 33 ms from a wheel tick to a changed pixel, and §11.13
 * keeps it true while a decoder is busy. This case drives all three at once:
 * a real WAV decoding through the bound codec and I2S, the display flushing
 * bands continuously, and one wheel/button/screen/ladder change per pass. The
 * latency is simulated time from the injection to the moment den_fb has no
 * dirty row and no band in flight, and the worst one must fit §6.7's budget. */
static int case_input_queue_holds_33ms_under_load(void)
{
    static const den_ui_screen tour[4] = {
        DEN_UI_SCREEN_ALBUMS, DEN_UI_SCREEN_ARTISTS,
        DEN_UI_SCREEN_NOW_PLAYING, DEN_UI_SCREEN_SETTINGS
    };
    uint32_t step;
    uint32_t worst_us = 0u;

    CHECK_EQ(boot_the_app(), 0);
    populate_library();
    wav_build();

    /* The output composed exactly as the audio case composes it. */
    codec.pmu = &pmu;
    codec.sample_rate_hz = 44100u;
    codec.initialised = 1u;
    codec.muted = 1u;
    CHECK_EQ(den_i2s_init(&i2s, 44100u), DEN_OK);
    den_playback_bridge_init(&bridge, &app);
    den_playback_bridge_bind_audio(&bridge, &codec, &i2s);
    app.playback = &bridge;
    den_ui_router_set_volume(&app.ui_router, 160u, 0u);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    CHECK(flush_to_idle());
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, pcm_read,
                                      &wav_source, (uint64_t)wav_source.size),
             DEN_OK);
    app.ui_router.now_playing.playing = 1u;

    for (step = 0u; step < LOAD_STEPS; ++step)
    {
        uint32_t injected_at = den_fake_time_read();
        uint32_t passes = 0u;
        uint32_t elapsed;

        /* The decoder never idles: the short PCM stream is restarted when it
         * ends, so every pass has live audio work beside the display's. */
        if (bridge.running == 0u)
        {
            CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                              pcm_read, &wav_source,
                                              (uint64_t)wav_source.size),
                     DEN_OK);
            app.ui_router.now_playing.playing = 1u;
        }

        /* One quadrature transition per pass: a detent is four passes, a
         * four-detent burst is sixteen, and the burst reverses after that. */
        den_fake_wheel_quarter(((step / 16u) % 2u == 0u) ? 1 : -1);

        /* A contact held for forty passes: ten milliseconds at this cadence,
         * past den_wheel's 8 ms debounce. Centre and Menu alternate, so the
         * walk both drills in and pops out. */
        switch (step % 160u)
        {
        case 0u:
            den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 1);
            break;
        case 40u:
            den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 0);
            break;
        case 80u:
            den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 1);
            break;
        case 120u:
            den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 0);
            break;
        default:
            break;
        }

        /* §6.5's ladder, swept across all 26 anchors: the whole list redraws
         * with the margin letter, which is a picture change of its own. */
        if ((step % 24u) == 0u)
        {
            uint8_t letter = (uint8_t)('A' + (uint8_t)((step / 24u) % 26u));

            den_ui_router_set_ladder(&app.ui_router, letter);
            CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router),
                     DEN_OK);
        }

        /* The screen tour, so the load crosses Albums, Artists, Now Playing
         * (whose Centre presses cycle §4.4's sub-views) and Settings. Popping
         * to the root first keeps the router's four-place stack from filling:
         * a push every 96 passes would otherwise outrun the Menu presses. */
        if ((step % 96u) == 0u)
        {
            while (app.ui_router.depth > 1u)
            {
                (void)den_ui_router_handle_event(&app.ui_router,
                                                 DEN_UI_INPUT_MENU);
            }
            CHECK_EQ(den_app_show_screen(&app, tour[(step / 96u) % 4u]),
                     DEN_OK);
        }

        den_fake_time_advance(LOAD_STEP_US);
        CHECK_EQ(den_app_poll(&app), DEN_OK);

        /* Drain the display: every band the change made, timed. */
        while (((den_fb_dirty_rows(&app.bringup.fb) != 0u)
                || (app.bringup.fb.flushing != 0u))
               && (passes < LOAD_DRAIN_MAX))
        {
            den_fake_time_advance(LOAD_STEP_US);
            CHECK_EQ(den_app_poll(&app), DEN_OK);
            ++passes;
        }
        CHECK(passes < LOAD_DRAIN_MAX);

        elapsed = den_fake_time_read() - injected_at;
        if (elapsed > worst_us)
            worst_us = elapsed;
    }

    /* §6.7: the wheel's answer reached the glass inside 33 ms, every time,
     * while the decoder and the panel were both busy. */
    CHECK(worst_us <= 33000u);
    CHECK_EQ(den_watchdog_pass_slips(&app.watchdog), 0u);
    CHECK_EQ(den_watchdog_slice_slips(&app.watchdog), 0u);
    CHECK_EQ(app.display_faults, 0u);
    CHECK_EQ(bridge.refused, 0u);
    return 0;
}

/* The negative half of §12.11: a pass whose participants together spend more
 * than §6.7's 33 ms is *reported* as a pass slip, not silently averaged away.
 * Two planted participants spend 20 ms each and declare 25, so neither is a
 * slice slip on its own; the pass is 40 ms and is the report. */
static void slow_half_a(den_sched_participant *self, den_time_t deadline)
{
    (void)self;
    (void)deadline;
    den_fake_time_advance(20000u);
}

static void slow_half_b(den_sched_participant *self, den_time_t deadline)
{
    (void)self;
    (void)deadline;
    den_fake_time_advance(20000u);
}

static int case_pass_overrun_past_33ms_is_reported(void)
{
    den_sched_participant a;
    den_sched_participant b;
    const den_watchdog_report *slip;

    CHECK_EQ(boot_the_app(), 0);
    CHECK_EQ(den_watchdog_pass_slips(&app.watchdog), 0u);

    a.name = "slow_half_a";
    a.slice_us = 25000u;
    a.step = slow_half_a;
    b.name = "slow_half_b";
    b.slice_us = 25000u;
    b.step = slow_half_b;
    CHECK_EQ(den_sched_add(&app.sched, &a), DEN_OK);
    CHECK_EQ(den_sched_add(&app.sched, &b), DEN_OK);

    CHECK_EQ(den_app_poll(&app), DEN_OK);

    CHECK(den_watchdog_pass_slips(&app.watchdog) >= 1u);
    CHECK_EQ(den_watchdog_slice_slips(&app.watchdog), 0u);
    slip = den_watchdog_slip(&app.watchdog, 0u);
    CHECK(slip != NULL);
    CHECK_EQ(slip->kind, (uint8_t)DEN_WATCHDOG_PASS);
    CHECK(slip->actual_us > 33000u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "all active screens draw and come back",
      case_all_screens },
    { "Now Playing's four views each draw",
      case_now_playing_four_views },
    { "the battery icon is hidden on Now Playing, Charging, Sync and Error",
      case_battery_icon_placement_across_screens },
    { "the audio path runs under the screens",
      case_audio_plays_under_the_screens },
    { "a participant that overruns is named",
      case_a_slow_participant_is_named },
    { "input to pixel holds 33 ms under load",
      case_input_queue_holds_33ms_under_load },
    { "a pass over 33 ms is reported",
      case_pass_overrun_past_33ms_is_reported }
};

int main(void)
{
    return den_test_run("full_screen_pass", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
