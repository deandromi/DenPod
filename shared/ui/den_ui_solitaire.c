/* den_ui_solitaire.c — Klondike: deal, wheel stops, holds, and the table. */
#include "den_ui_solitaire.h"
#include "den_ui_albums.h"
#include "den_ui_art.h"
#include "den_ui_room.h"
#include "den_ui_type.h"
#define SOL_CARD_W 32u
#define SOL_CARD_H 44u
#define SOL_TOP_Y 36u
#define SOL_STOCK_X 12u
#define SOL_WASTE_X 52u
#define SOL_FOUND_X0 156u
#define SOL_FOUND_STEP 40u
#define SOL_TAB_Y 90u
#define SOL_TAB_X0 12u
#define SOL_TAB_STEP 44u
#define SOL_FAN_BOTTOM 216u
#define SOL_FOOTER1_Y 224u
#define SOL_FOOTER2_Y 234u
typedef char sol_snapshot_fits[(sizeof(den_ui_solitaire_snapshot) <= 256u) ? 1 : -1];
static const char *const sol_ranks[13] = {
    "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"
};
/* Suit markers as 7x7 string art, the chess pieces' idiom: '#' is ink.
 * Suits are 0 spades, 1 hearts, 2 diamonds, 3 clubs. */
static const char *const sol_pips[4][7] = {
    { "...#...", "..###..", ".#####.", "#######", "#######", ".##.##.", "...#..." },
    { ".##.##.", "#######", "#######", "#######", ".#####.", "..###..", "...#..." },
    { "...#...", "..###..", ".#####.", "#######", ".#####.", "..###..", "...#..." },
    { "..###..", "..###..", "..###..", "###.###", "###.###", ".##.##.", "...#..." }
};
static uint8_t card_make(uint32_t suit, uint32_t rank) { return (uint8_t)((suit << 4) | rank); }
static uint32_t card_suit(uint8_t card) { return (uint32_t)(card >> 4); }
static uint32_t card_rank(uint8_t card) { return (uint32_t)(card & 0x0Fu); }
static uint32_t card_red(uint8_t card) { uint32_t s = card_suit(card); return ((s == 1u) || (s == 2u)) ? 1u : 0u; }
static uint8_t card_valid(uint8_t card) { uint32_t r = card_rank(card); return (card != 0u && r >= 1u && r <= 13u && card_suit(card) <= 3u) ? 1u : 0u; }

/* --- the wheel's stop list: Stock, Waste (when it holds cards), the four
 * Foundations, then each column — one stop per face-up card, the top of the
 * fan first, or one stop for an empty column. */
static uint32_t col_stops(const den_ui_solitaire *g, uint32_t c) { return (g->tab_count[c] == 0u) ? 1u : (uint32_t)g->tab_faceup[c]; }
uint32_t den_ui_solitaire_stops(const den_ui_solitaire *game)
{
    uint32_t n = 1u, c;
    if (game == NULL) return 0u;
    if (game->waste_count > 0u) n++;
    n += DEN_UI_SOLITAIRE_FOUNDATIONS;
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) n += col_stops(game, c);
    return n;
}
static void stop_loc(const den_ui_solitaire *g, uint32_t index, uint8_t *kind, uint8_t *where, uint8_t *card)
{
    uint32_t c;
    *kind = (uint8_t)DEN_UI_SOL_PILE_STOCK; *where = 0u; *card = 0u;
    if (index == 0u) return;
    index--;
    if (g->waste_count > 0u) {
        if (index == 0u) { *kind = (uint8_t)DEN_UI_SOL_PILE_WASTE; return; }
        index--;
    }
    if (index < DEN_UI_SOLITAIRE_FOUNDATIONS) {
        *kind = (uint8_t)DEN_UI_SOL_PILE_FOUNDATION; *where = (uint8_t)index; return;
    }
    index -= DEN_UI_SOLITAIRE_FOUNDATIONS;
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        uint32_t n = col_stops(g, c);
        if (index < n) {
            *kind = (uint8_t)DEN_UI_SOL_PILE_TABLEAU; *where = (uint8_t)c;
            *card = (g->tab_count[c] == 0u) ? 0u
                    : (uint8_t)((uint32_t)g->tab_count[c] -
                                (uint32_t)g->tab_faceup[c] + index);
            return;
        }
        index -= n;
    }
}
static uint32_t loc_stop(const den_ui_solitaire *g, uint8_t kind, uint8_t where, uint8_t card)
{
    uint32_t idx = 1u, c;
    if (kind == (uint8_t)DEN_UI_SOL_PILE_STOCK) return 0u;
    if (kind == (uint8_t)DEN_UI_SOL_PILE_WASTE)
        return (g->waste_count > 0u) ? idx : 0u;
    if (g->waste_count > 0u) idx++;
    if (kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) return idx + (uint32_t)where;
    idx += DEN_UI_SOLITAIRE_FOUNDATIONS;
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        if (where == c) {
            if (g->tab_count[c] == 0u) return idx;
            return idx + ((uint32_t)card - ((uint32_t)g->tab_count[c] - g->tab_faceup[c]));
        }
        idx += col_stops(g, c);
    }
    return 0u;
}
/* Keep the cursor on a stop that exists after any change. */
static void fix_cursor(den_ui_solitaire *g)
{
    if (g->cur_kind == (uint8_t)DEN_UI_SOL_PILE_WASTE) {
        if (g->waste_count == 0u) {
            g->cur_kind = (uint8_t)DEN_UI_SOL_PILE_STOCK; g->cur_where = 0u; g->cur_card = 0u;
        }
    } else if (g->cur_kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) {
        if (g->cur_where > 3u) g->cur_where = 0u;
        g->cur_card = 0u;
    } else if (g->cur_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU) {
        uint32_t c = g->cur_where;
        if (c >= DEN_UI_SOLITAIRE_COLS) { c = 0u; g->cur_where = 0u; }
        if (g->tab_count[c] == 0u) {
            g->cur_card = 0u;
        } else {
            uint32_t lo = (uint32_t)g->tab_count[c] - g->tab_faceup[c];
            uint32_t hi = (uint32_t)g->tab_count[c] - 1u, k = g->cur_card;
            if (k < lo) k = lo;
            if (k > hi) k = hi;
            g->cur_card = (uint8_t)k;
        }
    } else if (g->cur_kind != (uint8_t)DEN_UI_SOL_PILE_STOCK) {
        g->cur_kind = (uint8_t)DEN_UI_SOL_PILE_STOCK; g->cur_where = 0u; g->cur_card = 0u;
    }
}
static void refresh_texts(den_ui_solitaire *g)
{
    char num[12];
    uint32_t len = 0u, total = 0u, f;
    for (f = 0u; f < DEN_UI_SOLITAIRE_FOUNDATIONS; f++) total += g->foundation[f];
    g->status_text[0] = '\0';
    if (g->won != 0u) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Won");
    } else {
        den_ui_games_fmt_u32(num, sizeof(num), total);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, num);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, " / 52");
    }
    len = 0u; g->score_text[0] = '\0';
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, "Score ");
    den_ui_games_fmt_u32(num, sizeof(num), g->score);
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, num);
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, "  Moves ");
    den_ui_games_fmt_u32(num, sizeof(num), g->moves);
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, num);
}
uint8_t den_ui_solitaire_is_won(const den_ui_solitaire *game)
{
    uint32_t f;
    if (game == NULL) return 0u;
    for (f = 0u; f < DEN_UI_SOLITAIRE_FOUNDATIONS; f++)
        if (game->foundation[f] != 13u) return 0u;
    return 1u;
}
const char *den_ui_solitaire_status(const den_ui_solitaire *game) { return (game == NULL) ? "" : game->status_text; }
static void after_action(den_ui_solitaire *g)
{
    g->won = den_ui_solitaire_is_won(g);
    fix_cursor(g);
    refresh_texts(g);
}

/* --- dealing --- */
/* A uniform pick in [0, limit] (limit <= 51) by rejection against a mask:
 * no divide, and the cap keeps the loop bounded. */
static uint32_t rng_below(den_ui_game_rng *rng, uint32_t limit)
{
    uint32_t r = 0u, t;
    for (t = 0u; t < 32u; t++) {
        r = den_ui_game_rng_next(rng) & 63u;
        if (r <= limit) break;
    }
    return (r > limit) ? limit : r;
}
void den_ui_solitaire_new_game(den_ui_solitaire *game, uint32_t seed)
{
    uint8_t deck[52];
    uint32_t idx = 0u, s, r, c, k, i;
    if (game == NULL) return;
    for (s = 0u; s < 4u; s++)
        for (r = 1u; r <= 13u; r++) deck[idx++] = card_make(s, r);
    den_ui_game_rng_seed(&game->rng, seed);
    for (i = 51u; i > 0u; i--) {
        uint32_t j = rng_below(&game->rng, i);
        uint8_t tmp = deck[i];
        deck[i] = deck[j]; deck[j] = tmp;
    }
    idx = 0u;
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        for (k = 0u; k <= c; k++) game->tab[c][k] = deck[idx++];
        for (k = c + 1u; k < DEN_UI_SOLITAIRE_COL_MAX; k++) game->tab[c][k] = 0u;
        game->tab_count[c] = (uint8_t)(c + 1u);
        game->tab_faceup[c] = 1u;
    }
    for (k = 0u; k < DEN_UI_SOLITAIRE_STOCK_MAX; k++) game->stock[k] = deck[idx++];
    game->stock_count = (uint8_t)DEN_UI_SOLITAIRE_STOCK_MAX;
    for (k = 0u; k < DEN_UI_SOLITAIRE_WASTE_MAX; k++) game->waste[k] = 0u;
    game->waste_count = 0u;
    for (s = 0u; s < DEN_UI_SOLITAIRE_FOUNDATIONS; s++) game->foundation[s] = 0u;
    game->score = 0u; game->moves = 0u;
    game->held = 0u; game->held_kind = 0u; game->held_where = 0u; game->held_card = 0u;
    game->won = 0u; game->motion = 0u;
    game->cur_kind = (uint8_t)DEN_UI_SOL_PILE_STOCK; game->cur_where = 0u; game->cur_card = 0u;
    refresh_texts(game);
}
void den_ui_solitaire_init(den_ui_solitaire *game, uint32_t seed)
{
    if (game == NULL) return;
    game->still = 0u; game->draw_three = 0u;
    den_ui_solitaire_new_game(game, seed);
}

/* --- holds and moves --- */
static uint8_t held_card_byte(const den_ui_solitaire *g)
{
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_WASTE) {
        if (g->waste_count == 0u) return 0u;
        return g->waste[g->waste_count - 1u];
    }
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) {
        if (g->held_where > 3u || g->foundation[g->held_where] == 0u) return 0u;
        return card_make(g->held_where, g->foundation[g->held_where]);
    }
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU) {
        if (g->held_where >= DEN_UI_SOLITAIRE_COLS ||
            g->held_card >= g->tab_count[g->held_where]) return 0u;
        return g->tab[g->held_where][g->held_card];
    }
    return 0u;
}
static uint32_t held_run(const den_ui_solitaire *g)
{
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU) {
        if (g->held_where >= DEN_UI_SOLITAIRE_COLS ||
            g->held_card >= g->tab_count[g->held_where]) return 0u;
        return (uint32_t)(g->tab_count[g->held_where] - g->held_card);
    }
    return 1u;
}
static uint32_t held_collect(const den_ui_solitaire *g, uint8_t *out)
{
    uint32_t n = held_run(g), i;
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU) {
        for (i = 0u; i < n; i++) out[i] = g->tab[g->held_where][g->held_card + i];
    } else if (n > 0u) {
        out[0] = held_card_byte(g);
    }
    return n;
}
static uint8_t can_place_found(const den_ui_solitaire *g, uint32_t f)
{
    uint8_t card;
    if (g->held == 0u || f >= DEN_UI_SOLITAIRE_FOUNDATIONS) return 0u;
    if (held_run(g) != 1u) return 0u;
    card = held_card_byte(g);
    if (card == 0u || card_suit(card) != f) return 0u;
    return (card_rank(card) == (uint32_t)g->foundation[f] + 1u) ? 1u : 0u;
}
static uint8_t can_place_tab(const den_ui_solitaire *g, uint32_t c)
{
    uint8_t first, top;
    if (g->held == 0u || c >= DEN_UI_SOLITAIRE_COLS) return 0u;
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU && g->held_where == c) return 0u;
    if ((uint32_t)g->tab_count[c] + held_run(g) > DEN_UI_SOLITAIRE_COL_MAX) return 0u;
    first = held_card_byte(g);
    if (first == 0u) return 0u;
    if (g->tab_count[c] == 0u) return (card_rank(first) == 13u) ? 1u : 0u;
    top = g->tab[c][g->tab_count[c] - 1u];
    if (card_rank(top) != card_rank(first) + 1u) return 0u;
    if (card_red(top) == card_red(first)) return 0u;
    return 1u;
}
/* Take the held cards out of their source pile, flipping a newly exposed
 * tableau card (+5). The hold itself is cleared. */
static void remove_held(den_ui_solitaire *g)
{
    if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_WASTE) {
        if (g->waste_count > 0u) { g->waste_count--; g->waste[g->waste_count] = 0u; }
    } else if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) {
        if (g->held_where <= 3u && g->foundation[g->held_where] > 0u)
            g->foundation[g->held_where]--;
    } else if (g->held_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU) {
        uint32_t c = g->held_where, n = g->tab_count[c], k = g->held_card;
        uint32_t face_lo = n - g->tab_faceup[c];
        uint32_t remaining = (k > face_lo) ? (k - face_lo) : 0u, i;
        g->tab_count[c] = (uint8_t)k;
        for (i = k; i < DEN_UI_SOLITAIRE_COL_MAX; i++) g->tab[c][i] = 0u;
        if (remaining == 0u && k > 0u) { remaining = 1u; g->score += 5u; }
        g->tab_faceup[c] = (uint8_t)remaining;
    }
    g->held = 0u;
}
static void place_found(den_ui_solitaire *g, uint32_t f)
{
    remove_held(g);
    g->foundation[f]++; g->score += 10u; g->moves++;
    after_action(g);
}
static void place_tab(den_ui_solitaire *g, uint32_t c)
{
    uint8_t run[DEN_UI_SOLITAIRE_COL_MAX];
    uint32_t n = held_collect(g, run), src = g->held_kind;
    uint32_t base = g->tab_count[c], i;
    remove_held(g);
    for (i = 0u; i < n; i++) g->tab[c][base + i] = run[i];
    g->tab_count[c] = (uint8_t)(base + n);
    g->tab_faceup[c] = (uint8_t)(g->tab_faceup[c] + n);
    if (src == (uint8_t)DEN_UI_SOL_PILE_WASTE) g->score += 5u;
    else if (src == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION)
        g->score = (g->score >= 15u) ? g->score - 15u : 0u;
    g->moves++;
    after_action(g);
}
/* Stock: draw one or three, or recycle the waste back (order preserved). */
static void draw_stock(den_ui_solitaire *g)
{
    uint32_t i;
    if (g->stock_count > 0u) {
        uint32_t n = (g->draw_three != 0u) ? 3u : 1u, old = g->stock_count;
        if (n > g->stock_count) n = g->stock_count;
        if (n > (uint32_t)(DEN_UI_SOLITAIRE_WASTE_MAX - g->waste_count))
            n = (uint32_t)(DEN_UI_SOLITAIRE_WASTE_MAX - g->waste_count);
        for (i = 0u; i < n; i++) g->waste[g->waste_count + i] = g->stock[old - 1u - i];
        g->waste_count = (uint8_t)(g->waste_count + n);
        g->stock_count = (uint8_t)(old - n);
        for (i = g->stock_count; i < old; i++) g->stock[i] = 0u;
        g->moves++;
    } else if (g->waste_count > 0u) {
        uint32_t wc = g->waste_count;
        uint32_t penalty = (g->draw_three != 0u) ? 20u : 10u;
        for (i = 0u; i < wc; i++) g->stock[i] = g->waste[wc - 1u - i];
        for (i = wc; i < DEN_UI_SOLITAIRE_STOCK_MAX; i++) g->stock[i] = 0u;
        for (i = 0u; i < DEN_UI_SOLITAIRE_WASTE_MAX; i++) g->waste[i] = 0u;
        g->stock_count = (uint8_t)wc; g->waste_count = 0u;
        g->score = (g->score >= penalty) ? g->score - penalty : 0u;
        g->moves++;
    }
    after_action(g);
}

/* --- input --- */
void den_ui_solitaire_wheel(den_ui_solitaire *game, int32_t delta)
{
    uint32_t stops;
    int32_t limit, at;
    uint8_t kind, where, card;
    if (game == NULL) return;
    stops = den_ui_solitaire_stops(game);
    if (stops == 0u) return;
    limit = (int32_t)stops - 1;
    if (delta > limit) delta = limit;
    if (delta < -limit) delta = -limit;
    at = (int32_t)loc_stop(game, game->cur_kind, game->cur_where, game->cur_card) + delta;
    while (at >= (int32_t)stops) at -= (int32_t)stops;
    while (at < 0) at += (int32_t)stops;
    stop_loc(game, (uint32_t)at, &kind, &where, &card);
    if (kind != game->cur_kind || where != game->cur_where || card != game->cur_card)
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    game->cur_kind = kind; game->cur_where = where; game->cur_card = card;
}
void den_ui_solitaire_press_center(den_ui_solitaire *game)
{
    uint8_t kind, where, card;
    if (game == NULL) return;
    if (game->won != 0u) {
        den_ui_solitaire_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    kind = game->cur_kind; where = game->cur_where; card = game->cur_card;
    if (game->held == 0u) {
        if (kind == (uint8_t)DEN_UI_SOL_PILE_STOCK) {
            draw_stock(game);
        } else if (kind == (uint8_t)DEN_UI_SOL_PILE_WASTE) {
            if (game->waste_count > 0u) {
                game->held = 1u; game->held_kind = (uint8_t)DEN_UI_SOL_PILE_WASTE;
                game->held_where = 0u; game->held_card = (uint8_t)(game->waste_count - 1u);
            }
        } else if (kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) {
            if (where <= 3u && game->foundation[where] > 0u) {
                game->held = 1u; game->held_kind = (uint8_t)DEN_UI_SOL_PILE_FOUNDATION;
                game->held_where = where;
                game->held_card = (uint8_t)(game->foundation[where] - 1u);
            }
        } else if (where < DEN_UI_SOLITAIRE_COLS && game->tab_count[where] > 0u) {
            uint32_t n = game->tab_count[where];
            uint32_t lo = n - game->tab_faceup[where], k = card;
            if (k < lo) k = lo;
            if (k >= n) k = n - 1u;
            game->held = 1u; game->held_kind = (uint8_t)DEN_UI_SOL_PILE_TABLEAU;
            game->held_where = where; game->held_card = (uint8_t)k;
        }
        return;
    }
    /* Holding: the source pile puts the run back, a legal target takes it,
     * anything else keeps the hold so a mis-turn costs nothing. */
    if (kind == game->held_kind && where == game->held_where) { game->held = 0u; return; }
    if (kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION && can_place_found(game, where))
        place_found(game, where);
    else if (kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU && can_place_tab(game, where))
        place_tab(game, where);
}
void den_ui_solitaire_press_play(den_ui_solitaire *game)
{
    uint8_t card;
    uint32_t f;
    if (game == NULL || game->won != 0u) return;
    if (game->held == 0u) {
        /* Stage the cursor card as a hold, then try its foundation. */
        if (game->cur_kind == (uint8_t)DEN_UI_SOL_PILE_WASTE && game->waste_count > 0u) {
            game->held = 1u; game->held_kind = (uint8_t)DEN_UI_SOL_PILE_WASTE;
            game->held_where = 0u; game->held_card = (uint8_t)(game->waste_count - 1u);
        } else if (game->cur_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU &&
                   game->cur_where < DEN_UI_SOLITAIRE_COLS &&
                   game->tab_count[game->cur_where] > 0u &&
                   game->cur_card == (uint8_t)(game->tab_count[game->cur_where] - 1u)) {
            game->held = 1u; game->held_kind = (uint8_t)DEN_UI_SOL_PILE_TABLEAU;
            game->held_where = game->cur_where; game->held_card = game->cur_card;
        } else {
            return;
        }
    }
    if (held_run(game) != 1u) return;
    card = held_card_byte(game);
    if (card == 0u) { game->held = 0u; return; }
    f = card_suit(card);
    if (can_place_found(game, f)) place_found(game, f);
    else game->held = 0u;
}
uint8_t den_ui_solitaire_cancel_hold(den_ui_solitaire *game)
{
    if (game == NULL || game->held == 0u) return 0u;
    game->held = 0u;
    return 1u;
}

/* --- snapshot --- */
static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu); dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu); dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static uint32_t get_le32(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}
void den_ui_solitaire_export(const den_ui_solitaire *game, den_ui_solitaire_snapshot *snap)
{
    uint32_t i, c;
    if (game == NULL || snap == NULL) return;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) ((uint8_t *)snap)[i] = 0u;
    snap->magic[0] = (uint8_t)'S'; snap->magic[1] = (uint8_t)'L';
    snap->version = 1u;
    snap->flags = (game->draw_three != 0u) ? 1u : 0u;
    snap->cur_kind = game->cur_kind; snap->cur_where = game->cur_where;
    snap->cur_card = game->cur_card;
    snap->stock_count = game->stock_count; snap->waste_count = game->waste_count;
    for (i = 0u; i < DEN_UI_SOLITAIRE_FOUNDATIONS; i++)
        snap->foundation[i] = game->foundation[i];
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        snap->tab_count[c] = game->tab_count[c];
        snap->tab_faceup[c] = game->tab_faceup[c];
        for (i = 0u; i < DEN_UI_SOLITAIRE_COL_MAX; i++) snap->tab[c][i] = game->tab[c][i];
    }
    for (i = 0u; i < DEN_UI_SOLITAIRE_STOCK_MAX; i++) snap->stock[i] = game->stock[i];
    for (i = 0u; i < DEN_UI_SOLITAIRE_WASTE_MAX; i++) snap->waste[i] = game->waste[i];
    put_le32(snap->score_le, game->score);
    put_le32(snap->moves_le, game->moves);
    put_le32(snap->rng_le, game->rng.state);
}
static void mark_card(uint32_t card, uint32_t *lo, uint32_t *hi, uint8_t *bad)
{
    uint32_t idx = card_suit((uint8_t)card) * 13u + (card_rank((uint8_t)card) - 1u);
    if (idx < 32u) {
        uint32_t bit = 1u << idx;
        if ((*lo & bit) != 0u) *bad = 1u;
        *lo |= bit;
    } else {
        uint32_t bit = 1u << (idx - 32u);
        if ((*hi & bit) != 0u) *bad = 1u;
        *hi |= bit;
    }
}
static uint8_t snapshot_valid(const den_ui_solitaire_snapshot *snap)
{
    uint32_t lo = 0u, hi = 0u, i, c, k;
    uint8_t bad = 0u;
    if (snap->magic[0] != (uint8_t)'S' || snap->magic[1] != (uint8_t)'L') return 0u;
    if (snap->version != 1u || (snap->flags & 0xFEu) != 0u) return 0u;
    if (snap->cur_kind > (uint8_t)DEN_UI_SOL_PILE_TABLEAU) return 0u;
    if (snap->cur_kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) {
        if (snap->cur_where > 3u || snap->cur_card != 0u) return 0u;
    } else if (snap->cur_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU) {
        if (snap->cur_where >= DEN_UI_SOLITAIRE_COLS ||
            snap->cur_card >= DEN_UI_SOLITAIRE_COL_MAX) return 0u;
    } else if (snap->cur_where != 0u || snap->cur_card != 0u) return 0u;
    if (snap->stock_count > DEN_UI_SOLITAIRE_STOCK_MAX ||
        snap->waste_count > DEN_UI_SOLITAIRE_WASTE_MAX ||
        (uint32_t)snap->stock_count + snap->waste_count > DEN_UI_SOLITAIRE_STOCK_MAX)
        return 0u;
    for (i = 0u; i < DEN_UI_SOLITAIRE_FOUNDATIONS; i++) {
        uint32_t r;
        if (snap->foundation[i] > 13u) return 0u;
        for (r = 1u; r <= snap->foundation[i]; r++) mark_card(card_make(i, r), &lo, &hi, &bad);
    }
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        if (snap->tab_count[c] > DEN_UI_SOLITAIRE_COL_MAX ||
            snap->tab_faceup[c] > snap->tab_count[c] ||
            (snap->tab_count[c] > 0u && snap->tab_faceup[c] == 0u)) return 0u;
    }
    for (i = 0u; i < DEN_UI_SOLITAIRE_STOCK_MAX; i++) {
        uint8_t v = snap->stock[i];
        if (i < snap->stock_count) {
            if (card_valid(v) == 0u) return 0u;
            mark_card(v, &lo, &hi, &bad);
        } else if (v != 0u) return 0u;
    }
    for (i = 0u; i < DEN_UI_SOLITAIRE_WASTE_MAX; i++) {
        uint8_t v = snap->waste[i];
        if (i < snap->waste_count) {
            if (card_valid(v) == 0u) return 0u;
            mark_card(v, &lo, &hi, &bad);
        } else if (v != 0u) return 0u;
    }
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        uint32_t n = snap->tab_count[c];
        uint32_t face_lo = n - snap->tab_faceup[c];
        for (k = 0u; k < DEN_UI_SOLITAIRE_COL_MAX; k++) {
            uint8_t v = snap->tab[c][k];
            if (k < n) {
                if (card_valid(v) == 0u) return 0u;
                mark_card(v, &lo, &hi, &bad);
            } else if (v != 0u) return 0u;
        }
        /* The face-up suffix must be a descending alternating run. */
        for (k = face_lo + 1u; k < n; k++) {
            uint8_t prev = snap->tab[c][k - 1u], cur = snap->tab[c][k];
            if (card_rank(cur) + 1u != card_rank(prev) || card_red(cur) == card_red(prev))
                return 0u;
        }
    }
    if (bad != 0u) return 0u;
    /* All 52 cards, each exactly once (foundations included). */
    if (lo != 0xFFFFFFFFu || hi != 0x000FFFFFu) return 0u;
    return 1u;
}
uint8_t den_ui_solitaire_restore(den_ui_solitaire *game, const den_ui_solitaire_snapshot *snap)
{
    uint32_t i, c;
    if (game == NULL || snap == NULL) return 0u;
    if (snapshot_valid(snap) == 0u) return 0u;
    for (i = 0u; i < DEN_UI_SOLITAIRE_STOCK_MAX; i++) game->stock[i] = snap->stock[i];
    for (i = 0u; i < DEN_UI_SOLITAIRE_WASTE_MAX; i++) game->waste[i] = snap->waste[i];
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
        game->tab_count[c] = snap->tab_count[c];
        game->tab_faceup[c] = snap->tab_faceup[c];
        for (i = 0u; i < DEN_UI_SOLITAIRE_COL_MAX; i++) game->tab[c][i] = snap->tab[c][i];
    }
    for (i = 0u; i < DEN_UI_SOLITAIRE_FOUNDATIONS; i++)
        game->foundation[i] = snap->foundation[i];
    game->stock_count = snap->stock_count; game->waste_count = snap->waste_count;
    game->score = get_le32(snap->score_le);
    game->moves = get_le32(snap->moves_le);
    game->rng.state = get_le32(snap->rng_le);
    game->draw_three = ((snap->flags & 1u) != 0u) ? 1u : 0u;
    game->cur_kind = snap->cur_kind; game->cur_where = snap->cur_where;
    game->cur_card = snap->cur_card;
    game->held = 0u; game->held_kind = 0u; game->held_where = 0u; game->held_card = 0u;
    game->motion = 0u;
    game->won = den_ui_solitaire_is_won(game);
    fix_cursor(game);
    refresh_texts(game);
    return 1u;
}

/* --- drawing --- */
static void sol_outline(den_ui_frame *frame, uint16_t x, uint16_t y, uint16_t w, uint16_t h, den_ui_role role)
{
    den_ui_rect r;
    if (w == 0u || h == 0u) return;
    r.x = x; r.y = y; r.w = w; r.h = 1u;
    (void)den_ui_fill(frame, r, role);
    r.y = (uint16_t)((uint32_t)y + (uint32_t)h - 1u);
    (void)den_ui_fill(frame, r, role);
    r.y = y; r.w = 1u; r.h = h;
    (void)den_ui_fill(frame, r, role);
    r.x = (uint16_t)((uint32_t)x + (uint32_t)w - 1u);
    (void)den_ui_fill(frame, r, role);
}
static void sol_focus(den_ui_frame *frame, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    den_ui_rect r;
    if (w < 2u || h < 2u) return;
    r.x = x; r.y = y; r.w = w; r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.y = (uint16_t)((uint32_t)y + (uint32_t)h - 2u);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.y = y; r.w = 2u; r.h = h;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.x = (uint16_t)((uint32_t)x + (uint32_t)w - 2u);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}
static void draw_pip(den_ui_frame *frame, uint16_t x, uint16_t y, uint32_t suit, den_ui_role role)
{
    uint32_t row;
    if (suit > 3u) return;
    for (row = 0u; row < 7u; row++) {
        const char *line = sol_pips[suit][row];
        uint32_t i = 0u;
        while (line[i] != '\0') {
            uint32_t start = i;
            while (line[i] == '#') i++;
            if (i > start) {
                den_ui_rect r = {(uint16_t)(x + start), (uint16_t)(y + row),
                                 (uint16_t)(i - start), 1u};
                (void)den_ui_fill(frame, r, role);
            }
            while (line[i] != '\0' && line[i] != '#') i++;
        }
    }
}
static void draw_card_back(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r = {x, y, SOL_CARD_W, SOL_CARD_H};
    (void)den_ui_fill(frame, r, DEN_UI_MUTED);
    sol_outline(frame, (uint16_t)(x + 2u), (uint16_t)(y + 2u),
                (uint16_t)(SOL_CARD_W - 4u), (uint16_t)(SOL_CARD_H - 4u), DEN_UI_HAIRLINE_ROLE);
    draw_pip(frame, (uint16_t)(x + 12u), (uint16_t)(y + 18u), 2u, DEN_UI_HAIRLINE_ROLE);
}
static void draw_card_face(den_ui_frame *frame, uint16_t x, uint16_t y, uint8_t card)
{
    den_ui_rect r = {x, y, SOL_CARD_W, SOL_CARD_H};
    den_ui_role role = (card_red(card) != 0u) ? DEN_UI_ACCENT : DEN_UI_INK;
    uint32_t rank = card_rank(card);
    (void)den_ui_fill(frame, r, DEN_UI_GROUND);
    sol_outline(frame, x, y, SOL_CARD_W, SOL_CARD_H, DEN_UI_INK);
    if (rank >= 1u && rank <= 13u)
        (void)den_ui_type_draw(frame, DEN_UI_META, (uint16_t)(x + 3u), (int16_t)(y + 12u),
                               sol_ranks[rank - 1u], role);
    draw_pip(frame, (uint16_t)(x + 3u), (uint16_t)(y + 16u), card_suit(card), role);
}
static void draw_slot(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    sol_outline(frame, x, y, SOL_CARD_W, SOL_CARD_H, DEN_UI_HAIRLINE_ROLE);
}
/* Fan geometry: face-down cards step `sd`, face-up cards step `su`, both
 * compressed by subtraction until the column fits above the footer. */
static uint32_t fan_height(uint32_t n, uint32_t d, uint32_t sd, uint32_t su)
{
    uint32_t last = n - 1u;
    uint32_t off = (last <= d) ? last * sd : d * sd + (last - d) * su;
    return off + SOL_CARD_H;
}
static uint16_t fan_y(uint32_t k, uint32_t d, uint32_t sd, uint32_t su) { uint32_t off = (k <= d) ? k * sd : d * sd + (k - d) * su; return (uint16_t)(SOL_TAB_Y + off); }
static void fan_steps(const den_ui_solitaire *g, uint32_t c, uint32_t *sd, uint32_t *su)
{
    uint32_t n = g->tab_count[c];
    uint32_t d = (n > 0u) ? n - g->tab_faceup[c] : 0u;
    uint32_t avail = SOL_FAN_BOTTOM - SOL_TAB_Y, a = 5u, b = 11u;
    if (n == 0u) { *sd = a; *su = b; return; }
    while (b > 4u && fan_height(n, d, a, b) > avail) b--;
    while (a > 2u && fan_height(n, d, a, b) > avail) a--;
    *sd = a; *su = b;
}
static void draw_column(den_ui_frame *frame, const den_ui_solitaire *g, uint32_t c)
{
    uint32_t n = g->tab_count[c];
    uint32_t d = (n > 0u) ? n - g->tab_faceup[c] : 0u;
    uint32_t sd, su, k;
    uint16_t x = (uint16_t)(SOL_TAB_X0 + c * SOL_TAB_STEP);
    fan_steps(g, c, &sd, &su);
    if (n == 0u) {
        uint32_t w;
        draw_slot(frame, x, SOL_TAB_Y);
        w = den_ui_type_width(DEN_UI_META, "K");
        (void)den_ui_type_draw(frame, DEN_UI_META, (uint16_t)(x + ((SOL_CARD_W - w) >> 1)),
                               (int16_t)(SOL_TAB_Y + 26u), "K", DEN_UI_HAIRLINE_ROLE);
        return;
    }
    for (k = 0u; k < n; k++) {
        uint16_t y = fan_y(k, d, sd, su);
        if (k < d) draw_card_back(frame, x, y);
        else draw_card_face(frame, x, y, g->tab[c][k]);
    }
}
static uint32_t waste_visible(const den_ui_solitaire *g) { uint32_t vis = (g->draw_three != 0u) ? 3u : 1u; return (vis > g->waste_count) ? g->waste_count : vis; }
den_err den_ui_solitaire_draw(den_ui_frame *frame, const den_ui_solitaire *game)
{
    den_ui_rect full;
    uint32_t c, f, k;
    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL) return DEN_ERR_STATE;
    full.x = 0u; full.y = 0u; full.w = DEN_FB_W; full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Solitaire", game->status_text, DEN_UI_ROOM_QUIET);
    if (game->stock_count > 0u) {
        draw_card_back(frame, SOL_STOCK_X, SOL_TOP_Y);
    } else {
        draw_slot(frame, SOL_STOCK_X, SOL_TOP_Y);
        den_ui_art_ring(frame, (int32_t)SOL_STOCK_X + 16, (int32_t)SOL_TOP_Y + 22,
                        36, 25, frame->palette->rgb[DEN_UI_HAIRLINE_ROLE]);
    }
    if (game->waste_count > 0u) {
        uint32_t vis = waste_visible(game), i;
        for (i = 0u; i < vis; i++)
            draw_card_face(frame, (uint16_t)(SOL_WASTE_X + i * 10u), SOL_TOP_Y,
                           game->waste[game->waste_count - vis + i]);
    } else {
        draw_slot(frame, SOL_WASTE_X, SOL_TOP_Y);
    }
    for (f = 0u; f < DEN_UI_SOLITAIRE_FOUNDATIONS; f++) {
        uint16_t x = (uint16_t)(SOL_FOUND_X0 + f * SOL_FOUND_STEP);
        if (game->foundation[f] > 0u) {
            draw_card_face(frame, x, SOL_TOP_Y, card_make(f, game->foundation[f]));
        } else {
            draw_slot(frame, x, SOL_TOP_Y);
            draw_pip(frame, (uint16_t)(x + 12u), (uint16_t)(SOL_TOP_Y + 18u), f,
                     DEN_UI_HAIRLINE_ROLE);
        }
    }
    for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) draw_column(frame, game, c);
    if (game->held != 0u) {
        /* Legal destinations get an accent dot while a run is in hand. */
        for (f = 0u; f < DEN_UI_SOLITAIRE_FOUNDATIONS; f++) {
            if (can_place_found(game, f)) {
                den_ui_rect dot = {(uint16_t)(SOL_FOUND_X0 + f * SOL_FOUND_STEP + SOL_CARD_W - 6u),
                                   (uint16_t)(SOL_TOP_Y + 2u), 4u, 4u};
                (void)den_ui_fill(frame, dot, DEN_UI_ACCENT);
            }
        }
        for (c = 0u; c < DEN_UI_SOLITAIRE_COLS; c++) {
            if (can_place_tab(game, c)) {
                uint32_t n = game->tab_count[c];
                uint32_t d = (n > 0u) ? n - game->tab_faceup[c] : 0u;
                uint32_t sd, su;
                uint16_t y = SOL_TAB_Y;
                den_ui_rect dot;
                fan_steps(game, c, &sd, &su);
                if (n > 0u) y = fan_y(n - 1u, d, sd, su);
                dot.x = (uint16_t)(SOL_TAB_X0 + c * SOL_TAB_STEP + SOL_CARD_W - 6u);
                dot.y = (uint16_t)(y + 2u); dot.w = 4u; dot.h = 4u;
                (void)den_ui_fill(frame, dot, DEN_UI_ACCENT);
            }
        }
        if (game->held_kind == (uint8_t)DEN_UI_SOL_PILE_TABLEAU &&
            game->held_where < DEN_UI_SOLITAIRE_COLS) {
            uint32_t hc = game->held_where, n = game->tab_count[hc];
            uint32_t d = n - game->tab_faceup[hc], sd, su;
            fan_steps(game, hc, &sd, &su);
            for (k = game->held_card; k < n; k++) {
                uint16_t y = fan_y(k, d, sd, su);
                uint16_t h = (k + 1u < n) ? (uint16_t)(fan_y(k + 1u, d, sd, su) - y) : SOL_CARD_H;
                den_ui_rect bar = {(uint16_t)(SOL_TAB_X0 + hc * SOL_TAB_STEP), y, 3u, h};
                (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
            }
        } else if (game->held_kind == (uint8_t)DEN_UI_SOL_PILE_WASTE && game->waste_count > 0u) {
            sol_focus(frame, (uint16_t)(SOL_WASTE_X + (waste_visible(game) - 1u) * 10u),
                      SOL_TOP_Y, SOL_CARD_W, SOL_CARD_H);
        } else if (game->held_kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION &&
                   game->held_where <= 3u) {
            sol_focus(frame, (uint16_t)(SOL_FOUND_X0 + game->held_where * SOL_FOUND_STEP),
                      SOL_TOP_Y, SOL_CARD_W, SOL_CARD_H);
        }
    }
    {
        uint8_t kind = game->cur_kind, where = game->cur_where, valid = 1u;
        uint16_t x = 0u, y = 0u, h = SOL_CARD_H;
        if (kind == (uint8_t)DEN_UI_SOL_PILE_STOCK) {
            x = SOL_STOCK_X; y = SOL_TOP_Y;
        } else if (kind == (uint8_t)DEN_UI_SOL_PILE_WASTE) {
            if (game->waste_count == 0u) valid = 0u;
            else {
                x = (uint16_t)(SOL_WASTE_X + (waste_visible(game) - 1u) * 10u);
                y = SOL_TOP_Y;
            }
        } else if (kind == (uint8_t)DEN_UI_SOL_PILE_FOUNDATION) {
            if (where > 3u) valid = 0u;
            else { x = (uint16_t)(SOL_FOUND_X0 + where * SOL_FOUND_STEP); y = SOL_TOP_Y; }
        } else if (where < DEN_UI_SOLITAIRE_COLS) {
            uint32_t n = game->tab_count[where];
            uint32_t d = (n > 0u) ? n - game->tab_faceup[where] : 0u;
            uint32_t sd, su, kk;
            x = (uint16_t)(SOL_TAB_X0 + where * SOL_TAB_STEP);
            fan_steps(game, where, &sd, &su);
            if (n == 0u) {
                y = SOL_TAB_Y;
            } else {
                kk = game->cur_card;
                if (kk >= n) kk = n - 1u;
                if (kk < d) kk = d;
                y = fan_y(kk, d, sd, su);
                h = (kk + 1u < n) ? (uint16_t)(fan_y(kk + 1u, d, sd, su) - y) : SOL_CARD_H;
            }
        } else {
            valid = 0u;
        }
        if (valid != 0u) sol_focus(frame, x, y, SOL_CARD_W, h);
    }
    {
        const char *hint;
        uint32_t w;
        if (game->won != 0u) hint = "Won! Centre deals · Hold Centre: options";
        else if (game->held != 0u) hint = "Centre places · Play sends · Hold Centre: options";
        else hint = "Wheel moves · Centre picks · Hold Centre: options";
        w = den_ui_type_width(DEN_UI_META, game->score_text);
        (void)den_ui_type_draw(frame, DEN_UI_META, (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1) : DEN_UI_MARGIN,
                               SOL_FOOTER1_Y, game->score_text, DEN_UI_MUTED);
        w = den_ui_type_width(DEN_UI_META, hint);
        (void)den_ui_type_draw(frame, DEN_UI_META, (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1) : DEN_UI_MARGIN,
                               SOL_FOOTER2_Y, hint, DEN_UI_MUTED);
    }
    return DEN_OK;
}