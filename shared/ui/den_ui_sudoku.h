/* den_ui_sudoku.h — Sudoku (§4.1's second named game), wheel-controlled.
 *
 * The wheel moves the cursor one cell at a time through the grid in reading
 * order (anticlockwise steps back, wrapping at both ends), so every cell is
 * reachable by turning and no second control is borrowed from the music:
 * Prev/Next keep meaning previous/next track even here (§4.6, and the
 * firmware fires them on every screen). Centre on a cell that is not a
 * given opens the entry: the wheel then cycles the digit 1-9 and blank,
 * Centre writes it, and Menu — which would otherwise leave the game —
 * cancels the entry first. Given cells can never be edited.
 *
 * A digit that duplicates one already in its row, column or box is drawn in
 * the accent, so a mistake is visible where it was made rather than only at
 * the end. The puzzle is solved when every cell is filled with no duplicate
 * anywhere, which is checked arithmetically, not against a stored answer.
 *
 * The four puzzles are embedded strings, each verified to have exactly one
 * solution (the host suite recounts): generating and proving a puzzle on
 * the device would spend its start-up seconds on backtracking for no gain
 * to the person holding it. A seed chooses among them.
 */
#ifndef DEN_UI_SUDOKU_H_INCLUDED
#define DEN_UI_SUDOKU_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"

#define DEN_UI_SUDOKU_SIDE 9u
#define DEN_UI_SUDOKU_CELLS 81u
#define DEN_UI_SUDOKU_PUZZLES 4u

typedef struct den_ui_sudoku
{
    uint8_t entries[DEN_UI_SUDOKU_CELLS]; /* digit per cell, 0 is blank */
    uint8_t givens[DEN_UI_SUDOKU_CELLS];  /* 1 where the puzzle printed it */
    uint8_t still;
    uint8_t hide_conflicts;
    uint8_t writing;
    uint8_t motion;
    uint8_t cursor;                       /* 0..80, reading order */
    uint8_t editing;                      /* Centre has opened an entry */
    uint8_t edit_value;                   /* the staged digit, 0..9 */
    uint8_t solved;
    uint8_t puzzle;                       /* index into the embedded table */
    uint8_t in_progress;                  /* entries != givens || cursor || solved */
    char value_text[16];                  /* "Puzzle 2" or "Continue" */
} den_ui_sudoku;

/* Start the puzzle `seed` chooses, cursor on the first cell. */
void den_ui_sudoku_init(den_ui_sudoku *game, uint32_t seed);
void den_ui_sudoku_new_game(den_ui_sudoku *game, uint32_t seed);

/* Restore a saved puzzle and its entries. `puzzle` must index the embedded
 * table, `cursor` must be a cell and every entry 0..9 with printed givens
 * unchanged; an invalid snapshot is refused (0) and leaves the game untouched.
 * An open edit is always closed on restore, solved is recomputed by the rules,
 * and the Games list value becomes "Continue" when progress exists. */
uint8_t den_ui_sudoku_restore(den_ui_sudoku *game, uint8_t puzzle,
                              const uint8_t entries[DEN_UI_SUDOKU_CELLS],
                              uint8_t cursor, uint8_t solved);

/* The wheel: in browse mode it moves the cursor (reading order, wrapping);
 * while an entry is open it cycles the staged digit through blank, 1..9.
 * Steps are clamped to one full traverse, which is more than any single
 * turn asks for. */
void den_ui_sudoku_wheel(den_ui_sudoku *game, int32_t delta);

/* Centre: open an entry on the cursor cell (unless it is a given), or write
 * the staged digit and close it. Writes exactly what is staged, conflicts
 * and all — the screen shows them; it does not refuse them. */
void den_ui_sudoku_press_center(den_ui_sudoku *game);

/* Abandon the open entry without writing it. Returns 1 when an entry was
 * open (the router then keeps Menu from also leaving the game). */
uint8_t den_ui_sudoku_cancel_edit(den_ui_sudoku *game);

/* 1 when cell `index` holds a digit that another cell in its row, column or
 * box also holds. Blank cells and cells past the grid conflict with
 * nothing. */
uint8_t den_ui_sudoku_conflict(const den_ui_sudoku *game, uint32_t index);

/* 1 when every cell is filled and nothing conflicts. */
uint8_t den_ui_sudoku_is_solved(const den_ui_sudoku *game);

/* Draw the grid into `frame`. */
den_err den_ui_sudoku_draw(den_ui_frame *frame, const den_ui_sudoku *game);

#endif /* DEN_UI_SUDOKU_H_INCLUDED */
