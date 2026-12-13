/* den_ui_audiobooks.h — DenPod Audiobooks 3x2 book grid screen (AB1).
 *
 * Header: "Audiobooks" eyebrow, optional right-aligned count, isometric room,
 *         and 1 px hairline at y = 32.
 * Grid:   3 columns x 2 rows of 68x68 book covers (x = 12, 114, 216;
 *         y = 42, 140), 2 px reading progress bar along the bottom edge of
 *         each cover when progress_255 > 0, 2 px accent selection ring, title
 *         and author below.
 */
#ifndef DEN_UI_AUDIOBOOKS_H_INCLUDED
#define DEN_UI_AUDIOBOOKS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_AUDIOBOOKS_COLS 3u
#define DEN_UI_AUDIOBOOKS_ROWS 2u
#define DEN_UI_AUDIOBOOKS_TILE_SIZE 68u

typedef struct den_ui_audiobook_item
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *author;         /* UTF-8, Plex 11 */
    const den_rgb565 *cover_68; /* optional 68x68 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
    uint8_t progress_255;       /* 0 = unstarted, 1..255 = reading progress */
} den_ui_audiobook_item;

typedef struct den_ui_audiobooks
{
    const den_ui_audiobook_item *items;
    uint32_t count;
    uint32_t selected;
    uint32_t first_row;
    const char *count_text;
    den_ui_room_state room_state;
    uint8_t ladder_letter;
    uint32_t items_base;        /* logical index of items[0]; 0 = legacy full array */
    uint32_t items_window;      /* items[] length; 0 = unbounded from items_base */
} den_ui_audiobooks;

void den_ui_audiobooks_init(den_ui_audiobooks *books,
                            const den_ui_audiobook_item *items, uint32_t count);

void den_ui_audiobooks_move(den_ui_audiobooks *books, int32_t delta);
void den_ui_audiobooks_select(den_ui_audiobooks *books, uint32_t index);
uint8_t den_ui_audiobooks_press_center(const den_ui_audiobooks *books,
                                       uint32_t *out_index);

den_err den_ui_audiobooks_draw(den_ui_frame *frame,
                               const den_ui_audiobooks *books);

#endif /* DEN_UI_AUDIOBOOKS_H_INCLUDED */
