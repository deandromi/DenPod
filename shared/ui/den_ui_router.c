/* den_ui_router.c — root targets, event dispatch and owned router state. */
#include "den_ui_router.h"
#include "den_ui_extras.h"
#include "den_ui_game_rounds.h"
#include "den_ui_router_library.h"
#include "den_ui_router_settings.h"
#include "den_ui_router_stack.h"

static den_ui_screen den_ui_router_root_target(uint8_t selected)
{
    static const den_ui_screen targets[DEN_UI_ROOT_COUNT] = {
        DEN_UI_SCREEN_ALBUMS, DEN_UI_SCREEN_ARTISTS, DEN_UI_SCREEN_PLAYLISTS,
        DEN_UI_SCREEN_PODCASTS, DEN_UI_SCREEN_AUDIOBOOKS, DEN_UI_SCREEN_ROOT,
        DEN_UI_SCREEN_GAMES, DEN_UI_SCREEN_SETTINGS
    };

    return selected < DEN_UI_ROOT_COUNT ? targets[selected] : DEN_UI_SCREEN_ROOT;
}

static int den_ui_router_move(den_ui_router *router, int32_t delta)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_ROOT:
    {
        den_ui_root *root = &router->root;
        uint8_t selected = root->selected;
        uint8_t cursor = root->sleep_cursor;
        uint8_t first = root->sleep_first;
        den_ui_root_move(root, delta);
        return root->selected != selected || root->sleep_cursor != cursor
               || root->sleep_first != first;
    }
    case DEN_UI_SCREEN_SETTINGS:
        return den_ui_router_settings_move(router, delta);
    case DEN_UI_SCREEN_EQUALIZER:
    {
        den_ui_equalizer *equalizer = &router->equalizer;
        uint8_t band = equalizer->selected_band < DEN_UI_EQ_BANDS
            ? equalizer->selected_band : 0u;
        int8_t old = equalizer->levels_db[band];
        den_ui_equalizer_adjust(equalizer, (int8_t)delta);
        /* A wheel turn clamped at the dB limit changes nothing: leave the
         * preset name and the custom flag alone so a no-op cannot wipe them. */
        if (equalizer->levels_db[band] == old)
        {
            return 0;
        }
        equalizer->preset_name = "Custom";
        router->eq_custom_active = 1u;
        return 1;
    }
    case DEN_UI_SCREEN_NOW_PLAYING:
    {
        uint32_t revision = router->now_playing.revision;
        den_ui_now_playing_wheel(&router->now_playing, delta);
        return router->now_playing.revision != revision;
    }
    case DEN_UI_SCREEN_GAMES:
        return den_ui_extras_move(router, delta);
    default:
        return den_ui_router_library_move(router, delta);
    }
}

static int den_ui_router_center(den_ui_router *router)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_ROOT:
    {
        uint8_t focus = router->root.focus;
        den_ui_root_item item = DEN_UI_ROOT_ALBUMS;
        den_ui_root_action action = den_ui_root_press_center(&router->root, &item);

        if (action == DEN_UI_ROOT_ACT_OPEN)
        {
            den_ui_screen target = den_ui_router_root_target((uint8_t)item);
            if ((target != DEN_UI_SCREEN_ROOT)
                && (den_ui_router_screen_allowed(router, target) != 0u))
            {
                return den_ui_router_push(router, target);
            }
        }
        return router->root.focus != focus;
    }
    case DEN_UI_SCREEN_SETTINGS:
        return den_ui_router_settings_center(router);
    case DEN_UI_SCREEN_EQUALIZER:
        den_ui_equalizer_next_band(&router->equalizer);
        return 1;
    case DEN_UI_SCREEN_GAMES:
        return den_ui_extras_center(router);
    case DEN_UI_SCREEN_NOW_PLAYING:
        den_ui_now_playing_press_center(&router->now_playing);
        return 1;
    case DEN_UI_SCREEN_ERROR:
        router->error_retry_requested = 1u;
        return 0;
    default:
        return den_ui_router_library_center(router);
    }
}

static int den_ui_router_menu(den_ui_router *router)
{
    if (router->active == DEN_UI_SCREEN_SETTINGS && router->category)
    {
        router->category_row = (uint8_t)(router->category - 1u);
        router->category = 0u;
        return 1;
    }
    if (den_ui_extras_menu(router))
    {
        return 1;
    }
    if (router->active == DEN_UI_SCREEN_SYNC)
    {
        return 0;
    }
    if (router->active == DEN_UI_SCREEN_SUDOKU)
    {
        if (den_ui_sudoku_cancel_edit(&router->sudoku) != 0u)
        {
            return 1;
        }
    }
    if (router->active == DEN_UI_SCREEN_NOW_PLAYING)
    {
        if (den_ui_now_playing_press_menu(&router->now_playing) == 0u)
        {
            return 1;
        }
    }
    if (router->active == DEN_UI_SCREEN_ROOT)
    {
        uint8_t focus = router->root.focus;
        den_ui_root_press_menu(&router->root);
        return focus != router->root.focus;
    }
    {
        den_ui_screen previous = router->active;
        uint32_t depth = router->depth;
        den_ui_router_pop(router);
        return router->active != previous || router->depth != depth;
    }
}

void den_ui_router_init(den_ui_router *router)
{
    uint32_t i;

    if (router == NULL)
    {
        return;
    }
    router->active = DEN_UI_SCREEN_ROOT;
    for (i = 1u; i < DEN_UI_ROUTER_DEPTH; i++)
    {
        router->stack[i] = DEN_UI_SCREEN_ROOT;
    }
    router->stack[0] = DEN_UI_SCREEN_ROOT;
    router->depth = 1u;

    den_ui_router_settings_init(router);
    router->extras_page = DEN_UI_EXTRAS_GAMES;
    router->history_index = router->history_open = router->rounds_dirty =
        router->journey_count = 0u;
    router->similar_items = NULL;
    router->similar_count = 0u;
    router->similar_open = 0u;
    router->similar_selected = 0u;
    router->similar_first = 0u;
    router->similar_play_pending = 0u;
    router->similar_play_index = 0u;
    den_ui_listening_init(&router->listening);
    for (i = 0u; i < 12u; i++)
    {
        uint32_t j;
        for (j = 0u; j < 3u; j++)
        {
            uint32_t k;
            for (k = 0u; k < 3u; k++)
            {
                router->recent[i][j][k] = 0u;
            }
        }
        for (j = 0u; j < 5u; j++)
        {
            uint32_t k;
            for (k = 0u; k < 3u; k++)
            {
                uint32_t a;
                for (a = 0u; a < 3u; a++)
                {
                    router->replay[i][j][k][a] = 0u;
                }
            }
            for (k = 0u; k < 6u; k++)
            {
                router->rounds[i][j][k] = 0u;
            }
        }
    }

    router->accent = DEN_UI_ACCENT_TERRACOTTA;
    router->setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value =
        den_ui_settings_accent_name(router->accent);
    (void)den_ui_frame_palette_accent(&router->palette, router->accent);

    den_ui_root_init(&router->root);
    den_ui_game2048_init(&router->game2048, 0x9E3779B9u);
    den_ui_sudoku_init(&router->sudoku, 0u);
    den_ui_solitaire_init(&router->solitaire, 0x9E3779B9u);
    den_ui_minesweeper_init(&router->minesweeper, 0x9E3779B9u);
    den_ui_othello_init(&router->othello, 0x9E3779B9u);
    den_ui_snake_init(&router->snake, 0x9E3779B9u);
    den_ui_connect4_init(&router->connect4, 0x9E3779B9u);
    den_ui_tetris_init(&router->tetris, 0x9E3779B9u);
    den_ui_memory_init(&router->memory, 0x9E3779B9u);
    router->game_options = 0u;
    router->confirm_restart = 0u;
    den_ui_games_init(&router->games);
    den_ui_chess_init(&router->chess);
    router->quiz[0].rng.state = router->quiz[1].rng.state = 0u;
    den_ui_music_reset(&router->quiz[0], 0, 1);
    den_ui_music_reset(&router->quiz[1], 1, 1);
    router->games.values[DEN_UI_GAME_2048] = router->game2048.best_text;
    router->games.values[DEN_UI_GAME_SUDOKU] = router->sudoku.value_text;
    router->games.values[DEN_UI_GAME_SOLITAIRE] = router->solitaire.status_text;
    router->games.values[DEN_UI_GAME_MINESWEEPER] = router->minesweeper.status_text;
    router->games.values[DEN_UI_GAME_OTHELLO] = router->othello.status_text;
    router->games.values[DEN_UI_GAME_SNAKE] = router->snake.status_text;
    router->games.values[DEN_UI_GAME_CONNECT4] = router->connect4.status_text;
    router->games.values[DEN_UI_GAME_TETRIS] = router->tetris.status_text;
    router->games.values[DEN_UI_GAME_MEMORY] = router->memory.status_text;
    den_ui_equalizer_init(&router->equalizer);
    den_ui_now_playing_init(&router->now_playing);
    den_ui_charging_init(&router->charging);
    den_ui_sync_init(&router->sync);
    den_ui_error_init(&router->error);

    router->eq_custom_active = 0u;
    router->safe_mode = 0u;
    router->error_retry_requested = 0u;
    router->library.albums = NULL;
    router->library.artists = NULL;
    router->library.playlists = NULL;
    router->library.podcasts = NULL;
    router->library.audiobooks = NULL;
    router->library.album_info = NULL;
    router->library.artist_detail = NULL;
    router->library.playlist_detail = NULL;
    router->library.podcast_detail = NULL;
    router->library.audiobook_detail = NULL;
}

uint8_t den_ui_router_take_error_retry(den_ui_router *router)
{
    uint8_t requested;

    if (router == NULL)
    {
        return 0u;
    }
    requested = (router->error_retry_requested != 0u) ? 1u : 0u;
    router->error_retry_requested = 0u;
    return requested;
}

uint32_t den_ui_router_sleep_minutes(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    if (router->root.sleep_active >= (uint8_t)DEN_UI_SLEEP_ALBUM)
    {
        return 0u;
    }
    return 10u * (uint32_t)router->root.sleep_active;
}

den_ui_root_sleep den_ui_router_sleep_mode(const den_ui_router *router)
{
    if ((router == NULL)
        || (router->root.sleep_active >= (uint8_t)DEN_UI_ROOT_SLEEP_COUNT))
    {
        return DEN_UI_SLEEP_OFF;
    }
    return (den_ui_root_sleep)router->root.sleep_active;
}

den_err den_ui_router_set_sleep_mode(den_ui_router *router,
                                     den_ui_root_sleep mode)
{
    if ((router == NULL) || ((uint32_t)mode >= DEN_UI_ROOT_SLEEP_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_root_set_sleep(&router->root, mode);
    return DEN_OK;
}

den_err den_ui_router_set_sleep_minutes(den_ui_router *router,
                                        uint8_t minutes)
{
    den_ui_root_sleep mode;

    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((minutes == 15u) || (minutes == 45u))
    {
        minutes = (uint8_t)(minutes - 5u);
    }
    for (mode = DEN_UI_SLEEP_OFF; mode < DEN_UI_SLEEP_ALBUM; mode++)
    {
        if (10u * (uint32_t)mode == minutes)
        {
            break;
        }
    }
    if (mode == DEN_UI_SLEEP_ALBUM)
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_root_set_sleep(&router->root, mode);
    return DEN_OK;
}

void den_ui_router_clear_sleep(den_ui_router *router)
{
    if (router == NULL)
    {
        return;
    }
    router->root.sleep_active = (uint8_t)DEN_UI_SLEEP_OFF;
    router->root.sleep_cursor = (uint8_t)DEN_UI_SLEEP_OFF;
    router->root.sleep_first = 0u;
}

int den_ui_router_input(den_ui_router *router, den_ui_input_event event)
{
    if (router == NULL || (uint32_t)event >= DEN_UI_INPUT_COUNT)
    {
        return 0;
    }
    if (den_ui_router_is_game(router->active))
    {
        if (event == DEN_UI_INPUT_MENU && router->game_options == 0u
            && router->active != DEN_UI_SCREEN_GAME2048
            && router->active != DEN_UI_SCREEN_CHESS)
        {
            if (router->active == DEN_UI_SCREEN_SOLITAIRE
                && den_ui_solitaire_cancel_hold(&router->solitaire) != 0u)
            {
                return 1;
            }
            return den_ui_router_menu(router);
        }
        return den_ui_game_event(router, event);
    }
    switch (event)
    {
    case DEN_UI_INPUT_WHEEL_CCW:
        return den_ui_router_move(router, -1);
    case DEN_UI_INPUT_WHEEL_CW:
        return den_ui_router_move(router, 1);
    case DEN_UI_INPUT_CENTER:
        return den_ui_router_center(router);
    case DEN_UI_INPUT_MENU:
        return den_ui_router_menu(router);
    case DEN_UI_INPUT_MENU_HOLD:
    {
        int changed = router->active != DEN_UI_SCREEN_ROOT
                      || router->root.focus != DEN_UI_ROOT_FOCUS_NAV;
        den_ui_router_hold(router);
        return changed;
    }
    case DEN_UI_INPUT_PLAY_PAUSE:
        router->now_playing.playing = (uint8_t)!router->now_playing.playing;
        return 1;
    case DEN_UI_INPUT_PLAY_HOLD:
        if (router->active != DEN_UI_SCREEN_NOW_PLAYING
            && router->active != DEN_UI_SCREEN_CHARGING
            && router->active != DEN_UI_SCREEN_SYNC
            && router->active != DEN_UI_SCREEN_ERROR)
        {
            return den_ui_router_push_or_replace(router, DEN_UI_SCREEN_NOW_PLAYING);
        }
        return 0;
    default:
        return 0;
    }
}

den_err den_ui_router_handle_event(den_ui_router *router,
                                   den_ui_input_event event)
{
    if (router == NULL
        || (den_ui_router_is_game(router->active)
            && (uint32_t)event >= DEN_UI_INPUT_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }
    (void)den_ui_router_input(router, event);
    return DEN_OK;
}
