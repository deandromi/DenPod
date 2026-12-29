/* test_connect4.c — host suite for den_ui_connect4.
 *
 * Host code may use division; the module may not. The fixtures below use
 * row-major cells from the top, with gravity-valid supporters for diagonals.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_connect4.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static uint32_t at(uint32_t row, uint32_t col)
{
    return row * DEN_UI_CONNECT4_COLS + col;
}

static void setup_frame(void)
{
    uint32_t i;
    for (i = 0u; i < DEN_FB_PIXELS; i++) pixels[i] = 0u;
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static uint32_t nonzero_pixels(void)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < DEN_FB_PIXELS; i++) if (pixels[i] != 0u) n++;
    return n;
}

static void play(den_ui_connect4 *game, uint8_t column)
{
    game->cursor = column;
    den_ui_connect4_press_center(game);
}

static void quiet(den_ui_connect4 *game, uint32_t seed)
{
    den_ui_connect4_init(game, seed);
    game->hints = 0u;
    game->hint = DEN_UI_CONNECT4_NONE;
}

static void clear_win(den_ui_connect4 *game)
{
    uint32_t i;
    for (i = 0u; i < 4u; i++) game->win_cells[i] = DEN_UI_CONNECT4_NONE;
}

static int check_line(const den_ui_connect4 *game, const uint8_t expected[4])
{
    uint32_t i;
    for (i = 0u; i < 4u; i++) CHECK_EQ(game->win_cells[i], expected[i]);
    return 0;
}

static int test_gravity_and_full_column(void)
{
    den_ui_connect4 game;
    uint32_t i;
    quiet(&game, 5u);
    CHECK_EQ(game.moves, 0u);
    CHECK_EQ(game.turn, 1u);
    CHECK_EQ(game.cursor, 3u);
    CHECK_STR(den_ui_connect4_status(&game), "Your turn");
    play(&game, 2u);
    CHECK_EQ(game.cells[at(5u, 2u)], 1u);
    CHECK_EQ(game.cells[at(4u, 2u)], 0u);
    CHECK_EQ(game.turn, 2u);
    play(&game, 2u);
    CHECK_EQ(game.cells[at(4u, 2u)], 2u);
    CHECK_EQ(game.moves, 2u);
    for (i = 0u; i < 4u; i++) play(&game, 2u);
    CHECK_EQ(game.moves, 6u);
    CHECK_EQ(game.cells[at(0u, 2u)], 2u);
    CHECK(game.cursor != 2u); /* a full column is not a wheel stop */
    game.cursor = 2u;
    den_ui_connect4_wheel(&game, 1);
    CHECK_EQ(game.cursor, 3u);
    game.cursor = 2u;
    den_ui_connect4_wheel(&game, -1);
    CHECK_EQ(game.cursor, 1u);
    {
        uint8_t before = game.moves;
        game.cursor = 2u;
        den_ui_connect4_press_center(&game);
        CHECK_EQ(game.moves, before); /* Centre never drops into a full column */
    }
    den_ui_connect4_wheel(NULL, 1);
    den_ui_connect4_press_center(NULL);
    return 0;
}

static int test_horizontal_win(void)
{
    den_ui_connect4 game, restored;
    den_ui_connect4_snapshot snap, bad;
    static const uint8_t expected[4] = {35u, 36u, 37u, 38u};
    quiet(&game, 11u);
    play(&game, 0u); play(&game, 6u);
    play(&game, 1u); play(&game, 6u);
    play(&game, 2u); play(&game, 5u);
    play(&game, 3u);
    CHECK_EQ(game.result, (uint8_t)DEN_UI_CONNECT4_P1_WIN);
    CHECK_EQ(den_ui_connect4_is_over(&game), 1u);
    CHECK_STR(den_ui_connect4_status(&game), "Player 1 wins");
    CHECK_EQ(check_line(&game, expected), 0);
    CHECK_EQ(den_ui_connect4_export(&game, &snap), 1u);
    quiet(&restored, 99u);
    CHECK_EQ(den_ui_connect4_restore(&restored, &snap), 1u);
    CHECK_EQ(restored.result, game.result);
    CHECK(memcmp(restored.cells, game.cells, sizeof game.cells) == 0);
    CHECK_EQ(check_line(&restored, expected), 0);
    bad = snap;
    bad.win_cells[0] = expected[0];
    bad.win_cells[1] = expected[0];
    bad.win_cells[2] = expected[0];
    bad.win_cells[3] = expected[0];
    CHECK_EQ(den_ui_connect4_restore(&restored, &bad), 0);
    return 0;
}

static int test_vertical_win(void)
{
    den_ui_connect4 game;
    static const uint8_t expected[4] = {14u, 21u, 28u, 35u};
    quiet(&game, 12u);
    play(&game, 0u); play(&game, 1u);
    play(&game, 0u); play(&game, 1u);
    play(&game, 0u); play(&game, 2u);
    play(&game, 0u);
    CHECK_EQ(game.result, (uint8_t)DEN_UI_CONNECT4_P1_WIN);
    CHECK_EQ(check_line(&game, expected), 0);
    return 0;
}

static void diagonal_fixture(den_ui_connect4 *game, uint8_t mirror)
{
    quiet(game, 13u);
    if (mirror == 0u) {
        game->cells[at(2u, 0u)] = 1u;
        game->cells[at(3u, 1u)] = 1u;
        game->cells[at(4u, 2u)] = 1u;
        game->cells[at(3u, 0u)] = 2u;
        game->cells[at(4u, 0u)] = 2u;
        game->cells[at(5u, 0u)] = 2u;
        game->cells[at(4u, 1u)] = 2u;
        game->cells[at(5u, 1u)] = 2u;
        game->cells[at(5u, 2u)] = 2u;
    } else {
        game->cells[at(2u, 6u)] = 1u;
        game->cells[at(3u, 5u)] = 1u;
        game->cells[at(4u, 4u)] = 1u;
        game->cells[at(3u, 6u)] = 2u;
        game->cells[at(4u, 6u)] = 2u;
        game->cells[at(5u, 6u)] = 2u;
        game->cells[at(4u, 5u)] = 2u;
        game->cells[at(5u, 5u)] = 2u;
        game->cells[at(5u, 4u)] = 2u;
    }
    game->moves = 9u;
    game->turn = 1u;
    game->cursor = 3u;
    game->result = 0u;
    clear_win(game);
}

static int test_both_diagonals(void)
{
    den_ui_connect4 game;
    static const uint8_t down_right[4] = {14u, 22u, 30u, 38u};
    static const uint8_t down_left[4] = {20u, 26u, 32u, 38u};
    diagonal_fixture(&game, 0u);
    den_ui_connect4_press_center(&game);
    CHECK_EQ(game.result, (uint8_t)DEN_UI_CONNECT4_P1_WIN);
    CHECK_EQ(check_line(&game, down_right), 0);
    diagonal_fixture(&game, 1u);
    den_ui_connect4_press_center(&game);
    CHECK_EQ(game.result, (uint8_t)DEN_UI_CONNECT4_P1_WIN);
    CHECK_EQ(check_line(&game, down_left), 0);
    return 0;
}

static int test_draw_and_restart(void)
{
    /* A verified full board with no horizontal, vertical, or diagonal four.
     * Removing its top-left disc leaves a legal 41-move position; Player 2
     * fills that last cell and the game is a draw. */
    static const uint8_t full[DEN_UI_CONNECT4_CELLS] = {
        2u, 1u, 1u, 2u, 2u, 2u, 1u,
        1u, 2u, 2u, 2u, 1u, 2u, 2u,
        2u, 1u, 1u, 2u, 1u, 2u, 1u,
        1u, 2u, 2u, 1u, 2u, 1u, 1u,
        1u, 1u, 2u, 1u, 2u, 1u, 2u,
        2u, 1u, 2u, 1u, 2u, 1u, 1u
    };
    den_ui_connect4 game, restored;
    den_ui_connect4_snapshot snap;
    uint32_t i;
    quiet(&game, 14u);
    for (i = 0u; i < DEN_UI_CONNECT4_CELLS; i++) game.cells[i] = full[i];
    game.cells[0] = 0u;
    game.moves = 41u;
    game.turn = 2u;
    game.cursor = 0u;
    game.result = 0u;
    clear_win(&game);
    den_ui_connect4_press_center(&game);
    CHECK_EQ(game.moves, 42u);
    CHECK_EQ(game.cells[0], 2u);
    CHECK_EQ(game.result, (uint8_t)DEN_UI_CONNECT4_DRAW);
    CHECK_EQ(den_ui_connect4_is_over(&game), 1u);
    CHECK_STR(den_ui_connect4_status(&game), "Draw");
    CHECK_EQ(den_ui_connect4_export(&game, &snap), 1u);
    quiet(&restored, 98u);
    CHECK_EQ(den_ui_connect4_restore(&restored, &snap), 1u);
    CHECK_EQ(restored.result, (uint8_t)DEN_UI_CONNECT4_DRAW);
    CHECK_EQ(restored.moves, 42u);
    CHECK(memcmp(restored.cells, game.cells, sizeof game.cells) == 0);
    den_ui_connect4_press_play(&game);
    CHECK_EQ(game.result, 0u);
    CHECK_EQ(game.moves, 0u);
    CHECK_EQ(game.turn, 1u);
    return 0;
}

static void three_bottom(den_ui_connect4 *game, uint8_t side)
{
    quiet(game, 15u);
    game->cells[at(5u, 0u)] = side;
    game->cells[at(5u, 1u)] = side;
    game->cells[at(5u, 2u)] = side;
    game->moves = 3u;
    game->turn = 2u;
    game->cursor = 0u;
    game->result = 0u;
    clear_win(game);
}

static int test_hard_ai_tactics(void)
{
    den_ui_connect4 game;
    three_bottom(&game, 2u);
    CHECK_EQ(den_ui_connect4_set_opponent(&game, (uint8_t)DEN_UI_CONNECT4_HARD), 1u);
    CHECK_EQ(game.cells[at(5u, 3u)], 2u); /* take the immediate win */
    CHECK_EQ(game.result, (uint8_t)DEN_UI_CONNECT4_P2_WIN);
    CHECK_STR(den_ui_connect4_status(&game), "Lost");

    three_bottom(&game, 1u);
    CHECK_EQ(den_ui_connect4_set_opponent(&game, (uint8_t)DEN_UI_CONNECT4_HARD), 1u);
    CHECK_EQ(game.cells[at(5u, 3u)], 2u); /* block the immediate three */
    CHECK_EQ(game.result, 0u);
    CHECK_EQ(game.turn, 1u);
    CHECK_EQ(game.moves, 4u);
    CHECK_EQ(den_ui_connect4_set_opponent(&game, 4u), 0u);
    CHECK_EQ(den_ui_connect4_set_opponent(NULL, 0u), 0u);
    return 0;
}

static int test_ai_determinism(void)
{
    den_ui_connect4 a, b;
    quiet(&a, 42u);
    quiet(&b, 42u);
    CHECK_EQ(den_ui_connect4_set_opponent(&a, (uint8_t)DEN_UI_CONNECT4_EASY), 1u);
    CHECK_EQ(den_ui_connect4_set_opponent(&b, (uint8_t)DEN_UI_CONNECT4_EASY), 1u);
    play(&a, 3u);
    play(&b, 3u);
    CHECK_EQ(a.moves, 2u);
    CHECK_EQ(a.turn, 1u);
    CHECK(memcmp(a.cells, b.cells, sizeof a.cells) == 0);
    CHECK_EQ(a.rng.state, b.rng.state);

    quiet(&a, 7u);
    quiet(&b, 7u);
    den_ui_connect4_set_opponent(&a, (uint8_t)DEN_UI_CONNECT4_MEDIUM);
    den_ui_connect4_set_opponent(&b, (uint8_t)DEN_UI_CONNECT4_MEDIUM);
    play(&a, 3u);
    play(&b, 3u);
    CHECK(memcmp(a.cells, b.cells, sizeof a.cells) == 0);

    quiet(&a, 7u);
    quiet(&b, 7u);
    den_ui_connect4_set_opponent(&a, (uint8_t)DEN_UI_CONNECT4_HARD);
    den_ui_connect4_set_opponent(&b, (uint8_t)DEN_UI_CONNECT4_HARD);
    play(&a, 3u);
    play(&b, 3u);
    CHECK(memcmp(a.cells, b.cells, sizeof a.cells) == 0);
    CHECK_EQ(a.moves, 2u);
    return 0;
}

static int test_hint_and_play(void)
{
    den_ui_connect4 game;
    quiet(&game, 21u);
    game.hints = 1u;
    den_ui_connect4_press_play(&game);
    CHECK_EQ(game.hints, 0u);
    CHECK_EQ(game.hint, DEN_UI_CONNECT4_NONE);
    den_ui_connect4_press_play(&game);
    CHECK_EQ(game.hints, 1u);
    CHECK(game.hint < DEN_UI_CONNECT4_COLS);
    return 0;
}

static int test_snapshot_round_trip(void)
{
    den_ui_connect4 a, b;
    den_ui_connect4_snapshot snap;
    CHECK_EQ(sizeof(den_ui_connect4_snapshot), 59u);
    CHECK(sizeof(den_ui_connect4_snapshot) <= 96u);
    quiet(&a, 42u);
    den_ui_connect4_set_opponent(&a, (uint8_t)DEN_UI_CONNECT4_EASY);
    play(&a, 3u);
    play(&a, 2u);
    a.rng.state = 0x12345678u;
    CHECK_EQ(den_ui_connect4_export(&a, &snap), 1u);
    CHECK_EQ(snap.rng_le[0], 0x78u);
    CHECK_EQ(snap.rng_le[1], 0x56u);
    CHECK_EQ(snap.rng_le[2], 0x34u);
    CHECK_EQ(snap.rng_le[3], 0x12u);
    quiet(&b, 2u);
    CHECK_EQ(den_ui_connect4_restore(&b, &snap), 1u);
    CHECK(memcmp(a.cells, b.cells, sizeof a.cells) == 0);
    CHECK_EQ(a.turn, b.turn);
    CHECK_EQ(a.cursor, b.cursor);
    CHECK_EQ(a.opponent, b.opponent);
    CHECK_EQ(a.result, b.result);
    CHECK_EQ(a.moves, b.moves);
    CHECK_EQ(a.rng.state, b.rng.state);
    CHECK_STR(den_ui_connect4_status(&b), den_ui_connect4_status(&a));
    play(&a, 1u);
    play(&b, 1u);
    CHECK(memcmp(a.cells, b.cells, sizeof a.cells) == 0);
    CHECK_EQ(den_ui_connect4_export(NULL, &snap), 0u);
    CHECK_EQ(den_ui_connect4_export(&a, NULL), 0u);
    CHECK_EQ(den_ui_connect4_restore(NULL, &snap), 0u);
    CHECK_EQ(den_ui_connect4_restore(&b, NULL), 0u);
    return 0;
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_connect4 a, b;
    den_ui_connect4_snapshot snap, bad;
    uint8_t cells_before[DEN_UI_CONNECT4_CELLS];
    quiet(&a, 31u);
    play(&a, 0u);
    den_ui_connect4_export(&a, &snap);
    quiet(&b, 2u);
    b.moves = 77u;
    b.cursor = 6u;
    b.rng.state = 0xDEADBEEFu;
    memcpy(cells_before, b.cells, sizeof cells_before);

#define REFUSED(expr)                                                       \
    do {                                                                    \
        bad = snap;                                                         \
        expr;                                                               \
        CHECK_EQ(den_ui_connect4_restore(&b, &bad), 0u);                   \
        CHECK_EQ(b.moves, 77u);                                             \
        CHECK_EQ(b.cursor, 6u);                                             \
        CHECK_EQ(b.rng.state, 0xDEADBEEFu);                                \
        CHECK(memcmp(b.cells, cells_before, sizeof cells_before) == 0);     \
    } while (0)

    REFUSED(bad.magic[0] = (uint8_t)'X');
    REFUSED(bad.version = 2u);
    REFUSED(bad.turn = 0u);
    REFUSED(bad.cursor = 7u);
    REFUSED(bad.opponent = 4u);
    REFUSED(bad.result = 4u);
    REFUSED(bad.moves = 2u);
    REFUSED(bad.cells[35] = 3u);
    REFUSED((bad.cells[0] = 2u, bad.cells[35] = 0u)); /* floating disc */
    REFUSED(bad.flags = 2u);
    REFUSED(bad.win_cells[0] = 0u);
#undef REFUSED
    return 0;
}

static int test_draw_frame(void)
{
    den_ui_connect4 game;
    den_ui_frame bare;
    setup_frame();
    quiet(&game, 5u);
    bare.fb = NULL;
    bare.palette = NULL;
    CHECK_EQ(DEN_FB_W, 320u);
    CHECK_EQ(DEN_FB_H, 240u);
    CHECK_EQ(den_ui_connect4_draw(NULL, &game), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_connect4_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_connect4_draw(&bare, &game), DEN_ERR_STATE);
    CHECK_EQ(den_ui_connect4_draw(&frame, &game), DEN_OK);
    CHECK(nonzero_pixels() > 1000u);
    play(&game, 0u); play(&game, 6u);
    play(&game, 1u); play(&game, 6u);
    play(&game, 2u); play(&game, 5u);
    play(&game, 3u);
    CHECK_EQ(den_ui_connect4_draw(&frame, &game), DEN_OK);
    CHECK(nonzero_pixels() > 1000u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"gravity_and_full_column", test_gravity_and_full_column},
    {"horizontal_win", test_horizontal_win},
    {"vertical_win", test_vertical_win},
    {"both_diagonals", test_both_diagonals},
    {"draw_and_restart", test_draw_and_restart},
    {"hard_ai_tactics", test_hard_ai_tactics},
    {"ai_determinism", test_ai_determinism},
    {"hint_and_play", test_hint_and_play},
    {"snapshot_round_trip", test_snapshot_round_trip},
    {"snapshot_refuses_corrupt", test_snapshot_refuses_corrupt},
    {"draw_frame", test_draw_frame}
};

int main(void)
{
    return den_test_run("connect4", cases, sizeof(cases) / sizeof(cases[0]));
}
