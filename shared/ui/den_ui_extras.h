/* den_ui_extras.h — Extra's pages, Sonic DNA and listening actions. */
#ifndef DEN_UI_EXTRAS_H_INCLUDED
#define DEN_UI_EXTRAS_H_INCLUDED

#include "den_ui_router.h"

int den_ui_extras_move(den_ui_router *router, int32_t delta);
int den_ui_extras_center(den_ui_router *router);
int den_ui_extras_menu(den_ui_router *router);
unsigned den_ui_extras_pane(const den_ui_router *router);
den_err den_ui_extras_draw(den_ui_frame *frame, const den_ui_router *router);

#endif /* DEN_UI_EXTRAS_H_INCLUDED */
