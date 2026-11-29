/* den_ui_equalizer.h — DenPod Equalizer 5-band vertical faders screen (EQ1).
 *
 * Header: "Equalizer" eyebrow, optional preset name ("Warm"), isometric room,
 *         and 1 px hairline at y = 32.
 * Bands:  5 vertical sliders (60, 230, 910, 3.6k, 14k) from y = 73..169
 *         with 0 dB center line at y = 121, integer 4 px per dB (-12..+12 dB),
 *         active accent knob/fill on the selected band, and footer hint.
 */
#ifndef DEN_UI_EQUALIZER_H_INCLUDED
#define DEN_UI_EQUALIZER_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_EQ_BANDS 5u
#define DEN_UI_EQ_MIN_DB (-12)
#define DEN_UI_EQ_MAX_DB 12

typedef struct den_ui_equalizer
{
    int8_t levels_db[DEN_UI_EQ_BANDS]; /* clamped [-12, +12] */
    uint8_t selected_band;             /* 0..4 */
    const char *preset_name;           /* optional header meta, e.g. "Warm" */
    const char *footer_text;           /* optional footer hint */
    den_ui_room_state room_state;
} den_ui_equalizer;

void den_ui_equalizer_init(den_ui_equalizer *eq);
void den_ui_equalizer_select_band(den_ui_equalizer *eq, uint8_t band);
void den_ui_equalizer_next_band(den_ui_equalizer *eq);
void den_ui_equalizer_adjust(den_ui_equalizer *eq, int8_t delta_db);

den_err den_ui_equalizer_draw(den_ui_frame *frame, const den_ui_equalizer *eq);

#endif /* DEN_UI_EQUALIZER_H_INCLUDED */
