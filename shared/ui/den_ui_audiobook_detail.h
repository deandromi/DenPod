/* den_ui_audiobook_detail.h — DenPod Audiobook Detail screen (BD2: split deck
 * with 96x96 book cover + progress bar on the left, chapter list on the
 * right).
 *
 * Top:   "Audiobook" eyebrow, optional right-aligned count (e.g. "Ch. 6 / 14"),
 *        isometric room, 1 px hairline at y = 32.
 * Left:  96x96 cover at (12, 44), book title, author, remaining time, and
 *        96 px reading progress bar at y = 200.
 * Split: 1 px vertical hairline at x = 120.
 * Right: 5 visible chapter rows from y = 42 (37 px step), chapter number,
 *        Playfair 12 title, Plex 11 duration/remaining meta, and 3 px accent
 *        bar on the selected row.
 */
#ifndef DEN_UI_AUDIOBOOK_DETAIL_H_INCLUDED
#define DEN_UI_AUDIOBOOK_DETAIL_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_podcast_detail.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_AUDIOBOOK_DETAIL_ROWS 5u

typedef struct den_ui_audiobook_chapter
{
    const char *number; /* UTF-8, Plex 11, e.g. "06" (NULL omits number) */
    const char *title;  /* UTF-8, Playfair 12 */
    const char *meta;   /* UTF-8, Plex 11, e.g. "24:15 left" */
} den_ui_audiobook_chapter;

typedef struct den_ui_audiobook_meta
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *author;         /* UTF-8, Plex 11 */
    const char *remaining;      /* UTF-8, Plex 11, e.g. "11h 18m left" */
    const den_rgb565 *cover_96; /* optional 96x96 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
    uint8_t progress_255;       /* 0..255 overall reading progress */
} den_ui_audiobook_meta;

typedef struct den_ui_audiobook_detail
{
    den_ui_audiobook_meta meta;
    const den_ui_audiobook_chapter *chapters;
    uint32_t chapter_count;
    uint32_t selected;
    uint32_t first;
    const char *count_text;
    den_ui_room_state room_state;
    uint32_t chapters_base;       /* logical index of chapters[0]; 0 = legacy full array */
    uint32_t chapters_window;     /* chapters[] length; 0 = unbounded from chapters_base */
} den_ui_audiobook_detail;

void den_ui_audiobook_detail_init(den_ui_audiobook_detail *detail,
                                  const den_ui_audiobook_meta *meta,
                                  const den_ui_audiobook_chapter *chapters,
                                  uint32_t chapter_count);

void den_ui_audiobook_detail_move(den_ui_audiobook_detail *detail,
                                  int32_t delta);
void den_ui_audiobook_detail_select(den_ui_audiobook_detail *detail,
                                    uint32_t index);
uint8_t den_ui_audiobook_detail_press_center(
    const den_ui_audiobook_detail *detail, uint32_t *out_chapter);

den_err den_ui_audiobook_detail_draw(den_ui_frame *frame,
                                     const den_ui_audiobook_detail *detail);

#endif /* DEN_UI_AUDIOBOOK_DETAIL_H_INCLUDED */
