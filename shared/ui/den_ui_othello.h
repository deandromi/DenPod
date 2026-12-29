/* den_ui_othello.h — Othello (Reversi), wheel-controlled.
 *
 * The classic 8x8 board on the 320x240 panel: scanline discs drawn with
 * den_ui_art_disc, legal-move dots, a score header, and a turn indicator.
 * The wheel cycles ONLY across legal moves — every stop is a placeable disc,
 * which is what makes a click wheel pleasant here; when a side cannot move
 * the turn passes automatically, and when neither side can the game ends and
 * the disc count decides it.
 *
 * Centre places at the cursor. Play toggles the hint ring (the best move by
 * the medium evaluation) and, on a finished game, deals a new one. The
 * `opponent` option (the router's overlay calls den_ui_othello_set_opponent)
 * is 0 for two-player pass-and-play, 1 Easy (a random legal move), 2 Medium
 * (positional weights plus mobility, pure integer) and 3 Hard (2-ply
 * integer alpha-beta over the same evaluation, deterministic — ties keep the
 * first best move). The human plays Black; the AI answers as White at once.
 *
 * Board bytes are 0 empty, 1 Black, 2 White. No float and no divide: the
 * board is walked with shifts and masks, the AI scores with integer weights,
 * and counters format with den_ui_games_fmt_u32.
 */
#ifndef DEN_UI_OTHELLO_H_INCLUDED
#define DEN_UI_OTHELLO_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_OTHELLO_CELLS 64u
#define DEN_UI_OTHELLO_SIDE 8u

typedef enum den_ui_othello_opponent
{
    DEN_UI_OTHELLO_TWO_PLAYER = 0,
    DEN_UI_OTHELLO_EASY,
    DEN_UI_OTHELLO_MEDIUM,
    DEN_UI_OTHELLO_HARD
} den_ui_othello_opponent;

typedef struct den_ui_othello
{
    uint8_t board[DEN_UI_OTHELLO_CELLS]; /* 0 empty, 1 Black, 2 White */
    uint8_t turn;      /* 1 Black, 2 White */
    uint8_t opponent;  /* den_ui_othello_opponent */
    uint8_t hints;     /* show the hint ring */
    uint8_t cursor;    /* index into the legal move list */
    uint8_t over;
    uint8_t winner;    /* 0 draw, 1 Black, 2 White, 0xFF while playing */
    uint8_t last;      /* last move cell, 0xFF at the start */
    uint8_t passes;    /* consecutive automatic passes */
    uint8_t hint;      /* hint cell, 0xFF when hidden */
    uint8_t still;
    uint8_t motion;
    den_ui_game_rng rng;
    char status_text[16]; /* Games list row: "Medium" / "Continue" / "Black wins" */
    char score_text[20];  /* "Black 2  White 2" */
} den_ui_othello;

/* Fixed-size little-endian snapshot, 76 bytes (budget 128). Derived state
 * (over, winner, passes, hint) is recomputed on restore, never stored. */
typedef struct den_ui_othello_snapshot
{
    uint8_t magic[2];     /* 'O', 'T' */
    uint8_t version;      /* 1 */
    uint8_t turn;
    uint8_t opponent;
    uint8_t flags;        /* bit 0: hints */
    uint8_t cursor;
    uint8_t last;         /* 0xFF when no move yet */
    uint8_t rng_le[4];
    uint8_t board[DEN_UI_OTHELLO_CELLS];
} den_ui_othello_snapshot;

/* Start a session (two-player, hints on) and deal the standard opening. */
void den_ui_othello_init(den_ui_othello *game, uint32_t seed);
void den_ui_othello_new_game(den_ui_othello *game, uint32_t seed);

/* Set the opponent option; if it is now the AI's turn it moves at once.
 * Returns 1 when the option was in range. */
uint8_t den_ui_othello_set_opponent(den_ui_othello *game, uint8_t opponent);

/* The wheel: cycle the cursor across the legal moves only, wrapped. */
void den_ui_othello_wheel(den_ui_othello *game, int32_t delta);

/* Centre: place at the cursor's legal move, then the AI answers if it is
 * White's turn. */
void den_ui_othello_press_center(den_ui_othello *game);

/* Play: toggle the hint ring, or deal a new game when the game is over. */
void den_ui_othello_press_play(den_ui_othello *game);

/* The number of legal moves for the side to move right now. */
uint32_t den_ui_othello_legal_count(const den_ui_othello *game);

/* 1 when the game is finished. */
uint8_t den_ui_othello_is_over(const den_ui_othello *game);

/* The Games list row text. */
const char *den_ui_othello_status(const den_ui_othello *game);

/* Serialise the game into `snap`. */
void den_ui_othello_export(const den_ui_othello *game,
                           den_ui_othello_snapshot *snap);

/* Restore with full validation: magic, version, turn, opponent, flags,
 * cursor and last-move indices in range, every board byte 0..2, at least
 * the four opening discs present, and the last-move cell occupied. An
 * invalid snapshot is refused (0) and leaves the game untouched; over,
 * winner, passes, the cursor clamp and the hint are recomputed from the
 * board. On success 1 is returned. */
uint8_t den_ui_othello_restore(den_ui_othello *game,
                               const den_ui_othello_snapshot *snap);

/* Draw the board into `frame`. */
den_err den_ui_othello_draw(den_ui_frame *frame, const den_ui_othello *game);

#endif /* DEN_UI_OTHELLO_H_INCLUDED */
