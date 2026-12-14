/* den_ui_game2048.h — 2048 (§4.1's first named game), wheel-controlled.
 *
 * The wheel has no second axis, so aiming and moving are two gestures on one
 * control: each tick rotates the aim one step clockwise (wheel clockwise) or
 * anticlockwise, through Up -> Right -> Down -> Left, and Centre slides the
 * tiles that way. A slide that changes nothing spawns nothing, as the game
 * is usually played; a slide that changes something spawns one tile (2, or
 * 4 one time in eight). Reaching 2048 sets `won` and the next Centre press
 * keeps playing; a board with no empty cell and no equal neighbours sets
 * `over`, and Centre then starts a new game on the same generator.
 *
 * Tiles are stored as their exponent (1 is 2, 11 is 2048), so a merge is an
 * increment and no tile ever needs a divide or a float to name it. The aim
 * order above is clockwise on purpose: it is the order a wheel tick turns.
 *
 * Everything here is arithmetic on a 4x4 board of bytes — a move is sixteen
 * cells, which is why a game can be played in the same pass as a wheel tick
 * (the 33 ms budget of §11.13) and why games never touch the decoder: there
 * is no per-frame work at all, only state changes when a button is pressed.
 */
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
    uint32_t score;
    uint32_t best;                    /* best score, kept across games and boots */
    char score_text[16];              /* "Score 1234", maintained on change */
    char best_text[16];               /* "Best 1234", shown in the Games list */
    uint8_t aim;                      /* den_ui_2048_dir the wheel selects */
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

/* Rotate the aim: clockwise ticks step Up -> Right -> Down -> Left, the
 * other way round for anticlockwise. The step is clamped to a quarter turn
 * either way, because the router forwards one tick at a time and a larger
 * step would be a caller asking for a spin nobody can see. */
void den_ui_game2048_rotate(den_ui_game2048 *game, int32_t delta);

/* Slide every tile toward `dir`, merging equal neighbours once each.
 * Returns 1 when the board changed (and a tile was spawned). A direction
 * outside the table changes nothing and returns 0. */
uint8_t den_ui_game2048_move(den_ui_game2048 *game, den_ui_2048_dir dir);

/* Centre's meaning, in one place: a finished game starts over, a won game
 * keeps going, anything else slides toward the aim. */
void den_ui_game2048_press_center(den_ui_game2048 *game);

/* 1 when no slide can change the board: full, with no equal neighbours. */
uint8_t den_ui_game2048_is_over(const den_ui_game2048 *game);

/* Draw the board into `frame`. */
den_err den_ui_game2048_draw(den_ui_frame *frame, const den_ui_game2048 *game);

#endif /* DEN_UI_GAME2048_H_INCLUDED */
