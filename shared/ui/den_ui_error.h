/* den_ui_error.h — DenPod Error screen (ER1, §3.7).
 *
 * Top:    "Error" eyebrow, error code ("E-04"), isometric room in
 *         DEN_UI_ROOM_ERROR, and 1 px hairline at y = 32.
 * Center: Isometric room, title, safety reassurance ("Your music is safe" when
 *         `music_safe != 0`), detail text, and action hint.
 */
#ifndef DEN_UI_ERROR_H_INCLUDED
#define DEN_UI_ERROR_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

typedef struct den_ui_error
{
    const char *code_text;   /* e.g. "E-04" */
    const char *title;       /* e.g. "Disk read timeout" */
    const char *detail_text; /* e.g. "Code E-04 - ATA sector retry exceeded" */
    const char *hint_text;   /* e.g. "Press Centre to retry or Menu" */
    uint8_t music_safe;      /* non-zero shows "Your music is safe" */
    uint8_t safe_mode_available; /* non-zero hints Safe Mode hold */
    uint8_t safe_mode_countdown; /* 0 = idle, 1..10 = countdown seconds */
} den_ui_error;

void den_ui_error_init(den_ui_error *err);
den_err den_ui_error_draw(den_ui_frame *frame, const den_ui_error *err);

#endif /* DEN_UI_ERROR_H_INCLUDED */
