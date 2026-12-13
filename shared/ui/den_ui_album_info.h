/* den_ui_album_info.h — DenPod Album Info screen (B2: editorial header +
 * full-width tracklist).
 *
 * Top:    "Album" eyebrow, isometric room, 1 px hairline at y = 32.
 * Header: 68x68 cover on the left, album title, artist and two meta lines
 *         on the right, closed by a 1 px hairline at y = 120.
 * List:   full-width 26 px track rows below y = 128 (track number, Playfair 17
 *         title, right-aligned duration), with a 3 px edge mark on the selection.
 */
#ifndef DEN_UI_ALBUM_INFO_H_INCLUDED
#define DEN_UI_ALBUM_INFO_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_ALBUM_INFO_ROWS 4u

typedef struct den_ui_album_track
{
    const char *number;   /* UTF-8, Plex 11, e.g. "1" */
    const char *title;    /* UTF-8, Playfair 17 */
    const char *duration; /* UTF-8, Plex 11, e.g. "9:22" */
} den_ui_album_track;

typedef struct den_ui_album_meta
{
    const char *title;          /* UTF-8, Playfair 17 */
    const char *artist;         /* UTF-8, Plex 11 */
    const char *line1;          /* UTF-8, Plex 11, e.g. "1959 · 5 tracks · 45:44" */
    const char *line2;          /* UTF-8, Plex 11, e.g. "FLAC 24/96 · Columbia" */
    const den_rgb565 *cover_68; /* optional 68x68 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* palette index (0..5) when cover_68 is NULL */
} den_ui_album_meta;

typedef struct den_ui_album_info
{
    den_ui_album_meta meta;
    const den_ui_album_track *tracks;
    uint32_t track_count;
    uint32_t selected;
    uint32_t first;               /* first visible track index */
    den_ui_room_state room_state;
    uint32_t tracks_base;         /* logical index of tracks[0]; 0 = legacy full array */
    uint32_t tracks_window;       /* tracks[] length; 0 = unbounded from tracks_base */
} den_ui_album_info;

void den_ui_album_info_init(den_ui_album_info *info,
                            const den_ui_album_meta *meta,
                            const den_ui_album_track *tracks,
                            uint32_t track_count);

/* Move track selection by delta, clamped to [0, track_count - 1], and slide
 * `first` so the selected track remains inside the 4-row window. */
void den_ui_album_info_move(den_ui_album_info *info, int32_t delta);

/* Select an explicit track index, clamped, and ensure it is visible. */
void den_ui_album_info_select(den_ui_album_info *info, uint32_t index);

/* Handle Centre button: returns 1 and writes *out_track when track_count > 0. */
uint8_t den_ui_album_info_press_center(const den_ui_album_info *info,
                                       uint32_t *out_track);

/* Draw the 320x240 Album Info screen into `frame`. */
den_err den_ui_album_info_draw(den_ui_frame *frame,
                               const den_ui_album_info *info);

#endif /* DEN_UI_ALBUM_INFO_H_INCLUDED */
