/* test_othello.c — host suite for den_ui_othello.
 *
 * Covers the opening position, legal-move generation, the legal-moves-only
 * wheel, placing and flipping, automatic passes, game-end detection, all
 * four opponent options (including AI determinism and corner preference),
 * hints, the snapshot round-trip and corrupt-snapshot refusal, and rendering
 * onto a 320x240 frame. Host code may divide; the module may not.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_othello.h"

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

static uint32_t disc_count(const den_ui_othello *g)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < 64u; i++)
        if (g->board[i] != 0u) n++;
    return n;
}

/* Host-side legal move list (division is allowed here). */
static uint32_t host_legal(const uint8_t *board, uint32_t side, uint8_t *out)
{
    static const int dirs[8][2] = {
        {-1,-1},{-1,0},{-1,1},{0,-1},{0,1},{1,-1},{1,0},{1,1}
    };
    uint32_t count = 0u, i;
    int d;
    for (i = 0u; i < 64u; i++) {
        int r, c;
        if (board[i] != 0u) continue;
        r = (int)(i / 8u);
        c = (int)(i % 8u);
        for (d = 0; d < 8; d++) {
            int nr = r + dirs[d][0], nc = c + dirs[d][1], run = 0;
            uint32_t opp = (side == 1u) ? 2u : 1u;
            while (nr >= 0 && nr < 8 && nc >= 0 && nc < 8) {
                uint8_t v = board[(uint32_t)nr * 8u + (uint32_t)nc];
                if (v == (uint8_t)opp) { run++; }
                else if (v == (uint8_t)side) break;
                else { run = 0; break; }
                nr += dirs[d][0];
                nc += dirs[d][1];
            }
            if (run > 0 && nr >= 0 && nr < 8 && nc >= 0 && nc < 8 &&
                board[(uint32_t)nr * 8u + (uint32_t)nc] == (uint8_t)side) {
                if (out != NULL) out[count] = (uint8_t)i;
                count++;
                break;
            }
        }
    }
    return count;
}

static int test_opening(void)
{
    den_ui_othello g;
    uint8_t moves[64];
    uint32_t n, i;
    int found[4] = {0, 0, 0, 0};
    static const uint8_t expected[4] = {19u, 26u, 37u, 44u};

    den_ui_othello_init(&g, 5u);
    CHECK_EQ(g.board[27], 2u);
    CHECK_EQ(g.board[28], 1u);
    CHECK_EQ(g.board[35], 1u);
    CHECK_EQ(g.board[36], 2u);
    CHECK_EQ(disc_count(&g), 4u);
    CHECK_EQ(g.turn, 1u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.winner, 0xFFu);
    CHECK_EQ(g.last, 0xFFu);
    CHECK_EQ(g.opponent, (uint8_t)DEN_UI_OTHELLO_TWO_PLAYER);
    CHECK_EQ(g.hints, 1u);
    CHECK_STR(den_ui_othello_status(&g), "2 Players");
    CHECK_STR(g.score_text, "Black 2  White 2");
    CHECK_EQ(den_ui_othello_is_over(&g), 0u);

    /* The four opening moves for Black, and the module's generator agrees
     * with the host's. */
    CHECK_EQ(den_ui_othello_legal_count(&g), 4u);
    n = host_legal(g.board, 1u, moves);
    CHECK_EQ(n, 4u);
    for (i = 0u; i < n; i++) {
        uint32_t k;
        for (k = 0u; k < 4u; k++)
            if (moves[i] == expected[k]) found[k] = 1;
    }
    for (i = 0u; i < 4u; i++) CHECK(found[i]);
    CHECK(g.hint != 0xFFu); /* hints start on */
    return 0;
}

static int test_wheel_and_place(void)
{
    den_ui_othello g;

    den_ui_othello_init(&g, 5u);
    /* The wheel cycles only across the four legal moves. */
    den_ui_othello_wheel(&g, 1);
    CHECK_EQ(g.cursor, 1u);
    den_ui_othello_wheel(&g, 3);
    CHECK_EQ(g.cursor, 0u); /* wrapped */
    den_ui_othello_wheel(&g, -1);
    CHECK_EQ(g.cursor, 3u);
    den_ui_othello_wheel(&g, 1000); /* clamps to one traverse */
    CHECK_EQ(g.cursor, 2u);

    /* Place the first legal move (cell 19): it flips the white disc at 27. */
    g.cursor = 0u;
    den_ui_othello_press_center(&g);
    CHECK_EQ(g.board[19], 1u);
    CHECK_EQ(g.board[27], 1u); /* flipped */
    CHECK_EQ(g.last, 19u);
    CHECK_EQ(g.turn, 2u);
    CHECK_EQ(disc_count(&g), 5u);
    CHECK_EQ(g.over, 0u);
    CHECK_STR(g.score_text, "Black 4  White 1");
    CHECK_STR(den_ui_othello_status(&g), "Continue");
    CHECK(den_ui_othello_legal_count(&g) > 0u);

    /* White answers; the module's generator matches the host's. */
    {
        uint8_t host[64];
        uint32_t a = den_ui_othello_legal_count(&g);
        uint32_t b = host_legal(g.board, g.turn, host);
        CHECK_EQ(a, b);
    }
    den_ui_othello_press_center(&g);
    CHECK_EQ(g.turn, 1u);
    CHECK_EQ(disc_count(&g), 6u);
    den_ui_othello_wheel(NULL, 1); /* no crash */
    den_ui_othello_press_center(NULL);
    return 0;
}

/* Build a snapshot by hand for pass/end positions. */
static void craft_snapshot(den_ui_othello_snapshot *snap, uint8_t turn)
{
    uint32_t i;
    memset(snap, 0, sizeof *snap);
    snap->magic[0] = (uint8_t)'O';
    snap->magic[1] = (uint8_t)'T';
    snap->version = 1u;
    snap->turn = turn;
    snap->last = 0xFFu;
    for (i = 0u; i < 64u; i++) snap->board[i] = 1u; /* all Black */
}

static int test_pass_and_game_end(void)
{
    den_ui_othello g;
    den_ui_othello_snapshot snap;

    /* White to move with no legal move, Black with one: the turn passes. */
    craft_snapshot(&snap, 2u);
    snap.board[0] = 0u; /* the only empty cell */
    snap.board[1] = 2u; /* a White disc for Black to bracket */
    den_ui_othello_init(&g, 5u);
    CHECK_EQ(den_ui_othello_restore(&g, &snap), 1u);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(g.turn, 1u);   /* passed back to Black */
    CHECK_EQ(g.passes, 1u);
    CHECK(den_ui_othello_legal_count(&g) > 0u);

    /* Neither side can move: the game ends and the count decides it. */
    craft_snapshot(&snap, 1u);
    snap.board[0] = 0u; /* no White discs anywhere: no brackets possible */
    CHECK_EQ(den_ui_othello_restore(&g, &snap), 1u);
    CHECK_EQ(g.over, 1u);
    CHECK_EQ(g.winner, 1u); /* 63 Black to 0 White */
    CHECK_EQ(den_ui_othello_is_over(&g), 1u);
    CHECK_STR(den_ui_othello_status(&g), "Black wins");

    /* A full board nobody can move on: 32 vs 32 is a draw. */
    craft_snapshot(&snap, 1u);
    memset(snap.board, 0, sizeof snap.board);
    {
        uint32_t i;
        for (i = 0u; i < 32u; i++) snap.board[i] = 1u;
        for (i = 32u; i < 64u; i++) snap.board[i] = 2u;
    }
    CHECK_EQ(den_ui_othello_restore(&g, &snap), 1u);
    CHECK_EQ(g.over, 1u);
    CHECK_EQ(g.winner, 0u);
    CHECK_STR(den_ui_othello_status(&g), "Draw");

    /* Play on a finished game deals a new one. */
    den_ui_othello_press_play(&g);
    CHECK_EQ(g.over, 0u);
    CHECK_EQ(disc_count(&g), 4u);
    CHECK_EQ(g.turn, 1u);
    return 0;
}

static int test_ai(void)
{
    den_ui_othello g, h;

    /* Easy answers immediately after the human move, and deterministically
     * for a given seed. */
    den_ui_othello_init(&g, 42u);
    CHECK_EQ(den_ui_othello_set_opponent(&g, (uint8_t)DEN_UI_OTHELLO_EASY), 1u);
    CHECK_EQ(g.turn, 1u); /* human first: no AI move yet */
    den_ui_othello_press_center(&g); /* Black plays cell 19 */
    CHECK_EQ(disc_count(&g), 6u);    /* Black + the AI's White answer */
    CHECK_EQ(g.turn, 1u);
    CHECK(g.last != 19u);

    den_ui_othello_init(&h, 42u);
    den_ui_othello_set_opponent(&h, (uint8_t)DEN_UI_OTHELLO_EASY);
    den_ui_othello_press_center(&h);
    CHECK(memcmp(g.board, h.board, sizeof g.board) == 0);

    /* Medium and Hard answer with a legal move and stay deterministic. */
    den_ui_othello_init(&g, 7u);
    den_ui_othello_set_opponent(&g, (uint8_t)DEN_UI_OTHELLO_MEDIUM);
    den_ui_othello_press_center(&g);
    CHECK_EQ(disc_count(&g), 6u);
    CHECK_EQ(g.turn, 1u);
    den_ui_othello_init(&h, 7u);
    den_ui_othello_set_opponent(&h, (uint8_t)DEN_UI_OTHELLO_MEDIUM);
    den_ui_othello_press_center(&h);
    CHECK(memcmp(g.board, h.board, sizeof g.board) == 0);

    den_ui_othello_init(&g, 7u);
    den_ui_othello_set_opponent(&g, (uint8_t)DEN_UI_OTHELLO_HARD);
    den_ui_othello_press_center(&g);
    CHECK_EQ(disc_count(&g), 6u);
    CHECK_EQ(g.turn, 1u);
    den_ui_othello_init(&h, 7u);
    den_ui_othello_set_opponent(&h, (uint8_t)DEN_UI_OTHELLO_HARD);
    den_ui_othello_press_center(&h);
    CHECK(memcmp(g.board, h.board, sizeof g.board) == 0);

    /* Corner preference: with White to move and the corner the only legal
     * move, every AI level takes it. */
    {
        den_ui_othello_snapshot snap;
        uint32_t i;
        memset(&snap, 0, sizeof snap);
        snap.magic[0] = (uint8_t)'O';
        snap.magic[1] = (uint8_t)'T';
        snap.version = 1u;
        snap.turn = 2u;
        snap.last = 0xFFu;
        snap.board[1] = 1u;  /* Black */
        snap.board[2] = 2u;  /* White brackets along the top row */
        snap.board[8] = 1u;  /* Black */
        snap.board[16] = 2u; /* White brackets down the left column */
        snap.board[9] = 1u;  /* Black */
        snap.board[18] = 2u; /* White brackets the diagonal */
        for (i = 0u; i < 3u; i++) {
            den_ui_othello_init(&g, 3u);
            snap.opponent = (uint8_t)i;
            CHECK_EQ(den_ui_othello_restore(&g, &snap), 1u);
            CHECK_EQ(g.turn, 2u);
            CHECK_EQ(den_ui_othello_set_opponent(&g, (uint8_t)(i + 1u)), 1u);
            CHECK_EQ(g.board[0], 2u); /* the corner was taken */
        }
    }
    CHECK_EQ(den_ui_othello_set_opponent(&g, 4u), 0u);
    CHECK_EQ(den_ui_othello_set_opponent(NULL, 0u), 0u);
    return 0;
}

static int test_hints(void)
{
    den_ui_othello g;

    den_ui_othello_init(&g, 5u);
    CHECK_EQ(g.hints, 1u);
    CHECK(g.hint != 0xFFu);
    den_ui_othello_press_play(&g);
    CHECK_EQ(g.hints, 0u);
    CHECK_EQ(g.hint, 0xFFu);
    den_ui_othello_press_play(&g);
    CHECK_EQ(g.hints, 1u);
    CHECK(g.hint != 0xFFu);
    /* The hint is always one of the legal moves. */
    {
        uint8_t moves[64];
        uint32_t n = host_legal(g.board, g.turn, moves), i;
        int ok = 0;
        for (i = 0u; i < n; i++)
            if (moves[i] == g.hint) ok = 1;
        CHECK(ok);
    }
    return 0;
}

static int test_snapshot_round_trip(void)
{
    den_ui_othello a, b;
    den_ui_othello_snapshot snap;

    CHECK(sizeof(den_ui_othello_snapshot) <= 128u);
    den_ui_othello_init(&a, 42u);
    den_ui_othello_set_opponent(&a, (uint8_t)DEN_UI_OTHELLO_MEDIUM);
    den_ui_othello_press_center(&a); /* Black, then the AI answers */
    den_ui_othello_press_center(&a); /* Black again */
    den_ui_othello_export(&a, &snap);

    den_ui_othello_init(&b, 2u);
    CHECK_EQ(den_ui_othello_restore(&b, &snap), 1u);
    CHECK(memcmp(b.board, a.board, sizeof b.board) == 0);
    CHECK_EQ(b.turn, a.turn);
    CHECK_EQ(b.opponent, a.opponent);
    CHECK_EQ(b.hints, a.hints);
    CHECK_EQ(b.last, a.last);
    CHECK_EQ(b.rng.state, a.rng.state);
    CHECK_EQ(b.over, a.over);
    CHECK_EQ(b.winner, a.winner);
    CHECK_STR(den_ui_othello_status(&b), den_ui_othello_status(&a));
    CHECK_STR(b.score_text, a.score_text);

    /* The restored game continues identically. */
    den_ui_othello_press_center(&a);
    den_ui_othello_press_center(&b);
    CHECK(memcmp(b.board, a.board, sizeof b.board) == 0);

    CHECK_EQ(den_ui_othello_restore(NULL, &snap), 0u);
    CHECK_EQ(den_ui_othello_restore(&b, NULL), 0u);
    return 0;
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_othello a, b;
    den_ui_othello_snapshot snap, bad;
    uint32_t i;

    den_ui_othello_init(&a, 42u);
    den_ui_othello_press_center(&a);
    den_ui_othello_export(&a, &snap);
    den_ui_othello_init(&b, 2u);
    b.last = 55u;

#define REFUSED(expr)                                     \
    do {                                                  \
        bad = snap;                                       \
        expr;                                             \
        CHECK_EQ(den_ui_othello_restore(&b, &bad), 0u);   \
        CHECK_EQ(b.last, 55u);                            \
    } while (0)

    REFUSED(bad.magic[0] = (uint8_t)'X');
    REFUSED(bad.version = 2u);
    REFUSED(bad.turn = 0u);
    REFUSED(bad.turn = 3u);
    REFUSED(bad.opponent = 4u);
    REFUSED(bad.flags = 2u);
    REFUSED(bad.cursor = 64u);
    REFUSED(bad.last = 64u);
    REFUSED(bad.board[0] = 3u);
    REFUSED(bad.last = 0u); /* cell 0 is empty in this position */
    {
        /* Fewer than the four opening discs. */
        bad = snap;
        for (i = 0u; i < 64u; i++) bad.board[i] = 0u;
        bad.board[0] = 1u;
        bad.last = 0xFFu;
        CHECK_EQ(den_ui_othello_restore(&b, &bad), 0u);
        CHECK_EQ(b.last, 55u);
    }
#undef REFUSED
    return 0;
}

static int test_draw(void)
{
    den_ui_othello g;
    den_ui_frame bare;

    setup_frame();
    den_ui_othello_init(&g, 5u);
    bare.fb = NULL;
    CHECK_EQ(den_ui_othello_draw(NULL, &g), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_othello_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_othello_draw(&bare, &g), DEN_ERR_STATE);

    CHECK_EQ(den_ui_othello_draw(&frame, &g), DEN_OK);
    CHECK(count_nonzero_pixels() > 1000u);

    den_ui_othello_press_center(&g);
    CHECK_EQ(den_ui_othello_draw(&frame, &g), DEN_OK);
    den_ui_othello_set_opponent(&g, (uint8_t)DEN_UI_OTHELLO_HARD);
    den_ui_othello_press_center(&g);
    CHECK_EQ(den_ui_othello_draw(&frame, &g), DEN_OK);

    /* A finished game renders its result. */
    {
        den_ui_othello_snapshot snap;
        craft_snapshot(&snap, 1u);
        snap.board[0] = 0u;
        CHECK_EQ(den_ui_othello_restore(&g, &snap), 1u);
        CHECK_EQ(g.over, 1u);
        CHECK_EQ(den_ui_othello_draw(&frame, &g), DEN_OK);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    { "opening", test_opening },
    { "wheel_and_place", test_wheel_and_place },
    { "pass_and_game_end", test_pass_and_game_end },
    { "ai", test_ai },
    { "hints", test_hints },
    { "snapshot_round_trip", test_snapshot_round_trip },
    { "snapshot_refuses_corrupt", test_snapshot_refuses_corrupt },
    { "draw", test_draw }
};

int main(void)
{
    return den_test_run("othello", cases, sizeof(cases) / sizeof(cases[0]));
}
