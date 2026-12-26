/* den_ui_albums.h — DenPod Albums 3x2 cover grid screen (A2).
 *
 * Header: "Albums" eyebrow, optional right-aligned count, isometric room, and
 *         1 px hairline at y = 32.
 * Grid:   3 columns x 2 rows of 68x68 covers on the 4 px grid, with a 2 px
 *         accent selection ring around the active cover and a centred album title below.
 */
#ifndef DEN_UI_ALBUMS_H_INCLUDED
#define DEN_UI_ALBUMS_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_room.h"
#include "den_ui_type.h"

#define DEN_UI_ALBUMS_COLS 3u
#define DEN_UI_ALBUMS_ROWS 2u
#define DEN_UI_ALBUMS_PAGE (DEN_UI_ALBUMS_COLS * DEN_UI_ALBUMS_ROWS)
#define DEN_UI_ALBUMS_COVER_SIZE 68u

typedef struct den_ui_album_item
{
    const char *title;          /* UTF-8, Playfair 12 */
    const char *artist;         /* UTF-8, Plex 11 */
    const den_rgb565 *cover_68; /* optional 68x68 RGB565 cover, or NULL */
    uint8_t cover_kind;         /* palette index (0..5) when cover_68 is NULL */
} den_ui_album_item;

typedef struct den_ui_album_title
{
    const char *text;
    int32_t bearing;
    uint32_t width;
    int32_t short_bearing;
    uint32_t short_width;
    char abbreviated[96];
} den_ui_album_title;

typedef struct den_ui_albums
{
    const den_ui_album_item *items;
    uint32_t count;
    uint32_t selected;
    uint32_t hover_us;
    uint32_t title_step;        /* zero shows the abbreviated label */
    uint32_t title_wait_us;
    const char *marquee_title;
    den_ui_album_title titles[DEN_UI_ALBUMS_PAGE];
    uint32_t first_row;         /* top visible row index (3 items per row) */
    const char *count_text;     /* optional header meta, e.g. "142" */
    den_ui_room_state room_state;
    uint8_t ladder_letter;      /* 0 = hidden, 'A'..'Z' or '#' */
    uint32_t items_base;        /* logical index of items[0]; 0 = legacy full array */
    uint32_t items_window;      /* items[] length; 0 = unbounded from items_base */
} den_ui_albums;

void den_ui_albums_init(den_ui_albums *albums, const den_ui_album_item *items,
                        uint32_t count);

/* Move selection by delta, clamped to [0, count - 1], and scroll whole rows
 * so the selected cover remains in the visible 3x2 window. */
void den_ui_albums_move(den_ui_albums *albums, int32_t delta);

/* Select an explicit index, clamped, and ensure its row is visible. */
void den_ui_albums_select(den_ui_albums *albums, uint32_t index);

/* Handle Centre button: returns 1 and writes *out_index when count > 0. */
uint8_t den_ui_albums_press_center(const den_ui_albums *albums,
                                   uint32_t *out_index);

/* Shared helpers for 68x68 cover art, standard screen header, and A-Z rail. */
void den_ui_audible(den_ui_frame *frame,uint32_t index,uint16_t x,uint16_t y);
void den_ui_albums_draw_cover_68(den_ui_frame *frame, uint16_t x, uint16_t y,
                                 const den_rgb565 *cover_68, uint8_t kind);
void den_ui_albums_draw_header(den_ui_frame *frame, const char *title,
                               const char *right_meta,
                               den_ui_room_state room_state);
void den_ui_albums_draw_az_rail(den_ui_frame *frame, const char *active_label);

/* Invalidate measurements before reusing a window's title storage. */
void den_ui_albums_invalidate_titles(den_ui_albums *albums);

/* Elapsed visible time. Return nonzero only when the label needs repainting. */
int den_ui_albums_tick(den_ui_albums *albums, uint32_t elapsed_us);

/* Draw the 320x240 Albums grid screen into `frame`. */
den_err den_ui_albums_draw(den_ui_frame *frame, den_ui_albums *albums);

/* Shared two-line caption for 68 px artwork. */
void den_ui_albums_caption(den_ui_frame *frame, uint16_t x, uint16_t y,
                           const char *name, const char *meta, den_ui_role role);
#endif /* DEN_UI_ALBUMS_H_INCLUDED */
