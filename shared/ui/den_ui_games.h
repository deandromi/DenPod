/* den_ui_games.h — the Games list (§4.1's named pair: 2048 and sudoku), and
 * the small helpers both games share.
 *
 * §4.1: "Games join this list when they exist; the first two will be 2048 and
 * sudoku." This screen is the join: root -> Games -> the game, depth three of
 * §4.2's four. The list owns only its selection; the value beside each row
 * (2048's "Best N", Sudoku's "Puzzle N" or "Continue" when in progress) is
 * text the game state itself maintains in a buffer it owns, and this screen
 * points at it — one copy of each number, so the list and the game cannot
 * disagree (§3.1.2).
 *
 * The helpers exist because both games need them and neither may divide:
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

#define DEN_UI_GAMES_COUNT 2u

/* The §4.1 pair, in the order the document names them. */
typedef enum den_ui_game_id
{
    DEN_UI_GAME_2048 = 0,
    DEN_UI_GAME_SUDOKU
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
