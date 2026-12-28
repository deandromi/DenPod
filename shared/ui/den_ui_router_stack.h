/* den_ui_router_stack.h — screen-stack primitives shared by router modules. */
#ifndef DEN_UI_ROUTER_STACK_H_INCLUDED
#define DEN_UI_ROUTER_STACK_H_INCLUDED

#include "den_ui_router.h"

uint8_t den_ui_router_screen_allowed(const den_ui_router *router,
                                     den_ui_screen screen);
uint8_t den_ui_router_push(den_ui_router *router, den_ui_screen screen);
uint8_t den_ui_router_push_or_replace(den_ui_router *router,
                                      den_ui_screen screen);
void den_ui_router_pop(den_ui_router *router);
void den_ui_router_hold(den_ui_router *router);

#endif /* DEN_UI_ROUTER_STACK_H_INCLUDED */
