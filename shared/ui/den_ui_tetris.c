/* den_ui_tetris.c — Tetris: 7-bag deal, wall-kick rotation, hard drop. */
#include "den_ui_tetris.h"

#include "den_ui_albums.h"
#include "den_ui_art.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

/* --- layout on the 320x240 panel ------------------------------------------ */
#define TT_CELL 10u
#define TT_WELL_X 28u
#define TT_WELL_Y 35u
#define TT_WELL_W (DEN_UI_TETRIS_COLS * TT_CELL) /* 100 px */
#define TT_WELL_H (DEN_UI_TETRIS_ROWS * TT_CELL) /* 200 px */
#define TT_BORDER 2u
#define TT_PANEL_X 146u
#define TT_NEXT_LABEL_Y 38u
#define TT_PREVIEW_Y 44u
#define TT_PREVIEW_W 60u
#define TT_PREVIEW_H 44u
#define TT_SCORE_LABEL_Y 102u
#define TT_SCORE_VALUE_Y 118u
#define TT_LINES_LABEL_Y 136u
#define TT_LINES_VALUE_Y 152u
#define TT_LEVEL_LABEL_Y 170u
#define TT_LEVEL_VALUE_Y 186u
#define TT_LEGEND_Y 200u
#define TT_LEGEND_STEP 11u

typedef char tt_snapshot_fits[(sizeof(den_ui_tetris_snapshot) <= 256u) ? 1 : -1];

/* --- the seven tetrominoes, four rotation states each ----------------------
 * Each state is a 4x4 bitmask, bit = row*4 + col with row 0 at the top; the
 * active position is the grid's top-left corner on the board. I, S and Z
 * repeat states under 180-degree symmetry and O never changes; every mask
 * holds exactly four bits. */
static const uint16_t tt_shapes[DEN_UI_TETRIS_KINDS][4] = {
    /* I */ { 0x00F0u, 0x4444u, 0x0F00u, 0x2222u },
    /* O */ { 0x0066u, 0x0066u, 0x0066u, 0x0066u },
    /* T */ { 0x0072u, 0x0131u, 0x0027u, 0x0232u },
    /* S */ { 0x0036u, 0x0462u, 0x0036u, 0x0462u },
    /* Z */ { 0x0063u, 0x0264u, 0x0063u, 0x0264u },
    /* J */ { 0x0071u, 0x0113u, 0x0047u, 0x0322u },
    /* L */ { 0x0074u, 0x0311u, 0x0017u, 0x0223u }
};

/* Museum-toned fills and their darker edges, one pair per kind. */
static const den_rgb565 tt_fill[DEN_UI_TETRIS_KINDS] = {
    DEN_UI_RGB565(98u, 158u, 158u),  /* I: teal */
    DEN_UI_RGB565(206u, 172u, 96u),  /* O: ochre */
    DEN_UI_RGB565(152u, 122u, 172u), /* T: mauve */
    DEN_UI_RGB565(122u, 162u, 112u), /* S: sage */
    DEN_UI_RGB565(192u, 102u, 82u),  /* Z: terracotta */
    DEN_UI_RGB565(92u, 122u, 172u),  /* J: indigo */
    DEN_UI_RGB565(212u, 152u, 84u)   /* L: amber */
};
static const den_rgb565 tt_edge[DEN_UI_TETRIS_KINDS] = {
    DEN_UI_RGB565(58u, 106u, 106u),
    DEN_UI_RGB565(148u, 118u, 56u),
    DEN_UI_RGB565(102u, 78u, 122u),
    DEN_UI_RGB565(80u, 114u, 72u),
    DEN_UI_RGB565(138u, 64u, 50u),
    DEN_UI_RGB565(58u, 82u, 124u),
    DEN_UI_RGB565(154u, 104u, 50u)
};
#define TT_WELL_BG DEN_UI_RGB565(245u, 243u, 238u)
#define TT_GHOST_RGB DEN_UI_RGB565(176u, 172u, 164u)

/* Gravity interval per level in milliseconds: 700 at level 1 down to 90 at
 * level 10 and beyond. */
static const uint16_t tt_gravity_ms[10] = {
    700u, 600u, 500u, 400u, 350u, 300u, 250u, 200u, 150u, 90u
};

/* Classic line-clear scores, built from shifts and adds only. */
static const uint16_t tt_line_scores[5] = {
    0u,
    (uint16_t)((1u << 6) + (1u << 5) + (1u << 2)),             /* 100 */
    (uint16_t)((1u << 8) + (1u << 5) + (1u << 3) + (1u << 2)), /* 300 */
    (uint16_t)((1u << 8) + (1u << 7) + (1u << 6) + (1u << 5) +
               (1u << 4) + (1u << 2)),                         /* 500 */
    (uint16_t)((1u << 9) + (1u << 8) + (1u << 5))              /* 800 */
};

/* --- small integer helpers (no divide anywhere) ---------------------------- */

static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get_le32(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

/* 1 + lines/10, counted by subtraction and capped at 255 so the byte never
 * wraps. */
static uint8_t level_for_lines(uint16_t lines)
{
    uint8_t level = 1u;
    uint16_t rest = lines;
    while (rest >= 10u && level < 255u) {
        rest = (uint16_t)(rest - 10u);
        level = (uint8_t)(level + 1u);
    }
    return level;
}

static uint32_t gravity_interval(uint8_t level)
{
    uint32_t idx = ((uint32_t)level > 0u) ? ((uint32_t)level - 1u) : 0u;
    if (idx > 9u) idx = 9u;
    return (uint32_t)tt_gravity_ms[idx];
}

/* base * level as a shift-add multiply: no multiply helper and no divide. */
static uint32_t scale_by_level(uint32_t base, uint32_t level)
{
    uint32_t result = 0u;
    while (level > 0u) {
        if ((level & 1u) != 0u) result += base;
        base <<= 1;
        level >>= 1;
    }
    return result;
}

/* --- the 7-bag -------------------------------------------------------------- */

/* A random index in [0, bound) by counted subtraction. bound is 2..7 and the
 * masked draw is 0..255, so the loop runs at most 127 times. */
static uint32_t bag_index(den_ui_tetris *g, uint32_t bound)
{
    uint32_t r = den_ui_game_rng_next(&g->rng) & 0xFFu;
    while (r >= bound) r -= bound;
    return r;
}

/* Fisher-Yates over the seven kinds: every refill is a fresh permutation. */
static void refill_bag(den_ui_tetris *g)
{
    uint32_t i;
    for (i = 0u; i < DEN_UI_TETRIS_BAG; i++) g->bag[i] = (uint8_t)i;
    for (i = DEN_UI_TETRIS_BAG - 1u; i > 0u; i--) {
        uint32_t j = bag_index(g, i + 1u);
        uint8_t tmp = g->bag[i];
        g->bag[i] = g->bag[j];
        g->bag[j] = tmp;
    }
    g->bag_pos = 0u;
}

static uint8_t bag_next(den_ui_tetris *g)
{
    uint8_t kind;
    if (g->bag_pos >= DEN_UI_TETRIS_BAG) refill_bag(g);
    kind = g->bag[g->bag_pos];
    g->bag_pos = (uint8_t)(g->bag_pos + 1u);
    return kind;
}

/* 1 when the bag is a true permutation of 0..6. */
static uint8_t bag_valid(const uint8_t bag[DEN_UI_TETRIS_BAG])
{
    uint32_t seen = 0u;
    uint32_t i;
    for (i = 0u; i < DEN_UI_TETRIS_BAG; i++) {
        uint32_t k = (uint32_t)bag[i];
        if (k >= DEN_UI_TETRIS_KINDS) return 0u;
        if ((seen & (1u << k)) != 0u) return 0u;
        seen |= (1u << k);
    }
    return 1u;
}

/* --- collision ---------------------------------------------------------------- */

/* 1 when the piece (kind, rot) at grid origin (px, py) hits a wall, the
 * floor, or a locked cell. Cells above the well top (by < 0) are free. */
static uint8_t collides_cells(const uint8_t board[DEN_UI_TETRIS_CELLS],
                              uint8_t kind, uint8_t rot, int32_t px, int32_t py)
{
    uint32_t mask;
    uint32_t bit;
    if (kind >= DEN_UI_TETRIS_KINDS || rot > 3u) return 1u;
    mask = (uint32_t)tt_shapes[kind][rot];
    for (bit = 0u; bit < 16u; bit++) {
        if ((mask & (1u << bit)) != 0u) {
            int32_t bx = px + (int32_t)(bit & 3u);
            int32_t by = py + (int32_t)(bit >> 2);
            if (bx < 0 || bx >= (int32_t)DEN_UI_TETRIS_COLS) return 1u;
            if (by >= (int32_t)DEN_UI_TETRIS_ROWS) return 1u;
            if (by >= 0 &&
                board[(uint32_t)by * DEN_UI_TETRIS_COLS + (uint32_t)bx] != 0u) {
                return 1u;
            }
        }
    }
    return 0u;
}

/* --- text ---------------------------------------------------------------------- */

static void refresh_texts(den_ui_tetris *g)
{
    char num[12];
    uint32_t len;

    den_ui_games_fmt_u32(num, sizeof(num), g->score);
    len = 0u;
    g->status_text[0] = '\0';
    if (g->over != 0u) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Over ");
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, num);
    } else {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, num);
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, " pts");
    }
    den_ui_games_fmt_u32(g->score_text, sizeof(g->score_text), g->score);
    den_ui_games_fmt_u32(g->lines_text, sizeof(g->lines_text), (uint32_t)g->lines);
    den_ui_games_fmt_u32(g->level_text, sizeof(g->level_text), (uint32_t)g->level);
}

/* --- piece lifecycle ------------------------------------------------------------ */

static void spawn_piece(den_ui_tetris *g)
{
    g->active_kind = g->next_kind;
    g->next_kind = bag_next(g);
    g->active_rot = 0u;
    g->active_x = 3;
    g->active_y = 0;
    g->fall_accum = 0u;
    if (collides_cells(g->board, g->active_kind, g->active_rot,
                       (int32_t)g->active_x, (int32_t)g->active_y) != 0u) {
        g->over = 1u;
    }
}

static void lock_piece(den_ui_tetris *g)
{
    uint32_t mask = (uint32_t)tt_shapes[g->active_kind][g->active_rot];
    uint32_t bit;
    for (bit = 0u; bit < 16u; bit++) {
        if ((mask & (1u << bit)) != 0u) {
            int32_t bx = (int32_t)g->active_x + (int32_t)(bit & 3u);
            int32_t by = (int32_t)g->active_y + (int32_t)(bit >> 2);
            if (bx >= 0 && bx < (int32_t)DEN_UI_TETRIS_COLS &&
                by >= 0 && by < (int32_t)DEN_UI_TETRIS_ROWS) {
                g->board[(uint32_t)by * DEN_UI_TETRIS_COLS + (uint32_t)bx] =
                    (uint8_t)(g->active_kind + 1u);
            }
        }
    }
}

/* Clear every full row, shifting the rows above down. Returns the count. */
static uint32_t clear_lines(den_ui_tetris *g)
{
    uint32_t cleared = 0u;
    int32_t row = (int32_t)DEN_UI_TETRIS_ROWS - 1;
    while (row >= 0) {
        uint32_t col;
        uint8_t full = 1u;
        for (col = 0u; col < DEN_UI_TETRIS_COLS; col++) {
            if (g->board[(uint32_t)row * DEN_UI_TETRIS_COLS + col] == 0u) {
                full = 0u;
                break;
            }
        }
        if (full != 0u) {
            int32_t r;
            for (r = row; r > 0; r--) {
                for (col = 0u; col < DEN_UI_TETRIS_COLS; col++) {
                    g->board[(uint32_t)r * DEN_UI_TETRIS_COLS + col] =
                        g->board[(uint32_t)(r - 1) * DEN_UI_TETRIS_COLS + col];
                }
            }
            for (col = 0u; col < DEN_UI_TETRIS_COLS; col++) g->board[col] = 0u;
            cleared++;
            /* Examine the same row again: what shifted down may be full. */
        } else {
            row--;
        }
    }
    return cleared;
}

static void lock_and_spawn(den_ui_tetris *g)
{
    uint32_t cleared;
    lock_piece(g);
    cleared = clear_lines(g);
    if (cleared > 4u) cleared = 4u; /* one piece completes at most four rows */
    if (cleared > 0u) {
        /* The clear scores at the level in effect before it lands. */
        g->score += scale_by_level((uint32_t)tt_line_scores[cleared],
                                   (uint32_t)g->level);
        g->lines = (uint16_t)((uint32_t)g->lines + cleared);
        g->level = level_for_lines(g->lines);
    }
    if (g->score > g->best) g->best = g->score;
    spawn_piece(g);
    refresh_texts(g);
    g->motion = (g->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
}

/* The row the active piece would land on if dropped straight down. */
static int8_t ghost_row(const den_ui_tetris *g)
{
    int32_t gy = (int32_t)g->active_y;
    while (collides_cells(g->board, g->active_kind, g->active_rot,
                          (int32_t)g->active_x, gy + 1) == 0u) {
        gy++;
    }
    return (int8_t)gy;
}

/* --- public: session and input --------------------------------------------------- */

void den_ui_tetris_new_game(den_ui_tetris *game, uint32_t seed)
{
    uint32_t i;
    if (game == NULL) return;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) game->board[i] = 0u;
    game->score = 0u;
    game->lines = 0u;
    game->level = 1u;
    game->over = 0u;
    game->motion = 0u;
    game->fall_accum = 0u;
    den_ui_game_rng_seed(&game->rng, seed);
    refill_bag(game);
    game->next_kind = bag_next(game);
    spawn_piece(game);
    refresh_texts(game);
}

void den_ui_tetris_init(den_ui_tetris *game, uint32_t seed)
{
    if (game == NULL) return;
    game->best = 0u;
    game->ghost = 1u;
    game->still = 0u;
    den_ui_tetris_new_game(game, seed);
}

uint8_t den_ui_tetris_set_ghost(den_ui_tetris *game, uint8_t ghost)
{
    if (game == NULL || ghost > 1u) return 0u;
    game->ghost = ghost;
    return 1u;
}

void den_ui_tetris_wheel(den_ui_tetris *game, int32_t delta)
{
    int32_t step;
    int32_t n;
    if (game == NULL || game->over != 0u || delta == 0) return;
    if (delta > 8) delta = 8;
    if (delta < -8) delta = -8;
    step = (delta < 0) ? -1 : 1;
    n = (delta < 0) ? -delta : delta;
    while (n > 0) {
        int32_t nx = (int32_t)game->active_x + step;
        if (collides_cells(game->board, game->active_kind, game->active_rot,
                           nx, (int32_t)game->active_y) != 0u) {
            break;
        }
        game->active_x = (int8_t)nx;
        n--;
    }
}

void den_ui_tetris_press_center(den_ui_tetris *game)
{
    static const int8_t kicks[5] = { 0, -1, 1, -2, 2 };
    uint8_t new_rot;
    uint32_t i;
    if (game == NULL) return;
    if (game->over != 0u) {
        den_ui_tetris_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    new_rot = (uint8_t)((game->active_rot + 1u) & 3u);
    for (i = 0u; i < 5u; i++) {
        int32_t nx = (int32_t)game->active_x + (int32_t)kicks[i];
        if (collides_cells(game->board, game->active_kind, new_rot,
                           nx, (int32_t)game->active_y) == 0u) {
            game->active_rot = new_rot;
            game->active_x = (int8_t)nx;
            return;
        }
    }
    /* No kick fit: the rotation is refused and the piece stays as it was. */
}

void den_ui_tetris_press_play(den_ui_tetris *game)
{
    uint32_t dropped = 0u;
    if (game == NULL) return;
    if (game->over != 0u) {
        den_ui_tetris_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    while (collides_cells(game->board, game->active_kind, game->active_rot,
                          (int32_t)game->active_x,
                          (int32_t)game->active_y + 1) == 0u) {
        game->active_y = (int8_t)(game->active_y + 1);
        dropped++;
    }
    if (dropped > 0u) {
        game->score += dropped << 1; /* two points per row dropped */
        if (game->score > game->best) game->best = game->score;
    }
    lock_and_spawn(game);
}

uint8_t den_ui_tetris_tick(den_ui_tetris *game, uint32_t dt_ms)
{
    uint32_t interval;
    if (game == NULL || game->over != 0u) return 0u;
    if (dt_ms > 5000u) dt_ms = 5000u; /* a backgrounded tab must not flood */
    game->fall_accum += dt_ms;
    interval = gravity_interval(game->level);
    if (game->fall_accum < interval) return 0u;
    game->fall_accum -= interval;
    if (collides_cells(game->board, game->active_kind, game->active_rot,
                       (int32_t)game->active_x,
                       (int32_t)game->active_y + 1) == 0u) {
        game->active_y = (int8_t)(game->active_y + 1);
    } else {
        lock_and_spawn(game);
    }
    return 1u;
}

uint8_t den_ui_tetris_is_over(const den_ui_tetris *game)
{
    if (game == NULL) return 0u;
    return (game->over != 0u) ? 1u : 0u;
}

const char *den_ui_tetris_status(const den_ui_tetris *game)
{
    return (game == NULL) ? "" : game->status_text;
}

/* --- snapshot ---------------------------------------------------------------------- */

void den_ui_tetris_export(const den_ui_tetris *game,
                          den_ui_tetris_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) ((uint8_t *)snap)[i] = 0u;
    snap->magic[0] = (uint8_t)'T';
    snap->magic[1] = (uint8_t)'E';
    snap->version = 1u;
    snap->ghost = game->ghost;
    snap->over = game->over;
    snap->active_kind = game->active_kind;
    snap->active_rot = game->active_rot;
    snap->active_x = game->active_x;
    snap->active_y = game->active_y;
    snap->next_kind = game->next_kind;
    for (i = 0u; i < DEN_UI_TETRIS_BAG; i++) snap->bag[i] = game->bag[i];
    snap->bag_pos = game->bag_pos;
    snap->level = game->level;
    snap->lines_le[0] = (uint8_t)(game->lines & 0xFFu);
    snap->lines_le[1] = (uint8_t)(game->lines >> 8);
    put_le32(snap->score_le, game->score);
    put_le32(snap->best_le, game->best);
    put_le32(snap->rng_le, game->rng.state);
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) snap->board[i] = game->board[i];
}

static uint8_t snapshot_valid(const den_ui_tetris_snapshot *snap)
{
    uint32_t i;
    uint16_t lines;
    if (snap->magic[0] != (uint8_t)'T' || snap->magic[1] != (uint8_t)'E') return 0u;
    if (snap->version != 1u) return 0u;
    if (snap->ghost > 1u || snap->over > 1u) return 0u;
    if (snap->active_kind >= DEN_UI_TETRIS_KINDS) return 0u;
    if (snap->next_kind >= DEN_UI_TETRIS_KINDS) return 0u;
    if (snap->active_rot > 3u) return 0u;
    if (snap->bag_pos > DEN_UI_TETRIS_BAG) return 0u;
    if (bag_valid(snap->bag) == 0u) return 0u;
    if (snap->level == 0u) return 0u;
    if (snap->active_x < -4 || snap->active_x > 9) return 0u;
    if (snap->active_y < 0 || snap->active_y > 19) return 0u;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) {
        if (snap->board[i] > 7u) return 0u;
    }
    lines = (uint16_t)((uint32_t)snap->lines_le[0] |
                       ((uint32_t)snap->lines_le[1] << 8));
    if (level_for_lines(lines) != snap->level) return 0u;
    /* A live game must never sit inside its own locked cells. */
    if (snap->over == 0u &&
        collides_cells(snap->board, snap->active_kind, snap->active_rot,
                       (int32_t)snap->active_x, (int32_t)snap->active_y) != 0u) {
        return 0u;
    }
    return 1u;
}

uint8_t den_ui_tetris_restore(den_ui_tetris *game,
                              const den_ui_tetris_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return 0u;
    if (snapshot_valid(snap) == 0u) return 0u;
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) game->board[i] = snap->board[i];
    game->active_kind = snap->active_kind;
    game->active_rot = snap->active_rot;
    game->active_x = snap->active_x;
    game->active_y = snap->active_y;
    game->next_kind = snap->next_kind;
    for (i = 0u; i < DEN_UI_TETRIS_BAG; i++) game->bag[i] = snap->bag[i];
    game->bag_pos = snap->bag_pos;
    game->level = snap->level;
    game->lines = (uint16_t)((uint32_t)snap->lines_le[0] |
                             ((uint32_t)snap->lines_le[1] << 8));
    game->score = get_le32(snap->score_le);
    game->best = get_le32(snap->best_le);
    game->ghost = snap->ghost;
    game->over = snap->over;
    game->rng.state = get_le32(snap->rng_le);
    game->fall_accum = 0u;
    game->motion = 0u;
    refresh_texts(game);
    return 1u;
}

/* --- drawing ------------------------------------------------------------------------ */

static void draw_cell(den_ui_frame *frame, uint16_t x, uint16_t y, uint8_t kind)
{
    den_ui_frame_fill_clipped_rgb(frame, x, y, TT_CELL, TT_CELL, tt_edge[kind]);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 1u), (uint16_t)(y + 1u),
                                  TT_CELL - 2u, TT_CELL - 2u, tt_fill[kind]);
}

static void draw_ghost_cell(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_frame_fill_clipped_rgb(frame, x, y, TT_CELL, 1u, TT_GHOST_RGB);
    den_ui_frame_fill_clipped_rgb(frame, x, (uint16_t)(y + TT_CELL - 1u),
                                  TT_CELL, 1u, TT_GHOST_RGB);
    den_ui_frame_fill_clipped_rgb(frame, x, y, 1u, TT_CELL, TT_GHOST_RGB);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + TT_CELL - 1u), y,
                                  1u, TT_CELL, TT_GHOST_RGB);
}

/* The piece (kind, rot) at grid origin (px, py): filled cells, or a hollow
 * landing outline when ghost is set. */
static void draw_piece(den_ui_frame *frame, uint8_t kind, uint8_t rot,
                       int32_t px, int32_t py, uint8_t ghost)
{
    uint32_t mask;
    uint32_t bit;
    if (kind >= DEN_UI_TETRIS_KINDS || rot > 3u) return;
    mask = (uint32_t)tt_shapes[kind][rot];
    for (bit = 0u; bit < 16u; bit++) {
        if ((mask & (1u << bit)) != 0u) {
            int32_t bx = px + (int32_t)(bit & 3u);
            int32_t by = py + (int32_t)(bit >> 2);
            uint16_t x, y;
            if (bx < 0 || bx >= (int32_t)DEN_UI_TETRIS_COLS ||
                by < 0 || by >= (int32_t)DEN_UI_TETRIS_ROWS) continue;
            x = (uint16_t)(TT_WELL_X + (uint32_t)bx * TT_CELL);
            y = (uint16_t)(TT_WELL_Y + (uint32_t)by * TT_CELL);
            if (ghost != 0u) draw_ghost_cell(frame, x, y);
            else draw_cell(frame, x, y, kind);
        }
    }
}

/* The kind's spawn orientation, centred in the preview box. Every shape
 * spans at most four cells (40 px), inside the 60 px box, so the centring
 * subtraction never wraps. */
static void draw_shape_centered(den_ui_frame *frame, uint8_t kind,
                                uint32_t box_x, uint32_t box_y,
                                uint32_t box_w, uint32_t box_h)
{
    uint32_t mask;
    uint32_t min_c = 4u, max_c = 0u, min_r = 4u, max_r = 0u;
    uint32_t bit, pw, ph, px, py;
    if (kind >= DEN_UI_TETRIS_KINDS) return;
    mask = (uint32_t)tt_shapes[kind][0];
    for (bit = 0u; bit < 16u; bit++) {
        if ((mask & (1u << bit)) != 0u) {
            uint32_t c = bit & 3u;
            uint32_t r = bit >> 2;
            if (c < min_c) min_c = c;
            if (c > max_c) max_c = c;
            if (r < min_r) min_r = r;
            if (r > max_r) max_r = r;
        }
    }
    pw = (max_c - min_c + 1u) * TT_CELL;
    ph = (max_r - min_r + 1u) * TT_CELL;
    px = box_x + ((box_w - pw) >> 1);
    py = box_y + ((box_h - ph) >> 1);
    for (bit = 0u; bit < 16u; bit++) {
        if ((mask & (1u << bit)) != 0u) {
            uint32_t c = bit & 3u;
            uint32_t r = bit >> 2;
            draw_cell(frame, (uint16_t)(px + (c - min_c) * TT_CELL),
                      (uint16_t)(py + (r - min_r) * TT_CELL), kind);
        }
    }
}

/* One line of panel text at the panel's left edge. The layout constants are
 * compile-time values that fit their parameter types, so they need no cast. */
static void panel_line(den_ui_frame *frame, den_ui_style style, int16_t baseline,
                       const char *text, den_ui_role role)
{
    (void)den_ui_type_draw(frame, style, TT_PANEL_X, baseline, text, role);
}

den_err den_ui_tetris_draw(den_ui_frame *frame, const den_ui_tetris *game)
{
    den_ui_rect full;
    uint32_t i;
    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL) return DEN_ERR_STATE;

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Tetris", game->status_text,
                              DEN_UI_ROOM_QUIET);

    /* The well: a crisp border around a warm paper field. */
    {
        den_ui_rect border;
        border.x = (uint16_t)(TT_WELL_X - TT_BORDER);
        border.y = (uint16_t)(TT_WELL_Y - TT_BORDER);
        border.w = (uint16_t)(TT_WELL_W + 2u * TT_BORDER);
        border.h = (uint16_t)(TT_WELL_H + 2u * TT_BORDER);
        (void)den_ui_fill(frame, border, DEN_UI_INK);
    }
    den_ui_frame_fill_clipped_rgb(frame, TT_WELL_X, TT_WELL_Y, TT_WELL_W,
                                  TT_WELL_H, TT_WELL_BG);

    /* Locked cells; row and column by counted subtraction, never a divide. */
    for (i = 0u; i < DEN_UI_TETRIS_CELLS; i++) {
        uint8_t v = game->board[i];
        if (v >= 1u && v <= 7u) {
            uint32_t row = 0u;
            uint32_t col = i;
            while (col >= DEN_UI_TETRIS_COLS) {
                col -= DEN_UI_TETRIS_COLS;
                row++;
            }
            draw_cell(frame, (uint16_t)(TT_WELL_X + col * TT_CELL),
                      (uint16_t)(TT_WELL_Y + row * TT_CELL), (uint8_t)(v - 1u));
        }
    }

    /* The ghost outline, then the active piece on top; a finished game shows
     * only its final stack. */
    if (game->over == 0u) {
        if (game->ghost != 0u) {
            int8_t gy = ghost_row(game);
            if (gy != game->active_y) {
                draw_piece(frame, game->active_kind, game->active_rot,
                           (int32_t)game->active_x, (int32_t)gy, 1u);
            }
        }
        draw_piece(frame, game->active_kind, game->active_rot,
                   (int32_t)game->active_x, (int32_t)game->active_y, 0u);
    }

    /* The editorial panel. */
    panel_line(frame, DEN_UI_META, TT_NEXT_LABEL_Y, "Next", DEN_UI_MUTED);
    draw_shape_centered(frame, game->next_kind, TT_PANEL_X, TT_PREVIEW_Y,
                        TT_PREVIEW_W, TT_PREVIEW_H);
    panel_line(frame, DEN_UI_META, TT_SCORE_LABEL_Y, "Score", DEN_UI_MUTED);
    panel_line(frame, DEN_UI_INFO, TT_SCORE_VALUE_Y, game->score_text,
               DEN_UI_INK);
    panel_line(frame, DEN_UI_META, TT_LINES_LABEL_Y, "Lines", DEN_UI_MUTED);
    panel_line(frame, DEN_UI_INFO, TT_LINES_VALUE_Y, game->lines_text,
               DEN_UI_INK);
    panel_line(frame, DEN_UI_META, TT_LEVEL_LABEL_Y, "Level", DEN_UI_MUTED);
    panel_line(frame, DEN_UI_INFO, TT_LEVEL_VALUE_Y, game->level_text,
               DEN_UI_INK);
    if (game->over != 0u) {
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y, "Game over", DEN_UI_MUTED);
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y + TT_LEGEND_STEP,
                   "Centre restarts", DEN_UI_MUTED);
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y + 2u * TT_LEGEND_STEP,
                   "Hold Centre: options", DEN_UI_MUTED);
    } else {
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y, "Wheel move", DEN_UI_MUTED);
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y + TT_LEGEND_STEP,
                   "Centre rotate", DEN_UI_MUTED);
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y + 2u * TT_LEGEND_STEP,
                   "Play drop", DEN_UI_MUTED);
        panel_line(frame, DEN_UI_META, TT_LEGEND_Y + 3u * TT_LEGEND_STEP,
                   "Hold Centre: options", DEN_UI_MUTED);
    }
    return DEN_OK;
}
