/* den_ui_motion.c — navigation, card travel and playback motion sampling. */
#include "den_ui_motion.h"
#include "den_ui_extras.h"
#include "den_ui_game_rounds.h"
#include "den_ui_router_settings.h"
#include "den_ui_transitions.h"
#include "den_ui_turntable.h"

static uint32_t den_ui_motion_grid_first(const den_ui_router *router)
{
    const den_ui_router_library *library = &router->library;

    switch (router->active)
    {
    case DEN_UI_SCREEN_ALBUMS:
        return library->albums ? library->albums->first_row : 0u;
    case DEN_UI_SCREEN_ARTISTS:
        return library->artists ? library->artists->first_row : 0u;
    case DEN_UI_SCREEN_PLAYLISTS:
        return library->playlists ? library->playlists->first_row : 0u;
    case DEN_UI_SCREEN_PODCASTS:
        return library->podcasts ? library->podcasts->first_row : 0u;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        return library->audiobooks ? library->audiobooks->first_row : 0u;
    default:
        return 0u;
    }
}

void den_ui_motion_turn(den_ui_motion *motion, const den_ui_router *router,
                        int32_t rows, uint32_t now)
{
    unsigned steps;

    if (router->active == DEN_UI_SCREEN_ROOT)
    {
        if (router->root.focus != DEN_UI_ROOT_FOCUS_NAV)
        {
            return;
        }
    }
    else if (router->active != DEN_UI_SCREEN_ALBUMS
             && router->active != DEN_UI_SCREEN_ARTISTS
             && router->active != DEN_UI_SCREEN_PLAYLISTS
             && router->active != DEN_UI_SCREEN_PODCASTS
             && router->active != DEN_UI_SCREEN_AUDIOBOOKS)
    {
        return;
    }
    steps = rows < 0 ? 0u - (unsigned)rows : (unsigned)rows;
    motion->force = (uint8_t)(steps > 6u ? 6u : steps);
    motion->wheel = 1u;
    motion->wheel_at = now;
}

int den_ui_motion_due(const den_ui_motion *motion,
                      const den_ui_router *router, uint32_t now)
{
    uint32_t elapsed;

    if (!motion->ready)
    {
        return 0;
    }
    elapsed = now - motion->sampled;
    if (motion->track_change || motion->direction || motion->focus_active
        || motion->preview_active || motion->reorder || motion->boot
        || motion->duration || motion->wheel || motion->record || motion->ended
        || motion->append || motion->blending
        || (router->active == DEN_UI_SCREEN_SYNC
            && router->sync.progress_255 < 255u))
    {
        return elapsed >= DEN_UI_FRAME_US;
    }
    if (elapsed < 32000u)
    {
        return 0;
    }
    if (router->history_open && den_ui_router_is_game(router->active))
    {
        return !(router->active == DEN_UI_SCREEN_GAME2048 && router->game2048.still)
               && !(router->active == DEN_UI_SCREEN_SUDOKU && router->sudoku.still)
               && !(router->active == DEN_UI_SCREEN_SNAKE && router->snake.still)
               && !(router->active == DEN_UI_SCREEN_CONNECT4 && router->connect4.still)
               && !(router->active == DEN_UI_SCREEN_TETRIS && router->tetris.still)
               && !(router->active == DEN_UI_SCREEN_MEMORY && router->memory.still)
               && router->replay[router->active - DEN_UI_SCREEN_GAME2048]
                               [router->history_index][2][0] != 0;
    }
    if (router->active == DEN_UI_SCREEN_ROOT)
    {
        if (router->root.selected == DEN_UI_ROOT_GAMES)
        {
            return 1;
        }
        if ((!router->now_playing.title || !router->now_playing.title[0])
            && (motion->phase >= 18u
                || elapsed >= (18u - motion->phase) * 160000u))
        {
            return 1;
        }
    }
    if (motion->audible
        || (router->active == DEN_UI_SCREEN_CHARGING && router->battery_charging
            && router->battery_percent_255 < 255u))
    {
        return 1;
    }
    if (router->active == DEN_UI_SCREEN_NOW_PLAYING && router->now_playing.playing)
    {
        if (router->now_playing.view == DEN_UI_NP_VIEW_FULL
            && router->now_playing.progress_style == DEN_UI_NP_WAVEFORM)
        {
            return 1;
        }
        if (router->now_playing.view == DEN_UI_NP_VIEW_LYRICS)
        {
            return den_ui_turntable_due(motion->rotation, elapsed);
        }
    }
    return router->battery_charging && router->battery_percent_255 < 255u
           && elapsed >= 160000u;
}

static int den_ui_motion_focus_position(const den_ui_router *router,
                                        int *x, uint32_t *tile)
{
    const den_ui_router_library *library = &router->library;
    const den_ui_now_playing *now_playing = &router->now_playing;

    *x = 0;
    *tile = 0u;
    if (den_ui_router_is_game(router->active) && router->game_options)
    {
        return router->history_open ? 27 * router->history_index
                                    : 25 * (router->game_options - 1);
    }
    switch (router->active)
    {
    case DEN_UI_SCREEN_SETTINGS:
        return 28 * router->category_row;
    case DEN_UI_SCREEN_GAMES:
        if (router->extras_page == DEN_UI_EXTRAS_PROFILE
            && router->similar_open != 0u)
        {
            return 46 * (int)(router->similar_selected - router->similar_first);
        }
        if (router->extras_page == DEN_UI_EXTRAS_LISTENING)
        {
            return den_ui_listening_focus(&router->listening);
        }
        return 25 * (router->games.selected >= 7u ? 6 : router->games.selected)
               + (router->games.selected >= 5u ? 8 : 0);
    case DEN_UI_SCREEN_EQUALIZER:
        return 33 * router->equalizer.selected_band;
    case DEN_UI_SCREEN_CHESS:
        *x = 24 * (router->chess.cursor & 7);
        return 24 * (router->chess.cursor >> 3);
    case DEN_UI_SCREEN_NEEDLE:
    case DEN_UI_SCREEN_TIMELINE:
    {
        const den_quiz_save *save =
            &router->quiz[router->active == DEN_UI_SCREEN_TIMELINE].save;
        return 37 * (save->stage == DEN_QUIZ_READY ? save->selected : save->answer);
    }
    case DEN_UI_SCREEN_ALBUM_INFO:
        if (library->album_info)
        {
            return 27 * (int)(library->album_info->selected
                             - library->album_info->first);
        }
        break;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        if (library->artist_detail)
        {
            return 27 * (int)(library->artist_detail->selected
                             - library->artist_detail->first);
        }
        break;
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        if (library->playlist_detail)
        {
            return 27 * (int)(library->playlist_detail->selected
                             - library->playlist_detail->first);
        }
        break;
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        if (library->audiobook_detail)
        {
            return 37 * (int)(library->audiobook_detail->selected
                             - library->audiobook_detail->first);
        }
        break;
    case DEN_UI_SCREEN_PODCAST_DETAIL:
        if (library->podcast_detail)
        {
            return 37 * (int)(library->podcast_detail->selected
                             - library->podcast_detail->first);
        }
        break;
    case DEN_UI_SCREEN_NOW_PLAYING:
        if (now_playing->view == DEN_UI_NP_VIEW_QUEUE)
        {
            return 30 * (int)(now_playing->queue_selected - now_playing->queue_first);
        }
        if (now_playing->view == DEN_UI_NP_VIEW_LYRICS)
        {
            uint32_t line = now_playing->lyric_browsing
                ? now_playing->lyric_selected : now_playing->lyric_active;
            if (line >= now_playing->lyric_first
                && line - now_playing->lyric_first < DEN_UI_NP_LYRIC_ROWS)
            {
                return 28 * (int)(line - now_playing->lyric_first);
            }
        }
        break;
    case DEN_UI_SCREEN_ALBUMS:
        if (library->albums)
        {
            *tile = library->albums->selected;
        }
        break;
    case DEN_UI_SCREEN_ARTISTS:
        if (library->artists)
        {
            *tile = library->artists->selected;
        }
        break;
    case DEN_UI_SCREEN_PLAYLISTS:
        if (library->playlists)
        {
            *tile = library->playlists->selected;
        }
        break;
    case DEN_UI_SCREEN_PODCASTS:
        if (library->podcasts)
        {
            *tile = library->podcasts->selected;
        }
        break;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        if (library->audiobooks)
        {
            *tile = library->audiobooks->selected;
        }
        break;
    default:
        break;
    }
    return 0;
}

static void den_ui_motion_sample_navigation(den_ui_motion *motion,
                                            const den_ui_router *router,
                                            uint32_t now, int changed)
{
    int x;
    uint32_t tile;
    int y = den_ui_motion_focus_position(router, &x, &tile);
    unsigned pane = router->active == DEN_UI_SCREEN_SETTINGS ? router->category :
        router->active == DEN_UI_SCREEN_GAMES ? den_ui_extras_pane(router) :
        router->active == DEN_UI_SCREEN_NOW_PLAYING ? router->now_playing.view :
        den_ui_router_is_game(router->active) && router->game_options
        ? 1u + router->history_open : 0u;

    if (changed || pane != motion->pane)
    {
        int back = changed ? router->depth < motion->depth : pane < motion->pane;
        int system = router->active >= DEN_UI_SCREEN_CHARGING
                     && router->active <= DEN_UI_SCREEN_ERROR;
        int still = (router->active == DEN_UI_SCREEN_GAME2048 && router->game2048.still)
                 || (router->active == DEN_UI_SCREEN_SUDOKU && router->sudoku.still)
                 || (router->active == DEN_UI_SCREEN_SNAKE && router->snake.still)
                 || (router->active == DEN_UI_SCREEN_CONNECT4 && router->connect4.still)
                 || (router->active == DEN_UI_SCREEN_TETRIS && router->tetris.still)
                 || (router->active == DEN_UI_SCREEN_MEMORY && router->memory.still);

        motion->direction = 0;
        if (motion->ready && !system && !still && !motion->intro && !motion->cover_x)
        {
            motion->direction = back ? -1 : 1;
        }
        motion->page_at = now;
        motion->focus_active = 0u;
        motion->prior_pane = changed ? 0u : motion->pane;
        motion->pane = (uint8_t)pane;
        motion->depth = (uint8_t)router->depth;
    }
    else if (x != motion->focus_x || y != motion->focus_y || tile != motion->tile)
    {
        motion->start_x = (int16_t)(motion->focus_x + motion->dx - x);
        motion->start_y = (int16_t)(motion->focus_y + motion->dy - y);
        motion->focus_at = now;
        motion->focus_active = 1u;
    }
    motion->tile = tile;
    motion->focus_x = (int16_t)x;
    motion->focus_y = (int16_t)y;
    motion->focus_progress = motion->focus_active
        ? (uint16_t)den_ui_ease(now - motion->focus_at, DEN_UI_SELECT) : 256u;
    motion->dx = (int16_t)den_ui_between(motion->start_x, 0, motion->focus_progress);
    motion->dy = (int16_t)den_ui_between(motion->start_y, 0, motion->focus_progress);
    if (motion->focus_progress == 256u)
    {
        motion->focus_active = 0u;
    }
    motion->page_progress = motion->direction
        ? (uint16_t)den_ui_ease(now - motion->page_at, DEN_UI_PAGE) : 256u;
    if (motion->page_progress == 256u)
    {
        motion->direction = 0;
    }
}

static uint8_t den_ui_motion_card_cell(const den_ui_router *router,
                                       den_ui_screen list, unsigned *cell)
{
    switch (list)
    {
    case DEN_UI_SCREEN_ARTISTS:
    {
        const den_ui_artists *artists = router->library.artists;
        if (!artists || !router->library.artist_detail)
        {
            return 0u;
        }
        *cell = artists->selected - artists->first_row * 3u;
        return (uint8_t)(artists->selected < artists->count && *cell < 6u);
    }
    case DEN_UI_SCREEN_PLAYLISTS:
    {
        const den_ui_playlists *playlists = router->library.playlists;
        if (!playlists || !router->library.playlist_detail)
        {
            return 0u;
        }
        *cell = playlists->selected - playlists->first_row * 3u;
        return (uint8_t)(playlists->selected < playlists->count && *cell < 6u);
    }
    case DEN_UI_SCREEN_ALBUMS:
    {
        const den_ui_albums *albums = router->library.albums;
        if (!albums || albums->selected < albums->first_row * 3u)
        {
            return 0u;
        }
        *cell = albums->selected - albums->first_row * 3u;
        return (uint8_t)(*cell < 6u);
    }
    default:
        return 0u;
    }
}

void den_ui_motion_sample(den_ui_motion *motion,
                          const den_ui_router *router, uint32_t now)
{
    const den_ui_now_playing *now_playing = &router->now_playing;
    const den_ui_albums *albums = router->library.albums;
    int changed = !motion->ready || router->active != motion->screen;
    int home = !changed && router->active == DEN_UI_SCREEN_ROOT
               && router->root.selected != motion->home;
    uint32_t first = den_ui_motion_grid_first(router);
    int scroll = !changed && first != motion->first;
    int player = !changed && router->active == DEN_UI_SCREEN_NOW_PLAYING;
    int chess = !changed && router->active == DEN_UI_SCREEN_CHESS
        && router->chess.last_from < 64u && router->chess.last_to < 64u
        && (motion->chess_from != router->chess.last_from
            || motion->chess_to != router->chess.last_to);
    unsigned setting = router->settings.selected;
    uint8_t enabled = 0u;
    uint8_t boolean = den_ui_router_settings_boolean(router, setting, &enabled);
    int toggle = !changed && router->active == DEN_UI_SCREEN_SETTINGS
        && router->category && boolean && motion->setting == setting
        && enabled != motion->enabled;
    int equalizer = changed && router->active == DEN_UI_SCREEN_EQUALIZER
                    && motion->ready;
    unsigned i;

    motion->setting = (uint8_t)setting;
    motion->enabled = enabled;
    if (now - motion->boot_at >= DEN_UI_COVER
        || router->active != DEN_UI_SCREEN_ROOT)
    {
        motion->boot = 0u;
    }
    if (changed)
    {
        motion->track_change = motion->record = motion->wheel = motion->ended = 0u;
        if (router->active != DEN_UI_SCREEN_NOW_PLAYING)
        {
            motion->append = 0u;
        }
        motion->palette_valid = motion->blending = 0u;
    }
    if (!changed && router->active == DEN_UI_SCREEN_GAME2048
        && !router->game2048.still && router->game2048.best > motion->best
        && motion->best && router->game2048.score == router->game2048.best
        && !motion->record)
    {
        motion->record = 1u;
        motion->record_at = now;
    }
    motion->best = router->game2048.best;
    motion->chess_from = router->chess.last_from;
    motion->chess_to = router->chess.last_to;
    if (now - motion->record_at >= 2u * DEN_UI_TRACK_TIME)
    {
        motion->record = 0u;
    }
    if (now - motion->append_at >= DEN_UI_TRACK_TIME)
    {
        motion->append = 0u;
    }
    if (now - motion->end_at >= DEN_UI_TRACK_TIME || now_playing->playing)
    {
        motion->ended = 0u;
    }
    if (now - motion->palette_at >= DEN_UI_TRACK_TIME)
    {
        motion->blending = 0u;
    }
    for (i = 0u; i < 5u; i++)
    {
        if (!changed && router->active == DEN_UI_SCREEN_EQUALIZER
            && motion->levels[i] != router->equalizer.levels_db[i])
        {
            equalizer = 1;
        }
    }
    if (changed || toggle || chess || home || equalizer || scroll
        || (player && (motion->playing != now_playing->playing
                       || motion->volume != now_playing->volume_visible
                       || motion->queue != now_playing->queue_count
                       || motion->selection != now_playing->queue_selected
                       || motion->carry != now_playing->queue_carrying)))
    {
        uint32_t travelled = motion->sampled - motion->started;
        unsigned old_x = motion->cover_x;
        uint16_t old_y = motion->cover_y;

        motion->started = now;
        motion->previous = motion->screen;
        motion->duration = equalizer ? DEN_UI_PAGE : changed ? 0u : DEN_UI_SELECT;
        if (player || scroll)
        {
            motion->duration = DEN_UI_PAGE;
        }
        motion->toggle = (uint8_t)toggle;
        if (toggle)
        {
            motion->duration = DEN_UI_PRESS;
        }
        motion->intro = changed && motion->ready
            && motion->screen == DEN_UI_SCREEN_GAMES
            && den_ui_router_is_game(router->active)
            && !(router->active == DEN_UI_SCREEN_GAME2048 && router->game2048.still)
            && !(router->active == DEN_UI_SCREEN_SUDOKU && router->sudoku.still)
            && !(router->active == DEN_UI_SCREEN_SNAKE && router->snake.still)
            && !(router->active == DEN_UI_SCREEN_CONNECT4 && router->connect4.still)
            && !(router->active == DEN_UI_SCREEN_TETRIS && router->tetris.still)
            && !(router->active == DEN_UI_SCREEN_MEMORY && router->memory.still);
        if (motion->intro)
        {
            motion->duration = DEN_UI_TRACK_TIME;
        }
        motion->moving = (uint8_t)chess;
        if (chess)
        {
            motion->duration = DEN_UI_PAGE;
        }
        if (home && (!motion->home_change || motion->progress >= 128u))
        {
            motion->prior_home = motion->home;
            motion->prior_index = motion->last_index;
        }
        if (home)
        {
            motion->duration = DEN_UI_PAGE;
        }
        motion->home_change = (uint8_t)home;
        motion->origin = home
            ? (int16_t)(motion->marker + ((int)motion->home - router->root.selected) * 24)
            : 0;
        motion->eq_change = (uint8_t)equalizer;
        motion->volume_change = player && motion->volume != now_playing->volume_visible;
        motion->play_change = player && motion->playing != now_playing->playing;
        motion->queue_change = player && now_playing->queue_count < motion->queue
                               && !now_playing->queue_carrying;
        motion->cover_x = motion->cover_y = motion->card = 0u;
        {
            unsigned cell = 0u;
            uint16_t stride = 0u;

            for (i = 0u; i < DEN_UI_TRANSITION_CARD_COUNT; i++)
            {
                const den_ui_transition_card_binding *binding =
                    &den_ui_transition_card_bindings[i];
                int pair = (motion->screen == binding->list
                            && router->active == binding->detail)
                        || (motion->screen == binding->detail
                            && router->active == binding->list);
                if (pair && den_ui_motion_card_cell(router, binding->list, &cell))
                {
                    motion->card = (uint8_t)binding->list;
                    stride = binding->stride;
                    break;
                }
            }
            if (motion->card)
            {
                motion->cover_x = (uint16_t)(12u + stride * (cell % 3u));
                motion->cover_y = (uint16_t)(40u + 98u * (cell / 3u));
                if (albums && router->active == DEN_UI_SCREEN_ALBUM_INFO
                    && albums->hover_us > 1200000u)
                {
                    motion->cover_y = (uint16_t)(motion->cover_y
                        - den_ui_between(0, 4, den_ui_ease(
                            albums->hover_us - 1200000u, DEN_UI_SELECT)));
                }
                if (old_x == motion->cover_x && travelled < DEN_UI_COVER)
                {
                    motion->started = now - (DEN_UI_COVER - travelled);
                    motion->cover_y = old_y;
                }
                motion->duration = DEN_UI_COVER;
            }
        }
        motion->scroll = scroll ? (first > motion->first ? 1 : -1) : 0;
        for (i = 0u; i < 5u; i++)
        {
            motion->from[i] = changed ? 0 : motion->eq_change && motion->progress < 256u
                ? (int8_t)den_ui_between(motion->from[i], motion->levels[i],
                                         motion->progress)
                : motion->levels[i];
        }
    }
    if (now - motion->wheel_at >= DEN_UI_SELECT)
    {
        motion->wheel = 0u;
    }
    if (player && motion->pane == DEN_UI_NP_VIEW_LYRICS
        && now_playing->view == DEN_UI_NP_VIEW_LYRICS
        && motion->playing && now_playing->playing)
    {
        motion->rotation += now - motion->sampled;
    }
    if (motion->track_change)
    {
        motion->track_progress =
            (uint16_t)den_ui_ease(now - motion->track_at, DEN_UI_PAGE);
        if (motion->track_progress == 256u)
        {
            motion->track_change = 0u;
        }
    }
    den_ui_motion_sample_navigation(motion, router, now, changed);
    if (motion->pending_order && router->active == DEN_UI_SCREEN_NOW_PLAYING
        && now_playing->view == DEN_UI_NP_VIEW_QUEUE)
    {
        motion->pending_order = 0u;
        motion->reorder = 1u;
        motion->reorder_at = now;
    }
    if (now - motion->reorder_at >= DEN_UI_COVER
        || router->active != DEN_UI_SCREEN_NOW_PLAYING
        || now_playing->view != DEN_UI_NP_VIEW_QUEUE)
    {
        motion->reorder = 0u;
    }
    {
        uint8_t slot = router->history_open
            ? (uint8_t)(router->history_index + 1u) : 0u;
        int new_round = slot != motion->history_slot;
        uint32_t cycle;
        unsigned follow;

        motion->history_slot = slot;
        if (changed || home || new_round)
        {
            motion->pulse = now;
            motion->phase = 0u;
            motion->preview_active = 0u;
        }
        cycle = (now - motion->pulse) % 1280000u;
        motion->sweep = (uint16_t)den_ui_ease(cycle, 1280000u);
        motion->rhythm = (uint16_t)(cycle / 5000u);
        if (motion->preview_active)
        {
            motion->preview =
                (uint16_t)den_ui_ease(now - motion->preview_at, DEN_UI_TRACK_TIME);
        }
        motion->phase = (uint8_t)(((now - motion->pulse) / 160000u) & 31u);
        motion->ready = 1u;
        motion->screen = (uint8_t)router->active;
        motion->home = router->root.selected;
        motion->last_index = (uint8_t)(router->root.preview_index
            + (motion->preview_active && motion->preview >= 128u));
        motion->first = first;
        motion->playing = now_playing->playing;
        motion->volume = now_playing->volume_visible;
        motion->queue = now_playing->queue_count;
        motion->selection = now_playing->queue_selected;
        motion->carry = now_playing->queue_carrying;
        for (i = 0u; i < 5u; i++)
        {
            motion->levels[i] = router->equalizer.levels_db[i];
        }
        motion->sampled = now;
        motion->progress = (uint16_t)den_ui_ease(now - motion->started,
                                                 motion->duration);
        follow = den_ui_ease(now - motion->started, DEN_UI_SELECT);
        motion->marker = (int16_t)den_ui_between(motion->origin, 0, follow);
    }
    if (motion->progress == 256u)
    {
        motion->duration = motion->cover_x = motion->cover_y = motion->card = 0u;
        motion->volume_change = motion->play_change = motion->queue_change = 0u;
        motion->home_change = motion->eq_change = 0u;
        motion->intro = motion->toggle = motion->moving = 0u;
        motion->scroll = 0;
    }
}
