/* den_ui_memory.c — Album Cover Memory: deal, wheel, flips, and the board. */
#include "den_ui_memory.h"

#include "den_ui_albums.h"
#include "den_ui_art.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define MEM_CARD_44 44u
#define MEM_CARD_48 48u
#define MEM_GAP 3u
#define MEM_GRID_COLS 4u
#define MEM_FOOTER_Y 232u
#define MEM_COVER_SRC 112u

/* Q16 scale steps, both compile-time constants: the compiler folds the
 * divide, so the object carries no divide helper (§13.9). */
#define MEM_STEP_44 ((MEM_COVER_SRC << 16) / MEM_CARD_44)
#define MEM_STEP_48 ((MEM_COVER_SRC << 16) / MEM_CARD_48)

typedef char mem_snapshot_fits[(sizeof(den_ui_memory_snapshot) <= 96u) ? 1 : -1];

/* One reusable scale tile: the larger card edge squared. */
static den_rgb565 mem_tile[MEM_CARD_48 * MEM_CARD_48];

static uint32_t mode_cards(uint8_t mode) { return (mode == DEN_UI_MEMORY_MODE_12) ? 12u : 16u; }
static uint32_t mode_pairs(uint8_t mode) { return (mode == DEN_UI_MEMORY_MODE_12) ? 6u : 8u; }
static uint32_t mode_edge(uint8_t mode)  { return (mode == DEN_UI_MEMORY_MODE_12) ? MEM_CARD_48 : MEM_CARD_44; }

uint32_t den_ui_memory_card_count(const den_ui_memory *game)
{
    return (game == NULL) ? 0u : mode_cards(game->mode);
}
uint32_t den_ui_memory_pair_count(const den_ui_memory *game)
{
    return (game == NULL) ? 0u : mode_pairs(game->mode);
}

static void put_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static uint16_t get_le16(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | (uint16_t)((uint16_t)src[1] << 8));
}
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

/* A uniform pick in [0, limit] (limit <= 15) by rejection against a mask:
 * no divide, and the cap keeps the loop bounded. */
static uint32_t rng_below(den_ui_game_rng *rng, uint32_t limit)
{
    uint32_t r = 0u, t;
    for (t = 0u; t < 32u; t++) {
        r = den_ui_game_rng_next(rng) & 15u;
        if (r <= limit) break;
    }
    return (r > limit) ? limit : r;
}

static void refresh_texts(den_ui_memory *g)
{
    char num[12];
    uint32_t len = 0u, matched = 0u, pairs = mode_pairs(g->mode), i;
    uint32_t cards = mode_cards(g->mode);

    for (i = 0u; i < cards; i++)
        if ((g->matched_mask & (uint16_t)(1u << i)) != 0u) matched++;
    matched >>= 1; /* two cards per pair */

    g->status_text[0] = '\0';
    if (g->won != 0u) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Won ");
        den_ui_games_fmt_u32(num, sizeof(num), g->moves);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, num);
    } else {
        den_ui_games_fmt_u32(num, sizeof(num), matched);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, num);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, " / ");
        den_ui_games_fmt_u32(num, sizeof(num), pairs);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, num);
    }

    len = 0u;
    g->header_text[0] = '\0';
    if (g->won != 0u) {
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, "Won in ");
        den_ui_games_fmt_u32(num, sizeof(num), g->moves);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, num);
    } else {
        den_ui_games_fmt_u32(num, sizeof(num), matched);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, num);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, "/");
        den_ui_games_fmt_u32(num, sizeof(num), pairs);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, num);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, " \xC2\xB7 ");
        den_ui_games_fmt_u32(num, sizeof(num), g->moves);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, num);
        den_ui_games_append(g->header_text, sizeof(g->header_text), &len, " moves");
    }
}

static uint8_t compute_won(const den_ui_memory *g)
{
    uint32_t cards = mode_cards(g->mode);
    uint16_t full = (uint16_t)((1u << cards) - 1u);
    return ((g->matched_mask & full) == full) ? 1u : 0u;
}

void den_ui_memory_new_game(den_ui_memory *game, uint32_t seed)
{
    uint8_t deck[DEN_UI_MEMORY_CARDS_MAX];
    uint32_t cards, pairs, i, idx = 0u;
    if (game == NULL) return;
    cards = mode_cards(game->mode);
    pairs = mode_pairs(game->mode);
    for (i = 0u; i < pairs; i++) {
        deck[idx++] = (uint8_t)i;
        deck[idx++] = (uint8_t)i;
    }
    den_ui_game_rng_seed(&game->rng, seed);
    for (i = cards - 1u; i > 0u; i--) {
        uint32_t j = rng_below(&game->rng, i);
        uint8_t tmp = deck[i];
        deck[i] = deck[j]; deck[j] = tmp;
    }
    for (i = 0u; i < DEN_UI_MEMORY_CARDS_MAX; i++)
        game->cards[i] = (i < cards) ? deck[i] : 0u;
    game->matched_mask = 0u;
    game->cursor = 0u;
    game->first_open = DEN_UI_MEMORY_NONE;
    game->second_open = DEN_UI_MEMORY_NONE;
    game->moves = 0u;
    game->won = 0u;
    game->motion = 0u;
    game->mismatch_timer_ms = 0u;
    refresh_texts(game);
}

void den_ui_memory_init(den_ui_memory *game, uint32_t seed)
{
    uint32_t i;
    if (game == NULL) return;
    game->still = 0u;
    game->mode = DEN_UI_MEMORY_MODE_16;
    game->best_12 = 0xFFFFu;
    game->best_16 = 0xFFFFu;
    game->deck_count = 0u;
    for (i = 0u; i < DEN_UI_MEMORY_PAIRS_MAX; i++) {
        game->covers[i] = NULL;
        game->titles[i] = NULL;
    }
    den_ui_memory_new_game(game, seed);
}

uint8_t den_ui_memory_set_mode(den_ui_memory *game, uint8_t mode)
{
    uint8_t ok;
    if (game == NULL) return 0u;
    ok = (mode <= DEN_UI_MEMORY_MODE_16) ? 1u : 0u;
    game->mode = (ok != 0u) ? mode : DEN_UI_MEMORY_MODE_16;
    den_ui_memory_new_game(game, den_ui_game_rng_next(&game->rng));
    return ok;
}

void den_ui_memory_set_deck(den_ui_memory *game,
                            const den_rgb565 *const covers[DEN_UI_MEMORY_PAIRS_MAX],
                            const char *const titles[DEN_UI_MEMORY_PAIRS_MAX],
                            uint8_t count)
{
    uint32_t i, n = (count > DEN_UI_MEMORY_PAIRS_MAX) ? DEN_UI_MEMORY_PAIRS_MAX : count;
    if (game == NULL) return;
    for (i = 0u; i < DEN_UI_MEMORY_PAIRS_MAX; i++) {
        game->covers[i] = (i < n && covers != NULL) ? covers[i] : NULL;
        game->titles[i] = (i < n && titles != NULL) ? titles[i] : NULL;
    }
    game->deck_count = (uint8_t)n;
}

/* --- input --- */

static uint8_t card_matched(const den_ui_memory *g, uint32_t i)
{
    return ((g->matched_mask & (uint16_t)(1u << i)) != 0u) ? 1u : 0u;
}

static uint32_t unmatched_count(const den_ui_memory *g)
{
    uint32_t cards = mode_cards(g->mode), i, n = 0u;
    for (i = 0u; i < cards; i++)
        if (card_matched(g, i) == 0u) n++;
    return n;
}

void den_ui_memory_wheel(den_ui_memory *game, int32_t delta)
{
    uint32_t cards, unmatched, steps, dir;
    int32_t at, limit;
    if (game == NULL) return;
    cards = mode_cards(game->mode);
    if (cards == 0u) return;
    limit = (int32_t)cards - 1;
    if (delta > limit) delta = limit;
    if (delta < -limit) delta = -limit;
    if (delta == 0) return;
    dir = (delta > 0) ? 1u : 0u;
    steps = (delta > 0) ? (uint32_t)delta : (uint32_t)(-delta);
    at = (int32_t)game->cursor;
    unmatched = unmatched_count(game);
    while (steps > 0u) {
        at += (dir != 0u) ? 1 : -1;
        while (at >= (int32_t)cards) at -= (int32_t)cards;
        while (at < 0) at += (int32_t)cards;
        /* Skip matched cards while any unmatched card remains. */
        if (unmatched > 0u && card_matched(game, (uint32_t)at) != 0u) {
            uint32_t guard = 0u;
            while (card_matched(game, (uint32_t)at) != 0u && guard < cards) {
                at += (dir != 0u) ? 1 : -1;
                while (at >= (int32_t)cards) at -= (int32_t)cards;
                while (at < 0) at += (int32_t)cards;
                guard++;
            }
        }
        steps--;
    }
    if ((uint32_t)at != (uint32_t)game->cursor)
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    game->cursor = (uint8_t)at;
}

/* Flip any two showing mismatched cards back face-down. */
static void flip_back_mismatch(den_ui_memory *g)
{
    g->first_open = DEN_UI_MEMORY_NONE;
    g->second_open = DEN_UI_MEMORY_NONE;
    g->mismatch_timer_ms = 0u;
}

static void after_flip(den_ui_memory *g)
{
    g->won = compute_won(g);
    if (g->won != 0u) {
        uint16_t *best = (g->mode == DEN_UI_MEMORY_MODE_12) ? &g->best_12 : &g->best_16;
        if (*best == 0xFFFFu || g->moves < *best) *best = g->moves;
        g->first_open = DEN_UI_MEMORY_NONE;
        g->second_open = DEN_UI_MEMORY_NONE;
        g->mismatch_timer_ms = 0u;
    }
    refresh_texts(g);
}

void den_ui_memory_press_center(den_ui_memory *game)
{
    uint32_t cur;
    if (game == NULL) return;
    if (game->won != 0u) {
        den_ui_memory_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    cur = game->cursor;
    if (card_matched(game, cur) != 0u) return;
    /* Two mismatched cards showing: flip them back first, then open. */
    if (game->first_open != DEN_UI_MEMORY_NONE &&
        game->second_open != DEN_UI_MEMORY_NONE) {
        flip_back_mismatch(game);
    }
    if (game->first_open == DEN_UI_MEMORY_NONE) {
        game->first_open = (uint8_t)cur;
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
        return;
    }
    if (game->first_open == (uint8_t)cur) {
        /* Same card pressed again: close it. */
        game->first_open = DEN_UI_MEMORY_NONE;
        return;
    }
    game->second_open = (uint8_t)cur;
    game->moves++;
    if (game->cards[game->first_open] == game->cards[cur]) {
        /* Match: mark both, clear the open slots. */
        game->matched_mask |= (uint16_t)(1u << game->first_open);
        game->matched_mask |= (uint16_t)(1u << cur);
        game->first_open = DEN_UI_MEMORY_NONE;
        game->second_open = DEN_UI_MEMORY_NONE;
        game->mismatch_timer_ms = 0u;
    } else {
        game->mismatch_timer_ms = DEN_UI_MEMORY_MISMATCH_MS;
    }
    game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    after_flip(game);
}

void den_ui_memory_press_play(den_ui_memory *game)
{
    if (game == NULL) return;
    if (game->won != 0u) {
        den_ui_memory_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    if (game->second_open != DEN_UI_MEMORY_NONE) {
        flip_back_mismatch(game);
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    } else if (game->first_open != DEN_UI_MEMORY_NONE) {
        game->first_open = DEN_UI_MEMORY_NONE;
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    }
}

uint8_t den_ui_memory_tick(den_ui_memory *game, uint32_t dt_ms)
{
    if (game == NULL) return 0u;
    if (game->mismatch_timer_ms == 0u) return 0u;
    if (dt_ms >= game->mismatch_timer_ms) {
        flip_back_mismatch(game);
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
        return 1u;
    }
    game->mismatch_timer_ms -= dt_ms;
    return 0u;
}

uint8_t den_ui_memory_is_over(const den_ui_memory *game)
{
    if (game == NULL) return 0u;
    return game->won;
}

const char *den_ui_memory_status(const den_ui_memory *game)
{
    return (game == NULL) ? "" : game->status_text;
}

/* --- snapshot --- */

void den_ui_memory_export(const den_ui_memory *game,
                          den_ui_memory_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) ((uint8_t *)snap)[i] = 0u;
    snap->magic[0] = (uint8_t)'C'; snap->magic[1] = (uint8_t)'M';
    snap->version = 1u;
    snap->mode = game->mode;
    for (i = 0u; i < DEN_UI_MEMORY_CARDS_MAX; i++)
        snap->cards[i] = game->cards[i];
    put_le16(snap->matched_le, game->matched_mask);
    snap->cursor = game->cursor;
    snap->first_open = game->first_open;
    snap->second_open = game->second_open;
    put_le16(snap->moves_le, game->moves);
    put_le16(snap->best_12_le, game->best_12);
    put_le16(snap->best_16_le, game->best_16);
    snap->won = game->won;
    put_le32(snap->rng_le, game->rng.state);
}

static uint8_t snapshot_valid(const den_ui_memory_snapshot *snap)
{
    uint32_t cards, pairs, i;
    uint16_t matched;
    uint8_t pair_seen[DEN_UI_MEMORY_PAIRS_MAX];
    uint8_t pair_count[DEN_UI_MEMORY_PAIRS_MAX];

    if (snap->magic[0] != (uint8_t)'C' || snap->magic[1] != (uint8_t)'M') return 0u;
    if (snap->version != 1u) return 0u;
    if (snap->mode > DEN_UI_MEMORY_MODE_16) return 0u;
    cards = mode_cards(snap->mode);
    pairs = mode_pairs(snap->mode);
    if (snap->cursor >= cards) return 0u;

    for (i = 0u; i < DEN_UI_MEMORY_PAIRS_MAX; i++) {
        pair_seen[i] = 0u;
        pair_count[i] = 0u;
    }
    /* Every pair id 0..pairs-1 appears exactly twice; unused slots are 0. */
    for (i = 0u; i < DEN_UI_MEMORY_CARDS_MAX; i++) {
        uint8_t p = snap->cards[i];
        if (i < cards) {
            if (p >= pairs) return 0u;
            pair_count[p]++;
            pair_seen[p] = 1u;
        } else if (p != 0u) {
            return 0u;
        }
    }
    for (i = 0u; i < pairs; i++)
        if (pair_seen[i] == 0u || pair_count[i] != 2u) return 0u;

    matched = get_le16(snap->matched_le);
    /* No matched bit beyond the card count. */
    if ((matched & (uint16_t)(0xFFFFu << cards)) != 0u) return 0u;
    /* Matched_mask symmetry: both cards of a pair share the bit. */
    {
        uint32_t m32 = (uint32_t)matched;
        for (i = 0u; i < cards; i++) {
            uint32_t j;
            uint8_t bit_i = (uint8_t)((m32 >> i) & 1u);
            for (j = i + 1u; j < cards; j++) {
                if (snap->cards[j] == snap->cards[i]) {
                    uint8_t bit_j = (uint8_t)((m32 >> j) & 1u);
                    if (bit_i != bit_j) return 0u;
                    break;
                }
            }
        }
    }
    /* Open cards: in range, not matched, distinct, and consistent. */
    if (snap->first_open != DEN_UI_MEMORY_NONE) {
        if (snap->first_open >= cards) return 0u;
        if ((matched & (uint16_t)(1u << snap->first_open)) != 0u) return 0u;
    }
    if (snap->second_open != DEN_UI_MEMORY_NONE) {
        if (snap->second_open >= cards) return 0u;
        if ((matched & (uint16_t)(1u << snap->second_open)) != 0u) return 0u;
        if (snap->first_open == DEN_UI_MEMORY_NONE) return 0u;
        if (snap->second_open == snap->first_open) return 0u;
        /* Two open cards that match is not a stable state. */
        if (snap->cards[snap->first_open] == snap->cards[snap->second_open])
            return 0u;
    }
    return 1u;
}

uint8_t den_ui_memory_restore(den_ui_memory *game,
                              const den_ui_memory_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return 0u;
    if (snapshot_valid(snap) == 0u) return 0u;
    game->mode = snap->mode;
    for (i = 0u; i < DEN_UI_MEMORY_CARDS_MAX; i++)
        game->cards[i] = snap->cards[i];
    game->matched_mask = get_le16(snap->matched_le);
    game->cursor = snap->cursor;
    game->first_open = snap->first_open;
    game->second_open = snap->second_open;
    game->moves = get_le16(snap->moves_le);
    game->best_12 = get_le16(snap->best_12_le);
    game->best_16 = get_le16(snap->best_16_le);
    game->rng.state = get_le32(snap->rng_le);
    /* A reboot mid-mismatch must not leave both cards stuck face-up: re-arm
     * the flip-back timer whenever two mismatched cards are showing. */
    game->mismatch_timer_ms =
        (game->first_open != DEN_UI_MEMORY_NONE &&
         game->second_open != DEN_UI_MEMORY_NONE)
            ? DEN_UI_MEMORY_MISMATCH_MS : 0u;
    game->motion = 0u;
    game->won = compute_won(game);
    refresh_texts(game);
    return 1u;
}

/* --- drawing --- */

static void mem_outline(den_ui_frame *frame, uint16_t x, uint16_t y,
                        uint16_t w, uint16_t h, den_ui_role role)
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

static void mem_focus(den_ui_frame *frame, uint16_t x, uint16_t y,
                      uint16_t w, uint16_t h)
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

/* Scale a 112x112 RGB565 cover to `edge` x `edge` into mem_tile, using the
 * Q16 step picked at compile time for this edge. Nearest-neighbour with a
 * half-step rounding offset, the same idiom as den_ui_now_playing.c. */
static void scale_cover_to_tile(const den_rgb565 *src, uint32_t edge)
{
    uint32_t step = (edge == MEM_CARD_44) ? MEM_STEP_44 : MEM_STEP_48;
    uint32_t y, x;
    for (y = 0u; y < edge; y++) {
        uint32_t src_row = ((y * step + (step >> 1)) >> 16) * MEM_COVER_SRC;
        uint32_t dst_row = y * edge;
        for (x = 0u; x < edge; x++)
            mem_tile[dst_row + x] =
                src[src_row + ((x * step + (step >> 1)) >> 16)];
    }
}

/* The eight built-in museum emblems, drawn inside an `edge` square at
 * (x, y). pair_id picks the shape; colours come from the shared cover
 * table so each pair keeps its own identity. All halving and quartering
 * is by shift: no divide anywhere (§1.2). */
static void draw_emblem(den_ui_frame *frame, uint16_t x, uint16_t y,
                        uint32_t edge, uint8_t pair_id)
{
    const den_ui_art_colours *col =
        den_ui_art_cover(DEN_UI_ART_ALBUM_COVERS, pair_id);
    int32_t cx = (int32_t)x + (int32_t)(edge >> 1);
    int32_t cy = (int32_t)y + (int32_t)(edge >> 1);
    int32_t r = (int32_t)(edge >> 1) - 4;
    int32_t h = r >> 1;  /* r/2 */
    int32_t q = r >> 2;  /* r/4, stands in for r/3 without a divide */
    den_rgb565 bg = col->bg, mid = col->mid, fg = col->fg;
    int32_t i;

    den_ui_frame_fill_clipped_rgb(frame, x, y, (uint16_t)edge, (uint16_t)edge, bg);

    switch (pair_id & 7u) {
    case 0u: /* vinyl disc: filled disc with a label hole */
        den_ui_art_disc(frame, cx, cy, r, h * h, r + 1, mid);
        den_ui_art_disc(frame, cx, cy, q, -1, q + 1, fg);
        break;
    case 1u: /* concentric rings */
        den_ui_art_ring(frame, cx, cy, r * r, (r - 3) * (r - 3), mid);
        den_ui_art_ring(frame, cx, cy, (r - 6) * (r - 6), (r - 9) * (r - 9), fg);
        break;
    case 2u: /* diamond: row spans widening then narrowing */
        for (i = -r; i <= r; i++) {
            int32_t half = r - ((i < 0) ? -i : i);
            if (half <= 0) continue;
            den_ui_frame_fill_clipped_rgb(frame,
                (uint16_t)(cx - half), (uint16_t)(cy + i),
                (uint16_t)(half * 2), 1u, (i == 0) ? fg : mid);
        }
        break;
    case 3u: /* grid: crossing hairlines */
        for (i = -r; i <= r; i += h) {
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx + i),
                (uint16_t)(cy - r), 1u, (uint16_t)(r * 2), mid);
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx - r),
                (uint16_t)(cy + i), (uint16_t)(r * 2), 1u, mid);
        }
        den_ui_art_disc(frame, cx, cy, q, -1, q + 1, fg);
        break;
    case 4u: { /* crescent */
        int32_t t = (r * 3) >> 2; /* r*3/4, multiply then shift */
        den_ui_art_crescent(frame, cx, cy, r * r, h, -q,
                            t * t, r + 1, fg);
        break;
    }
    case 5u: { /* horizontal stripes, alternating by a counter */
        uint32_t stripe = 0u;
        for (i = -r; i <= r; i += 6) {
            den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx - r),
                (uint16_t)(cy + i), (uint16_t)(r * 2), 3u,
                (stripe & 1u) ? mid : fg);
            stripe++;
        }
        break;
    }
    case 6u: /* twin vertical bars */
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx - h - 3),
            (uint16_t)(cy - r), 5u, (uint16_t)(r * 2), mid);
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx + h - 2),
            (uint16_t)(cy - r), 5u, (uint16_t)(r * 2), fg);
        break;
    default: /* star / cross: overlapping bars with a centre disc */
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx - 2),
            (uint16_t)(cy - r), 4u, (uint16_t)(r * 2), mid);
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(cx - r),
            (uint16_t)(cy - 2), (uint16_t)(r * 2), 4u, mid);
        den_ui_art_disc(frame, cx, cy, h, -1, h + 1, fg);
        break;
    }
}

static void draw_card_face_down(den_ui_frame *frame, uint16_t x, uint16_t y,
                                uint32_t edge)
{
    uint16_t cx = (uint16_t)(x + (uint16_t)(edge >> 1));
    uint16_t cy = (uint16_t)(y + (uint16_t)(edge >> 1));
    den_ui_rect dot;
    den_ui_art_soft_card(frame, x, y, (uint16_t)edge, (uint16_t)edge);
    /* A subtle centred hairline diamond: four one-pixel diagonal steps. */
    dot.x = cx; dot.y = (uint16_t)(cy - 3u); dot.w = 1u; dot.h = 1u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    dot.x = (uint16_t)(cx - 1u); dot.y = (uint16_t)(cy - 2u); dot.w = 3u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    dot.x = (uint16_t)(cx - 2u); dot.y = (uint16_t)(cy - 1u); dot.w = 5u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    dot.x = (uint16_t)(cx - 3u); dot.y = cy; dot.w = 7u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    dot.x = (uint16_t)(cx - 2u); dot.y = (uint16_t)(cy + 1u); dot.w = 5u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    dot.x = (uint16_t)(cx - 1u); dot.y = (uint16_t)(cy + 2u); dot.w = 3u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
    dot.x = cx; dot.y = (uint16_t)(cy + 3u); dot.w = 1u;
    (void)den_ui_fill(frame, dot, DEN_UI_HAIRLINE_ROLE);
}

static void draw_card_face_up(den_ui_frame *frame, const den_ui_memory *game,
                              uint16_t x, uint16_t y, uint32_t edge,
                              uint8_t pair_id)
{
    const den_rgb565 *cover = game->covers[pair_id];
    if (cover != NULL) {
        scale_cover_to_tile(cover, edge);
        den_ui_frame_blit_clipped_rgb565(frame, (int32_t)x, (int32_t)y,
            (uint16_t)edge, (uint16_t)edge, mem_tile, (uint16_t)edge);
        mem_outline(frame, x, y, (uint16_t)edge, (uint16_t)edge,
                    DEN_UI_HAIRLINE_ROLE);
    } else {
        draw_emblem(frame, x, y, edge, pair_id);
        mem_outline(frame, x, y, (uint16_t)edge, (uint16_t)edge,
                    DEN_UI_HAIRLINE_ROLE);
    }
}

den_err den_ui_memory_draw(den_ui_frame *frame, const den_ui_memory *game)
{
    den_ui_rect full;
    uint32_t cards, edge, cols, grid_w, x0, y0, i;
    uint16_t footer_y = MEM_FOOTER_Y;
    const char *footer = NULL;

    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL) return DEN_ERR_STATE;

    cards = mode_cards(game->mode);
    edge = mode_edge(game->mode);
    cols = MEM_GRID_COLS;
    grid_w = cols * edge + (cols - 1u) * MEM_GAP;
    x0 = ((uint32_t)DEN_FB_W - grid_w) >> 1;
    y0 = (game->mode == DEN_UI_MEMORY_MODE_12) ? 46u : 35u;

    full.x = 0u; full.y = 0u; full.w = DEN_FB_W; full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Cover Memory", game->header_text,
                              DEN_UI_ROOM_QUIET);

    for (i = 0u; i < cards; i++) {
        uint32_t col = i & (cols - 1u); /* cols is 4, a power of two */
        uint32_t row = i >> 2;          /* divide by 4: shift */
        uint16_t cx = (uint16_t)(x0 + col * (edge + MEM_GAP));
        uint16_t cy = (uint16_t)(y0 + row * (edge + MEM_GAP));
        uint8_t matched = card_matched(game, i);
        uint8_t is_open = (game->first_open == (uint8_t)i ||
                           game->second_open == (uint8_t)i) ? 1u : 0u;

        if (matched != 0u || is_open != 0u) {
            draw_card_face_up(frame, game, cx, cy, edge, game->cards[i]);
            if (matched != 0u)
                mem_outline(frame, cx, cy, (uint16_t)edge, (uint16_t)edge,
                            DEN_UI_MUTED);
        } else {
            draw_card_face_down(frame, cx, cy, edge);
        }
        if (i == (uint32_t)game->cursor)
            mem_focus(frame, cx, cy, (uint16_t)edge, (uint16_t)edge);
    }

    /* Footer: the album title when the cursor rests on a matched card, or
     * when two open cards form a pair; otherwise a control hint. */
    if (game->won != 0u) {
        footer = game->header_text;
    } else if (card_matched(game, game->cursor) != 0u) {
        uint8_t p = game->cards[game->cursor];
        if (game->titles[p] != NULL) footer = game->titles[p];
    } else if (game->first_open != DEN_UI_MEMORY_NONE &&
               game->second_open != DEN_UI_MEMORY_NONE &&
               game->cards[game->first_open] == game->cards[game->second_open]) {
        uint8_t p = game->cards[game->first_open];
        if (game->titles[p] != NULL) footer = game->titles[p];
    }
    if (footer == NULL)
        footer = (game->first_open != DEN_UI_MEMORY_NONE)
            ? "Centre flips · Play closes · Hold Centre: options"
            : "Wheel moves · Centre flips · Hold Centre: options";
    {
        uint32_t w = den_ui_type_width(DEN_UI_META, footer);
        uint16_t fx = (w < (uint32_t)DEN_FB_W)
            ? (uint16_t)(((uint32_t)DEN_FB_W - w) >> 1) : DEN_UI_MARGIN;
        (void)den_ui_type_draw(frame, DEN_UI_META, fx, (int16_t)footer_y,
                               footer, DEN_UI_MUTED);
    }
    return DEN_OK;
}
