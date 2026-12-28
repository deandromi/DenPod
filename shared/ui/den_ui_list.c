/* den_ui_list.c — the rows, the block, and the edge that cuts.
 *
 * Every number here is §5.4's: a 26-pixel row, a 12-pixel margin, a 296-pixel
 * column, 17-pixel names and 11-pixel meta on one baseline. What is not §5.4's
 * is where the baseline sits inside the row — 18 pixels down — and that comes
 * from the atlas: the name's cap is 10 pixels and its descender 3, so 8 pixels
 * of air above the cap and 5 below the descender is the only placement that
 * leaves the row optically centred.
 *
 * The list writes nothing outside the viewport, and it marks only the rows it
 * wrote, because both properties are what §12.16's dirty-row redraw relies on.
 */
#include "den_ui_list.h"

#define UI_ROW_BASELINE 18u /* row top to baseline, from the atlas metrics */
#define UI_META_GAP 8u      /* the least air between a title and its time */

static den_ui_role ui_block_role(uint8_t selection)
{
    if (selection == (uint8_t)DEN_UI_SELECT_ACCENT)
    {
        return DEN_UI_ACCENT;
    }
    return DEN_UI_INK;
}

void den_ui_list_init(den_ui_list *list, const den_ui_list_item *items,
                      uint32_t count)
{
    if (list == NULL)
    {
        return;
    }
    list->items = items;
    list->count = count;
    list->selected = 0u;
    list->first = 0u;
    list->top = (uint16_t)DEN_UI_MARGIN;
    /* The owner chose the mark on 2026-11-28: the accent title and a bar at
     * the edge, not a filled row. The other two stay for the sheets. */
    list->selection = (uint8_t)DEN_UI_SELECT_MARK;
    list->meta_style = (uint8_t)DEN_UI_META;
    list->ladder_letter = 0u;
}

void den_ui_list_select(den_ui_list *list, uint32_t index)
{
    if (list == NULL)
    {
        return;
    }
    if (index < list->count)
    {
        list->selected = index;
    }
}

void den_ui_list_ensure(den_ui_list *list, uint32_t rows)
{
    if ((list == NULL) || (rows == 0u))
    {
        return;
    }
    if (list->selected < list->first)
    {
        list->first = list->selected;
    }
    else if ((list->selected - list->first) >= rows)
    {
        /* The distance, not first + rows: the sum wraps for a window in the
         * last rows of a 32-bit index space, and the wrapped compare would
         * slide the window backwards over a selected row already visible. */
        list->first = (list->selected - rows) + 1u;
    }
}

/* Floor of n over d, with no divide instruction (§1.2): the schoolbook
 * shift-and-subtract over the 32 bits, so the cost is a fixed thirty-two
 * steps however large n is. `d` must not be zero; the caller checks. */
static uint32_t ui_floor_div_u32(uint32_t n, uint32_t d)
{
    uint32_t quotient = 0u;
    uint32_t remainder = 0u;
    int32_t bit;

    for (bit = 31; bit >= 0; bit--)
    {
        remainder = (remainder << 1) | ((n >> (uint32_t)bit) & 1u);
        if (remainder >= d)
        {
            remainder -= d;
            quotient |= (1u << (uint32_t)bit);
        }
    }
    return quotient;
}

void den_ui_list_sync_first_row(uint32_t count, uint32_t selected,
                                uint32_t *first_row, uint32_t cols,
                                uint32_t rows)
{
    uint32_t first_idx;
    uint32_t page;

    if ((first_row == NULL) || (cols == 0u) || (rows == 0u))
    {
        return;
    }
    if (count == 0u)
    {
        *first_row = 0u;
        return;
    }
    first_idx = (*first_row) * cols;
    if (selected < first_idx)
    {
        /* Scrolling up: the old loop stepped down until first_idx reached
         * the greatest whole row at or above selected, which is exactly
         * the row holding selected. */
        *first_row = ui_floor_div_u32(selected, cols);
        return;
    }
    page = cols * rows;
    if ((selected - first_idx) >= page)
    {
        /* Scrolling down past the window: the old loop stepped up until
         * selected fell in the last row shown, so first_row is the row
         * holding selected less the rows above it in the window. The
         * branch guarantees selected >= page, so the row holding it is
         * at least `rows` and the subtraction cannot wrap. */
        *first_row = (ui_floor_div_u32(selected, cols) - rows) + 1u;
    }
}

uint32_t den_ui_list_rows(const den_ui_frame *frame, uint16_t top)
{
    uint32_t bottom;
    uint32_t rows = 0u;
    uint32_t y;

    if ((frame == NULL) || (top >= (uint16_t)DEN_FB_H))
    {
        return 0u;
    }
    bottom = (uint32_t)frame->clip.y + (uint32_t)frame->clip.h;
    y = (uint32_t)top;
    while ((y + (uint32_t)DEN_UI_ROW) <= bottom)
    {
        rows++;
        y += (uint32_t)DEN_UI_ROW;
    }
    return rows;
}

static void ui_row(den_ui_frame *frame, const den_ui_list *list, uint32_t index,
                   uint16_t top, uint16_t visible)
{
    const den_ui_list_item *item = &list->items[index];
    const uint8_t selected = (uint8_t)(index == list->selected);
    const uint16_t column_right = (uint16_t)(DEN_UI_MARGIN + DEN_UI_COLUMN);
    const int16_t baseline = (int16_t)(top + UI_ROW_BASELINE);
    den_ui_role title_role = DEN_UI_INK;
    den_ui_role meta_role = DEN_UI_MUTED;
    uint32_t meta_width = 0u;
    uint32_t available = (uint32_t)DEN_UI_COLUMN;

    if (selected != 0u)
    {
        if (list->selection == (uint8_t)DEN_UI_SELECT_MARK)
        {
            den_ui_rect bar;

            bar.x = 0u;
            bar.y = top;
            bar.w = 3u;
            bar.h = visible;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
            title_role = DEN_UI_ACCENT;
        }
        else
        {
            den_ui_rect block;

            block.x = (uint16_t)DEN_UI_MARGIN;
            block.y = top;
            block.w = (uint16_t)DEN_UI_COLUMN;
            block.h = visible;
            (void)den_ui_fill(frame, block, ui_block_role(list->selection));
            title_role = DEN_UI_GROUND;
            meta_role = DEN_UI_GROUND;
        }
    }

    if ((item->meta != NULL) && (item->meta[0] != '\0'))
    {
        meta_width = den_ui_type_width((den_ui_style)list->meta_style,
                                       item->meta);
        if ((meta_width + UI_META_GAP) < available)
        {
            const uint32_t meta_x = (uint32_t)column_right - meta_width;

            (void)den_ui_type_draw(frame, (den_ui_style)list->meta_style,
                                   (uint16_t)meta_x, baseline,
                                   item->meta, meta_role);
            available -= meta_width + UI_META_GAP;
        }
        else
        {
            available = 0u;
        }
    }

    if ((item->title != NULL) && (available != 0u))
    {
        /* The advance stops on a glyph boundary, but a glyph's ink can overhang
         * its advance by a pixel or two. The clip is what keeps that overhang
         * out of the time: without it a wide final letter is drawn into the gap
         * and the row reads as one run-on string. §3.2 is not involved — this
         * is the viewport doing what a viewport is for.
         *
         * The row's clip is the intersection with the caller's, never a
         * replacement: a list whose top is above the viewport still counts its
         * rows from `first`, and a row that replaced the viewport would draw
         * its title above it and mark rows the viewport never showed. */
        const den_ui_rect saved = frame->clip;
        const uint32_t right = (uint32_t)DEN_UI_MARGIN + available;
        const uint32_t clip_right = (uint32_t)saved.x + (uint32_t)saved.w;
        const uint32_t bottom = (uint32_t)top + (uint32_t)visible;
        const uint32_t clip_bottom = (uint32_t)saved.y + (uint32_t)saved.h;
        const uint16_t nx = (saved.x > (uint16_t)DEN_UI_MARGIN)
                                ? saved.x
                                : (uint16_t)DEN_UI_MARGIN;
        const uint16_t ny = (saved.y > top) ? saved.y : top;
        const uint32_t nr = (right < clip_right) ? right : clip_right;
        const uint32_t nb = (bottom < clip_bottom) ? bottom : clip_bottom;

        frame->clip.x = nx;
        frame->clip.y = ny;
        frame->clip.w = (uint16_t)((nr > nx) ? (nr - nx) : 0u);
        frame->clip.h = (uint16_t)((nb > ny) ? (nb - ny) : 0u);
        (void)den_ui_type_draw_width(frame, DEN_UI_NAME,
                                     (uint16_t)DEN_UI_MARGIN, baseline,
                                     item->title, title_role, available);
        frame->clip = saved;
    }
}

den_err den_ui_list_draw_ladder(den_ui_frame *frame, uint8_t letter)
{
    den_ui_rect box;
    den_ui_rect border;
    char glyph[2];
    uint32_t gw;
    const den_ui_font *font;
    uint16_t gx;
    uint16_t cap;
    int16_t baseline;

    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (letter == 0u)
    {
        return DEN_OK;
    }

    box.x = 262u;
    box.y = 94u;
    box.w = 46u;
    box.h = 48u;
    (void)den_ui_fill(frame, box, DEN_UI_GROUND);

    /* 1 px hairline enclosure + 3 px accent edge bar. */
    border.x = box.x;
    border.y = box.y;
    border.w = box.w;
    border.h = 1u;
    (void)den_ui_fill(frame, border, DEN_UI_HAIRLINE_ROLE);
    border.y = (uint16_t)(((uint32_t)box.y + (uint32_t)box.h) - 1u);
    (void)den_ui_fill(frame, border, DEN_UI_HAIRLINE_ROLE);
    border.x = (uint16_t)(((uint32_t)box.x + (uint32_t)box.w) - 1u);
    border.y = box.y;
    border.w = 1u;
    border.h = box.h;
    (void)den_ui_fill(frame, border, DEN_UI_HAIRLINE_ROLE);

    border.x = box.x;
    border.y = box.y;
    border.w = 3u;
    border.h = box.h;
    (void)den_ui_fill(frame, border, DEN_UI_ACCENT);

    glyph[0] = (char)letter;
    glyph[1] = '\0';
    den_ui_style style = DEN_UI_DISPLAY;
    unsigned reveal=frame->motion.wheel ?
        den_ui_ease(frame->motion.sampled-frame->motion.wheel_at,DEN_UI_SELECT) : 256u;
    gw = den_ui_type_width(style, glyph);
    font = den_ui_type_font(style);
    cap = (font != NULL) ? (uint16_t)font->cap : 24u;
    {
        uint32_t inner_w = (uint32_t)box.w - 4u;
        gx = (gw < inner_w)
                 ? (uint16_t)((uint32_t)box.x + 3u + ((inner_w - gw) >> 1))
                 : (uint16_t)((uint32_t)box.x + 4u);
    }
    baseline =
        (int16_t)((uint32_t)box.y + (((uint32_t)box.h + (uint32_t)cap) >> 1));
    if (reveal<256u)
        den_ui_type_ladder(frame,letter,gx,baseline,reveal);
    else
        (void)den_ui_type_draw(frame, style, gx, baseline, glyph,DEN_UI_ACCENT);
    den_ui_fade(frame,box,112u+((reveal*144u)>>8));
    return DEN_OK;
}

den_err den_ui_list_draw(den_ui_frame *frame, const den_ui_list *list)
{
    uint32_t bottom;
    uint32_t index;

    if ((frame == NULL) || (frame->fb == NULL) || (frame->palette == NULL)
        || (list == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((list->items == NULL) || (list->count == 0u))
    {
        return DEN_OK;
    }
    if (list->first >= list->count)
    {
        return DEN_ERR_ARGUMENT;
    }

    bottom = (uint32_t)frame->clip.y + (uint32_t)frame->clip.h;
    {
        /* Active wheel-scroll glide: rows ride the shared row offset, which
         * is 0 at rest, so a settled list draws exactly as before. The
         * shifted top is signed so an upward glide can never wrap a row
         * back into the panel; a row glided above the top is simply not
         * drawn while it leaves. */
        const int slide = den_ui_row_offset(&frame->motion);

        for (index = list->first; index < list->count; index++)
        {
            const uint32_t top = (uint32_t)list->top
                                 + ((index - list->first) * (uint32_t)DEN_UI_ROW);
            const int32_t shifted = (int32_t)top + slide;
            uint32_t visible;

            if (shifted >= (int32_t)bottom)
            {
                break;
            }
            if (shifted < 0)
            {
                continue;
            }
            visible = bottom - (uint32_t)shifted;
            if (visible > (uint32_t)DEN_UI_ROW)
            {
                visible = (uint32_t)DEN_UI_ROW;
            }
            ui_row(frame, list, index, (uint16_t)shifted, (uint16_t)visible);
        }
    }
    if (list->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, list->ladder_letter);
    }
    return DEN_OK;
}
