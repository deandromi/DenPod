/* den_ui_game_extra.h — the four post-Othello click-wheel games (Snake,
 * Connect Four, Tetris, Cover Memory): input, options, reset and rounds.
 *
 * These games share one shape — wheel, Centre, Play, a tick, a still flag
 * and a single game-specific option — so their router wiring lives here
 * rather than growing den_ui_game_rounds.c past its line budget (§1.4's
 * cousin rule). den_ui_game_rounds.c dispatches to this module whenever the
 * active screen is one of the four.
 *
 * No float and no divide: every value is a byte compare or a table lookup.
 */
#ifndef DEN_UI_GAME_EXTRA_H_INCLUDED
#define DEN_UI_GAME_EXTRA_H_INCLUDED

#include "den_ui_router.h"

/* 1 when the active screen is one of the four new wheel games
 * (Snake, Connect Four, Tetris, Cover Memory). */
uint8_t den_ui_game_extra_active(const den_ui_router *router);

/* Handle one input event for the four new wheel games, including the
 * options overlay and history. Returns 1 when the event was consumed. */
int den_ui_game_extra_event(den_ui_router *router, den_ui_input_event event);

/* Reset (new_game) the active new wheel game, keeping its options. */
void den_ui_game_extra_reset(den_ui_router *router, int fresh);

/* Fill the round summary row (6 bytes) for the active new wheel game. */
void den_ui_game_extra_summary(const den_ui_router *router, uint8_t row[6]);

/* Draw the options overlay (or history) for the active new wheel game. */
den_err den_ui_game_extra_options_draw(den_ui_frame *frame,
                                       const den_ui_router *router);

#endif /* DEN_UI_GAME_EXTRA_H_INCLUDED */
