/* den_ui_playlists.h — DenPod Playlists 3x2 cover/mosaic grid screen (PL3).
 *
 * Header: "Playlists" eyebrow, optional right-aligned count, isometric room,
 *         and 1 px hairline at y = 32.
 * Grid:   3 columns x 2 rows of 68x68 tiles (x = 12, 114, 216; y = 42, 140),
 *         2 px accent selection ring, title and track count below.
 *         When `cover_68` is provided on a playlist item, that custom 68x68
 *         RGB565 cover is drawn; otherwise a 2x2 mosaic of 4 mini covers is
 *         synthesized from `mosaic_kinds`.
 */
#ifndef DEN_UI_PLAYLISTS_H_INCLUDED
#define DEN_UI_PLAYLISTS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_PLAYLISTS_COLS 3u
#define DEN_UI_PLAYLISTS_ROWS 2u
#define DEN_UI_PLAYLISTS_TILE_SIZE 68u

typedef struct den_ui_playlist_item
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *meta;           /* UTF-8, Plex 11, e.g. "24 tracks" */
    const den_rgb565 *cover_68; /* optional custom 68x68 RGB565 cover, or NULL */
    uint8_t mosaic_kinds[4];    /* 4 fallback palette indices (0..5) for 2x2 */
} den_ui_playlist_item;

typedef struct den_ui_playlists
{
    const den_ui_playlist_item *items;
    uint32_t count;
    uint32_t selected;
    uint32_t first_row;         /* top visible row index (3 items per row) */
    const char *count_text;     /* optional header meta, e.g. "8 lists" */
    den_ui_room_state room_state;
    uint8_t ladder_letter;
    uint32_t items_base;        /* logical index of items[0]; 0 = legacy full array */
    uint32_t items_window;      /* items[] length; 0 = unbounded from items_base */
} den_ui_playlists;

void den_ui_playlists_init(den_ui_playlists *playlists,
                           const den_ui_playlist_item *items, uint32_t count);

/* Move selection by delta, clamped to [0, count - 1], and scroll whole rows. */
void den_ui_playlists_move(den_ui_playlists *playlists, int32_t delta);

/* Select an explicit index, clamped, and ensure its row is visible. */
void den_ui_playlists_select(den_ui_playlists *playlists, uint32_t index);

/* Handle Centre button: returns 1 and writes *out_index when count > 0. */
uint8_t den_ui_playlists_press_center(const den_ui_playlists *playlists,
                                      uint32_t *out_index);

/* Draw a 68x68 custom cover when `cover_68 != NULL`, or a 2x2 mosaic from
 * `kinds` (shared with Playlist Detail). */
void den_ui_playlists_draw_mosaic_68(den_ui_frame *frame, uint16_t x,
                                     uint16_t y, const den_rgb565 *cover_68,
                                     const uint8_t kinds[4]);

/* Draw the 320x240 Playlists grid screen into `frame`. */
den_err den_ui_playlists_draw(den_ui_frame *frame,
                              const den_ui_playlists *playlists);

#endif /* DEN_UI_PLAYLISTS_H_INCLUDED */
