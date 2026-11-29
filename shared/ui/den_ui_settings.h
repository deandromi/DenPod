/* den_ui_settings.h — DenPod Settings screen (ST1, §4.7's 7 rows).
 *
 * Header: "Settings" eyebrow, optional right-aligned count ("7 items"),
 *         isometric room, and 1 px hairline at y = 32.
 * List:   7 rows from y = 40 (28 px step), label on the left, current value
 *         right-aligned, and 3 px accent bar on the selected row.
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
    const char *label; /* UTF-8, Playfair 12/17 */
    const char *value; /* UTF-8, Plex 11, right-aligned (or NULL) */
} den_ui_setting_row;

typedef struct den_ui_settings
{
    const den_ui_setting_row *rows;
    uint32_t count;
    uint32_t selected;
    const char *count_text;
    den_ui_room_state room_state;
} den_ui_settings;

void den_ui_settings_init(den_ui_settings *settings,
                          const den_ui_setting_row *rows, uint32_t count);

void den_ui_settings_move(den_ui_settings *settings, int32_t delta);
void den_ui_settings_select(den_ui_settings *settings, uint32_t index);
uint8_t den_ui_settings_press_center(const den_ui_settings *settings,
                                     uint32_t *out_index);

den_err den_ui_settings_draw(den_ui_frame *frame,
                             const den_ui_settings *settings);

#endif /* DEN_UI_SETTINGS_H_INCLUDED */
