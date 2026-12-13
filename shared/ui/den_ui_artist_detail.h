/* den_ui_artist_detail.h — DenPod Artist Detail screen (editorial header +
 * album list with 20x20 mini covers).
 *
 * Top:    "Artist" eyebrow, isometric room, 1 px hairline at y = 32.
 * Header: 68x68 monogram tile on the left, artist name and two meta lines on
 *         the right, closed by a 1 px hairline at y = 120.
 * List:   4 visible album rows from y = 126 (27 px step), with 20x20 cover,
 *         Playfair 17 title, right-aligned meta, and 3 px edge mark.
 */
#ifndef DEN_UI_ARTIST_DETAIL_H_INCLUDED
#define DEN_UI_ARTIST_DETAIL_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_artists.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_ARTIST_DETAIL_ROWS 4u

typedef struct den_ui_artist_album
{
    const char *title;          /* UTF-8, Playfair 17 */
    const char *meta;           /* UTF-8, Plex 11, e.g. "1959 - 5 tracks" */
    const den_rgb565 *cover_20; /* optional 20x20 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* fallback palette index (0..5) */
} den_ui_artist_album;

typedef struct den_ui_artist_meta
{
    const char *name;     /* UTF-8, Playfair 17 */
    const char *monogram; /* optional 1-2 char monogram, or NULL */
    const char *line1;    /* UTF-8, Plex 11, e.g. "4 albums - 18 tracks" */
    const char *line2;    /* UTF-8, Plex 11, e.g. "1958 - 1969 - FLAC 24/96" */
} den_ui_artist_meta;

typedef struct den_ui_artist_detail
{
    den_ui_artist_meta meta;
    const den_ui_artist_album *albums;
    uint32_t album_count;
    uint32_t selected;
    uint32_t first;
    den_ui_room_state room_state;
    uint32_t albums_base;         /* logical index of albums[0]; 0 = legacy full array */
    uint32_t albums_window;       /* albums[] length; 0 = unbounded from albums_base */
} den_ui_artist_detail;

void den_ui_artist_detail_init(den_ui_artist_detail *detail,
                               const den_ui_artist_meta *meta,
                               const den_ui_artist_album *albums,
                               uint32_t album_count);

/* Move album selection by delta, clamped to [0, album_count - 1]. */
void den_ui_artist_detail_move(den_ui_artist_detail *detail, int32_t delta);

/* Select an explicit album index, clamped, and ensure it is visible. */
void den_ui_artist_detail_select(den_ui_artist_detail *detail, uint32_t index);

/* Handle Centre button: returns 1 and writes *out_album when album_count > 0. */
uint8_t den_ui_artist_detail_press_center(const den_ui_artist_detail *detail,
                                          uint32_t *out_album);

/* Draw the 320x240 Artist Detail screen into `frame`. */
den_err den_ui_artist_detail_draw(den_ui_frame *frame,
                                  const den_ui_artist_detail *detail);

#endif /* DEN_UI_ARTIST_DETAIL_H_INCLUDED */
