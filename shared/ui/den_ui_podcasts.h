/* den_ui_podcasts.h — DenPod Podcasts 3x2 show grid screen (PC1).
 *
 * Header: "Podcasts" eyebrow, optional right-aligned count, isometric room,
 *         and 1 px hairline at y = 32.
 * Grid:   3 columns x 2 rows of 68x68 show covers (x = 12, 114, 216;
 *         y = 42, 140), optional unplayed accent dot, 2 px accent selection
 *         ring, show title and meta below.
 */
#ifndef DEN_UI_PODCASTS_H_INCLUDED
#define DEN_UI_PODCASTS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_PODCASTS_COLS 3u
#define DEN_UI_PODCASTS_ROWS 2u
#define DEN_UI_PODCASTS_TILE_SIZE 68u

typedef struct den_ui_podcast_item
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *meta;           /* UTF-8, Plex 11, e.g. "4 new - Nov 28" */
    const den_rgb565 *cover_68; /* optional 68x68 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
    uint8_t has_unplayed;       /* non-zero draws unplayed accent dot */
} den_ui_podcast_item;

typedef struct den_ui_podcasts
{
    const den_ui_podcast_item *items;
    uint32_t count;
    uint32_t selected;
    uint32_t first_row;
    const char *count_text;
    den_ui_room_state room_state;
    uint8_t ladder_letter;
    uint32_t items_base;        /* logical index of items[0]; 0 = legacy full array */
    uint32_t items_window;      /* items[] length; 0 = unbounded from items_base */
} den_ui_podcasts;

void den_ui_podcasts_init(den_ui_podcasts *podcasts,
                          const den_ui_podcast_item *items, uint32_t count);

void den_ui_podcasts_move(den_ui_podcasts *podcasts, int32_t delta);
void den_ui_podcasts_select(den_ui_podcasts *podcasts, uint32_t index);
uint8_t den_ui_podcasts_press_center(const den_ui_podcasts *podcasts,
                                     uint32_t *out_index);

den_err den_ui_podcasts_draw(den_ui_frame *frame,
                             const den_ui_podcasts *podcasts);

#endif /* DEN_UI_PODCASTS_H_INCLUDED */
