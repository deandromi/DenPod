/* den_ui_settings.h — DenPod Settings screen (ST1, §4.7's rows plus the
 * settings the product grew; the router owns the fourteen-row table).
 *
 * Header: "Settings" eyebrow, optional right-aligned count ("14 items"),
 *         isometric room, and 1 px hairline at y = 32.
 * List:   7 visible rows from y = 40 (28 px step, scrolling when count > 7),
 *         label on the left, current value right-aligned (plus optional 10x10
 *         accent colour swatch), and 3 px accent bar on the selected row.
 */
#ifndef DEN_UI_SETTINGS_H_INCLUDED
#define DEN_UI_SETTINGS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_SETTINGS_ROWS 7u

typedef struct den_ui_setting_row
{
    const char *label;         /* UTF-8, Playfair 12/17 */
    const char *value;         /* UTF-8, Plex 11, right-aligned (or NULL) */
    uint8_t show_accent_swatch;/* non-zero draws 10x10 DEN_UI_ACCENT swatch */
} den_ui_setting_row;

typedef struct den_ui_settings
{
    const den_ui_setting_row *rows;
    uint32_t count;
    uint32_t selected;
    uint32_t first;
    uint8_t switches; /* bits in the grouped view */
    const char *heading;
    const char *count_text;
    den_ui_room_state room_state;
} den_ui_settings;

void den_ui_settings_init(den_ui_settings *settings,
                          const den_ui_setting_row *rows, uint32_t count);

void den_ui_settings_move(den_ui_settings *settings, int32_t delta);
void den_ui_settings_select(den_ui_settings *settings, uint32_t index);
uint8_t den_ui_settings_press_center(const den_ui_settings *settings,
                                     uint32_t *out_index);

/* §5.6 accent helpers: human name and wrap-around cycling across all 5. */
const char *den_ui_settings_accent_name(den_ui_accent accent);
void den_ui_settings_cycle_accent(den_ui_accent *accent, int32_t delta);

den_err den_ui_settings_draw(den_ui_frame *frame,
                             const den_ui_settings *settings);

#endif /* DEN_UI_SETTINGS_H_INCLUDED */
