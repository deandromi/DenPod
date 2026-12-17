#ifndef DEN_UI_CHESS_H
#define DEN_UI_CHESS_H
#include "den_ui_games.h"

/* a8 is zero. Piece types 1..6 are pawn, knight, bishop, rook, queen,
 * king. Bit 3 denotes Black. The position has no transient input state. */
typedef struct den_chess_position
{
    uint8_t board[64];
    uint8_t side, rights, ep, quiet, mode;
} den_chess_position;

typedef struct den_ui_chess
{
    den_chess_position pos;
    uint8_t cursor, from, promotion, result, check, hints, dirty;
    uint8_t scan, best_from, best_to, last_from, last_to;
    uint8_t captured, capture_square, mover;
    int32_t best;
    den_ui_game_rng rng;
} den_ui_chess;

void den_ui_chess_init(den_ui_chess *g);
void den_ui_chess_reset(den_ui_chess *g);
int den_ui_chess_restore(den_ui_chess *g, const den_chess_position *p);
int den_ui_chess_legal(const den_chess_position *p, int from, int to);
void den_ui_chess_step(den_ui_chess *g, int dx, int dy);
void den_ui_chess_choose(den_ui_chess *g);
int den_ui_chess_tick(den_ui_chess *g);
den_err den_ui_chess_draw(den_ui_frame *frame, const den_ui_chess *g);
#endif
