/* den_ui_recent.h — DenPod Recently added editorial list screen (RA2).
 *
 * Status: implemented and routable, but no longer reached from the root —
 * Games holds its former root row (§4.1, as amended 2026-12-11), and the
 * albums it listed remain reachable via Albums and Artists.
 *
 * Header: "Recently added" eyebrow, optional right-aligned count, isometric
 *         room, and 1 px hairline at y = 32.
 * List:   6 visible rows from y = 42 (33 px step), 20x20 mini cover on the
 *         left, Playfair 12/17 title, right-aligned artist/date meta, and
 *         3 px accent bar on the selected row.
 */
#ifndef DEN_UI_RECENT_H_INCLUDED
#define DEN_UI_RECENT_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_RECENT_ROWS 6u

typedef struct den_ui_recent_item
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *meta;           /* UTF-8, Plex 11, e.g. "Coltrane - Today" */
    const den_rgb565 *cover_20; /* optional 20x20 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
} den_ui_recent_item;

typedef struct den_ui_recent
{
    const den_ui_recent_item *items;
    uint32_t count;
    uint32_t selected;
    uint32_t first;
    const char *count_text;
    den_ui_room_state room_state;
    uint8_t ladder_letter;
} den_ui_recent;

void den_ui_recent_init(den_ui_recent *recent, const den_ui_recent_item *items,
                        uint32_t count);

void den_ui_recent_move(den_ui_recent *recent, int32_t delta);
void den_ui_recent_select(den_ui_recent *recent, uint32_t index);
uint8_t den_ui_recent_press_center(const den_ui_recent *recent,
                                   uint32_t *out_index);

den_err den_ui_recent_draw(den_ui_frame *frame, const den_ui_recent *recent);

#endif /* DEN_UI_RECENT_H_INCLUDED */
