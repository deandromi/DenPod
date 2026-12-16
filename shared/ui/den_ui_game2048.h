/* 2048. The four physical buttons slide directly. A move records the
 * source and destination of each tile for non-blocking interpolation.
 * Only the settled board and generator are saved. */
#ifndef DEN_UI_GAME2048_H_INCLUDED
#define DEN_UI_GAME2048_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_games.h"

#define DEN_UI_2048_SIDE 4u
#define DEN_UI_2048_CELLS 16u
#define DEN_UI_2048_MAX_EXP 15u /* 32768: two of these do not merge further */
#define DEN_UI_2048_WIN_EXP 11u /* 2048 */

typedef enum den_ui_2048_dir
{
    DEN_UI_2048_UP = 0,
    DEN_UI_2048_RIGHT,
    DEN_UI_2048_DOWN,
    DEN_UI_2048_LEFT
} den_ui_2048_dir;

typedef struct den_ui_game2048
{
    uint8_t tiles[DEN_UI_2048_CELLS]; /* exponent per cell, 0 is empty */
    uint32_t opening_seed;
    uint32_t score;
    uint32_t best;                    /* best score, kept across games and boots */
    char score_text[16];              /* "Score 1234", maintained on change */
    char best_text[16];               /* "Best 1234", shown in the Games list */
    uint8_t aim; /* retained for existing saved games */
    uint8_t before[16];
    uint8_t target[16];
    uint8_t motion;
    uint8_t still;
    uint8_t monochrome;
    uint8_t over;
    uint8_t won;                      /* 2048 reached and not yet kept going */
    uint8_t keep_going;
    den_ui_game_rng rng;
} den_ui_game2048;

/* Start a game from `seed`: empty board, score 0, aim Up, two tiles spawned.
 * The best score survives a restart only if the caller carries it over or
 * restores a saved state — init is a fresh session, new_game is a fresh game
 * within one. */
void den_ui_game2048_init(den_ui_game2048 *game, uint32_t seed);
void den_ui_game2048_new_game(den_ui_game2048 *game, uint32_t seed);

/* Restore a saved board and its generator exactly as it was persisted. Every
 * exponent must be at most DEN_UI_2048_MAX_EXP, the board must hold at least
 * one tile, and aim/flags must be in range; an invalid snapshot is refused (0)
 * and leaves the game untouched. `over` is recomputed from the restored board
 * so a stale flag can never stick a locked board or stop a live one. On
 * success the score/best text is refreshed and 1 is returned. */
uint8_t den_ui_game2048_restore(den_ui_game2048 *game,
                                const uint8_t tiles[DEN_UI_2048_CELLS],
                                uint32_t score, uint32_t best, uint8_t aim,
                                uint8_t over, uint8_t won, uint8_t keep_going,
                                uint32_t rng_state);

/* Slide every tile toward `dir`, merging equal neighbours once each.
 * Returns 1 when the board changed (and a tile was spawned). A direction
 * outside the table changes nothing and returns 0. */
uint8_t den_ui_game2048_move(den_ui_game2048 *game, den_ui_2048_dir dir);

/* Centre's meaning, in one place: a finished game starts over, a won game
 * keeps going. The router owns the options menu during play. */
void den_ui_game2048_press_center(den_ui_game2048 *game);

/* 1 when no slide can change the board: full, with no equal neighbours. */
uint8_t den_ui_game2048_is_over(const den_ui_game2048 *game);

/* Draw the board into `frame`. */
den_err den_ui_game2048_draw(den_ui_frame *frame, const den_ui_game2048 *game);

#endif /* DEN_UI_GAME2048_H_INCLUDED */
