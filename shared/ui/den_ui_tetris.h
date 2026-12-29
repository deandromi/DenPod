/* den_ui_tetris.h — Tetris (Falling Blocks), click-wheel controlled.
 *
 * The classic 10x20 well on the 320x240 panel: 10 px cells, a 100x200 well
 * at x=28, y=28 inside a crisp border, and a right-hand editorial panel
 * (x=146..304) holding the next-piece preview, score, lines, level and the
 * control legend. The header carries the Games list status text.
 *
 * All seven tetrominoes (I, O, T, S, Z, J, L) live in a static const table
 * of four rotation states each, every state a 4x4 bitmask. Pieces are dealt
 * from a 7-bag shuffle over den_ui_game_rng: every bag holds each kind
 * exactly once, so the distribution is fair. Rotation tries the horizontal
 * wall kicks {0, -1, +1, -2, +2} and keeps the first that fits. The wheel
 * shifts the active piece one column per notch, Centre rotates it clockwise
 * (or starts a new game when over), Play hard-drops it to the ghost row and
 * locks (or restarts when over). tick advances the gravity accumulator and
 * drops one row or locks and spawns.
 *
 * A board byte is 0 empty or 1..7 (kind + 1). No float and no divide: the
 * bag shuffle picks its swap index by counted subtraction, the level comes
 * from the line count by counted subtraction, the line scores are shift/add
 * constants scaled by a shift-add multiply, and every number formats with
 * den_ui_games_fmt_u32.
 */
#ifndef DEN_UI_TETRIS_H_INCLUDED
#define DEN_UI_TETRIS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_TETRIS_COLS 10u
#define DEN_UI_TETRIS_ROWS 20u
#define DEN_UI_TETRIS_CELLS (DEN_UI_TETRIS_COLS * DEN_UI_TETRIS_ROWS) /* 200 */
#define DEN_UI_TETRIS_KINDS 7u
#define DEN_UI_TETRIS_BAG 7u

typedef struct den_ui_tetris
{
    uint8_t board[DEN_UI_TETRIS_CELLS]; /* 0 empty, 1..7 = kind + 1 */
    uint8_t active_kind;   /* 0..6, the falling piece */
    uint8_t active_rot;    /* 0..3 */
    int8_t active_x;       /* column of the 4x4 shape grid's left edge */
    int8_t active_y;       /* row of the 4x4 shape grid's top edge */
    uint8_t next_kind;     /* 0..6, shown in the preview */
    uint8_t bag[DEN_UI_TETRIS_BAG]; /* a permutation of 0..6 */
    uint8_t bag_pos;       /* 0..7, the next draw index */
    uint32_t score;
    uint32_t best;         /* kept across games and boots */
    uint16_t lines;        /* total lines cleared */
    uint8_t level;         /* 1 + lines/10, counted by subtraction, max 255 */
    uint8_t ghost;         /* 0 off, 1 on: outline the landing position */
    uint8_t over;
    uint8_t still;
    uint8_t motion;
    uint32_t fall_accum;   /* gravity accumulator, milliseconds */
    den_ui_game_rng rng;
    char status_text[20];  /* Games list row: "1400 pts" / "Over 2800" */
    char score_text[12];   /* panel value, maintained on change */
    char lines_text[8];
    char level_text[6];
} den_ui_tetris;

/* Fixed-size little-endian snapshot, 233 bytes (budget 256). Multi-byte
 * values are explicit little-endian bytes, so any host reads it identically.
 * The gravity accumulator and the motion counter are transient and are not
 * saved; restore starts them at zero. */
typedef struct den_ui_tetris_snapshot
{
    uint8_t magic[2];     /* 'T', 'E' */
    uint8_t version;      /* 1 */
    uint8_t ghost;
    uint8_t over;
    uint8_t active_kind;
    uint8_t active_rot;
    int8_t active_x;
    int8_t active_y;
    uint8_t next_kind;
    uint8_t bag[DEN_UI_TETRIS_BAG];
    uint8_t bag_pos;
    uint8_t level;
    uint8_t lines_le[2];
    uint8_t score_le[4];
    uint8_t best_le[4];
    uint8_t rng_le[4];
    uint8_t board[DEN_UI_TETRIS_CELLS];
} den_ui_tetris_snapshot;

/* Start a session (ghost on, best zeroed) and deal. new_game keeps the best
 * score and the ghost option, exactly like the other games keep theirs. */
void den_ui_tetris_init(den_ui_tetris *game, uint32_t seed);
void den_ui_tetris_new_game(den_ui_tetris *game, uint32_t seed);

/* The ghost option. Returns 1 when the value was in range (0 or 1). */
uint8_t den_ui_tetris_set_ghost(den_ui_tetris *game, uint8_t ghost);

/* The wheel: shift the active piece left (delta < 0) or right (delta > 0),
 * one column per notch, stopping at the first collision. */
void den_ui_tetris_wheel(den_ui_tetris *game, int32_t delta);

/* Centre: rotate the active piece 90 degrees clockwise with the horizontal
 * wall kicks, or start a new game when the game is over. */
void den_ui_tetris_press_center(den_ui_tetris *game);

/* Play: hard-drop the active piece to its landing row, award the drop bonus
 * and lock it, or start a new game when the game is over. */
void den_ui_tetris_press_play(den_ui_tetris *game);

/* Advance the gravity accumulator by dt_ms. When it reaches the current
 * level's interval, drop the piece one row, or lock it and spawn the next
 * when it cannot fall. Returns 1 when the board changed and needs a redraw,
 * 0 otherwise (including when the game is over). */
uint8_t den_ui_tetris_tick(den_ui_tetris *game, uint32_t dt_ms);

/* 1 when the game is over (a fresh piece could not spawn). */
uint8_t den_ui_tetris_is_over(const den_ui_tetris *game);

/* The Games list row text. */
const char *den_ui_tetris_status(const den_ui_tetris *game);

/* Serialise the game into `snap`. */
void den_ui_tetris_export(const den_ui_tetris *game,
                          den_ui_tetris_snapshot *snap);

/* Restore with full validation: magic, version, ghost/over flags, piece
 * kinds 0..6, rotation 0..3, bag a true permutation of 0..6, bag_pos 0..7,
 * every board byte 0..7, level at least 1 and consistent with the line
 * count, the active position in range, and — when the game is not over —
 * the active piece colliding with nothing. An invalid snapshot is refused
 * (0) and leaves the game untouched. On success 1 is returned. */
uint8_t den_ui_tetris_restore(den_ui_tetris *game,
                              const den_ui_tetris_snapshot *snap);

/* Draw the well and the editorial panel into `frame`. */
den_err den_ui_tetris_draw(den_ui_frame *frame, const den_ui_tetris *game);

#endif /* DEN_UI_TETRIS_H_INCLUDED */
