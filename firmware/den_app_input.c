/* den_app_input.c — the wheel and the five buttons, as the den_app family's
 * input module.
 *
 * §6.2's rows and §6.4's edges arrive from den_input's one poll (§1.2) and are
 * dispatched into §4.6's mapping here: the wheel turns clockwise into DOWN
 * because a clockwise turn moves a list's selection downward, and §6.2's
 * positive rows are "later in the list" — the same sense, said once.
 *
 * The pass is decomposed per control — handle_centre, handle_play,
 * handle_scrub (Prev and Next are one mechanism with a direction), handle_menu
 * and handle_games_input — so each button's press/hold/release contract is
 * read in one place instead of inside one long step. The holds are timed here
 * rather than in the service because "held" is a screen's meaning (den_input.h
 * says so): the service reports `down`, the consumer decides how long is long.
 *
 * The seams this module calls into the rest of the family — the draw door,
 * the player-view reconcile, the wake and the safe-mode policy — are declared
 * in den_app.h's internal section and in den_app_power.h.
 */
#include "den_app_input.h"

#include "den_library_bridge.h"
#include "den_playback_bridge.h"
#include "den_playback_queue.h"

#include "den_app_power.h"

/* Hand one event to the router and remember that a screen changed. Every
 * dispatch goes through here so "did anything move" has one answer, and the
 * redraw below is once per pass rather than once per event. */
static void app_dispatch(den_app *app, den_ui_input_event event, uint8_t *handled)
{
    if (den_ui_router_safe_mode(&app->ui_router) != 0u)
    {
        if (den_app_power_safe_mode_enforce(app) != 0u)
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
    if (den_ui_router_input(&app->ui_router, event) != 0)
    {
        *handled = 1u;
    }
    if ((den_ui_router_safe_mode(&app->ui_router) != 0u)
        && (den_app_power_safe_mode_enforce(app) != 0u))
    {
        *handled = 1u;
    }
    den_app_reconcile_player_view(app);
}

static const char *app_pin_current(den_app *app)
{
    if (app->playback == NULL || app->playback->current_hash == 0u)
        return "Play a track to pin it";
    return den_playback_bridge_pin_current(app->playback) == DEN_OK
        ? "Memory pin saved" : "Could not save memory pin";
}

static void app_otg_notice(den_app *app, const char *notice)
{
    app->ui_router.listening.status = notice;
    app->otg_notice_until = den_time_add_us(den_time_now(), 1500000u);
}

static void app_listening_action(den_app *app)
{
    den_ui_router *router = &app->ui_router;
    uint8_t argument;
    uint32_t total_ms;
    uint32_t count;
    den_err err;
    den_ui_listening_action action = den_ui_listening_take(&router->listening,
                                                            &argument);

    if (action == DEN_UI_LISTENING_NONE)
        return;
    if (app->playback == NULL)
    {
        router->listening.status = "Playback unavailable";
        return;
    }

    switch (action)
    {
    case DEN_UI_LISTENING_PREMIERE:
        err = den_playback_bridge_start_premiere(app->playback);
        if (err != DEN_OK)
            router->listening.status = "Open a playable album first";
        break;
    case DEN_UI_LISTENING_DURATION:
        err = den_playback_bridge_play_perfect_duration(app->playback,
            argument, &total_ms, &count);
        if (err != DEN_OK)
            router->listening.status = "No playable music found";
        break;
    case DEN_UI_LISTENING_MOOD:
    {
        const den_ui_listening_mood *mood = den_ui_listening_mood_at(argument);
        if (mood == NULL)
            return;
        err = den_playback_bridge_play_mood(app->playback, mood->valence, mood->energy);
        if (err != DEN_OK)
            router->listening.status = "Sync Mood Compass from DenPod Companion";
        break;
    }
    case DEN_UI_LISTENING_PIN:
        router->listening.status = app_pin_current(app);
        return;
    case DEN_UI_LISTENING_ROOM:
        err = den_playback_bridge_switch_room(app->playback, argument);
        router->listening.status = err == DEN_OK ? "Room ready" :
                                   "Could not switch rooms";
        return;
    case DEN_UI_LISTENING_OTG_ADD:
        if (app->playback->current_hash == 0u || app->playback->preview)
        {
            app_otg_notice(app, "Play a track to add it");
            return;
        }
        err = den_playback_bridge_otg_add(app->playback);
        app_otg_notice(app, err == DEN_OK ? "Saved to On-the-Go" :
            err == DEN_ERR_FULL ? "On-the-Go is full" : "Could not save On-the-Go");
        return;
    case DEN_UI_LISTENING_OTG_PLAY:
        err = den_playback_bridge_otg_play(app->playback);
        if (err != DEN_OK)
            app_otg_notice(app, err == DEN_ERR_UNSUPPORTED ?
                "No playable tracks in On-the-Go" : "Could not play On-the-Go");
        break;
    case DEN_UI_LISTENING_OTG_CLEAR:
        err = den_playback_bridge_otg_clear(app->playback);
        app_otg_notice(app, err == DEN_OK ? "On-the-Go cleared" : "Could not clear On-the-Go");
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

static int app_wheel(den_app *app, int32_t rows)
{
    den_ui_router *router = &app->ui_router;
    den_ui_now_playing *np = &router->now_playing;
    if (router->active == DEN_UI_SCREEN_NOW_PLAYING && app->playback != NULL)
    {
        if (np->view == DEN_UI_NP_VIEW_QUEUE && np->queue_carrying)
            return den_playback_bridge_queue_move_carry(app->playback, rows);
        if (np->view == DEN_UI_NP_VIEW_LYRICS)
            den_playback_bridge_note_lyric_scroll(app->playback);
    }

    den_ui_input_event event = rows > 0 ? DEN_UI_INPUT_WHEEL_CW : DEN_UI_INPUT_WHEEL_CCW;
    uint32_t left = rows > 0 ? (uint32_t)rows : 0u - (uint32_t)rows;
    uint8_t moved = 0u;
    while (left-- > 0u)
        app_dispatch(app, event, &moved);
    if (moved && (app->playback != NULL)
        && (router->active == DEN_UI_SCREEN_NOW_PLAYING)
        && (np->view == DEN_UI_NP_VIEW_QUEUE))
    {
        /* The router walks queue_selected/queue_first across the whole run,
         * past the materialised 32-row window: re-base the window around
         * the selection so the drawn rows never fall outside it. */
        den_playback_queue_sync_ui_if_scrolled(app->playback);
    }
    if (moved)
        den_ui_motion_turn(&app->ui_frame.motion, router, rows, den_time_now());
    return moved;
}

static int app_center(den_app *app)
{
    den_ui_router *router = &app->ui_router;
    den_ui_now_playing *np = &router->now_playing;
    den_ui_screen before = router->active;
    den_ui_screen saved_stack[DEN_UI_ROUTER_DEPTH];
    uint32_t depth = router->depth;
    den_ui_extras_page extras = router->extras_page;
    uint8_t similar_open = router->similar_open;
    uint8_t changed = 0u;
    uint32_t lyric;
    uint8_t similar;
    den_err err = DEN_OK;

    den_app_reconcile_player_view(app);
    (void)den_ui_now_playing_take_lyric_seek(np, NULL);
    (void)den_ui_router_take_similar_play(router, NULL);
    if (before == DEN_UI_SCREEN_NOW_PLAYING && np->view == DEN_UI_NP_VIEW_LYRICS &&
        np->lyric_browsing && np->lyric_count &&
        !den_ui_router_safe_mode(router))
    {
        lyric = np->lyric_selected < np->lyric_count
            ? np->lyric_selected : np->lyric_count - 1u;
        if (app->playback != NULL)
        {
            err = den_playback_bridge_seek_lyric(app->playback, lyric);
            if (err == DEN_OK)
            {
                ++np->revision;
                return 1;
            }
        }
        return 0;
    }

    for (uint32_t i = 0u; i < DEN_UI_ROUTER_DEPTH; ++i)
        saved_stack[i] = router->stack[i];

    /* A collection Centre updates provisional text in the router. Restore
     * those fields before asking playback to publish a verified selection. */
    const char *title = np->title;
    const char *artist = np->artist;
    const char *album = np->album;
    const char *duration = np->duration;
    const den_rgb565 *cover = np->cover_112;
    uint8_t cover_kind = np->cover_kind;
    uint8_t playing = np->playing;

    app_dispatch(app, DEN_UI_INPUT_CENTER, &changed);
    app_listening_action(app);
    if (router->active == DEN_UI_SCREEN_NOW_PLAYING && before != router->active &&
        (before == DEN_UI_SCREEN_ALBUM_INFO || before == DEN_UI_SCREEN_PLAYLIST_DETAIL ||
         before == DEN_UI_SCREEN_PODCAST_DETAIL || before == DEN_UI_SCREEN_AUDIOBOOK_DETAIL))
    {
        np->title = title;
        np->artist = artist;
        np->album = album;
        np->duration = duration;
        np->cover_112 = cover;
        np->cover_kind = cover_kind;
        np->playing = playing;
        if (app->playback == NULL)
            err = DEN_ERR_STATE;
        else if (before == DEN_UI_SCREEN_ALBUM_INFO)
            err = den_playback_bridge_select(app->playback, app->album_info.selected);
        else if (before == DEN_UI_SCREEN_PLAYLIST_DETAIL)
            err = den_playback_bridge_select_playlist(app->playback, app->playlist_detail.selected);
        else if (before == DEN_UI_SCREEN_PODCAST_DETAIL)
            err = den_playback_bridge_select_podcast(app->playback, app->podcast_detail.selected);
        else
            err = den_playback_bridge_select_audiobook(app->playback, app->audiobook_detail.selected);
    }
    if (den_ui_router_take_similar_play(router, &similar) &&
        (app->playback == NULL || !den_playback_bridge_play_similar(app->playback, similar)))
        err = DEN_ERR_STATE;
    if (err != DEN_OK)
    {
        router->active = before;
        router->depth = depth;
        for (uint32_t i = 0u; i < DEN_UI_ROUTER_DEPTH; ++i)
            router->stack[i] = saved_stack[i];
        router->extras_page = extras;
        router->similar_open = similar_open;
    }
    return changed;
}

static int app_play_hold(den_app *app)
{
    den_ui_router *router = &app->ui_router;
    den_library_bridge *library = app->library;
    den_model_track track;
    uint8_t changed = 0u;

    if (app->playback != NULL)
    {
        if (router->active == DEN_UI_SCREEN_NOW_PLAYING &&
            router->now_playing.view == DEN_UI_NP_VIEW_QUEUE)
            return den_playback_bridge_queue_pick_up(app->playback);
        if (router->active == DEN_UI_SCREEN_NOW_PLAYING &&
            (router->now_playing.view == DEN_UI_NP_VIEW_FULL ||
             router->now_playing.view == DEN_UI_NP_VIEW_MINIMAL) &&
            (!router->now_playing.blind_mode || router->now_playing.blind_revealed) &&
            !den_ui_router_safe_mode(router))
        {
            app->pin_status = app_pin_current(app);
            app->pin_status_at = den_time_now();
            return 1;
        }

        if (router->active == DEN_UI_SCREEN_ALBUM_INFO &&
            app->album_info.selected < den_library_bridge_album_track_count(library))
        {
            if (den_library_bridge_copy_album_tracks(library, app->album_info.selected,
                                                    &track, 1u) != 1u ||
                !den_playback_bridge_queue_play_or_append_track(app->playback, track, 0u))
                return 0;
        }
        else if (router->active == DEN_UI_SCREEN_PLAYLIST_DETAIL &&
                 app->playlist_detail.selected < den_library_bridge_playlist_track_count(library))
        {
            if (den_library_bridge_copy_playlist_tracks(library, app->playlist_detail.selected,
                                                       &track, 1u) != 1u ||
                !den_playback_bridge_queue_play_or_append_track(app->playback, track, 0u))
                return 0;
        }
        else if (router->active == DEN_UI_SCREEN_PODCAST_DETAIL &&
                 app->podcast_detail.selected < den_library_bridge_podcast_track_count(library))
        {
            /* An episode is spoken audio, as den_playback_bridge_select_podcast
             * marks it, so the run keeps its §6.8 resume record. */
            if (den_library_bridge_copy_podcast_tracks(library, app->podcast_detail.selected,
                                                       &track, 1u) != 1u ||
                !den_playback_bridge_queue_play_or_append_track(app->playback, track, 1u))
                return 0;
        }
        else if (router->active == DEN_UI_SCREEN_AUDIOBOOK_DETAIL &&
                 app->audiobook_detail.selected < den_library_bridge_audiobook_track_count(library))
        {
            if (den_library_bridge_copy_audiobook_tracks(library, app->audiobook_detail.selected,
                                                         &track, 1u) != 1u ||
                !den_playback_bridge_queue_play_or_append_track(app->playback, track, 1u))
                return 0;
        }
    }
    app_dispatch(app, DEN_UI_INPUT_PLAY_HOLD, &changed);
    return changed;
}

/* Input refreshes windows before drawing. The background pass services a
 * library that input did not already visit, including when input was idle. */
void den_app_input_service_library(den_app *app)
{
    app->library_serviced = 1u;
    app->library_changed = (uint8_t)(den_library_bridge_service(app->library) != 0);
}

/* Forget every held button without fabricating a release edge: §6.6's Hold
 * engage and Charge Hold's entry both land here. */
void den_app_input_reset_held(den_app *app)
{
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
}

/* --- the per-control handlers ---------------------------------------------
 *
 * Each handler owns one control's press/hold/release contract for one pass,
 * so a button's whole meaning is read in one place instead of inside one long
 * step. They run in the step's order and share the pass's `handled` flag, so
 * the redraw at the end is once per pass rather than once per event. */

/* The games screens consume button edges here, before any playback hold or
 * release bookkeeping: a held key makes exactly one move. `ev` arrives by
 * value because the wheel loop walks its rows down to zero. */
static void handle_games_input(den_app *app, den_input_event ev, uint8_t *handled)
{
    den_ui_router *r = &app->ui_router;
    uint8_t *motion;

    switch (r->active)
    {
    case DEN_UI_SCREEN_GAME2048:
        motion = &r->game2048.motion;
        break;
    case DEN_UI_SCREEN_SOLITAIRE:
        motion = &r->solitaire.motion;
        break;
    case DEN_UI_SCREEN_MINESWEEPER:
        motion = &r->minesweeper.motion;
        break;
    case DEN_UI_SCREEN_OTHELLO:
        motion = &r->othello.motion;
        break;
    case DEN_UI_SCREEN_SNAKE:
        motion = &r->snake.motion;
        break;
    case DEN_UI_SCREEN_CONNECT4:
        motion = &r->connect4.motion;
        break;
    case DEN_UI_SCREEN_TETRIS:
        motion = &r->tetris.motion;
        break;
    case DEN_UI_SCREEN_MEMORY:
        motion = &r->memory.motion;
        break;
    default:
        motion = &r->sudoku.motion;
        break;
    }

    app->play_down = 0u;
    app->prev_down = app->next_down = 0u;

    /* Menu hold timing, mirroring handle_menu: the press edge in the chain
     * below keeps its exact existing meaning (one pop), and 750 ms still
     * down dispatches DEN_UI_INPUT_MENU_HOLD once, which returns to Root
     * from any of the twelve games. Timed here, before the chain, so a
     * simultaneous second button keeps its own edge. */
    if (ev.pressed & DEN_INPUT_BTN_MENU)
    {
        app->menu_down = 1u;
        app->menu_down_at = den_time_now();
        app->menu_hold_fired = 0u;
    }
    else if ((ev.down & DEN_INPUT_BTN_MENU) && app->menu_down)
    {
        if ((app->menu_hold_fired == 0u)
            && (den_time_since(app->menu_down_at) >= DEN_APP_MENU_HOLD_US))
        {
            app->menu_hold_fired = 1u;
            app_dispatch(app, DEN_UI_INPUT_MENU_HOLD, handled);
        }
    }
    else if (app->menu_down && !(ev.down & DEN_INPUT_BTN_MENU))
    {
        app->menu_down = 0u;
        app->menu_hold_fired = 0u;
    }

    if (ev.pressed & DEN_INPUT_BTN_CENTRE)
    {
        app->centre_down = 1u;
        app->centre_down_at = den_time_now();
    }
    else if (app->centre_down && den_time_since(app->centre_down_at) >= DEN_APP_CENTER_QUEUE_HOLD_US)
    {
        app->centre_down = 0u;
        app_dispatch(app, DEN_UI_INPUT_CENTER_HOLD, handled);
    }
    else if (app->centre_down && !(ev.down & DEN_INPUT_BTN_CENTRE))
    {
        app->centre_down = 0u;
        app_dispatch(app, DEN_UI_INPUT_CENTER, handled);
    }
    else if (ev.pressed & DEN_INPUT_BTN_MENU)
        app_dispatch(app, DEN_UI_INPUT_MENU, handled);
    else if (ev.pressed & DEN_INPUT_BTN_PLAY)
        app_dispatch(app, DEN_UI_INPUT_PLAY_PAUSE, handled);
    else if (ev.pressed & DEN_INPUT_BTN_PREV)
        app_dispatch(app, DEN_UI_INPUT_PREV, handled);
    else if (ev.pressed & DEN_INPUT_BTN_NEXT)
        app_dispatch(app, DEN_UI_INPUT_NEXT, handled);
    else if ((r->active != DEN_UI_SCREEN_GAME2048) || r->game_options)
    {
        while (ev.rows != 0)
        {
            app_dispatch(app, ev.rows > 0 ? DEN_UI_INPUT_WHEEL_CW
                                          : DEN_UI_INPUT_WHEEL_CCW, handled);
            ev.rows += (ev.rows > 0) ? -1 : 1;
        }
    }
    if (r->active == DEN_UI_SCREEN_CHESS && !r->game_options && den_ui_router_chess_tick(r))
        *handled = 1u;
    if (!app->playback && (r->active == DEN_UI_SCREEN_NEEDLE || r->active == DEN_UI_SCREEN_TIMELINE))
    {
        den_ui_music_game *q = &r->quiz[r->active == DEN_UI_SCREEN_TIMELINE];
        if (q->save.stage == DEN_QUIZ_IDLE) { q->save.stage = DEN_QUIZ_EMPTY; *handled = 1u; }
    }
    if (*handled != 0u)
        app->game_frame_at = den_time_now();
    else if (*motion != 0u)
    {
        while ((*motion != 0u) && (den_time_since(app->game_frame_at) >= DEN_UI_FRAME_US))
        {
            --*motion;
            app->game_frame_at += DEN_UI_FRAME_US;
            *handled = 1u;
        }
    }
    if (*handled != 0u)
        (void)den_app_draw_router(app);
}

/* CENTRE: defer the release only inside Queue view (drop/play-from vs
 * hold-to-remove) and on the Error screen when Safe Mode is offered (3 s hold
 * -> 10 s countdown). On every other screen fire immediately on the edge. */
static void handle_centre(den_app *app, const den_input_event *ev, uint8_t *handled)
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

    if ((ev->pressed & DEN_INPUT_BTN_CENTRE) != 0u)
    {
        if (defer_centre != 0u)
        {
            app->centre_down = 1u;
            app->centre_down_at = den_time_now();
            app->centre_hold_fired = 0u;
        }
        else
        {
            app->centre_down = 0u;
            app->centre_hold_fired = 0u;
            if (app_center(app))
                *handled = 1u;
        }
    }
    else if (((ev->down & DEN_INPUT_BTN_CENTRE) != 0u)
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
            *handled = 1u;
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
                    *handled = 1u;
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
                    *handled = 1u;
                }
                else if ((app->playback != NULL)
                         && (app->ui_router.now_playing.queue_count > 0u))
                {
                    (void)den_playback_bridge_queue_play_from(app->playback);
                    *handled = 1u;
                }
                else
                {
                    app_dispatch(app, DEN_UI_INPUT_CENTER, handled);
                }
            }
            else
            {
                app_dispatch(app, DEN_UI_INPUT_CENTER, handled);
            }
        }
        app->centre_down = 0u;
        app->centre_hold_fired = 0u;
    }
}

/* PLAY: short press toggles Play/Pause; hold picks up in Queue or queues/opens
 * Now Playing from lists. */
static void handle_play(den_app *app, const den_input_event *ev, uint8_t *handled)
{
    if ((ev->pressed & DEN_INPUT_BTN_PLAY) != 0u)
    {
        app->play_down = 1u;
        app->play_down_at = den_time_now();
        app->play_hold_fired = 0u;
    }
    else if (((ev->down & DEN_INPUT_BTN_PLAY) != 0u) && (app->play_down != 0u))
    {
        if ((app->play_hold_fired == 0u)
            && (den_time_since(app->play_down_at) >= DEN_APP_PLAY_HOLD_US))
        {
            app->play_hold_fired = 1u;
            if (app_play_hold(app))
                *handled = 1u;
        }
    }
    else if (app->play_down != 0u)
    {
        if (app->play_hold_fired == 0u)
        {
            app_dispatch(app, DEN_UI_INPUT_PLAY_PAUSE, handled);
        }
        app->play_down = 0u;
        app->play_hold_fired = 0u;
    }
}

/* PREV and NEXT are one mechanism with a direction: short release fires the
 * button's own action (Prev keeps the three-second rule in the bridge), hold
 * >= DEN_APP_SCRUB_HOLD_US performs an accelerating scrub that repeats every
 * DEN_APP_SCRUB_REPEAT_US, and the release ends it. The three state fields are
 * the app struct's own, passed by address so one handler serves both buttons. */
static void handle_scrub(den_app *app, const den_input_event *ev, uint8_t *handled,
                         uint32_t button, int32_t direction,
                         uint8_t *down, den_time_t *down_at, uint8_t *scrub_active)
{
    if ((ev->pressed & button) != 0u)
    {
        *down = 1u;
        *down_at = den_time_now();
        *scrub_active = 0u;
    }
    else if (((ev->down & button) != 0u) && (*down != 0u))
    {
        den_time_t held = den_time_since(*down_at);

        if ((*scrub_active == 0u) && (held >= DEN_APP_SCRUB_HOLD_US))
        {
            *scrub_active = 1u;
            app->scrub_last_at = den_time_now();
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_step(app->playback, direction,
                                               (uint32_t)(held / APP_US_PER_MS));
                *handled = 1u;
            }
        }
        else if ((*scrub_active != 0u)
                 && (den_time_since(app->scrub_last_at)
                     >= DEN_APP_SCRUB_REPEAT_US))
        {
            app->scrub_last_at = den_time_now();
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_step(app->playback, direction,
                                               (uint32_t)(held / APP_US_PER_MS));
                *handled = 1u;
            }
        }
    }
    else if (*down != 0u)
    {
        if (*scrub_active != 0u)
        {
            if (app->playback != NULL)
            {
                den_playback_bridge_scrub_end(app->playback);
            }
            *handled = 1u;
        }
        else if (direction < 0)
        {
            app_dispatch(app, DEN_UI_INPUT_PREV, handled);
            if (den_playback_bridge_prev(app->playback))
                *handled = 1u;
        }
        else
        {
            app_dispatch(app, DEN_UI_INPUT_NEXT, handled);
            if (den_playback_bridge_next(app->playback))
                *handled = 1u;
        }
        *down = 0u;
        *scrub_active = 0u;
    }
}

/* MENU: the press itself pops one level first (a short press is the ordinary
 * case), and reaching DEN_APP_MENU_HOLD_US without a release clears the stack
 * instead (§4.6). */
static void handle_menu(den_app *app, const den_input_event *ev, uint8_t *handled)
{
    if ((ev->pressed & DEN_INPUT_BTN_MENU) != 0u)
    {
        app->menu_down = 1u;
        app->menu_down_at = den_time_now();
        app->menu_hold_fired = 0u;
        if (den_app_power_safe_mode_countdown_cancel(app) != 0u)
        {
            *handled = 1u;
        }
        else if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                 && (app->ui_router.now_playing.view
                     == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
                 && (app->ui_router.now_playing.queue_carrying != 0u)
                 && (app->playback != NULL))
        {
            (void)den_playback_bridge_queue_cancel(app->playback);
            *handled = 1u;
        }
        else
        {
            uint8_t was_lyric_browsing = (uint8_t)(
                (app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                && (app->ui_router.now_playing.view
                    == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
                && (app->ui_router.now_playing.lyric_browsing != 0u));

            app_dispatch(app, DEN_UI_INPUT_MENU, handled);
            if ((was_lyric_browsing != 0u) && (app->playback != NULL))
            {
                den_playback_bridge_reset_lyric_scroll(app->playback);
            }
        }
    }
    else if ((ev->down & DEN_INPUT_BTN_MENU) != 0u)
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
            app_dispatch(app, DEN_UI_INPUT_MENU_HOLD, handled);
        }
    }
    else
    {
        app->menu_down = 0u;
        app->menu_down_at = 0u;
        app->menu_hold_fired = 0u;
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
 * consumer decides how long is long. The per-control handlers above own each
 * button's contract; this step owns the pass's order and the one redraw. */
void den_app_input_step(den_sched_participant *self, den_time_t deadline)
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
    if (app->otg_notice_until != 0u &&
        den_time_reached(den_time_now(), app->otg_notice_until))
    {
        den_ui_router *router = &app->ui_router;
        app->otg_notice_until = 0u;
        if (router->listening.page == DEN_UI_LISTENING_OTG &&
            router->listening.status != NULL)
        {
            router->listening.status = NULL;
            if (router->active == DEN_UI_SCREEN_GAMES &&
                router->extras_page == DEN_UI_EXTRAS_LISTENING)
                app->draw_pending = 1u;
        }
    }
    if (den_input_poll(&app->input, &ev) != DEN_OK)
    {
        return;
    }
    app->hold_active = (ev.hold != 0u) ? 1u : 0u;

    if (app->charge_hold != 0u)
    {
        if (ev.hold == 0u && (ev.pressed != 0u || ev.rows != 0))
            den_app_power_note_activity(app);
        return;
    }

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
            (void)den_app_draw_router(app);
        }
        den_app_input_reset_held(app);
        if (den_app_power_safe_mode_countdown_cancel(app) != 0u)
        {
            (void)den_app_draw_router(app);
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
        if (den_app_power_safe_mode_countdown_cancel(app) != 0u)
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
            den_app_power_note_activity(app);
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
            (void)den_app_power_safe_mode_enforce(app);
            if (app->library != NULL)
            {
                den_app_input_service_library(app);
            }
            (void)den_app_draw_router(app);
        }
        return;
    }

    /* Enforce before any wheel, game, queue or hold bookkeeping, not only
     * when an event reaches the shared router. */
    if (den_app_power_safe_mode_enforce(app) != 0u)
    {
        handled = 1u;
    }

    /* The games screens consume the pass whole. */
    if ((app->ui_router.active >= DEN_UI_SCREEN_GAME2048)
        && (app->ui_router.active <= DEN_UI_SCREEN_MEMORY))
    {
        handle_games_input(app, ev, &handled);
        return;
    }

    if (ev.rows != 0 && app_wheel(app, ev.rows))
        handled = 1u;

    if (((ev.ladder == 0u) || (app->library == NULL))
        && (app->ladder_active != 0u))
    {
        den_ui_router_set_ladder(&app->ui_router, 0u);
        app->ladder_active = 0u;
        handled = 1u;
    }

    handle_centre(app, &ev, &handled);
    handle_play(app, &ev, &handled);
    handle_scrub(app, &ev, &handled, DEN_INPUT_BTN_PREV, -1,
                 &app->prev_down, &app->prev_down_at, &app->prev_scrub_active);
    handle_scrub(app, &ev, &handled, DEN_INPUT_BTN_NEXT, 1,
                 &app->next_down, &app->next_down_at, &app->next_scrub_active);
    handle_menu(app, &ev, &handled);

    /* The chosen library window has to be resident before the draw. A
     * fast turn at the edge can still reveal the letter ladder on its own. */
    if (app->library != NULL)
    {
        if (handled)
            den_app_input_service_library(app);
        if (ev.ladder && (handled || !app->ladder_active))
        {
            uint8_t letter = den_library_bridge_active_ladder_letter(app->library);
            den_ui_router_set_ladder(&app->ui_router, letter);
            if (letter && !app->ladder_active)
            {
                den_ui_motion_turn(&app->ui_frame.motion, &app->ui_router,
                                   ev.rows, den_time_now());
                handled = 1u;
            }
            app->ladder_active = (uint8_t)(letter != 0u);
        }
    }
    if (handled)
        (void)den_app_draw_router(app);
}
