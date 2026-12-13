/* den_ui_podcast_detail.h — DenPod Podcast Detail screen (PE2: split deck
 * with 96x96 show cover on the left, newest-first episode list on the right).
 *
 * Top:   "Podcast" eyebrow, optional right-aligned count (e.g. "12 episodes"),
 *        isometric room, 1 px hairline at y = 32.
 * Left:  96x96 cover at (12, 44), show title, host, and unplayed meta below.
 * Split: 1 px vertical hairline at x = 120.
 * Right: 5 visible episode rows from y = 42 (37 px step), optional unplayed
 *        accent dot, Playfair 12/17 title, Plex 11 date/remaining meta, and
 *        3 px accent bar on the selected row.
 */
#ifndef DEN_UI_PODCAST_DETAIL_H_INCLUDED
#define DEN_UI_PODCAST_DETAIL_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_PODCAST_DETAIL_ROWS 5u
#define DEN_UI_PODCAST_COVER_96 96u

typedef struct den_ui_podcast_episode
{
    const char *title;    /* UTF-8, Playfair 12 */
    const char *meta;     /* UTF-8, Plex 11, e.g. "Nov 28 - 27m left" */
    uint8_t unplayed;     /* non-zero draws unplayed accent dot */
} den_ui_podcast_episode;

typedef struct den_ui_podcast_meta
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *line1;          /* UTF-8, Plex 11, e.g. "Roman Mars" */
    const char *line2;          /* UTF-8, Plex 11, e.g. "4 unplayed" */
    const den_rgb565 *cover_96; /* optional 96x96 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
} den_ui_podcast_meta;

typedef struct den_ui_podcast_detail
{
    den_ui_podcast_meta meta;
    const den_ui_podcast_episode *episodes;
    uint32_t episode_count;
    uint32_t selected;
    uint32_t first;
    const char *count_text;
    den_ui_room_state room_state;
    uint32_t episodes_base;       /* logical index of episodes[0]; 0 = legacy full array */
    uint32_t episodes_window;     /* episodes[] length; 0 = unbounded from episodes_base */
} den_ui_podcast_detail;

void den_ui_podcast_detail_init(den_ui_podcast_detail *detail,
                                const den_ui_podcast_meta *meta,
                                const den_ui_podcast_episode *episodes,
                                uint32_t episode_count);

void den_ui_podcast_detail_move(den_ui_podcast_detail *detail, int32_t delta);
void den_ui_podcast_detail_select(den_ui_podcast_detail *detail,
                                  uint32_t index);
uint8_t den_ui_podcast_detail_press_center(const den_ui_podcast_detail *detail,
                                           uint32_t *out_episode);

/* Shared 96x96 cover renderer (RGB565 blit or fallback palette). */
void den_ui_podcast_detail_draw_cover_96(den_ui_frame *frame, uint16_t x,
                                         uint16_t y,
                                         const den_rgb565 *cover_96,
                                         uint8_t kind);

den_err den_ui_podcast_detail_draw(den_ui_frame *frame,
                                   const den_ui_podcast_detail *detail);

#endif /* DEN_UI_PODCAST_DETAIL_H_INCLUDED */
