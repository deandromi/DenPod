/* den_ui_charging.h — DenPod Charging screen (CH1, §3.6).
 *
 * Top:    "Charging" eyebrow, optional right-aligned percentage ("84%"),
 *         isometric room, and 1 px hairline at y = 32.
 * Center: Large percentage readout, 104x3 px charge bar, and status line
 *         ("Charging - 22 min to full").
 * Bottom: 1 px hairline at y = 188 + compact now-playing bar (track, artist,
 *         and state).
 */
#ifndef DEN_UI_CHARGING_H_INCLUDED
#define DEN_UI_CHARGING_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

typedef struct den_ui_charging
{
    uint8_t percent_255;       /* 0..255 battery level for progress bar */
    const char *percent_text;  /* e.g. "84%" */
    const char *status_text;   /* e.g. "Charging - 22 min to full" */
    const char *track_title;   /* optional now-playing title */
    const char *track_artist;  /* optional now-playing artist */
    const char *playback_state;/* e.g. "Playing" or "Paused" */
    den_ui_room_state room_state;
} den_ui_charging;

void den_ui_charging_init(den_ui_charging *charging);
den_err den_ui_charging_draw(den_ui_frame *frame,
                             const den_ui_charging *charging);

#endif /* DEN_UI_CHARGING_H_INCLUDED */
