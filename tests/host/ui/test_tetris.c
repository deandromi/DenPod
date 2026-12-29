/* test_tetris.c — host suite for den_ui_tetris.
 *
 * Covers the 7-bag distribution, wheel movement and wall bounds, rotation
 * with the horizontal wall kicks (and refusal when no kick fits), hard drop
 * with its bonus, single/double/triple/tetris line clears with classic
 * scoring and level advance, gravity ticks, the game-over lock and restart,
 * the ghost option, the snapshot round-trip and corrupt-snapshot refusal,
 * and rendering onto a 320x240 frame. Host code may divide; the module may
 * not.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_tetris.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_rgb565 saved[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

static void setup_frame(void)
{
    uint32_t i;
    for (i = 0u; i < DEN_FB_PIXELS; i++) pixels[i] = 0u;
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static uint32_t count_nonzero_pixels(void)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < DEN_FB_PIXELS; i++)
        if (pixels[i] != 0u) n++;
    return n;
}

/* --- board helpers (host side; division is allowed here) ------------------- */

static void clear_board(den_ui_tetris *g)
{
    uint32_t i;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) g->board[i] = 0u;
}

static uint32_t board_count(const den_ui_tetris *g)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++)
        if (g->board[i] != 0u) n++;
    return n;
}

static uint32_t board_min_col(const den_ui_tetris *g)
{
    uint32_t i, best = DEN_UI_TETRIS_COLS;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) {
        if (g->board[i] != 0u) {
            uint32_t col = i % DEN_UI_TETRIS_COLS;
            if (col < best) best = col;
        }
    }
    return best;
}

static uint32_t board_max_col(const den_ui_tetris *g)
{
    uint32_t i, best = 0u;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) {
        if (g->board[i] != 0u) {
            uint32_t col = i % DEN_UI_TETRIS_COLS;
            if (col > best) best = col;
        }
    }
    return best;
}

static void fill_rows(den_ui_tetris *g, uint32_t r0, uint32_t r1, uint8_t v)
{
    uint32_t r, c;
    for (r = r0; r <= r1; r++)
        for (c = 0u; c < DEN_UI_TETRIS_COLS; c++)
            g->board[r * DEN_UI_TETRIS_COLS + c] = v;
}

static void clear_cells(den_ui_tetris *g, uint32_t r0, uint32_t r1,
                        uint32_t c0, uint32_t c1)
{
    uint32_t r, c;
    for (r = r0; r <= r1; r++)
        for (c = c0; c <= c1; c++)
            g->board[r * DEN_UI_TETRIS_COLS + c] = 0u;
}

static void set_piece(den_ui_tetris *g, uint8_t kind, uint8_t rot,
                      int8_t x, int8_t y)
{
    g->active_kind = kind;
    g->active_rot = rot;
    g->active_x = x;
    g->active_y = y;
}

/* --- tests ------------------------------------------------------------------- */

static int test_init_and_status(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 42u);
    CHECK_EQ(g.score, 0u);
    CHECK_EQ(g.best, 0u);
    CHECK_EQ(g.lines, 0u);
    CHECK_EQ(g.level, 1u);
    CHECK_EQ(g.ghost, 1u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.active_rot, 0u);
    CHECK_EQ(g.active_x, 3);
    CHECK_EQ(g.active_y, 0);
    CHECK(g.active_kind < DEN_UI_TETRIS_KINDS);
    CHECK(g.next_kind < DEN_UI_TETRIS_KINDS);
    CHECK_EQ(board_count(&g), 0u);
    CHECK_EQ(den_ui_tetris_is_over(&g), 0u);
    CHECK_STR(den_ui_tetris_status(&g), "0 pts");
    CHECK_STR(g.score_text, "0");
    CHECK_STR(g.lines_text, "0");
    CHECK_STR(g.level_text, "1");
    /* NULL tolerance across the whole API. */
    CHECK_EQ(den_ui_tetris_is_over(NULL), 0u);
    CHECK_STR(den_ui_tetris_status(NULL), "");
    CHECK_EQ(den_ui_tetris_set_ghost(NULL, 0u), 0u);
    CHECK_EQ(den_ui_tetris_tick(NULL, 100u), 0u);
    den_ui_tetris_init(NULL, 1u);
    den_ui_tetris_new_game(NULL, 1u);
    den_ui_tetris_wheel(NULL, 1);
    den_ui_tetris_press_center(NULL);
    den_ui_tetris_press_play(NULL);
    return 0;
}

static int test_seven_bag(void)
{
    den_ui_tetris g;
    uint32_t group, i;
    den_ui_tetris_init(&g, 1234u);
    /* Four consecutive bags: every group of seven deals each kind once. */
    for (group = 0u; group < 4u; group++) {
        uint32_t seen = 0u;
        for (i = 0u; i < 7u; i++) {
            uint32_t kind = (uint32_t)g.active_kind;
            CHECK(kind < DEN_UI_TETRIS_KINDS);
            CHECK((seen & (1u << kind)) == 0u); /* no repeat inside a bag */
            seen |= (1u << kind);
            clear_board(&g); /* keep the well empty so play never ends */
            den_ui_tetris_press_play(&g);
            CHECK_EQ(g.over, 0u);
        }
        CHECK_EQ(seen, 0x7Fu); /* all seven kinds appeared */
    }
    return 0;
}

static int test_shapes_lock_four_cells(void)
{
    den_ui_tetris g;
    uint8_t kind, rot;
    den_ui_tetris_init(&g, 7u);
    /* Every kind in every rotation locks exactly four cells on an open board. */
    for (kind = 0u; kind < DEN_UI_TETRIS_KINDS; kind++) {
        for (rot = 0u; rot < 4u; rot++) {
            clear_board(&g);
            g.over = 0u;
            set_piece(&g, kind, rot, 3, 0);
            den_ui_tetris_press_play(&g);
            CHECK_EQ(board_count(&g), 4u);
            CHECK_EQ(g.over, 0u);
        }
    }
    return 0;
}

static int test_wheel_and_walls(void)
{
    den_ui_tetris g;
    int8_t x_before;
    uint32_t i;

    den_ui_tetris_init(&g, 99u);
    clear_board(&g);

    /* Wheel left until the piece rests against the left wall. */
    for (i = 0u; i < 15u; i++) den_ui_tetris_wheel(&g, -1);
    x_before = g.active_x;
    den_ui_tetris_wheel(&g, -1);
    CHECK_EQ(g.active_x, x_before); /* blocked: no further move */
    den_ui_tetris_press_play(&g);
    CHECK_EQ(board_count(&g), 4u);
    CHECK_EQ(board_min_col(&g), 0u); /* the piece touched the left wall */

    /* Fresh game: wheel right until the right wall. */
    den_ui_tetris_new_game(&g, 99u);
    clear_board(&g);
    for (i = 0u; i < 15u; i++) den_ui_tetris_wheel(&g, 1);
    x_before = g.active_x;
    den_ui_tetris_wheel(&g, 1);
    CHECK_EQ(g.active_x, x_before);
    den_ui_tetris_press_play(&g);
    CHECK_EQ(board_count(&g), 4u);
    CHECK_EQ(board_max_col(&g), 9u); /* touched the right wall */

    /* A zero delta does nothing; a multi-notch delta moves several columns. */
    den_ui_tetris_new_game(&g, 99u);
    clear_board(&g);
    x_before = g.active_x;
    den_ui_tetris_wheel(&g, 0);
    CHECK_EQ(g.active_x, x_before);
    den_ui_tetris_wheel(&g, 2);
    CHECK(g.active_x > x_before);

    /* The wheel is inert on a finished game. */
    g.over = 1u;
    x_before = g.active_x;
    den_ui_tetris_wheel(&g, -1);
    CHECK_EQ(g.active_x, x_before);
    return 0;
}

static int test_rotation_and_wall_kick(void)
{
    den_ui_tetris g, g2;
    den_ui_tetris_snapshot snap;
    uint8_t kind;

    den_ui_tetris_init(&g, 5u);

    /* Every kind rotates clockwise on an open board, and the rotated
     * position is legal (the snapshot restore oracle agrees). */
    for (kind = 0u; kind < DEN_UI_TETRIS_KINDS; kind++) {
        clear_board(&g);
        g.over = 0u;
        set_piece(&g, kind, 0u, 3, 0);
        den_ui_tetris_press_center(&g);
        CHECK_EQ(g.active_rot, 1u);
        den_ui_tetris_export(&g, &snap);
        den_ui_tetris_init(&g2, 1u);
        CHECK_EQ(den_ui_tetris_restore(&g2, &snap), 1u);
    }

    /* Left wall kick: a vertical I against the left wall rotates to
     * horizontal only via the +2 kick. */
    clear_board(&g);
    g.over = 0u;
    set_piece(&g, 0u, 1u, -2, 0); /* I vertical, cells in board column 0 */
    den_ui_tetris_press_center(&g);
    CHECK_EQ(g.active_rot, 2u);
    CHECK_EQ(g.active_x, 0);      /* kicked right by two */

    /* Right wall kick: a vertical I against the right wall kicks left by 2. */
    clear_board(&g);
    g.over = 0u;
    set_piece(&g, 0u, 3u, 8, 0);  /* I vertical (rot 3), cells in column 9 */
    den_ui_tetris_press_center(&g);
    CHECK_EQ(g.active_rot, 0u);
    CHECK_EQ(g.active_x, 6);      /* kicked left by two */

    /* No kick fits: a horizontal I in a one-row pocket cannot stand up. */
    clear_board(&g);
    fill_rows(&g, 0u, 19u, 1u);
    clear_cells(&g, 19u, 19u, 3u, 6u); /* a four-wide slot on the bottom row */
    g.over = 0u;
    set_piece(&g, 0u, 0u, 3, 18); /* I horizontal sitting in the slot */
    den_ui_tetris_press_center(&g);
    CHECK_EQ(g.active_rot, 0u);   /* refused: no kick fits */
    CHECK_EQ(g.active_x, 3);
    return 0;
}

static int test_hard_drop(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 77u);
    clear_board(&g);
    g.score = 0u;
    g.best = 0u;
    g.over = 0u;
    set_piece(&g, 1u, 0u, 3, 0); /* O piece at the top */
    den_ui_tetris_press_play(&g);
    /* O is two rows tall: it falls 18 rows and lands on rows 18-19. */
    CHECK_EQ(g.score, 36u);       /* two points per row x 18 rows */
    CHECK_EQ(g.best, 36u);
    CHECK_EQ(board_count(&g), 4u);
    CHECK_EQ(g.board[18u * DEN_UI_TETRIS_COLS + 4u], 2u); /* kind 1 + 1 */
    CHECK_EQ(g.board[18u * DEN_UI_TETRIS_COLS + 5u], 2u);
    CHECK_EQ(g.board[19u * DEN_UI_TETRIS_COLS + 4u], 2u);
    CHECK_EQ(g.board[19u * DEN_UI_TETRIS_COLS + 5u], 2u);
    CHECK_EQ(g.lines, 0u);
    CHECK_EQ(g.over, 0u);
    CHECK_STR(den_ui_tetris_status(&g), "36 pts");
    return 0;
}

static int test_line_clears_and_scoring(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 11u);

    /* Single: O fills the last two cells of the bottom row. */
    clear_board(&g);
    g.score = 0u; g.lines = 0u; g.level = 1u; g.over = 0u;
    fill_rows(&g, 19u, 19u, 3u);
    clear_cells(&g, 19u, 19u, 4u, 5u);
    set_piece(&g, 1u, 0u, 3, 0);
    den_ui_tetris_press_play(&g);
    CHECK_EQ(g.lines, 1u);
    CHECK_EQ(g.level, 1u);
    CHECK_EQ(g.score, 136u); /* 36 drop bonus + 100 x level 1 */
    CHECK_EQ(board_count(&g), 2u); /* the O's top row shifted down */
    CHECK_EQ(g.board[19u * DEN_UI_TETRIS_COLS + 4u], 2u);
    CHECK_EQ(g.board[19u * DEN_UI_TETRIS_COLS + 5u], 2u);

    /* Double: O completes the bottom two rows. */
    clear_board(&g);
    g.score = 0u; g.lines = 0u; g.level = 1u; g.over = 0u;
    fill_rows(&g, 18u, 19u, 3u);
    clear_cells(&g, 18u, 19u, 4u, 5u);
    set_piece(&g, 1u, 0u, 3, 0);
    den_ui_tetris_press_play(&g);
    CHECK_EQ(g.lines, 2u);
    CHECK_EQ(g.score, 336u); /* 36 bonus + 300 x level 1 */
    CHECK_EQ(board_count(&g), 0u);

    /* Triple: a vertical I completes the bottom three rows. */
    clear_board(&g);
    g.score = 0u; g.lines = 0u; g.level = 1u; g.over = 0u;
    fill_rows(&g, 17u, 19u, 3u);
    clear_cells(&g, 17u, 19u, 4u, 4u);
    set_piece(&g, 0u, 1u, 2, 0); /* I vertical in board column 4 */
    den_ui_tetris_press_play(&g);
    CHECK_EQ(g.lines, 3u);
    CHECK_EQ(g.score, 532u); /* 32 bonus + 500 x level 1 */
    CHECK_EQ(board_count(&g), 1u); /* the I's top cell shifted to the bottom */
    CHECK_EQ(g.board[19u * DEN_UI_TETRIS_COLS + 4u], 1u);

    /* Tetris: a vertical I completes four rows at once. */
    clear_board(&g);
    g.score = 0u; g.lines = 0u; g.level = 1u; g.over = 0u;
    fill_rows(&g, 16u, 19u, 3u);
    clear_cells(&g, 16u, 19u, 4u, 4u);
    set_piece(&g, 0u, 1u, 2, 0);
    den_ui_tetris_press_play(&g);
    CHECK_EQ(g.lines, 4u);
    CHECK_EQ(g.score, 832u); /* 32 bonus + 800 x level 1 */
    CHECK_EQ(board_count(&g), 0u);
    return 0;
}

static int test_level_advance(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 21u);
    clear_board(&g);
    g.score = 0u;
    g.lines = 9u;
    g.level = 1u; /* consistent: level_for_lines(9) == 1 */
    g.over = 0u;
    fill_rows(&g, 19u, 19u, 3u);
    clear_cells(&g, 19u, 19u, 4u, 5u);
    set_piece(&g, 1u, 0u, 3, 0);
    den_ui_tetris_press_play(&g);
    /* The clear scores at level 1, then the level rises to 2. */
    CHECK_EQ(g.lines, 10u);
    CHECK_EQ(g.level, 2u);
    CHECK_EQ(g.score, 136u); /* 36 bonus + 100 x level 1 */
    CHECK_STR(g.level_text, "2");
    CHECK_STR(g.lines_text, "10");
    return 0;
}

static int test_tick_gravity(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 31u);
    clear_board(&g);
    g.over = 0u;
    set_piece(&g, 1u, 0u, 3, 0);

    /* Level 1 gravity is 700 ms: 699 ms is not enough, 700 ms drops one row. */
    CHECK_EQ(den_ui_tetris_tick(&g, 699u), 0u);
    CHECK_EQ(g.active_y, 0);
    CHECK_EQ(den_ui_tetris_tick(&g, 1u), 1u);
    CHECK_EQ(g.active_y, 1);

    /* A piece that cannot fall locks and spawns on the next interval. */
    clear_board(&g);
    g.over = 0u;
    set_piece(&g, 1u, 0u, 3, 18); /* O resting on the floor */
    g.fall_accum = 0u;
    CHECK_EQ(den_ui_tetris_tick(&g, 700u), 1u);
    CHECK_EQ(board_count(&g), 4u); /* it locked */
    CHECK_EQ(g.over, 0u);

    /* No ticking once the game is over. */
    g.over = 1u;
    CHECK_EQ(den_ui_tetris_tick(&g, 700u), 0u);
    return 0;
}

static int test_game_over_and_restart(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 55u);
    clear_board(&g);
    g.score = 0u;
    g.best = 0u;
    g.over = 0u;
    /* Block the spawn zone without completing any row: a full row would be
     * cleared on the lock and the spawn would no longer collide. Every piece
     * appears in rows 0-1, columns 3-6. */
    {
        uint32_t c;
        for (c = 3u; c <= 6u; c++) {
            g.board[0u * DEN_UI_TETRIS_COLS + c] = 1u;
            g.board[1u * DEN_UI_TETRIS_COLS + c] = 1u;
        }
    }
    set_piece(&g, 1u, 0u, 3, 10);  /* an O piece in the open middle */
    den_ui_tetris_press_play(&g);  /* locks low, then the spawn collides */
    CHECK_EQ(g.over, 1u);
    CHECK_EQ(den_ui_tetris_is_over(&g), 1u);
    CHECK_EQ(g.score, 16u);        /* 8 rows dropped x 2 */
    CHECK_EQ(g.best, 16u);
    CHECK_STR(g.status_text, "Over 16");

    /* Centre restarts a finished game and keeps the best score. */
    den_ui_tetris_press_center(&g);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.score, 0u);
    CHECK_EQ(board_count(&g), 0u);
    CHECK_EQ(g.best, 16u);
    CHECK_STR(den_ui_tetris_status(&g), "0 pts");

    /* Play restarts too. */
    g.over = 1u;
    g.score = 5u;
    den_ui_tetris_press_play(&g);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.score, 0u);
    return 0;
}

static int test_ghost_option(void)
{
    den_ui_tetris g;
    den_ui_tetris_init(&g, 61u);
    CHECK_EQ(g.ghost, 1u); /* default on */
    CHECK_EQ(den_ui_tetris_set_ghost(&g, 0u), 1u);
    CHECK_EQ(g.ghost, 0u);
    CHECK_EQ(den_ui_tetris_set_ghost(&g, 1u), 1u);
    CHECK_EQ(g.ghost, 1u);
    CHECK_EQ(den_ui_tetris_set_ghost(&g, 2u), 0u); /* refused */
    CHECK_EQ(g.ghost, 1u);                         /* unchanged */
    return 0;
}

static int test_snapshot_round_trip(void)
{
    den_ui_tetris g, g2;
    den_ui_tetris_snapshot snap;
    uint32_t i;

    den_ui_tetris_init(&g, 2024u);
    (void)den_ui_tetris_set_ghost(&g, 0u);
    den_ui_tetris_wheel(&g, -1);
    den_ui_tetris_press_center(&g);
    den_ui_tetris_press_play(&g);
    den_ui_tetris_wheel(&g, 2);
    den_ui_tetris_press_play(&g);

    den_ui_tetris_export(&g, &snap);
    den_ui_tetris_init(&g2, 999u); /* a different state */
    CHECK_EQ(den_ui_tetris_restore(&g2, &snap), 1u);

    CHECK_EQ(g2.score, g.score);
    CHECK_EQ(g2.best, g.best);
    CHECK_EQ(g2.lines, g.lines);
    CHECK_EQ(g2.level, g.level);
    CHECK_EQ(g2.ghost, g.ghost);
    CHECK_EQ(g2.over, g.over);
    CHECK_EQ(g2.active_kind, g.active_kind);
    CHECK_EQ(g2.active_rot, g.active_rot);
    CHECK_EQ(g2.active_x, g.active_x);
    CHECK_EQ(g2.active_y, g.active_y);
    CHECK_EQ(g2.next_kind, g.next_kind);
    CHECK_EQ(g2.bag_pos, g.bag_pos);
    CHECK_EQ(g2.rng.state, g.rng.state);
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++)
        CHECK_EQ(g2.board[i], g.board[i]);
    for (i = 0u; i < DEN_UI_TETRIS_BAG; i++)
        CHECK_EQ(g2.bag[i], g.bag[i]);
    CHECK_STR(g2.status_text, g.status_text);
    CHECK_STR(g2.score_text, g.score_text);

    /* The restored game plays on identically: the generator came across. */
    den_ui_tetris_press_play(&g);
    den_ui_tetris_press_play(&g2);
    CHECK_EQ(g2.score, g.score);
    CHECK_EQ(g2.active_kind, g.active_kind);
    CHECK_EQ(g2.next_kind, g.next_kind);
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++)
        CHECK_EQ(g2.board[i], g.board[i]);
    return 0;
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_tetris g, g2, before;
    den_ui_tetris_snapshot snap, bad;

    den_ui_tetris_init(&g, 8u);
    den_ui_tetris_press_play(&g); /* a live, non-trivial state */
    den_ui_tetris_export(&g, &snap);
    den_ui_tetris_init(&g2, 777u);

#define REFUSED(change)                                                   \
    do {                                                                  \
        memcpy(&bad, &snap, sizeof(bad));                                 \
        change;                                                           \
        memcpy(&before, &g2, sizeof(before));                             \
        CHECK_EQ(den_ui_tetris_restore(&g2, &bad), 0u);                   \
        CHECK(memcmp(&before, &g2, sizeof(before)) == 0);                 \
    } while (0)

    REFUSED(bad.magic[0] = (uint8_t)'X');
    REFUSED(bad.version = 2u);
    REFUSED(bad.ghost = 2u);
    REFUSED(bad.over = 2u);
    REFUSED(bad.active_kind = 7u);
    REFUSED(bad.next_kind = 7u);
    REFUSED(bad.active_rot = 4u);
    REFUSED(bad.bag_pos = 8u);
    REFUSED(bad.bag[0] = bad.bag[1]); /* duplicate: not a permutation */
    REFUSED(bad.bag[3] = 9u);         /* kind out of range */
    REFUSED(bad.level = 0u);
    REFUSED(bad.board[0] = 8u);       /* cell out of range */
    REFUSED(bad.active_x = 20);
    REFUSED(bad.active_y = 25);
    /* Level inconsistent with the line count. */
    REFUSED(bad.lines_le[0] = 0u; bad.lines_le[1] = 0u; bad.level = 2u);
#undef REFUSED

    /* A live game whose active piece sits inside locked cells is refused;
     * the same board is accepted once the game is marked over, which proves
     * the collision check is what refused it. */
    {
        uint32_t i;
        memcpy(&bad, &snap, sizeof(bad));
        for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) bad.board[i] = 1u;
        bad.over = 0u;
        memcpy(&before, &g2, sizeof(before));
        CHECK_EQ(den_ui_tetris_restore(&g2, &bad), 0u);
        CHECK(memcmp(&before, &g2, sizeof(before)) == 0);
        bad.over = 1u;
        CHECK_EQ(den_ui_tetris_restore(&g2, &bad), 1u);
    }
    return 0;
}

static int test_draw(void)
{
    den_ui_tetris g;
    den_ui_frame bare;
    uint8_t kind;

    setup_frame();
    den_ui_tetris_init(&g, 31u);

    bare.fb = NULL;
    CHECK_EQ(den_ui_tetris_draw(NULL, &g), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_tetris_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_tetris_draw(&bare, &g), DEN_ERR_STATE);

    CHECK_EQ(den_ui_tetris_draw(&frame, &g), DEN_OK);
    CHECK(count_nonzero_pixels() > 1000u);
    memcpy(saved, pixels, sizeof(pixels));

    /* Locking a piece changes the board, so the frame must change. */
    den_ui_tetris_press_play(&g);
    setup_frame();
    CHECK_EQ(den_ui_tetris_draw(&frame, &g), DEN_OK);
    CHECK(memcmp(saved, pixels, sizeof(pixels)) != 0);

    /* Ghost off, and a finished game. */
    (void)den_ui_tetris_set_ghost(&g, 0u);
    CHECK_EQ(den_ui_tetris_draw(&frame, &g), DEN_OK);
    g.over = 1u;
    CHECK_EQ(den_ui_tetris_draw(&frame, &g), DEN_OK);

    /* Every kind in the preview and on the board. */
    for (kind = 0u; kind < DEN_UI_TETRIS_KINDS; kind++) {
        clear_board(&g);
        g.over = 0u;
        g.next_kind = kind;
        set_piece(&g, kind, 0u, 3, 0);
        CHECK_EQ(den_ui_tetris_draw(&frame, &g), DEN_OK);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    { "init_and_status", test_init_and_status },
    { "seven_bag", test_seven_bag },
    { "shapes_lock_four_cells", test_shapes_lock_four_cells },
    { "wheel_and_walls", test_wheel_and_walls },
    { "rotation_and_wall_kick", test_rotation_and_wall_kick },
    { "hard_drop", test_hard_drop },
    { "line_clears_and_scoring", test_line_clears_and_scoring },
    { "level_advance", test_level_advance },
    { "tick_gravity", test_tick_gravity },
    { "game_over_and_restart", test_game_over_and_restart },
    { "ghost_option", test_ghost_option },
    { "snapshot_round_trip", test_snapshot_round_trip },
    { "snapshot_refuses_corrupt", test_snapshot_refuses_corrupt },
    { "draw", test_draw }
};

int main(void)
{
    return den_test_run("tetris", cases, sizeof(cases) / sizeof(cases[0]));
}
