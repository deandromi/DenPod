/* test_solitaire.c — host suite for den_ui_solitaire (Klondike).
 *
 * Covers the deal's integrity and determinism, the wheel's stop list, drawing
 * and recycling, pickup/place legality (colours, ranks, Kings to empty
 * columns, runs), the automatic flip, quick-send, win detection, the
 * snapshot round-trip and corrupt-snapshot refusal, and rendering onto a
 * 320x240 frame. Host code may divide; the module under test may not.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_solitaire.h"

#define CARD(s, r) ((uint8_t)(((s) << 4) | (r)))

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

static uint32_t count_cards(const den_ui_solitaire *g)
{
    uint32_t n = (uint32_t)g->stock_count + g->waste_count, c, k, f;
    for (f = 0u; f < 4u; f++) n += g->foundation[f];
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++)
        for (k = 0u; k < g->tab_count[c]; k++) n++;
    return n;
}

static uint8_t seen[52];
static uint32_t mark_seen(const den_ui_solitaire *g)
{
    uint32_t i, c, k, f, dup = 0u;
    memset(seen, 0, sizeof seen);
    for (i = 0u; i < g->stock_count; i++) {
        uint32_t idx = (g->stock[i] >> 4) * 13u + (g->stock[i] & 0xFu) - 1u;
        if (seen[idx] != 0u) dup++;
        seen[idx] = 1u;
    }
    for (i = 0u; i < g->waste_count; i++) {
        uint32_t idx = (g->waste[i] >> 4) * 13u + (g->waste[i] & 0xFu) - 1u;
        if (seen[idx] != 0u) dup++;
        seen[idx] = 1u;
    }
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++)
        for (k = 0u; k < g->tab_count[c]; k++) {
            uint32_t idx = (g->tab[c][k] >> 4) * 13u + (g->tab[c][k] & 0xFu) - 1u;
            if (seen[idx] != 0u) dup++;
            seen[idx] = 1u;
        }
    for (f = 0u; f < 4u; f++)
        for (k = 1u; k <= g->foundation[f]; k++) {
            uint32_t idx = f * 13u + k - 1u;
            if (seen[idx] != 0u) dup++;
            seen[idx] = 1u;
        }
    return dup;
}

/* Put the cursor on a pile directly (the struct is public, like the other
 * games'), so rule tests do not depend on wheel walking. */
static void cursor_to(den_ui_solitaire *g, uint8_t kind, uint8_t where, uint8_t card)
{
    g->cur_kind = kind;
    g->cur_where = where;
    g->cur_card = card;
}

static int test_deal_integrity(void)
{
    den_ui_solitaire g;
    uint32_t c, i;

    den_ui_solitaire_init(&g, 12345u);
    CHECK_EQ(g.stock_count, 24u);
    CHECK_EQ(g.waste_count, 0u);
    CHECK_EQ(count_cards(&g), 52u);
    CHECK_EQ(mark_seen(&g), 0u);
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        CHECK_EQ(g.tab_count[c], c + 1u);
        CHECK_EQ(g.tab_faceup[c], 1u);
        for (i = 0u; i < c; i++) CHECK(g.tab[c][i] != 0u);
    }
    for (i = 0u; i < 4u; i++) CHECK_EQ(g.foundation[i], 0u);
    CHECK_EQ(g.score, 0u);
    CHECK_EQ(g.moves, 0u);
    CHECK_EQ(g.won, 0u);
    CHECK_STR(den_ui_solitaire_status(&g), "0 / 52");
    CHECK_STR(g.score_text, "Score 0  Moves 0");
    CHECK_EQ(den_ui_solitaire_is_won(&g), 0u);
    CHECK_EQ(den_ui_solitaire_stops(&g), 12u); /* stock + 4 foundations + 7 columns */

    /* Same seed deals the same game; the shuffle actually shuffles. */
    {
        den_ui_solitaire a, b;
        den_ui_solitaire_init(&a, 999u);
        den_ui_solitaire_init(&b, 999u);
        CHECK(memcmp(a.stock, b.stock, sizeof a.stock) == 0);
        CHECK(memcmp(a.tab, b.tab, sizeof a.tab) == 0);
        den_ui_solitaire_init(&b, 1000u);
        CHECK(memcmp(a.stock, b.stock, sizeof a.stock) != 0 ||
              memcmp(a.tab, b.tab, sizeof a.tab) != 0);
    }
    return 0;
}

static int test_wheel_stops(void)
{
    den_ui_solitaire g;

    den_ui_solitaire_init(&g, 7u);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_STOCK);
    /* Waste is empty, so one step forward lands on foundation 0. */
    den_ui_solitaire_wheel(&g, 1);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_FOUNDATION);
    CHECK_EQ(g.cur_where, 0u);
    den_ui_solitaire_wheel(&g, -1);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_STOCK);
    /* One step back wraps to the last stop: column 6's top card. */
    den_ui_solitaire_wheel(&g, -1);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_TABLEAU);
    CHECK_EQ(g.cur_where, 6u);
    CHECK_EQ(g.cur_card, 6u);
    /* A huge delta clamps to one traverse: from the stock that is the last
     * stop, column 6's top card. */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_wheel(&g, 1000);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_TABLEAU);
    CHECK_EQ(g.cur_where, 6u);
    CHECK_EQ(g.cur_card, 6u);
    /* Drawing a card adds the waste stop between stock and foundations. */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.waste_count, 1u);
    CHECK_EQ(den_ui_solitaire_stops(&g), 13u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_wheel(&g, 1);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_WASTE);
    den_ui_solitaire_wheel(&g, 1);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_FOUNDATION);
    den_ui_solitaire_wheel(&g, 0);
    CHECK_EQ(g.cur_kind, (uint8_t)DEN_UI_SOL_PILE_FOUNDATION);
    den_ui_solitaire_wheel(NULL, 1); /* no crash */
    return 0;
}

static int test_draw_and_recycle(void)
{
    den_ui_solitaire g;
    uint32_t i;

    den_ui_solitaire_init(&g, 42u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.stock_count, 23u);
    CHECK_EQ(g.waste_count, 1u);
    CHECK_EQ(g.moves, 1u);
    CHECK(g.waste[0] != 0u);
    CHECK_EQ(g.stock[23], 0u); /* vacated slots stay clean for the snapshot */

    /* Draw-3 deals three at a time. */
    den_ui_solitaire_init(&g, 42u);
    g.draw_three = 1u;
    den_ui_solitaire_new_game(&g, 42u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.waste_count, 3u);
    CHECK_EQ(g.stock_count, 21u);

    /* Empty the stock, then recycle the waste back in order. */
    den_ui_solitaire_init(&g, 42u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    for (i = 0u; i < 24u; i++) den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.stock_count, 0u);
    CHECK_EQ(g.waste_count, 24u);
    CHECK_EQ(g.moves, 24u);
    {
        uint8_t first_waste = g.waste[0];
        uint8_t top_waste = g.waste[23];
        den_ui_solitaire_press_center(&g); /* recycle */
        CHECK_EQ(g.stock_count, 24u);
        CHECK_EQ(g.waste_count, 0u);
        CHECK_EQ(g.moves, 25u);
        /* The waste turns over as a unit: its bottom card (drawn first)
         * becomes the top of the stock and is drawn first again. */
        CHECK_EQ(g.stock[23], first_waste);
        CHECK_EQ(g.stock[0], top_waste);
        cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
        den_ui_solitaire_press_center(&g);
        CHECK_EQ(g.waste[0], first_waste);
    }
    return 0;
}

static int test_place_rules(void)
{
    den_ui_solitaire g;

    /* Waste 6H onto tableau 7S: legal (rank down, colour alternates). */
    den_ui_solitaire_init(&g, 5u);
    g.waste_count = 1u;
    g.waste[0] = CARD(1u, 6u);
    g.tab_count[0] = 1u;
    g.tab_faceup[0] = 1u;
    g.tab[0][0] = CARD(0u, 7u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 0u);
    CHECK_EQ(g.tab_count[0], 2u);
    CHECK_EQ(g.tab[0][1], CARD(1u, 6u));
    CHECK_EQ(g.waste_count, 0u);
    CHECK_EQ(g.score, 5u); /* waste -> tableau */
    CHECK_EQ(g.moves, 1u);

    /* Same colour refuses: 6S may not sit on 7S, and the hold survives. */
    den_ui_solitaire_init(&g, 5u);
    g.waste_count = 1u;
    g.waste[0] = CARD(0u, 6u);
    g.tab_count[0] = 1u;
    g.tab_faceup[0] = 1u;
    g.tab[0][0] = CARD(0u, 7u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u); /* still holding: a mis-turn costs nothing */
    CHECK_EQ(g.tab_count[0], 1u);
    CHECK_EQ(den_ui_solitaire_cancel_hold(&g), 1u);
    CHECK_EQ(g.held, 0u);
    CHECK_EQ(den_ui_solitaire_cancel_hold(&g), 0u);

    /* Wrong rank refuses too: 5H may not sit on 7S. */
    g.waste_count = 1u;
    g.waste[0] = CARD(1u, 5u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    CHECK_EQ(g.tab_count[0], 1u);
    den_ui_solitaire_cancel_hold(&g);

    /* Only a King takes an empty column. */
    den_ui_solitaire_init(&g, 5u);
    g.tab_count[0] = 1u;
    g.tab_faceup[0] = 1u;
    g.tab[0][0] = CARD(0u, 13u); /* KS */
    g.tab_count[1] = 1u;
    g.tab_faceup[1] = 1u;
    g.tab[1][0] = CARD(1u, 12u); /* QH */
    g.tab_count[2] = 0u;         /* clear a column for the King */
    g.tab_faceup[2] = 0u;
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 2u, 0u); /* empty column */
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 0u);
    CHECK_EQ(g.tab_count[2], 1u);
    CHECK_EQ(g.tab[2][0], CARD(0u, 13u));
    CHECK_EQ(g.tab_count[0], 0u);
    /* The queen may not follow to an empty column. */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 1u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 0u); /* now empty */
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    CHECK_EQ(g.tab_count[0], 0u);
    den_ui_solitaire_cancel_hold(&g);
    return 0;
}

static int test_runs_and_flip(void)
{
    den_ui_solitaire g;

    /* A face-up run moves as a unit: [9S 8H 7S] picks up from the 8H. */
    den_ui_solitaire_init(&g, 5u);
    g.tab_count[0] = 3u;
    g.tab_faceup[0] = 3u;
    g.tab[0][0] = CARD(0u, 9u);
    g.tab[0][1] = CARD(1u, 8u);
    g.tab[0][2] = CARD(0u, 7u);
    g.tab_count[1] = 1u;
    g.tab_faceup[1] = 1u;
    g.tab[1][0] = CARD(3u, 9u); /* 9C: black 9 takes the red 8 */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 1u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    CHECK_EQ(g.held_card, 1u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 1u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 0u);
    CHECK_EQ(g.tab_count[1], 3u);
    CHECK_EQ(g.tab[1][1], CARD(1u, 8u));
    CHECK_EQ(g.tab[1][2], CARD(0u, 7u));
    CHECK_EQ(g.tab_faceup[1], 3u);
    CHECK_EQ(g.tab_count[0], 1u);
    CHECK_EQ(g.tab_faceup[0], 1u); /* 9S stays face up: no flip needed */
    CHECK_EQ(g.score, 0u);         /* tableau -> tableau scores nothing */

    /* Moving a column's whole face-up run flips the exposed card (+5). */
    den_ui_solitaire_init(&g, 5u);
    g.tab_count[0] = 2u;
    g.tab_faceup[0] = 1u;
    g.tab[0][0] = CARD(2u, 9u); /* 9D face down */
    g.tab[0][1] = CARD(0u, 5u); /* 5S face up */
    g.tab_count[1] = 1u;
    g.tab_faceup[1] = 1u;
    g.tab[1][0] = CARD(1u, 6u); /* 6H takes the black 5 */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 1u);
    den_ui_solitaire_press_center(&g);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 1u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.tab_count[0], 1u);
    CHECK_EQ(g.tab_faceup[0], 1u); /* the 9D flipped automatically */
    CHECK_EQ(g.tab[0][0], CARD(2u, 9u));
    CHECK_EQ(g.score, 5u);
    CHECK_EQ(g.tab_count[1], 2u);
    CHECK_EQ(g.tab[1][1], CARD(0u, 5u));

    /* Centre on the source pile puts a held run back. */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 1u, 1u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 1u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 0u);
    CHECK_EQ(g.tab_count[1], 2u);
    return 0;
}

static int test_foundation_and_quick_send(void)
{
    den_ui_solitaire g;

    /* Play quick-sends the waste top to its foundation. */
    den_ui_solitaire_init(&g, 5u);
    g.waste_count = 1u;
    g.waste[0] = CARD(2u, 1u); /* AD */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_play(&g);
    CHECK_EQ(g.foundation[2], 1u);
    CHECK_EQ(g.waste_count, 0u);
    CHECK_EQ(g.score, 10u);
    CHECK_EQ(g.moves, 1u);
    CHECK_STR(den_ui_solitaire_status(&g), "1 / 52");

    /* The next foundation card must build in suit and rank. */
    g.waste_count = 1u;
    g.waste[0] = CARD(2u, 3u); /* 3D: needs the 2D first */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_play(&g);
    CHECK_EQ(g.foundation[2], 1u);
    CHECK_EQ(g.waste_count, 1u); /* refused, card stays */
    g.waste[0] = CARD(2u, 2u);
    den_ui_solitaire_press_play(&g);
    CHECK_EQ(g.foundation[2], 2u);
    CHECK_EQ(g.waste_count, 0u);

    /* A tableau top card quick-sends too; a mid-run card does not. */
    g.tab_count[0] = 2u;
    g.tab_faceup[0] = 2u;
    g.tab[0][0] = CARD(1u, 1u); /* AH */
    g.tab[0][1] = CARD(0u, 2u); /* 2S on top (illegally, but the send only
                                   * looks at the top card) */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 0u);
    den_ui_solitaire_press_play(&g);
    CHECK_EQ(g.foundation[1], 0u); /* cursor card is not the top */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 0u, 1u);
    g.tab[0][1] = CARD(1u, 1u); /* AH on top now */
    g.tab[0][0] = CARD(0u, 2u);
    den_ui_solitaire_press_play(&g);
    CHECK_EQ(g.foundation[1], 1u);
    CHECK_EQ(g.tab_count[0], 1u);

    /* Centre picks a foundation card back up (foundation -> tableau). */
    g.tab_count[3] = 1u;
    g.tab_faceup[3] = 1u;
    g.tab[3][0] = CARD(1u, 2u); /* 2H takes the black A */
    g.foundation[0] = 1u;       /* AS */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_FOUNDATION, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_TABLEAU, 3u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.foundation[0], 0u);
    CHECK_EQ(g.tab_count[3], 2u);
    CHECK_EQ(g.tab[3][1], CARD(0u, 1u));
    CHECK_EQ(g.score, 15u); /* +10 +10 +10, then -15 for foundation -> tableau */
    return 0;
}

static int test_win_and_restart(void)
{
    den_ui_solitaire g;
    den_ui_solitaire_snapshot snap;
    uint32_t i;

    /* A won position restores as won: all four foundations complete and
     * every other pile empty, so the 52 cards are exactly accounted for. */
    memset(&snap, 0, sizeof snap);
    snap.magic[0] = (uint8_t)'S';
    snap.magic[1] = (uint8_t)'L';
    snap.version = 1u;
    for (i = 0u; i < 4u; i++) snap.foundation[i] = 13u;
    den_ui_solitaire_init(&g, 5u);
    CHECK_EQ(den_ui_solitaire_restore(&g, &snap), 1u);
    CHECK_EQ(g.won, 1u);
    CHECK_EQ(den_ui_solitaire_is_won(&g), 1u);
    CHECK_STR(den_ui_solitaire_status(&g), "Won");

    /* Centre on a won game deals a new one. */
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.won, 0u);
    CHECK_EQ(count_cards(&g), 52u);
    CHECK_EQ(g.stock_count, 24u);
    CHECK_STR(den_ui_solitaire_status(&g), "0 / 52");
    return 0;
}

static int test_snapshot_round_trip(void)
{
    den_ui_solitaire a, b;
    den_ui_solitaire_snapshot snap;

    CHECK(sizeof(den_ui_solitaire_snapshot) <= 256u);
    den_ui_solitaire_init(&a, 42u);
    a.draw_three = 1u;
    cursor_to(&a, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_press_center(&a);
    den_ui_solitaire_press_center(&a);
    cursor_to(&a, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_center(&a); /* hold a card mid-game */
    den_ui_solitaire_export(&a, &snap);

    den_ui_solitaire_init(&b, 7u);
    CHECK_EQ(den_ui_solitaire_restore(&b, &snap), 1u);
    CHECK_EQ(b.held, 0u); /* a hold is never snapshotted */
    CHECK_EQ(b.draw_three, 1u);
    CHECK_EQ(b.stock_count, a.stock_count);
    CHECK_EQ(b.waste_count, a.waste_count);
    CHECK_EQ(b.score, a.score);
    CHECK_EQ(b.moves, a.moves);
    CHECK_EQ(b.rng.state, a.rng.state);
    CHECK(memcmp(b.stock, a.stock, sizeof b.stock) == 0);
    CHECK(memcmp(b.waste, a.waste, sizeof b.waste) == 0);
    CHECK(memcmp(b.tab, a.tab, sizeof b.tab) == 0);
    CHECK(memcmp(b.foundation, a.foundation, sizeof b.foundation) == 0);
    CHECK(memcmp(b.tab_count, a.tab_count, sizeof b.tab_count) == 0);
    CHECK(memcmp(b.tab_faceup, a.tab_faceup, sizeof b.tab_faceup) == 0);
    CHECK_STR(den_ui_solitaire_status(&b), den_ui_solitaire_status(&a));

    /* The restored game plays on identically. */
    cursor_to(&b, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    cursor_to(&a, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    a.held = 0u;
    den_ui_solitaire_press_center(&a);
    den_ui_solitaire_press_center(&b);
    CHECK_EQ(b.waste_count, a.waste_count);
    CHECK(memcmp(b.waste, a.waste, sizeof b.waste) == 0);

    CHECK_EQ(den_ui_solitaire_restore(NULL, &snap), 0u);
    CHECK_EQ(den_ui_solitaire_restore(&b, NULL), 0u);
    den_ui_solitaire_export(NULL, &snap);
    den_ui_solitaire_export(&a, NULL); /* no crash */
    return 0;
}

/* Build a fully valid snapshot by hand: column 0 holds the face-up run
 * [9S 8H 7S], columns 1..6 follow the deal pattern (top card face up), and
 * the remaining 22 cards sit in the stock. Every card appears exactly once. */
static void build_run_snapshot(den_ui_solitaire_snapshot *snap)
{
    uint8_t deck[52];
    uint32_t n = 0u, i = 0u, c, k, s, r;

    memset(snap, 0, sizeof *snap);
    snap->magic[0] = (uint8_t)'S';
    snap->magic[1] = (uint8_t)'L';
    snap->version = 1u;
    for (s = 0u; s < 4u; s++)
        for (r = 1u; r <= 13u; r++) {
            if ((s == 0u && r == 9u) || (s == 1u && r == 8u) ||
                (s == 0u && r == 7u)) continue;
            deck[n++] = CARD(s, r);
        }
    snap->tab_count[0] = 3u;
    snap->tab_faceup[0] = 3u;
    snap->tab[0][0] = CARD(0u, 9u);
    snap->tab[0][1] = CARD(1u, 8u);
    snap->tab[0][2] = CARD(0u, 7u);
    for (c = 1u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        snap->tab_count[c] = (uint8_t)(c + 1u);
        snap->tab_faceup[c] = 1u;
        for (k = 0u; k <= c; k++) snap->tab[c][k] = deck[i++];
    }
    snap->stock_count = (uint8_t)(52u - 3u - 27u);
    for (k = 0u; k < snap->stock_count; k++) snap->stock[k] = deck[i++];
    snap->cur_kind = (uint8_t)DEN_UI_SOL_PILE_STOCK;
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_solitaire a, b;
    den_ui_solitaire_snapshot snap, bad;
    uint32_t score_before;

    den_ui_solitaire_init(&a, 42u);
    den_ui_solitaire_export(&a, &snap);
    den_ui_solitaire_init(&b, 7u);
    b.score = 777u;
    score_before = b.score;

#define REFUSED(expr)                                      \
    do {                                                   \
        bad = snap;                                        \
        expr;                                              \
        CHECK_EQ(den_ui_solitaire_restore(&b, &bad), 0u);  \
        CHECK_EQ(b.score, score_before);                   \
    } while (0)

    REFUSED(bad.magic[0] = (uint8_t)'X');
    REFUSED(bad.version = 2u);
    REFUSED(bad.flags = 0x80u);
    REFUSED(bad.cur_kind = 9u);
    REFUSED(bad.cur_where = 9u);
    REFUSED(bad.stock_count = 25u);
    REFUSED(bad.waste_count = 25u);
    REFUSED(bad.foundation[0] = 14u);
    REFUSED(bad.tab_count[0] = 20u);
    REFUSED(bad.tab_faceup[0] = 2u); /* count is 1 */
    REFUSED(bad.tab_faceup[0] = 0u); /* a non-empty column needs a face-up top */
    REFUSED(bad.stock[0] = bad.stock[1]); /* duplicate card */
    REFUSED(bad.stock[24u - 1u] = 0u);    /* a present card erased */
    REFUSED(bad.waste[0] = CARD(0u, 1u)); /* non-zero tail slot */
    REFUSED(bad.tab[0][1] = CARD(0u, 1u));/* non-zero tail slot */
    REFUSED(bad.stock[0] = 0x3Eu);        /* rank 14 is not a card */
    REFUSED(bad.stock[0] = CARD(4u, 1u)); /* suit 4 is not a card */

    /* A hand-built valid position restores, and the same position with its
     * face-up run broken (two cards swapped, deck still whole) refuses. */
    {
        den_ui_solitaire_snapshot good;
        build_run_snapshot(&good);
        CHECK_EQ(den_ui_solitaire_restore(&b, &good), 1u);
        CHECK_EQ(b.tab_count[0], 3u);
        CHECK_EQ(b.tab_faceup[0], 3u);
        b.score = score_before;
        bad = good;
        bad.tab[0][0] = good.tab[0][1];
        bad.tab[0][1] = good.tab[0][0];
        CHECK_EQ(den_ui_solitaire_restore(&b, &bad), 0u);
        CHECK_EQ(b.score, score_before);
        /* Same-colour neighbours in the run refuse too: swap the run's 8H
         * with the 8S wherever it lies, so the deck stays whole. */
        {
            uint32_t i, c, k;
            bad = good;
            for (i = 0u; i < bad.stock_count; i++)
                if (bad.stock[i] == CARD(0u, 8u)) bad.stock[i] = CARD(1u, 8u);
            for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++)
                for (k = 0u; k < bad.tab_count[c]; k++)
                    if (bad.tab[c][k] == CARD(0u, 8u)) bad.tab[c][k] = CARD(1u, 8u);
            bad.tab[0][1] = CARD(0u, 8u); /* 8S on 9S: same colour */
            CHECK_EQ(den_ui_solitaire_restore(&b, &bad), 0u);
            CHECK_EQ(b.score, score_before);
        }
    }
#undef REFUSED
    return 0;
}

static int test_draw(void)
{
    den_ui_solitaire g;
    den_ui_frame bare;

    setup_frame();
    den_ui_solitaire_init(&g, 42u);
    bare.fb = NULL;
    CHECK_EQ(den_ui_solitaire_draw(NULL, &g), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_solitaire_draw(&frame, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_ui_solitaire_draw(&bare, &g), DEN_ERR_STATE);

    CHECK_EQ(den_ui_solitaire_draw(&frame, &g), DEN_OK);
    CHECK(count_nonzero_pixels() > 1000u);

    /* Mid-hold, mid-game and won boards all render. */
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_STOCK, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    cursor_to(&g, (uint8_t)DEN_UI_SOL_PILE_WASTE, 0u, 0u);
    den_ui_solitaire_press_center(&g);
    CHECK_EQ(g.held, 1u);
    CHECK_EQ(den_ui_solitaire_draw(&frame, &g), DEN_OK);
    den_ui_solitaire_cancel_hold(&g);
    g.draw_three = 1u;
    CHECK_EQ(den_ui_solitaire_draw(&frame, &g), DEN_OK);

    {
        den_ui_solitaire_snapshot snap;
        uint32_t i;
        memset(&snap, 0, sizeof snap);
        snap.magic[0] = (uint8_t)'S';
        snap.magic[1] = (uint8_t)'L';
        snap.version = 1u;
        for (i = 0u; i < 4u; i++) snap.foundation[i] = 13u;
        CHECK_EQ(den_ui_solitaire_restore(&g, &snap), 1u);
        CHECK_EQ(den_ui_solitaire_draw(&frame, &g), DEN_OK);
    }
    return 0;
}

static const struct den_test_case cases[] = {
    { "deal_integrity", test_deal_integrity },
    { "wheel_stops", test_wheel_stops },
    { "draw_and_recycle", test_draw_and_recycle },
    { "place_rules", test_place_rules },
    { "runs_and_flip", test_runs_and_flip },
    { "foundation_and_quick_send", test_foundation_and_quick_send },
    { "win_and_restart", test_win_and_restart },
    { "snapshot_round_trip", test_snapshot_round_trip },
    { "snapshot_refuses_corrupt", test_snapshot_refuses_corrupt },
    { "draw", test_draw }
};

int main(void)
{
    return den_test_run("solitaire", cases, sizeof(cases) / sizeof(cases[0]));
}
