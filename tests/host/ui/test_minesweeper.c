/* test_minesweeper.c — host suite for den_ui_minesweeper.
 *
 * Covers the difficulties, the safe first click (mines never in its 3x3),
 * mine-count and adjacent-count consistency, the iterative flood fill's
 * completeness invariant, flags, chording (including detonation), win and
 * loss detection, the snapshot round-trip and corrupt-snapshot refusal, and
 * rendering onto a 320x240 frame. Host code may divide; the module may not.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_minesweeper.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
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

static uint32_t mine_count(const den_ui_minesweeper *g)
{
    uint32_t i, n = 0u, cells = den_ui_minesweeper_cells(g);
    for (i = 0u; i < cells; i++)
        if ((g->cell[i] & DEN_UI_MINES_MINE) != 0u) n++;
    return n;
}

static uint32_t revealed_count(const den_ui_minesweeper *g)
{
    uint32_t i, n = 0u, cells = den_ui_minesweeper_cells(g);
    for (i = 0u; i < cells; i++)
        if ((g->cell[i] & DEN_UI_MINES_REVEALED) != 0u) n++;
    return n;
}

/* Host-side neighbour walk (division is allowed here). */
static uint32_t neighbour(const den_ui_minesweeper *g, uint32_t i, int dr, int dc,
                          uint32_t *out)
{
    uint32_t cols = g->cols;
    int r = (int)(i / cols) + dr;
    int c = (int)(i % cols) + dc;
    if (r < 0 || c < 0 || r >= (int)DEN_UI_MINES_ROWS || c >= (int)cols) return 0u;
    *out = (uint32_t)r * cols + (uint32_t)c;
    return 1u;
}

static int test_difficulties(void)
{
    den_ui_minesweeper g;

    den_ui_minesweeper_init(&g, 11u);
    CHECK_EQ(g.difficulty, (uint8_t)DEN_UI_MINES_EASY);
    CHECK_EQ(g.cols, 8u);
    CHECK_EQ(g.mines, 10u);
    CHECK_EQ(den_ui_minesweeper_cells(&g), 64u);
    CHECK_EQ(g.started, 0u);
    CHECK_EQ(g.cursor, 0u);
    CHECK_EQ(g.first, 0xFFu);
    CHECK_STR(den_ui_minesweeper_status(&g), "Easy");
    CHECK_STR(g.count_text, "Mines 10");
    CHECK_EQ(den_ui_minesweeper_is_over(&g), 0u);

    CHECK_EQ(den_ui_minesweeper_set_difficulty(&g, (uint8_t)DEN_UI_MINES_MEDIUM), 1u);
    CHECK_EQ(g.cols, 10u);
    CHECK_EQ(g.mines, 16u);
    CHECK_EQ(den_ui_minesweeper_cells(&g), 80u);
    CHECK_STR(den_ui_minesweeper_status(&g), "Medium");
    CHECK_STR(g.count_text, "Mines 16");

    CHECK_EQ(den_ui_minesweeper_set_difficulty(&g, (uint8_t)DEN_UI_MINES_HARD), 1u);
    CHECK_EQ(g.cols, 12u);
    CHECK_EQ(g.mines, 24u);
    CHECK_EQ(den_ui_minesweeper_cells(&g), 96u);
    CHECK_STR(den_ui_minesweeper_status(&g), "Hard");

    CHECK_EQ(den_ui_minesweeper_set_difficulty(&g, 3u), 0u);
    CHECK_EQ(g.cols, 12u); /* unchanged */
    CHECK_EQ(den_ui_minesweeper_set_difficulty(NULL, 0u), 0u);
    return 0;
}

static int test_first_click_safe(void)
{
    den_ui_minesweeper g;
    uint32_t i, n, cells;

    den_ui_minesweeper_init(&g, 2024u);
    g.cursor = 0u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.started, 1u);
    CHECK_EQ(g.first, 0u);
    CHECK_EQ(mine_count(&g), 10u);
    CHECK((g.cell[0] & DEN_UI_MINES_MINE) == 0u);
    CHECK((g.cell[0] & DEN_UI_MINES_REVEALED) != 0u);
    /* The whole 3x3 around the first click is mine-free (cells 0,1,8,9). */
    for (i = 0u; i < 64u; i++) {
        uint32_t r = i / 8u, c = i % 8u;
        if (r <= 1u && c <= 1u)
            CHECK((g.cell[i] & DEN_UI_MINES_MINE) == 0u);
    }
    /* Every stored adjacent count matches a host recount. */
    cells = den_ui_minesweeper_cells(&g);
    for (i = 0u; i < cells; i++) {
        uint32_t count = 0u;
        int dr, dc;
        for (dr = -1; dr <= 1; dr++)
            for (dc = -1; dc <= 1; dc++) {
                if (dr == 0 && dc == 0) continue;
                if (neighbour(&g, i, dr, dc, &n) != 0u &&
                    (g.cell[n] & DEN_UI_MINES_MINE) != 0u) count++;
            }
        CHECK_EQ((uint32_t)g.cell[i] >> DEN_UI_MINES_ADJ_SHIFT, count);
    }
    /* Same seed, same first click: the same minefield. */
    {
        den_ui_minesweeper a, b;
        den_ui_minesweeper_init(&a, 77u);
        den_ui_minesweeper_init(&b, 77u);
        a.cursor = 27u;
        b.cursor = 27u;
        den_ui_minesweeper_press_center(&a);
        den_ui_minesweeper_press_center(&b);
        CHECK(memcmp(a.cell, b.cell, sizeof a.cell) == 0);
    }
    return 0;
}

static int test_flood_fill_complete(void)
{
    den_ui_minesweeper g;
    uint32_t i, n, cells, seed;
    int found = 0;

    /* Find a seed whose opening click opens a region, so the invariant
     * below actually has something to check. */
    for (seed = 1u; seed < 60u && found == 0; seed++) {
        den_ui_minesweeper_init(&g, seed);
        g.cursor = 0u;
        den_ui_minesweeper_press_center(&g);
        if (revealed_count(&g) > 4u) found = 1;
    }
    CHECK(found);
    /* Open a few more cells; every revealed zero must have all neighbours
     * revealed — the flood fill's completeness invariant. */
    for (i = 17u; i < 64u; i += 17u) {
        g.cursor = (uint8_t)i;
        if (den_ui_minesweeper_is_over(&g) == 0u)
            den_ui_minesweeper_press_center(&g);
    }
    cells = den_ui_minesweeper_cells(&g);
    CHECK(revealed_count(&g) > 4u);
    for (i = 0u; i < cells; i++) {
        int dr, dc;
        if ((g.cell[i] & DEN_UI_MINES_REVEALED) == 0u) continue;
        if (((uint32_t)g.cell[i] >> DEN_UI_MINES_ADJ_SHIFT) != 0u) continue;
        for (dr = -1; dr <= 1; dr++)
            for (dc = -1; dc <= 1; dc++) {
                if (dr == 0 && dc == 0) continue;
                if (neighbour(&g, i, dr, dc, &n) != 0u)
                    CHECK((g.cell[n] & DEN_UI_MINES_REVEALED) != 0u);
            }
    }
    return 0;
}

static int test_flags_and_chord(void)
{
    den_ui_minesweeper g;

    den_ui_minesweeper_init(&g, 3u);
    /* Flag toggles and the counter follows. */
    g.cursor = 5u;
    den_ui_minesweeper_press_play(&g);
    CHECK((g.cell[5] & DEN_UI_MINES_FLAG) != 0u);
    CHECK_EQ(g.flags_used, 1u);
    CHECK_STR(g.count_text, "Mines 9");
    den_ui_minesweeper_press_play(&g);
    CHECK((g.cell[5] & DEN_UI_MINES_FLAG) == 0u);
    CHECK_EQ(g.flags_used, 0u);
    CHECK_STR(g.count_text, "Mines 10");
    /* A flagged cell cannot be revealed. */
    den_ui_minesweeper_press_play(&g);
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.started, 0u);
    CHECK((g.cell[5] & DEN_UI_MINES_REVEALED) == 0u);
    den_ui_minesweeper_press_play(&g); /* unflag */

    /* Craft a chord: cell 1 shows 1, cell 0 holds the mine and is flagged;
     * chording cell 1 opens its other neighbours. */
    memset(g.cell, 0, sizeof g.cell);
    g.started = 1u;
    g.first = 1u;
    g.cell[0] = DEN_UI_MINES_MINE | DEN_UI_MINES_FLAG;
    g.cell[1] = DEN_UI_MINES_REVEALED | (1u << DEN_UI_MINES_ADJ_SHIFT);
    g.flags_used = 1u;
    g.cursor = 1u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.lost, 0u);
    CHECK((g.cell[2] & DEN_UI_MINES_REVEALED) != 0u);
    CHECK((g.cell[8] & DEN_UI_MINES_REVEALED) != 0u);
    CHECK((g.cell[0] & DEN_UI_MINES_REVEALED) == 0u); /* flagged: untouched */
    CHECK_EQ(g.moves, 1u);

    /* Wrong flag count: the chord does nothing. */
    memset(g.cell, 0, sizeof g.cell);
    g.cell[0] = DEN_UI_MINES_MINE;
    g.cell[1] = DEN_UI_MINES_REVEALED | (1u << DEN_UI_MINES_ADJ_SHIFT);
    g.flags_used = 0u;
    g.moves = 0u;
    g.cursor = 1u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.moves, 0u);
    CHECK((g.cell[2] & DEN_UI_MINES_REVEALED) == 0u);

    /* A mis-flagged chord detonates the mine it opens. */
    memset(g.cell, 0, sizeof g.cell);
    g.cell[0] = DEN_UI_MINES_MINE | DEN_UI_MINES_FLAG; /* wrong flag */
    g.cell[2] = DEN_UI_MINES_MINE;                     /* the real mine */
    g.cell[1] = DEN_UI_MINES_REVEALED | (1u << DEN_UI_MINES_ADJ_SHIFT);
    g.flags_used = 1u;
    g.lost = 0u;
    g.boom = 0xFFu;
    g.cursor = 1u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.lost, 1u);
    CHECK_EQ(g.boom, 2u);
    CHECK_EQ(den_ui_minesweeper_is_over(&g), 1u);
    CHECK_STR(den_ui_minesweeper_status(&g), "Lost");
    return 0;
}

static int test_win_and_loss(void)
{
    den_ui_minesweeper g;
    uint32_t i;

    /* Loss: reveal a mine on a started board. */
    den_ui_minesweeper_init(&g, 9u);
    g.started = 1u;
    g.first = 63u;
    g.cell[10] = DEN_UI_MINES_MINE;
    g.cursor = 10u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.lost, 1u);
    CHECK_EQ(g.boom, 10u);
    CHECK_STR(den_ui_minesweeper_status(&g), "Lost");
    /* Centre on a finished board deals a fresh one. */
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.lost, 0u);
    CHECK_EQ(g.started, 0u);
    CHECK_EQ(g.boom, 0xFFu);
    CHECK_STR(den_ui_minesweeper_status(&g), "Easy");

    /* Win: every safe cell but one revealed, then open the last. */
    den_ui_minesweeper_init(&g, 9u);
    g.started = 1u;
    g.first = 63u;
    for (i = 0u; i < 10u; i++) g.cell[i] = DEN_UI_MINES_MINE;
    for (i = 10u; i < 63u; i++) g.cell[i] = DEN_UI_MINES_REVEALED;
    g.cell[63] = 0u;
    g.cursor = 63u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.won, 1u);
    CHECK_EQ(g.lost, 0u);
    CHECK_EQ(den_ui_minesweeper_is_over(&g), 1u);
    CHECK_STR(den_ui_minesweeper_status(&g), "Won");
    CHECK_EQ(revealed_count(&g), 54u);
    return 0;
}

static int test_wheel(void)
{
    den_ui_minesweeper g;

    den_ui_minesweeper_init(&g, 1u);
    den_ui_minesweeper_wheel(&g, -1);
    CHECK_EQ(g.cursor, 63u); /* wraps at the start */
    den_ui_minesweeper_wheel(&g, 1);
    CHECK_EQ(g.cursor, 0u);
    den_ui_minesweeper_wheel(&g, 1000); /* clamps to one traverse */
    CHECK_EQ(g.cursor, 63u);
    den_ui_minesweeper_set_difficulty(&g, (uint8_t)DEN_UI_MINES_HARD);
    CHECK_EQ(g.cursor, 0u); /* a new board recentres */
    den_ui_minesweeper_wheel(&g, -1);
    CHECK_EQ(g.cursor, 95u); /* wrapped within the 96-cell board */
    den_ui_minesweeper_wheel(&g, 1);
    CHECK_EQ(g.cursor, 0u);
    den_ui_minesweeper_wheel(NULL, 1); /* no crash */
    return 0;
}

static int test_snapshot_round_trip(void)
{
    den_ui_minesweeper a, b;
    den_ui_minesweeper_snapshot snap;

    CHECK(sizeof(den_ui_minesweeper_snapshot) <= 256u);
    den_ui_minesweeper_init(&a, 31u);
    den_ui_minesweeper_set_difficulty(&a, (uint8_t)DEN_UI_MINES_MEDIUM);
    a.cursor = 13u;
    den_ui_minesweeper_press_center(&a); /* first click: mines placed */
    a.cursor = 20u;
    den_ui_minesweeper_press_play(&a);   /* a flag */
    den_ui_minesweeper_export(&a, &snap);

    den_ui_minesweeper_init(&b, 2u);
    CHECK_EQ(den_ui_minesweeper_restore(&b, &snap), 1u);
    CHECK_EQ(b.difficulty, (uint8_t)DEN_UI_MINES_MEDIUM);
    CHECK_EQ(b.cols, 10u);
    CHECK_EQ(b.mines, 16u);
    CHECK_EQ(b.started, 1u);
    CHECK_EQ(b.cursor, 20u);
    CHECK_EQ(b.first, 13u);
    CHECK_EQ(b.flags_used, a.flags_used);
    CHECK_EQ(b.moves, a.moves);
    CHECK_EQ(b.rng.state, a.rng.state);
    CHECK(memcmp(b.cell, a.cell, sizeof b.cell) == 0);
    CHECK_STR(den_ui_minesweeper_status(&b), den_ui_minesweeper_status(&a));
    CHECK_STR(b.count_text, a.count_text);

    /* A fresh (unstarted) board round-trips too. */
    den_ui_minesweeper_init(&a, 4u);
    den_ui_minesweeper_export(&a, &snap);
    CHECK_EQ(den_ui_minesweeper_restore(&b, &snap), 1u);
    CHECK_EQ(b.started, 0u);
    CHECK_EQ(b.first, 0xFFu);
    CHECK_STR(den_ui_minesweeper_status(&b), "Easy");

    CHECK_EQ(den_ui_minesweeper_restore(NULL, &snap), 0u);
    CHECK_EQ(den_ui_minesweeper_restore(&b, NULL), 0u);
    return 0;
}

/* Host-side recomputation of every adjacent nibble, used to craft
 * count-consistent snapshots. */
static void recount(den_ui_minesweeper_snapshot *snap, uint32_t cols)
{
    uint32_t cells = cols * DEN_UI_MINES_ROWS, i, n;
    int dr, dc;
    for (i = 0u; i < cells; i++) {
        uint32_t count = 0u;
        uint32_t r = i / cols, c = i % cols;
        for (dr = -1; dr <= 1; dr++)
            for (dc = -1; dc <= 1; dc++) {
                int nr = (int)r + dr, nc = (int)c + dc;
                if (dr == 0 && dc == 0) continue;
                if (nr < 0 || nc < 0 || nr >= (int)DEN_UI_MINES_ROWS ||
                    nc >= (int)cols) continue;
                n = (uint32_t)nr * cols + (uint32_t)nc;
                if ((snap->cell[n] & DEN_UI_MINES_MINE) != 0u) count++;
            }
        snap->cell[i] = (uint8_t)((snap->cell[i] & 0x0Fu) |
                                  (uint8_t)(count << DEN_UI_MINES_ADJ_SHIFT));
    }
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_minesweeper a, b;
    den_ui_minesweeper_snapshot snap, bad;
    uint32_t moves_before;

    den_ui_minesweeper_init(&a, 31u);
    a.cursor = 13u;
    den_ui_minesweeper_press_center(&a);
    den_ui_minesweeper_export(&a, &snap);
    den_ui_minesweeper_init(&b, 2u);
    b.moves = 4242u;
    moves_before = b.moves;

#define REFUSED(expr)                                     \
    do {                                                  \
        bad = snap;                                       \
        expr;                                             \
        CHECK_EQ(den_ui_minesweeper_restore(&b, &bad), 0u); \
        CHECK_EQ(b.moves, moves_before);                  \
    } while (0)

    REFUSED(bad.magic[0] = (uint8_t)'X');
    REFUSED(bad.version = 2u);
    REFUSED(bad.difficulty = 3u);
    REFUSED(bad.flags = 0x80u);
    REFUSED(bad.cursor = 64u);  /* easy has 64 cells: index 64 is out */
    REFUSED(bad.first = 0xFFu); /* started board needs its first click */
    REFUSED(bad.flags_used = 11u);
    REFUSED(bad.cell[0] |= DEN_UI_MINES_QUEUED);
    {
        /* Add an eleventh mine on a cell that is neither mined nor
         * revealed: the mine count no longer matches the difficulty. */
        uint32_t i;
        bad = snap;
        for (i = 0u; i < 64u; i++) {
            if ((bad.cell[i] & (DEN_UI_MINES_MINE | DEN_UI_MINES_REVEALED)) == 0u) {
                bad.cell[i] |= DEN_UI_MINES_MINE;
                break;
            }
        }
        CHECK_EQ(den_ui_minesweeper_restore(&b, &bad), 0u);
        CHECK_EQ(b.moves, moves_before);
    }
    REFUSED(bad.cell[95] = DEN_UI_MINES_FLAG); /* tail slot past the board */
    REFUSED(bad.cell[3] = (bad.cell[3] & 0x0Fu) | (9u << DEN_UI_MINES_ADJ_SHIFT));
    REFUSED(bad.cell[13] |= DEN_UI_MINES_MINE); /* mine on the first click */
    {
        /* Flag count lies about flags_used. */
        uint32_t i, flagged = 0u;
        bad = snap;
        for (i = 0u; i < 64u; i++)
            if ((bad.cell[i] & DEN_UI_MINES_FLAG) != 0u) flagged++;
        bad.cell[40] |= DEN_UI_MINES_FLAG;
        bad.flags_used = (uint8_t)(flagged + 2u);
        CHECK_EQ(den_ui_minesweeper_restore(&b, &bad), 0u);
        CHECK_EQ(b.moves, moves_before);
    }
    /* Won flag on a board that is not won. */
    REFUSED(bad.flags |= 2u);
    /* Lost flag without a boom cell. */
    REFUSED((bad.flags |= 4u, bad.boom = 0xFFu));
    /* Boom cell that is not a mine (cell 13 was the safe first click). */
    REFUSED((bad.flags |= 4u, bad.boom = 13u));
    /* A hand-crafted, count-consistent board validates; moving one mine
     * into the first-click 3x3 refuses even with every count recomputed. */
    {
        den_ui_minesweeper_snapshot good;
        uint32_t i;
        memset(&good, 0, sizeof good);
        good.magic[0] = (uint8_t)'M';
        good.magic[1] = (uint8_t)'W';
        good.version = 1u;
        good.difficulty = (uint8_t)DEN_UI_MINES_EASY;
        good.flags = 1u; /* started */
        good.first = 0u;
        good.boom = 0xFFu;
        for (i = 56u; i < 64u; i++) good.cell[i] = DEN_UI_MINES_MINE;
        good.cell[48] = DEN_UI_MINES_MINE;
        good.cell[49] = DEN_UI_MINES_MINE;
        recount(&good, 8u);
        CHECK_EQ(den_ui_minesweeper_restore(&b, &good), 1u);
        b.moves = (uint16_t)moves_before;
        bad = good;
        bad.cell[56] &= (uint8_t)~DEN_UI_MINES_MINE;
        bad.cell[1] |= DEN_UI_MINES_MINE; /* inside the 3x3 of first = 0 */
        recount(&bad, 8u);
        CHECK_EQ(den_ui_minesweeper_restore(&b, &bad), 0u);
        CHECK_EQ(b.moves, moves_before);
    }
#undef REFUSED
    return 0;
}

static int test_draw(void)
{
    den_ui_minesweeper g;
    den_ui_frame bare;

    setup_frame();
    den_ui_minesweeper_init(&g, 31u);
    bare.fb = NULL;
    CHECK_EQ(den_ui_minesweeper_draw(NULL, &g), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_minesweeper_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_minesweeper_draw(&bare, &g), DEN_ERR_STATE);

    CHECK_EQ(den_ui_minesweeper_draw(&frame, &g), DEN_OK);
    CHECK(count_nonzero_pixels() > 1000u);

    g.cursor = 13u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(den_ui_minesweeper_draw(&frame, &g), DEN_OK);
    den_ui_minesweeper_set_difficulty(&g, (uint8_t)DEN_UI_MINES_MEDIUM);
    CHECK_EQ(den_ui_minesweeper_draw(&frame, &g), DEN_OK);
    den_ui_minesweeper_set_difficulty(&g, (uint8_t)DEN_UI_MINES_HARD);
    CHECK_EQ(den_ui_minesweeper_draw(&frame, &g), DEN_OK);

    /* A lost board shows its mines. */
    g.started = 1u;
    g.first = 95u;
    g.cell[0] = DEN_UI_MINES_MINE;
    g.cursor = 0u;
    den_ui_minesweeper_press_center(&g);
    CHECK_EQ(g.lost, 1u);
    CHECK_EQ(den_ui_minesweeper_draw(&frame, &g), DEN_OK);
    return 0;
}

/* Over-flagging must be capped at g->mines so "Mines 0" stays honest and
 * every saved board passes snapshot_valid (flags_used <= mines). */
static int test_flag_cap(void)
{
    den_ui_minesweeper g;
    uint32_t i;

    den_ui_minesweeper_init(&g, 7u);
    CHECK_EQ(g.mines, 10u);

    /* Place flags on every cell; only the first 10 may stick. */
    for (i = 0u; i < 64u; i++) {
        g.cursor = (uint8_t)i;
        den_ui_minesweeper_press_play(&g);
    }
    CHECK_EQ(g.flags_used, 10u);
    CHECK_STR(g.count_text, "Mines 0");

    /* The 11th flag press on an unflagged cell is a no-op. */
    for (i = 0u; i < 64u; i++) {
        if ((g.cell[i] & DEN_UI_MINES_FLAG) == 0u) {
            g.cursor = (uint8_t)i;
            den_ui_minesweeper_press_play(&g);
            CHECK_EQ(g.flags_used, 10u);
            CHECK((g.cell[i] & DEN_UI_MINES_FLAG) == 0u);
            break;
        }
    }

    /* Removing a flag frees a slot for a new one. */
    for (i = 0u; i < 64u; i++) {
        if ((g.cell[i] & DEN_UI_MINES_FLAG) != 0u) {
            g.cursor = (uint8_t)i;
            den_ui_minesweeper_press_play(&g);
            CHECK_EQ(g.flags_used, 9u);
            CHECK_STR(g.count_text, "Mines 1");
            break;
        }
    }

    /* Hard difficulty caps at 24. */
    den_ui_minesweeper_set_difficulty(&g, (uint8_t)DEN_UI_MINES_HARD);
    for (i = 0u; i < 96u; i++) {
        g.cursor = (uint8_t)i;
        den_ui_minesweeper_press_play(&g);
    }
    CHECK_EQ(g.flags_used, 24u);
    CHECK_STR(g.count_text, "Mines 0");

    /* A capped board still round-trips through the snapshot. */
    {
        den_ui_minesweeper_snapshot snap;
        den_ui_minesweeper h;
        den_ui_minesweeper_export(&g, &snap);
        den_ui_minesweeper_init(&h, 1u);
        CHECK_EQ(den_ui_minesweeper_restore(&h, &snap), 1u);
        CHECK_EQ(h.flags_used, 24u);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    { "difficulties", test_difficulties },
    { "first_click_safe", test_first_click_safe },
    { "flood_fill_complete", test_flood_fill_complete },
    { "flags_and_chord", test_flags_and_chord },
    { "flag_cap", test_flag_cap },
    { "win_and_loss", test_win_and_loss },
    { "wheel", test_wheel },
    { "snapshot_round_trip", test_snapshot_round_trip },
    { "snapshot_refuses_corrupt", test_snapshot_refuses_corrupt },
    { "draw", test_draw }
};

int main(void)
{
    return den_test_run("minesweeper", cases, sizeof(cases) / sizeof(cases[0]));
}
