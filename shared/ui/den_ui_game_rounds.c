/* den_ui_game_rounds.c — game input, options, archived rounds and replay. */
#include "den_ui_game_rounds.h"
#include "den_ui_game_extra.h"
#include "den_ui_router_stack.h"

uint8_t den_ui_router_is_game(den_ui_screen screen)
{
    return (uint8_t)(screen >= DEN_UI_SCREEN_GAME2048
                     && screen <= DEN_UI_SCREEN_MEMORY);
}

den_err den_ui_router_seed_games(den_ui_router *router, uint32_t seed)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_game2048_new_game(&router->game2048, seed);
    den_ui_sudoku_new_game(&router->sudoku, seed);
    den_ui_solitaire_new_game(&router->solitaire, seed);
    den_ui_minesweeper_new_game(&router->minesweeper, seed);
    den_ui_othello_new_game(&router->othello, seed);
    den_ui_snake_new_game(&router->snake, seed);
    den_ui_connect4_new_game(&router->connect4, seed);
    den_ui_tetris_new_game(&router->tetris, seed);
    den_ui_memory_new_game(&router->memory, seed);
    return DEN_OK;
}

static void den_ui_game_reset(den_ui_router *router, int fresh)
{
    if (router->active == DEN_UI_SCREEN_GAME2048)
    {
        den_ui_game2048 *game = &router->game2048;
        den_ui_game2048_new_game(game, fresh ? den_ui_game_rng_next(&game->rng)
                                             : game->opening_seed);
    }
    else if (router->active == DEN_UI_SCREEN_SUDOKU)
    {
        den_ui_sudoku_new_game(&router->sudoku,
                              (uint32_t)router->sudoku.puzzle + (fresh ? 1u : 0u));
    }
    else if (router->active == DEN_UI_SCREEN_CHESS)
    {
        den_ui_chess_reset(&router->chess);
    }
    else if (router->active == DEN_UI_SCREEN_SOLITAIRE)
    {
        den_ui_solitaire *game = &router->solitaire;
        den_ui_solitaire_new_game(game, fresh ? den_ui_game_rng_next(&game->rng)
                                              : den_ui_game_rng_next(&game->rng));
    }
    else if (router->active == DEN_UI_SCREEN_MINESWEEPER)
    {
        den_ui_minesweeper *game = &router->minesweeper;
        den_ui_minesweeper_new_game(game, den_ui_game_rng_next(&game->rng));
    }
    else if (router->active == DEN_UI_SCREEN_OTHELLO)
    {
        den_ui_othello *game = &router->othello;
        den_ui_othello_new_game(game, den_ui_game_rng_next(&game->rng));
    }
    else
    {
        int timeline = router->active == DEN_UI_SCREEN_TIMELINE;
        den_ui_music_reset(&router->quiz[timeline], timeline, fresh);
    }
}

static void den_ui_game_round_summary(const den_ui_router *router, uint8_t row[6])
{
    unsigned i;
    uint32_t score = 0u;

    row[0] = 1u;
    row[1] = 0u;
    if (router->active == DEN_UI_SCREEN_GAME2048)
    {
        score = router->game2048.score;
        row[1] = router->game2048.won ? 1u :
                 router->game2048.over ? 2u : 0u;
    }
    else if (router->active == DEN_UI_SCREEN_SUDOKU)
    {
        score = router->sudoku.puzzle + 1u;
        row[1] = router->sudoku.solved;
    }
    else if (router->active == DEN_UI_SCREEN_CHESS)
    {
        row[1] = router->chess.result == 1u
            ? (router->chess.pos.side ? 3u : 4u) :
            router->chess.result ? 5u : 0u;
    }
    else if (router->active == DEN_UI_SCREEN_SOLITAIRE)
    {
        uint32_t f;
        for (f = 0u; f < DEN_UI_SOLITAIRE_FOUNDATIONS; f++)
            score += router->solitaire.foundation[f];
        row[1] = router->solitaire.won ? 1u : 0u;
    }
    else if (router->active == DEN_UI_SCREEN_MINESWEEPER)
    {
        score = router->minesweeper.moves;
        row[1] = router->minesweeper.won ? 1u :
                 router->minesweeper.lost ? 2u : 0u;
    }
    else if (router->active == DEN_UI_SCREEN_OTHELLO)
    {
        uint32_t k;
        for (k = 0u; k < DEN_UI_OTHELLO_CELLS; k++)
            if (router->othello.board[k] == 1u) score++;
        row[1] = router->othello.over
            ? (router->othello.winner == 1u ? 4u :
               router->othello.winner == 2u ? 3u : 5u)
            : 0u;
    }
    else
    {
        const den_quiz_save *save =
            &router->quiz[router->active == DEN_UI_SCREEN_TIMELINE].save;
        score = save->score;
        row[1] = save->stage == DEN_QUIZ_COMPLETE ? 6u : 0u;
    }
    for (i = 0u; i < 4u; i++)
    {
        row[2 + i] = (uint8_t)(score >> (i * 8u));
    }
}

static void den_ui_game_remember_action(den_ui_router *router, uint8_t from,
                                        uint8_t to, uint8_t value)
{
    uint8_t (*actions)[3] =
        router->recent[router->active - DEN_UI_SCREEN_GAME2048];
    unsigned k;

    for (k = 0u; k < 3u; k++)
    {
        actions[0][k] = actions[1][k];
        actions[1][k] = actions[2][k];
    }
    actions[2][0] = (uint8_t)(from + 1u);
    actions[2][1] = to;
    actions[2][2] = value;
}

int den_ui_router_chess_tick(den_ui_router *router)
{
    if (!den_ui_chess_tick(&router->chess))
    {
        return 0;
    }
    if (router->chess.last_to < 64u)
    {
        den_ui_game_remember_action(router, router->chess.last_from,
                                    router->chess.last_to,
                                    (uint8_t)router->chess.pos.board[router->chess.last_to]);
    }
    return 1;
}

static void den_ui_game_archive_round(den_ui_router *router, int restart)
{
    uint8_t (*rows)[6] =
        router->rounds[router->active - DEN_UI_SCREEN_GAME2048];
    unsigned game = (unsigned)router->active - DEN_UI_SCREEN_GAME2048;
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
                router->replay[game][i][j][k] = router->replay[game][i - 1u][j][k];
            }
            router->replay[game][0][j][k] = router->recent[game][j][k];
            router->recent[game][j][k] = 0u;
        }
    }
    den_ui_game_round_summary(router, rows[0]);
    rows[0][0] = restart ? 2u : 1u;
    router->rounds_dirty = 1u;
}

static den_err den_ui_game_draw_history(den_ui_frame *frame,
                                        const den_ui_router *router,
                                        const char *name)
{
    static const char *const results[] = {
        "", "Won", "Game over", "White wins", "Black wins", "Draw", "Finished"
    };
    uint8_t current[6];
    unsigned i;

    den_ui_game_round_summary(router, current);
    den_ui_albums_draw_header(frame, name, "History", DEN_UI_ROOM_QUIET);
    for (i = 0u; i < 6u; i++)
    {
        const uint8_t *row = i
            ? router->rounds[router->active - DEN_UI_SCREEN_GAME2048][i - 1u]
            : current;
        char value[12];
        int16_t y = (int16_t)(57 + ((int)i * 27)
                             + den_ui_arrival_y(&frame->motion, i));
        const char *result;

        if (row[0] && i == router->history_index + 1u)
        {
            (void)den_ui_fill(frame, (den_ui_rect){
                0u, (uint16_t)(y - 14 + frame->motion.dy), 3u, 18u
            }, DEN_UI_ACCENT);
        }
        result = row[1] && row[1] < 7u ? results[row[1]] :
            !i ? "Current" : row[0] == 2u ? "Restarted" : "Replaced";
        if (!row[0])
        {
            break;
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12, y, result,
                               i == router->history_index + 1u
                               ? DEN_UI_ACCENT : DEN_UI_INK);
        if (router->active != DEN_UI_SCREEN_CHESS)
        {
            uint32_t score = row[2] | ((uint32_t)row[3] << 8)
                | ((uint32_t)row[4] << 16) | ((uint32_t)row[5] << 24);
            den_ui_games_fmt_u32(value, sizeof value, score);
            (void)den_ui_type_draw(frame, DEN_UI_META, 169, y,
                router->active == DEN_UI_SCREEN_SUDOKU ? "Puzzle" : "Score",
                DEN_UI_MUTED);
            (void)den_ui_type_draw(frame, DEN_UI_INFO,
                (uint16_t)(308u - den_ui_type_width(DEN_UI_INFO, value)),
                y, value, DEN_UI_INK);
        }
    }
    (void)den_ui_hairline(frame, 12u, 68u, 296u);
    if (i == 1u)
    {
        den_ui_type_draw_centered(frame, DEN_UI_INFO, 130,
                                  "No previous rounds", DEN_UI_MUTED);
    }
    {
        const uint8_t (*moves)[3] =
            router->replay[router->active - DEN_UI_SCREEN_GAME2048][router->history_index];
        if (moves[2][0]
            && !(router->active == DEN_UI_SCREEN_GAME2048 && router->game2048.still)
            && !(router->active == DEN_UI_SCREEN_SUDOKU && router->sudoku.still))
        {
            unsigned first = moves[0][0] ? 0u : moves[1][0] ? 1u : 2u;
            unsigned clock = (frame->motion.sampled - frame->motion.pulse) / 1024u;
            unsigned step = first == 0u ? (clock >> 10) % 3u :
                first == 1u ? 1u + ((clock >> 10) & 1u) : 2u;
            unsigned a = moves[step][0] - 1u;
            unsigned b = moves[step][1];
            unsigned t = den_ui_ease(clock & 1023u, 720u);
            unsigned cols = router->active == DEN_UI_SCREEN_CHESS ? 8u :
                router->active == DEN_UI_SCREEN_SUDOKU ? 9u : 4u;

            (void)den_ui_type_draw(frame, DEN_UI_META, 12, 228,
                                   "Round replay", DEN_UI_MUTED);
            {
                unsigned cells = cols == 4u && router->active != DEN_UI_SCREEN_GAME2048
                    ? 4u : cols * cols;
                if (a < cells && b < cells)
                {
                    int ax = 0;
                    int bx = 0;
                    int x;
                    int y;
                    unsigned rows;
                    int left;
                    int top;

                    while (a >= cols)
                    {
                        a -= cols;
                        ax++;
                    }
                    while (b >= cols)
                    {
                        b -= cols;
                        bx++;
                    }
                    x = den_ui_between((int)a * 5, (int)b * 5, t);
                    y = den_ui_between(ax * 4, bx * 4, t);
                    rows = cols == 4u && router->active != DEN_UI_SCREEN_GAME2048
                        ? 1u : cols;
                    left = 159 - (int)(cols * 5u) / 2;
                    top = 220 - (int)(rows * 4u) / 2;
                    for (unsigned j = 0u; j < rows; j++)
                    {
                        for (unsigned k = 0u; k < cols; k++)
                        {
                            (void)den_ui_fill(frame, (den_ui_rect){
                                (uint16_t)(left + (int)k * 5),
                                (uint16_t)(top + (int)j * 4), 4u, 3u
                            }, DEN_UI_HAIRLINE_ROLE);
                        }
                    }
                    (void)den_ui_fill(frame, (den_ui_rect){
                        (uint16_t)(left + x), (uint16_t)(top + y), 4u, 3u
                    }, DEN_UI_ACCENT);
                    if (router->active == DEN_UI_SCREEN_NEEDLE
                        || router->active == DEN_UI_SCREEN_TIMELINE)
                    {
                        (void)den_ui_type_draw(frame, DEN_UI_META, 183, 224,
                            moves[step][2] ? "Right" : "Miss", DEN_UI_INK);
                        den_ui_fade(frame, (den_ui_rect){ 183u, 208u, 46u, 24u }, t);
                    }
                    if (router->active == DEN_UI_SCREEN_SUDOKU)
                    {
                        char digit[2] = {
                            (char)('0' + (moves[step][2] <= 9u ? moves[step][2] : 0u)), 0
                        };
                        (void)den_ui_type_draw(frame, DEN_UI_NAME, 190, 228,
                                               digit[0] == '0' ? "-" : digit,
                                               DEN_UI_ACCENT);
                        den_ui_fade(frame, (den_ui_rect){ 190u, 210u, 20u, 22u }, t);
                    }
                }
            }
            (void)den_ui_type_draw(frame, DEN_UI_META, 230, 228,
                                   "Menu returns", DEN_UI_MUTED);
        }
        else
        {
            den_ui_type_draw_centered(frame, DEN_UI_META, 228,
                                      "Latest first   ·   Menu returns", DEN_UI_MUTED);
        }
    }
    return DEN_OK;
}

static uint8_t den_ui_game_option_count(const den_ui_router *router)
{
    return (router->active == DEN_UI_SCREEN_NEEDLE
            || router->active == DEN_UI_SCREEN_TIMELINE) ? 5u : 7u;
}
int den_ui_game_event(den_ui_router *router, den_ui_input_event event)
{
    int sudoku;
    int chess;
    int tiles;
    int solitaire;
    int minesweeper;
    int othello;
    int wheel_game;
    den_ui_chess *chess_state;
    den_ui_music_game *quiz;
    uint8_t *row;
    int delta;

    if (den_ui_game_extra_active(router))
    {
        return den_ui_game_extra_event(router, event);
    }
    sudoku = router->active == DEN_UI_SCREEN_SUDOKU;
    chess = router->active == DEN_UI_SCREEN_CHESS;
    tiles = router->active == DEN_UI_SCREEN_GAME2048;
    solitaire = router->active == DEN_UI_SCREEN_SOLITAIRE;
    minesweeper = router->active == DEN_UI_SCREEN_MINESWEEPER;
    othello = router->active == DEN_UI_SCREEN_OTHELLO;
    wheel_game = solitaire || minesweeper || othello;
    chess_state = &router->chess;
    quiz = &router->quiz[router->active == DEN_UI_SCREEN_TIMELINE];
    row = &router->game_options;
    delta = (event == DEN_UI_INPUT_DOWN) - (event == DEN_UI_INPUT_UP);

    if (event == DEN_UI_INPUT_MENU_HOLD)
    {
        router->history_open = 0u;
        *row = router->confirm_restart = 0u;
        den_ui_router_hold(router);
        return 1;
    }
    if (*row && router->history_open)
    {
        uint8_t previous;
        if (chess && (event == DEN_UI_INPUT_PREV || event == DEN_UI_INPUT_NEXT))
        {
            delta = event == DEN_UI_INPUT_NEXT ? 1 : -1;
        }
        previous = router->history_index;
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

        if (chess && (event == DEN_UI_INPUT_PREV || event == DEN_UI_INPUT_NEXT))
        {
            delta = event == DEN_UI_INPUT_NEXT ? 1 : -1;
        }
        if (event != DEN_UI_INPUT_CENTER)
        {
            router->confirm_restart = 0u;
        }
        if (event == DEN_UI_INPUT_MENU)
        {
            *row = 0u;
        }
        else if (delta > 0 && *row < den_ui_game_option_count(router))
        {
            (*row)++;
        }
        else if (delta < 0 && *row > 1u)
        {
            (*row)--;
        }
        else if (event == DEN_UI_INPUT_CENTER)
        {
            if (*row == den_ui_game_option_count(router))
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
                den_ui_game_archive_round(router, *row == 2u);
                den_ui_game_reset(router, *row == 3u);
                router->confirm_restart = 0u;
                break;
            case 4:
                if (sudoku)
                {
                    (void)den_ui_sudoku_cancel_edit(&router->sudoku);
                }
                if (chess)
                {
                    chess_state->from = 64u;
                    chess_state->promotion = 0u;
                }
                if (solitaire)
                {
                    (void)den_ui_solitaire_cancel_hold(&router->solitaire);
                }
                den_ui_router_pop(router);
                break;
            case 5:
                if (sudoku)
                {
                    router->sudoku.still ^= 1u;
                }
                else if (chess)
                {
                    chess_state->pos.mode = chess_state->pos.mode == 2u
                        ? 0u : (uint8_t)(chess_state->pos.mode + 1u);
                    chess_state->from = 64u;
                    chess_state->promotion = chess_state->scan = 0u;
                    chess_state->best = -100000;
                    chess_state->dirty = 1u;
                }
                else if (solitaire)
                {
                    router->solitaire.draw_three ^= 1u;
                }
                else if (minesweeper)
                {
                    uint8_t d = (uint8_t)(router->minesweeper.difficulty + 1u);
                    if (d >= DEN_UI_MINES_DIFFICULTIES) d = 0u;
                    (void)den_ui_minesweeper_set_difficulty(&router->minesweeper, d);
                }
                else if (othello)
                {
                    uint8_t o = (uint8_t)(router->othello.opponent + 1u);
                    if (o > (uint8_t)DEN_UI_OTHELLO_HARD) o = 0u;
                    (void)den_ui_othello_set_opponent(&router->othello, o);
                }
                else
                {
                    router->game2048.still ^= 1u;
                }
                return 1;
            case 6:
                if (sudoku)
                {
                    router->sudoku.hide_conflicts ^= 1u;
                }
                else if (chess)
                {
                    chess_state->hints ^= 1u;
                    chess_state->dirty = 1u;
                }
                else if (solitaire)
                {
                    router->solitaire.still ^= 1u;
                }
                else if (minesweeper)
                {
                    router->minesweeper.still ^= 1u;
                }
                else if (othello)
                {
                    router->othello.still ^= 1u;
                }
                else
                {
                    router->game2048.monochrome ^= 1u;
                }
                return 1;
            default:
                break;
            }
            *row = 0u;
            return 1;
        }
        return *row != previous || router->confirm_restart != confirming;
    }
    if (event == DEN_UI_INPUT_CENTER_HOLD
        || (!tiles && !chess && !wheel_game && event == DEN_UI_INPUT_PLAY_PAUSE)
        || (event == DEN_UI_INPUT_CENTER
            && ((tiles && (!router->game2048.won || router->game2048.over))
                || (sudoku && router->sudoku.solved)
                || (chess && chess_state->result)
                || (!tiles && !chess && !sudoku && !wheel_game
                    && quiz->save.stage == DEN_QUIZ_COMPLETE))))
    {
        router->game2048.motion = router->sudoku.motion = 0u;
        router->solitaire.motion = router->minesweeper.motion =
            router->othello.motion = 0u;
        *row = 1u;
        return 1;
    }
    if (tiles)
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_game2048_press_center(&router->game2048);
            return 1;
        }
        if (!router->game2048.won)
        {
            den_ui_2048_dir direction;
            switch (event)
            {
            case DEN_UI_INPUT_MENU:
                direction = DEN_UI_2048_UP;
                break;
            case DEN_UI_INPUT_PLAY_PAUSE:
                direction = DEN_UI_2048_DOWN;
                break;
            case DEN_UI_INPUT_PREV:
                direction = DEN_UI_2048_LEFT;
                break;
            case DEN_UI_INPUT_NEXT:
                direction = DEN_UI_2048_RIGHT;
                break;
            default:
                return 0;
            }
            if (!den_ui_game2048_move(&router->game2048, direction))
            {
                return 0;
            }
            for (uint8_t k = 0u; k < 16u; k++)
            {
                if (router->game2048.before[k]
                    && router->game2048.target[k] != k)
                {
                    den_ui_game_remember_action(router, k,
                                                router->game2048.target[k],
                                                router->game2048.before[k]);
                    break;
                }
            }
            return 1;
        }
    }
    else if (chess)
    {
        uint8_t cursor = chess_state->cursor;
        uint8_t from = chess_state->from;
        uint8_t promotion = chess_state->promotion;
        uint8_t side = chess_state->pos.side;

        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_chess_choose(chess_state);
            if (side != chess_state->pos.side && chess_state->last_to < 64u)
            {
                den_ui_game_remember_action(router, chess_state->last_from,
                    chess_state->last_to,
                    (uint8_t)chess_state->pos.board[chess_state->last_to]);
            }
        }
        else if (event == DEN_UI_INPUT_MENU || event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_chess_step(chess_state, 0,
                              event == DEN_UI_INPUT_MENU ? -1 : 1);
        }
        else if (event == DEN_UI_INPUT_PREV || event == DEN_UI_INPUT_NEXT)
        {
            den_ui_chess_step(chess_state,
                              event == DEN_UI_INPUT_PREV ? -1 : 1, 0);
        }
        return chess_state->cursor != cursor || chess_state->from != from
               || chess_state->promotion != promotion
               || chess_state->pos.side != side;
    }
    else if (sudoku)
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            uint8_t at = router->sudoku.cursor;
            uint8_t writing = router->sudoku.editing;
            den_ui_sudoku_press_center(&router->sudoku);
            if (writing && at < 81u)
            {
                den_ui_game_remember_action(router, at, at,
                                            router->sudoku.entries[at]);
            }
            return router->sudoku.editing != writing;
        }
        if (delta)
        {
            den_ui_sudoku_wheel(&router->sudoku, delta);
            return 1;
        }
    }
    else if (solitaire)
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_solitaire_press_center(&router->solitaire);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_solitaire_press_play(&router->solitaire);
            return 1;
        }
        if (delta)
        {
            den_ui_solitaire_wheel(&router->solitaire, delta);
            return 1;
        }
    }
    else if (minesweeper)
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_minesweeper_press_center(&router->minesweeper);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_minesweeper_press_play(&router->minesweeper);
            return 1;
        }
        if (delta)
        {
            den_ui_minesweeper_wheel(&router->minesweeper, delta);
            return 1;
        }
    }
    else if (othello)
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            den_ui_othello_press_center(&router->othello);
            return 1;
        }
        if (event == DEN_UI_INPUT_PLAY_PAUSE)
        {
            den_ui_othello_press_play(&router->othello);
            return 1;
        }
        if (delta)
        {
            den_ui_othello_wheel(&router->othello, delta);
            return 1;
        }
    }
    else
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            uint8_t choice = quiz->save.selected;
            uint8_t stage = quiz->save.stage;
            den_ui_music_choose(quiz);
            if (stage == DEN_QUIZ_READY)
            {
                den_ui_game_remember_action(router, choice, choice, quiz->correct);
            }
            return quiz->save.stage != stage;
        }
        if (delta)
        {
            uint8_t selected = quiz->save.selected;
            den_ui_music_turn(quiz, delta);
            return quiz->save.selected != selected;
        }
        if (event == DEN_UI_INPUT_NEXT && !quiz->save.timeline
            && quiz->save.stage == DEN_QUIZ_READY)
        {
            quiz->request = 1u;
        }
    }
    return 0;
}

den_err den_ui_game_options_draw(den_ui_frame *frame,
                                 const den_ui_router *router)
{
    if (den_ui_game_extra_active(router))
    {
        return den_ui_game_extra_options_draw(frame, router);
    }
    {
    static const char *const titles[] = {
        "2048", "Sudoku", "Needle Drop", "Chess", "Music Timeline",
        "Solitaire", "Minesweeper", "Othello"
    };
    static const char *const modes[] = { "Two players", "Easy", "Normal" };
    static const char *const mine_levels[] = { "Easy", "Medium", "Hard" };
    static const char *const othello_levels[] = {
        "2 Players", "Easy", "Medium", "Hard"
    };
    int sudoku = router->active == DEN_UI_SCREEN_SUDOKU;
    int chess = router->active == DEN_UI_SCREEN_CHESS;
    int solitaire = router->active == DEN_UI_SCREEN_SOLITAIRE;
    int minesweeper = router->active == DEN_UI_SCREEN_MINESWEEPER;
    int othello = router->active == DEN_UI_SCREEN_OTHELLO;
    int wheel_game = solitaire || minesweeper || othello;
    const char *names[] = {
        "Resume", "Restart", "New game", "Back to Extra's",
        chess ? "Opponent"
            : solitaire ? "Draw mode"
            : minesweeper ? "Difficulty"
            : othello ? "Opponent"
            : "Animations",
        chess ? "Legal moves"
            : sudoku ? "Show conflicts"
            : wheel_game ? "Animations"
            : "Accent tiles"
    };
    uint32_t i;

    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    if (router->history_open)
    {
        return den_ui_game_draw_history(
            frame, router, titles[router->active - DEN_UI_SCREEN_GAME2048]);
    }
    den_ui_albums_draw_header(frame,
        titles[router->active - DEN_UI_SCREEN_GAME2048], "Options",
        DEN_UI_ROOM_QUIET);
    for (i = 0u; i < den_ui_game_option_count(router); i++)
    {
        uint16_t y = (uint16_t)(53 + 25 * (int)i
                               + den_ui_arrival_y(&frame->motion, i));
        int selected = router->game_options == i + 1u;

        if (selected)
        {
            den_ui_rect mark = {
                0u, (uint16_t)(y - 14 + frame->motion.dy), 3u, 18u
            };
            (void)den_ui_fill(frame, mark, DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12, (int16_t)y,
            i + 1u == den_ui_game_option_count(router) ? "Game history" : names[i],
            selected ? DEN_UI_ACCENT : DEN_UI_INK);
        if (i >= 4u && i + 1u < den_ui_game_option_count(router))
        {
            const char *value = "On";
            int off = 0;
            if (i == 4u)
            {
                if (solitaire)
                {
                    value = router->solitaire.draw_three ? "Draw 3" : "Draw 1";
                    off = 0;
                }
                else if (minesweeper)
                {
                    uint8_t d = router->minesweeper.difficulty;
                    value = d < DEN_UI_MINES_DIFFICULTIES
                        ? mine_levels[d] : mine_levels[0];
                    off = 0;
                }
                else if (othello)
                {
                    uint8_t o = router->othello.opponent;
                    value = o <= (uint8_t)DEN_UI_OTHELLO_HARD
                        ? othello_levels[o] : othello_levels[0];
                    off = 0;
                }
                else
                {
                    off = sudoku ? router->sudoku.still : router->game2048.still;
                    value = (chess)
                        ? modes[router->chess.pos.mode] : (off ? "Off" : "On");
                }
            }
            else
            {
                off = chess ? !router->chess.hints
                    : sudoku ? router->sudoku.hide_conflicts
                    : solitaire ? router->solitaire.still
                    : minesweeper ? router->minesweeper.still
                    : othello ? router->othello.still
                    : router->game2048.monochrome;
                value = off ? "Off" : "On";
            }
            (void)den_ui_type_draw(frame, DEN_UI_INFO,
                (uint16_t)(308u - den_ui_type_width(DEN_UI_INFO, value)),
                (int16_t)y, value, DEN_UI_MUTED);
        }
    }
    den_ui_type_draw_centered(frame, DEN_UI_META, 228,
        router->confirm_restart ? "Centre confirms   ·   Menu cancels" :
        chess ? "Prev / Next choose   ·   Centre selects" :
                "Wheel chooses   ·   Centre selects", DEN_UI_MUTED);
    return DEN_OK;
    }
}
