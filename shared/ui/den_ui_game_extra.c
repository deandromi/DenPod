/* den_ui_game_extra.c — the four post-Othello click-wheel games: input,
 * options, reset, rounds and the options overlay.
 *
 * Snake, Connect Four, Tetris and Cover Memory share one input shape (wheel,
 * Centre, Play, Centre-hold for options) and one options layout (Resume,
 * Restart, New game, Back to Extra's, a game-specific row, Animations, Game
 * history). Their wiring lives here so den_ui_game_rounds.c stays within its
 * line budget; the router dispatches here whenever one of the four is in
 * front.
 *
 * Short Menu pops cleanly (§4.6): the router's own menu path handles it
 * before this module is reached, exactly as for Solitaire, Minesweeper and
 * Othello. Centre held opens the options overlay here.
 *
 * No float and no divide: every option value is a table lookup or a byte
 * compare, and the round summary packs scores by shifting.
 */
#include "den_ui_game_extra.h"

#include "den_ui_router_stack.h"

/* --- identification ------------------------------------------------------ */

uint8_t den_ui_game_extra_active(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return (uint8_t)(router->active == DEN_UI_SCREEN_SNAKE
                     || router->active == DEN_UI_SCREEN_CONNECT4
                     || router->active == DEN_UI_SCREEN_TETRIS
                     || router->active == DEN_UI_SCREEN_MEMORY);
}

/* --- reset --------------------------------------------------------------- */

void den_ui_game_extra_reset(den_ui_router *router, int fresh)
{
    uint32_t seed;

    (void)fresh; /* every new_game draws from the game's own rng */
    switch (router->active)
    {
    case DEN_UI_SCREEN_SNAKE:
        seed = den_ui_game_rng_next(&router->snake.rng);
        den_ui_snake_new_game(&router->snake, seed);
        break;
    case DEN_UI_SCREEN_CONNECT4:
        seed = den_ui_game_rng_next(&router->connect4.rng);
        den_ui_connect4_new_game(&router->connect4, seed);
        break;
    case DEN_UI_SCREEN_TETRIS:
        seed = den_ui_game_rng_next(&router->tetris.rng);
        den_ui_tetris_new_game(&router->tetris, seed);
        break;
    case DEN_UI_SCREEN_MEMORY:
        seed = den_ui_game_rng_next(&router->memory.rng);
        den_ui_memory_new_game(&router->memory, seed);
        break;
    default:
        break;
    }
}

/* --- round summary ------------------------------------------------------- */

void den_ui_game_extra_summary(const den_ui_router *router, uint8_t row[6])
{
    uint32_t score = 0u;
    unsigned i;

    row[0] = 1u;
    row[1] = 0u;
    switch (router->active)
    {
    case DEN_UI_SCREEN_SNAKE:
        score = router->snake.score;
        row[1] = router->snake.over ? 2u : 0u;
        break;
    case DEN_UI_SCREEN_CONNECT4:
        score = router->connect4.moves;
        row[1] = router->connect4.result == DEN_UI_CONNECT4_P1_WIN ? 3u :
                 router->connect4.result == DEN_UI_CONNECT4_P2_WIN ? 4u :
                 router->connect4.result == DEN_UI_CONNECT4_DRAW ? 5u : 0u;
        break;
    case DEN_UI_SCREEN_TETRIS:
        score = router->tetris.score;
        row[1] = router->tetris.over ? 2u : 0u;
        break;
    case DEN_UI_SCREEN_MEMORY:
        score = router->memory.moves;
        row[1] = router->memory.won ? 1u : 0u;
        break;
    default:
        break;
    }
    for (i = 0u; i < 4u; i++)
    {
        row[2u + i] = (uint8_t)(score >> (i * 8u));
    }
}

/* --- option metadata ----------------------------------------------------- */

static const char *const extra_titles[4] = {
    "Snake", "Connect Four", "Tetris", "Cover Memory"
};

static const char *const connect4_levels[4] = {
    "2 Players", "Easy", "Medium", "Hard"
};

static const char *const memory_modes[2] = {
    "4x3 (12)", "4x4 (16)"
};

static const char *const snake_walls[2] = {
    "Classic", "Portal"
};

static unsigned extra_slot(const den_ui_router *router)
{
    return (unsigned)(router->active - DEN_UI_SCREEN_SNAKE);
}

/* The game-specific option name (option row index 4, the fifth row). */
static const char *extra_option5_name(const den_ui_router *router)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_SNAKE:    return "Walls";
    case DEN_UI_SCREEN_CONNECT4: return "Opponent";
    case DEN_UI_SCREEN_TETRIS:   return "Ghost";
    case DEN_UI_SCREEN_MEMORY:   return "Board";
    default:                     return "Animations";
    }
}

/* The game-specific option value (option row index 4). */
static const char *extra_option5_value(const den_ui_router *router)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_SNAKE:
        return snake_walls[router->snake.wrap_walls & 1u];
    case DEN_UI_SCREEN_CONNECT4:
    {
        uint8_t o = router->connect4.opponent;
        return connect4_levels[o <= (uint8_t)DEN_UI_CONNECT4_HARD ? o : 0u];
    }
    case DEN_UI_SCREEN_TETRIS:
        return router->tetris.ghost ? "On" : "Off";
    case DEN_UI_SCREEN_MEMORY:
        return memory_modes[router->memory.mode & 1u];
    default:
        return "On";
    }
}

/* The still flag of the active new game (option row index 5, Animations). */
static uint8_t extra_still(const den_ui_router *router)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_SNAKE:    return router->snake.still;
    case DEN_UI_SCREEN_CONNECT4: return router->connect4.still;
    case DEN_UI_SCREEN_TETRIS:   return router->tetris.still;
    case DEN_UI_SCREEN_MEMORY:   return router->memory.still;
    default:                     return 0u;
    }
}

/* Apply the game-specific option (row index 4) or the Animations toggle
 * (row index 5). */
static void extra_option_apply(den_ui_router *router, uint32_t row_index)
{
    if (row_index == 4u)
    {
        switch (router->active)
        {
        case DEN_UI_SCREEN_SNAKE:
            (void)den_ui_snake_set_wrap(&router->snake,
                (uint8_t)(router->snake.wrap_walls ^ 1u));
            break;
        case DEN_UI_SCREEN_CONNECT4:
        {
            uint8_t o = (uint8_t)(router->connect4.opponent + 1u);
            if (o > (uint8_t)DEN_UI_CONNECT4_HARD) o = 0u;
            (void)den_ui_connect4_set_opponent(&router->connect4, o);
            break;
        }
        case DEN_UI_SCREEN_TETRIS:
            (void)den_ui_tetris_set_ghost(&router->tetris,
                (uint8_t)(router->tetris.ghost ^ 1u));
            break;
        case DEN_UI_SCREEN_MEMORY:
            (void)den_ui_memory_set_mode(&router->memory,
                (uint8_t)(router->memory.mode ^ 1u));
            break;
        default:
            break;
        }
    }
    else
    {
        switch (router->active)
        {
        case DEN_UI_SCREEN_SNAKE:    router->snake.still ^= 1u; break;
        case DEN_UI_SCREEN_CONNECT4: router->connect4.still ^= 1u; break;
        case DEN_UI_SCREEN_TETRIS:   router->tetris.still ^= 1u; break;
        case DEN_UI_SCREEN_MEMORY:   router->memory.still ^= 1u; break;
        default: break;
        }
    }
}

/* --- motion reset (Centre held opens the overlay) ------------------------ */

static void extra_motion_reset(den_ui_router *router)
{
    router->snake.motion = 0u;
    router->connect4.motion = 0u;
    router->tetris.motion = 0u;
    router->memory.motion = 0u;
}

/* --- game input (wheel, Centre, Play) ------------------------------------- */

static int extra_game_input(den_ui_router *router, den_ui_input_event event,
                            int delta)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_SNAKE:
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_snake_press_center(&router->snake);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_snake_press_play(&router->snake);
            return 1;
        }
        if (delta)
        {
            den_ui_snake_wheel(&router->snake, delta);
            return 1;
        }
        break;
    case DEN_UI_SCREEN_CONNECT4:
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_connect4_press_center(&router->connect4);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_connect4_press_play(&router->connect4);
            return 1;
        }
        if (delta)
        {
            den_ui_connect4_wheel(&router->connect4, delta);
            return 1;
        }
        break;
    case DEN_UI_SCREEN_TETRIS:
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_tetris_press_center(&router->tetris);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_tetris_press_play(&router->tetris);
            return 1;
        }
        if (delta)
        {
            den_ui_tetris_wheel(&router->tetris, delta);
            return 1;
        }
        break;
    case DEN_UI_SCREEN_MEMORY:
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_memory_press_center(&router->memory);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_memory_press_play(&router->memory);
            return 1;
        }
        if (delta)
        {
            den_ui_memory_wheel(&router->memory, delta);
            return 1;
        }
        break;
    default:
        break;
    }
    return 0;
}

/* --- archiving (shared shape with den_ui_game_rounds.c) ------------------- */

static void extra_archive_round(den_ui_router *router, int restart)
{
    unsigned game = (unsigned)(router->active - DEN_UI_SCREEN_GAME2048);
    uint8_t (*rows)[6] = router->rounds[game];
    unsigned i;
    unsigned j;

    for (i = 4u; i != 0u; i--)
    {
        for (j = 0u; j < 6u; j++)
        {
            rows[i][j] = rows[i - 1u][j];
        }
    }
    for (j = 0u; j < 3u; j++)
    {
        for (unsigned k = 0u; k < 3u; k++)
        {
            for (i = 4u; i != 0u; i--)
            {
                router->replay[game][i][j][k] =
                    router->replay[game][i - 1u][j][k];
            }
            router->replay[game][0][j][k] = router->recent[game][j][k];
            router->recent[game][j][k] = 0u;
        }
    }
    den_ui_game_extra_summary(router, rows[0]);
    rows[0][0] = restart ? 2u : 1u;
    router->rounds_dirty = 1u;
}

/* --- the event entry point ------------------------------------------------ */

int den_ui_game_extra_event(den_ui_router *router, den_ui_input_event event)
{
    uint8_t *row = &router->game_options;
    int delta = (event == DEN_UI_INPUT_DOWN) - (event == DEN_UI_INPUT_UP);

    if (!den_ui_game_extra_active(router))
    {
        return 0;
    }
    if (event == DEN_UI_INPUT_MENU_HOLD)
    {
        router->history_open = 0u;
        *row = router->confirm_restart = 0u;
        extra_motion_reset(router);
        den_ui_router_hold(router);
        return 1;
    }
    if (*row && router->history_open)
    {
        uint8_t previous = router->history_index;

        if (event == DEN_UI_INPUT_MENU || event == DEN_UI_INPUT_CENTER)
        {
            router->history_open = 0u;
        }
        else if (delta < 0 && router->history_index)
        {
            router->history_index--;
        }
        else if (delta > 0 && router->history_index < 4u
                 && router->rounds[router->active - DEN_UI_SCREEN_GAME2048]
                                 [router->history_index + 1u][0])
        {
            router->history_index++;
        }
        return !router->history_open || router->history_index != previous;
    }
    if (*row)
    {
        uint8_t previous = *row;
        uint8_t confirming = router->confirm_restart;

        if (event != DEN_UI_INPUT_CENTER)
        {
            router->confirm_restart = 0u;
        }
        if (event == DEN_UI_INPUT_MENU)
        {
            *row = 0u;
        }
        else if (delta > 0 && *row < 7u)
        {
            (*row)++;
        }
        else if (delta < 0 && *row > 1u)
        {
            (*row)--;
        }
        else if (event == DEN_UI_INPUT_CENTER)
        {
            if (*row == 7u)
            {
                router->history_index = 0u;
                router->history_open = 1u;
                return 1;
            }
            switch (*row)
            {
            case 2:
            case 3:
                if (!router->confirm_restart)
                {
                    router->confirm_restart = 1u;
                    return 1;
                }
                extra_archive_round(router, *row == 3u);
                den_ui_game_extra_reset(router, *row == 3u);
                router->confirm_restart = 0u;
                break;
            case 4:
                den_ui_router_pop(router);
                break;
            case 5:
                extra_option_apply(router, 4u);
                return 1;
            case 6:
                extra_option_apply(router, 5u);
                return 1;
            default:
                break;
            }
            *row = 0u;
            return 1;
        }
        return *row != previous || router->confirm_restart != confirming;
    }
    if (event == DEN_UI_INPUT_CENTER_HOLD)
    {
        extra_motion_reset(router);
        *row = 1u;
        return 1;
    }
    return extra_game_input(router, event, delta);
}

/* --- the options overlay -------------------------------------------------- */

static den_err extra_draw_history(den_ui_frame *frame,
                                  const den_ui_router *router)
{
    static const char *const results[] = {
        "", "Won", "Game over", "White wins", "Black wins", "Draw", "Finished"
    };
    uint8_t current[6];
    unsigned game = (unsigned)(router->active - DEN_UI_SCREEN_GAME2048);
    unsigned i;

    den_ui_game_extra_summary(router, current);
    den_ui_albums_draw_header(frame, extra_titles[extra_slot(router)],
                              "History", DEN_UI_ROOM_QUIET);
    for (i = 0u; i < 6u; i++)
    {
        const uint8_t *row = i ? router->rounds[game][i - 1u] : current;
        char value[12];
        int16_t y = (int16_t)(57 + ((int)i * 27)
                             + den_ui_arrival_y(&frame->motion, i));
        const char *result;
        uint32_t score;

        if (row[0] && i == router->history_index + 1u)
        {
            (void)den_ui_fill(frame, (den_ui_rect){
                0u, (uint16_t)(y - 14 + frame->motion.dy), 3u, 18u
            }, DEN_UI_ACCENT);
        }
        if (!row[0])
        {
            break;
        }
        result = row[1] && row[1] < 7u ? results[row[1]] :
            !i ? "Current" : row[0] == 2u ? "Restarted" : "Replaced";
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12, y, result,
                               i == router->history_index + 1u
                               ? DEN_UI_ACCENT : DEN_UI_INK);
        score = row[2] | ((uint32_t)row[3] << 8)
            | ((uint32_t)row[4] << 16) | ((uint32_t)row[5] << 24);
        den_ui_games_fmt_u32(value, sizeof value, score);
        (void)den_ui_type_draw(frame, DEN_UI_META, 169, y,
            router->active == DEN_UI_SCREEN_MEMORY ? "Moves" : "Score",
            DEN_UI_MUTED);
        (void)den_ui_type_draw(frame, DEN_UI_INFO,
            (uint16_t)(308u - den_ui_type_width(DEN_UI_INFO, value)),
            y, value, DEN_UI_INK);
    }
    (void)den_ui_hairline(frame, 12u, 68u, 296u);
    if (i == 1u)
    {
        den_ui_type_draw_centered(frame, DEN_UI_INFO, 130,
                                  "No previous rounds", DEN_UI_MUTED);
    }
    den_ui_type_draw_centered(frame, DEN_UI_META, 228,
                              "Latest first   ·   Menu returns", DEN_UI_MUTED);
    return DEN_OK;
}

den_err den_ui_game_extra_options_draw(den_ui_frame *frame,
                                       const den_ui_router *router)
{
    static const char *const names[7] = {
        "Resume", "Restart", "New game", "Back to Extra's",
        NULL, "Animations", "Game history"
    };
    uint32_t i;

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    if (router->history_open)
    {
        return extra_draw_history(frame, router);
    }
    den_ui_albums_draw_header(frame, extra_titles[extra_slot(router)],
                              "Options", DEN_UI_ROOM_QUIET);
    for (i = 0u; i < 7u; i++)
    {
        uint16_t y = (uint16_t)(53 + 25 * (int)i
                               + den_ui_arrival_y(&frame->motion, i));
        int selected = router->game_options == i + 1u;
        const char *name = i == 4u ? extra_option5_name(router) : names[i];

        if (selected)
        {
            den_ui_rect mark = {
                0u, (uint16_t)(y - 14 + frame->motion.dy), 3u, 18u
            };
            (void)den_ui_fill(frame, mark, DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12, (int16_t)y, name,
            selected ? DEN_UI_ACCENT : DEN_UI_INK);
        if (i == 4u || i == 5u)
        {
            const char *value = i == 4u ? extra_option5_value(router)
                : extra_still(router) ? "Off" : "On";
            (void)den_ui_type_draw(frame, DEN_UI_INFO,
                (uint16_t)(308u - den_ui_type_width(DEN_UI_INFO, value)),
                (int16_t)y, value, DEN_UI_MUTED);
        }
    }
    den_ui_type_draw_centered(frame, DEN_UI_META, 228,
        router->confirm_restart ? "Centre confirms   ·   Menu cancels" :
        "Wheel chooses   ·   Centre selects", DEN_UI_MUTED);
    return DEN_OK;
}
