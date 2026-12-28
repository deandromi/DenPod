/* den_ui_router_settings.h — typed settings rows and their router contract. */
#ifndef DEN_UI_ROUTER_SETTINGS_H_INCLUDED
#define DEN_UI_ROUTER_SETTINGS_H_INCLUDED

#include "den_ui_router.h"

void den_ui_router_settings_init(den_ui_router *router);
int den_ui_router_settings_move(den_ui_router *router, int32_t delta);
int den_ui_router_settings_center(den_ui_router *router);
den_err den_ui_router_settings_draw(den_ui_frame *frame,
                                    const den_ui_router *router);
uint8_t den_ui_router_settings_boolean(const den_ui_router *router,
                                       uint32_t index, uint8_t *enabled);
const char *den_ui_router_settings_section_label(unsigned index);

#endif /* DEN_UI_ROUTER_SETTINGS_H_INCLUDED */
