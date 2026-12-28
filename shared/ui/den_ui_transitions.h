/* den_ui_transitions.h — Home previews, card travel and router drawing. */
#ifndef DEN_UI_TRANSITIONS_H_INCLUDED
#define DEN_UI_TRANSITIONS_H_INCLUDED

#include "den_ui_router.h"

typedef struct den_ui_transition_card_binding
{
    den_ui_screen list;
    den_ui_screen detail;
    uint16_t stride;
    uint8_t screen_owned;
} den_ui_transition_card_binding;

#define DEN_UI_TRANSITION_CARD_COUNT 3u
extern const den_ui_transition_card_binding
    den_ui_transition_card_bindings[DEN_UI_TRANSITION_CARD_COUNT];

unsigned den_ui_router_preview_slot(unsigned index, unsigned count,
                                    unsigned base, unsigned window);

#endif /* DEN_UI_TRANSITIONS_H_INCLUDED */
