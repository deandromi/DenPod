/* den_ui_battery.h — the header battery icon, drawn beside the room logo. */
#ifndef DEN_UI_BATTERY_H_INCLUDED
#define DEN_UI_BATTERY_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"

#define DEN_UI_BATTERY_X 255u
#define DEN_UI_BATTERY_Y 11u
#define DEN_UI_BATTERY_W 20u
#define DEN_UI_BATTERY_H 10u
#define DEN_UI_BATTERY_META_RIGHT 247u

/* Draw the battery outline, fill and, when charging, the bolt at 255,11.
 * `percent_255` is 0 (empty) to 255 (full). DEN_ERR_ARGUMENT for a NULL
 * frame, DEN_ERR_STATE for an unbound frame. */
den_err den_ui_battery_draw(const den_ui_frame *frame,
                            uint8_t percent_255, uint8_t charging);

#endif /* DEN_UI_BATTERY_H_INCLUDED */
