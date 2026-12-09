/* den_ui_list.h — §4.1's vertical list: rows, a selection, and a window that
 * scrolls by whole rows.
 *
 * The list owns geometry and nothing else. It does not own the library, it does
 * not own the wheel, and it does not own the screen: it is given an array of
 * two strings per row and a top, and it draws until the viewport runs out. That
 * keeps §4.2's depth rule and §6.2's wheel out of it, and it is what lets the
 * same list be the root, a playlist or the queue.
 *
 * Three selection treatments, because the choice is visual and it is the
 * owner's (§3.2, §14.4). The document settles only that the selection is the
 * whole row:
 *
 *   INK     §5.4 read literally: the row becomes an ink block, text in ground.
 *   ACCENT  the row becomes the accent field — the one saturated block §5.6
 *           allows per screen. This is the shape Roon gives its activity band.
 *   MARK    no block: the title takes the accent and a three-pixel bar sits at
 *           the screen's edge, the way Roon marks the current sidebar row.
 *
 * The row is 26 pixels (§5.4), the title is Playfair 17 and the meta line is
 * Plex 11 on the same baseline. A title longer than its column stops on a glyph
 * boundary; there is no ellipsis because the atlas carries no ellipsis.
 */
#ifndef DEN_UI_LIST_H_INCLUDED
#define DEN_UI_LIST_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_ui_frame.h"
#include "den_ui_type.h"

typedef enum den_ui_selection
{
    DEN_UI_SELECT_INK = 0,
    DEN_UI_SELECT_ACCENT,
    DEN_UI_SELECT_MARK
} den_ui_selection;

typedef struct den_ui_list_item
{
    const char *title; /* UTF-8, Playfair 17 */
    const char *meta;  /* UTF-8, Plex 11, right-aligned; NULL for none */
} den_ui_list_item;

typedef struct den_ui_list
{
    const den_ui_list_item *items;
    uint32_t count;
    uint32_t selected;    /* index into items */
    uint32_t first;       /* the index drawn at `top` */
    uint16_t top;         /* the y of the first row */
    uint8_t selection;    /* den_ui_selection */
    uint8_t meta_style;   /* den_ui_style for the right-hand line */
    uint8_t ladder_letter;/* 0 = hidden, 'A'..'Z' or '#' for §6.5 ladder */
} den_ui_list;

void den_ui_list_init(den_ui_list *list, const den_ui_list_item *items,
                      uint32_t count);

/* Move the selection, clamped to the list. The window does not move; that is
 * den_ui_list_ensure's job and it needs a row count the frame knows. */
void den_ui_list_select(den_ui_list *list, uint32_t index);

/* Slide the window the least distance that shows the selected row, given how
 * many whole rows the viewport holds. This is the arithmetic §6.3's "the list
 * moves, the selection does not" needs, and it is here rather than in a screen
 * because it is geometry. */
void den_ui_list_ensure(den_ui_list *list, uint32_t rows);

/* Slide `first_row` by whole rows of `cols` columns so `selected` falls inside
 * the `cols * rows` window (or resets `first_row` to 0 when `count == 0`). */
void den_ui_list_sync_first_row(uint32_t count, uint32_t selected,
                                uint32_t *first_row, uint32_t cols,
                                uint32_t rows);

/* How many whole rows fit between `top` and the bottom of the frame's viewport. */
uint32_t den_ui_list_rows(const den_ui_frame *frame, uint16_t top);

/* Draw §6.5's 34 px dynamic letter ladder overlay in the right margin when
 * `letter != 0`. */
den_err den_ui_list_draw_ladder(den_ui_frame *frame, uint8_t letter);

/* Draw the window. The row the viewport cuts is drawn cut, which is §5.4's
 * scroll cue: a row showing only its top means there is more below. */
den_err den_ui_list_draw(den_ui_frame *frame, const den_ui_list *list);

#endif /* DEN_UI_LIST_H_INCLUDED */
