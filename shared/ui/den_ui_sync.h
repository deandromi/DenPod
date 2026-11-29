/* den_ui_sync.h — DenPod Sync screen (SY1, §3.5).
 *
 * Top:    "Sync" eyebrow, optional right-aligned host ("Companion"),
 *         isometric room in DEN_UI_ROOM_SYNCING, and 1 px hairline at y = 32.
 * Center: Isometric room, title ("Syncing library"), 208x3 px progress bar,
 *         track/size meta, and "Do not disconnect".
 */
#ifndef DEN_UI_SYNC_H_INCLUDED
#define DEN_UI_SYNC_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

typedef struct den_ui_sync
{
    uint8_t progress_255;     /* 0..255 sync progress */
    const char *host_text;    /* e.g. "Companion" */
    const char *title;        /* e.g. "Syncing library" */
    const char *meta_text;    /* e.g. "142 / 230 tracks - 1.4 GB" */
    const char *warning_text; /* e.g. "Do not disconnect" */
} den_ui_sync;

void den_ui_sync_init(den_ui_sync *sync);
den_err den_ui_sync_draw(den_ui_frame *frame, const den_ui_sync *sync);

#endif /* DEN_UI_SYNC_H_INCLUDED */
