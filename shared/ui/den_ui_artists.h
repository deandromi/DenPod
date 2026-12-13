/* den_ui_artists.h — DenPod Artists 3x2 monogram grid with A-Z rail (AR3).
 *
 * Header: "Artists" eyebrow, optional count right-aligned, isometric room,
 *         and 1 px hairline at y = 32.
 * Grid:   3 columns x 2 rows of 68x68 warm linen monogram tiles (x = 12, 102,
 *         192), 2 px accent selection ring, name and album count below.
 * Rail:   A-Z anchor rail on the right (hairline at x = 286, letters at 298).
 */
#ifndef DEN_UI_ARTISTS_H_INCLUDED
#define DEN_UI_ARTISTS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_albums.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_ARTISTS_COLS 3u
#define DEN_UI_ARTISTS_ROWS 2u
#define DEN_UI_ARTISTS_TILE_SIZE 68u

typedef struct den_ui_artist_item
{
    const char *name;     /* UTF-8, Playfair 12 */
    const char *meta;     /* UTF-8, Plex 11, e.g. "4 albums" */
    const char *monogram; /* optional 1-2 char monogram, or NULL to derive */
} den_ui_artist_item;

typedef struct den_ui_artists
{
    const den_ui_artist_item *items;
    uint32_t count;
    uint32_t selected;
    uint32_t first_row;
    const char *count_text;
    den_ui_room_state room_state;
    uint8_t ladder_letter;
    uint32_t items_base;        /* logical index of items[0]; 0 = legacy full array */
    uint32_t items_window;      /* items[] length; 0 = unbounded from items_base */
} den_ui_artists;

void den_ui_artists_init(den_ui_artists *artists,
                         const den_ui_artist_item *items, uint32_t count);

/* Move selection by delta, clamped to [0, count - 1], and scroll whole rows. */
void den_ui_artists_move(den_ui_artists *artists, int32_t delta);

/* Select an explicit index, clamped, and ensure its row is visible. */
void den_ui_artists_select(den_ui_artists *artists, uint32_t index);

/* Handle Centre button: returns 1 and writes *out_index when count > 0. */
uint8_t den_ui_artists_press_center(const den_ui_artists *artists,
                                    uint32_t *out_index);

/* Draw a 68x68 warm linen monogram tile (shared with Artist Detail). */
void den_ui_artists_draw_tile_68(den_ui_frame *frame, uint16_t x, uint16_t y,
                                 const char *monogram, const char *name,
                                 uint8_t accent);

/* Draw the 320x240 Artists grid screen into `frame`. */
den_err den_ui_artists_draw(den_ui_frame *frame, const den_ui_artists *artists);

#endif /* DEN_UI_ARTISTS_H_INCLUDED */
