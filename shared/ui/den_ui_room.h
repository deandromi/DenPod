/* den_ui_room.h — §5.3's isometric room, the one mark that lives on every screen.
 *
 * §15.2: "a den is the small room a house keeps for being alone in... the room
 * is the only thing that exists on every screen — quietly in the corner the
 * rest of the time."
 *
 * Integer-only Bresenham segments over den_ui_fill: no float, no divide, and
 * full respect for frame->clip and den_fb's dirty-row tracking.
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
    DEN_UI_ROOM_QUIET = 0, /* muted walls, accent doorway */
    DEN_UI_ROOM_PLAYING,   /* muted walls, accent doorway + rising note */
    DEN_UI_ROOM_SYNCING,   /* §5.3 syncing */
    DEN_UI_ROOM_ERROR      /* §5.3 error */
} den_ui_room_state;

/* Draw the 24x24 isometric room with its top-left corner at (x, y). */
den_err den_ui_room_draw(den_ui_frame *frame, uint16_t x, uint16_t y,
                         den_ui_room_state state);

#endif /* DEN_UI_ROOM_H_INCLUDED */
