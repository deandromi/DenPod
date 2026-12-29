/* den_app_games_state.c — the den_app family's game-state module: the §4.1
 * games' snapshots, the extra games (chess, the two music quizzes, the rounds
 * and replay log) and their load/persist pair.
 *
 * The last snapshots loaded or written are kept in the app struct, so an
 * unchanged game costs one compare per pass and only a real move or turn
 * appends a record. Dirty bits and snapshot markers advance only after a
 * successful append; a refusal leaves the next pass free to retry.
 */
#include "den_app_games_state.h"

#include "den_prefs.h"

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

/* The three click-wheel games snapshot through their UI modules' export
 * functions into fixed-size little-endian blobs; the app keeps the last
 * blob for a byte compare, so an unchanged game costs one memcmp per pass. */

static void app_solitaire_snapshot(den_app *app, const den_ui_solitaire *game)
{
    den_ui_solitaire_snapshot snap;

    den_ui_solitaire_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->solitaire_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->solitaire_saved_valid = 1u;
}

static uint8_t app_solitaire_unchanged(const den_app *app,
                                       const den_ui_solitaire *game)
{
    den_ui_solitaire_snapshot snap;
    uint32_t i;

    if (app->solitaire_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_solitaire_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->solitaire_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static void app_minesweeper_snapshot(den_app *app,
                                     const den_ui_minesweeper *game)
{
    den_ui_minesweeper_snapshot snap;

    den_ui_minesweeper_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->minesweeper_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->minesweeper_saved_valid = 1u;
}

static uint8_t app_minesweeper_unchanged(const den_app *app,
                                         const den_ui_minesweeper *game)
{
    den_ui_minesweeper_snapshot snap;
    uint32_t i;

    if (app->minesweeper_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_minesweeper_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->minesweeper_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static void app_othello_snapshot(den_app *app, const den_ui_othello *game)
{
    den_ui_othello_snapshot snap;

    den_ui_othello_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->othello_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->othello_saved_valid = 1u;
}

static uint8_t app_othello_unchanged(const den_app *app,
                                     const den_ui_othello *game)
{
    den_ui_othello_snapshot snap;
    uint32_t i;

    if (app->othello_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_othello_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->othello_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
}

/* The four post-Othello games snapshot through their UI modules' export
 * functions into fixed-size little-endian blobs, exactly like the three
 * above. One pair of helpers per game keeps the pattern readable. */

static void app_snake_snapshot(den_app *app, const den_ui_snake *game)
{
    den_ui_snake_snapshot snap;

    den_ui_snake_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->snake_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->snake_saved_valid = 1u;
}

static uint8_t app_snake_unchanged(const den_app *app,
                                   const den_ui_snake *game)
{
    den_ui_snake_snapshot snap;
    uint32_t i;

    if (app->snake_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_snake_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->snake_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static void app_connect4_snapshot(den_app *app, const den_ui_connect4 *game)
{
    den_ui_connect4_snapshot snap;

    den_ui_connect4_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->connect4_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->connect4_saved_valid = 1u;
}

static uint8_t app_connect4_unchanged(const den_app *app,
                                      const den_ui_connect4 *game)
{
    den_ui_connect4_snapshot snap;
    uint32_t i;

    if (app->connect4_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_connect4_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->connect4_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static void app_tetris_snapshot(den_app *app, const den_ui_tetris *game)
{
    den_ui_tetris_snapshot snap;

    den_ui_tetris_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->tetris_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->tetris_saved_valid = 1u;
}

static uint8_t app_tetris_unchanged(const den_app *app,
                                    const den_ui_tetris *game)
{
    den_ui_tetris_snapshot snap;
    uint32_t i;

    if (app->tetris_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_tetris_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->tetris_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static void app_memory_snapshot(den_app *app, const den_ui_memory *game)
{
    den_ui_memory_snapshot snap;

    den_ui_memory_export(game, &snap);
    for (uint32_t i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        app->memory_saved[i] = ((const uint8_t *)&snap)[i];
    }
    app->memory_saved_valid = 1u;
}

static uint8_t app_memory_unchanged(const den_app *app,
                                    const den_ui_memory *game)
{
    den_ui_memory_snapshot snap;
    uint32_t i;

    if (app->memory_saved_valid == 0u)
    {
        return 0u;
    }
    den_ui_memory_export(game, &snap);
    for (i = 0u; i < (uint32_t)sizeof snap; ++i)
    {
        if (((const uint8_t *)&snap)[i] != app->memory_saved[i])
        {
            return 0u;
        }
    }
    return 1u;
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

void den_app_games_load(den_app *app)
{
    den_ui_game2048 *g2048 = &app->ui_router.game2048;
    den_ui_sudoku *gsudoku = &app->ui_router.sudoku;
    den_ui_solitaire *gsol = &app->ui_router.solitaire;
    den_ui_minesweeper *gmines = &app->ui_router.minesweeper;
    den_ui_othello *gothello = &app->ui_router.othello;
    den_ui_snake *gsnake = &app->ui_router.snake;
    den_ui_connect4 *gconnect4 = &app->ui_router.connect4;
    den_ui_tetris *gtetris = &app->ui_router.tetris;
    den_ui_memory *gmemory = &app->ui_router.memory;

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
        {
            den_ui_solitaire_snapshot snap;
            if (den_prefs_load_solitaire(app->prefs, (uint8_t *)&snap,
                                         (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_solitaire_restore(gsol, &snap);
            }
        }
        {
            den_ui_minesweeper_snapshot snap;
            if (den_prefs_load_minesweeper(app->prefs, (uint8_t *)&snap,
                                           (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_minesweeper_restore(gmines, &snap);
            }
        }
        {
            den_ui_othello_snapshot snap;
            if (den_prefs_load_othello(app->prefs, (uint8_t *)&snap,
                                       (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_othello_restore(gothello, &snap);
            }
        }
        {
            den_ui_snake_snapshot snap;
            if (den_prefs_load_snake(app->prefs, (uint8_t *)&snap,
                                     (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_snake_restore(gsnake, &snap);
            }
        }
        {
            den_ui_connect4_snapshot snap;
            if (den_prefs_load_connect4(app->prefs, (uint8_t *)&snap,
                                        (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_connect4_restore(gconnect4, &snap);
            }
        }
        {
            den_ui_tetris_snapshot snap;
            if (den_prefs_load_tetris(app->prefs, (uint8_t *)&snap,
                                      (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_tetris_restore(gtetris, &snap);
            }
        }
        {
            den_ui_memory_snapshot snap;
            if (den_prefs_load_memory(app->prefs, (uint8_t *)&snap,
                                      (uint32_t)sizeof snap) == DEN_OK)
            {
                (void)den_ui_memory_restore(gmemory, &snap);
            }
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
    app_solitaire_snapshot(app, gsol);
    app_minesweeper_snapshot(app, gmines);
    app_othello_snapshot(app, gothello);
    app_snake_snapshot(app, gsnake);
    app_connect4_snapshot(app, gconnect4);
    app_tetris_snapshot(app, gtetris);
    app_memory_snapshot(app, gmemory);
}

/* Game dirty bits and snapshot markers advance only after a successful append;
 * a refusal leaves the next pass free to retry. NULL stores keep their existing
 * session-only marker behavior. */
void den_app_games_persist(den_app *app)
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
    /* The three click-wheel games: export, compare, append on change. */
    {
        den_ui_solitaire *gsol = &app->ui_router.solitaire;
        den_ui_minesweeper *gmines = &app->ui_router.minesweeper;
        den_ui_othello *gothello = &app->ui_router.othello;

        if (app_solitaire_unchanged(app, gsol) == 0u)
        {
            den_ui_solitaire_snapshot snap;
            den_ui_solitaire_export(gsol, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_solitaire(app->prefs, (const uint8_t *)&snap,
                                             (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_solitaire_snapshot(app, gsol);
            }
        }
        if (app_minesweeper_unchanged(app, gmines) == 0u)
        {
            den_ui_minesweeper_snapshot snap;
            den_ui_minesweeper_export(gmines, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_minesweeper(app->prefs, (const uint8_t *)&snap,
                                               (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_minesweeper_snapshot(app, gmines);
            }
        }
        if (app_othello_unchanged(app, gothello) == 0u)
        {
            den_ui_othello_snapshot snap;
            den_ui_othello_export(gothello, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_othello(app->prefs, (const uint8_t *)&snap,
                                           (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_othello_snapshot(app, gothello);
            }
        }
    }
    /* The four post-Othello games: same export, compare, append pattern. */
    {
        den_ui_snake *gsnake = &app->ui_router.snake;
        den_ui_connect4 *gconnect4 = &app->ui_router.connect4;
        den_ui_tetris *gtetris = &app->ui_router.tetris;
        den_ui_memory *gmemory = &app->ui_router.memory;

        if (app_snake_unchanged(app, gsnake) == 0u)
        {
            den_ui_snake_snapshot snap;
            den_ui_snake_export(gsnake, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_snake(app->prefs, (const uint8_t *)&snap,
                                         (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_snake_snapshot(app, gsnake);
            }
        }
        if (app_connect4_unchanged(app, gconnect4) == 0u)
        {
            den_ui_connect4_snapshot snap;
            den_ui_connect4_export(gconnect4, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_connect4(app->prefs, (const uint8_t *)&snap,
                                            (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_connect4_snapshot(app, gconnect4);
            }
        }
        if (app_tetris_unchanged(app, gtetris) == 0u)
        {
            den_ui_tetris_snapshot snap;
            den_ui_tetris_export(gtetris, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_tetris(app->prefs, (const uint8_t *)&snap,
                                          (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_tetris_snapshot(app, gtetris);
            }
        }
        if (app_memory_unchanged(app, gmemory) == 0u)
        {
            den_ui_memory_snapshot snap;
            den_ui_memory_export(gmemory, &snap);
            if ((app->prefs != NULL)
                && (den_prefs_save_memory(app->prefs, (const uint8_t *)&snap,
                                          (uint32_t)sizeof snap) != DEN_OK))
            {
                app->prefs_faults++;
            }
            else
            {
                app_memory_snapshot(app, gmemory);
            }
        }
    }
}
