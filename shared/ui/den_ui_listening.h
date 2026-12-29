/* den_ui_listening.h — Listening menus and actions requested of playback. */
#ifndef DEN_UI_LISTENING_H_INCLUDED
#define DEN_UI_LISTENING_H_INCLUDED

#include "den_ui_now_playing.h"

typedef enum den_ui_listening_action
{
    DEN_UI_LISTENING_NONE = 0,
    DEN_UI_LISTENING_PREMIERE,
    DEN_UI_LISTENING_DURATION,
    DEN_UI_LISTENING_PIN,
    DEN_UI_LISTENING_ROOM,
    DEN_UI_LISTENING_MOOD,
    DEN_UI_LISTENING_OTG_ADD,
    DEN_UI_LISTENING_OTG_PLAY,
    DEN_UI_LISTENING_OTG_CLEAR
} den_ui_listening_action;

#define DEN_UI_MOOD_DIRECTIONS 8u

typedef enum den_ui_listening_page
{
    DEN_UI_LISTENING_MENU,
    DEN_UI_LISTENING_TIME,
    DEN_UI_LISTENING_ROOMS,
    DEN_UI_LISTENING_COMPASS,
    DEN_UI_LISTENING_OTG
} den_ui_listening_page;

typedef struct den_ui_listening
{
    den_ui_listening_page page;
    den_ui_listening_action action;
    uint8_t selected;
    uint8_t duration_minutes;
    uint8_t room_selected;
    uint8_t room_active;
    uint8_t mood_selected;
    uint8_t otg_selected;
    const char *status;
} den_ui_listening;

typedef struct den_ui_listening_mood
{
    const char *label;
    int8_t valence, energy;
} den_ui_listening_mood;

void den_ui_listening_init(den_ui_listening *state);
int den_ui_listening_move(den_ui_listening *state, int32_t delta);
void den_ui_listening_center(den_ui_listening *state, den_ui_now_playing *np);
/* Return true if Menu moved from a submenu back to the Listening list. */
int den_ui_listening_back(den_ui_listening *state);
int den_ui_listening_focus(const den_ui_listening *state);
den_err den_ui_listening_draw(den_ui_frame *frame, const den_ui_listening *state,
                              uint8_t blind);
den_ui_listening_action den_ui_listening_take(den_ui_listening *state,
                                               uint8_t *argument);
const den_ui_listening_mood *den_ui_listening_mood_at(uint8_t index);
void den_ui_listening_set_blind(den_ui_now_playing *np, uint8_t enabled);

#endif /* DEN_UI_LISTENING_H_INCLUDED */
