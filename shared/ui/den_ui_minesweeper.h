/* den_ui_minesweeper.h — Minesweeper (§4.1's logic game), wheel-controlled.
 *
 * Three difficulties live in the `difficulty` option (the router's overlay
 * calls den_ui_minesweeper_set_difficulty): Easy 8x8 with 10 mines, Medium
 * 10x8 with 16, Hard 12x8 with 24 — every cell 20 px, crisp on the 320x240
 * panel. The wheel walks the cells in reading order, wrapping at both ends.
 * Centre reveals the cursor cell, or chords a revealed number whose adjacent
 * flags match it; Play toggles a flag. Menu is the router's.
 *
 * The first reveal is always safe: mines are placed only after it, never on
 * the first cell or its 3x3 neighbourhood, and adjacent counts are computed
 * once at placement. Zero-adjacent cells open with an iterative flood fill
 * over a fixed on-stack queue (a queued bit in the cell byte bounds it) — no
 * recursion, no heap. Revealing a mine loses and shows every mine; revealing
 * every safe cell wins.
 *
 * A cell byte is bit 0 mine, bit 1 revealed, bit 2 flagged, bit 3 queued
 * (flood-fill scratch, always clear outside it), bits 4-7 the adjacent mine
 * count. No float and no divide: rows and columns come from counted
 * subtraction, mine picks reject against a mask, and counters format with
 * den_ui_games_fmt_u32.
 */
#ifndef DEN_UI_MINESWEEPER_H_INCLUDED
#define DEN_UI_MINESWEEPER_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_MINES_ROWS 8u
#define DEN_UI_MINES_COLS_MAX 12u
#define DEN_UI_MINES_CELLS_MAX (DEN_UI_MINES_COLS_MAX * DEN_UI_MINES_ROWS)
#define DEN_UI_MINES_DIFFICULTIES 3u

#define DEN_UI_MINES_MINE 0x01u
#define DEN_UI_MINES_REVEALED 0x02u
#define DEN_UI_MINES_FLAG 0x04u
#define DEN_UI_MINES_QUEUED 0x08u
#define DEN_UI_MINES_ADJ_SHIFT 4u

typedef enum den_ui_mines_difficulty
{
    DEN_UI_MINES_EASY = 0,   /* 8x8, 10 mines */
    DEN_UI_MINES_MEDIUM,     /* 10x8, 16 mines */
    DEN_UI_MINES_HARD        /* 12x8, 24 mines */
} den_ui_mines_difficulty;

typedef struct den_ui_minesweeper
{
    uint8_t cell[DEN_UI_MINES_CELLS_MAX];
    uint8_t cols;       /* 8, 10 or 12, from the difficulty */
    uint8_t mines;      /* 10, 16 or 24, from the difficulty */
    uint8_t difficulty; /* den_ui_mines_difficulty */
    uint8_t started;    /* mines placed (after the first reveal) */
    uint8_t won;
    uint8_t lost;
    uint8_t cursor;     /* 0..cols*8-1, reading order */
    uint8_t first;      /* first-click cell, 0xFF before it */
    uint8_t boom;       /* detonated cell, 0xFF when not lost */
    uint8_t flags_used;
    uint16_t moves;
    uint8_t still;
    uint8_t motion;
    den_ui_game_rng rng;
    char status_text[12]; /* "Easy" / "Continue" / "Won" / "Lost" */
    char count_text[16];  /* "Mines 7", the remaining mine counter */
} den_ui_minesweeper;

/* Fixed-size little-endian snapshot, 111 bytes (budget 256). Multi-byte
 * values are explicit little-endian bytes, so any host reads it identically. */
typedef struct den_ui_minesweeper_snapshot
{
    uint8_t magic[2];     /* 'M', 'W' */
    uint8_t version;      /* 1 */
    uint8_t difficulty;
    uint8_t flags;        /* bit 0 started, bit 1 won, bit 2 lost */
    uint8_t cursor;
    uint8_t first;        /* 0xFF when no first click yet */
    uint8_t boom;         /* 0xFF when not lost */
    uint8_t flags_used;
    uint8_t moves_le[2];
    uint8_t rng_le[4];
    uint8_t cell[DEN_UI_MINES_CELLS_MAX];
} den_ui_minesweeper_snapshot;

/* Start a session on Easy and deal. new_game keeps the difficulty. */
void den_ui_minesweeper_init(den_ui_minesweeper *game, uint32_t seed);
void den_ui_minesweeper_new_game(den_ui_minesweeper *game, uint32_t seed);

/* Switch difficulty and deal a fresh board. Returns 1 when the difficulty
 * was in range (the board is restarted either way). */
uint8_t den_ui_minesweeper_set_difficulty(den_ui_minesweeper *game,
                                          uint8_t difficulty);

/* The wheel: move the cursor in reading order, clamped to one traverse and
 * wrapped at both ends. */
void den_ui_minesweeper_wheel(den_ui_minesweeper *game, int32_t delta);

/* Centre: reveal the cursor cell (placing mines first on the opening
 * click), chord a revealed number, or deal again on a finished board. */
void den_ui_minesweeper_press_center(den_ui_minesweeper *game);

/* Play: toggle a flag on the cursor cell. */
void den_ui_minesweeper_press_play(den_ui_minesweeper *game);

/* 1 when the board is finished (won or lost). */
uint8_t den_ui_minesweeper_is_over(const den_ui_minesweeper *game);

/* The number of cells in play (cols * 8). */
uint32_t den_ui_minesweeper_cells(const den_ui_minesweeper *game);

/* The Games list row text. */
const char *den_ui_minesweeper_status(const den_ui_minesweeper *game);

/* Serialise the game into `snap`. */
void den_ui_minesweeper_export(const den_ui_minesweeper *game,
                               den_ui_minesweeper_snapshot *snap);

/* Restore with full validation: magic, version, difficulty, flags, cursor
 * and cell indices in range, no queued bits, mine count matching the
 * difficulty, adjacent counts recomputed from the mine bits, the first-click
 * 3x3 safe zone honoured, flags consistent, and win/loss flags consistent
 * with the board. An invalid snapshot is refused (0) and leaves the game
 * untouched; derived state is recomputed, never trusted. */
uint8_t den_ui_minesweeper_restore(den_ui_minesweeper *game,
                                   const den_ui_minesweeper_snapshot *snap);

/* Draw the board into `frame`. */
den_err den_ui_minesweeper_draw(den_ui_frame *frame,
                                const den_ui_minesweeper *game);

#endif /* DEN_UI_MINESWEEPER_H_INCLUDED */
