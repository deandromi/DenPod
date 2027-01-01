/* den_app.c — the core of the den_app module family: §10.8's order, once,
 * and §12.11's loop afterwards.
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
 *
 * This file is the core of a module family, split so no file grows past a
 * thousand lines (§1.4's cousin rule for source): den_app_input.c owns the
 * wheel and button dispatch, den_app_power.c the light, standby, safe-mode and
 * battery policy, den_app_settings.c the setting restore/persist pairs,
 * den_app_games_state.c the game snapshots and den_app_import.c the companion
 * settings.bin transaction. The seams between them are declared in den_app.h's
 * internal section and in each module's own header; everything here that
 * another module calls carries a den_app_ name and is declared there.
 */
#include "den_app.h"

#include <stddef.h>

#include "den_library_bridge.h"
#include "den_playback_bridge.h"
#include "den_prefs.h"

#include "den_app_input.h"
#include "den_app_memory_deck.h"
#include "den_app_power.h"
#include "den_app_settings.h"

/* How long the Quick Play-Hold memory-pin status stays on screen (§4.4's pin
 * feedback): chosen and labelled, like the hold times in den_app.h. */
#define APP_PIN_STATUS_US 1500000u

/* The wheel a build with no board reader gets. §12.3 forbids an address in this
 * file, so the raw word arrives through den_wheel_read_fn; a build whose board
 * has no wheel reader yet answers "nothing closed, nothing turning" rather than
 * leaving den_input with no reader at all (den_input_init refuses a NULL). */
static uint32_t app_wheel_idle(void)
{
    return 0u;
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
    den_ui_now_playing *np = &app->ui_router.now_playing;
    if (app->snap_valid != 0u)
        den_ui_now_playing_sync_revision(np, &app->snap_now_playing);
    app->snap_now_playing = *np;
    app->snap_valid = 1u;
}

uint8_t den_app_display_visible(const den_app *app)
{
    const den_lcd *lcd = &app->bringup.lcd;

    return (uint8_t)(app->light_off == 0u && app->panel_asleep == 0u
        && (lcd->initialised == 0u || lcd->display_on != 0u)
        && (app->light == NULL || (app->light->on != 0u && app->light->level != 0u)));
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
        || (den_app_display_visible(app) == 0u)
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
    return np->revision == app->snap_now_playing.revision;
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

/* Keep queue carry confined to its view, and display the existing blind
 * player when a new track starts while an identifying pane is selected. */
void den_app_reconcile_player_view(den_app *app)
{
    den_ui_router *router = &app->ui_router;
    den_ui_now_playing *np = &router->now_playing;

    if (router->active == DEN_UI_SCREEN_NOW_PLAYING && np->blind_mode &&
        !np->blind_revealed && np->view != DEN_UI_NP_VIEW_FULL &&
        np->view != DEN_UI_NP_VIEW_MINIMAL)
    {
        np->view = DEN_UI_NP_VIEW_FULL;
        np->lyric_browsing = 0u;
        ++np->revision;
        app->draw_pending = 1u;
    }
    if (app->playback != NULL &&
        (router->active != DEN_UI_SCREEN_NOW_PLAYING ||
         np->view != DEN_UI_NP_VIEW_QUEUE) &&
        den_model_queue_carrying(&app->playback->queue))
        (void)den_playback_bridge_queue_cancel(app->playback);
}

den_err den_app_paint_router(den_app *app)
{
    den_err err;
    den_ui_now_playing *np = &app->ui_router.now_playing;
    const char *title = np->title;

    den_app_reconcile_player_view(app);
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
    if (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING &&
        app->pin_status != NULL &&
        (np->view == DEN_UI_NP_VIEW_FULL || np->view == DEN_UI_NP_VIEW_MINIMAL))
        np->title = app->pin_status;
    err = den_ui_router_draw(&app->ui_frame, &app->ui_router);
    np->title = title;

    if (err == DEN_OK)
    {
        app_snapshot_take(app);
        app->pb_clock_dirty = 0u;
        app->ui_dirty = 1u;
        app->draw_pending = 0u;
    }
    else
    {
        app->draw_pending = 1u;
    }
    return err;
}

den_err den_app_draw_router(den_app *app)
{
    if (den_app_display_visible(app) == 0u)
    {
        app->redraw_needed_on_wake = 1u;
        return DEN_OK;
    }
    if (app->bringup.fb.flushing != 0u)
    {
        app->draw_pending = 1u;
        return DEN_OK;
    }
    return den_app_paint_router(app);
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
    app->game_tick_at = den_time_now();
    app->memory_deck_bound = 0u;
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
    den_app_settings_load(app);
    /* Keep the lit splash at the inherited level until preferences arrive.
     * A provisional default between two real levels is a visible flash. */
    if (app->warm_boot == 0u)
        den_app_power_apply_brightness(app);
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

    (void)den_app_draw_router(app);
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

    den_app_power_service_backlight(app);

    /* A sleeping panel is never flushed to: background churn while dark
     * keeps ui_dirty clean, and the wake path repaints and flushes whole
     * before the light returns (den_app_power_note_activity). */
    if (den_app_display_visible(app) == 0u)
    {
        app->ui_dirty = 0u;
        return;
    }

    if (fb->flushing == 0u)
    {
        /* A draw that refused, or landed while the LCD was flushing, is
         * retried here — before the next flush_begin, on an idle panel —
         * and the retry clears the flag only when it draws cleanly. */
        if (app->draw_pending != 0u || app->redraw_needed_on_wake != 0u)
        {
            if (den_app_paint_router(app) != DEN_OK)
                return;
            app->redraw_needed_on_wake = 0u;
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
    app->input_step.part.step = den_app_input_step;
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

/* Charging alone does not buy an animation frame. Keep the router's
 * input-driven transitions and playback motion, with the live charging
 * flag restored before rendering the battery indicator. */
static void app_schedule_motion(den_app *app)
{
    den_ui_router *router = &app->ui_router;
    uint32_t limit = den_app_power_backlight_timeout_ms(app);
    uint8_t charging = router->battery_charging;

    if (den_app_display_visible(app) == 0u
        || (limit != 0u && den_time_since(app->last_activity_us) >= limit * APP_US_PER_MS))
        return;

    router->battery_charging = 0u;
    if (den_ui_motion_due(&app->ui_frame.motion, router, den_time_now()))
        app->draw_pending = 1u;
    router->battery_charging = charging;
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

    if (app->charge_hold != 0u)
    {
        den_sched_pass(&app->sched);
        return DEN_OK;
    }
    den_app_reconcile_player_view(app);
    app_schedule_motion(app);
    if (app->pin_status != NULL && den_time_since(app->pin_status_at) >= APP_PIN_STATUS_US)
    {
        app->pin_status = NULL;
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
    if (app->ui_router.active == DEN_UI_SCREEN_ALBUMS && den_app_display_visible(app) != 0u)
    {
        if (den_ui_albums_tick(&app->albums,den_time_since(app->album_tick_at)))
            app->draw_pending = 1u;
    }
    else
        app->albums.hover_us = app->albums.title_step = app->albums.title_wait_us = 0u;
    app->album_tick_at = den_time_now();

    /* Cover Memory's deck: bind the library's album covers on entry, and
     * release the binding when the screen is left so a later entry rebinds
     * against a possibly changed library window. */
    if (app->ui_router.active == DEN_UI_SCREEN_MEMORY)
    {
        if (app->memory_deck_bound == 0u)
        {
            den_app_memory_deck_bind(app);
            app->draw_pending = 1u;
        }
    }
    else if (app->memory_deck_bound != 0u)
    {
        app->memory_deck_bound = 0u;
    }

    /* Real-time game ticks: Snake's movement accumulator, Tetris's gravity
     * and Cover Memory's mismatch auto-flip. The elapsed microseconds become
     * milliseconds by a shift (>> 10 approximates / 1000; the 2.4% error is
     * far below one tick interval), so no divide helper appears (§1.2). */
    if (app->ui_router.game_options == 0u
        && den_app_display_visible(app) != 0u)
    {
        uint32_t dt_ms = (uint32_t)(den_time_since(app->game_tick_at) >> 10);
        uint8_t ticked = 0u;
        uint8_t realtime = 0u;

        switch (app->ui_router.active)
        {
        case DEN_UI_SCREEN_SNAKE:
            if (app->ui_router.snake.paused == 0u
                && app->ui_router.snake.over == 0u)
            {
                realtime = 1u;
                ticked = den_ui_snake_tick(&app->ui_router.snake, dt_ms);
            }
            break;
        case DEN_UI_SCREEN_TETRIS:
            if (app->ui_router.tetris.over == 0u)
            {
                realtime = 1u;
                ticked = den_ui_tetris_tick(&app->ui_router.tetris, dt_ms);
            }
            break;
        case DEN_UI_SCREEN_MEMORY:
            ticked = den_ui_memory_tick(&app->ui_router.memory, dt_ms);
            break;
        default:
            break;
        }
        if (realtime != 0u)
        {
            /* An active, unpaused real-time game is engagement, not idle:
             * refresh the activity stamp on its ticks so the backlight
             * timeout cannot turn the screen off mid-game. */
            app->last_activity_us = den_time_now();
        }
        if (ticked != 0u)
        {
            app->draw_pending = 1u;
        }
        app->game_tick_at = den_time_now();
    }
    else
    {
        app->game_tick_at = den_time_now();
    }

    if (app->ui_router.active == DEN_UI_SCREEN_ROOT && den_app_display_visible(app) != 0u && !app->ui_router.root.update_notice &&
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
    app->library_serviced = 0u;
    den_sched_pass(&app->sched);
    if (app->library != NULL && !app->library_serviced)
    {
        den_app_input_service_library(app);
        if (app->library_changed)
            (void)den_app_draw_router(app);
    }
    /* The audio path: UI play/pause mirrored into the model, one bounded decode
     * step or I2S transfer, and Now Playing's live metadata and volume. */
    if (app->playback != NULL)
    {
        if (audio_ready) den_playback_bridge_service(app->playback);
        if (den_app_display_visible(app) != 0u &&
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
            den_ui_now_playing *np = &app->ui_router.now_playing;
            if (app->snap_valid != 0u)
                den_ui_now_playing_sync_revision(np, &app->snap_now_playing);
            uint8_t changed =
                ((elapsed_s != app->last_drawn_elapsed_s)
                 || (app->ui_router.now_playing.progress_255
                     != app->last_drawn_progress_255)
                 || (app->ui_router.now_playing.playing
                     != app->last_drawn_playing)
                 || (app->playback->current_hash
                     != app->last_drawn_track_hash)
                 || (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING &&
                     np->revision != app->snap_now_playing.revision))
                    ? 1u
                    : 0u;

            if (changed != 0u)
            {
                if (den_app_display_visible(app) == 0u)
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
                        (void)den_app_draw_router(app);
                    }
                }
                else if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                    || (app->ui_router.active == DEN_UI_SCREEN_ROOT))
                {
                    (void)den_app_draw_router(app);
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
    den_app_settings_persist(app);
    den_app_power_service_timers(app);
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
        (void)den_app_power_safe_mode_enforce(app);
        /* Root is accepted only as a request to reset the stack; the enforce
         * pass below turns it into the safe Album destination. */
        if ((screen != DEN_UI_SCREEN_ROOT)
            && (den_app_power_safe_mode_screen_allowed(screen) == 0u))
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
        (void)den_app_power_safe_mode_countdown_cancel(app);
    }
    (void)den_app_power_safe_mode_enforce(app);
    den_app_reconcile_player_view(app);
    err = den_app_draw_router(app);
    if (err != DEN_OK)
    {
        return err;
    }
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
    den_app_settings_load(app);
    (void)den_app_draw_router(app);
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

/* Decimal, no divide helper: the divisor is the constant ten, which the pinned
 * compiler folds into a multiply (§1.2). `value` is bounded by the two callers
 * — a percentage below 101 and a track count below a uint32 — so ten digits hold
 * it. Returns 0 when the buffer cannot hold the number. */
uint32_t den_app_decimal(char *out, uint32_t capacity, uint32_t value)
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
