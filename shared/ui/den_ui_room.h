/* den_ui_room.h — §5.3's Vinyl Corner Studio (L3a-1), the one mark that lives
 * on every screen.
 *
 * Integer-only rendering over den_ui_fill / den_fb_fill_rect: no float, no
 * divide, and full respect for frame->clip and den_fb's dirty-row tracking.
 */
#ifndef DEN_UI_ROOM_H_INCLUDED
#define DEN_UI_ROOM_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"

#define DEN_UI_ROOM_W 24u
#define DEN_UI_ROOM_H 24u

typedef enum den_ui_room_state
{
    DEN_UI_ROOM_QUIET = 0, /* muted accents, no arcs */
    DEN_UI_ROOM_PLAYING,   /* active accent door/vinyl/tonearm + arcs */
    DEN_UI_ROOM_SYNCING,   /* §5.3 syncing */
    DEN_UI_ROOM_ERROR      /* §5.3 error */
} den_ui_room_state;

/* Draw the 24x24 Vinyl Corner Studio mark with its top-left corner at (x, y). */
den_err den_ui_room_draw(den_ui_frame *frame, uint16_t x, uint16_t y,
                         den_ui_room_state state);

/* Draw an integer-scaled (24*scale x 24*scale) Vinyl Corner Studio mark for
 * hero screens (Charging, Sync, Error). `scale` == 0 is treated as 1. */
den_err den_ui_room_draw_scaled(den_ui_frame *frame, uint16_t x, uint16_t y,
                                uint8_t scale, den_ui_room_state state);

#endif /* DEN_UI_ROOM_H_INCLUDED */
