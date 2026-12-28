/* den_ui_game_rounds.h — game input, options, history and replay. */
#ifndef DEN_UI_GAME_ROUNDS_H_INCLUDED
#define DEN_UI_GAME_ROUNDS_H_INCLUDED

#include "den_ui_router.h"

uint8_t den_ui_router_is_game(den_ui_screen screen);
int den_ui_game_event(den_ui_router *router, den_ui_input_event event);
den_err den_ui_game_options_draw(den_ui_frame *frame,
                                 const den_ui_router *router);

#endif /* DEN_UI_GAME_ROUNDS_H_INCLUDED */
