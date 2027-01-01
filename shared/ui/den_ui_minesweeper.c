/* den_ui_minesweeper.c — Minesweeper: safe first click, iterative flood. */
#include "den_ui_minesweeper.h"
#include "den_ui_albums.h"
#include "den_ui_art.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define MN_CELL 20u
#define MN_Y0 40u
#define MN_FOOTER1_Y 212u
#define MN_FOOTER2_Y 230u

typedef char mn_snapshot_fits[(sizeof(den_ui_minesweeper_snapshot) <= 256u) ? 1 : -1];

static const uint8_t mn_cols[DEN_UI_MINES_DIFFICULTIES] = {8u, 10u, 12u};
static const uint8_t mn_mines[DEN_UI_MINES_DIFFICULTIES] = {10u, 16u, 24u};
static const char *const mn_names[DEN_UI_MINES_DIFFICULTIES] = {
    "Easy", "Medium", "Hard"
};

uint32_t den_ui_minesweeper_cells(const den_ui_minesweeper *game)
{
    if (game == NULL) return 0u;
    return (uint32_t)game->cols * DEN_UI_MINES_ROWS;
}

/* Row and column by counted subtraction: cols is 8, 10 or 12, and the arm
 * has no divide to spend on it. */
static void row_col(uint32_t cols, uint32_t index, uint32_t *row, uint32_t *col)
{
    uint32_t r = 0u, c = index;
    while (c >= cols) { c -= cols; r++; }
    *row = r; *col = c;
}

static uint32_t adjacent(const den_ui_minesweeper *g, uint32_t i)
{
    return (uint32_t)g->cell[i] >> DEN_UI_MINES_ADJ_SHIFT;
}

/* The in-board neighbour at (dr, dc) from `index`, walked as row/column
 * deltas so no divide ever appears. Returns 0 off the board. */
static uint32_t neighbour_at(uint32_t cols, uint32_t index,
                             int32_t dr, int32_t dc, uint32_t *out)
{
    uint32_t r, c;
    int32_t nr, nc;
    row_col(cols, index, &r, &c);
    nr = (int32_t)r + dr;
    nc = (int32_t)c + dc;
    if (nr < 0 || nc < 0 || nr >= (int32_t)DEN_UI_MINES_ROWS ||
        nc >= (int32_t)cols) return 0u;
    *out = (uint32_t)nr * cols + (uint32_t)nc;
    return 1u;
}

static void refresh_texts(den_ui_minesweeper *g)
{
    char num[12];
    uint32_t len = 0u;
    uint32_t remaining = (g->mines > g->flags_used)
                             ? (uint32_t)(g->mines - g->flags_used) : 0u;
    uint32_t d = (g->difficulty < DEN_UI_MINES_DIFFICULTIES) ? g->difficulty : 0u;
    g->status_text[0] = '\0';
    if (g->won != 0u) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Won");
    } else if (g->lost != 0u) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Lost");
    } else if (g->started != 0u || g->moves > 0u || g->flags_used > 0u) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Continue");
    } else {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, mn_names[d]);
    }
    len = 0u;
    g->count_text[0] = '\0';
    den_ui_games_append(g->count_text, sizeof(g->count_text), &len, "Mines ");
    den_ui_games_fmt_u32(num, sizeof(num), remaining);
    den_ui_games_append(g->count_text, sizeof(g->count_text), &len, num);
}

void den_ui_minesweeper_new_game(den_ui_minesweeper *game, uint32_t seed)
{
    uint32_t i;
    if (game == NULL) return;
    for (i = 0u; i < DEN_UI_MINES_CELLS_MAX; i++) game->cell[i] = 0u;
    game->started = 0u; game->won = 0u; game->lost = 0u;
    game->cursor = 0u; game->first = 0xFFu; game->boom = 0xFFu;
    game->flags_used = 0u; game->moves = 0u; game->motion = 0u;
    den_ui_game_rng_seed(&game->rng, seed);
    refresh_texts(game);
}

void den_ui_minesweeper_init(den_ui_minesweeper *game, uint32_t seed)
{
    if (game == NULL) return;
    game->still = 0u;
    game->difficulty = (uint8_t)DEN_UI_MINES_EASY;
    game->cols = mn_cols[DEN_UI_MINES_EASY];
    game->mines = mn_mines[DEN_UI_MINES_EASY];
    den_ui_minesweeper_new_game(game, seed);
}

uint8_t den_ui_minesweeper_set_difficulty(den_ui_minesweeper *game, uint8_t d)
{
    if (game == NULL || d >= DEN_UI_MINES_DIFFICULTIES) return 0u;
    game->difficulty = d;
    game->cols = mn_cols[d];
    game->mines = mn_mines[d];
    den_ui_minesweeper_new_game(game, den_ui_game_rng_next(&game->rng));
    return 1u;
}

/* --- mine placement and revealing ---------------------------------------- */

/* 1 when `index` falls in the 3x3 neighbourhood of `first` (inclusive). */
static uint8_t in_safe_zone(uint32_t cols, uint32_t index, uint32_t first)
{
    uint32_t r, c, fr, fc;
    row_col(cols, index, &r, &c);
    row_col(cols, first, &fr, &fc);
    if (r + 1u < fr || r > fr + 1u) return 0u;
    if (c + 1u < fc || c > fc + 1u) return 0u;
    return 1u;
}

static void place_mines(den_ui_minesweeper *g, uint32_t first)
{
    uint32_t cells = den_ui_minesweeper_cells(g);
    uint32_t cols = g->cols;
    uint32_t placed = 0u, tries = 0u, i, n;
    int32_t dr, dc;
    while (placed < g->mines && tries < 512u) {
        uint32_t r = den_ui_game_rng_next(&g->rng) & 127u;
        tries++;
        if (r >= cells) continue;
        if ((g->cell[r] & DEN_UI_MINES_MINE) != 0u) continue;
        if (in_safe_zone(cols, r, first) != 0u) continue;
        g->cell[r] |= DEN_UI_MINES_MINE;
        placed++;
    }
    /* Deterministic fallback if rejection ever stalls. */
    for (i = 0u; i < cells && placed < g->mines; i++) {
        if ((g->cell[i] & DEN_UI_MINES_MINE) != 0u) continue;
        if (in_safe_zone(cols, i, first) != 0u) continue;
        g->cell[i] |= DEN_UI_MINES_MINE;
        placed++;
    }
    /* Adjacent counts, computed once for every cell. */
    for (i = 0u; i < cells; i++) {
        uint32_t count = 0u;
        for (dr = -1; dr <= 1; dr++) {
            for (dc = -1; dc <= 1; dc++) {
                if (dr == 0 && dc == 0) continue;
                if (neighbour_at(cols, i, dr, dc, &n) != 0u &&
                    (g->cell[n] & DEN_UI_MINES_MINE) != 0u) count++;
            }
        }
        g->cell[i] = (uint8_t)((g->cell[i] & 0x0Fu) |
                               (uint8_t)(count << DEN_UI_MINES_ADJ_SHIFT));
    }
}

/* Iterative flood fill over a fixed queue; the queued bit bounds it to one
 * entry per cell, so 96 bytes of stack is always enough. No recursion. */
static void flood_reveal(den_ui_minesweeper *g, uint32_t start)
{
    uint8_t queue[DEN_UI_MINES_CELLS_MAX];
    uint32_t head = 0u, tail = 0u, n, cols = g->cols;
    int32_t dr, dc;
    g->cell[start] |= DEN_UI_MINES_QUEUED;
    queue[tail++] = (uint8_t)start;
    while (head < tail) {
        uint32_t i = queue[head++];
        g->cell[i] &= (uint8_t)~DEN_UI_MINES_QUEUED;
        if ((g->cell[i] & (DEN_UI_MINES_REVEALED | DEN_UI_MINES_FLAG)) != 0u)
            continue;
        g->cell[i] |= DEN_UI_MINES_REVEALED;
        if (adjacent(g, i) != 0u) continue;
        for (dr = -1; dr <= 1; dr++) {
            for (dc = -1; dc <= 1; dc++) {
                if (dr == 0 && dc == 0) continue;
                if (neighbour_at(cols, i, dr, dc, &n) == 0u) continue;
                if ((g->cell[n] & (DEN_UI_MINES_REVEALED | DEN_UI_MINES_FLAG |
                                   DEN_UI_MINES_QUEUED | DEN_UI_MINES_MINE)) != 0u)
                    continue;
                g->cell[n] |= DEN_UI_MINES_QUEUED;
                queue[tail++] = (uint8_t)n;
            }
        }
    }
}

static void check_win(den_ui_minesweeper *g)
{
    uint32_t cells = den_ui_minesweeper_cells(g);
    uint32_t revealed = 0u, i;
    for (i = 0u; i < cells; i++)
        if ((g->cell[i] & DEN_UI_MINES_REVEALED) != 0u) revealed++;
    if (revealed == cells - (uint32_t)g->mines) g->won = 1u;
}

static void lose(den_ui_minesweeper *g, uint32_t boom)
{
    g->lost = 1u;
    g->boom = (uint8_t)boom;
}

/* Chord a revealed number: when the adjacent flags match it, open every
 * other neighbour. A mine among them detonates. */
static void chord(den_ui_minesweeper *g, uint32_t i)
{
    uint32_t flags = 0u, n, adj = adjacent(g, i), cols = g->cols;
    int32_t dr, dc;
    if (adj == 0u) return;
    for (dr = -1; dr <= 1; dr++) {
        for (dc = -1; dc <= 1; dc++) {
            if (dr == 0 && dc == 0) continue;
            if (neighbour_at(cols, i, dr, dc, &n) != 0u &&
                (g->cell[n] & DEN_UI_MINES_FLAG) != 0u) flags++;
        }
    }
    if (flags != adj) return;
    g->moves++;
    for (dr = -1; dr <= 1; dr++) {
        for (dc = -1; dc <= 1; dc++) {
            if (dr == 0 && dc == 0) continue;
            if (neighbour_at(cols, i, dr, dc, &n) == 0u) continue;
            if ((g->cell[n] & (DEN_UI_MINES_REVEALED | DEN_UI_MINES_FLAG)) != 0u)
                continue;
            if ((g->cell[n] & DEN_UI_MINES_MINE) != 0u) { lose(g, n); return; }
            flood_reveal(g, n);
        }
    }
    check_win(g);
}

/* --- input ----------------------------------------------------------------- */

void den_ui_minesweeper_wheel(den_ui_minesweeper *game, int32_t delta)
{
    uint32_t cells;
    int32_t limit, at;
    if (game == NULL) return;
    cells = den_ui_minesweeper_cells(game);
    if (cells == 0u) return;
    limit = (int32_t)cells - 1;
    if (delta > limit) delta = limit;
    if (delta < -limit) delta = -limit;
    at = (int32_t)game->cursor + delta;
    while (at >= (int32_t)cells) at -= (int32_t)cells;
    while (at < 0) at += (int32_t)cells;
    if ((uint32_t)at != (uint32_t)game->cursor)
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    game->cursor = (uint8_t)at;
}

void den_ui_minesweeper_press_center(den_ui_minesweeper *game)
{
    uint32_t cells, i;
    if (game == NULL) return;
    if (game->won != 0u || game->lost != 0u) {
        den_ui_minesweeper_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    cells = den_ui_minesweeper_cells(game);
    i = game->cursor;
    if (i >= cells) i = 0u;
    if ((game->cell[i] & DEN_UI_MINES_FLAG) != 0u) return;
    if ((game->cell[i] & DEN_UI_MINES_REVEALED) != 0u) {
        chord(game, i);
        refresh_texts(game);
        return;
    }
    if (game->started == 0u) {
        place_mines(game, i);
        game->started = 1u;
        game->first = (uint8_t)i;
    }
    if ((game->cell[i] & DEN_UI_MINES_MINE) != 0u) {
        lose(game, i);
        refresh_texts(game);
        return;
    }
    flood_reveal(game, i);
    game->moves++;
    check_win(game);
    refresh_texts(game);
}

void den_ui_minesweeper_press_play(den_ui_minesweeper *game)
{
    uint32_t cells, i;
    if (game == NULL) return;
    if (game->won != 0u || game->lost != 0u) return;
    cells = den_ui_minesweeper_cells(game);
    i = game->cursor;
    if (i >= cells) return;
    if ((game->cell[i] & DEN_UI_MINES_REVEALED) != 0u) return;
    if ((game->cell[i] & DEN_UI_MINES_FLAG) != 0u) {
        game->cell[i] &= (uint8_t)~DEN_UI_MINES_FLAG;
        if (game->flags_used > 0u) game->flags_used--;
    } else if (game->flags_used < game->mines) {
        /* Cap flags at the mine count so "Mines 0" stays honest and every
         * saved board passes snapshot_valid (flags_used <= mines). */
        game->cell[i] |= DEN_UI_MINES_FLAG;
        game->flags_used++;
    }
    refresh_texts(game);
}

uint8_t den_ui_minesweeper_is_over(const den_ui_minesweeper *game)
{
    if (game == NULL) return 0u;
    return (game->won != 0u || game->lost != 0u) ? 1u : 0u;
}

const char *den_ui_minesweeper_status(const den_ui_minesweeper *game)
{
    return (game == NULL) ? "" : game->status_text;
}

/* --- snapshot ---------------------------------------------------------------- */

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

void den_ui_minesweeper_export(const den_ui_minesweeper *game,
                               den_ui_minesweeper_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) ((uint8_t *)snap)[i] = 0u;
    snap->magic[0] = (uint8_t)'M'; snap->magic[1] = (uint8_t)'W';
    snap->version = 1u;
    snap->difficulty = game->difficulty;
    snap->flags = (uint8_t)((game->started != 0u ? 1u : 0u) |
                            (game->won != 0u ? 2u : 0u) |
                            (game->lost != 0u ? 4u : 0u));
    snap->cursor = game->cursor;
    snap->first = game->first;
    snap->boom = game->boom;
    snap->flags_used = game->flags_used;
    snap->moves_le[0] = (uint8_t)(game->moves & 0xFFu);
    snap->moves_le[1] = (uint8_t)(game->moves >> 8);
    put_le32(snap->rng_le, game->rng.state);
    for (i = 0u; i < DEN_UI_MINES_CELLS_MAX; i++) snap->cell[i] = game->cell[i];
}

static uint8_t snapshot_valid(const den_ui_minesweeper_snapshot *snap)
{
    uint32_t cells, cols, mines, i, n, mine_count = 0u, flag_count = 0u;
    uint32_t revealed = 0u;
    int32_t dr, dc;
    if (snap->magic[0] != (uint8_t)'M' || snap->magic[1] != (uint8_t)'W') return 0u;
    if (snap->version != 1u || (snap->flags & 0xF8u) != 0u) return 0u;
    if (snap->difficulty >= DEN_UI_MINES_DIFFICULTIES) return 0u;
    cols = mn_cols[snap->difficulty];
    cells = cols * DEN_UI_MINES_ROWS;
    mines = mn_mines[snap->difficulty];
    if (snap->cursor >= cells) return 0u;
    if (snap->first != 0xFFu && snap->first >= cells) return 0u;
    if (snap->boom != 0xFFu && snap->boom >= cells) return 0u;
    if (snap->flags_used > mines) return 0u;
    for (i = 0u; i < DEN_UI_MINES_CELLS_MAX; i++) {
        uint8_t v = snap->cell[i];
        if (i >= cells) { if (v != 0u) return 0u; continue; }
        if ((v & DEN_UI_MINES_QUEUED) != 0u) return 0u;
        if (((uint32_t)v >> DEN_UI_MINES_ADJ_SHIFT) > 8u) return 0u;
        if ((v & (DEN_UI_MINES_MINE | DEN_UI_MINES_REVEALED)) ==
            (DEN_UI_MINES_MINE | DEN_UI_MINES_REVEALED)) return 0u;
        if ((v & DEN_UI_MINES_MINE) != 0u) mine_count++;
        if ((v & DEN_UI_MINES_FLAG) != 0u) {
            flag_count++;
            if ((v & DEN_UI_MINES_REVEALED) != 0u) return 0u;
        }
        if ((v & DEN_UI_MINES_REVEALED) != 0u) revealed++;
    }
    if (flag_count != snap->flags_used) return 0u;
    if ((snap->flags & 1u) == 0u) {
        /* Not started: no mines, no reveals, no counts, no first cell. */
        if (mine_count != 0u || revealed != 0u) return 0u;
        if (snap->first != 0xFFu || snap->boom != 0xFFu) return 0u;
        if ((snap->flags & 6u) != 0u) return 0u;
        for (i = 0u; i < cells; i++)
            if (((uint32_t)snap->cell[i] >> DEN_UI_MINES_ADJ_SHIFT) != 0u) return 0u;
        return 1u;
    }
    /* Started: the minefield must match its own counts exactly. */
    if (snap->first == 0xFFu) return 0u;
    if (mine_count != mines) return 0u;
    if ((snap->flags & 6u) == 6u) return 0u; /* won and lost together */
    for (i = 0u; i < cells; i++) {
        uint32_t count = 0u;
        if ((snap->cell[i] & DEN_UI_MINES_MINE) != 0u &&
            in_safe_zone(cols, i, snap->first) != 0u) return 0u;
        for (dr = -1; dr <= 1; dr++) {
            for (dc = -1; dc <= 1; dc++) {
                if (dr == 0 && dc == 0) continue;
                if (neighbour_at(cols, i, dr, dc, &n) != 0u &&
                    (snap->cell[n] & DEN_UI_MINES_MINE) != 0u) count++;
            }
        }
        if (((uint32_t)snap->cell[i] >> DEN_UI_MINES_ADJ_SHIFT) != count) return 0u;
    }
    if ((snap->flags & 4u) != 0u) {
        /* Lost: the boom cell must be a mine. */
        if (snap->boom == 0xFFu) return 0u;
        if ((snap->cell[snap->boom] & DEN_UI_MINES_MINE) == 0u) return 0u;
    } else if (snap->boom != 0xFFu) return 0u;
    if ((snap->flags & 2u) != 0u) {
        /* Won: every safe cell revealed. */
        if (revealed != cells - mines) return 0u;
    }
    return 1u;
}

uint8_t den_ui_minesweeper_restore(den_ui_minesweeper *game,
                                   const den_ui_minesweeper_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return 0u;
    if (snapshot_valid(snap) == 0u) return 0u;
    game->difficulty = snap->difficulty;
    game->cols = mn_cols[snap->difficulty];
    game->mines = mn_mines[snap->difficulty];
    for (i = 0u; i < DEN_UI_MINES_CELLS_MAX; i++) game->cell[i] = snap->cell[i];
    game->started = (snap->flags & 1u) != 0u ? 1u : 0u;
    game->won = (snap->flags & 2u) != 0u ? 1u : 0u;
    game->lost = (snap->flags & 4u) != 0u ? 1u : 0u;
    game->cursor = snap->cursor;
    game->first = snap->first;
    game->boom = snap->boom;
    game->flags_used = snap->flags_used;
    game->moves = (uint16_t)((uint32_t)snap->moves_le[0] |
                             ((uint32_t)snap->moves_le[1] << 8));
    game->rng.state = get_le32(snap->rng_le);
    game->motion = 0u;
    refresh_texts(game);
    return 1u;
}

/* --- drawing ------------------------------------------------------------------ */

static void mn_focus(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    r.x = x; r.y = y; r.w = MN_CELL - 2u; r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.y = (uint16_t)((uint32_t)y + MN_CELL - 4u);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.y = y; r.w = 2u; r.h = MN_CELL - 2u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.x = (uint16_t)((uint32_t)x + MN_CELL - 4u);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void draw_flag(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    r.x = (uint16_t)(x + 9u); r.y = (uint16_t)(y + 5u); r.w = 1u; r.h = 9u;
    (void)den_ui_fill(frame, r, DEN_UI_INK);
    r.x = (uint16_t)(x + 10u); r.y = (uint16_t)(y + 5u); r.w = 5u; r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.y = (uint16_t)(y + 7u); r.w = 3u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
    r.x = (uint16_t)(x + 6u); r.y = (uint16_t)(y + 14u); r.w = 7u; r.h = 1u;
    (void)den_ui_fill(frame, r, DEN_UI_INK);
}

static void draw_mine(den_ui_frame *frame, uint16_t x, uint16_t y, uint8_t boom)
{
    den_rgb565 colour = (boom != 0u) ? frame->palette->rgb[DEN_UI_ACCENT]
                                     : frame->palette->rgb[DEN_UI_INK];
    int32_t cx = (int32_t)x + 10, cy = (int32_t)y + 10;
    den_ui_art_disc(frame, cx, cy, 4, -1, 5, colour);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 4u), (uint16_t)(y + 10u),
                                  13u, 1u, colour);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 10u), (uint16_t)(y + 4u),
                                  1u, 13u, colour);
}

den_err den_ui_minesweeper_draw(den_ui_frame *frame, const den_ui_minesweeper *game)
{
    den_ui_rect full;
    uint32_t cells, cols, i, x0;
    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL) return DEN_ERR_STATE;
    cells = den_ui_minesweeper_cells(game);
    cols = game->cols;
    if (cells == 0u || cols == 0u || cells > DEN_UI_MINES_CELLS_MAX)
        return DEN_ERR_ARGUMENT;
    full.x = 0u; full.y = 0u; full.w = DEN_FB_W; full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Minesweeper", game->status_text,
                              DEN_UI_ROOM_QUIET);
    x0 = (DEN_FB_W - cols * MN_CELL) >> 1;
    for (i = 0u; i < cells; i++) {
        uint32_t r, c;
        uint16_t x, y;
        uint8_t v = game->cell[i];
        row_col(cols, i, &r, &c);
        x = (uint16_t)(x0 + c * MN_CELL);
        y = (uint16_t)(MN_Y0 + r * MN_CELL);
        if ((v & DEN_UI_MINES_REVEALED) != 0u) {
            den_ui_frame_fill_clipped_rgb(frame, x, y, MN_CELL, MN_CELL,
                                          frame->palette->rgb[DEN_UI_GROUND]);
        } else {
            den_ui_rect edge;
            den_ui_frame_fill_clipped_rgb(frame, x, y, MN_CELL, MN_CELL,
                                          den_ui_rgb888_to_565(214u, 214u, 220u));
            edge.x = x; edge.y = (uint16_t)((uint32_t)y + MN_CELL - 1u);
            edge.w = MN_CELL; edge.h = 1u;
            (void)den_ui_fill(frame, edge, DEN_UI_MUTED);
            edge.y = y; edge.x = (uint16_t)((uint32_t)x + MN_CELL - 1u);
            edge.w = 1u; edge.h = MN_CELL;
            (void)den_ui_fill(frame, edge, DEN_UI_MUTED);
        }
    }
    /* The grid, over the fills and under the contents. */
    for (i = 0u; i <= cols; i++) {
        den_ui_rect line;
        line.x = (uint16_t)(x0 + i * MN_CELL); line.y = MN_Y0;
        line.w = 1u; line.h = (uint16_t)(DEN_UI_MINES_ROWS * MN_CELL);
        (void)den_ui_fill(frame, line, DEN_UI_HAIRLINE_ROLE);
    }
    for (i = 0u; i <= DEN_UI_MINES_ROWS; i++) {
        den_ui_rect line;
        line.x = (uint16_t)x0; line.y = (uint16_t)(MN_Y0 + i * MN_CELL);
        line.w = (uint16_t)(cols * MN_CELL); line.h = 1u;
        (void)den_ui_fill(frame, line, DEN_UI_HAIRLINE_ROLE);
    }
    for (i = 0u; i < cells; i++) {
        uint32_t r, c;
        uint16_t x, y;
        uint8_t v = game->cell[i];
        row_col(cols, i, &r, &c);
        x = (uint16_t)(x0 + c * MN_CELL);
        y = (uint16_t)(MN_Y0 + r * MN_CELL);
        if ((v & DEN_UI_MINES_REVEALED) != 0u) {
            uint32_t adj = adjacent(game, i);
            if (adj > 0u) {
                char digit[2];
                uint32_t w;
                den_ui_role role = (adj <= 2u) ? DEN_UI_INK : DEN_UI_ACCENT;
                digit[0] = (char)((uint32_t)'0' + adj);
                digit[1] = '\0';
                w = den_ui_type_width(DEN_UI_INFO, digit);
                (void)den_ui_type_draw(frame, DEN_UI_INFO,
                                       (uint16_t)(x + ((MN_CELL - w) >> 1)),
                                       (int16_t)(y + 15u), digit, role);
            }
        } else if ((v & DEN_UI_MINES_FLAG) != 0u) {
            draw_flag(frame, x, y);
        } else if (game->lost != 0u && (v & DEN_UI_MINES_MINE) != 0u) {
            draw_mine(frame, x, y, (i == game->boom) ? 1u : 0u);
        }
    }
    if (game->cursor < cells) {
        uint32_t r, c;
        row_col(cols, game->cursor, &r, &c);
        mn_focus(frame, (uint16_t)(x0 + c * MN_CELL + 1u),
                 (uint16_t)(MN_Y0 + r * MN_CELL + 1u));
    }
    {
        char moves[20];
        char num[12];
        uint32_t len = 0u, w;
        const char *hint;
        moves[0] = '\0';
        den_ui_games_append(moves, sizeof(moves), &len, "Moves ");
        den_ui_games_fmt_u32(num, sizeof(num), game->moves);
        den_ui_games_append(moves, sizeof(moves), &len, num);
        (void)den_ui_type_draw(frame, DEN_UI_META, DEN_UI_MARGIN, MN_FOOTER1_Y,
                               game->count_text, DEN_UI_MUTED);
        w = den_ui_type_width(DEN_UI_META, moves);
        (void)den_ui_type_draw(frame, DEN_UI_META,
                               (uint16_t)(DEN_FB_W - DEN_UI_MARGIN - w),
                               MN_FOOTER1_Y, moves, DEN_UI_MUTED);
        if (game->won != 0u) hint = "Won! Centre deals · Hold Centre: options";
        else if (game->lost != 0u) hint = "Boom! Centre retries · Hold Centre: options";
        else hint = "Wheel moves · Centre reveals · Hold Centre: options";
        w = den_ui_type_width(DEN_UI_META, hint);
        (void)den_ui_type_draw(frame, DEN_UI_META,
                               (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1)
                                              : DEN_UI_MARGIN,
                               MN_FOOTER2_Y, hint, DEN_UI_MUTED);
    }
    return DEN_OK;
}
