/* den_ui_connect4.h — Connect Four, wheel-controlled.
 *
 * The classic 7-column by 6-row board on the 320x240 panel. Cells are
 * row-major from the top (row * 7 + column), and every column obeys gravity.
 * The wheel visits only columns which still have an empty cell; Centre drops
 * at the cursor and Play toggles the best-column hint, or deals again after
 * a result. Player 1 is the accent disc, Player 2 (and the AI) is deep ink.
 *
 * Opponent 0 is pass-and-play, 1 Easy (win, block, then a seeded random
 * column), 2 Medium (2-ply integer window evaluation), and 3 Hard (4-ply
 * integer alpha-beta with center-first ordering). The AI is Player 2 and
 * answers immediately. All search state is fixed-size and on the stack: no
 * floating point, division, heap, or recursion is used.
 */
#ifndef DEN_UI_CONNECT4_H_INCLUDED
#define DEN_UI_CONNECT4_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_CONNECT4_COLS 7u
#define DEN_UI_CONNECT4_ROWS 6u
#define DEN_UI_CONNECT4_CELLS (DEN_UI_CONNECT4_COLS * DEN_UI_CONNECT4_ROWS)
#define DEN_UI_CONNECT4_CELL_PX 26u
#define DEN_UI_CONNECT4_BOARD_W (DEN_UI_CONNECT4_COLS * DEN_UI_CONNECT4_CELL_PX)
#define DEN_UI_CONNECT4_BOARD_H (DEN_UI_CONNECT4_ROWS * DEN_UI_CONNECT4_CELL_PX)
#define DEN_UI_CONNECT4_NONE 0xFFu

typedef enum den_ui_connect4_opponent
{
    DEN_UI_CONNECT4_TWO_PLAYER = 0,
    DEN_UI_CONNECT4_EASY,
    DEN_UI_CONNECT4_MEDIUM,
    DEN_UI_CONNECT4_HARD
} den_ui_connect4_opponent;

typedef enum den_ui_connect4_result
{
    DEN_UI_CONNECT4_PLAYING = 0,
    DEN_UI_CONNECT4_P1_WIN = 1,
    DEN_UI_CONNECT4_P2_WIN = 2,
    DEN_UI_CONNECT4_DRAW = 3
} den_ui_connect4_result;

typedef struct den_ui_connect4
{
    uint8_t cells[DEN_UI_CONNECT4_CELLS]; /* 0 empty, 1 Player 1, 2 Player 2 */
    uint8_t turn;      /* 1 or 2; the side which would move next */
    uint8_t cursor;    /* actual column, 0..6, never intentionally full */
    uint8_t opponent;  /* den_ui_connect4_opponent */
    uint8_t result;    /* den_ui_connect4_result */
    uint8_t moves;     /* occupied cells, 0..42 */
    uint8_t win_cells[4]; /* DEN_UI_CONNECT4_NONE when there is no win */
    uint8_t hints;     /* show the best-column marker */
    uint8_t hint;      /* hinted column, or DEN_UI_CONNECT4_NONE */
    uint8_t last;      /* last dropped cell, or DEN_UI_CONNECT4_NONE */
    uint8_t still;
    uint8_t motion;
    den_ui_game_rng rng;
    char status_text[20]; /* Games list row and header meta */
} den_ui_connect4;

/* Fixed-size little-endian snapshot: 59 bytes, under the 96-byte budget.
 * Every field is a byte or byte array, so there is no host padding or endian
 * dependency. flags bit 0 stores hints; rng_le is the xorshift32 state. */
typedef struct den_ui_connect4_snapshot
{
    uint8_t magic[2];     /* 'C', '4' */
    uint8_t version;      /* 1 */
    uint8_t cells[DEN_UI_CONNECT4_CELLS];
    uint8_t turn;
    uint8_t cursor;
    uint8_t opponent;
    uint8_t result;
    uint8_t moves;
    uint8_t win_cells[4];
    uint8_t flags;        /* bit 0: hints */
    uint8_t rng_le[4];
} den_ui_connect4_snapshot;

/* Start a session (two-player, hints on), or deal again while keeping the
 * session options. new_game recentres the cursor and clears the board. */
void den_ui_connect4_init(den_ui_connect4 *game, uint32_t seed);
void den_ui_connect4_new_game(den_ui_connect4 *game, uint32_t seed);

/* Set the opponent option. If it is Player 2's turn under an AI option, the
 * AI moves at once. Returns 1 for an option in range, 0 otherwise. */
uint8_t den_ui_connect4_set_opponent(den_ui_connect4 *game, uint8_t opponent);

/* Move across non-full columns, wrapped and clamped to one traverse. */
void den_ui_connect4_wheel(den_ui_connect4 *game, int32_t delta);

/* Drop at the selected column; an AI Player 2 answers immediately when the
 * game continues. A finished game ignores Centre (Play deals again). */
void den_ui_connect4_press_center(den_ui_connect4 *game);

/* Toggle the subtle best-column hint, or deal a new game when finished. */
void den_ui_connect4_press_play(den_ui_connect4 *game);

/* 1 when result is a win or draw, 0 while playing (and for NULL). */
uint8_t den_ui_connect4_is_over(const den_ui_connect4 *game);

/* The Games list row text: Your turn/Won/Lost/Draw for AI games, and the
 * player/result labels for pass-and-play. NULL returns an empty string. */
const char *den_ui_connect4_status(const den_ui_connect4 *game);

/* Serialise the game into snap. Returns 1 when written, 0 for NULL. */
uint8_t den_ui_connect4_export(const den_ui_connect4 *game,
                               den_ui_connect4_snapshot *snap);

/* Restore with full structural validation: magic/version, cell values,
 * gravity in every column, move count, turn/cursor/opponent/result bounds,
 * terminal consistency, and winning-cell geometry. Invalid input returns 0
 * and leaves game untouched; derived hint/status/cursor state is refreshed.
 * On success 1 is returned. */
uint8_t den_ui_connect4_restore(den_ui_connect4 *game,
                                const den_ui_connect4_snapshot *snap);

/* Draw the centered 182x156 board, preview disc, hint, and win rings. */
den_err den_ui_connect4_draw(den_ui_frame *frame,
                             const den_ui_connect4 *game);

#endif /* DEN_UI_CONNECT4_H_INCLUDED */
