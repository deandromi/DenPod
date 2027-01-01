/* test_games.c — host suite for den_ui_games, den_ui_game2048 and
 * den_ui_sudoku: the §4.1 pair behind the root's Games row.
 *
 * The checks that matter: a 2048 slide merges once per pair and spawns only
 * when the board changed; every embedded Sudoku has exactly one solution
 * (recounted here, because the device module trusts the table); givens
 * cannot be edited; and the router path root -> Games -> game stays inside
 * §4.2's four screens. This suite is host code, so its solver may divide —
 * the device modules it proves may not, and ui-checks is what refuses them
 * if they start.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_game2048.h"
#include "den_ui_games.h"
#include "den_ui_router.h"
#include "den_ui_sudoku.h"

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

static uint32_t count_nonzero_pixels(void)
{
    uint32_t i;
    uint32_t n = 0u;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        if (pixels[i] != 0u)
        {
            n++;
        }
    }
    return n;
}

static uint32_t count_nonzero(const uint8_t *cells, uint32_t count)
{
    uint32_t i;
    uint32_t n = 0u;

    for (i = 0u; i < count; i++)
    {
        if (cells[i] != 0u)
        {
            n++;
        }
    }
    return n;
}

static void clear_board(den_ui_game2048 *game)
{
    uint32_t i;

    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        game->tiles[i] = 0u;
    }
    game->score = 0u;
    game->over = 0u;
    game->won = 0u;
    game->keep_going = 0u;
}

static int test_fmt_and_rng(void)
{
    den_ui_game_rng rng;
    den_ui_game_rng again;
    char buf[16];
    uint32_t len;
    uint32_t first;

    den_ui_games_fmt_u32(buf, sizeof(buf), 0u);
    CHECK_STR(buf, "0");
    den_ui_games_fmt_u32(buf, sizeof(buf), 7u);
    CHECK_STR(buf, "7");
    den_ui_games_fmt_u32(buf, sizeof(buf), 42u);
    CHECK_STR(buf, "42");
    den_ui_games_fmt_u32(buf, sizeof(buf), 1000u);
    CHECK_STR(buf, "1000");
    den_ui_games_fmt_u32(buf, sizeof(buf), 4294967295u);
    CHECK_STR(buf, "4294967295");
    /* Too small a buffer writes nothing rather than a cut-off number. */
    den_ui_games_fmt_u32(buf, 3u, 12345u);
    CHECK_STR(buf, "");
    den_ui_games_fmt_u32(NULL, 0u, 5u); /* no crash */

    len = 0u;
    buf[0] = '\0';
    den_ui_games_append(buf, sizeof(buf), &len, "Score ");
    den_ui_games_append(buf, sizeof(buf), &len, "12");
    CHECK_STR(buf, "Score 12");
    CHECK_EQ(len, 8u);

    den_ui_game_rng_seed(&rng, 0u);
    first = den_ui_game_rng_next(&rng);
    CHECK(first != 0u);
    CHECK(den_ui_game_rng_next(&rng) != first);
    den_ui_game_rng_seed(&again, 0u);
    CHECK_EQ(den_ui_game_rng_next(&again), first);
    CHECK_EQ(den_ui_game_rng_next(NULL), 0u);
    return 0;
}

static int test_2048_init_and_determinism(void)
{
    den_ui_game2048 a;
    den_ui_game2048 b;
    uint32_t i;

    den_ui_game2048_init(&a, 12345u);
    CHECK_EQ(count_nonzero(a.tiles, DEN_UI_2048_CELLS), 2u);
    CHECK_EQ(a.score, 0u);
    CHECK_EQ(a.aim, DEN_UI_2048_UP);
    CHECK_EQ(a.over, 0u);
    CHECK_EQ(a.won, 0u);
    CHECK_STR(a.score_text, "Score 0");
    CHECK_STR(a.best_text, "Best 0");
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        CHECK(a.tiles[i] <= 2u);
    }

    den_ui_game2048_init(&b, 12345u);
    CHECK(memcmp(a.tiles, b.tiles, DEN_UI_2048_CELLS) == 0);
    return 0;
}

static int test_2048_moves_merge_and_spawn(void)
{
    den_ui_game2048 game;

    /* 2 2 2 2 sliding left merges into two 4s, scores both, spawns one. */
    den_ui_game2048_init(&game, 7u);
    clear_board(&game);
    game.tiles[0] = 1u;
    game.tiles[1] = 1u;
    game.tiles[2] = 1u;
    game.tiles[3] = 1u;
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_LEFT), 1u);
    CHECK_EQ(game.tiles[0], 2u);
    CHECK_EQ(game.tiles[1], 2u);
    CHECK_EQ(game.score, 8u);
    CHECK_EQ(count_nonzero(game.tiles, DEN_UI_2048_CELLS), 3u);

    /* The same row sliding right merges against the right edge. */
    clear_board(&game);
    game.tiles[0] = 1u;
    game.tiles[1] = 1u;
    game.tiles[2] = 1u;
    game.tiles[3] = 1u;
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_RIGHT), 1u);
    CHECK_EQ(game.tiles[3], 2u);
    CHECK_EQ(game.tiles[2], 2u);
    CHECK_EQ(game.score, 8u);

    /* A column sliding up merges vertically. */
    clear_board(&game);
    game.tiles[0] = 1u;
    game.tiles[4] = 1u;
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_UP), 1u);
    CHECK_EQ(game.tiles[0], 2u);
    CHECK_EQ(game.score, 4u);

    /* A slide that changes nothing spawns nothing and is refused. */
    clear_board(&game);
    game.tiles[0] = 1u;
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_LEFT), 0u);
    CHECK_EQ(count_nonzero(game.tiles, DEN_UI_2048_CELLS), 1u);

    /* Two maximum tiles do not merge past the table. */
    clear_board(&game);
    game.tiles[0] = DEN_UI_2048_MAX_EXP;
    game.tiles[1] = DEN_UI_2048_MAX_EXP;
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_LEFT), 0u);
    CHECK_EQ(game.score, 0u);

    /* An aim outside the table changes nothing. */
    CHECK_EQ(den_ui_game2048_move(&game, (den_ui_2048_dir)99), 0u);
    CHECK_EQ(den_ui_game2048_move(NULL, DEN_UI_2048_LEFT), 0u);
    return 0;
}

static int test_2048_aim_win_over(void)
{
    den_ui_game2048 game;
    uint32_t r;
    uint32_t c;

    den_ui_game2048_init(&game, 7u);
    CHECK_EQ(game.aim, DEN_UI_2048_UP);
    /* 1024 + 1024 makes the 2048 tile and latches the win. */
    clear_board(&game);
    game.tiles[0] = 10u;
    game.tiles[1] = 10u;
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_LEFT), 1u);
    CHECK_EQ(game.tiles[0], DEN_UI_2048_WIN_EXP);
    CHECK_EQ(game.score, 2048u);
    CHECK_EQ(game.motion, DEN_UI_GAME_STEPS);
    CHECK_EQ(game.before[1], 10u);
    CHECK_EQ(game.target[0], 0u);
    CHECK_EQ(game.target[1], 0u);
    CHECK_EQ(game.won, 1u);
    CHECK_STR(game.score_text, "Score 2048");
    CHECK_STR(game.best_text, "Best 2048");
    den_ui_game2048_press_center(&game); /* keep going */
    CHECK_EQ(game.keep_going, 1u);
    CHECK_EQ(game.won, 0u);

    /* A full board with no equal neighbours is over; Centre deals again
     * and the session best survives the restart. */
    clear_board(&game);
    for (r = 0u; r < 4u; r++)
    {
        for (c = 0u; c < 4u; c++)
        {
            game.tiles[(r * 4u) + c] = (uint8_t)(((r + c) & 1u) ? 2u : 1u);
        }
    }
    CHECK_EQ(den_ui_game2048_is_over(&game), 1u);
    game.over = 1u;
    game.best = 1234u;
    game.score = 40u;
    den_ui_game2048_press_center(&game);
    CHECK_EQ(game.over, 0u);
    CHECK_EQ(game.score, 0u);
    CHECK_EQ(game.best, 1234u);
    CHECK_STR(game.best_text, "Best 1234");
    CHECK_EQ(count_nonzero(game.tiles, DEN_UI_2048_CELLS), 2u);
    return 0;
}

static int test_2048_restore_and_validation(void)
{
    den_ui_game2048 game;
    uint8_t saved[DEN_UI_2048_CELLS];
    uint8_t empty[DEN_UI_2048_CELLS];
    uint8_t locked[DEN_UI_2048_CELLS];
    uint8_t playable[DEN_UI_2048_CELLS];
    uint32_t r;
    uint32_t c;
    uint32_t i;

    den_ui_game2048_init(&game, 7u);
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        saved[i] = 0u;
    }
    saved[0] = 3u;  /* 8 */
    saved[5] = 11u; /* 2048 */
    for (i = 0u; i < DEN_UI_2048_CELLS; i++)
    {
        game.tiles[i] = saved[i];
    }
    CHECK_EQ(den_ui_game2048_restore(&game, game.tiles, 1234u, 9999u,
                                     DEN_UI_2048_LEFT, 0u, 1u, 0u,
                                     0x12345678u),
             1u);
    CHECK_STR(game.score_text, "Score 1234");
    CHECK_STR(game.best_text, "Best 9999");
    CHECK_EQ(game.score, 1234u);
    CHECK_EQ(game.best, 9999u);
    CHECK_EQ(game.aim, DEN_UI_2048_LEFT);
    CHECK_EQ(game.won, 1u);
    CHECK_EQ(game.rng.state, 0x12345678u);
    CHECK_EQ(game.tiles[5], 11u);

    /* Invalid snapshots are refused whole and leave the game untouched. */
    saved[3] = (uint8_t)(DEN_UI_2048_MAX_EXP + 1u);
    CHECK_EQ(den_ui_game2048_restore(&game, saved, 1u, 2u, DEN_UI_2048_UP,
                                     0u, 0u, 0u, 1u),
             0u);
    CHECK_EQ(game.score, 1234u);
    CHECK_EQ(game.best, 9999u);
    saved[3] = 0u;
    CHECK_EQ(den_ui_game2048_restore(&game, saved, 1u, 2u, 4u, 0u, 0u, 0u, 1u),
             0u);
    CHECK_EQ(den_ui_game2048_restore(&game, saved, 1u, 2u, DEN_UI_2048_UP,
                                     2u, 0u, 0u, 1u),
             0u);
    CHECK_EQ(den_ui_game2048_restore(NULL, saved, 1u, 2u, DEN_UI_2048_UP, 0u,
                                     0u, 0u, 1u),
             0u);

    /* An empty board snapshot is refused whole and leaves the game alone. */
    memset(empty, 0, sizeof empty);
    CHECK_EQ(den_ui_game2048_restore(&game, empty, 0u, 0u, DEN_UI_2048_UP,
                                     0u, 0u, 0u, 1u),
             0u);
    CHECK_EQ(game.score, 1234u);
    CHECK_EQ(game.best, 9999u);
    CHECK_EQ(game.tiles[5], 11u);

    /* `over` is recomputed from the board: a full locked board restored with
     * a stale over=0 is still over, and Centre can deal a new game. */
    for (r = 0u; r < 4u; r++)
    {
        for (c = 0u; c < 4u; c++)
        {
            locked[(r * 4u) + c] = (uint8_t)(((r + c) & 1u) ? 2u : 1u);
        }
    }
    CHECK_EQ(den_ui_game2048_restore(&game, locked, 10u, 20u,
                                     DEN_UI_2048_UP, 0u, 0u, 0u, 0u),
             1u);
    CHECK_EQ(game.over, 1u);
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_LEFT), 0u);
    den_ui_game2048_press_center(&game);
    CHECK_EQ(game.over, 0u);
    CHECK_EQ(game.score, 0u);
    CHECK_EQ(game.best, 20u);

    /* A live board restored with a stale over=1 is playable again. */
    memset(playable, 0, sizeof playable);
    playable[0] = 1u;
    playable[1] = 1u;
    CHECK_EQ(den_ui_game2048_restore(&game, playable, 0u, 20u,
                                     DEN_UI_2048_LEFT, 1u, 0u, 0u, 0u),
             1u);
    CHECK_EQ(game.over, 0u);
    CHECK_EQ(den_ui_game2048_move(&game, DEN_UI_2048_LEFT), 1u);
    CHECK_EQ(game.score, 4u);
    return 0;
}

static int test_sudoku_progress_noop_commit(void)
{
    den_ui_sudoku game;
    den_ui_sudoku restored;
    uint8_t entries[DEN_UI_SUDOKU_CELLS];
    uint32_t i;

    /* Puzzle 1's first cell is blank, so cursor stays 0 through a no-op
     * commit: committing the blank over itself must not mark Continue. */
    den_ui_sudoku_new_game(&game, 1u);
    CHECK_EQ(game.puzzle, 1u);
    CHECK_EQ(game.entries[0], 0u);
    CHECK_EQ(game.givens[0], 0u);
    CHECK_EQ(game.in_progress, 0u);
    CHECK_STR(game.value_text, "Puzzle 2");

    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 1u);
    CHECK_EQ(game.edit_value, 0u);
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 0u);
    CHECK_EQ(game.entries[0], 0u);
    CHECK_EQ(game.in_progress, 0u);
    CHECK_STR(game.value_text, "Puzzle 2");

    /* A real write is progress and restores with the same label. */
    den_ui_sudoku_press_center(&game);
    den_ui_sudoku_wheel(&game, 4);
    CHECK_EQ(game.edit_value, 4u);
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.entries[0], 4u);
    CHECK_EQ(game.in_progress, 1u);
    CHECK_STR(game.value_text, "Continue");
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        entries[i] = game.entries[i];
    }
    den_ui_sudoku_init(&restored, 0u);
    CHECK_EQ(den_ui_sudoku_restore(&restored, 1u, entries, 0u, 0u), 1u);
    CHECK_EQ(restored.in_progress, 1u);
    CHECK_STR(restored.value_text, "Continue");

    /* Moving off cell 0 and back restores the derived fresh label. */
    den_ui_sudoku_new_game(&game, 1u);
    den_ui_sudoku_wheel(&game, 1);
    CHECK_EQ(game.cursor, 1u);
    CHECK_EQ(game.in_progress, 1u);
    CHECK_STR(game.value_text, "Continue");
    den_ui_sudoku_wheel(&game, -1);
    CHECK_EQ(game.cursor, 0u);
    CHECK_EQ(game.in_progress, 0u);
    CHECK_STR(game.value_text, "Puzzle 2");
    return 0;
}

static int test_sudoku_restore_and_continue_value(void)
{
    static const char *const solution0 =
        "795412638138679542642583917256934871981726453473158269"
        "519267384827345196364891725";
    den_ui_sudoku game;
    den_ui_sudoku fresh;
    uint8_t entries[DEN_UI_SUDOKU_CELLS];
    uint8_t solved_entries[DEN_UI_SUDOKU_CELLS];
    uint32_t i;

    den_ui_sudoku_new_game(&fresh, 0u);
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        entries[i] = fresh.entries[i];
        solved_entries[i] = (uint8_t)(solution0[i] - '0');
    }
    /* Partially filled board: value becomes Continue, cursor restored. */
    entries[2] = 4u;
    CHECK_EQ(den_ui_sudoku_restore(&game, 0u, entries, 7u, 0u), 1u);
    CHECK_EQ(game.puzzle, 0u);
    CHECK_EQ(game.entries[2], 4u);
    CHECK_EQ(game.cursor, 7u);
    CHECK_EQ(game.editing, 0u);
    CHECK_EQ(game.solved, 0u);
    CHECK_EQ(game.in_progress, 1u);
    CHECK_STR(game.value_text, "Continue");
    CHECK_EQ(game.givens[0], 1u);
    CHECK_EQ(game.givens[2], 0u);

    /* Full solution is recomputed as solved regardless of the saved flag. */
    CHECK_EQ(den_ui_sudoku_restore(&game, 0u, solved_entries, 0u, 0u), 1u);
    CHECK_EQ(game.solved, 1u);
    CHECK_STR(game.value_text, "Continue");

    /* A fresh snapshot keeps Puzzle N; invalid snapshots leave state alone. */
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        entries[i] = fresh.entries[i];
    }
    CHECK_EQ(den_ui_sudoku_restore(&game, 0u, entries, 0u, 0u), 1u);
    CHECK_EQ(game.in_progress, 0u);
    CHECK_STR(game.value_text, "Puzzle 1");
    CHECK_EQ(den_ui_sudoku_restore(&game, 0u, entries, 81u, 0u), 0u);
    CHECK_EQ(den_ui_sudoku_restore(&game, 4u, entries, 0u, 0u), 0u);
    entries[0] = 0u; /* a printed given cannot be erased */
    CHECK_EQ(den_ui_sudoku_restore(&game, 0u, entries, 0u, 0u), 0u);
    CHECK_STR(game.value_text, "Puzzle 1");
    CHECK_EQ(den_ui_sudoku_restore(NULL, 0u, entries, 0u, 0u), 0u);
    return 0;
}

/* Host-side solver: recounts a puzzle's solutions, capped at two. */
static int count_solutions(uint8_t grid[81], int cap)
{
    uint32_t i;

    for (i = 0u; i < 81u; i++)
    {
        if (grid[i] == 0u)
        {
            uint32_t r = i / 9u;
            uint32_t c = i % 9u;
            uint32_t br = (r / 3u) * 3u;
            uint32_t bc = (c / 3u) * 3u;
            uint32_t used = 0u;
            uint32_t k;
            uint32_t d;
            int total = 0;

            for (k = 0u; k < 9u; k++)
            {
                uint32_t rowv = grid[(r * 9u) + k];
                uint32_t colv = grid[(k * 9u) + c];
                uint32_t boxv =
                    grid[(((br + (k / 3u)) * 9u) + bc + (k % 3u))];

                if (rowv != 0u)
                {
                    used |= 1u << rowv;
                }
                if (colv != 0u)
                {
                    used |= 1u << colv;
                }
                if (boxv != 0u)
                {
                    used |= 1u << boxv;
                }
            }
            for (d = 1u; d <= 9u; d++)
            {
                if ((used & (1u << d)) == 0u)
                {
                    grid[i] = (uint8_t)d;
                    total += count_solutions(grid, cap);
                    grid[i] = 0u;
                    if (total >= cap)
                    {
                        return total;
                    }
                }
            }
            return total;
        }
    }
    return 1;
}

static int test_sudoku_puzzles_unique(void)
{
    static const uint32_t givens_expected[DEN_UI_SUDOKU_PUZZLES] = {
        42u, 36u, 32u, 28u
    };
    den_ui_sudoku game;
    uint32_t p;

    for (p = 0u; p < DEN_UI_SUDOKU_PUZZLES; p++)
    {
        uint8_t work[81];
        uint32_t i;

        den_ui_sudoku_new_game(&game, p);
        CHECK_EQ(game.puzzle, p);
        CHECK_EQ(count_nonzero(game.givens, DEN_UI_SUDOKU_CELLS),
                 givens_expected[p]);
        for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
        {
            work[i] = game.entries[i];
            if (game.givens[i] != 0u)
            {
                CHECK(game.entries[i] != 0u);
            }
        }
        CHECK_EQ(count_solutions(work, 2), 1);
        CHECK_EQ(game.solved, 0u);
        CHECK_EQ(game.cursor, 0u);
    }
    CHECK_STR(game.value_text, "Puzzle 4");
    return 0;
}

static int test_sudoku_editing_rules(void)
{
    den_ui_sudoku game;
    uint32_t first_given = 0u;
    uint32_t first_blank = 0u;
    uint32_t i;

    den_ui_sudoku_new_game(&game, 0u);
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        if (game.givens[i] != 0u)
        {
            first_given = i;
            break;
        }
    }
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        if (game.givens[i] == 0u)
        {
            first_blank = i;
            break;
        }
    }

    /* The wheel wraps at both ends of the grid. */
    den_ui_sudoku_wheel(&game, -1);
    CHECK_EQ(game.cursor, 80u);
    den_ui_sudoku_wheel(&game, 1);
    CHECK_EQ(game.cursor, 0u);

    /* A given cannot be opened for entry. */
    den_ui_sudoku_wheel(&game, (int32_t)first_given);
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 0u);
    CHECK_EQ(den_ui_sudoku_cancel_edit(&game), 0u);

    /* A blank opens, the wheel stages a digit, Centre writes it. */
    den_ui_sudoku_wheel(&game, 0);
    game.cursor = (uint8_t)first_blank;
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 1u);
    CHECK_EQ(game.edit_value, 0u);
    den_ui_sudoku_wheel(&game, 5);
    CHECK_EQ(game.edit_value, 5u);
    den_ui_sudoku_wheel(&game, 6); /* wraps past 9 back to 1 */
    CHECK_EQ(game.edit_value, 1u);
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 0u);
    CHECK_EQ(game.entries[first_blank], 1u);

    /* Cancelling discards the staged digit without writing it. */
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 1u);
    den_ui_sudoku_wheel(&game, 4);
    CHECK_EQ(den_ui_sudoku_cancel_edit(&game), 1u);
    CHECK_EQ(game.entries[first_blank], 1u);
    CHECK_EQ(game.editing, 0u);
    return 0;
}

static int test_sudoku_conflict_and_solved(void)
{
    den_ui_sudoku game;
    uint8_t solution[81];
    uint32_t i;
    uint32_t last_blank = 0u;

    den_ui_sudoku_new_game(&game, 0u);

    /* Two equal digits in one row conflict; a blank conflicts with nothing. */
    game.entries[1] = 9u; /* row 0 already has a given 9 at cell 1's row */
    if (game.givens[1] != 0u)
    {
        game.entries[1] = game.entries[0];
    }
    game.entries[0] = 3u;
    game.entries[1] = 3u;
    game.givens[0] = 0u;
    game.givens[1] = 0u;
    CHECK_EQ(den_ui_sudoku_conflict(&game, 0u), 1u);
    CHECK_EQ(den_ui_sudoku_conflict(&game, 1u), 1u);
    CHECK_EQ(den_ui_sudoku_conflict(&game, 2u), 0u);
    CHECK_EQ(den_ui_sudoku_conflict(&game, 99u), 0u);
    CHECK_EQ(den_ui_sudoku_is_solved(&game), 0u);

    /* Fill the board with the puzzle's known solution (puzzle 0 of the
     * table, verified unique above) and judge it solved by the rules. */
    {
        static const char *const solution0 =
            "795412638138679542642583917256934871981726453473158269"
            "519267384827345196364891725";
        uint32_t seen_blank = 0u;

        for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
        {
            solution[i] = (uint8_t)(solution0[i] - '0');
            if (game.givens[i] == 0u)
            {
                seen_blank = i;
            }
        }
        (void)seen_blank;
    }
    den_ui_sudoku_new_game(&game, 0u);
    for (i = 0u; i < DEN_UI_SUDOKU_CELLS; i++)
    {
        if (game.givens[i] == 0u)
        {
            last_blank = i;
            game.entries[i] = solution[i];
        }
        else
        {
            CHECK_EQ(game.entries[i], solution[i]);
        }
    }
    /* Hold the last blank back, then enter its digit through the wheel. */
    game.entries[last_blank] = 0u;
    game.cursor = (uint8_t)last_blank;
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.editing, 1u);
    den_ui_sudoku_wheel(&game, (int32_t)solution[last_blank]);
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.solved, 1u);
    CHECK_EQ(den_ui_sudoku_is_solved(&game), 1u);

    /* Centre on a solved board deals the next puzzle in the table. */
    den_ui_sudoku_press_center(&game);
    CHECK_EQ(game.puzzle, 1u);
    CHECK_EQ(game.solved, 0u);
    return 0;
}

static int test_root_gained_games_row(void)
{
    den_ui_root root;

    den_ui_root_init(&root);
    /* §4.1 as amended 2026-12-11: Games displaces Recently added, so the
     * root is back to eight rows with Settings last. */
    CHECK_EQ(DEN_UI_ROOT_COUNT, 8u);
    CHECK_STR(den_ui_root_item_label(DEN_UI_ROOT_SLEEP), "Sleep timer");
    CHECK_STR(den_ui_root_item_label(DEN_UI_ROOT_GAMES), "Extra's");
    CHECK_STR(den_ui_root_item_label(DEN_UI_ROOT_SETTINGS), "Settings");
    CHECK(den_ui_root_item_label((den_ui_root_item)DEN_UI_ROOT_COUNT) == NULL);

    den_ui_root_move(&root, 99);
    CHECK_EQ(root.selected, DEN_UI_ROOT_SETTINGS);
    den_ui_root_move(&root, -1);
    CHECK_EQ(root.selected, DEN_UI_ROOT_GAMES);
    return 0;
}

static int test_router_games_path(void)
{
    den_ui_router router;
    den_ui_frame unbound;

    setup_frame();
    den_ui_router_init(&router);
    CHECK_EQ(den_ui_router_seed_games(&router, 12345u), DEN_OK);
    CHECK_EQ(den_ui_router_seed_games(NULL, 1u), DEN_ERR_ARGUMENT);
    /* Seed 12345: Sudoku picks puzzle 12345 & 3 = 1, whose first cell is
     * blank; 2048 is dealt and aims up. */
    CHECK_EQ(router.sudoku.puzzle, 1u);
    CHECK_EQ(router.sudoku.entries[0], 0u);
    CHECK_EQ(count_nonzero(router.game2048.tiles, DEN_UI_2048_CELLS), 2u);

    den_ui_root_move(&router.root, (int32_t)DEN_UI_ROOT_GAMES);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_GAMES);
    CHECK_EQ(router.depth, 2u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* Wheel to Sudoku and in: root -> Games -> Sudoku is depth three. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(den_ui_games_selected(&router.games), DEN_UI_GAME_SUDOKU);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SUDOKU);
    CHECK_EQ(router.depth, 3u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);

    /* Centre opens an entry on the blank first cell; Menu cancels it
     * without leaving, and a second Menu pops to Games. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(router.sudoku.editing, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(router.sudoku.edit_value, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_SUDOKU);
    CHECK_EQ(router.sudoku.editing, 0u);
    CHECK_EQ(router.sudoku.entries[0], 0u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_GAMES);

    /* Back to the list, up to 2048: the wheel is idle until Centre opens options. */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CCW),
             DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_GAME2048);
    CHECK_EQ(router.depth, 3u);
    CHECK_EQ(den_ui_router_draw(&frame, &router), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW),
             DEN_OK);
    CHECK_EQ(router.game2048.aim, DEN_UI_2048_UP);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.game_options, 1u);
    for (unsigned step = 0; step < 4; step++)
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(router.game2048.still, 1u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(router.game_options, 0u);
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_GAME2048);

    /* Menu held is the root from a game too, as everywhere (§4.6). */
    CHECK_EQ(den_ui_router_handle_event(&router, DEN_UI_INPUT_MENU_HOLD),
             DEN_OK);
    CHECK_EQ(router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(router.depth, 1u);
    (void)unbound;
    return 0;
}

static void chess_move(den_ui_chess *g, uint8_t a, uint8_t b)
{
    g->cursor = a;
    den_ui_chess_choose(g);
    g->cursor = b;
    den_ui_chess_choose(g);
}

static int test_chess(void)
{
    den_ui_chess g;
    den_chess_position p = {0};
    int a, b, count = 0;
    den_ui_chess_init(&g);
    for (a = 0; a < 64; a++)
        for (b = 0; b < 64; b++)
            count += den_ui_chess_legal(&g.pos, a, b);
    CHECK_EQ(count, 20);
    g.cursor = 0u;
    den_ui_chess_step(&g, -1, 0);
    den_ui_chess_step(&g, 0, -1);
    CHECK_EQ(g.cursor, 0);
    g.cursor = 63u;
    den_ui_chess_step(&g, 1, 0);
    den_ui_chess_step(&g, 0, 1);
    CHECK_EQ(g.cursor, 63);
    g.cursor = 52u;
    den_ui_chess_choose(&g);
    den_ui_chess_step(&g, 0, -1);
    CHECK_EQ(g.cursor, 44);
    den_ui_chess_step(&g, 0, -1);
    CHECK_EQ(g.cursor, 36);
    den_ui_chess_choose(&g);
    for (a = 0; a < 63; a++)
        CHECK_EQ(den_ui_chess_tick(&g), 0);
    CHECK_EQ(den_ui_chess_tick(&g), 1);
    CHECK_EQ(g.pos.side, 0);
    g.pos.mode = 0;
    den_ui_chess_reset(&g);
    chess_move(&g, 53, 45);
    chess_move(&g, 12, 28);
    chess_move(&g, 54, 38);
    chess_move(&g, 3, 39);
    CHECK_EQ(g.result, 1);
    CHECK_EQ(g.check, 1);
    den_ui_chess_reset(&g);
    chess_move(&g, 52, 36);
    chess_move(&g, 8, 16);
    chess_move(&g, 36, 28);
    chess_move(&g, 11, 27);
    chess_move(&g, 28, 19);
    CHECK_EQ(g.pos.board[27], 0);
    CHECK_EQ(g.pos.board[19], 1);
    CHECK_EQ(den_ui_chess_restore(&g, &p), 0);
    p.board[60] = 6;
    p.board[4] = 14;
    p.board[63] = 4;
    p.ep = 64;
    p.rights = 1;
    p.board[5] = 12;
    CHECK_EQ(den_ui_chess_legal(&p, 60, 62), 0);
    p.board[5] = 0;
    CHECK_EQ(den_ui_chess_restore(&g, &p), 1);
    chess_move(&g, 60, 62);
    CHECK_EQ(g.pos.board[61], 4);
    CHECK_EQ(g.pos.board[62], 6);
    CHECK_EQ(g.pos.rights, 0);
    p.board[8] = 1;
    CHECK_EQ(den_ui_chess_restore(&g, &p), 1);
    chess_move(&g, 8, 0);
    CHECK_EQ(g.promotion, 5);
    den_ui_chess_step(&g, 1, 0);
    den_ui_chess_choose(&g);
    CHECK_EQ(g.pos.board[0], 2);
    CHECK_EQ(g.mover, 1);
    return 0;
}

static int test_shared_options(void)
{
    static den_ui_router r;
    int i;
    for (i = DEN_UI_SCREEN_GAME2048; i <= DEN_UI_SCREEN_TIMELINE; i++)
    {
        den_ui_router_init(&r);
        CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_GAMES), DEN_OK);
        CHECK_EQ(den_ui_router_show(&r, (den_ui_screen)i), DEN_OK);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER_HOLD), DEN_OK);
        CHECK_EQ(r.game_options, 1);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(r.game_options, 0);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER_HOLD), DEN_OK);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(r.confirm_restart, 1);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
        CHECK_EQ(r.confirm_restart, 0);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(r.confirm_restart, 1);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(r.rounds[i-DEN_UI_SCREEN_GAME2048][0][0], 1u);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER_HOLD), DEN_OK);
        for (unsigned j=0;j<7;j++)
            CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(r.history_open, 1u);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
        CHECK_EQ(r.history_index, 0u);
        r.rounds[i-DEN_UI_SCREEN_GAME2048][1][0] = 2u;
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
        CHECK_EQ(r.history_index, 1u);
        setup_frame();
        den_ui_motion_sample(&frame.motion,&r,100u);
        CHECK(!den_ui_motion_due(&frame.motion,&r,64000u));
        uint8_t *saved = r.replay[i-DEN_UI_SCREEN_GAME2048][1][2];
        saved[0] = 1u;
        saved[1] = 3u;
        saved[2] = 1u;
        CHECK(den_ui_motion_due(&frame.motion,&r,64000u));
        static den_ui_router snapshot;
        memcpy(&snapshot,&r,sizeof r);
        CHECK_EQ(den_ui_router_draw(&frame,&r), DEN_OK);
        static den_rgb565 initial[DEN_FB_PIXELS];
        memcpy(initial,pixels,sizeof pixels);
        den_ui_motion_sample(&frame.motion,&r,400000u);
        CHECK_EQ(den_ui_router_draw(&frame,&r), DEN_OK);
        CHECK(memcmp(initial,pixels,sizeof pixels)!=0);
        CHECK_EQ(memcmp(&snapshot,&r,sizeof r),0);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_UP), DEN_OK);
        CHECK_EQ(r.history_index, 0u);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
        CHECK_EQ(r.history_open, 0u);
        while (r.game_options > 4u)
            CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_UP), DEN_OK);
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
        CHECK_EQ(r.active, DEN_UI_SCREEN_GAMES);
    }
    return 0;
}

static int test_music_rounds(void)
{
    den_ui_music_game g = {0};
    den_ui_music_reset(&g, 1, 1);
    g.save.count = 3;
    g.year[0] = 2001;
    g.year[1] = g.year[2] = 1990;
    den_ui_music_reset(&g, 1, 0);
    den_ui_music_turn(&g, 1);
    den_ui_music_turn(&g, 1);
    den_ui_music_choose(&g);
    CHECK_EQ(g.save.used, 4);
    CHECK_EQ(g.save.score, 1);
    den_ui_music_choose(&g);
    den_ui_music_choose(&g);
    CHECK_EQ(g.save.answer, 1);
    CHECK_EQ(g.save.score, 1);
    den_ui_music_choose(&g);
    den_ui_music_choose(&g);
    den_ui_music_choose(&g);
    CHECK_EQ(g.save.stage, DEN_QUIZ_COMPLETE);
    CHECK_EQ(g.save.score, 2);
    den_ui_music_reset(&g, 1, 0);
    CHECK_EQ(g.save.stage, DEN_QUIZ_READY);
    CHECK_EQ(g.save.used, 0);
    CHECK_EQ(g.save.score, 0);
    den_ui_music_reset(&g, 0, 1);
    CHECK_EQ(g.save.count, 0);
    g.save.count = 2;
    g.save.order[0] = 1;
    g.save.order[1] = 0;
    den_ui_music_reset(&g, 0, 0);
    CHECK_EQ(g.request, 1);
    den_ui_music_choose(&g);
    CHECK_EQ(g.save.score, 0);
    CHECK_EQ(g.request, 0);
    den_ui_music_choose(&g);
    CHECK_EQ(g.save.answer, 0);
    CHECK_EQ(g.request, 1);
    den_ui_music_choose(&g);
    CHECK_EQ(g.save.score, 1);
    return 0;
}

static int test_game_options(void)
{
    static den_ui_router r;
    uint32_t i;
    setup_frame();
    den_ui_router_init(&r);
    CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_GAMES), DEN_OK);
    CHECK_EQ(den_ui_router_show(&r, DEN_UI_SCREEN_SUDOKU), DEN_OK);
    den_ui_sudoku_init(&r.sudoku, 1u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_PLAY_PAUSE), DEN_OK);
    CHECK_EQ(den_ui_router_draw(&frame, &r), DEN_OK);
    for (i = 2u; i <= 6u; i++)
    {
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
        if (i >= 5u) CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    }
    for (i = 0; i < 3u; i++) CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_UP), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.sudoku.still, 1u);
    CHECK_EQ(r.sudoku.hide_conflicts, 1u);
    CHECK_EQ(r.confirm_restart, 1u);
    CHECK_EQ(r.sudoku.puzzle, 1u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_MENU), DEN_OK);
    CHECK_EQ(r.confirm_restart, 0u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
    CHECK_EQ(r.sudoku.cursor, 1u);
    CHECK_EQ(r.sudoku.motion, 0u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_PLAY_PAUSE), DEN_OK);
    for (i = 1u; i < 3u; i++)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.sudoku.puzzle, 2u);
    CHECK_EQ(r.sudoku.still, 1u);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_PLAY_PAUSE), DEN_OK);
    for (i = 1u; i < 4u; i++)
        CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_DOWN), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&r, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(r.active, DEN_UI_SCREEN_GAMES);
    return 0;
}

static int test_game_draw_guards(void)
{
    den_ui_game2048 game2048;
    den_ui_sudoku sudoku;
    den_ui_games games;
    den_ui_frame bare;

    setup_frame();
    den_ui_game2048_init(&game2048, 42u);
    den_ui_sudoku_init(&sudoku, 2u);
    den_ui_games_init(&games);

    bare.fb = NULL;
    CHECK_EQ(den_ui_game2048_draw(NULL, &game2048), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_game2048_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_game2048_draw(&bare, &game2048), DEN_ERR_STATE);
    CHECK_EQ(den_ui_sudoku_draw(NULL, &sudoku), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_sudoku_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_sudoku_draw(&bare, &sudoku), DEN_ERR_STATE);
    CHECK_EQ(den_ui_games_draw(NULL, &games), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_games_draw(&bare, &games), DEN_ERR_STATE);

    CHECK_EQ(den_ui_game2048_draw(&frame, &game2048), DEN_OK);
    CHECK_EQ(den_ui_sudoku_draw(&frame, &sudoku), DEN_OK);
    CHECK_EQ(den_ui_games_draw(&frame, &games), DEN_OK);

    /* A cursor written past the grid is refused, not drawn halfway in. */
    sudoku.cursor = 200u;
    CHECK_EQ(den_ui_sudoku_draw(&frame, &sudoku), DEN_ERR_ARGUMENT);
    sudoku.cursor = 0u;
    den_ui_sudoku_press_center(&sudoku); /* puzzle 2 starts blank */
    CHECK_EQ(sudoku.editing, 1u);
    CHECK_EQ(den_ui_sudoku_draw(&frame, &sudoku), DEN_OK);
    return 0;
}

/* The Games list must draw cleanly at every scroll position: no stray
 * fixed-x labels and no unsigned hairline underflow when scrolled. */
static int test_games_list_scrolled_draw(void)
{
    den_ui_games games;
    uint32_t sel;

    setup_frame();
    den_ui_games_init(&games);

    /* Draw at every selection: scrolled headers must not underflow. */
    for (sel = 0u; sel < DEN_UI_EXTRAS_ROWS; sel++) {
        games.selected = (uint8_t)sel;
        setup_frame();
        CHECK_EQ(den_ui_games_draw(&frame, &games), DEN_OK);
        CHECK(count_nonzero_pixels() > 100u);
    }

    /* Specifically the deepest scroll (selected = 14, first = 8) where the
     * old 168u - first * 25u hairline wrapped to a huge y. */
    games.selected = (uint8_t)(DEN_UI_EXTRAS_ROWS - 1u);
    setup_frame();
    CHECK_EQ(den_ui_games_draw(&frame, &games), DEN_OK);
    return 0;
}

static const struct den_test_case cases[] = {
    { "fmt_and_rng", test_fmt_and_rng },
    { "games_list_scrolled_draw", test_games_list_scrolled_draw },
    { "g2048_init_and_determinism", test_2048_init_and_determinism },
    { "g2048_moves_merge_and_spawn", test_2048_moves_merge_and_spawn },
    { "g2048_aim_win_over", test_2048_aim_win_over },
    { "g2048_restore_and_validation", test_2048_restore_and_validation },
    { "sudoku_puzzles_unique", test_sudoku_puzzles_unique },
    { "sudoku_editing_rules", test_sudoku_editing_rules },
    { "sudoku_conflict_and_solved", test_sudoku_conflict_and_solved },
    { "sudoku_progress_noop_commit", test_sudoku_progress_noop_commit },
    { "sudoku_restore_and_continue_value",
      test_sudoku_restore_and_continue_value },
    { "root_gained_games_row", test_root_gained_games_row },
    { "router_games_path", test_router_games_path },
    { "chess", test_chess },
    { "shared_options", test_shared_options },
    { "music_rounds", test_music_rounds },
    { "game_options", test_game_options },
    { "game_draw_guards", test_game_draw_guards }
};

int main(void)
{
    return den_test_run("games", cases, sizeof(cases) / sizeof(cases[0]));
}
