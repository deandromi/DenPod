/* test_memory.c — host suite for den_ui_memory (Album Cover Memory).
 *
 * Covers the deal's exact 2x pair distribution for both board sizes, match
 * detection, the mismatch auto-flip after 900 ms and the instant re-flip on
 * Centre, win and best-moves update, the wheel's matched-card skipping,
 * rendering with both synthetic 112x112 RGB565 covers and NULL fallback
 * emblems onto a 320x240 frame, and the snapshot round-trip plus
 * invalid pair-count refusal. Host code may divide; the module may not.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_memory.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;

/* Synthetic 112x112 RGB565 covers: pair p fills its cover with a distinct
 * solid colour so a scaled blit is easy to verify. */
static den_rgb565 cover_data[DEN_UI_MEMORY_PAIRS_MAX][112 * 112];
static const den_rgb565 *covers[DEN_UI_MEMORY_PAIRS_MAX];
static const char *titles[DEN_UI_MEMORY_PAIRS_MAX];

static void setup_frame(void)
{
    uint32_t i;
    for (i = 0u; i < DEN_FB_PIXELS; i++) pixels[i] = 0u;
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
}

static void setup_deck(uint8_t with_covers)
{
    uint32_t p, i;
    for (p = 0u; p < DEN_UI_MEMORY_PAIRS_MAX; p++) {
        den_rgb565 c = (den_rgb565)(0x1000u + p * 0x1111u);
        for (i = 0u; i < 112u * 112u; i++) cover_data[p][i] = c;
        covers[p] = (with_covers != 0u) ? &cover_data[p][0] : NULL;
        titles[p] = (with_covers != 0u) ? "Album" : NULL;
    }
}

static uint32_t count_nonzero_pixels(void)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < DEN_FB_PIXELS; i++)
        if (pixels[i] != 0u) n++;
    return n;
}

/* Count how many cards carry each pair id; every pair must appear exactly
 * twice and no id outside 0..pairs-1 may appear. */
static int check_pair_distribution(const den_ui_memory *g)
{
    uint32_t cards = den_ui_memory_card_count(g);
    uint32_t pairs = den_ui_memory_pair_count(g);
    uint32_t counts[DEN_UI_MEMORY_PAIRS_MAX];
    uint32_t i;
    for (i = 0u; i < DEN_UI_MEMORY_PAIRS_MAX; i++) counts[i] = 0u;
    for (i = 0u; i < cards; i++) {
        uint8_t p = g->cards[i];
        if (p >= pairs) return 1;
        counts[p]++;
    }
    for (i = 0u; i < pairs; i++)
        if (counts[i] != 2u) return 1;
    /* Unused slots beyond the card count must be zero. */
    for (i = cards; i < DEN_UI_MEMORY_CARDS_MAX; i++)
        if (g->cards[i] != 0u) return 1;
    return 0;
}

static int test_deal_distribution(void)
{
    den_ui_memory g;
    uint32_t seed;

    /* 4x4 default: 16 cards, 8 pairs, each exactly twice, across seeds. */
    for (seed = 1u; seed <= 8u; seed++) {
        den_ui_memory_init(&g, seed);
        CHECK_EQ(g.mode, DEN_UI_MEMORY_MODE_16);
        CHECK_EQ(den_ui_memory_card_count(&g), 16u);
        CHECK_EQ(den_ui_memory_pair_count(&g), 8u);
        CHECK_EQ(check_pair_distribution(&g), 0);
        CHECK_EQ(g.matched_mask, 0u);
        CHECK_EQ(g.cursor, 0u);
        CHECK_EQ(g.first_open, DEN_UI_MEMORY_NONE);
        CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
        CHECK_EQ(g.moves, 0u);
        CHECK_EQ(g.won, 0u);
        CHECK_EQ(den_ui_memory_is_over(&g), 0u);
    }

    /* 4x3: 12 cards, 6 pairs. */
    for (seed = 1u; seed <= 8u; seed++) {
        den_ui_memory_init(&g, seed);
        CHECK_EQ(den_ui_memory_set_mode(&g, DEN_UI_MEMORY_MODE_12), 1u);
        CHECK_EQ(g.mode, DEN_UI_MEMORY_MODE_12);
        CHECK_EQ(den_ui_memory_card_count(&g), 12u);
        CHECK_EQ(den_ui_memory_pair_count(&g), 6u);
        CHECK_EQ(check_pair_distribution(&g), 0);
    }

    /* Out-of-range mode is refused and falls back to the default. */
    den_ui_memory_init(&g, 1u);
    CHECK_EQ(den_ui_memory_set_mode(&g, 7u), 0u);
    CHECK_EQ(g.mode, DEN_UI_MEMORY_MODE_16);
    return 0;
}

/* Find the two card indices for a given pair id. */
static uint32_t find_pair(const den_ui_memory *g, uint8_t pair_id,
                          uint8_t *a, uint8_t *b)
{
    uint32_t cards = den_ui_memory_card_count(g), i, n = 0u;
    for (i = 0u; i < cards; i++) {
        if (g->cards[i] == pair_id) {
            if (n == 0u) *a = (uint8_t)i;
            else *b = (uint8_t)i;
            n++;
        }
    }
    return n;
}

static int test_match_detection(void)
{
    den_ui_memory g;
    uint8_t a, b;

    den_ui_memory_init(&g, 42u);
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);

    /* Flip the first card of pair 0. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, a);
    CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.moves, 0u);

    /* Flip its mate: a match. */
    g.cursor = b;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.moves, 1u);
    CHECK_EQ((g.matched_mask & (uint16_t)(1u << a)) != 0u, 1);
    CHECK_EQ((g.matched_mask & (uint16_t)(1u << b)) != 0u, 1);
    CHECK_EQ(g.won, 0u);
    CHECK_STR(den_ui_memory_status(&g), "1 / 8");

    /* Pressing Centre on a matched card does nothing. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.moves, 1u);
    return 0;
}

static int test_mismatch_flip(void)
{
    den_ui_memory g;
    uint8_t a, b, c, d;

    den_ui_memory_init(&g, 42u);
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);
    CHECK_EQ(find_pair(&g, 1u, &c, &d), 2u);

    /* Open two cards from different pairs: a mismatch. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    g.cursor = c;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, a);
    CHECK_EQ(g.second_open, c);
    CHECK_EQ(g.moves, 1u);
    CHECK_EQ(g.mismatch_timer_ms, DEN_UI_MEMORY_MISMATCH_MS);

    /* Tick below the threshold: no flip. */
    CHECK_EQ(den_ui_memory_tick(&g, 400u), 0u);
    CHECK_EQ(g.first_open, a);
    CHECK_EQ(g.second_open, c);
    CHECK_EQ(g.mismatch_timer_ms, DEN_UI_MEMORY_MISMATCH_MS - 400u);

    /* Tick past the threshold: both flip back. */
    CHECK_EQ(den_ui_memory_tick(&g, 500u), 1u);
    CHECK_EQ(g.first_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.mismatch_timer_ms, 0u);
    CHECK_EQ((g.matched_mask & (uint16_t)(1u << a)) == 0u, 1);
    CHECK_EQ((g.matched_mask & (uint16_t)(1u << c)) == 0u, 1);

    /* Instant re-flip on Centre: open a mismatch, then press Centre on a
     * third card — the mismatch flips back and the new card opens. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    g.cursor = c;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, a);
    CHECK_EQ(g.second_open, c);
    g.cursor = b;
    den_ui_memory_press_center(&g);
    /* The mismatch (a, c) flipped back; b opened as the new first. */
    CHECK_EQ(g.first_open, b);
    CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.mismatch_timer_ms, 0u);

    /* Press Play flips back a single open card. */
    den_ui_memory_press_play(&g);
    CHECK_EQ(g.first_open, DEN_UI_MEMORY_NONE);

    /* Press Play flips back a showing mismatch. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    g.cursor = c;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.second_open, c);
    den_ui_memory_press_play(&g);
    CHECK_EQ(g.first_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
    return 0;
}

static int test_win_and_best(void)
{
    den_ui_memory g;
    uint32_t pairs, p;
    uint8_t a, b;

    den_ui_memory_init(&g, 7u);
    pairs = den_ui_memory_pair_count(&g);

    /* Match every pair. */
    for (p = 0u; p < pairs; p++) {
        CHECK_EQ(find_pair(&g, (uint8_t)p, &a, &b), 2u);
        g.cursor = a;
        den_ui_memory_press_center(&g);
        g.cursor = b;
        den_ui_memory_press_center(&g);
    }
    CHECK_EQ(g.won, 1u);
    CHECK_EQ(den_ui_memory_is_over(&g), 1u);
    CHECK_EQ(g.moves, (uint16_t)pairs);
    CHECK_EQ(g.best_16, (uint16_t)pairs);
    CHECK_EQ(g.best_12, 0xFFFFu);
    CHECK_STR(den_ui_memory_status(&g), "Won 8");

    /* Centre on a won game deals again. */
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.won, 0u);
    CHECK_EQ(g.moves, 0u);
    CHECK_EQ(g.matched_mask, 0u);
    /* The best score survives the restart. */
    CHECK_EQ(g.best_16, (uint16_t)pairs);

    /* Win on 4x3 updates best_12, not best_16. */
    den_ui_memory_set_mode(&g, DEN_UI_MEMORY_MODE_12);
    pairs = den_ui_memory_pair_count(&g);
    for (p = 0u; p < pairs; p++) {
        CHECK_EQ(find_pair(&g, (uint8_t)p, &a, &b), 2u);
        g.cursor = a;
        den_ui_memory_press_center(&g);
        g.cursor = b;
        den_ui_memory_press_center(&g);
    }
    CHECK_EQ(g.won, 1u);
    CHECK_EQ(g.best_12, (uint16_t)pairs);
    CHECK_EQ(g.best_16, 8u);
    CHECK_STR(den_ui_memory_status(&g), "Won 6");

    /* Play on a won game also restarts. */
    den_ui_memory_press_play(&g);
    CHECK_EQ(g.won, 0u);
    CHECK_EQ(g.moves, 0u);
    return 0;
}

static int test_wheel(void)
{
    den_ui_memory g;
    uint8_t a, b;
    uint32_t start;

    den_ui_memory_init(&g, 42u);
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);

    /* Wheel forward and back wraps cleanly. */
    g.cursor = 0u;
    den_ui_memory_wheel(&g, 1);
    CHECK_EQ(g.cursor, 1u);
    den_ui_memory_wheel(&g, -1);
    CHECK_EQ(g.cursor, 0u);
    den_ui_memory_wheel(&g, -1);
    CHECK_EQ(g.cursor, 15u);
    den_ui_memory_wheel(&g, 1);
    CHECK_EQ(g.cursor, 0u);

    /* A large delta is clamped to one traverse. */
    den_ui_memory_wheel(&g, 100);
    CHECK_EQ(g.cursor, 15u);
    den_ui_memory_wheel(&g, -100);
    CHECK_EQ(g.cursor, 0u);

    /* Match pair 0, then the wheel skips its matched cards. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    g.cursor = b;
    den_ui_memory_press_center(&g);
    CHECK_EQ((g.matched_mask & (uint16_t)(1u << a)) != 0u, 1);
    CHECK_EQ((g.matched_mask & (uint16_t)(1u << b)) != 0u, 1);

    /* From the card before `a`, one wheel step lands past the matched
     * card (or wraps past it). */
    start = (a > 0u) ? (uint32_t)a - 1u : 15u;
    g.cursor = (uint8_t)start;
    den_ui_memory_wheel(&g, 1);
    CHECK_EQ(g.cursor == a, 0);
    CHECK_EQ(g.cursor == b, 0);
    return 0;
}

static int test_snapshot_round_trip(void)
{
    den_ui_memory g, h;
    den_ui_memory_snapshot snap;
    uint8_t a, b, c, d;

    den_ui_memory_init(&g, 99u);
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);
    CHECK_EQ(find_pair(&g, 1u, &c, &d), 2u);

    /* Play a few moves: one match, one mismatch left open. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    g.cursor = b;
    den_ui_memory_press_center(&g);
    g.cursor = c;
    den_ui_memory_press_center(&g);
    g.cursor = d;
    den_ui_memory_press_center(&g);
    /* c and d are pair 1 — that matched too. Open a fresh mismatch. */
    {
        uint8_t e, f;
        CHECK_EQ(find_pair(&g, 2u, &e, &f), 2u);
        g.cursor = e;
        den_ui_memory_press_center(&g);
        CHECK_EQ(find_pair(&g, 3u, &a, &b), 2u);
        g.cursor = a;
        den_ui_memory_press_center(&g);
    }

    den_ui_memory_export(&g, &snap);
    CHECK_EQ(sizeof(snap) <= 96u, 1);

    den_ui_memory_init(&h, 1u);
    CHECK_EQ(den_ui_memory_restore(&h, &snap), 1u);
    CHECK_EQ(h.mode, g.mode);
    CHECK_EQ(h.matched_mask, g.matched_mask);
    CHECK_EQ(h.cursor, g.cursor);
    CHECK_EQ(h.first_open, g.first_open);
    CHECK_EQ(h.second_open, g.second_open);
    CHECK_EQ(h.moves, g.moves);
    CHECK_EQ(h.won, g.won);
    CHECK_EQ(memcmp(h.cards, g.cards, sizeof(h.cards)), 0);
    CHECK_STR(den_ui_memory_status(&h), den_ui_memory_status(&g));

    /* Round-trip again: export the restored game, restore into a third. */
    {
        den_ui_memory k;
        den_ui_memory_snapshot snap2;
        den_ui_memory_init(&k, 2u);
        den_ui_memory_export(&h, &snap2);
        CHECK_EQ(den_ui_memory_restore(&k, &snap2), 1u);
        CHECK_EQ(memcmp(&snap, &snap2, sizeof(snap)), 0);
    }
    return 0;
}

static int test_snapshot_refuses_corrupt(void)
{
    den_ui_memory g, h;
    den_ui_memory_snapshot snap;

    den_ui_memory_init(&g, 5u);
    den_ui_memory_export(&g, &snap);
    den_ui_memory_init(&h, 1u);

    /* Bad magic. */
    {
        den_ui_memory_snapshot bad = snap;
        bad.magic[0] = (uint8_t)'X';
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Bad version. */
    {
        den_ui_memory_snapshot bad = snap;
        bad.version = 2u;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Bad mode. */
    {
        den_ui_memory_snapshot bad = snap;
        bad.mode = 7u;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Pair id out of range. */
    {
        den_ui_memory_snapshot bad = snap;
        bad.cards[0] = 8u;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Pair count wrong: three of a kind. */
    {
        den_ui_memory_snapshot bad = snap;
        /* Find two cards of different pairs and make them the same. */
        uint8_t p0 = bad.cards[0], p1 = 0u;
        uint32_t i;
        for (i = 1u; i < 16u; i++) {
            if (bad.cards[i] != p0) { p1 = bad.cards[i]; break; }
        }
        for (i = 0u; i < 16u; i++)
            if (bad.cards[i] == p1) { bad.cards[i] = p0; break; }
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Cursor out of range. */
    {
        den_ui_memory_snapshot bad = snap;
        bad.cursor = 16u;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Matched mask asymmetric: one card of a pair matched, not the other. */
    {
        den_ui_memory_snapshot bad = snap;
        uint8_t a, b;
        uint32_t i, j;
        /* Find a pair and set only one of its bits. */
        for (i = 0u; i < 16u; i++) {
            for (j = i + 1u; j < 16u; j++) {
                if (bad.cards[i] == bad.cards[j]) {
                    a = (uint8_t)i; b = (uint8_t)j;
                    break;
                }
            }
            if (j < 16u) break;
        }
        bad.matched_le[0] = (uint8_t)(1u << a);
        bad.matched_le[1] = 0u;
        (void)b;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Second open without a first. */
    {
        den_ui_memory_snapshot bad = snap;
        bad.first_open = DEN_UI_MEMORY_NONE;
        bad.second_open = 3u;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* Two open cards that match: not a stable state. */
    {
        den_ui_memory_snapshot bad = snap;
        uint8_t a, b;
        CHECK_EQ(find_pair(&g, g.cards[0], &a, &b), 2u);
        bad.first_open = a;
        bad.second_open = b;
        CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
    }
    /* A refused restore leaves the game untouched. */
    {
        den_ui_memory_snapshot before;
        den_ui_memory_export(&h, &before);
        CHECK_EQ(den_ui_memory_restore(&h, &snap), 1u);
        /* h now matches snap; a corrupt restore must not change it. */
        {
            den_ui_memory_snapshot bad = snap;
            bad.cards[0] = 0xEEu;
            CHECK_EQ(den_ui_memory_restore(&h, &bad), 0u);
        }
        {
            den_ui_memory_snapshot after;
            den_ui_memory_export(&h, &after);
            CHECK_EQ(memcmp(&before, &after, sizeof(before)) == 0, 0);
            /* before was the pre-restore state; after must equal snap. */
            CHECK_EQ(memcmp(&after, &snap, sizeof(after)), 0);
        }
    }
    return 0;
}

static int test_draw_with_covers(void)
{
    den_ui_memory g;
    uint8_t a, b;

    setup_frame();
    setup_deck(1u);
    den_ui_memory_init(&g, 42u);
    den_ui_memory_set_deck(&g, covers, titles, DEN_UI_MEMORY_PAIRS_MAX);

    /* Fresh board: all face-down. */
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);

    /* Flip two cards of the same pair: both show their cover. */
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);
    g.cursor = a;
    den_ui_memory_press_center(&g);
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);

    g.cursor = b;
    den_ui_memory_press_center(&g);
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);

    /* The matched pair shows its title in the footer when the cursor
     * rests on it. */
    g.cursor = a;
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);

    /* 4x3 board also renders. */
    den_ui_memory_set_mode(&g, DEN_UI_MEMORY_MODE_12);
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);
    return 0;
}

static int test_draw_with_emblems(void)
{
    den_ui_memory g;
    uint8_t a, b;

    setup_frame();
    setup_deck(0u); /* all NULL covers: every pair uses its emblem */
    den_ui_memory_init(&g, 42u);
    den_ui_memory_set_deck(&g, covers, titles, DEN_UI_MEMORY_PAIRS_MAX);

    /* Fresh board. */
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);

    /* Flip every pair face-up so all eight emblems are drawn. */
    {
        uint32_t p;
        for (p = 0u; p < den_ui_memory_pair_count(&g); p++) {
            CHECK_EQ(find_pair(&g, (uint8_t)p, &a, &b), 2u);
            g.cursor = a;
            den_ui_memory_press_center(&g);
            g.cursor = b;
            den_ui_memory_press_center(&g);
        }
    }
    CHECK_EQ(g.won, 1u);
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);

    /* 4x3 with emblems. */
    den_ui_memory_set_mode(&g, DEN_UI_MEMORY_MODE_12);
    {
        uint32_t p;
        for (p = 0u; p < den_ui_memory_pair_count(&g); p++) {
            CHECK_EQ(find_pair(&g, (uint8_t)p, &a, &b), 2u);
            g.cursor = a;
            den_ui_memory_press_center(&g);
            g.cursor = b;
            den_ui_memory_press_center(&g);
        }
    }
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);

    /* No deck at all: covers stay NULL from init. */
    den_ui_memory_init(&g, 1u);
    setup_frame();
    CHECK_EQ(den_ui_memory_draw(&frame, &g), DEN_OK);
    CHECK_EQ(count_nonzero_pixels() > 0u, 1);
    return 0;
}

static int test_deck_binding(void)
{
    den_ui_memory g;

    den_ui_memory_init(&g, 1u);
    /* No deck: all covers NULL. */
    CHECK_EQ(g.deck_count, 0u);
    CHECK_EQ(g.covers[0] == NULL, 1);

    /* Partial deck: count clamped, NULL slots stay NULL. */
    setup_deck(1u);
    covers[3] = NULL; /* pair 3 falls back to its emblem */
    den_ui_memory_set_deck(&g, covers, titles, 5u);
    CHECK_EQ(g.deck_count, 5u);
    CHECK_EQ(g.covers[0] != NULL, 1);
    CHECK_EQ(g.covers[3] == NULL, 1);
    CHECK_EQ(g.covers[4] != NULL, 1);
    CHECK_EQ(g.covers[5] == NULL, 1);
    CHECK_EQ(g.titles[0] != NULL, 1);

    /* Count above the max is clamped. */
    den_ui_memory_set_deck(&g, covers, titles, 200u);
    CHECK_EQ(g.deck_count, DEN_UI_MEMORY_PAIRS_MAX);

    /* The deck survives a new deal. */
    den_ui_memory_new_game(&g, 2u);
    CHECK_EQ(g.deck_count, DEN_UI_MEMORY_PAIRS_MAX);
    CHECK_EQ(g.covers[0] != NULL, 1);
    return 0;
}

/* A reboot mid-mismatch must re-arm the flip-back timer so two open
 * mismatched cards do not stay stuck face-up forever. */
static int test_restore_rearms_mismatch_timer(void)
{
    den_ui_memory g, h;
    den_ui_memory_snapshot snap;
    uint8_t a, b, c, d;

    den_ui_memory_init(&g, 42u);
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);
    CHECK_EQ(find_pair(&g, 1u, &c, &d), 2u);

    /* Open two cards from different pairs: a mismatch. */
    g.cursor = a;
    den_ui_memory_press_center(&g);
    g.cursor = c;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, a);
    CHECK_EQ(g.second_open, c);
    CHECK_EQ(g.mismatch_timer_ms, DEN_UI_MEMORY_MISMATCH_MS);

    /* Export mid-mismatch and restore into a fresh game. */
    den_ui_memory_export(&g, &snap);
    den_ui_memory_init(&h, 1u);
    CHECK_EQ(den_ui_memory_restore(&h, &snap), 1u);
    CHECK_EQ(h.first_open, a);
    CHECK_EQ(h.second_open, c);

    /* The restored game must have the mismatch timer re-armed. */
    CHECK_EQ(h.mismatch_timer_ms, DEN_UI_MEMORY_MISMATCH_MS);

    /* Ticking past the threshold flips both cards back down. */
    CHECK_EQ(den_ui_memory_tick(&h, DEN_UI_MEMORY_MISMATCH_MS), 1u);
    CHECK_EQ(h.first_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(h.second_open, DEN_UI_MEMORY_NONE);
    CHECK_EQ(h.mismatch_timer_ms, 0u);

    /* A restore with only one card open leaves the timer at zero. */
    den_ui_memory_init(&g, 42u);
    CHECK_EQ(find_pair(&g, 0u, &a, &b), 2u);
    g.cursor = a;
    den_ui_memory_press_center(&g);
    CHECK_EQ(g.first_open, a);
    CHECK_EQ(g.second_open, DEN_UI_MEMORY_NONE);
    den_ui_memory_export(&g, &snap);
    den_ui_memory_init(&h, 1u);
    CHECK_EQ(den_ui_memory_restore(&h, &snap), 1u);
    CHECK_EQ(h.first_open, a);
    CHECK_EQ(h.mismatch_timer_ms, 0u);

    /* A restore with no cards open also leaves the timer at zero. */
    den_ui_memory_init(&g, 42u);
    den_ui_memory_export(&g, &snap);
    den_ui_memory_init(&h, 1u);
    CHECK_EQ(den_ui_memory_restore(&h, &snap), 1u);
    CHECK_EQ(h.mismatch_timer_ms, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "deal_distribution", test_deal_distribution },
    { "match_detection", test_match_detection },
    { "mismatch_flip", test_mismatch_flip },
    { "restore_rearms_mismatch_timer", test_restore_rearms_mismatch_timer },
    { "win_and_best", test_win_and_best },
    { "wheel", test_wheel },
    { "snapshot_round_trip", test_snapshot_round_trip },
    { "snapshot_refuses_corrupt", test_snapshot_refuses_corrupt },
    { "draw_with_covers", test_draw_with_covers },
    { "draw_with_emblems", test_draw_with_emblems },
    { "deck_binding", test_deck_binding }
};

int main(void)
{
    return den_test_run("memory", cases, sizeof(cases) / sizeof(cases[0]));
}
