/* den_app.c — §10.8's order, once, and §12.11's loop afterwards.
 *
 * The order is den_startup's: steps added in non-decreasing group order, each
 * with §10.9's limit, groups resolved before the next one starts. This file
 * adds one step, because one step is composed here: the panel. The others are
 * in den_gaps.c, which is where a reader looks to find out what "the firmware"
 * does not do yet and which module is already landed.
 *
 * The loop has two participants and both are composition rather than policy:
 * the input service polls the wheel once per pass and emits §6.2's rows and
 * §6.4's edges; the display service pushes a band of dirty rows. Between them,
 * and only here, a `den_input_event` becomes a `den_ui_input_event` for the
 * router. No screen is drawn in this file and no button has a meaning in it
 * (§3.2 keeps both with the owner; §12.2 keeps them out of layer 5).
 */
#include "den_app.h"

#include <stddef.h>

#include "den_library_bridge.h"
#include "den_playback_bridge.h"
#include "den_prefs.h"

/* One millisecond in den_time_t's microseconds. The timer header owns
 * DEN_US_PER_MS and is main.c's to include (the lane's check keeps the clock
 * adoption in one file); this is the same unit, local to the file that
 * multiplies with it. */
#define APP_US_PER_MS 1000u

/* §4.4's knob when nothing has ever been stored. The middle of the 0..255
 * ladder, and deliberately not 0: a first boot at silence looks like a fault. */

/* §15.7's About row carries name, version, build hash and licence on one
 * Settings row; device builds supply DEN_BUILD_HASH from git HEAD while host
 * simulations default to "dev" so baseline snapshots stay commit-independent. */
#define APP_VERSION_TEXT "0.1.2 Fix-1"
#ifndef DEN_BUILD_HASH
#define DEN_BUILD_HASH "dev"
#endif

/* One line for §15.7's About row. Refused by den_ui_router_set_about_value if
 * it ever exceeds DEN_UI_ROUTER_ABOUT_MAX. */
#define APP_ABOUT_BYTES DEN_UI_ROUTER_ABOUT_MAX

/* §4.1's timed sleep options, in the unit den_time_t counts. 120 minutes is
 * 7.2e9 µs: it exceeds both a 32-bit tick and den_time.h's signed
 * comparison window, so the timer counts down by wrap-safe unsigned deltas and
 * keeps the deadline separately for diagnostics. */
#define APP_US_PER_MINUTE 60000000u

/* §3.6 / §6.6: Charging is dismissed by any press and returns after 30 s of
 * no interaction. */
#define APP_CHARGING_IDLE_US 30000000u

/* The wheel a build with no board reader gets. §12.3 forbids an address in this
 * file, so the raw word arrives through den_wheel_read_fn; a build whose board
 * has no wheel reader yet answers "nothing closed, nothing turning" rather than
 * leaving den_input with no reader at all (den_input_init refuses a NULL). */
static uint32_t app_wheel_idle(void)
{
    return 0u;
}

/* The idle reference is kept in den_time_t microseconds, never in divided
 * milliseconds: subtracting two already-divided timestamps breaks at the
 * 2^32 µs wrap (a reference just before it and a reading just after it
 * differ by ~49 days in the millisecond domain), so every idle elapsed
 * below subtracts in microseconds first and scales the difference. */

/* State key 18 packs layout in bit zero and progress style in bits 1..2. */
static uint8_t app_player_style(const den_ui_now_playing *np)
{
    return (uint8_t)(np->layout | (np->progress_style << 1));
}

/* The playback picture as last drawn. `/ 1000u` is the constant divisor the
 * file already uses for held times, so no divide helper appears. */
static void app_snapshot_take(den_app *app)
{
    app->last_drawn_elapsed_s =
        (app->playback != NULL)
            ? (den_playback_bridge_elapsed(app->playback) / 1000u)
            : 0u;
    app->last_drawn_progress_255 = app->ui_router.now_playing.progress_255;
    app->last_drawn_playing = app->ui_router.now_playing.playing;
    app->last_drawn_track_hash =
        (app->playback != NULL) ? app->playback->current_hash : 0u;
    /* The rest of the drawn picture, so the poll can tell "only the clock
     * moved" from "the screen changed" (Wave 4's clock-band redraw). The
     * track hash above guards the text buffers the bridge rewrites in
     * place: a new track is a full draw even when a pointer is reused. */
    app->snap_title = app->ui_router.now_playing.title;
    app->snap_artist = app->ui_router.now_playing.artist;
    app->snap_album = app->ui_router.now_playing.album;
    app->snap_track_of = app->ui_router.now_playing.track_of;
    app->snap_cover = app->ui_router.now_playing.cover_112;
    app->snap_lyrics = app->ui_router.now_playing.lyrics;
    app->snap_lyric_count = app->ui_router.now_playing.lyric_count;
    app->snap_lyric_first = app->ui_router.now_playing.lyric_first;
    app->snap_lyric_selected = app->ui_router.now_playing.lyric_selected;
    app->snap_lyric_browsing = app->ui_router.now_playing.lyric_browsing;
    app->snap_queue = app->ui_router.now_playing.queue;
    app->snap_queue_count = app->ui_router.now_playing.queue_count;
    app->snap_queue_selected = app->ui_router.now_playing.queue_selected;
    app->snap_queue_first = app->ui_router.now_playing.queue_first;
    app->snap_queue_base = app->ui_router.now_playing.queue_base;
    app->snap_queue_window = app->ui_router.now_playing.queue_window;
    app->snap_queue_count_text =
        app->ui_router.now_playing.queue_count_text;
    app->snap_view = app->ui_router.now_playing.view;
    app->snap_shuffle = app->ui_router.now_playing.shuffle;
    app->snap_repeat = app->ui_router.now_playing.repeat;
    app->snap_player = app_player_style(&app->ui_router.now_playing);
    app->snap_show_format = app->ui_router.now_playing.show_format;
    app->snap_volume_visible = app->ui_router.now_playing.volume_visible;
    app->snap_scrub_active = app->ui_router.now_playing.scrub_active;
    app->snap_queue_carrying = app->ui_router.now_playing.queue_carrying;
    app->snap_valid = 1u;
}

/* 1 when the Now Playing change since the last clean draw is the clock
 * alone — elapsed/remaining/progress (and the vinyl phase, which the FULL
 * view does not paint) — with every other rendered field exactly as drawn.
 * Only then is den_ui_now_playing_draw_clock's ~54-row band a complete
 * repaint; anything else (a new track, play state, cover, view, the volume
 * overlay, a dirty full transition already waiting) takes the full draw. */
static uint8_t app_np_clock_only_ok(const den_app *app)
{
    const den_ui_now_playing *np = &app->ui_router.now_playing;

    if ((app->snap_valid == 0u)
        || (app->ui_router.active != DEN_UI_SCREEN_NOW_PLAYING)
        || (np->view != (uint8_t)DEN_UI_NP_VIEW_FULL)
        || (app->light_off != 0u) || (app->panel_asleep != 0u)
        || (app->draw_pending != 0u) || (app->ui_dirty != 0u)
        || (app->bringup.fb.flushing != 0u))
    {
        return 0u;
    }
    if ((app->playback != NULL)
        && (app->playback->current_hash != app->last_drawn_track_hash))
    {
        return 0u;
    }
    if ((np->title != app->snap_title) || (np->artist != app->snap_artist)
        || (np->album != app->snap_album)
        || (np->track_of != app->snap_track_of)
        || (np->cover_112 != app->snap_cover)
        || (np->lyrics != app->snap_lyrics)
        || (np->lyric_count != app->snap_lyric_count)
        || (np->lyric_first != app->snap_lyric_first)
        || (np->lyric_selected != app->snap_lyric_selected)
        || (np->lyric_browsing != app->snap_lyric_browsing)
        || (np->queue != app->snap_queue)
        || (np->queue_count != app->snap_queue_count)
        || (np->queue_selected != app->snap_queue_selected)
        || (np->queue_first != app->snap_queue_first)
        || (np->queue_base != app->snap_queue_base)
        || (np->queue_window != app->snap_queue_window)
        || (np->queue_count_text != app->snap_queue_count_text)
        || (np->view != app->snap_view) || (np->shuffle != app->snap_shuffle)
        || (np->repeat != app->snap_repeat)
        || (app_player_style(np) != app->snap_player)
        || (np->show_format != app->snap_show_format)
        || (np->volume_visible != app->snap_volume_visible)
        || (np->scrub_active != app->snap_scrub_active)
        || (np->queue_carrying != app->snap_queue_carrying)
        || (np->playing != app->last_drawn_playing))
    {
        return 0u;
    }
    return 1u;
}

/* The one draw door for this file. A clean draw refreshes the snapshot
 * den_app_poll compares against and raises ui_dirty; a refused draw (or a
 * draw landed while the LCD is still flushing) owes a retry, recorded in
 * draw_pending and retried by the display participant before its next
 * flush_begin. The pending flag clears only on a clean draw. */
/* One-based identity of the sounding tile in this logical grid. No
 * comparison of truncated labels and no media reads during paint. */
static uint32_t app_audible_tile(const den_app *app)
{
    const den_playback_bridge *p = app->playback;
    const den_library_bridge *b = app->library;
    den_ui_screen screen = app->ui_router.active;
    uint32_t i,j;
    if (!p || !b || !app->ui_router.now_playing.playing || p->current == DEN_MODEL_TRACK_NONE)
        return 0;
    if (!p->current_spoken && screen == DEN_UI_SCREEN_ALBUMS)
    {
        for (i=0;i<b->album_win_len;i++)
            if (b->album_entries[i].id == p->current_album_id) return b->album_win_base+i+1u;
    }
    else if (!p->current_spoken && screen == DEN_UI_SCREEN_ARTISTS)
    {
        for (i=0;i<b->artist_win_len;i++)
            if (b->artist_entries[i].id == p->current_artist_id) return b->artist_win_base+i+1u;
    }
    else if (p->current_spoken && (screen == DEN_UI_SCREEN_PODCASTS || screen == DEN_UI_SCREEN_AUDIOBOOKS))
    {
        int book = screen == DEN_UI_SCREEN_AUDIOBOOKS;
        const den_library_spoken_group *groups = book ? b->audiobook_groups : b->podcast_groups;
        uint32_t count = book ? b->audiobook_count : b->podcast_count;
        for (i=0;i<count;i++)
            for (j=0;groups[i].refs && j<groups[i].count;j++)
                if (groups[i].refs[j] == p->current) return i+1u;
    }
    return 0;
}

static den_err app_draw_router(den_app *app)
{
    den_err err;

    /* While the panel sleeps nothing is drawn into the framebuffer for the
     * glass: the change is remembered owed (redraw_needed_on_wake) and the
     * wake path repaints it whole. Answering DEN_OK keeps callers from
     * treating a dark pass as a refusal; the display participant clears
     * ui_dirty while asleep, so no flush is ever started on a sleeping
     * panel. */
    if (app->panel_asleep != 0u)
    {
        app->redraw_needed_on_wake = 1u;
        app->draw_pending = 1u;
        return DEN_OK;
    }

    if (app->ui_router.active == DEN_UI_SCREEN_ROOT)
    {
        uint64_t span = (uint64_t)den_ui_router_sleep_minutes(&app->ui_router)*APP_US_PER_MINUTE;
        unsigned part = 0;
        while (part < 16u && span && span*part < app->sleep_remaining_us*16u) ++part;
        app->ui_frame.motion.moon = (uint8_t)part;
    }
    app->ui_frame.motion.audible = app_audible_tile(app);
    if (app->ui_router.root.selected != app->ui_frame.motion.home)
        app->preview_at = den_time_now();
    den_ui_motion *motion=&app->ui_frame.motion;
    if (motion->ready && motion->screen==app->ui_router.active &&
        app->playback && app->last_drawn_track_hash && app->playback->current_hash &&
        app->last_drawn_track_hash!=app->playback->current_hash &&
        (app->ui_router.active==DEN_UI_SCREEN_ROOT ||
         app->ui_router.active==DEN_UI_SCREEN_NOW_PLAYING))
    {
        motion->track_at=den_time_now();
        motion->track_change=1u;
    }
    den_ui_motion_sample(motion,&app->ui_router,den_time_now());
    err = den_ui_router_draw(&app->ui_frame, &app->ui_router);

    if (err == DEN_OK)
    {
        app_snapshot_take(app);
        app->pb_clock_dirty = 0u;
        app->ui_dirty = 1u;
        app->draw_pending =
            (app->bringup.fb.flushing != 0u) ? 1u : 0u;
    }
    else
    {
        app->draw_pending = 1u;
    }
    return err;
}

/* Restore §5.6's accent from §9.5's log, when one is bound. The router's
 * set_accent is the only writer of the palette and the Settings row, so a saved
 * value goes through the same door a button press does. A store that answers
 * "nothing" or a value outside the table leaves §5.6's terracotta default. */
static void app_load_accent(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_accent(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if ((uint32_t)saved >= (uint32_t)DEN_UI_ACCENT_COUNT)
    {
        return;
    }
    if (den_ui_router_set_accent(&app->ui_router, (den_ui_accent)saved) == DEN_OK)
    {
        app->accent_saved = saved;
    }
}

/* The accent changed: append it. The comparison is against the value last
 * loaded or written, so an unchanged accent costs one byte compare per pass and
 * the log is only touched by a person's press. A NULL store still updates the
 * remembered value, which keeps the check from firing every pass. */
static void app_persist_accent(den_app *app)
{
    uint8_t current = (uint8_t)den_ui_router_accent(&app->ui_router);

    if (current == app->accent_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->accent_saved = current;
        return;
    }
    if (den_prefs_save_accent(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->accent_saved = current;
    }
}

/* Restore §4.7 row 5 before the first frame is drawn, so the person sees the
 * timeout they chose. A store that has no record, or one outside the five
 * options, leaves the router's 15 s default alone. */
static void app_load_backlight(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_backlight(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (den_ui_router_set_backlight_index(&app->ui_router, saved) == DEN_OK)
    {
        app->backlight_saved = saved;
    }
}

/* The row changed: append its index. Compared against the value last loaded or
 * written, so an idle pass costs one byte compare. */
static void app_persist_backlight(den_app *app)
{
    uint8_t current = den_ui_router_backlight_index(&app->ui_router);

    if (current >= DEN_UI_ROUTER_BACKLIGHT_OPTIONS)
    {
        return; /* a value this firmware does not know: nothing to store */
    }
    if (current == app->backlight_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->backlight_saved = current;
        return;
    }
    if (den_prefs_save_backlight(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->backlight_saved = current;
    }
}

static void app_apply_brightness(den_app *app)
{
    if (app->light != NULL)
    {
        uint8_t level = den_ui_router_brightness_level(&app->ui_router);
        if (app->light->level != level)
            (void)den_backlight_level(app->light, level);
    }
}

static void app_load_brightness(den_app *app)
{
    uint8_t saved = 1u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_brightness(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (den_ui_router_set_brightness_index(&app->ui_router, saved) == DEN_OK)
    {
        app->brightness_saved = saved;
        app_apply_brightness(app);
    }
}

static void app_persist_brightness(den_app *app)
{
    uint8_t current = den_ui_router_brightness_index(&app->ui_router);

    if (current >= DEN_UI_ROUTER_BRIGHTNESS_OPTIONS)
    {
        return;
    }
    if (current == app->brightness_saved)
    {
        return;
    }
    app_apply_brightness(app);
    if (app->prefs == NULL)
    {
        app->brightness_saved = current;
        return;
    }
    if (den_prefs_save_brightness(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->brightness_saved = current;
    }
}

/* --- the other five remembered settings ----------------------------------
 *
 * The router owns the row, the screen and the value; this file owns only the
 * question "did it change since I last read it" and the one append that
 * answers it. The five have the same shape as the accent and the backlight for
 * the same reason: a getter reads the owner, so there is no second copy of a
 * setting to drift (§3.1.2).
 */

/* §4.7 row 4's "Smart shuffling". */
static void app_load_shuffle(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_shuffle(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (saved > 1u)
    {
        return;
    }
    (void)den_ui_router_set_shuffle(&app->ui_router, saved);
}

static void app_persist_shuffle(den_app *app)
{
    uint8_t current = den_ui_router_shuffle(&app->ui_router);

    if (current == app->shuffle_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->shuffle_saved = current;
        return;
    }
    if (den_prefs_save_shuffle(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->shuffle_saved = current;
    }
}

/* §4.4's repeat mode. The store keeps the byte; a value outside the three words
 * is a record this build does not understand and is left alone. */
static void app_load_repeat(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_repeat(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (den_ui_router_set_repeat(&app->ui_router, (den_ui_np_repeat)saved)
        != DEN_OK)
    {
        return;
    }
}

static void app_persist_repeat(den_app *app)
{
    uint8_t current = (uint8_t)den_ui_router_repeat(&app->ui_router);

    if (current == app->repeat_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->repeat_saved = current;
        return;
    }
    if (den_prefs_save_repeat(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->repeat_saved = current;
    }
}

/* §4.7 row 6's "Volume limit". */
static void app_load_volume_limit(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_volume_limit(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (saved > 1u)
    {
        return;
    }
    (void)den_ui_router_set_volume_limit(&app->ui_router, saved);
}

static void app_persist_volume_limit(den_app *app)
{
    uint8_t current = den_ui_router_volume_limit(&app->ui_router);

    if (current == app->volume_limit_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->volume_limit_saved = current;
        return;
    }
    if (den_prefs_save_volume_limit(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->volume_limit_saved = current;
    }
}

/* §4.4's equalizer preset. The curve itself is the playback bridge's: it owns
 * the audio stage and applies the preset's five gains on the next service pass,
 * which also writes them into `equalizer.levels_db` for the screen to draw.
 * This file restores the index and stores it; it does not keep a second copy of
 * a curve (§3.1.2). */
static void app_load_eq_preset(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_eq_preset(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    (void)den_ui_router_set_eq_preset(&app->ui_router, saved);
}

static void app_persist_eq_preset(den_app *app)
{
    uint8_t current = den_ui_router_eq_preset(&app->ui_router);

    if (current == app->eq_preset_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->eq_preset_saved = current;
        return;
    }
    if (den_prefs_save_eq_preset(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->eq_preset_saved = current;
    }
}

/* §4.4's volume knob. The default is chosen here and labelled: the middle of
 * the ladder, so a first boot is audible without the person finding the wheel
 * first. The screen's overlay is not shown by a restore: `visible` is 0 because
 * nothing was turned. */
static void app_load_volume(den_app *app)
{
    uint8_t saved = DEN_PREFS_DEFAULT_VOLUME;

    if ((app->prefs != NULL)
        && (den_prefs_load_volume(app->prefs, &saved) != DEN_OK))
    {
        saved = DEN_PREFS_DEFAULT_VOLUME;
    }
    den_ui_router_set_volume(&app->ui_router, saved, 0u);
}

static void app_persist_volume(den_app *app)
{
    uint8_t current = app->ui_router.now_playing.volume_255;

    /* The playback bridge debounces wheel volume: while its write is
     * pending this pass must not append the same change on the detent.
     * The bridge's flush updates volume_saved itself when it writes. */
    if ((app->playback != NULL) && (app->playback->volume_dirty != 0u))
    {
        return;
    }
    if (current == app->volume_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->volume_saved = current;
        return;
    }
    if (den_prefs_save_volume(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->volume_saved = current;
    }
}

/* The header battery icon's always-visible choice. The router owns the row;
 * this file only restores it and appends a change, exactly as for shuffle. */
static void app_load_battery_icon(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_battery_icon(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (saved > 1u)
    {
        return;
    }
    (void)den_ui_router_set_battery_always_visible(&app->ui_router, saved);
}

static void app_persist_battery_icon(den_app *app)
{
    uint8_t current = den_ui_router_battery_always_visible(&app->ui_router);

    if (current == app->battery_always_visible_saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        app->battery_always_visible_saved = current;
        return;
    }
    if (den_prefs_save_battery_icon(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
    }
    else
    {
        app->battery_always_visible_saved = current;
    }
}

/* §4.1's unified sleep timer: the companion's settings.bin byte 32 (minutes)
 * and the root's End-of-album flag are one choice in the router. A store with
 * no record leaves the timer off. */
static void app_load_sleep_timer(den_app *app)
{
    uint8_t minutes = 0u;
    uint8_t album = 0u;

    if (app->prefs != NULL)
    {
        if (den_prefs_load_sleep_timer(app->prefs, &minutes) == DEN_OK)
        {
            /* The saved minute count becomes the root selection. */
            (void)den_ui_router_set_sleep_minutes(&app->ui_router, minutes);
        }
        if ((den_ui_router_sleep_mode(&app->ui_router) == DEN_UI_SLEEP_OFF)
            && (den_prefs_load_sleep_album(app->prefs, &album) == DEN_OK)
            && (album != 0u))
        {
            (void)den_ui_router_set_sleep_mode(&app->ui_router,
                                               DEN_UI_SLEEP_ALBUM);
        }
    }
    app->sleep_mode_saved = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
}

static void app_persist_sleep_timer(den_app *app)
{
    uint8_t mode = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
    uint8_t minutes;
    uint8_t album;
    den_err album_err;
    den_err timer_err;

    if (mode == app->sleep_mode_saved)
    {
        return;
    }
    if (mode == (uint8_t)DEN_UI_SLEEP_ALBUM)
    {
        minutes = 0u;
        album = 1u;
    }
    else
    {
        minutes = (uint8_t)den_ui_router_sleep_minutes(&app->ui_router);
        album = 0u;
    }
    if (app->prefs == NULL)
    {
        app->sleep_mode_saved = mode;
        return;
    }

    /* The mode is one logical choice carried by two records. Attempt both,
     * but advance its only saved marker after both appends succeed; otherwise
     * the next pass retries the pair instead of stranding a half-new timer. */
    album_err = den_prefs_save_sleep_album(app->prefs, album);
    timer_err = den_prefs_save_sleep_timer(app->prefs, minutes);
    if (album_err != DEN_OK)
    {
        app->prefs_faults++;
    }
    if (timer_err != DEN_OK)
    {
        app->prefs_faults++;
    }
    if ((album_err == DEN_OK) && (timer_err == DEN_OK))
    {
        app->sleep_mode_saved = mode;
    }
}

/* The last game snapshots loaded or written, so an unchanged game costs one
 * compare per pass and only a real move or turn appends a record. */
static void app_game2048_snapshot(den_app *app, const den_ui_game2048 *game)
{
    uint32_t i;

    for (i = 0u; i < DEN_UI_2048_CELLS; ++i)
    {
        app->game2048_tiles_saved[i] = game->tiles[i];
    }
    app->game2048_score_saved = game->score;
    app->game2048_best_saved = game->best;
    app->game2048_aim_saved = game->aim;
    app->game2048_over_saved = game->over;
    app->game2048_won_saved = game->won;
    app->game2048_keep_going_saved = game->keep_going;
    app->game2048_rng_saved = game->rng.state;
    app->game2048_saved_valid = 1u;
}

static uint8_t app_game2048_unchanged(const den_app *app,
                                      const den_ui_game2048 *game)
{
    uint32_t i;

    if (app->game2048_saved_valid == 0u)
    {
        return 0u;
    }
    for (i = 0u; i < DEN_UI_2048_CELLS; ++i)
    {
        if (game->tiles[i] != app->game2048_tiles_saved[i])
        {
            return 0u;
        }
    }
    return (uint8_t)((game->score == app->game2048_score_saved)
                     && (game->best == app->game2048_best_saved)
                     && (game->aim == app->game2048_aim_saved)
                     && (game->over == app->game2048_over_saved)
                     && (game->won == app->game2048_won_saved)
                     && (game->keep_going == app->game2048_keep_going_saved)
                     && (game->rng.state == app->game2048_rng_saved));
}

static void app_sudoku_snapshot(den_app *app, const den_ui_sudoku *game)
{
    uint32_t i;

    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; ++i)
    {
        app->sudoku_entries_saved[i] = game->entries[i];
    }
    app->sudoku_cursor_saved = game->cursor;
    app->sudoku_puzzle_saved = game->puzzle;
    app->sudoku_solved_saved = game->solved;
    app->sudoku_saved_valid = 1u;
}

static uint8_t app_sudoku_unchanged(const den_app *app,
                                    const den_ui_sudoku *game)
{
    uint32_t i;

    if (app->sudoku_saved_valid == 0u)
    {
        return 0u;
    }
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; ++i)
    {
        if (game->entries[i] != app->sudoku_entries_saved[i])
        {
            return 0u;
        }
    }
    return (uint8_t)((game->cursor == app->sudoku_cursor_saved)
                     && (game->puzzle == app->sudoku_puzzle_saved)
                     && (game->solved == app->sudoku_solved_saved));
}

/* v1 game records. Chess fields are single bytes. Quiz hashes are LE,
 * followed by the four answer slots and eight single-byte counters. */
static int app_valid_round(const den_quiz_save *s, unsigned timeline)
{
    unsigned i, j, seen = 0u, used = 0u;
    if (s->count < 2u || s->count > 4u || s->timeline != timeline ||
        s->selected >= s->count || s->answer >= s->count || s->attempts > s->count ||
        s->score > s->attempts || s->stage < DEN_QUIZ_READY || s->stage > DEN_QUIZ_COMPLETE ||
        (s->stage == DEN_QUIZ_READY && s->attempts == s->count) ||
        (s->stage == DEN_QUIZ_REVEAL && !s->attempts) ||
        (s->stage == DEN_QUIZ_COMPLETE && s->attempts != s->count) || (s->used >> s->count))
        return 0;
    for (i = 0; i < s->count; i++)
    {
        if (!s->hash[i] || s->order[i] >= s->count || (seen & (1u << s->order[i])))
            return 0;
        for (j = 0; j < i; j++)
            if (s->hash[i] == s->hash[j])
                return 0;
        seen |= 1u << s->order[i];
        if (s->used & (1u << i))
            used++;
    }
    return used == (timeline ? s->attempts : 0u) &&
           !(s->stage == DEN_QUIZ_READY && (s->used & (1u << s->selected)));
}

static void app_extra_games(den_app *app, int load)
{
    den_ui_chess *c = &app->ui_router.chess;
    uint8_t data[74];
    unsigned i, j, t;
    if (!app->prefs)
        return;
    if (load)
    {
        den_chess_position p;
        if (den_prefs_load_game_data(app->prefs, DEN_PREFS_KEY_CHESS, data, 74u) == DEN_OK &&
            data[0] == 1u && data[70] <= 1u && data[71] < 64u && data[72] <= 64u &&
            data[73] <= 64u)
        {
            for (i = 0; i < 69; i++)
                ((uint8_t *)&p)[i] = data[1 + i];
            if (den_ui_chess_restore(c, &p))
            {
                c->hints = data[70];
                c->cursor = data[71];
                c->last_from = data[72];
                c->last_to = data[73];
            }
        }
    }
    else if (c->dirty)
    {
        data[0] = 1u;
        for (i = 0; i < 69; i++)
            data[1 + i] = ((const uint8_t *)&c->pos)[i];
        data[70] = c->hints;
        data[71] = c->cursor;
        data[72] = c->last_from;
        data[73] = c->last_to;
        if (den_prefs_save_game_data(app->prefs, DEN_PREFS_KEY_CHESS, data, 74u) != DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            c->dirty = 0u;
        }
    }
    for (t = 0; t < 2; t++)
    {
        den_ui_music_game *q = &app->ui_router.quiz[t];
        uint32_t key = t ? DEN_PREFS_KEY_TIMELINE : DEN_PREFS_KEY_NEEDLE;
        if (load)
        {
            den_quiz_save s = {0};
            if (den_prefs_load_game_data(app->prefs, key, data, 45u) != DEN_OK ||
                data[0] != 1u)
                continue;
            for (i = 0; i < 4; i++)
            {
                for (j = 0; j < 8; j++)
                    s.hash[i] |= (uint64_t)data[1 + 8 * i + j] << (8 * j);
                s.order[i] = data[33 + i];
            }
            s.count = data[37];
            s.answer = data[38];
            s.used = data[39];
            s.score = data[40];
            s.selected = data[41];
            s.stage = data[42];
            s.attempts = data[43];
            s.timeline = data[44];
            if (!app_valid_round(&s, t))
                continue;
            q->save = s;
            q->correct = (uint8_t)(s.answer == s.selected);
            q->restoring = 1u;
            q->dirty = 0u;
        }
        else if (q->dirty && !q->restoring && app_valid_round(&q->save, t))
        {
            const den_quiz_save *s = &q->save;
            data[0] = 1u;
            for (i = 0; i < 4; i++)
            {
                for (j = 0; j < 8; j++)
                    data[1 + 8 * i + j] = (uint8_t)(s->hash[i] >> (8 * j));
                data[33 + i] = s->order[i];
            }
            data[37] = s->count;
            data[38] = s->answer;
            data[39] = s->used;
            data[40] = s->score;
            data[41] = s->selected;
            data[42] = s->stage;
            data[43] = s->attempts;
            data[44] = s->timeline;
            if (den_prefs_save_game_data(app->prefs, key, data, 45u) != DEN_OK)
            {
                app->prefs_faults++;
            }
            else
            {
                q->dirty = 0u;
            }
        }
    }
}

static void app_load_games(den_app *app)
{
    den_ui_game2048 *g2048 = &app->ui_router.game2048;
    den_ui_sudoku *gsudoku = &app->ui_router.sudoku;

    app->game_options_saved = 0u;
    app->game_frame_at = den_time_now();
    if (app->prefs != NULL)
    {
        den_prefs_game2048_record r2048;
        den_prefs_game_sudoku_record rsudoku;
        uint8_t flags;

        if ((den_prefs_load_game_options(app->prefs, &flags) == DEN_OK) && (flags < 16u))
        {
            app->game_options_saved = flags;
            g2048->still = flags & 1u;
            g2048->monochrome = (flags >> 1) & 1u;
            gsudoku->still = (flags >> 2) & 1u;
            gsudoku->hide_conflicts = (flags >> 3) & 1u;
        }

        if (den_prefs_load_game2048(app->prefs, &r2048) == DEN_OK)
        {
            /* An invalid snapshot is refused and keeps the fresh deal. */
            if (den_ui_game2048_restore(g2048, r2048.tiles, r2048.score,
                                          r2048.best, r2048.aim, r2048.over,
                                          r2048.won, r2048.keep_going,
                                          r2048.rng_state))
                g2048->opening_seed = r2048.opening_seed ? r2048.opening_seed : r2048.rng_state;
        }
        if (den_prefs_load_game_sudoku(app->prefs, &rsudoku) == DEN_OK)
        {
            /* An invalid snapshot keeps the boot's fresh puzzle. */
            (void)den_ui_sudoku_restore(gsudoku, rsudoku.puzzle,
                                        rsudoku.entries, rsudoku.cursor,
                                        rsudoku.solved);
        }
    }
    if (app->prefs)
    {
        den_ui_router *r = &app->ui_router;
        uint8_t data[sizeof r->rounds + sizeof r->replay];
        if (den_prefs_load_game_data(app->prefs,DEN_PREFS_KEY_ROUNDS,data,sizeof data)==DEN_OK)
        {
            for (unsigned i=0;i<sizeof r->rounds;i++)
                ((uint8_t *)&r->rounds)[i]=data[i];
            for (unsigned i=0;i<sizeof r->replay;i++)
                ((uint8_t *)&r->replay)[i]=data[sizeof r->rounds+i];
        }
        else
            (void)den_prefs_load_game_data(app->prefs,DEN_PREFS_KEY_ROUNDS,
                (uint8_t *)&r->rounds,sizeof r->rounds);
    }
    app_extra_games(app, 1);
    app_game2048_snapshot(app, g2048);
    app_sudoku_snapshot(app, gsudoku);
}

/* Game dirty bits and snapshot markers advance only after a successful append;
 * a refusal leaves the next pass free to retry. NULL stores keep their existing
 * session-only marker behavior. */
static void app_persist_games(den_app *app)
{
    den_ui_game2048 *g2048 = &app->ui_router.game2048;
    den_ui_sudoku *gsudoku = &app->ui_router.sudoku;

    uint8_t flags = (uint8_t)(g2048->still | (g2048->monochrome << 1)
                              | (gsudoku->still << 2) | (gsudoku->hide_conflicts << 3));
    if (app->prefs && app->ui_router.rounds_dirty)
    {
        den_ui_router *r = &app->ui_router;
        uint8_t data[sizeof r->rounds + sizeof r->replay];
        for (unsigned i=0;i<sizeof r->rounds;i++)
            data[i]=((const uint8_t *)&r->rounds)[i];
        for (unsigned i=0;i<sizeof r->replay;i++)
            data[sizeof r->rounds+i]=((const uint8_t *)&r->replay)[i];
        if (den_prefs_save_game_data(app->prefs,DEN_PREFS_KEY_ROUNDS,data,sizeof data)!=DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            r->rounds_dirty = 0u;
        }
    }
    app_extra_games(app, 0);
    if (flags != app->game_options_saved)
    {
        if (app->prefs == NULL)
        {
            app->game_options_saved = flags;
        }
        else if (den_prefs_save_game_options(app->prefs, flags) != DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            app->game_options_saved = flags;
        }
    }
    if (app_game2048_unchanged(app, g2048) == 0u)
    {
        den_prefs_game2048_record r;
        uint32_t i;

        for (i = 0u; i < DEN_UI_2048_CELLS; ++i)
        {
            r.tiles[i] = g2048->tiles[i];
        }
        r.score = g2048->score;
        r.best = g2048->best;
        r.aim = g2048->aim;
        r.over = g2048->over;
        r.won = g2048->won;
        r.keep_going = g2048->keep_going;
        r.rng_state = g2048->rng.state;
        r.opening_seed = g2048->opening_seed;
        if ((app->prefs != NULL)
            && (den_prefs_save_game2048(app->prefs, &r) != DEN_OK))
        {
            app->prefs_faults++;
        }
        else
        {
            /* NULL stores keep the old session-only marker behavior; a real
             * store advances the snapshot only after its append succeeds. */
            app_game2048_snapshot(app, g2048);
        }
    }
    if (app_sudoku_unchanged(app, gsudoku) == 0u)
    {
        den_prefs_game_sudoku_record r;
        uint32_t i;

        for (i = 0u; i < DEN_UI_SUDOKU_CELLS; ++i)
        {
            r.entries[i] = gsudoku->entries[i];
        }
        r.cursor = gsudoku->cursor;
        r.puzzle = gsudoku->puzzle;
        r.solved = gsudoku->solved;
        if ((app->prefs != NULL)
            && (den_prefs_save_game_sudoku(app->prefs, &r) != DEN_OK))
        {
            app->prefs_faults++;
        }
        else
        {
            app_sudoku_snapshot(app, gsudoku);
        }
    }
}

/* The settings, in one place, in the order §4.7 lists them. Called before
 * the first frame and again when a store is bound after the boot; a store with
 * no record for a setting leaves that setting's default alone. */
static void app_load_settings(den_app *app)
{
    app->accent_saved = (uint8_t)den_ui_router_accent(&app->ui_router);
    app_load_accent(app);
    app->backlight_saved = den_ui_router_backlight_index(&app->ui_router);
    app_load_backlight(app);
    app->brightness_saved = den_ui_router_brightness_index(&app->ui_router);
    app_load_brightness(app);

    /* The "last loaded" copies are what a persist compares against, so they are
     * taken after the loads rather than before: a restore is not a change. */
    app_load_shuffle(app);
    app_load_repeat(app);
    app_load_volume_limit(app);
    app_load_eq_preset(app);
    app_load_volume(app);
    app_load_battery_icon(app);
    app_load_sleep_timer(app);
    app_load_games(app);

    app->battery_always_visible_saved =
        den_ui_router_battery_always_visible(&app->ui_router);
    app->shuffle_saved = den_ui_router_shuffle(&app->ui_router);
    app->repeat_saved = (uint8_t)den_ui_router_repeat(&app->ui_router);
    app->volume_limit_saved = den_ui_router_volume_limit(&app->ui_router);
    app->eq_preset_saved = den_ui_router_eq_preset(&app->ui_router);
    app->volume_saved = app->ui_router.now_playing.volume_255;

    {
        uint8_t av = den_ui_router_album_view_list(&app->ui_router);
        uint8_t player = 0u;
        uint8_t sf = den_ui_router_show_format(&app->ui_router);
        uint8_t rg = (uint8_t)den_ui_router_replaygain(&app->ui_router);
        den_prefs_eq_custom eqc;
        uint64_t ts = 0u;
        uint32_t i;

        if ((app->prefs != NULL)
            && (den_prefs_load_album_view(app->prefs, &av) == DEN_OK)
            && (av <= 1u))
        {
            (void)den_ui_router_set_album_view_list(&app->ui_router, av);
        }
        app->album_view_saved = den_ui_router_album_view_list(&app->ui_router);

        if ((app->prefs != NULL)
            && (den_prefs_load_show_format(app->prefs, &sf) == DEN_OK)
            && (sf <= 1u))
        {
            (void)den_ui_router_set_show_format(&app->ui_router, sf);
        }
        app->show_format_saved = den_ui_router_show_format(&app->ui_router);
        if (app->prefs && den_prefs_load_player(app->prefs, &player) == DEN_OK)
            (void)den_ui_router_set_player(&app->ui_router, player & 1u, player >> 1);
        app->player_saved = app_player_style(&app->ui_router.now_playing);

        if ((app->prefs != NULL)
            && (den_prefs_load_replaygain(app->prefs, &rg) == DEN_OK)
            && (rg < (uint8_t)DEN_UI_RG_COUNT))
        {
            (void)den_ui_router_set_replaygain(&app->ui_router,
                                               (den_ui_rg_mode)rg);
        }
        app->replaygain_saved = (uint8_t)den_ui_router_replaygain(&app->ui_router);

        if ((app->prefs != NULL)
            && (den_prefs_load_eq_custom(app->prefs, &eqc) == DEN_OK)
            && (eqc.active != 0u))
        {
            (void)den_ui_router_set_eq_custom(&app->ui_router, eqc.bands);
        }
        app->eq_custom_active_saved = den_ui_router_is_eq_custom(&app->ui_router);
        for (i = 0u; i < 5u; ++i)
        {
            app->eq_custom_saved[i] = app->ui_router.equalizer.levels_db[i];
        }

        if ((app->prefs != NULL)
            && (den_prefs_load_settings_ts(app->prefs, &ts) == DEN_OK))
        {
            app->settings_ts_saved = ts;
        }
    }
}

static void app_persist_extra_settings(den_app *app)
{
    uint8_t av = den_ui_router_album_view_list(&app->ui_router);
    uint8_t sf = den_ui_router_show_format(&app->ui_router);
    uint8_t rg = (uint8_t)den_ui_router_replaygain(&app->ui_router);
    uint8_t eq_act = den_ui_router_is_eq_custom(&app->ui_router);
    int8_t bands[DEN_UI_EQ_BANDS];
    uint8_t eq_diff = 0u;
    uint32_t i;

    uint8_t player = app_player_style(&app->ui_router.now_playing);
    if (player != app->player_saved)
    {
        if (app->prefs == NULL)
        {
            app->player_saved = player;
        }
        else if (den_prefs_save_player(app->prefs, player) != DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            app->player_saved = player;
        }
    }
    if (av != app->album_view_saved)
    {
        if (app->prefs == NULL)
        {
            app->album_view_saved = av;
        }
        else if (den_prefs_save_album_view(app->prefs, av) != DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            app->album_view_saved = av;
        }
    }
    if (sf != app->show_format_saved)
    {
        if (app->prefs == NULL)
        {
            app->show_format_saved = sf;
        }
        else if (den_prefs_save_show_format(app->prefs, sf) != DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            app->show_format_saved = sf;
        }
    }
    if (rg != app->replaygain_saved)
    {
        if (app->prefs == NULL)
        {
            app->replaygain_saved = rg;
        }
        else if (den_prefs_save_replaygain(app->prefs, rg) != DEN_OK)
        {
            app->prefs_faults++;
        }
        else
        {
            app->replaygain_saved = rg;
        }
    }
    (void)den_ui_router_eq_bands(&app->ui_router, bands);
    if (eq_act != app->eq_custom_active_saved)
    {
        eq_diff = 1u;
    }
    else if (eq_act != 0u)
    {
        for (i = 0u; i < 5u; ++i)
        {
            if (bands[i] != app->eq_custom_saved[i])
            {
                eq_diff = 1u;
                break;
            }
        }
    }
    if (eq_diff != 0u)
    {
        den_prefs_eq_custom eqc;
        den_err err = DEN_OK;

        eqc.active = eq_act;
        for (i = 0u; i < 5u; ++i)
        {
            eqc.bands[i] = bands[i];
        }
        if (app->prefs != NULL)
        {
            err = den_prefs_save_eq_custom(app->prefs, &eqc);
            if (err != DEN_OK)
            {
                app->prefs_faults++;
            }
        }
        if (err == DEN_OK)
        {
            app->eq_custom_active_saved = eq_act;
            for (i = 0u; i < 5u; ++i)
            {
                app->eq_custom_saved[i] = bands[i];
            }
        }
    }
}

/* The same settings, compared and appended. One callsite, once per loop pass. */
static void app_persist_settings(den_app *app)
{
    uint8_t brightness = app->brightness_saved;
    uint8_t shuffle = app->shuffle_saved;
    uint8_t repeat = app->repeat_saved;
    uint8_t eq = app->eq_preset_saved;
    uint8_t volume = app->volume_saved;

    app_persist_accent(app);
    app_persist_backlight(app);
    app_persist_brightness(app);
    app_persist_shuffle(app);
    app_persist_repeat(app);
    app_persist_volume_limit(app);
    app_persist_eq_preset(app);
    app_persist_volume(app);
    app_persist_battery_icon(app);
    app_persist_sleep_timer(app);
    app_persist_extra_settings(app);
    app_persist_games(app);
    if (app->playback != NULL && app->playback->rooms_enabled &&
        (brightness != app->brightness_saved || shuffle != app->shuffle_saved ||
         repeat != app->repeat_saved || eq != app->eq_preset_saved ||
         volume != app->volume_saved))
        den_playback_bridge_save_queue(app->playback);
}

/* 1 when a panel actually booted and can be slept and woken. A degraded
 * boot (no panel table, or the panel step refused) keeps the plain
 * backlight behaviour: there is no glass to put to sleep. */
static uint8_t app_panel_usable(const den_app *app)
{
    return ((app->panel_table != NULL) && (app->panel_error == DEN_OK))
               ? 1u
               : 0u;
}

/* Push whatever the framebuffer holds to completion, synchronously. The
 * panel sleep below must not cut a transfer in flight, and the wake flush
 * must finish inside the wake pass: both are the one moment a bounded
 * synchronous flush is the right shape. An in-flight band is stepped to
 * done (den_bringup_flush would refuse a second begin); otherwise the
 * bring-up's own flush loop runs. */
static void app_flush_complete(den_app *app)
{
    if (app->bringup.fb.flushing != 0u)
    {
        uint8_t done = 0u;
        uint32_t steps = 0u;

        while ((done == 0u) && (steps < DEN_BRINGUP_MAX_FLUSH_STEPS))
        {
            if (den_fb_flush_step(&app->bringup.fb, &done) != DEN_OK)
            {
                break;
            }
            steps++;
        }
    }
    else if (den_fb_dirty_rows(&app->bringup.fb) != 0u)
    {
        (void)den_bringup_flush(&app->bringup);
    }
}

/* The light_off 0 -> 1 transition (Wave 4): the backlight goes out at the
 * user's own timeout — never earlier, never shortened — and the panel then
 * sleeps behind it (den_bringup_sleep, which turns the light off first
 * itself and then runs den_lcd_sleep), the LCD clock is gated, and the
 * panel is recorded asleep. Repeated calls while already off are no-ops,
 * so the sleep sequence runs exactly once per dark period. */
static void app_enter_light_off(den_app *app)
{
    uint8_t slept = 0u;

    if (app->light_off != 0u)
    {
        return;
    }
    if (app->light != NULL)
    {
        (void)den_backlight_off(app->light);
    }
    app->light_off = 1u;
    if (app_panel_usable(app) != 0u)
    {
        app_flush_complete(app);
        (void)den_bringup_sleep(&app->bringup);
        slept = 1u;
    }
    if (app->lcd_clock_fn != NULL)
    {
        app->lcd_clock_fn(app->lcd_clock_ctx, 0u);
    }
    if (slept != 0u)
    {
        app->panel_asleep = 1u;
    }
}

/* A person touched the device. The light comes back without moving anything
 * (§3.6: "wake without moving" is the dark screen's rule), and the idle timer
 * restarts from here. A sleep that already fired is cancelled by the same
 * touch. On a panel wake the order is the panel's own: the LCD clock is
 * restored first, changes are drawn in memory, then den_bringup_wake
 * transfers the picture before lighting the panel. */
static void app_note_activity(den_app *app)
{
    app->last_activity_us = den_time_now();
    app->last_input_us = app->last_activity_us;
    app->auto_standby_due = 0u;
    if (app->light_off != 0u)
    {
        uint8_t was_asleep = app->panel_asleep;
        uint8_t need_redraw = (uint8_t)(
            (app->redraw_needed_on_wake != 0u) || (app->draw_pending != 0u)
                ? 1u
                : 0u);

        app->light_off = 0u;
        if ((was_asleep != 0u) && (app_panel_usable(app) != 0u))
        {
            if (app->lcd_clock_fn != NULL)
                app->lcd_clock_fn(app->lcd_clock_ctx, 1u);
            /* Compose in RAM. Wake transfers the latest picture before
             * enabling the light, including when GRAM lost power. */
            app->panel_asleep = 0u;
            if (((need_redraw != 0u) && (app_draw_router(app) != DEN_OK))
                || (den_bringup_wake(&app->bringup) != DEN_OK))
            {
                app->display_faults++;
                app->panel_asleep = 1u;
                app->light_off = 1u;
                app->redraw_needed_on_wake = 1u;
                return;
            }
            app->ui_dirty = 0u;
            app->draw_pending = 0u;
            app->redraw_needed_on_wake = 0u;
        }
        else if (app->light != NULL)
        {
            (void)den_backlight_on(app->light);
        }
    }
    app->sleep_expired = 0u;
}

/* §6.6's auto-standby (Wave 4), once per pass. Due only when nothing is
 * playing, nothing is plugged in (charging_active, set by main.c from VBUS,
 * USB activity or the charging screen), and the idle reference is older
 * than the threshold — 90 s, or 30 s under Hold. The reference is the last
 * input, reset again whenever playback pauses or stops, so pausing after
 * hours of playback earns the full grace after the pause instead of an
 * instant power-off. */
static void app_service_auto_standby(den_app *app)
{
    uint8_t playing =
        (app->playback != NULL)
            ? den_playback_bridge_is_playing(app->playback)
            : 0u;
    den_time_t now_us = den_time_now();
    uint32_t limit_us;

    if ((app->prev_playing != 0u) && (playing == 0u))
    {
        app->last_input_us = now_us;
    }
    app->prev_playing = playing;

    if ((playing != 0u) || (app->charging_active != 0u))
    {
        app->auto_standby_due = 0u;
        return;
    }
    limit_us = (app->hold_active != 0u) ? DEN_APP_HOLD_STANDBY_MS
                                        : DEN_APP_AUTO_STANDBY_MS;
    /* Subtract in microseconds, then scale: dividing each timestamp to
     * milliseconds first made an idle span straddling the wrap read as
     * ~49 days and fired standby at once. The product is 30 s or 90 s in
     * microseconds, far inside 32 bits, and the idle span itself is far
     * below den_time's comparison range, so the unsigned difference is
     * unambiguous either side of a wrap. */
    if ((uint32_t)(now_us - app->last_input_us)
        >= limit_us * APP_US_PER_MS)
    {
        app->auto_standby_due = 1u;
    }
}

/* §8.9's firmware-side interaction allowlist. Root is deliberately not a
 * safe-mode destination: its Artists, Playlists, Sleep and Settings rows are
 * outside the limited album-list/playback interface. Charging, Sync and Error
 * remain reachable because cable recovery must not be locked out. */
static uint8_t app_safe_mode_screen_allowed(den_ui_screen screen)
{
    switch (screen)
    {
    case DEN_UI_SCREEN_ALBUMS:
    case DEN_UI_SCREEN_ALBUM_INFO:
    case DEN_UI_SCREEN_NOW_PLAYING:
    case DEN_UI_SCREEN_CHARGING:
    case DEN_UI_SCREEN_SYNC:
    case DEN_UI_SCREEN_ERROR:
        return 1u;
    default:
        return 0u;
    }
}

/* Close the shared router's bypasses at the firmware composition seam. The
 * shared screen filter still owns ordinary navigation; this pass also covers
 * direct show calls, Menu-hold's Root reset, and Now Playing's subviews. */
static uint8_t app_safe_mode_enforce(den_app *app)
{
    den_ui_screen old_screen;
    uint8_t old_view;
    uint8_t old_carrying;

    if (den_ui_router_safe_mode(&app->ui_router) == 0u)
    {
        return 0u;
    }
    old_screen = app->ui_router.active;
    old_view = app->ui_router.now_playing.view;
    old_carrying = app->ui_router.now_playing.queue_carrying;

    if (app_safe_mode_screen_allowed(old_screen) == 0u)
    {
        /* Root's show operation resets the stack, so Albums can be opened even
         * when a forbidden direct call left the router at full depth. */
        (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ROOT);
        (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ALBUMS);
    }
    if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
        && ((app->ui_router.now_playing.view >= (uint8_t)DEN_UI_NP_VIEW_COUNT)
            || (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
            || (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
            || (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_NOTES)))
    {
        app->ui_router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    }
    if (app->ui_router.now_playing.queue_carrying != 0u)
    {
        if (app->playback != NULL)
        {
            (void)den_playback_bridge_queue_cancel(app->playback);
        }
        app->ui_router.now_playing.queue_carrying = 0u;
    }
    return (uint8_t)((old_screen != app->ui_router.active)
                     || (old_view != app->ui_router.now_playing.view)
                     || (old_carrying
                         != app->ui_router.now_playing.queue_carrying));
}

static uint8_t app_safe_mode_countdown_cancel(den_app *app)
{
    uint8_t changed = (uint8_t)((app->safe_mode_counting != 0u)
                                || (app->ui_router.error.safe_mode_countdown
                                    != 0u));

    app->safe_mode_counting = 0u;
    app->safe_mode_tick_at = 0u;
    app->ui_router.error.safe_mode_countdown = 0u;
    return changed;
}

/* §4.7 row 5's backlight timeout and §4.1's sleep timer, once per loop pass.
 * Both are settings the router owns; this function reads them through the
 * router's getters and acts only through the light's module and the timer's
 * own clear, so there is no second copy of either value (§3.1.2). */
static void app_service_timers(den_app *app)
{
    den_ui_root_sleep mode;
    uint32_t timeout_ms;
    uint32_t minutes;
    uint8_t safe_redraw;

    if (app->booted == 0u)
    {
        return;
    }

    safe_redraw = app_safe_mode_enforce(app);
    if ((app->safe_mode_counting != 0u)
        && ((app->ui_router.active != DEN_UI_SCREEN_ERROR)
            || (app->ui_router.error.safe_mode_available == 0u)
            || (app->centre_down == 0u)
            || (den_ui_router_safe_mode(&app->ui_router) != 0u)))
    {
        safe_redraw = (uint8_t)(safe_redraw
                                | app_safe_mode_countdown_cancel(app));
    }
    if (safe_redraw != 0u)
    {
        (void)app_draw_router(app);
        app->ui_dirty = 1u;
    }

    /* The user's own timeout, at exactly its length: app_enter_light_off
     * only adds the panel sleep and the LCD clock gate behind the same
     * backlight edge, so no timeout is shortened by a millisecond. */
    timeout_ms = den_ui_router_backlight_timeout_ms(&app->ui_router);
    if ((timeout_ms > 0u) && (app->light_off == 0u)
        && (den_time_since(app->last_activity_us)
            >= timeout_ms * APP_US_PER_MS))
    {
        app_enter_light_off(app);
    }

    /* Arm on a change of mode, and only then: re-arming every pass would make
     * the timer a timeout on the last input rather than the choice a person
     * made. Off and End of album both carry no minutes and clear the countdown;
     * sleep_mode tells the two 0s apart, and this only needs the minutes. The
     * countdown is a uint32_t remainder rather than a signed deadline compare
     * so 45 and 60 minutes are unambiguous across den_time_t's 35-minute
     * comparison range. */
    mode = den_ui_router_sleep_mode(&app->ui_router);

    /* While the cable owns the screen the sleep timer must not power the
     * device off mid-sync: disarm it outright rather than deferring the
     * expiry to the first pass after the cable leaves. Clear the router's
     * selection and persist Off too, so Root and the next boot do not show an
     * active timer whose countdown is gone; sleep_mode_seen follows the
     * cleared mode, so leaving Sync cannot re-arm the old choice. */
    if (app->ui_router.active == DEN_UI_SCREEN_SYNC)
    {
        app->sleep_remaining_us = 0u;
        app->sleep_last_us = 0u;
        app->sleep_deadline_us = 0u;
        app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
        if (app->playback != NULL)
        {
            app->playback->album_sleep_expired = 0u;
        }
        den_ui_router_clear_sleep(&app->ui_router);
        app_persist_sleep_timer(app);
    }
    else if ((uint8_t)mode != app->sleep_mode_seen)
    {
        den_time_t now = den_time_now();

        app->sleep_mode_seen = (uint8_t)mode;
        minutes = den_ui_router_sleep_minutes(&app->ui_router);
        if (minutes > 0u)
        {
            uint64_t span = (uint64_t)minutes * APP_US_PER_MINUTE;

            app->sleep_remaining_us = span;
            app->sleep_last_us = now;
            app->sleep_deadline_us = (den_time_t)(now + span);
        }
        else
        {
            app->sleep_remaining_us = 0u;
            app->sleep_last_us = 0u;
            app->sleep_deadline_us = 0u;
        }
    }

    if ((app->ui_router.active != DEN_UI_SCREEN_SYNC)
        && (app->sleep_remaining_us > 0u))
    {
        den_time_t now = den_time_now();
        uint32_t delta = (uint32_t)(now - app->sleep_last_us);

        app->sleep_last_us = now;
        if (delta >= app->sleep_remaining_us)
        {
            app->sleep_remaining_us = 0u;
            app->sleep_last_us = 0u;
            app->sleep_deadline_us = 0u;
            app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
            den_ui_router_clear_sleep(&app->ui_router);
            app_persist_sleep_timer(app);
            app_enter_light_off(app);
            app->sleep_expired = 1u;
            (void)app_draw_router(app);
            app->ui_dirty = 1u;
        }
        else
        {
            app->sleep_remaining_us -= delta;
            if (!app->light_off && app->ui_router.active == DEN_UI_SCREEN_ROOT &&
                app->ui_router.root.selected == DEN_UI_ROOT_SLEEP &&
                ((app->sleep_remaining_us+delta)>>22) != (app->sleep_remaining_us>>22))
                app->draw_pending = 1u;
            app->sleep_deadline_us =
                (den_time_t)(now + app->sleep_remaining_us);
        }
    }

    if ((app->playback != NULL) && (app->playback->album_sleep_expired != 0u))
    {
        app->playback->album_sleep_expired = 0u;
        app->sleep_remaining_us = 0u;
        app->sleep_last_us = 0u;
        app->sleep_deadline_us = 0u;
        app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
        den_ui_router_clear_sleep(&app->ui_router);
        app_persist_sleep_timer(app);
        app_enter_light_off(app);
        app->sleep_expired = 1u;
        (void)app_draw_router(app);
        app->ui_dirty = 1u;
    }

    /* §6.6's standby, beside the two timers above: same pass cadence, same
     * "the program acts on the flag" split (main.c powers off). */
    app_service_auto_standby(app);

    if (app->safe_mode_counting != 0u)
    {
        if (den_time_since(app->safe_mode_tick_at) >= 1000000u)
        {
            app->safe_mode_tick_at = den_time_now();
            if (app->ui_router.error.safe_mode_countdown > 1u)
            {
                app->ui_router.error.safe_mode_countdown--;
            }
            else
            {
                app->safe_mode_counting = 0u;
                app->safe_mode_tick_at = 0u;
                app->ui_router.error.safe_mode_countdown = 0u;
                den_ui_router_set_safe_mode(&app->ui_router, 1u);
                /* Release or invalidation cancels before this point, so a
                 * completed hold always opens the §8.9 album list itself,
                 * never the unrestricted Root menu. Reset the stack first so
                 * an Error screen at full depth cannot refuse the transition. */
                (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ROOT);
                (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ALBUMS);
                (void)app_safe_mode_enforce(app);
            }
            (void)app_draw_router(app);
            app->ui_dirty = 1u;
        }
    }
}

/* The pass that ends the boot. §4.1's Root screen is the first thing a person
 * sees; it is drawn once here, into the framebuffer the boot filled, and the
 * loop's display participant pushes it as bands from the next pass on.
 *
 * The router is initialised here and not in den_app_init because it points at
 * its own setting table (den_ui_router.h says why), and a copy of the router
 * would leave that pointer behind. One instance, one initialisation, in the
 * place it becomes the screen. */
static void app_enter_loop(den_app *app)
{
    den_ui_frame_bind(&app->ui_frame, &app->bringup.fb);
    app->ui_frame.motion.boot = 1u;
    app->ui_frame.motion.boot_at = den_time_now();
    den_ui_router_init(&app->ui_router);
    app->album_tick_at = app->preview_at = den_time_now();
    /* Deal the §4.1 games from the clock: init's fixed seed only keeps the
     * screens non-empty until the firmware has a clock worth seeding from. */
    (void)den_ui_router_seed_games(&app->ui_router, den_time_now());

    den_ui_albums_init(&app->albums, NULL, 0u);
    den_ui_artists_init(&app->artists, NULL, 0u);
    den_ui_playlists_init(&app->playlists, NULL, 0u);
    den_ui_podcasts_init(&app->podcasts, NULL, 0u);
    den_ui_audiobooks_init(&app->audiobooks, NULL, 0u);
    den_ui_album_info_init(&app->album_info, NULL, NULL, 0u);
    den_ui_artist_detail_init(&app->artist_detail, NULL, NULL, 0u);
    den_ui_playlist_detail_init(&app->playlist_detail, NULL, NULL, 0u);
    den_ui_podcast_detail_init(&app->podcast_detail, NULL, NULL, 0u);
    den_ui_audiobook_detail_init(&app->audiobook_detail, NULL, NULL, 0u);

    app->ui_router.library.albums = &app->albums;
    app->ui_router.library.artists = &app->artists;
    app->ui_router.library.playlists = &app->playlists;
    app->ui_router.library.podcasts = &app->podcasts;
    app->ui_router.library.audiobooks = &app->audiobooks;
    app->ui_router.library.album_info = &app->album_info;
    app->ui_router.library.artist_detail = &app->artist_detail;
    app->ui_router.library.playlist_detail = &app->playlist_detail;
    app->ui_router.library.podcast_detail = &app->podcast_detail;
    app->ui_router.library.audiobook_detail = &app->audiobook_detail;

    /* §5.6's accent, §4.7 row 5, and the five settings §4.7/§4.4 keep: restored
     * before the first frame is drawn so the person sees the settings they
     * chose, not the defaults followed by a repaint. */
    app_load_settings(app);
    /* Keep the lit splash at the inherited level until preferences arrive.
     * A provisional default between two real levels is a visible flash. */
    if (app->warm_boot == 0u)
        app_apply_brightness(app);
    (void)den_app_update_about(app);

    /* The light is on (den_bringup_boot left it on) and this pass is the first
     * activity there has ever been, so both timers start from here. A restored
     * timed sleep choice arms now; Off and End of album carry no countdown. */
    app->last_activity_us = den_time_now();
    app->last_input_us = app->last_activity_us;
    app->prev_playing = 0u;
    app->light_off = 0u;
    app->sleep_expired = 0u;
    app->sleep_deadline_us = 0u;
    app->sleep_remaining_us = 0u;
    app->sleep_last_us = 0u;
    app->sleep_mode_seen = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
    {
        uint32_t minutes = den_ui_router_sleep_minutes(&app->ui_router);

        if (minutes > 0u)
        {
            den_time_t now = den_time_now();
            uint64_t span = (uint64_t)minutes * APP_US_PER_MINUTE;

            app->sleep_remaining_us = span;
            app->sleep_last_us = now;
            app->sleep_deadline_us = (den_time_t)(now + span);
        }
    }

    (void)app_draw_router(app);
    app->ui_dirty = 1u;
    app->booted = 1u;
}

/* §10.8's first firmware group: the panel.
 *
 * One call, and the deadline is not consulted, for a reason that is the display
 * service's rather than this file's: den_bringup_boot is a spine, not a state
 * machine — it runs clock, controller, panel init, first frame, display on and
 * the light in one function. It cannot be sliced from above without a second
 * version of it, and den_startup.h states the consequence: its limit is checked
 * on the way in and on the way out, not during (§10.9). The first sliced work
 * this image owns is the flush in the loop below.
 *
 * A failure is reported as DEN_ERR_STATE — the panel is not in the state the
 * sequence needs — because that is the whole truth den_startup needs: the step
 * did not complete. The specific reason is kept in panel_error, where the report
 * can name it. It is not an inspection of the display service's code: it is the
 * den_err that call returned, kept at its own width. */
static den_err panel_step(den_startup_step *self, den_time_t deadline)
{
    den_app_panel *panel = (den_app_panel *)self;
    den_app *app = panel->app;
    den_err err;

    (void)deadline;

    if (app->panel_table == NULL)
    {
        app->panel_error = DEN_ERR_ARGUMENT;
        return DEN_ERR_STATE;
    }

    err = (app->warm_boot != 0u)
              ? den_bringup_attach(&app->bringup, app->panel_table, app->light)
              : den_bringup_boot(&app->bringup, app->panel_table, app->light);
    if (err != DEN_OK)
    {
        app->panel_error = err;
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

/* Hand one event to the router and remember that a screen changed. Every
 * dispatch goes through here so "did anything move" has one answer, and the
 * redraw below is once per pass rather than once per event. */
static void app_dispatch(den_app *app, den_ui_input_event event, uint8_t *handled)
{
    if (den_ui_router_safe_mode(&app->ui_router) != 0u)
    {
        if (app_safe_mode_enforce(app) != 0u)
        {
            *handled = 1u;
        }
        /* Centre's ordinary Now Playing meaning is "next view". Safe mode has
         * no lyrics or queue view, so it must not cycle into either one. */
        if ((event == DEN_UI_INPUT_CENTER_HOLD)
            || ((event == DEN_UI_INPUT_CENTER)
                && (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)))
        {
            return;
        }
    }
    if (den_ui_router_handle_event(&app->ui_router, event) == DEN_OK)
    {
        *handled = 1u;
    }
    if ((den_ui_router_safe_mode(&app->ui_router) != 0u)
        && (app_safe_mode_enforce(app) != 0u))
    {
        *handled = 1u;
    }
}

static void app_listening_action(den_app *app)
{
    /* Clockwise from Energetic, in the order shown by the selector. */
    static const int8_t moods[DEN_UI_MOOD_DIRECTIONS][2] = {
        {0, 100}, {71, 71}, {100, 0}, {71, -71},
        {0, -100}, {-71, -71}, {-100, 0}, {-71, 71}
    };
    den_ui_router *router = &app->ui_router;
    uint8_t argument;
    uint32_t total_ms;
    uint32_t count;
    den_err err;
    den_ui_listening_action action = den_ui_router_take_listening_action(
        router, &argument);

    if (action == DEN_UI_LISTENING_NONE)
        return;
    if (app->playback == NULL)
    {
        router->listening_status = "Playback unavailable";
        return;
    }

    switch (action)
    {
    case DEN_UI_LISTENING_PREMIERE:
        err = den_playback_bridge_start_premiere(app->playback);
        if (err != DEN_OK)
            router->listening_status = "Open a playable album first";
        break;
    case DEN_UI_LISTENING_DURATION:
        err = den_playback_bridge_play_perfect_duration(app->playback,
            argument, &total_ms, &count);
        if (err != DEN_OK)
            router->listening_status = "No playable music found";
        break;
    case DEN_UI_LISTENING_MOOD:
        if (argument >= DEN_UI_MOOD_DIRECTIONS)
            return;
        err = den_playback_bridge_play_mood(app->playback,
            moods[argument][0], moods[argument][1]);
        if (err != DEN_OK)
            router->listening_status = "Sync Mood Compass from DenPod Companion";
        break;
    case DEN_UI_LISTENING_PIN:
        err = den_playback_bridge_pin_current(app->playback);
        router->listening_status = err == DEN_OK ? "Memory pin saved" :
            app->playback->current_hash == 0u ? "Play a track to pin it" :
            "Could not save memory pin";
        return;
    case DEN_UI_LISTENING_ROOM:
        err = den_playback_bridge_switch_room(app->playback, argument);
        router->listening_status = err == DEN_OK ? "Room ready" :
                                   "Could not switch rooms";
        return;
    default:
        return;
    }
    if (err == DEN_OK)
    {
        router->now_playing.view = DEN_UI_NP_VIEW_FULL;
        (void)den_ui_router_show(router, DEN_UI_SCREEN_NOW_PLAYING);
    }
}

/* §6.2's rows and §6.4's buttons, dispatched into §4.6's mapping. The wheel
 * turns clockwise into DOWN because a clockwise turn moves a list's selection
 * downward (den_ui_router.h's names), and §6.2's positive rows are "later in
 * the list" — the same sense, said once.
 *
 * Nothing is polled before the boot: a turn with no screen has nothing to move,
 * and the service that owns the wheel's one poll (§1.2) must not become a second
 * poller by polling anyway. The boot's own passes do not consume wheel motion
 * either, which is what a person expects from a device whose screen is dark.
 *
 * §4.6's hold is timed here rather than in the service, because "held" is a
 * screen's meaning and den_input.h says so: the service reports `down`, the
 * consumer decides how long is long. The press itself pops one level first (a
 * short press is the ordinary case), and reaching DEN_APP_MENU_HOLD_US without a
 * release clears the stack instead. */
static void input_step(den_sched_participant *self, den_time_t deadline)
{
    den_app_input *input = (den_app_input *)self;
    den_app *app = input->app;
    den_input_event ev;
    uint8_t handled = 0u;

    (void)deadline;

    if (app->booted == 0u)
    {
        return;
    }
    if (den_input_poll(&app->input, &ev) != DEN_OK)
    {
        return;
    }
    app->hold_active = (ev.hold != 0u) ? 1u : 0u;

    /* §6.6: flipping hold ON cancels any held buttons without fabricating a
     * release edge, and keeps a dark screen asleep. */
    if ((ev.hold_changed != 0u) && (ev.hold != 0u))
    {
        /* Hold engaging mid-scrub must not leave Now Playing stuck in
         * scrub mode: end the scrub in the bridge (and its UI flag)
         * before the held buttons are forgotten. */
        if (((app->prev_scrub_active != 0u)
             || (app->next_scrub_active != 0u))
            && (app->playback != NULL))
        {
            den_playback_bridge_scrub_end(app->playback);
            (void)app_draw_router(app);
        }
        app->play_down = 0u;
        app->play_hold_fired = 0u;
        app->centre_down = 0u;
        app->centre_hold_fired = 0u;
        app->prev_down = 0u;
        app->prev_scrub_active = 0u;
        app->next_down = 0u;
        app->next_scrub_active = 0u;
        app->menu_down = 0u;
        app->menu_hold_fired = 0u;
        if (app_safe_mode_countdown_cancel(app) != 0u)
        {
            (void)app_draw_router(app);
            app->ui_dirty = 1u;
        }
        /* Engaging Hold is an interaction (the 30 s standby counts from
         * here) but it never wakes a dark screen: §6.6's hold blocks the
         * wheel and every button, this switch included as a wake. */
        app->last_input_us = den_time_now();
        return;
    }

    /* A Safe Mode hold is one continuous Centre press. Release, a screen
     * change, or loss of availability cancels before the wake early-return;
     * otherwise a release consumed by waking could leave the countdown alive. */
    if ((app->safe_mode_counting != 0u)
        && (((ev.down & DEN_INPUT_BTN_CENTRE) == 0u)
            || (app->ui_router.active != DEN_UI_SCREEN_ERROR)
            || (app->ui_router.error.safe_mode_available == 0u)))
    {
        if (app_safe_mode_countdown_cancel(app) != 0u)
        {
            handled = 1u;
            if (app->light_off != 0u)
            {
                app->redraw_needed_on_wake = 1u;
            }
        }
    }

    /* Any contact or turn is activity, including the hold switch's flip. A
     * dark screen wakes without moving (§3.6), so the pass that brings the
     * light back consumes the event and the next pass moves the selection. */
    if ((ev.rows != 0) || (ev.pressed != 0u) || (ev.down != 0u)
        || (ev.hold_changed != 0u))
    {
        if (app->light_off != 0u)
        {
            app_note_activity(app);
            return;
        }
        if ((app->ui_router.active == DEN_UI_SCREEN_ROOT)
            && (app->ui_router.root.update_notice != NULL))
        {
            app->ui_router.root.update_notice = NULL;
            app->draw_pending = 1u;
        }
        app->last_activity_us = den_time_now();
        app->last_input_us = app->last_activity_us;
    }

    /* §3.6 / §6.6: any button edge dismisses the Charging screen back to Root
     * until 30 s pass with no interaction or the cable is replugged. */
    if ((app->ui_router.active == DEN_UI_SCREEN_CHARGING) && (ev.pressed != 0u))
    {
        if (den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ROOT) == DEN_OK)
        {
            app->charging_dismissed = 1u;
            app->centre_down = 0u;
            app->play_down = 0u;
            app->prev_down = 0u;
            app->next_down = 0u;
            app->menu_down = 0u;
            (void)app_safe_mode_enforce(app);
            if (app->library != NULL)
            {
                app->library_changed = (den_library_bridge_service(app->library) != 0) ? 1u : 0u;
            }
            (void)app_draw_router(app);
            app->ui_dirty = 1u;
        }
        return;
    }

    /* Enforce before any wheel, game, queue or hold bookkeeping, not only
     * when an event reaches the shared router. */
    if (app_safe_mode_enforce(app) != 0u)
    {
        handled = 1u;
    }

    /* Consume button edges here, before any playback hold or release
     * bookkeeping. A held key makes exactly one move. */
    if ((app->ui_router.active >= DEN_UI_SCREEN_GAME2048)
        && (app->ui_router.active <= DEN_UI_SCREEN_TIMELINE))
    {
        den_ui_router *r = &app->ui_router;
        uint8_t *motion = (r->active == DEN_UI_SCREEN_GAME2048)
                          ? &r->game2048.motion : &r->sudoku.motion;
        app->menu_down = app->play_down = 0u;
        app->prev_down = app->next_down = 0u;
        if (ev.pressed & DEN_INPUT_BTN_CENTRE)
        {
            app->centre_down = 1u;
            app->centre_down_at = den_time_now();
        }
        else if (app->centre_down && den_time_since(app->centre_down_at) >= DEN_APP_CENTER_QUEUE_HOLD_US)
        {
            app->centre_down = 0u;
            app_dispatch(app, DEN_UI_INPUT_CENTER_HOLD, &handled);
        }
        else if (app->centre_down && !(ev.down & DEN_INPUT_BTN_CENTRE))
        {
            app->centre_down = 0u;
            app_dispatch(app, DEN_UI_INPUT_CENTER, &handled);
        }
        else if (ev.pressed & DEN_INPUT_BTN_MENU)
            app_dispatch(app, DEN_UI_INPUT_MENU, &handled);
        else if (ev.pressed & DEN_INPUT_BTN_PLAY)
            app_dispatch(app, DEN_UI_INPUT_PLAY_PAUSE, &handled);
        else if (ev.pressed & DEN_INPUT_BTN_PREV)
            app_dispatch(app, DEN_UI_INPUT_PREV, &handled);
        else if (ev.pressed & DEN_INPUT_BTN_NEXT)
            app_dispatch(app, DEN_UI_INPUT_NEXT, &handled);
        else if ((r->active != DEN_UI_SCREEN_GAME2048) || r->game_options)
        {
            while (ev.rows != 0)
            {
                app_dispatch(app, ev.rows > 0 ? DEN_UI_INPUT_WHEEL_CW
                                              : DEN_UI_INPUT_WHEEL_CCW, &handled);
                ev.rows += (ev.rows > 0) ? -1 : 1;
            }
        }
        if (r->active == DEN_UI_SCREEN_CHESS && !r->game_options && den_ui_router_chess_tick(r))
            handled = 1u;
        if (!app->playback && (r->active == DEN_UI_SCREEN_NEEDLE || r->active == DEN_UI_SCREEN_TIMELINE))
        {
            den_ui_music_game *q = &r->quiz[r->active == DEN_UI_SCREEN_TIMELINE];
            if (q->save.stage == DEN_QUIZ_IDLE) { q->save.stage = DEN_QUIZ_EMPTY; handled = 1u; }
        }
        if (handled)
            app->game_frame_at = den_time_now();
        else if (*motion != 0u)
        {
            while ((*motion != 0u) && (den_time_since(app->game_frame_at) >= DEN_UI_FRAME_US))
            {
                --*motion;
                app->game_frame_at += DEN_UI_FRAME_US;
                handled = 1u;
            }
        }
        if (handled)
            (void)app_draw_router(app);
        return;
    }

    if (ev.rows != 0)
    {
        den_ui_motion_turn(&app->ui_frame.motion,&app->ui_router,ev.rows,den_time_now());
        if (app->ui_frame.motion.edge) app->draw_pending = 1u;
        if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
            && (app->ui_router.now_playing.view == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
            && (app->ui_router.now_playing.queue_carrying != 0u)
            && (app->playback != NULL))
        {
            if (den_playback_bridge_queue_move_carry(app->playback, ev.rows)
                != 0)
            {
                handled = 1u;
            }
        }
        else
        {
            const den_ui_input_event event = (ev.rows > 0)
                                                 ? DEN_UI_INPUT_WHEEL_CW
                                                 : DEN_UI_INPUT_WHEEL_CCW;
            int32_t left = (ev.rows > 0) ? ev.rows : -ev.rows;

            if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                && (app->ui_router.now_playing.view
                    == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
                && (app->playback != NULL))
            {
                den_playback_bridge_note_lyric_scroll(app->playback);
            }
            while (left > 0)
            {
                app_dispatch(app, event, &handled);
                left--;
            }
        }
    }

    if (((ev.ladder == 0u) || (app->library == NULL))
        && (app->ladder_active != 0u))
    {
        den_ui_router_set_ladder(&app->ui_router, 0u);
        app->ladder_active = 0u;
        handled = 1u;
    }

    /* CENTRE button: defer release only inside Queue view (for drop/play-from
     * vs hold-to-remove) and Error screen when Safe Mode is offered (for 3 s
     * hold -> 10 s countdown). On every other screen fire immediately on edge. */
    {
        uint8_t defer_centre = 0u;

        if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
            && (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_QUEUE))
        {
            defer_centre = 1u;
        }
        else if ((app->ui_router.active == DEN_UI_SCREEN_ERROR)
                 && (app->ui_router.error.safe_mode_available != 0u))
        {
            defer_centre = 1u;
        }

        if ((ev.pressed & DEN_INPUT_BTN_CENTRE) != 0u)
        {
            if (defer_centre != 0u)
            {
                app->centre_down = 1u;
                app->centre_down_at = den_time_now();
                app->centre_hold_fired = 0u;
            }
            else
            {
                den_ui_screen before = app->ui_router.active;

                app->centre_down = 0u;
                app->centre_hold_fired = 0u;
                app_dispatch(app, DEN_UI_INPUT_CENTER, &handled);
                app_listening_action(app);
                if ((before == DEN_UI_SCREEN_ALBUM_INFO)
                    && (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                    && (app->playback != NULL))
                {
                    den_playback_bridge_select(app->playback,
                                               app->album_info.selected);
                }
                else if ((before == DEN_UI_SCREEN_PLAYLIST_DETAIL)
                         && (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                         && (app->playback != NULL))
                {
                    den_playback_bridge_select_playlist(
                        app->playback, app->playlist_detail.selected);
                }
                else if ((before == DEN_UI_SCREEN_PODCAST_DETAIL)
                         && (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                         && (app->playback != NULL))
                {
                    den_playback_bridge_select_podcast(
                        app->playback, app->podcast_detail.selected);
                }
                else if ((before == DEN_UI_SCREEN_AUDIOBOOK_DETAIL)
                         && (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                         && (app->playback != NULL))
                {
                    den_playback_bridge_select_audiobook(
                        app->playback, app->audiobook_detail.selected);
                }
                else if (app->playback != NULL)
                {
                    uint32_t lyric_idx = 0u;
                    uint8_t similar_start = 0u;

                    if (den_ui_now_playing_take_lyric_seek(
                            &app->ui_router.now_playing, &lyric_idx)
                        != 0u)
                    {
                        (void)den_playback_bridge_seek_lyric(app->playback,
                                                             lyric_idx);
                        handled = 1u;
                    }
                    else if (den_ui_router_take_similar_play(&app->ui_router,
                                                             &similar_start)
                             != 0u)
                    {
                        if (den_playback_bridge_play_similar(app->playback,
                                                             similar_start)
                            != 0)
                        {
                            handled = 1u;
                        }
                    }
                }
            }
        }
        else if (((ev.down & DEN_INPUT_BTN_CENTRE) != 0u)
                 && (app->centre_down != 0u))
        {
            den_time_t held = den_time_since(app->centre_down_at);

            if ((app->centre_hold_fired == 0u)
                && (app->ui_router.active == DEN_UI_SCREEN_ERROR)
                && (app->ui_router.error.safe_mode_available != 0u)
                && (den_ui_router_safe_mode(&app->ui_router) == 0u)
                && (held >= DEN_APP_SAFE_MODE_HOLD_US))
            {
                app->centre_hold_fired = 1u;
                app->safe_mode_counting = 1u;
                app->ui_router.error.safe_mode_countdown =
                    (uint8_t)DEN_APP_SAFE_MODE_SECONDS;
                app->safe_mode_tick_at = den_time_now();
                handled = 1u;
            }
            else if ((app->centre_hold_fired == 0u)
                     && (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                     && (app->ui_router.now_playing.view
                         == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
                     && (held >= DEN_APP_CENTER_QUEUE_HOLD_US))
            {
                app->centre_hold_fired = 1u;
                if ((app->playback != NULL)
                    && (app->ui_router.now_playing.queue_carrying == 0u))
                {
                    if (den_playback_bridge_queue_remove(app->playback) != 0)
                    {
                        handled = 1u;
                    }
                }
            }
        }
        else if (app->centre_down != 0u)
        {
            if (app->centre_hold_fired == 0u)
            {
                if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                    && (app->ui_router.now_playing.view
                        == (uint8_t)DEN_UI_NP_VIEW_QUEUE))
                {
                    if ((app->playback != NULL)
                        && (app->ui_router.now_playing.queue_carrying != 0u))
                    {
                        (void)den_playback_bridge_queue_drop(app->playback);
                        handled = 1u;
                    }
                    else if ((app->playback != NULL)
                             && (app->ui_router.now_playing.queue_count > 0u))
                    {
                        (void)den_playback_bridge_queue_play_from(
                            app->playback);
                        handled = 1u;
                    }
                    else
                    {
                        app_dispatch(app, DEN_UI_INPUT_CENTER, &handled);
                    }
                }
                else
                {
                    app_dispatch(app, DEN_UI_INPUT_CENTER, &handled);
                }
            }
            app->centre_down = 0u;
            app->centre_hold_fired = 0u;
        }
    }

    /* PLAY button: short press toggles Play/Pause; hold picks up in Queue or
     * queues/opens Now Playing from lists. */
    if ((ev.pressed & DEN_INPUT_BTN_PLAY) != 0u)
    {
        app->play_down = 1u;
        app->play_down_at = den_time_now();
        app->play_hold_fired = 0u;
    }
    else if (((ev.down & DEN_INPUT_BTN_PLAY) != 0u) && (app->play_down != 0u))
    {
        if ((app->play_hold_fired == 0u)
            && (den_time_since(app->play_down_at) >= DEN_APP_PLAY_HOLD_US))
        {
            app->play_hold_fired = 1u;
            if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                && (app->ui_router.now_playing.view
                    == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
                && (app->playback != NULL))
            {
                if (den_playback_bridge_queue_pick_up(app->playback) != 0)
                {
                    handled = 1u;
                }
            }
            else if ((app->ui_router.active == DEN_UI_SCREEN_ALBUM_INFO)
                     && (app->library != NULL) && (app->playback != NULL)
                     && (app->album_info.selected
                         < app->library->album_track_count))
            {
                if (den_playback_bridge_queue_play_or_append_track(
                        app->playback,
                        app->library->album_refs[app->album_info.selected],
                        0u)
                    != 0)
                {
                    app_dispatch(app, DEN_UI_INPUT_PLAY_HOLD, &handled);
                }
            }
            else if ((app->ui_router.active == DEN_UI_SCREEN_PLAYLIST_DETAIL)
                     && (app->library != NULL) && (app->playback != NULL)
                     && (app->playlist_detail.selected
                         < app->library->playlist_track_count))
            {
                if (den_playback_bridge_queue_play_or_append_track(
                        app->playback,
                        app->library
                            ->playlist_data[app->library->playlist_loaded_index]
                            .refs[app->playlist_detail.selected],
                        0u)
                    != 0)
                {
                    app_dispatch(app, DEN_UI_INPUT_PLAY_HOLD, &handled);
                }
            }
            else
            {
                app_dispatch(app, DEN_UI_INPUT_PLAY_HOLD, &handled);
            }
        }
    }
    else if (app->play_down != 0u)
    {
        if (app->play_hold_fired == 0u)
        {
            app_dispatch(app, DEN_UI_INPUT_PLAY_PAUSE, &handled);
        }
        app->play_down = 0u;
        app->play_hold_fired = 0u;
    }

    /* PREV button: short release fires Prev/3-second rule; hold >= 500 ms
     * performs accelerating reverse scrub. */
    if ((ev.pressed & DEN_INPUT_BTN_PREV) != 0u)
    {
        app->prev_down = 1u;
        app->prev_down_at = den_time_now();
        app->prev_scrub_active = 0u;
    }
    else if (((ev.down & DEN_INPUT_BTN_PREV) != 0u) && (app->prev_down != 0u))
    {
        den_time_t held = den_time_since(app->prev_down_at);

        if ((app->prev_scrub_active == 0u) && (held >= DEN_APP_SCRUB_HOLD_US))
        {
            app->prev_scrub_active = 1u;
            app->scrub_last_at = den_time_now();
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_step(app->playback, -1,
                                               (uint32_t)(held / APP_US_PER_MS));
                handled = 1u;
            }
        }
        else if ((app->prev_scrub_active != 0u)
                 && (den_time_since(app->scrub_last_at)
                     >= DEN_APP_SCRUB_REPEAT_US))
        {
            app->scrub_last_at = den_time_now();
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_step(app->playback, -1,
                                               (uint32_t)(held / APP_US_PER_MS));
                handled = 1u;
            }
        }
    }
    else if (app->prev_down != 0u)
    {
        if (app->prev_scrub_active != 0u)
        {
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_end(app->playback);
            }
            handled = 1u;
        }
        else
        {
            app_dispatch(app, DEN_UI_INPUT_PREV, &handled);
            if (app->playback != NULL)
            {
                den_playback_bridge_prev(app->playback);
                handled = 1u;
            }
        }
        app->prev_down = 0u;
        app->prev_scrub_active = 0u;
    }

    /* NEXT button: short release advances Next; hold >= 500 ms performs
     * accelerating forward scrub. */
    if ((ev.pressed & DEN_INPUT_BTN_NEXT) != 0u)
    {
        app->next_down = 1u;
        app->next_down_at = den_time_now();
        app->next_scrub_active = 0u;
    }
    else if (((ev.down & DEN_INPUT_BTN_NEXT) != 0u) && (app->next_down != 0u))
    {
        den_time_t held = den_time_since(app->next_down_at);

        if ((app->next_scrub_active == 0u) && (held >= DEN_APP_SCRUB_HOLD_US))
        {
            app->next_scrub_active = 1u;
            app->scrub_last_at = den_time_now();
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_step(app->playback, 1,
                                               (uint32_t)(held / APP_US_PER_MS));
                handled = 1u;
            }
        }
        else if ((app->next_scrub_active != 0u)
                 && (den_time_since(app->scrub_last_at)
                     >= DEN_APP_SCRUB_REPEAT_US))
        {
            app->scrub_last_at = den_time_now();
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_step(app->playback, 1,
                                               (uint32_t)(held / APP_US_PER_MS));
                handled = 1u;
            }
        }
    }
    else if (app->next_down != 0u)
    {
        if (app->next_scrub_active != 0u)
        {
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_end(app->playback);
            }
            handled = 1u;
        }
        else
        {
            app_dispatch(app, DEN_UI_INPUT_NEXT, &handled);
            if (app->playback != NULL)
            {
                den_playback_bridge_next(app->playback);
                handled = 1u;
            }
        }
        app->next_down = 0u;
        app->next_scrub_active = 0u;
    }

    if ((ev.pressed & DEN_INPUT_BTN_MENU) != 0u)
    {
        app->menu_down = 1u;
        app->menu_down_at = den_time_now();
        app->menu_hold_fired = 0u;
        if (app_safe_mode_countdown_cancel(app) != 0u)
        {
            handled = 1u;
        }
        else if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                 && (app->ui_router.now_playing.view
                     == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
                 && (app->ui_router.now_playing.queue_carrying != 0u)
                 && (app->playback != NULL))
        {
            (void)den_playback_bridge_queue_cancel(app->playback);
            handled = 1u;
        }
        else
        {
            uint8_t was_lyric_browsing = (uint8_t)(
                (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                && (app->ui_router.now_playing.view
                    == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
                && (app->ui_router.now_playing.lyric_browsing != 0u));

            app_dispatch(app, DEN_UI_INPUT_MENU, &handled);
            if ((was_lyric_browsing != 0u) && (app->playback != NULL))
            {
                den_playback_bridge_reset_lyric_scroll(app->playback);
            }
        }
    }
    else if ((ev.down & DEN_INPUT_BTN_MENU) != 0u)
    {
        /* A Menu down edge consumed by waking the backlight (or held at boot)
         * has no press edge here; anchor the hold timer on this first poll. */
        if (app->menu_down == 0u)
        {
            app->menu_down = 1u;
            app->menu_down_at = den_time_now();
            app->menu_hold_fired = 0u;
        }
        if ((app->menu_hold_fired == 0u)
            && (den_time_since(app->menu_down_at) >= DEN_APP_MENU_HOLD_US))
        {
            app->menu_hold_fired = 1u;
            app_dispatch(app, DEN_UI_INPUT_MENU_HOLD, &handled);
        }
    }
    else
    {
        app->menu_down = 0u;
        app->menu_down_at = 0u;
        app->menu_hold_fired = 0u;
    }

    /* One redraw per pass, and only when something moved: the draw marks its own
     * dirty rows, and the display participant below pushes them as bands. A pass
     * with no event marks nothing, which is what keeps an idle pass free of
     * controller traffic (§12.16).
     *
     * The library's drill-down is refreshed *before* the draw: a Centre press
     * has just pushed Album Info or Artist Detail, and the first frame of that
     * screen must be the album or artist that was chosen, not the empty table
     * the loop was holding. The bridge's service is idempotent, so the pass
     * after this one costs a comparison. */
    if (handled != 0u)
    {
        if (app->library != NULL)
        {
            app->library_changed = (den_library_bridge_service(app->library) != 0) ? 1u : 0u;
            /* A wheel step can cross the resident window. Resolve the
             * selected letter after the refill and before the same draw. */
            if (ev.ladder != 0u)
            {
                uint8_t letter =
                    den_library_bridge_active_ladder_letter(app->library);

                den_ui_router_set_ladder(&app->ui_router, letter);
                app->ladder_active = (letter != 0u) ? 1u : 0u;
            }
        }
        (void)app_draw_router(app);
        app->ui_dirty = 1u;
    }
}

/* The loop's display participant, and the reason the loop is a loop rather than a
 * flush call: §12.12 says a transfer in flight is a state machine driven from
 * the yield loop, and den_fb.h names the caller — "on a device the main loop
 * calls den_fb_flush_step itself".
 *
 * At most one step per pass. That is the declared boundary: a band is one
 * window, one DMA start, and the rows it covers, and the framebuffer keeps
 * next_row, so returning between bands loses nothing and a whole screen is
 * pushed over several passes instead of one long one. An idle pass — nothing
 * dirty, nothing in flight — reads the dirty mask and returns without touching
 * the controller. "In flight" is the framebuffer's own `flushing` flag: this
 * step reads it through the owner and keeps no copy (§3.1.2).
 *
 * The deadline is not consulted here either, and the honest reason is that the
 * unit is already one step: the scheduler measures it against slice_us and
 * names this participant in the watchdog when a pass overruns (§12.11). Using
 * the deadline would mean looping bands until it passed, which turns the yield
 * into an interval rather than a boundary and makes the slice untestable on a
 * host whose clock only the suite advances. */
static void display_step(den_sched_participant *self, den_time_t deadline)
{
    den_app_display *display = (den_app_display *)self;
    den_app *app = display->app;
    den_fb *fb = &app->bringup.fb;
    uint8_t done = 0u;
    den_err err;

    (void)deadline;

    if (app->booted == 0u)
    {
        return; /* §10.8's order owns the boot; the loop begins after it */
    }

    /* A sleeping panel is never flushed to: background churn while dark
     * keeps ui_dirty clean, and the wake path repaints and flushes whole
     * before the light returns (app_note_activity). */
    if (app->panel_asleep != 0u)
    {
        app->ui_dirty = 0u;
        return;
    }

    if (fb->flushing == 0u)
    {
        /* A draw that refused, or landed while the LCD was flushing, is
         * retried here — before the next flush_begin, on an idle panel —
         * and the retry clears the flag only when it draws cleanly. */
        if (app->draw_pending != 0u)
        {
            if (app_draw_router(app) != DEN_OK)
            {
                return;
            }
        }
        if (den_fb_dirty_rows(fb) == 0u)
        {
            app->ui_dirty = 0u; /* the screen on the glass matches the buffer */
            app->pb_clock_dirty = 0u;
            return;
        }
        err = den_fb_flush_begin(fb);
        if (err != DEN_OK)
        {
            app->display_faults++;
            return;
        }
    }

    err = den_fb_flush_step(fb, &done);
    if (err != DEN_OK)
    {
        /* den_fb has already dropped the sequence it refused to advance. */
        app->display_faults++;
        return;
    }
    if (done != 0u)
    {
        app->ui_dirty = 0u;
        app->pb_clock_dirty = 0u;
    }
}

den_err den_app_init(den_app *app, const den_lcd_panel *panel,
                     den_backlight *light, den_wheel_read_fn wheel_read)
{
    den_err status;
    uint8_t *bytes;
    uint32_t i;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    bytes = (uint8_t *)app;
    for (i = 0u; i < (uint32_t)sizeof *app; ++i)
    {
        bytes[i] = 0u;
    }

    app->panel_table = panel;
    app->light = light;
    app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
    app->sleep_mode_saved = (uint8_t)DEN_UI_SLEEP_OFF;
    app->accent_saved = (uint8_t)DEN_UI_ACCENT_TERRACOTTA;
    /* §4.7 row 5's default is 15 s, option index DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX. */
    app->backlight_saved = (uint8_t)DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX;
    app->brightness_saved = 1u;
    app->repeat_saved = (uint8_t)DEN_UI_NP_REPEAT_OFF;
    app->volume_saved = DEN_PREFS_DEFAULT_VOLUME;
    app->panel_error = DEN_OK;

    /* §10.8 group 0. The limit is the provisional bound from the header, and
     * the expiry DEGRADES rather than refuses: a slow panel still comes up
     * (its own waits routinely outrun a guessed limit), and refusing turned
     * every slow-panel boot into a reset loop. The failure is still recorded
     * (panel_error, the failed step) — degraded is reported, not hidden. */
    app->panel.step.name = "panel";
    app->panel.step.timeout_us = DEN_APP_PANEL_LIMIT_US;
    app->panel.step.step = panel_step;
    app->panel.step.group = 0u;
    app->panel.step.on_expiry = (uint8_t)DEN_START_DEGRADE;
    app->panel.app = app;

    /* The wheel's service, and the participant that drives it. §1.2 allows one
     * poll per pass and this is the only call: den_input owns the den_wheel it
     * embeds, and nothing above this file can reach a second one. The NULL
     * reader is the idle stub, not an omission — den_wheel.h refuses a NULL and
     * a build with no board reader must still run. */
    status = den_input_init(&app->input,
                            (wheel_read != NULL) ? wheel_read : app_wheel_idle);
    if (status != DEN_OK)
    {
        return status;
    }

    app->input_step.part.name = "input";
    app->input_step.part.slice_us = DEN_APP_INPUT_SLICE_US;
    app->input_step.part.step = input_step;
    app->input_step.app = app;

    /* The display participant, which pushes what the screens drew. */
    app->display.part.name = "display";
    app->display.part.slice_us = DEN_APP_DISPLAY_SLICE_US;
    app->display.part.step = display_step;
    app->display.app = app;

    status = den_startup_init(&app->startup);
    if (status != DEN_OK)
    {
        return status;
    }
    status = den_startup_add(&app->startup, &app->panel.step);
    if (status != DEN_OK)
    {
        return status;
    }

    /* No sink. A slip is counted, named and kept, which is §12.11's half of the
     * contract; the half that reads it on a device has nowhere to write yet —
     * §9.5's state log is one of the gaps, and a sink that dropped the report
     * would be worse than the absence of one. The suite reads the counters. */
    den_watchdog_init(&app->watchdog, NULL);
    status = den_sched_init(&app->sched, &app->watchdog, DEN_SCHED_PASS_DEADLINE_US);
    if (status != DEN_OK)
    {
        return status;
    }

    /* Registration order is §11.13's: the wheel is polled before the painter, so
     * a slow band cannot delay the poll §6.7's 33 ms is measured from. */
    status = den_sched_add(&app->sched, &app->input_step.part);
    if (status != DEN_OK)
    {
        return status;
    }
    return den_sched_add(&app->sched, &app->display.part);
}

void den_app_confirm_update(den_app *app)
{
    if (app == NULL || app->booted == 0u)
        return;
    app->ui_router.root.update_notice = "DenPod " APP_VERSION_TEXT;
    app->update_shown_at = den_time_now();
    app->draw_pending = 1u;
}

den_err den_app_poll(den_app *app)
{
    return den_app_poll_paced(app,1);
}

den_err den_app_poll_paced(den_app *app, int audio_ready)
{
    den_err status;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    if (app->booted == 0u)
    {
        /* The engine's refusal is sticky: once den_startup_poll has returned
         * DEN_ERR_TIMEOUT, every later call returns it too (§10.9's expiry is
         * a refusal, not a retry), and this module keeps no copy of it. */
        status = den_startup_poll(&app->startup, den_time_now());
        if (status == DEN_ERR_TIMEOUT)
        {
            return DEN_ERR_TIMEOUT;
        }
        if (den_startup_finished(&app->startup) != 0)
        {
            app_enter_loop(app);
            return DEN_OK;
        }
        return DEN_ERR_BUSY;
    }

    if (app->light_off || app->panel_asleep)
        app->ui_frame.motion = (den_ui_motion){0};
    else
    {
        uint32_t limit = den_ui_router_backlight_timeout_ms(&app->ui_router);
        if ((!limit || den_time_since(app->last_activity_us) < limit*APP_US_PER_MS) &&
            den_ui_motion_due(&app->ui_frame.motion,&app->ui_router,den_time_now()))
            app->draw_pending = 1u;
    }
    if (app->ui_router.root.update_notice != NULL)
    {
        if ((app->ui_router.active != DEN_UI_SCREEN_ROOT) || (app->light_off != 0u))
            app->update_shown_at = den_time_now();
        else if (den_time_since(app->update_shown_at) >= 6000000u)
        {
            app->ui_router.root.update_notice = NULL;
            app->draw_pending = 1u;
        }
    }
    if (app->ui_router.active == DEN_UI_SCREEN_ALBUMS && !app->light_off && !app->panel_asleep)
    {
        if (den_ui_albums_tick(&app->albums,den_time_since(app->album_tick_at)))
            app->draw_pending = 1u;
    }
    else
        app->albums.hover_us = app->albums.title_step = app->albums.title_wait_us = 0u;
    app->album_tick_at = den_time_now();

    if (app->ui_router.active == DEN_UI_SCREEN_ROOT && !app->light_off &&
        !app->panel_asleep && !app->ui_router.root.update_notice &&
        app->ui_router.root.selected != DEN_UI_ROOT_SLEEP)
    {
        den_ui_root *home = &app->ui_router.root;
        den_ui_motion *m = &app->ui_frame.motion;
        if (m->preview_active && den_time_since(m->preview_at)>=DEN_UI_TRACK_TIME)
        {
            ++home->preview_index;
            m->preview_active=0;
            app->preview_at=den_time_now();
            app->draw_pending=1u;
        }
        else if (!m->preview_active && den_time_since(app->preview_at)>=2800000u)
        {
            m->preview_active=1;
            m->preview_at=den_time_now();
            app->draw_pending=1u;
        }
    }
    else
        app->preview_at = den_time_now();
    app->library_changed = 0u;
    den_sched_pass(&app->sched);
    /* The library's drill-down is refreshed before the picture is promised:
     * a Centre press inside the pass has just pushed Album Info or Artist
     * Detail, and the screen must draw the album or artist that was selected,
     * not the previous one. A refresh marks the frame dirty through the same
     * "one redraw per pass" rule the input participant uses. */
    if ((app->library != NULL) && (app->library_changed == 0u)
        && (den_library_bridge_service(app->library) != 0))
    {
        app->library_changed = 1u;
        /* A rebuilt window while dark is remembered, not drawn: the panel
         * is asleep and the wake repaints the new window whole. */
        if ((app->light_off != 0u) || (app->panel_asleep != 0u))
        {
            app->redraw_needed_on_wake = 1u;
        }
        else if (app_draw_router(app) == DEN_OK)
        {
            app->ui_dirty = 1u;
        }
    }
    /* The audio path: UI play/pause mirrored into the model, one bounded decode
     * step or I2S transfer, and Now Playing's live metadata and volume. */
    if (app->playback != NULL)
    {
        if (audio_ready) den_playback_bridge_service(app->playback);
        if (!app->light_off && !app->panel_asleep &&
            (app->ui_router.active == DEN_UI_SCREEN_ALBUMS ||
             app->ui_router.active == DEN_UI_SCREEN_ARTISTS ||
             app->ui_router.active == DEN_UI_SCREEN_PODCASTS ||
             app->ui_router.active == DEN_UI_SCREEN_AUDIOBOOKS) &&
            (app->playback->current_hash != app->last_drawn_track_hash ||
             app->ui_router.now_playing.playing != app->last_drawn_playing))
            app->draw_pending = 1u;
        /* The live clock: the bridge rewrites Now Playing's elapsed,
         * remaining and progress every pass, but nothing redrew for it.
         * Redraw when the visible second, progress byte, play state or
         * track changed since the last clean draw, on the two screens
         * that show them; elsewhere just resync the snapshot.
         *
         * Wave 4 splits that redraw in two. While the light is off the
         * one-second tick is suppressed completely — the snapshot stays
         * stale on purpose, redraw_needed_on_wake remembers the debt, and
         * the wake repaints once instead of waking the panel every second.
         * While lit in the FULL view, a clock-only change redraws just
         * the ~54-row transport band (draw_clock_only_count counts them);
         * anything else falls through to the full draw. */
        {
            uint32_t elapsed_s =
                den_playback_bridge_elapsed(app->playback) / 1000u;
            uint8_t changed =
                ((elapsed_s != app->last_drawn_elapsed_s)
                 || (app->ui_router.now_playing.progress_255
                     != app->last_drawn_progress_255)
                 || (app->ui_router.now_playing.playing
                     != app->last_drawn_playing)
                 || (app->playback->current_hash
                     != app->last_drawn_track_hash))
                    ? 1u
                    : 0u;

            if (changed != 0u)
            {
                if ((app->light_off != 0u) || (app->panel_asleep != 0u))
                {
                    app->redraw_needed_on_wake = 1u;
                }
                else if (app_np_clock_only_ok(app) != 0u)
                {
                    den_err clock_err = den_ui_now_playing_draw_clock(
                        &app->ui_frame, &app->ui_router.now_playing);

                    if (clock_err == DEN_OK)
                    {
                        app_snapshot_take(app);
                        app->ui_dirty = 1u;
                        app->pb_clock_dirty = 1u;
                        app->draw_clock_only_count++;
                        app->draw_pending =
                            (app->bringup.fb.flushing != 0u) ? 1u : 0u;
                    }
                    else
                    {
                        (void)app_draw_router(app);
                    }
                }
                else if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                    || (app->ui_router.active == DEN_UI_SCREEN_ROOT))
                {
                    (void)app_draw_router(app);
                }
                else
                {
                    app_snapshot_take(app);
                }
            }
        }
    }
    /* The three things a pass does outside the participants: the settings are
     * written when a press changed them, and the light and sleep timers are
     * serviced. Both read the router's own getters; neither keeps a second
     * copy of a setting (§3.1.2). */
    app_persist_settings(app);
    app_service_timers(app);
    return DEN_OK;
}

den_err den_app_show_screen(den_app *app, den_ui_screen screen)
{
    den_err err;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (app->booted == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (den_ui_router_safe_mode(&app->ui_router) != 0u)
    {
        (void)app_safe_mode_enforce(app);
        /* Root is accepted only as a request to reset the stack; the enforce
         * pass below turns it into the safe Album destination. */
        if ((screen != DEN_UI_SCREEN_ROOT)
            && (app_safe_mode_screen_allowed(screen) == 0u))
        {
            return DEN_ERR_STATE;
        }
    }
    err = den_ui_router_show(&app->ui_router, screen);
    if (err != DEN_OK)
    {
        return err;
    }
    if (app->ui_router.active != DEN_UI_SCREEN_ERROR)
    {
        (void)app_safe_mode_countdown_cancel(app);
    }
    (void)app_safe_mode_enforce(app);
    err = app_draw_router(app);
    if (err != DEN_OK)
    {
        return err;
    }
    app->ui_dirty = 1u;
    return DEN_OK;
}

void den_app_force_charging(den_app *app)
{
    if (app == NULL)
    {
        return;
    }
    app->battery_charging_auto = 1u;
    app->charging_dismissed = 0u;
    (void)den_app_show_screen(app, DEN_UI_SCREEN_CHARGING);
}

den_err den_app_set_prefs(den_app *app, struct den_prefs *prefs)
{
    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    app->prefs = prefs;

    if ((app->booted == 0u) || (prefs == NULL))
    {
        /* Before the boot the restore happens in app_enter_loop, where the
         * router is initialised; unbinding has nothing to apply. */
        return DEN_OK;
    }

    /* Binding still lets playback and failure records use the store, but Safe
     * Mode must not restore a new settings generation behind the limited UI. */
    if (den_ui_router_safe_mode(&app->ui_router) != 0u)
    {
        return DEN_OK;
    }

    /* Bound after the boot: restore now, and repaint. The whole set is restored
     * because the store may be a second handle after a cable released the drive,
     * and a setting changed on the other handle is still the live one. */
    app_load_settings(app);
    if (app_draw_router(app) == DEN_OK)
    {
        app->ui_dirty = 1u;
    }
    return DEN_OK;
}

den_err den_app_set_warm_boot(den_app *app, uint8_t warm)
{
    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    app->warm_boot = (warm != 0u) ? 1u : 0u;
    return DEN_OK;
}

den_err den_app_set_library(den_app *app, struct den_library_bridge *library)
{
    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    app->library = library;
    (void)den_app_update_about(app);
    return DEN_OK;
}

den_err den_app_set_playback(den_app *app, struct den_playback_bridge *playback)
{
    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    app->playback = playback;
    return DEN_OK;
}

void den_app_set_lcd_clock(den_app *app, den_app_lcd_clock_fn fn,
                           void *context)
{
    if (app == NULL)
    {
        return;
    }
    app->lcd_clock_fn = fn;
    app->lcd_clock_ctx = context;
}

/* --- the power governor (Wave 4) -------------------------------------------
 *
 * Pure policy, exported for main.c and for the host suite: the same answers
 * in both places, from the same numbers. No clock is read here — now_ms and
 * last_disk_ms are the caller's — and no register is touched.
 */

/* BOOST whenever the machine has real work at full speed: a USB session, a
 * burst or refill the bridge says needs it, an awake disk under an open
 * library (ATA PIO wants HCLK at its full 108 MHz), or an actively lit
 * screen (drawing, flushing, or a half-second from the last touch, inside
 * §6.7's 33 ms feel). CRUISE only in the pocket case: light off, no USB, no
 * boost owed, and the disk already asleep while playback runs from the
 * RAM ring. Everything else — lit idle — is NORMAL. */
uint8_t den_app_desired_cpu_perf(const den_app *app, uint8_t usb_active,
                                 uint8_t disk_sleeping, uint8_t needs_boost,
                                 den_time_t now_us)
{
    uint8_t disk_open;

    if (app == NULL)
    {
        return (uint8_t)DEN_BOARD_PERF_NORMAL;
    }
    if ((usb_active != 0u) || (needs_boost != 0u))
    {
        return (uint8_t)DEN_BOARD_PERF_BOOST;
    }
    disk_open =
        ((app->library != NULL) && (app->library->open != 0u)) ? 1u : 0u;
    if ((disk_sleeping == 0u) && (disk_open != 0u))
    {
        return (uint8_t)DEN_BOARD_PERF_BOOST;
    }
    if ((app->light_off == 0u)
        && ((app->bringup.fb.flushing != 0u) || (app->ui_dirty != 0u)
            || (app->draw_pending != 0u)
            || ((uint32_t)(now_us - app->last_input_us)
                < 500u * APP_US_PER_MS)))
    {
        return (uint8_t)DEN_BOARD_PERF_BOOST;
    }
    if ((app->light_off != 0u) && (usb_active == 0u)
        && (needs_boost == 0u) && (disk_sleeping != 0u))
    {
        return (uint8_t)DEN_BOARD_PERF_CRUISE;
    }
    return (uint8_t)DEN_BOARD_PERF_NORMAL;
}

/* The WFI budget for the next loop pass. Zero — no sleep — during USB negotiation or data,
 * disk IO is busy, or a frame is still being pushed. Lit idle gets 8 ms, so
 * a wheel turn or button still lands well inside the 33 ms pass budget.
 * Dark playback gets 45 ms: the 1 MiB PCM ring holds ~5.9 s and each
 * 4,096-frame I2S half ~93 ms, so a 45 ms park cannot starve either. Dark
 * and paused reserves half the 100 ms wake budget for debounce and drawing. */
uint32_t den_app_desired_idle_us(const den_app *app, uint8_t usb_active,
                                 uint8_t busy_io)
{
    if (app == NULL)
    {
        return 0u;
    }
    if ((usb_active != 0u) || (busy_io != 0u)
        || (app->bringup.fb.flushing != 0u) || (app->ui_dirty != 0u))
    {
        return 0u;
    }
    if ((app->light_off == 0u) && (app->draw_pending != 0u))
        return 0u;
    /* Stay responsive across detent boundaries. A finger resting partway
     * through a detent should not keep the CPU polling at full speed. */
    if ((app->input.wheel.raw != app->input.wheel.stable)
        || ((app->hold_active == 0u) && (app->input.wheel.phase_valid != 0u)
            && (den_time_since(app->input.wheel.phase_since) < 32000u)))
        return DEN_APP_INPUT_SLICE_US;
    if (app->light_off == 0u)
    {
        return 8000u;
    }
    if ((app->playback != NULL)
        && (den_playback_bridge_is_playing(app->playback) != 0u))
    {
        return 45000u;
    }
    return 50000u;
}

/* The disk-sleep moment. While playing, the burst's end is the moment when
 * the ring can run alone: dark, immediately once the bridge says the disk
 * may sleep; lit, after 2 s quiet so a tap that needs the disk does not pay
 * a spin-up. Paused or browsing, 4 s of disk quiet. Already asleep, closed,
 * or no app: never (again). */
uint8_t den_app_should_sleep_disk(const den_app *app, uint8_t disk_open,
                                  uint8_t disk_sleeping,
                                  uint8_t disk_can_sleep,
                                  uint32_t last_disk_ms, uint32_t now_ms)
{
    uint8_t playing;

    if ((app == NULL) || (disk_open == 0u) || (disk_sleeping != 0u))
    {
        return 0u;
    }
    playing =
        (app->playback != NULL)
            ? den_playback_bridge_is_playing(app->playback)
            : 0u;
    if (playing != 0u)
    {
        if (disk_can_sleep == 0u)
        {
            return 0u;
        }
        if (app->light_off != 0u)
        {
            return 1u;
        }
        return ((uint32_t)(now_ms - last_disk_ms) >= 2000u) ? 1u : 0u;
    }
    return ((uint32_t)(now_ms - last_disk_ms) >= 4000u) ? 1u : 0u;
}

/* --- the charging screen and the About row ------------------------------- */

/* Decimal, no divide helper: the divisor is the constant ten, which the pinned
 * compiler folds into a multiply (§1.2). `value` is bounded by the two callers
 * — a percentage below 101 and a track count below a uint32 — so ten digits hold
 * it. Returns 0 when the buffer cannot hold the number. */
static uint32_t app_decimal(char *out, uint32_t capacity, uint32_t value)
{
    char digits[10];
    uint32_t count = 0u;
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
    {
        return 0u;
    }
    do
    {
        digits[count] = (char)('0' + (char)(value % 10u));
        ++count;
        value /= 10u;
    } while ((value != 0u) && (count < (uint32_t)sizeof digits));

    for (i = 0u; i < count; ++i)
    {
        if (at + 1u >= capacity)
        {
            out[0] = '\0';
            return 0u;
        }
        out[at] = digits[count - 1u - i];
        ++at;
    }
    out[at] = '\0';
    return at;
}

/* 0..100 percent as the bar's 0..255: (percent * 653 + 128) >> 8 is 65535/256
 * scaled, and 100 maps to 255 exactly. No runtime divide. */
static uint8_t app_battery_level_255(uint8_t percent)
{
    uint32_t level = (((uint32_t)percent * 653u) + 128u) >> 8;

    if (level > 255u)
    {
        level = 255u;
    }
    return (uint8_t)level;
}

static void app_battery_percent_text(char *out, uint32_t capacity,
                                     uint8_t percent)
{
    uint32_t at = app_decimal(out, capacity, (uint32_t)percent);

    if ((at > 0u) && (at + 1u < capacity))
    {
        out[at] = '%';
        out[at + 1u] = '\0';
    }
}

/* Append `text`, reporting 0 on success or -1 when `text` would truncate
 * before its NUL byte so den_app_update_about refuses partial strings. */
static int app_append(char *out, uint32_t capacity, uint32_t *at,
                      const char *text)
{
    uint32_t i;

    for (i = 0u; text[i] != '\0'; ++i)
    {
        if ((*at + 1u) >= capacity)
        {
            return -1;
        }
        out[*at] = text[i];
        (*at)++;
    }
    return 0;
}

den_err den_app_update_about(den_app *app)
{
    char text[APP_ABOUT_BYTES];
    uint32_t at = 0u;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    if ((app_append(text, (uint32_t)sizeof text, &at, "DenPod ") != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, APP_VERSION_TEXT)
            != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, " ") != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, DEN_BUILD_HASH) != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, " GPL-2.0-or-later")
            != 0))
    {
        return DEN_ERR_STATE;
    }
    text[at] = '\0';
    return den_ui_router_set_about_value(&app->ui_router, text);
}

struct app_import_snapshot
{
    den_prefs_settings_bin bin;
    uint8_t volume_visible;
    uint8_t sleep_mode;
};

static void app_import_take_snapshot(den_app *app,
                                     struct app_import_snapshot *snapshot)
{
    den_prefs_settings_bin *old = &snapshot->bin;

    old->accent = (uint8_t)den_ui_router_accent(&app->ui_router);
    old->backlight_index = den_ui_router_backlight_index(&app->ui_router);
    old->shuffle = den_ui_router_shuffle(&app->ui_router);
    old->repeat = (uint8_t)den_ui_router_repeat(&app->ui_router);
    old->volume_limit = den_ui_router_volume_limit(&app->ui_router);
    old->eq_preset = den_ui_router_eq_preset(&app->ui_router);
    old->volume_255 = app->ui_router.now_playing.volume_255;
    old->album_view_list = den_ui_router_album_view_list(&app->ui_router);
    old->player_layout = app->ui_router.now_playing.layout;
    old->progress_style = app->ui_router.now_playing.progress_style;
    old->show_format = den_ui_router_show_format(&app->ui_router);
    old->replaygain_mode = (uint8_t)den_ui_router_replaygain(&app->ui_router);
    old->eq_custom_active = den_ui_router_is_eq_custom(&app->ui_router);
    (void)den_ui_router_eq_bands(&app->ui_router, old->eq_custom_db);
    old->brightness_index = den_ui_router_brightness_index(&app->ui_router);
    old->updated_unix_s = 0u;
    old->sleep_timer_minutes =
        (uint8_t)den_ui_router_sleep_minutes(&app->ui_router);
    old->battery_always_visible =
        den_ui_router_battery_always_visible(&app->ui_router);
    snapshot->volume_visible = app->ui_router.now_playing.volume_visible;
    snapshot->sleep_mode = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
}

static void app_import_restore_router(den_app *app,
                                      const struct app_import_snapshot *snapshot)
{
    const den_prefs_settings_bin *old = &snapshot->bin;
    uint32_t i;

    (void)den_ui_router_set_accent(&app->ui_router, (den_ui_accent)old->accent);
    (void)den_ui_router_set_backlight_index(&app->ui_router,
                                            old->backlight_index);
    (void)den_ui_router_set_brightness_index(&app->ui_router,
                                             old->brightness_index);
    app_apply_brightness(app);
    (void)den_ui_router_set_shuffle(&app->ui_router, old->shuffle);
    (void)den_ui_router_set_repeat(&app->ui_router,
                                   (den_ui_np_repeat)old->repeat);
    (void)den_ui_router_set_volume_limit(&app->ui_router, old->volume_limit);
    den_ui_router_set_volume(&app->ui_router, old->volume_255,
                             snapshot->volume_visible);
    (void)den_ui_router_set_album_view_list(&app->ui_router,
                                            old->album_view_list);
    (void)den_ui_router_set_show_format(&app->ui_router, old->show_format);
    (void)den_ui_router_set_player(&app->ui_router, old->player_layout,
                                   old->progress_style);
    (void)den_ui_router_set_replaygain(&app->ui_router,
                                       (den_ui_rg_mode)old->replaygain_mode);
    (void)den_ui_router_set_battery_always_visible(
        &app->ui_router, old->battery_always_visible);

    /* Restore the bands as well as the preset/custom word. In particular, a
     * nonzero preset does not itself rewrite the router's mirrored bands. */
    (void)den_ui_router_set_eq_custom(&app->ui_router, old->eq_custom_db);
    if (old->eq_custom_active == 0u)
    {
        (void)den_ui_router_set_eq_preset(&app->ui_router, old->eq_preset);
    }
    for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
    {
        app->ui_router.equalizer.levels_db[i] = old->eq_custom_db[i];
    }
    (void)den_ui_router_set_sleep_mode(&app->ui_router,
                                       (den_ui_root_sleep)snapshot->sleep_mode);
}

/* Apply the already validated image as one live-router transaction. No store
 * write has happened yet, so an unexpected setter refusal can restore the old
 * router without leaving a partially imported generation behind. */
static den_err app_import_apply_router(den_app *app,
                                       const den_prefs_settings_bin *bin)
{
    struct app_import_snapshot snapshot;
    den_err err;

    app_import_take_snapshot(app, &snapshot);
    err = den_ui_router_set_accent(&app->ui_router, (den_ui_accent)bin->accent);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_backlight_index(&app->ui_router,
                                            bin->backlight_index);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_brightness_index(&app->ui_router,
                                             bin->brightness_index);
    if (err != DEN_OK) goto fail;
    app_apply_brightness(app);
    err = den_ui_router_set_shuffle(&app->ui_router, bin->shuffle);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_repeat(&app->ui_router,
                                   (den_ui_np_repeat)bin->repeat);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_volume_limit(&app->ui_router, bin->volume_limit);
    if (err != DEN_OK) goto fail;
    den_ui_router_set_volume(&app->ui_router, bin->volume_255, 0u);
    err = den_ui_router_set_album_view_list(&app->ui_router,
                                            bin->album_view_list);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_show_format(&app->ui_router, bin->show_format);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_player(&app->ui_router, bin->player_layout,
                                   bin->progress_style);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_replaygain(&app->ui_router,
                                       (den_ui_rg_mode)bin->replaygain_mode);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_battery_always_visible(
        &app->ui_router, bin->battery_always_visible);
    if (err != DEN_OK) goto fail;
    if (bin->eq_custom_active != 0u)
    {
        err = den_ui_router_set_eq_custom(&app->ui_router, bin->eq_custom_db);
    }
    else
    {
        err = den_ui_router_set_eq_preset(&app->ui_router, bin->eq_preset);
    }
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_sleep_minutes(&app->ui_router,
                                          bin->sleep_timer_minutes);
    if (err != DEN_OK) goto fail;
    return DEN_OK;

fail:
    app_import_restore_router(app, &snapshot);
    return err;
}

typedef den_err (*app_import_save_byte_fn)(den_prefs *prefs, uint8_t value);

static den_err app_import_save_byte(den_app *app,
                                    app_import_save_byte_fn save,
                                    uint8_t value, uint8_t *saved)
{
    den_err err;

    if (value == *saved)
    {
        return DEN_OK;
    }
    if (app->prefs == NULL)
    {
        *saved = value;
        return DEN_OK;
    }
    err = save(app->prefs, value);
    if (err != DEN_OK)
    {
        app->prefs_faults++;
        return err;
    }
    *saved = value;
    return DEN_OK;
}

static void app_import_first_error(den_err err, den_err *first)
{
    if ((*first == DEN_OK) && (err != DEN_OK))
    {
        *first = err;
    }
}

static den_err app_import_save_sleep(den_app *app,
                                     const den_prefs_settings_bin *bin)
{
    uint8_t mode = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
    den_err album_err;
    den_err timer_err;

    if (mode == app->sleep_mode_saved)
    {
        return DEN_OK;
    }
    if (app->prefs == NULL)
    {
        app->sleep_mode_saved = mode;
        return DEN_OK;
    }

    /* Companion import always selects minutes, never End of album. Preserve
     * the raw byte (including legacy 45) while the router exposes its mapped
     * 40-minute choice. Both records are attempted; the marker waits for both. */
    album_err = den_prefs_save_sleep_album(app->prefs, 0u);
    timer_err = den_prefs_save_sleep_timer(app->prefs, bin->sleep_timer_minutes);
    if (album_err != DEN_OK)
    {
        app->prefs_faults++;
    }
    if (timer_err != DEN_OK)
    {
        app->prefs_faults++;
    }
    if ((album_err == DEN_OK) && (timer_err == DEN_OK))
    {
        app->sleep_mode_saved = mode;
        return DEN_OK;
    }
    return (album_err != DEN_OK) ? album_err : timer_err;
}

static den_err app_import_save_eq_custom(den_app *app)
{
    uint8_t active = den_ui_router_is_eq_custom(&app->ui_router);
    int8_t bands[DEN_UI_EQ_BANDS];
    den_prefs_eq_custom eqc;
    uint8_t different = (uint8_t)(active != app->eq_custom_active_saved);
    uint32_t i;
    den_err err;

    (void)den_ui_router_eq_bands(&app->ui_router, bands);
    if ((different == 0u) && (active != 0u))
    {
        for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
        {
            if (bands[i] != app->eq_custom_saved[i])
            {
                different = 1u;
                break;
            }
        }
    }
    if (different == 0u)
    {
        return DEN_OK;
    }

    eqc.active = active;
    for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
    {
        eqc.bands[i] = bands[i];
    }
    if (app->prefs == NULL)
    {
        err = DEN_OK;
    }
    else
    {
        err = den_prefs_save_eq_custom(app->prefs, &eqc);
        if (err != DEN_OK)
        {
            app->prefs_faults++;
            return err;
        }
    }
    app->eq_custom_active_saved = active;
    for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
    {
        app->eq_custom_saved[i] = bands[i];
    }
    return DEN_OK;
}

static den_err app_import_persist_router(den_app *app,
                                         const den_prefs_settings_bin *bin)
{
    den_err status = DEN_OK;
    den_err err;

    /* This is deliberately not app_persist_settings: an import must not flush
     * unrelated game state, and its volume write supersedes any older wheel
     * debounce. Each successful marker still lets the next ordinary poll avoid
     * a duplicate append; a failed marker remains dirty for retry. */
    err = app_import_save_byte(app, den_prefs_save_accent, bin->accent,
                               &app->accent_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_backlight,
                               bin->backlight_index, &app->backlight_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_brightness,
                               bin->brightness_index, &app->brightness_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_shuffle, bin->shuffle,
                               &app->shuffle_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_repeat, bin->repeat,
                               &app->repeat_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_volume_limit,
                               bin->volume_limit, &app->volume_limit_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_eq_preset,
                               den_ui_router_eq_preset(&app->ui_router),
                               &app->eq_preset_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_volume, bin->volume_255,
                               &app->volume_saved);
    app_import_first_error(err, &status);
    if ((err == DEN_OK) && (app->playback != NULL))
    {
        app->playback->volume_dirty = 0u;
    }
    err = app_import_save_byte(app, den_prefs_save_battery_icon,
                               bin->battery_always_visible,
                               &app->battery_always_visible_saved);
    app_import_first_error(err, &status);
    err = app_import_save_sleep(app, bin);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_player,
                               app_player_style(&app->ui_router.now_playing),
                               &app->player_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_album_view,
                               bin->album_view_list, &app->album_view_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_show_format, bin->show_format,
                               &app->show_format_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_replaygain,
                               bin->replaygain_mode, &app->replaygain_saved);
    app_import_first_error(err, &status);
    err = app_import_save_eq_custom(app);
    app_import_first_error(err, &status);

    /* The timestamp is the import's commit marker for dedupe and retry. It is
     * written last and remembered only after that append succeeds. */
    if (status == DEN_OK)
    {
        if (app->prefs == NULL)
        {
            app->settings_ts_saved = bin->updated_unix_s;
        }
        else
        {
            err = den_prefs_save_settings_ts(app->prefs, bin->updated_unix_s);
            if (err != DEN_OK)
            {
                app->prefs_faults++;
                status = err;
            }
            else
            {
                app->settings_ts_saved = bin->updated_unix_s;
            }
        }
    }
    return status;
}

den_err den_app_import_settings_bin(den_app *app, const uint8_t *bytes,
                                    size_t length)
{
    den_prefs_settings_bin bin;
    den_err err;

    if ((app == NULL) || (bytes == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (den_ui_router_safe_mode(&app->ui_router) != 0u)
    {
        return DEN_ERR_STATE;
    }

    err = den_prefs_decode_settings_bin(bytes, length, &bin);
    if (err != DEN_OK)
    {
        return err;
    }
    if ((bin.updated_unix_s == 0u)
        || (bin.updated_unix_s <= app->settings_ts_saved))
    {
        return DEN_OK;
    }

    err = app_import_apply_router(app, &bin);
    if (err != DEN_OK)
    {
        return err;
    }
    err = app_import_persist_router(app, &bin);

    /* A store refusal is returned to the caller, but the validated live choice
     * still needs to be drawn; its unsaved markers retry on the next pass. */
    if ((app->booted != 0u) && (app->ui_frame.fb != NULL))
    {
        if (app_draw_router(app) == DEN_OK)
        {
            app->ui_dirty = 1u;
        }
    }
    return err;
}

static uint8_t app_str_eq(const char *a, const char *b)
{
    uint32_t i = 0u;

    if (a == NULL)
        a = "";
    if (b == NULL)
        b = "";
    while ((a[i] != '\0') && (b[i] != '\0'))
    {
        if (a[i] != b[i])
            return 0u;
        ++i;
    }
    return (a[i] == b[i]) ? 1u : 0u;
}

static void app_copy_str(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u;

    if ((dst == NULL) || (cap == 0u))
        return;
    if (src != NULL)
    {
        while ((src[i] != '\0') && (i + 1u < cap))
        {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

den_err den_app_update_battery(den_app *app, const den_battery_status *batt,
                               uint8_t usb_data_active)
{
    den_ui_charging *charging;
    const char *status;
    const char *title;
    const char *artist;
    uint8_t level;
    uint8_t changed = 0u;

    if ((app == NULL) || (batt == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (app->booted == 0u)
    {
        return DEN_ERR_STATE; /* no router yet: nothing to show a screen on */
    }

    level = app_battery_level_255(batt->percent);
    {
        uint8_t plugged =
            (uint8_t)(((batt->usb_present != 0u) || (batt->full != 0u))
                          ? 1u
                          : 0u);

        (void)den_ui_router_set_battery(&app->ui_router, level,
                                        batt->charging, plugged);
    }
    app_battery_percent_text(app->battery_percent_text,
                             (uint32_t)sizeof app->battery_percent_text,
                             batt->percent);

    status = (batt->full != 0u)
                 ? "Fully charged"
                 : ((batt->charging != 0u) ? "Charging" : "On battery");

    charging = &app->ui_router.charging;
    title = app->ui_router.now_playing.title;
    artist = app->ui_router.now_playing.artist;
    {
        const char *pb_state =
            (app->ui_router.now_playing.playing != 0u) ? "Playing" : "Paused";

        if ((app->battery_seen == 0u) || (level != app->battery_percent_255)
            || (batt->charging != app->battery_charging)
            || (batt->full != app->battery_full)
            || (((batt->usb_present != 0u) || (batt->full != 0u))
                != (app->battery_usb_present != 0u))
            || (usb_data_active != app->battery_usb_data_active)
            || (den_ui_router_battery_always_visible(&app->ui_router)
                != app->battery_always_visible_saved)
            || (app_str_eq(app->battery_track_title, title) == 0u)
            || (app_str_eq(app->battery_track_artist, artist) == 0u)
            || (charging->playback_state != pb_state))
        {
            changed = 1u;
        }

        app_copy_str(app->battery_track_title,
                     (uint32_t)sizeof app->battery_track_title, title);
        app_copy_str(app->battery_track_artist,
                     (uint32_t)sizeof app->battery_track_artist, artist);
        charging->percent_255 = level;
        charging->percent_text = app->battery_percent_text;
        charging->status_text = status;
        charging->track_title = title;
        charging->track_artist = artist;
        charging->playback_state = pb_state;
    }

    /* The cable owns the screen exactly while it is charging the cell, or
     * a full cell still sits on the adapter. Every other reading — cable
     * gone, or present but neither charging nor full — is the exit. */
    {
        uint8_t cable_charging =
            (uint8_t)(((batt->charging != 0u)
                       || ((batt->usb_present != 0u) && (batt->full != 0u)))
                          ? 1u
                          : 0u);

        /* Screen policy only: main.c owns the standby interlock after its
         * USB and battery polls, so this battery answer cannot overwrite a
         * newer VBUS sample. */
        if ((usb_data_active == 0u) && (cable_charging != 0u))
        {
            if ((app->ui_router.active == DEN_UI_SCREEN_ROOT)
                && (app->ui_router.root.update_notice == NULL)
                && ((app->charging_dismissed == 0u)
                    || (den_time_since(app->last_activity_us)
                        >= APP_CHARGING_IDLE_US)))
            {
                if (den_ui_router_show(&app->ui_router,
                                       DEN_UI_SCREEN_CHARGING)
                    == DEN_OK)
                {
                    app->battery_charging_auto = 1u;
                    app->charging_dismissed = 0u;
                    changed = 1u;
                }
            }
            else if (app->ui_router.active == DEN_UI_SCREEN_CHARGING)
            {
                /* Already showing the cable's state: it stays the program's
                 * to leave, even if the person turned the wheel on it. */
                app->battery_charging_auto = 1u;
            }
        }
        else if (cable_charging == 0u)
        {
            app->charging_dismissed = 0u;
            if (app->battery_charging_auto != 0u)
            {
                /* The cable's claim is over. If the screen is still in
                 * front, it leaves; if a Sync or a person's screen took it
                 * while the cable was in, only the flag is cleared. */
                if (app->ui_router.active == DEN_UI_SCREEN_CHARGING)
                {
                    (void)den_ui_router_show(&app->ui_router,
                                             DEN_UI_SCREEN_ROOT);
                    changed = 1u;
                }
                app->battery_charging_auto = 0u;
            }
        }
    }

    app->battery_seen = 1u;
    app->battery_percent_255 = level;
    app->battery_charging = batt->charging;
    app->battery_full = batt->full;
    app->battery_usb_present =
        (uint8_t)(((batt->usb_present != 0u) || (batt->full != 0u)) ? 1u : 0u);
    app->battery_usb_data_active = usb_data_active;
    if ((app->ui_router.active != DEN_UI_SCREEN_ERROR)
        && (app_safe_mode_countdown_cancel(app) != 0u))
    {
        changed = 1u;
    }
    if (app_safe_mode_enforce(app) != 0u)
    {
        changed = 1u;
    }

    if ((changed != 0u) && (app->ui_frame.fb != NULL))
    {
        /* The active screen, whichever it is: entering and leaving Charging is
         * a picture change, and a reading that moved a number is one too.
         * While dark the change is owed to the wake repaint, not drawn. */
        if ((app->light_off != 0u) || (app->panel_asleep != 0u))
        {
            app->redraw_needed_on_wake = 1u;
        }
        else if (app_draw_router(app) == DEN_OK)
        {
            app->ui_dirty = 1u;
        }
    }
    return DEN_OK;
}
