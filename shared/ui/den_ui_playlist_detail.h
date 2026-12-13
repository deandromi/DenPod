/* den_ui_playlist_detail.h — DenPod Playlist Detail screen (PD1: editorial
 * header with 68x68 custom cover or 2x2 mosaic + numbered tracklist).
 *
 * Top:    "Playlist" eyebrow, optional right-aligned count (e.g. "1 / 24"),
 *         isometric room, 1 px hairline at y = 32.
 * Header: 68x68 custom cover or 2x2 mosaic on the left, playlist title and
 *         two meta lines on the right, closed by a 1 px hairline at y = 120.
 * List:   4 visible track rows from y = 126 (27 px step; 5th row clipped as
 *         scroll cue), with track number, Playfair 17 title, right-aligned
 *         artist/duration meta, and 3 px accent bar on the selected row.
 */
#ifndef DEN_UI_PLAYLIST_DETAIL_H_INCLUDED
#define DEN_UI_PLAYLIST_DETAIL_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_playlists.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_PLAYLIST_DETAIL_ROWS 4u

typedef struct den_ui_playlist_track
{
    const char *number; /* UTF-8, Plex 11, e.g. "01" (NULL omits number) */
    const char *title;  /* UTF-8, Playfair 17 */
    const char *meta;   /* UTF-8, Plex 11, e.g. "Miles Davis - 9:22" */
} den_ui_playlist_track;

typedef struct den_ui_playlist_meta
{
    const char *title;          /* UTF-8, Playfair 17 */
    const char *line1;          /* UTF-8, Plex 11, e.g. "24 tracks - 1h 42m" */
    const char *line2;          /* UTF-8, Plex 11, e.g. "Curated - FLAC 24/96" */
    const den_rgb565 *cover_68; /* optional custom 68x68 RGB565 cover, or NULL */
    uint8_t mosaic_kinds[4];    /* 4 fallback palette indices (0..5) for 2x2 */
} den_ui_playlist_meta;

typedef struct den_ui_playlist_detail
{
    den_ui_playlist_meta meta;
    const den_ui_playlist_track *tracks;
    uint32_t track_count;
    uint32_t selected;
    uint32_t first;
    const char *count_text; /* optional header meta, e.g. "1 / 24" */
    den_ui_room_state room_state;
    uint32_t tracks_base;         /* logical index of tracks[0]; 0 = legacy full array */
    uint32_t tracks_window;       /* tracks[] length; 0 = unbounded from tracks_base */
} den_ui_playlist_detail;

void den_ui_playlist_detail_init(den_ui_playlist_detail *detail,
                                 const den_ui_playlist_meta *meta,
                                 const den_ui_playlist_track *tracks,
                                 uint32_t track_count);

/* Move track selection by delta, clamped to [0, track_count - 1]. */
void den_ui_playlist_detail_move(den_ui_playlist_detail *detail, int32_t delta);

/* Select an explicit track index, clamped, and ensure it is visible. */
void den_ui_playlist_detail_select(den_ui_playlist_detail *detail,
                                   uint32_t index);

/* Handle Centre button: returns 1 and writes *out_track when track_count > 0. */
uint8_t den_ui_playlist_detail_press_center(
    const den_ui_playlist_detail *detail, uint32_t *out_track);

/* Draw the 320x240 Playlist Detail screen into `frame`. */
den_err den_ui_playlist_detail_draw(den_ui_frame *frame,
                                    const den_ui_playlist_detail *detail);

#endif /* DEN_UI_PLAYLIST_DETAIL_H_INCLUDED */
