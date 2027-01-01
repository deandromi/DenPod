/* den_ui_connect4.c — Connect Four: gravity, integer AI, scanline discs. */
#include "den_ui_connect4.h"
#include "den_ui_albums.h"
#include "den_ui_art.h"
#include "den_ui_room.h"
#include "den_ui_type.h"
#define C4_X0 ((DEN_FB_W - DEN_UI_CONNECT4_BOARD_W) >> 1)
#define C4_Y0 56u
#define C4_PREVIEW_Y 40u
#define C4_FOOTER_Y 230u
#define C4_INF 2000000
#define C4_WIN_SCORE 1000000
typedef char c4_snapshot_fits[(sizeof(den_ui_connect4_snapshot) <= 96u) ? 1 : -1];
static const uint8_t c4_order[DEN_UI_CONNECT4_COLS] = {3u, 2u, 4u, 1u, 5u, 0u, 6u};
static const int8_t c4_dirs[4][2] = {{0, 1}, {1, 0}, {1, 1}, {1, -1}};
static const int8_t c4_center_weight[DEN_UI_CONNECT4_COLS] = {1, 2, 3, 6, 3, 2, 1};
static uint8_t c4_other(uint8_t side) { return (side == 1u) ? 2u : 1u; }
static uint32_t c4_index(uint32_t row, uint32_t col) { return row * DEN_UI_CONNECT4_COLS + col; }
static void c4_copy_cells(const uint8_t *src, uint8_t *dst)
{ uint32_t i; for (i = 0u; i < DEN_UI_CONNECT4_CELLS; i++) dst[i] = src[i]; }
static void c4_clear_win(uint8_t *win)
{ uint32_t i; for (i = 0u; i < 4u; i++) win[i] = DEN_UI_CONNECT4_NONE; }
/* Drop into the lowest empty row. The return value is deliberately separate
 * from the row so a full column never looks like row zero. */
static uint8_t c4_drop(uint8_t *cells, uint32_t col, uint8_t side,
                       uint32_t *row_out)
{
    uint32_t row = DEN_UI_CONNECT4_ROWS;
    if (col >= DEN_UI_CONNECT4_COLS) return 0u;
    while (row > 0u) {
        uint32_t at;
        row--;
        at = c4_index(row, col);
        if (cells[at] == 0u) {
            cells[at] = side;
            if (row_out != NULL) *row_out = row;
            return 1u;
        }
    }
    return 0u;
}
static uint8_t c4_column_open(const uint8_t *cells, uint32_t col)
{ return (col < DEN_UI_CONNECT4_COLS && cells[col] == 0u) ? 1u : 0u; }
static uint8_t c4_has_column(const uint8_t *cells)
{ uint32_t col; for (col = 0u; col < DEN_UI_CONNECT4_COLS; col++)
    { if (c4_column_open(cells, col) != 0u) return 1u; } return 0u; }
/* Collect actual column numbers, either in reading order or in the Hard
 * AI's center-first order. No index is obtained by dividing by seven. */
static uint8_t c4_columns(const uint8_t *cells, uint8_t *out,
                          uint8_t center_first)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < DEN_UI_CONNECT4_COLS; i++) {
        uint32_t col = (center_first != 0u) ? (uint32_t)c4_order[i] : i;
        if (c4_column_open(cells, col) != 0u) {
            out[n] = (uint8_t)col;
            n++;
        }
    }
    return (uint8_t)n;
}
static void c4_normalize_cursor(den_ui_connect4 *game)
{
    uint32_t step;
    if (game->cursor >= DEN_UI_CONNECT4_COLS) game->cursor = 3u;
    if (c4_has_column(game->cells) == 0u) return;
    if (c4_column_open(game->cells, game->cursor) != 0u) return;
    for (step = 1u; step <= DEN_UI_CONNECT4_COLS; step++) {
        uint32_t col = (uint32_t)game->cursor + step;
        while (col >= DEN_UI_CONNECT4_COLS) col -= DEN_UI_CONNECT4_COLS;
        if (c4_column_open(game->cells, col) != 0u) {
            game->cursor = (uint8_t)col;
            return;
        }
    }
}
/* Find the first four-cell line in reading order. out may be NULL for search. */
static uint8_t c4_win(const uint8_t *cells, uint8_t side, uint8_t *out)
{
    uint32_t r, c, d, k;
    if (side == 0u || side > 2u) return 0u;
    for (r = 0u; r < DEN_UI_CONNECT4_ROWS; r++) {
        for (c = 0u; c < DEN_UI_CONNECT4_COLS; c++) {
            if (cells[c4_index(r, c)] != side) continue;
            for (d = 0u; d < 4u; d++) {
                int32_t er = (int32_t)r + 3 * (int32_t)c4_dirs[d][0];
                int32_t ec = (int32_t)c + 3 * (int32_t)c4_dirs[d][1];
                uint8_t ok = 1u;
                if (er < 0 || ec < 0 || er >= (int32_t)DEN_UI_CONNECT4_ROWS ||
                    ec >= (int32_t)DEN_UI_CONNECT4_COLS) continue;
                for (k = 1u; k < 4u; k++) {
                    int32_t nr = (int32_t)r + (int32_t)k * (int32_t)c4_dirs[d][0];
                    int32_t nc = (int32_t)c + (int32_t)k * (int32_t)c4_dirs[d][1];
                    if (cells[c4_index((uint32_t)nr, (uint32_t)nc)] != side) {
                        ok = 0u;
                        break;
                    }
                }
                if (ok != 0u) {
                    if (out != NULL) {
                        for (k = 0u; k < 4u; k++) {
                            int32_t nr = (int32_t)r + (int32_t)k * (int32_t)c4_dirs[d][0];
                            int32_t nc = (int32_t)c + (int32_t)k * (int32_t)c4_dirs[d][1];
                            out[k] = (uint8_t)c4_index((uint32_t)nr, (uint32_t)nc);
                        }
                    }
                    return 1u;
                }
            }
        }
    }
    return 0u;
}
static uint8_t c4_same_four(const uint8_t *a, const uint8_t *b)
{
    uint32_t i, j;
    for (i = 0u; i < 4u; i++) {
        uint8_t found = 0u;
        for (j = 0u; j < 4u; j++) if (a[i] == b[j]) found = 1u;
        if (found == 0u) return 0u;
    }
    for (i = 0u; i < 4u; i++) {
        uint8_t found = 0u;
        for (j = 0u; j < 4u; j++) if (b[i] == a[j]) found = 1u;
        if (found == 0u) return 0u;
    }
    return 1u;
}
static uint8_t c4_win_cells_valid(const uint8_t *cells, uint8_t side,
                                  const uint8_t *win, const uint8_t *detected)
{
    uint32_t i;
    for (i = 0u; i < 4u; i++)
        if (win[i] >= DEN_UI_CONNECT4_CELLS || cells[win[i]] != side) return 0u;
    return c4_same_four(win, detected);
}
static uint8_t c4_win_unspecified(const uint8_t *win)
{
    uint32_t i;
    uint8_t none = 1u, zero = 1u;
    for (i = 0u; i < 4u; i++) {
        if (win[i] != DEN_UI_CONNECT4_NONE) none = 0u;
        if (win[i] != 0u) zero = 0u;
    }
    return (none != 0u || zero != 0u) ? 1u : 0u;
}
static int32_t c4_window_value(uint32_t count)
{ return (count == 4u) ? 1000 : (count == 3u) ? 96 : (count == 2u) ? 12 :
         (count == 1u) ? 1 : 0; }
static int32_t c4_evaluate(const uint8_t *cells, uint8_t perspective)
{
    uint8_t other = c4_other(perspective);
    int32_t score = 0;
    uint32_t r, c, d, k;
    for (r = 0u; r < DEN_UI_CONNECT4_ROWS; r++) {
        for (c = 0u; c < DEN_UI_CONNECT4_COLS; c++) {
            uint8_t v = cells[c4_index(r, c)];
            if (v == perspective) score += (int32_t)c4_center_weight[c];
            else if (v == other) score -= (int32_t)c4_center_weight[c];
        }
    }
    for (r = 0u; r < DEN_UI_CONNECT4_ROWS; r++) {
        for (c = 0u; c < DEN_UI_CONNECT4_COLS; c++) {
            for (d = 0u; d < 4u; d++) {
                int32_t er = (int32_t)r + 3 * (int32_t)c4_dirs[d][0];
                int32_t ec = (int32_t)c + 3 * (int32_t)c4_dirs[d][1];
                uint32_t own = 0u, opp = 0u;
                if (er < 0 || ec < 0 || er >= (int32_t)DEN_UI_CONNECT4_ROWS ||
                    ec >= (int32_t)DEN_UI_CONNECT4_COLS) continue;
                for (k = 0u; k < 4u; k++) {
                    int32_t nr = (int32_t)r + (int32_t)k * (int32_t)c4_dirs[d][0];
                    int32_t nc = (int32_t)c + (int32_t)k * (int32_t)c4_dirs[d][1];
                    uint8_t v = cells[c4_index((uint32_t)nr, (uint32_t)nc)];
                    if (v == perspective) own++;
                    else if (v == other) opp++;
                }
                if (own != 0u && opp == 0u) score += c4_window_value(own);
                else if (opp != 0u && own == 0u) score -= c4_window_value(opp);
            }
        }
    }
    return score;
}
/* A fixed-stack minimax walker. A frame owns its board and its ordered
 * column list; depth is at most four, so five frames are a hard bound. This
 * is alpha-beta without recursion, VLAs, allocation, or a divide. */
typedef struct c4_search_frame
{
    uint8_t cells[DEN_UI_CONNECT4_CELLS];
    uint8_t columns[DEN_UI_CONNECT4_COLS];
    uint8_t side;
    uint8_t depth;
    uint8_t next;
    uint8_t count;
    int32_t alpha;
    int32_t beta;
    int32_t best;
} c4_search_frame;
static void c4_frame_init(c4_search_frame *frame, const uint8_t *cells,
                          uint8_t side, uint8_t depth, int32_t alpha,
                          int32_t beta, uint8_t perspective)
{
    c4_copy_cells(cells, frame->cells);
    frame->side = side;
    frame->depth = depth;
    frame->next = 0u;
    frame->count = c4_columns(cells, frame->columns, 1u);
    frame->alpha = alpha;
    frame->beta = beta;
    frame->best = (side == perspective) ? -C4_INF : C4_INF;
    if (frame->count == 0u) frame->best = 0;
}
static void c4_offer(c4_search_frame *frame, int32_t score, uint8_t column,
                     uint8_t perspective, uint8_t root, uint8_t *root_column)
{
    int32_t previous = frame->best;
    if (frame->side == perspective) {
        if (score > frame->best) frame->best = score;
        if (frame->best > frame->alpha) frame->alpha = frame->best;
    } else {
        if (score < frame->best) frame->best = score;
        if (frame->best < frame->beta) frame->beta = frame->best;
    }
    if (root != 0u && frame->best != previous) *root_column = column;
    if (frame->alpha >= frame->beta) frame->next = frame->count;
}
static int32_t c4_search(const uint8_t *cells, uint8_t side, uint8_t depth,
                         uint8_t perspective, uint8_t *best_column)
{
    c4_search_frame stack[5];
    uint32_t sp = 0u;
    uint8_t root_column = DEN_UI_CONNECT4_NONE;
    if (best_column != NULL) *best_column = DEN_UI_CONNECT4_NONE;
    if (depth == 0u) return c4_evaluate(cells, perspective);
    if (depth > 4u) depth = 4u;
    c4_frame_init(&stack[0], cells, side, depth, -C4_INF, C4_INF, perspective);
    for (;;) {
        c4_search_frame *frame = &stack[sp];
        uint8_t column;
        uint8_t child[DEN_UI_CONNECT4_CELLS];
        int32_t score;
        if (frame->next >= frame->count) {
            score = frame->best;
            if (sp == 0u) {
                if (best_column != NULL) *best_column = root_column;
                return score;
            }
            sp--;
            frame = &stack[sp];
            column = frame->columns[frame->next - 1u];
            c4_offer(frame, score, column, perspective, (sp == 0u) ? 1u : 0u,
                     &root_column);
            continue;
        }
        column = frame->columns[frame->next];
        frame->next++;
        c4_copy_cells(frame->cells, child);
        if (c4_drop(child, column, frame->side, NULL) == 0u) continue;
        if (c4_win(child, frame->side, NULL) != 0u) {
            score = (frame->side == perspective)
                        ? C4_WIN_SCORE + (int32_t)frame->depth
                        : -C4_WIN_SCORE - (int32_t)frame->depth;
        } else if (frame->depth <= 1u) {
            score = (c4_has_column(child) == 0u)
                        ? 0 : c4_evaluate(child, perspective);
        } else {
            c4_frame_init(&stack[sp + 1u], child, c4_other(frame->side),
                          (uint8_t)(frame->depth - 1u), frame->alpha,
                          frame->beta, perspective);
            sp++;
            continue;
        }
        c4_offer(frame, score, column, perspective, (sp == 0u) ? 1u : 0u,
                 &root_column);
    }
}
static uint8_t c4_immediate(const uint8_t *cells, uint8_t side)
{
    uint8_t columns[DEN_UI_CONNECT4_COLS];
    uint8_t n = c4_columns(cells, columns, 1u);
    uint32_t i;
    for (i = 0u; i < (uint32_t)n; i++) {
        uint8_t child[DEN_UI_CONNECT4_CELLS];
        c4_copy_cells(cells, child);
        if (c4_drop(child, columns[i], side, NULL) != 0u &&
            c4_win(child, side, NULL) != 0u) return columns[i];
    }
    return DEN_UI_CONNECT4_NONE;
}
static uint8_t c4_random_column(den_ui_connect4 *game)
{
    uint8_t columns[DEN_UI_CONNECT4_COLS];
    uint8_t n = c4_columns(game->cells, columns, 0u);
    uint32_t r, t;
    if (n == 0u) return DEN_UI_CONNECT4_NONE;
    r = den_ui_game_rng_next(&game->rng) & 7u;
    for (t = 0u; t < 16u && r >= (uint32_t)n; t++)
        r = den_ui_game_rng_next(&game->rng) & 7u;
    if (r >= (uint32_t)n) r = 0u;
    return columns[r];
}
static uint8_t c4_choose_ai(den_ui_connect4 *game)
{
    uint8_t column = c4_immediate(game->cells, 2u);
    if (column != DEN_UI_CONNECT4_NONE) return column;
    column = c4_immediate(game->cells, 1u);
    if (column != DEN_UI_CONNECT4_NONE) return column;
    if (game->opponent == (uint8_t)DEN_UI_CONNECT4_EASY)
        return c4_random_column(game);
    if (game->opponent == (uint8_t)DEN_UI_CONNECT4_MEDIUM) {
        (void)c4_search(game->cells, 2u, 2u, 2u, &column);
        return column;
    }
    if (game->opponent == (uint8_t)DEN_UI_CONNECT4_HARD) {
        (void)c4_search(game->cells, 2u, 4u, 2u, &column);
        return column;
    }
    return DEN_UI_CONNECT4_NONE;
}
static void c4_update_hint(den_ui_connect4 *game)
{
    uint8_t column = DEN_UI_CONNECT4_NONE;
    game->hint = DEN_UI_CONNECT4_NONE;
    if (game->hints == 0u || game->result != 0u) return;
    if (game->opponent != 0u && game->turn == 2u) return;
    column = c4_immediate(game->cells, game->turn);
    if (column == DEN_UI_CONNECT4_NONE)
        column = c4_immediate(game->cells, c4_other(game->turn));
    if (column == DEN_UI_CONNECT4_NONE)
        (void)c4_search(game->cells, game->turn, 2u, game->turn, &column);
    game->hint = column;
}
static void c4_refresh_status(den_ui_connect4 *game)
{
    uint32_t len = 0u;
    game->status_text[0] = '\0';
    if (game->result == (uint8_t)DEN_UI_CONNECT4_P1_WIN) {
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len,
                            (game->opponent == 0u) ? "Player 1 wins" : "Won");
    } else if (game->result == (uint8_t)DEN_UI_CONNECT4_P2_WIN) {
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len,
                            (game->opponent == 0u) ? "Player 2 wins" : "Lost");
    } else if (game->result == (uint8_t)DEN_UI_CONNECT4_DRAW) {
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len, "Draw");
    } else if (game->turn == 1u) {
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len, "Your turn");
    } else if (game->opponent == 0u) {
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len, "Player 2");
    } else {
        den_ui_games_append(game->status_text, sizeof(game->status_text), &len, "AI turn");
    }
}
static void c4_refresh(den_ui_connect4 *game)
{ c4_update_hint(game); c4_refresh_status(game); }
static uint8_t c4_apply_move(den_ui_connect4 *game, uint32_t col, uint8_t side)
{
    uint32_t row;
    if (game == NULL || game->result != 0u || side != game->turn ||
        col >= DEN_UI_CONNECT4_COLS) return 0u;
    if (c4_drop(game->cells, col, side, &row) == 0u) return 0u;
    game->last = (uint8_t)c4_index(row, col);
    game->moves = (uint8_t)(game->moves + 1u);
    game->turn = c4_other(side);
    game->result = 0u;
    c4_clear_win(game->win_cells);
    if (c4_win(game->cells, side, game->win_cells) != 0u) {
        game->result = side;
    } else if (game->moves >= DEN_UI_CONNECT4_CELLS) {
        game->result = (uint8_t)DEN_UI_CONNECT4_DRAW;
    }
    game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    c4_normalize_cursor(game);
    c4_refresh(game);
    return 1u;
}
static void c4_ai_turn(den_ui_connect4 *game)
{
    uint8_t column;
    if (game == NULL || game->result != 0u || game->opponent == 0u ||
        game->turn != 2u) return;
    column = c4_choose_ai(game);
    if (column != DEN_UI_CONNECT4_NONE) (void)c4_apply_move(game, column, 2u);
}
/* --- input and lifecycle -------------------------------------------------- */
void den_ui_connect4_new_game(den_ui_connect4 *game, uint32_t seed)
{
    uint32_t i;
    if (game == NULL) return;
    for (i = 0u; i < DEN_UI_CONNECT4_CELLS; i++) game->cells[i] = 0u;
    game->turn = 1u;
    game->cursor = 3u;
    game->result = (uint8_t)DEN_UI_CONNECT4_PLAYING;
    game->moves = 0u;
    c4_clear_win(game->win_cells);
    game->hint = DEN_UI_CONNECT4_NONE;
    game->last = DEN_UI_CONNECT4_NONE;
    game->motion = 0u;
    den_ui_game_rng_seed(&game->rng, seed);
    c4_refresh(game);
}
void den_ui_connect4_init(den_ui_connect4 *game, uint32_t seed)
{
    if (game == NULL) return;
    game->still = 0u;
    game->opponent = (uint8_t)DEN_UI_CONNECT4_TWO_PLAYER;
    game->hints = 1u;
    den_ui_connect4_new_game(game, seed);
}
uint8_t den_ui_connect4_set_opponent(den_ui_connect4 *game, uint8_t opponent)
{
    if (game == NULL || opponent > (uint8_t)DEN_UI_CONNECT4_HARD) return 0u;
    game->opponent = opponent;
    c4_refresh(game);
    c4_ai_turn(game);
    return 1u;
}
void den_ui_connect4_wheel(den_ui_connect4 *game, int32_t delta)
{
    uint8_t columns[DEN_UI_CONNECT4_COLS];
    uint8_t count;
    int32_t limit;
    uint32_t col, steps;
    if (game == NULL || game->result != 0u) return;
    if (game->opponent != 0u && game->turn == 2u) return;
    count = c4_columns(game->cells, columns, 0u);
    if (count == 0u) return;
    limit = (int32_t)count - 1;
    if (delta > limit) delta = limit;
    if (delta < -limit) delta = -limit;
    if (count == 1u || delta == 0) {
        uint8_t old = game->cursor;
        c4_normalize_cursor(game);
        if (count == 1u) game->cursor = columns[0];
        if (old != game->cursor)
            game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
        return;
    }
    col = (game->cursor < DEN_UI_CONNECT4_COLS) ? game->cursor : 3u;
    steps = (delta < 0) ? (uint32_t)(-delta) : (uint32_t)delta;
    while (steps > 0u) {
        do {
            if (delta > 0) {
                col++;
                if (col >= DEN_UI_CONNECT4_COLS) col = 0u;
            } else {
                if (col == 0u) col = DEN_UI_CONNECT4_COLS - 1u;
                else col--;
            }
        } while (c4_column_open(game->cells, col) == 0u);
        steps--;
    }
    if ((uint8_t)col != game->cursor)
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    game->cursor = (uint8_t)col;
}
void den_ui_connect4_press_center(den_ui_connect4 *game)
{
    if (game == NULL || game->result != 0u) return;
    if (game->opponent != 0u && game->turn == 2u) return;
    if (c4_has_column(game->cells) == 0u) {
        game->result = (uint8_t)DEN_UI_CONNECT4_DRAW;
        c4_refresh(game);
        return;
    }
    if (game->cursor >= DEN_UI_CONNECT4_COLS ||
        c4_column_open(game->cells, game->cursor) == 0u) return;
    if (c4_apply_move(game, game->cursor, game->turn) != 0u &&
        game->result == 0u && game->opponent != 0u && game->turn == 2u)
        c4_ai_turn(game);
}
void den_ui_connect4_press_play(den_ui_connect4 *game)
{
    if (game == NULL) return;
    if (game->result != 0u) {
        den_ui_connect4_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    game->hints = (uint8_t)((game->hints != 0u) ? 0u : 1u);
    c4_refresh(game);
}
uint8_t den_ui_connect4_is_over(const den_ui_connect4 *game)
{ return (game != NULL && game->result != 0u) ? 1u : 0u; }
const char *den_ui_connect4_status(const den_ui_connect4 *game)
{ return (game == NULL) ? "" : game->status_text; }
/* --- snapshot ------------------------------------------------------------- */
static void c4_put_le32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value & 0xFFu); dst[1] = (uint8_t)((value >> 8) & 0xFFu);
    dst[2] = (uint8_t)((value >> 16) & 0xFFu); dst[3] = (uint8_t)((value >> 24) & 0xFFu);
}
static uint32_t c4_get_le32(const uint8_t *src)
{ return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
         ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24); }
uint8_t den_ui_connect4_export(const den_ui_connect4 *game,
                               den_ui_connect4_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return 0u;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) ((uint8_t *)snap)[i] = 0u;
    snap->magic[0] = (uint8_t)'C';
    snap->magic[1] = (uint8_t)'4';
    snap->version = 1u;
    for (i = 0u; i < DEN_UI_CONNECT4_CELLS; i++) snap->cells[i] = game->cells[i];
    snap->turn = game->turn;
    snap->cursor = game->cursor;
    snap->opponent = game->opponent;
    snap->result = game->result;
    snap->moves = game->moves;
    for (i = 0u; i < 4u; i++) snap->win_cells[i] = game->win_cells[i];
    snap->flags = (game->hints != 0u) ? 1u : 0u;
    c4_put_le32(snap->rng_le, game->rng.state);
    return 1u;
}
static uint8_t c4_snapshot_valid(const den_ui_connect4_snapshot *snap,
                                 uint8_t *result_out, uint8_t *win_out)
{
    uint32_t i, total = 0u;
    uint8_t win1[4], win2[4], detected[4];
    uint8_t has1, has2, result;
    if (snap->magic[0] != (uint8_t)'C' || snap->magic[1] != (uint8_t)'4') return 0u;
    if (snap->version != 1u || (snap->flags & 0xFEu) != 0u) return 0u;
    if (snap->turn != 1u && snap->turn != 2u) return 0u;
    if (snap->cursor >= DEN_UI_CONNECT4_COLS) return 0u;
    if (snap->opponent > (uint8_t)DEN_UI_CONNECT4_HARD) return 0u;
    if (snap->result > (uint8_t)DEN_UI_CONNECT4_DRAW) return 0u;
    for (i = 0u; i < DEN_UI_CONNECT4_COLS; i++) {
        uint32_t row = DEN_UI_CONNECT4_ROWS;
        uint8_t empty = 0u;
        while (row > 0u) {
            uint8_t v;
            row--;
            v = snap->cells[c4_index(row, i)];
            if (v > 2u) return 0u;
            if (v == 0u) {
                empty = 1u;
            } else {
                if (empty != 0u) return 0u; /* a disc floating above a hole */
                total++;
            }
        }
    }
    if (total > DEN_UI_CONNECT4_CELLS || total != (uint32_t)snap->moves) return 0u;
    has1 = c4_win(snap->cells, 1u, win1);
    has2 = c4_win(snap->cells, 2u, win2);
    if (has1 != 0u && has2 != 0u) return 0u;
    if (has1 != 0u) {
        result = (uint8_t)DEN_UI_CONNECT4_P1_WIN;
        for (i = 0u; i < 4u; i++) detected[i] = win1[i];
    } else if (has2 != 0u) {
        result = (uint8_t)DEN_UI_CONNECT4_P2_WIN;
        for (i = 0u; i < 4u; i++) detected[i] = win2[i];
    } else {
        result = (total == DEN_UI_CONNECT4_CELLS)
                     ? (uint8_t)DEN_UI_CONNECT4_DRAW
                     : (uint8_t)DEN_UI_CONNECT4_PLAYING;
        c4_clear_win(detected);
    }
    if (snap->result != result) return 0u;
    if (result == (uint8_t)DEN_UI_CONNECT4_P1_WIN ||
        result == (uint8_t)DEN_UI_CONNECT4_P2_WIN) {
        if (c4_win_unspecified(snap->win_cells) == 0u &&
            c4_win_cells_valid(snap->cells, result, snap->win_cells, detected) == 0u)
            return 0u;
        for (i = 0u; i < 4u; i++) win_out[i] = detected[i];
    } else {
        if (c4_win_unspecified(snap->win_cells) == 0u) return 0u;
        c4_clear_win(win_out);
    }
    *result_out = result;
    return 1u;
}
uint8_t den_ui_connect4_restore(den_ui_connect4 *game,
                                const den_ui_connect4_snapshot *snap)
{
    uint32_t i;
    uint8_t result, win[4];
    if (game == NULL || snap == NULL) return 0u;
    if (c4_snapshot_valid(snap, &result, win) == 0u) return 0u;
    for (i = 0u; i < DEN_UI_CONNECT4_CELLS; i++) game->cells[i] = snap->cells[i];
    game->turn = snap->turn;
    game->cursor = snap->cursor;
    game->opponent = snap->opponent;
    game->result = result;
    game->moves = snap->moves;
    for (i = 0u; i < 4u; i++) game->win_cells[i] = win[i];
    game->hints = (snap->flags & 1u) != 0u ? 1u : 0u;
    game->hint = DEN_UI_CONNECT4_NONE;
    game->last = DEN_UI_CONNECT4_NONE;
    game->motion = 0u;
    game->rng.state = c4_get_le32(snap->rng_le);
    c4_normalize_cursor(game);
    c4_refresh(game);
    return 1u;
}
/* --- drawing -------------------------------------------------------------- */
static uint8_t c4_center(uint32_t cell, int32_t *cx, int32_t *cy)
{
    uint32_t row = 0u, col = cell;
    if (cell >= DEN_UI_CONNECT4_CELLS) return 0u;
    while (col >= DEN_UI_CONNECT4_COLS) {
        col -= DEN_UI_CONNECT4_COLS;
        row++;
    }
    *cx = (int32_t)(C4_X0 + col * DEN_UI_CONNECT4_CELL_PX +
                    (DEN_UI_CONNECT4_CELL_PX >> 1));
    *cy = (int32_t)(C4_Y0 + row * DEN_UI_CONNECT4_CELL_PX +
                    (DEN_UI_CONNECT4_CELL_PX >> 1));
    return 1u;
}
static void c4_label(den_ui_frame *frame, int32_t x, int32_t y,
                     den_ui_style style, const char *label, den_ui_role role)
{ int32_t width = (int32_t)den_ui_type_width(style, label);
  (void)den_ui_type_draw(frame, style, (uint16_t)(x - (width >> 1)), (int16_t)y, label, role); }
static den_rgb565 c4_disc_colour(const den_ui_frame *frame, uint8_t side)
{ return (side == 1u) ? frame->palette->rgb[DEN_UI_ACCENT] : frame->palette->rgb[DEN_UI_INK]; }
static void c4_draw_disc(den_ui_frame *frame, uint32_t cell, uint8_t side)
{ int32_t cx, cy; if (c4_center(cell, &cx, &cy) == 0u) return;
  den_ui_art_disc(frame, cx, cy, 10, -1, 11, c4_disc_colour(frame, side)); }
static void c4_draw_empty(den_ui_frame *frame, uint32_t cell)
{ int32_t cx, cy; if (c4_center(cell, &cx, &cy) == 0u) return;
  den_ui_art_ring(frame, cx, cy, 81, 64, frame->palette->rgb[DEN_UI_HAIRLINE_ROLE]); }
static void c4_draw_win_ring(den_ui_frame *frame, uint32_t cell, uint8_t side)
{ int32_t cx, cy; den_ui_role role = (side == 1u) ? DEN_UI_INK : DEN_UI_ACCENT;
  if (c4_center(cell, &cx, &cy) == 0u) return;
  den_ui_art_ring(frame, cx, cy, 144, 121, frame->palette->rgb[role]); }
den_err den_ui_connect4_draw(den_ui_frame *frame,
                             const den_ui_connect4 *game)
{
    den_ui_rect full;
    uint32_t r, c, i;
    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL || frame->palette == NULL) return DEN_ERR_STATE;
    full.x = 0u; full.y = 0u; full.w = DEN_FB_W; full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Connect Four", game->status_text,
                              DEN_UI_ROOM_QUIET);
    /* The outer rules use the last pixel, keeping the visible board exactly
     * 182x156 rather than adding an extra right or bottom row. */
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)C4_X0, C4_Y0,
                                  DEN_UI_CONNECT4_BOARD_W,
                                  DEN_UI_CONNECT4_BOARD_H,
                                  frame->palette->rgb[DEN_UI_GROUND]);
    for (c = 0u; c <= DEN_UI_CONNECT4_COLS; c++) {
        uint32_t x = (c == DEN_UI_CONNECT4_COLS)
                         ? C4_X0 + DEN_UI_CONNECT4_BOARD_W - 1u
                         : C4_X0 + c * DEN_UI_CONNECT4_CELL_PX;
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)x, C4_Y0, 1u,
                                      DEN_UI_CONNECT4_BOARD_H,
                                      frame->palette->rgb[DEN_UI_HAIRLINE_ROLE]);
    }
    for (r = 0u; r <= DEN_UI_CONNECT4_ROWS; r++) {
        uint32_t y = (r == DEN_UI_CONNECT4_ROWS)
                         ? C4_Y0 + DEN_UI_CONNECT4_BOARD_H - 1u
                         : C4_Y0 + r * DEN_UI_CONNECT4_CELL_PX;
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)C4_X0, (uint16_t)y,
                                      DEN_UI_CONNECT4_BOARD_W, 1u,
                                      frame->palette->rgb[DEN_UI_HAIRLINE_ROLE]);
    }
    for (r = 0u; r < DEN_UI_CONNECT4_ROWS; r++) {
        for (c = 0u; c < DEN_UI_CONNECT4_COLS; c++) {
            uint32_t cell = c4_index(r, c);
            if (game->cells[cell] == 0u) c4_draw_empty(frame, cell);
            else c4_draw_disc(frame, cell, game->cells[cell]);
        }
    }
    /* The floating preview is above the board, not in its top row. */
    if (game->result == 0u && game->cursor < DEN_UI_CONNECT4_COLS &&
        c4_column_open(game->cells, game->cursor) != 0u) {
        int32_t cx = (int32_t)(C4_X0 + (uint32_t)game->cursor *
                               DEN_UI_CONNECT4_CELL_PX +
                               (DEN_UI_CONNECT4_CELL_PX >> 1));
        den_rgb565 colour = c4_disc_colour(frame, game->turn);
        den_ui_art_disc(frame, cx, C4_PREVIEW_Y, 8, -1, 9, colour);
        den_ui_art_ring(frame, cx, C4_PREVIEW_Y, 100, 81,
                        frame->palette->rgb[(game->turn == 1u)
                                            ? DEN_UI_INK : DEN_UI_ACCENT]);
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)cx, 50u, 1u, 6u,
                                      frame->palette->rgb[DEN_UI_HAIRLINE_ROLE]);
    }
    if (game->hints != 0u && game->hint < DEN_UI_CONNECT4_COLS &&
        c4_column_open(game->cells, game->hint) != 0u) {
        int32_t cx = (int32_t)(C4_X0 + (uint32_t)game->hint *
                               DEN_UI_CONNECT4_CELL_PX +
                               (DEN_UI_CONNECT4_CELL_PX >> 1));
        den_ui_art_ring(frame, cx, 220, 16, 9,
                        frame->palette->rgb[DEN_UI_ACCENT]);
    }
    for (i = 0u; i < 4u; i++) {
        uint8_t cell = game->win_cells[i];
        if (cell < DEN_UI_CONNECT4_CELLS && game->cells[cell] != 0u)
            c4_draw_win_ring(frame, cell, game->cells[cell]);
    }
    c4_label(frame, DEN_FB_W >> 1, C4_FOOTER_Y, DEN_UI_META,
             (game->result != 0u) ? "Play deals again · Hold Centre: options"
                                  : "Wheel column · Centre drop · Hold Centre: options",
             DEN_UI_MUTED);
    return DEN_OK;
}
