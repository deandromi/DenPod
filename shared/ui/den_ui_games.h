/* den_ui_games.h — shared Games list and helpers (§4.1).
 * Root -> Games -> game is depth three. Options are an overlay.
 * Row values borrow text from the game state or static labels.
 *
 * The helpers exist because games share them and may not divide:
 * the pinned compiler refuses a divide helper in a ui object (mk/ui.mk,
 * §13.9), so the pseudo-random generator is a xorshift and decimal text is
 * counted out by subtraction. No floating point either, for the same reason.
 */
#ifndef DEN_UI_GAMES_H_INCLUDED
#define DEN_UI_GAMES_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_type.h"

#define DEN_UI_GAMES_COUNT 12u
#define DEN_UI_EXTRAS_ROWS 15u

/* The §4.1 pair, in the order the document names them, then the click-wheel
 * games the product grew. */
typedef enum den_ui_game_id
{
    DEN_UI_GAME_2048 = 0,
    DEN_UI_GAME_SUDOKU,
    DEN_UI_GAME_NEEDLE,
    DEN_UI_GAME_CHESS,
    DEN_UI_GAME_TIMELINE,
    DEN_UI_GAME_SOLITAIRE,
    DEN_UI_GAME_MINESWEEPER,
    DEN_UI_GAME_OTHELLO,
    DEN_UI_GAME_SNAKE,
    DEN_UI_GAME_CONNECT4,
    DEN_UI_GAME_TETRIS,
    DEN_UI_GAME_MEMORY
} den_ui_game_id;

typedef struct den_ui_games
{
    uint8_t selected;              /* den_ui_game_id, clamped to the count */
    const char *values[DEN_UI_GAMES_COUNT]; /* each game's own text, or NULL */
} den_ui_games;

/* A xorshift32 generator: the whole state is the last output, so a game
 * carries four bytes and a seed is all a restart needs. Seed 0 is remapped,
 * because zero is the one state a xorshift never leaves. */
typedef struct den_ui_game_rng
{
    uint32_t state;
} den_ui_game_rng;

void den_ui_game_rng_seed(den_ui_game_rng *rng, uint32_t seed);
uint32_t den_ui_game_rng_next(den_ui_game_rng *rng);

/* Write `value` in decimal into buf (at most size bytes including the
 * terminator), counted by subtraction — no divide. A size too small for the
 * number writes nothing but the terminator rather than a cut-off number:
 * a wrong score shown whole is worse than an empty one, and every caller
 * here sizes its buffer for the largest value it can hold. */
void den_ui_games_fmt_u32(char *buf, uint32_t size, uint32_t value);

/* Append a literal to buf at *len without ever writing past size; *len stays
 * the string's length and the result stays terminated. Lets a screen build
 * one status line out of literals and a formatted number without sprintf,
 * whose integer conversions would pull the divide helper this lane refuses. */
void den_ui_games_append(char *buf, uint32_t size, uint32_t *len,
                         const char *text);

void den_ui_games_init(den_ui_games *games);
void den_ui_games_move(den_ui_games *games, int32_t delta);

/* The selected game, clamped: a selected byte past the table reads as the
 * last game rather than off the end of it. */
den_ui_game_id den_ui_games_selected(const den_ui_games *games);
/* Draw the Games list into `frame`. */
den_err den_ui_games_draw(den_ui_frame *frame, const den_ui_games *games);

#endif /* DEN_UI_GAMES_H_INCLUDED */
