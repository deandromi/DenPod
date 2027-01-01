/* den_ui_othello.c — Othello: legal-move wheel, integer AI, scanline discs. */
#include "den_ui_othello.h"
#include "den_ui_albums.h"
#include "den_ui_art.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define OT_CELL 22u
#define OT_X0 72u
#define OT_Y0 40u
#define OT_FOOTER_Y 230u

typedef char ot_snapshot_fits[(sizeof(den_ui_othello_snapshot) <= 128u) ? 1 : -1];

static const int8_t ot_dirs[8][2] = {
    {-1, -1}, {-1, 0}, {-1, 1}, {0, -1}, {0, 1}, {1, -1}, {1, 0}, {1, 1}
};

/* Classic positional weights: corners worth most, the squares beside them
 * worst. Pure integer, the same table every evaluation uses. */
static const int8_t ot_weights[DEN_UI_OTHELLO_CELLS] = {
    100, -20,  10,   5,   5,  10, -20, 100,
    -20, -40,  -5,  -5,  -5,  -5, -40, -20,
     10,  -5,  15,   3,   3,  15,  -5,  10,
      5,  -5,   3,   3,   3,   3,  -5,   5,
      5,  -5,   3,   3,   3,   3,  -5,   5,
     10,  -5,  15,   3,   3,  15,  -5,  10,
    -20, -40,  -5,  -5,  -5,  -5, -40, -20,
    100, -20,  10,   5,   5,  10, -20, 100
};

static const char *const ot_opponent_names[4] = {
    "2 Players", "Easy", "Medium", "Hard"
};

static uint32_t other_side(uint32_t side)
{
    return (side == 1u) ? 2u : 1u;
}

/* Opponent discs that a move at `cell` would flip along (dr, dc); 0 when
 * the run is not bracketed by a friendly disc. */
static uint32_t flips_in_dir(const uint8_t *board, uint32_t cell, uint32_t side,
                             int32_t dr, int32_t dc)
{
    int32_t nr = (int32_t)(cell >> 3) + dr;
    int32_t nc = (int32_t)(cell & 7u) + dc;
    uint32_t opp = other_side(side);
    uint32_t count = 0u;
    while (nr >= 0 && nr < (int32_t)DEN_UI_OTHELLO_SIDE &&
           nc >= 0 && nc < (int32_t)DEN_UI_OTHELLO_SIDE) {
        uint32_t idx = ((uint32_t)nr << 3) | (uint32_t)nc;
        uint8_t v = board[idx];
        if (v == (uint8_t)opp) {
            count++;
        } else if (v == (uint8_t)side) {
            return (count > 0u) ? count : 0u;
        } else {
            return 0u;
        }
        nr += dr;
        nc += dc;
    }
    return 0u;
}

/* All legal moves for `side`, written to `out` when it is not NULL. */
static uint32_t legal_moves(const uint8_t *board, uint32_t side, uint8_t *out)
{
    uint32_t count = 0u, i, d;
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) {
        if (board[i] != 0u) continue;
        for (d = 0u; d < 8u; d++) {
            if (flips_in_dir(board, i, side, ot_dirs[d][0], ot_dirs[d][1]) > 0u) {
                if (out != NULL) out[count] = (uint8_t)i;
                count++;
                break;
            }
        }
    }
    return count;
}

uint32_t den_ui_othello_legal_count(const den_ui_othello *game)
{
    if (game == NULL) return 0u;
    return legal_moves(game->board, game->turn, NULL);
}

/* Place at `cell`, flipping every bracketed run. Returns the flip count. */
static uint32_t apply_move(uint8_t *board, uint32_t cell, uint32_t side)
{
    uint32_t total = 0u, d;
    for (d = 0u; d < 8u; d++) {
        int32_t dr = ot_dirs[d][0], dc = ot_dirs[d][1];
        uint32_t n = flips_in_dir(board, cell, side, dr, dc);
        uint32_t k;
        int32_t nr, nc;
        if (n == 0u) continue;
        nr = (int32_t)(cell >> 3) + dr;
        nc = (int32_t)(cell & 7u) + dc;
        for (k = 0u; k < n; k++) {
            board[((uint32_t)nr << 3) | (uint32_t)nc] = (uint8_t)side;
            nr += dr;
            nc += dc;
        }
        total += n;
    }
    board[cell] = (uint8_t)side;
    return total;
}

/* Positional difference plus mobility, from `side`'s point of view. */
static int32_t evaluate(const uint8_t *board, uint32_t side)
{
    uint32_t opp = other_side(side);
    int32_t score = 0;
    uint32_t i, my, op;
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) {
        if (board[i] == (uint8_t)side) score += ot_weights[i];
        else if (board[i] == (uint8_t)opp) score -= ot_weights[i];
    }
    my = legal_moves(board, side, NULL);
    op = legal_moves(board, opp, NULL);
    score += (int32_t)(my * 4u) - (int32_t)(op * 4u);
    return score;
}

static void count_discs(const den_ui_othello *g, uint32_t *black, uint32_t *white)
{
    uint32_t i, b = 0u, w = 0u;
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) {
        if (g->board[i] == 1u) b++;
        else if (g->board[i] == 2u) w++;
    }
    *black = b;
    *white = w;
}

static void refresh_texts(den_ui_othello *g)
{
    char num[12];
    uint32_t len = 0u, black, white, d;
    count_discs(g, &black, &white);
    g->score_text[0] = '\0';
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, "Black ");
    den_ui_games_fmt_u32(num, sizeof(num), black);
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, num);
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, "  White ");
    den_ui_games_fmt_u32(num, sizeof(num), white);
    den_ui_games_append(g->score_text, sizeof(g->score_text), &len, num);
    len = 0u;
    g->status_text[0] = '\0';
    if (g->over != 0u) {
        if (g->winner == 1u) {
            den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Black wins");
        } else if (g->winner == 2u) {
            den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "White wins");
        } else {
            den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Draw");
        }
    } else if (g->last != 0xFFu) {
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len, "Continue");
    } else {
        d = (g->opponent <= 3u) ? g->opponent : 0u;
        den_ui_games_append(g->status_text, sizeof(g->status_text), &len,
                            ot_opponent_names[d]);
    }
}

/* The hint: the best immediate move by the medium evaluation, for the human
 * side only. */
static void update_hint(den_ui_othello *g)
{
    uint8_t moves[DEN_UI_OTHELLO_CELLS];
    uint32_t n, i, best_i = 0u, k;
    int32_t best = -1000000;
    g->hint = 0xFFu;
    if (g->hints == 0u || g->over != 0u) return;
    if (g->opponent != 0u && g->turn == 2u) return;
    n = legal_moves(g->board, g->turn, moves);
    if (n == 0u) return;
    for (i = 0u; i < n; i++) {
        uint8_t b[DEN_UI_OTHELLO_CELLS];
        int32_t s;
        for (k = 0u; k < DEN_UI_OTHELLO_CELLS; k++) b[k] = g->board[k];
        apply_move(b, moves[i], g->turn);
        s = evaluate(b, g->turn);
        if (s > best) { best = s; best_i = i; }
    }
    g->hint = moves[best_i];
}

/* After a move: hand the turn over, auto-pass a side with no move, and end
 * the game when neither side can play. */
static void resolve_turn(den_ui_othello *g)
{
    g->turn = (uint8_t)other_side(g->turn);
    g->passes = 0u;
    for (;;) {
        uint32_t other;
        if (legal_moves(g->board, g->turn, NULL) > 0u) break;
        other = other_side(g->turn);
        if (legal_moves(g->board, other, NULL) == 0u) {
            uint32_t black, white;
            g->over = 1u;
            count_discs(g, &black, &white);
            g->winner = (black > white) ? 1u : (white > black) ? 2u : 0u;
            break;
        }
        g->turn = (uint8_t)other;
        g->passes++;
        if (g->passes > 2u) break; /* unreachable safety */
    }
    g->cursor = 0u;
    update_hint(g);
    refresh_texts(g);
}

/* Recompute the derived state for a restored position, keeping its turn. */
static void rederive(den_ui_othello *g)
{
    uint32_t n = legal_moves(g->board, g->turn, NULL);
    g->over = 0u;
    g->winner = 0xFFu;
    g->passes = 0u;
    if (n == 0u) {
        uint32_t other = other_side(g->turn);
        if (legal_moves(g->board, other, NULL) == 0u) {
            uint32_t black, white;
            g->over = 1u;
            count_discs(g, &black, &white);
            g->winner = (black > white) ? 1u : (white > black) ? 2u : 0u;
        } else {
            g->turn = (uint8_t)other;
            g->passes = 1u;
        }
    }
    if (g->cursor >= legal_moves(g->board, g->turn, NULL)) g->cursor = 0u;
    update_hint(g);
    refresh_texts(g);
}

/* --- the AI ----------------------------------------------------------------- */

static uint32_t ai_pick(den_ui_othello *g, uint32_t side)
{
    uint8_t moves[DEN_UI_OTHELLO_CELLS];
    uint32_t n = legal_moves(g->board, side, moves);
    uint32_t i, best_i = 0u, k;
    if (n == 0u) return 0xFFu;
    if (g->opponent == (uint8_t)DEN_UI_OTHELLO_EASY) {
        uint32_t r = den_ui_game_rng_next(&g->rng) & 63u, t;
        for (t = 0u; t < 32u && r >= n; t++)
            r = den_ui_game_rng_next(&g->rng) & 63u;
        if (r >= n) r = 0u;
        return moves[r];
    }
    if (g->opponent == (uint8_t)DEN_UI_OTHELLO_MEDIUM) {
        int32_t best = -1000000;
        for (i = 0u; i < n; i++) {
            uint8_t b[DEN_UI_OTHELLO_CELLS];
            int32_t s;
            for (k = 0u; k < DEN_UI_OTHELLO_CELLS; k++) b[k] = g->board[k];
            apply_move(b, moves[i], side);
            s = evaluate(b, side);
            if (s > best) { best = s; best_i = i; }
        }
        return moves[best_i];
    }
    /* Hard: 2-ply alpha-beta. We maximise, the opponent minimises; ties
     * keep the first best move, so the pick is deterministic. */
    {
        uint32_t opp = other_side(side);
        int32_t best = -1000000, alpha = -1000000;
        for (i = 0u; i < n; i++) {
            uint8_t b[DEN_UI_OTHELLO_CELLS];
            uint8_t replies[DEN_UI_OTHELLO_CELLS];
            uint32_t rn, j;
            int32_t worst = 1000000;
            for (k = 0u; k < DEN_UI_OTHELLO_CELLS; k++) b[k] = g->board[k];
            apply_move(b, moves[i], side);
            rn = legal_moves(b, opp, replies);
            if (rn == 0u) {
                worst = evaluate(b, side);
            } else {
                for (j = 0u; j < rn; j++) {
                    uint8_t b2[DEN_UI_OTHELLO_CELLS];
                    int32_t s;
                    for (k = 0u; k < DEN_UI_OTHELLO_CELLS; k++) b2[k] = b[k];
                    apply_move(b2, replies[j], opp);
                    s = evaluate(b2, side);
                    if (s < worst) worst = s;
                    if (worst <= alpha) break;
                }
            }
            if (worst > best) { best = worst; best_i = i; }
            if (best > alpha) alpha = best;
        }
        return moves[best_i];
    }
}

static void ai_turn(den_ui_othello *g)
{
    uint32_t cell;
    if (g->over != 0u || g->opponent == 0u || g->turn != 2u) return;
    cell = ai_pick(g, 2u);
    if (cell == 0xFFu) return;
    apply_move(g->board, cell, 2u);
    g->last = (uint8_t)cell;
    resolve_turn(g);
}

/* --- input and lifecycle ------------------------------------------------------ */

void den_ui_othello_new_game(den_ui_othello *game, uint32_t seed)
{
    uint32_t i;
    if (game == NULL) return;
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) game->board[i] = 0u;
    game->board[27] = 2u; game->board[28] = 1u;
    game->board[35] = 1u; game->board[36] = 2u;
    game->turn = 1u;
    game->over = 0u; game->winner = 0xFFu;
    game->last = 0xFFu; game->passes = 0u; game->cursor = 0u;
    game->motion = 0u;
    den_ui_game_rng_seed(&game->rng, seed);
    update_hint(game);
    refresh_texts(game);
}

void den_ui_othello_init(den_ui_othello *game, uint32_t seed)
{
    if (game == NULL) return;
    game->still = 0u;
    game->opponent = (uint8_t)DEN_UI_OTHELLO_TWO_PLAYER;
    game->hints = 1u;
    den_ui_othello_new_game(game, seed);
}

uint8_t den_ui_othello_set_opponent(den_ui_othello *game, uint8_t opponent)
{
    if (game == NULL || opponent > (uint8_t)DEN_UI_OTHELLO_HARD) return 0u;
    game->opponent = opponent;
    update_hint(game);
    refresh_texts(game);
    ai_turn(game);
    return 1u;
}

void den_ui_othello_wheel(den_ui_othello *game, int32_t delta)
{
    uint8_t moves[DEN_UI_OTHELLO_CELLS];
    uint32_t n;
    int32_t limit, at;
    if (game == NULL || game->over != 0u) return;
    if (game->opponent != 0u && game->turn == 2u) return;
    n = legal_moves(game->board, game->turn, moves);
    if (n == 0u) return;
    limit = (int32_t)n - 1;
    if (delta > limit) delta = limit;
    if (delta < -limit) delta = -limit;
    at = (int32_t)game->cursor + delta;
    while (at >= (int32_t)n) at -= (int32_t)n;
    while (at < 0) at += (int32_t)n;
    if ((uint32_t)at != (uint32_t)game->cursor)
        game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    game->cursor = (uint8_t)at;
}

void den_ui_othello_press_center(den_ui_othello *game)
{
    uint8_t moves[DEN_UI_OTHELLO_CELLS];
    uint32_t n, cell;
    if (game == NULL || game->over != 0u) return;
    if (game->opponent != 0u && game->turn == 2u) return;
    n = legal_moves(game->board, game->turn, moves);
    if (n == 0u) return;
    if (game->cursor >= n) game->cursor = 0u;
    cell = moves[game->cursor];
    apply_move(game->board, cell, game->turn);
    game->last = (uint8_t)cell;
    game->motion = (game->still != 0u) ? 0u : DEN_UI_GAME_STEPS;
    resolve_turn(game);
    ai_turn(game);
}

void den_ui_othello_press_play(den_ui_othello *game)
{
    if (game == NULL) return;
    if (game->over != 0u) {
        den_ui_othello_new_game(game, den_ui_game_rng_next(&game->rng));
        return;
    }
    game->hints ^= 1u;
    update_hint(game);
    refresh_texts(game);
}

uint8_t den_ui_othello_is_over(const den_ui_othello *game)
{
    return (game != NULL && game->over != 0u) ? 1u : 0u;
}

const char *den_ui_othello_status(const den_ui_othello *game)
{
    return (game == NULL) ? "" : game->status_text;
}

/* --- snapshot ------------------------------------------------------------------ */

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

void den_ui_othello_export(const den_ui_othello *game, den_ui_othello_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return;
    for (i = 0u; i < (uint32_t)sizeof(*snap); i++) ((uint8_t *)snap)[i] = 0u;
    snap->magic[0] = (uint8_t)'O'; snap->magic[1] = (uint8_t)'T';
    snap->version = 1u;
    snap->turn = game->turn;
    snap->opponent = game->opponent;
    snap->flags = (game->hints != 0u) ? 1u : 0u;
    snap->cursor = game->cursor;
    snap->last = game->last;
    put_le32(snap->rng_le, game->rng.state);
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) snap->board[i] = game->board[i];
}

static uint8_t snapshot_valid(const den_ui_othello_snapshot *snap)
{
    uint32_t i, discs = 0u;
    if (snap->magic[0] != (uint8_t)'O' || snap->magic[1] != (uint8_t)'T') return 0u;
    if (snap->version != 1u || (snap->flags & 0xFEu) != 0u) return 0u;
    if (snap->turn != 1u && snap->turn != 2u) return 0u;
    if (snap->opponent > (uint8_t)DEN_UI_OTHELLO_HARD) return 0u;
    if (snap->cursor >= DEN_UI_OTHELLO_CELLS) return 0u;
    if (snap->last != 0xFFu && snap->last >= DEN_UI_OTHELLO_CELLS) return 0u;
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) {
        if (snap->board[i] > 2u) return 0u;
        if (snap->board[i] != 0u) discs++;
    }
    /* A reachable position always holds at least the four opening discs. */
    if (discs < 4u) return 0u;
    if (snap->last != 0xFFu && snap->board[snap->last] == 0u) return 0u;
    return 1u;
}

uint8_t den_ui_othello_restore(den_ui_othello *game, const den_ui_othello_snapshot *snap)
{
    uint32_t i;
    if (game == NULL || snap == NULL) return 0u;
    if (snapshot_valid(snap) == 0u) return 0u;
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) game->board[i] = snap->board[i];
    game->turn = snap->turn;
    game->opponent = snap->opponent;
    game->hints = (snap->flags & 1u) != 0u ? 1u : 0u;
    game->cursor = snap->cursor;
    game->last = snap->last;
    game->rng.state = get_le32(snap->rng_le);
    game->motion = 0u;
    rederive(game);
    return 1u;
}

/* --- drawing --------------------------------------------------------------------- */

static void ot_label(den_ui_frame *frame, int32_t x, int32_t y, den_ui_style style,
                     const char *label, den_ui_role role)
{
    int32_t width = (int32_t)den_ui_type_width(style, label);
    (void)den_ui_type_draw(frame, style, (uint16_t)(x - (width >> 1)),
                           (int16_t)y, label, role);
}

static void draw_disc(den_ui_frame *frame, uint32_t cell, uint8_t side)
{
    int32_t cx = (int32_t)(OT_X0 + (cell & 7u) * OT_CELL) + (int32_t)OT_CELL / 2;
    int32_t cy = (int32_t)(OT_Y0 + (cell >> 3) * OT_CELL) + (int32_t)OT_CELL / 2;
    den_rgb565 ink = frame->palette->rgb[DEN_UI_INK];
    if (side == 1u) {
        den_ui_art_disc(frame, cx, cy, 8, -1, 9, ink);
    } else {
        den_ui_art_disc(frame, cx, cy, 8, -1, 9, frame->palette->rgb[DEN_UI_GROUND]);
        den_ui_art_ring(frame, cx, cy, 64, 49, ink);
    }
}

den_err den_ui_othello_draw(den_ui_frame *frame, const den_ui_othello *game)
{
    den_ui_rect full;
    uint8_t moves[DEN_UI_OTHELLO_CELLS];
    uint32_t n, i, black, white;
    den_rgb565 felt = den_ui_rgb888_to_565(30u, 74u, 52u);
    den_rgb565 line = den_ui_rgb888_to_565(56u, 104u, 76u);
    if (frame == NULL || game == NULL) return DEN_ERR_ARGUMENT;
    if (frame->fb == NULL) return DEN_ERR_STATE;
    full.x = 0u; full.y = 0u; full.w = DEN_FB_W; full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, "Othello", game->status_text, DEN_UI_ROOM_QUIET);
    den_ui_frame_fill_clipped_rgb(frame, OT_X0, OT_Y0,
                                  DEN_UI_OTHELLO_SIDE * OT_CELL,
                                  DEN_UI_OTHELLO_SIDE * OT_CELL, felt);
    for (i = 0u; i <= DEN_UI_OTHELLO_SIDE; i++) {
        den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(OT_X0 + i * OT_CELL), OT_Y0,
                                      1u, DEN_UI_OTHELLO_SIDE * OT_CELL, line);
        den_ui_frame_fill_clipped_rgb(frame, OT_X0, (uint16_t)(OT_Y0 + i * OT_CELL),
                                      DEN_UI_OTHELLO_SIDE * OT_CELL, 1u, line);
    }
    n = legal_moves(game->board, game->turn, moves);
    for (i = 0u; i < DEN_UI_OTHELLO_CELLS; i++) {
        if (game->board[i] != 0u) draw_disc(frame, i, game->board[i]);
    }
    /* Legal-move dots; the cursor's dot grows and gains a focus frame. */
    for (i = 0u; i < n; i++) {
        uint32_t cell = moves[i];
        uint16_t x = (uint16_t)(OT_X0 + (cell & 7u) * OT_CELL);
        uint16_t y = (uint16_t)(OT_Y0 + (cell >> 3) * OT_CELL);
        uint32_t big = (i == game->cursor) ? 1u : 0u;
        den_ui_rect dot = {(uint16_t)(x + (OT_CELL >> 1) - (big ? 3u : 2u)),
                           (uint16_t)(y + (OT_CELL >> 1) - (big ? 3u : 2u)),
                           (big ? 6u : 4u), (big ? 6u : 4u)};
        (void)den_ui_fill(frame, dot, DEN_UI_ACCENT);
        if (big != 0u) {
            den_ui_rect edge = {x, y, OT_CELL, 2u};
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
            edge.y = (uint16_t)((uint32_t)y + OT_CELL - 2u);
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
            edge.y = y; edge.w = 2u; edge.h = OT_CELL;
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
            edge.x = (uint16_t)((uint32_t)x + OT_CELL - 2u);
            (void)den_ui_fill(frame, edge, DEN_UI_ACCENT);
        }
    }
    if (game->last != 0xFFu && game->last < DEN_UI_OTHELLO_CELLS) {
        int32_t cx = (int32_t)(OT_X0 + (game->last & 7u) * OT_CELL) + (int32_t)OT_CELL / 2;
        int32_t cy = (int32_t)(OT_Y0 + (game->last >> 3) * OT_CELL) + (int32_t)OT_CELL / 2;
        den_ui_art_ring(frame, cx, cy, 100, 81, frame->palette->rgb[DEN_UI_MUTED]);
    }
    if (game->hint != 0xFFu && game->hint < DEN_UI_OTHELLO_CELLS &&
        game->board[game->hint] == 0u) {
        int32_t cx = (int32_t)(OT_X0 + (game->hint & 7u) * OT_CELL) + (int32_t)OT_CELL / 2;
        int32_t cy = (int32_t)(OT_Y0 + (game->hint >> 3) * OT_CELL) + (int32_t)OT_CELL / 2;
        den_ui_art_ring(frame, cx, cy, 121, 100, frame->palette->rgb[DEN_UI_ACCENT]);
    }
    /* Side panels: the score and whose turn it is, then the controls. */
    count_discs(game, &black, &white);
    {
        char num[12];
        den_ui_games_fmt_u32(num, sizeof(num), black);
        ot_label(frame, 36, 88, DEN_UI_META, "Black",
                 (game->turn == 1u && game->over == 0u) ? DEN_UI_ACCENT : DEN_UI_MUTED);
        ot_label(frame, 36, 112, DEN_UI_TRACK, num, DEN_UI_INK);
        den_ui_games_fmt_u32(num, sizeof(num), white);
        ot_label(frame, 36, 140, DEN_UI_META, "White",
                 (game->turn == 2u && game->over == 0u) ? DEN_UI_ACCENT : DEN_UI_MUTED);
        ot_label(frame, 36, 164, DEN_UI_TRACK, num, DEN_UI_INK);
        if (game->over == 0u) {
            den_ui_rect bar = {30u, (game->turn == 1u) ? 94u : 146u, 12u, 3u};
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }
    }
    ot_label(frame, 284, 88, DEN_UI_META, "Wheel", DEN_UI_MUTED);
    ot_label(frame, 284, 105, DEN_UI_INFO, "Move", DEN_UI_INK);
    ot_label(frame, 284, 129, DEN_UI_META, "Centre", DEN_UI_MUTED);
    ot_label(frame, 284, 146, DEN_UI_INFO,
             (game->over != 0u) ? "—" : "Place", DEN_UI_INK);
    ot_label(frame, 284, 170, DEN_UI_META, "Play", DEN_UI_MUTED);
    ot_label(frame, 284, 187, DEN_UI_INFO,
             (game->over != 0u) ? "Again" : (game->hints != 0u) ? "Hint on" : "Hint off",
             DEN_UI_INK);
    {
        const char *status;
        uint32_t w;
        if (game->over != 0u) {
            status = (game->winner == 1u) ? "Black wins · Hold Centre: options"
                   : (game->winner == 2u) ? "White wins · Hold Centre: options"
                   : "Draw · Hold Centre: options";
        } else if (game->passes != 0u) {
            status = (game->turn == 1u) ? "White passes · Hold Centre: options"
                                        : "Black passes · Hold Centre: options";
        } else {
            status = (game->turn == 1u) ? "Black to move · Hold Centre: options"
                                        : "White to move · Hold Centre: options";
        }
        w = den_ui_type_width(DEN_UI_META, status);
        (void)den_ui_type_draw(frame, DEN_UI_META,
                               (w < DEN_FB_W) ? (uint16_t)((DEN_FB_W - w) >> 1)
                                              : DEN_UI_MARGIN,
                               OT_FOOTER_Y, status, DEN_UI_MUTED);
    }
    return DEN_OK;
}
