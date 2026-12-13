/* den_ui_audiobooks.c — DenPod Audiobooks 3x2 book grid screen (AB1). */
#include "den_ui_audiobooks.h"
#include "den_ui_list.h"

#define AB_GRID_X0 12u
#define AB_GRID_Y0 42u
#define AB_COL_STEP 102u
#define AB_ROW_STEP 98u
#define AB_TEXT_MAX_W 92u
#define AB_RING_PAD 2u

/* Windowed lookup: items[k] holds logical index (items_base + k). A logical
 * index outside [items_base, items_base + items_window) has no entry here;
 * items_window == 0 with items_base == 0 is the legacy full array, so
 * items_at(idx) == &items[idx] in that case. */
static const den_ui_audiobook_item *audiobooks_item_at(
    const den_ui_audiobooks *books, uint32_t idx)
{
    uint32_t local;

    if ((books == NULL) || (books->items == NULL) ||
        (idx < books->items_base))
    {
        return NULL;
    }
    local = idx - books->items_base;
    if ((books->items_window != 0u) && (local >= books->items_window))
    {
        return NULL;
    }
    return &books->items[local];
}

static void draw_selection_ring(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    uint16_t outer = (uint16_t)(DEN_UI_AUDIOBOOKS_TILE_SIZE + 2u * AB_RING_PAD);
    uint16_t rx = (uint16_t)(x - AB_RING_PAD);
    uint16_t ry = (uint16_t)(y - AB_RING_PAD);

    r.x = rx;
    r.y = ry;
    r.w = outer;
    r.h = AB_RING_PAD;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = (uint16_t)(y + DEN_UI_AUDIOBOOKS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = ry;
    r.w = AB_RING_PAD;
    r.h = outer;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.x = (uint16_t)(x + DEN_UI_AUDIOBOOKS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void draw_progress_bar(den_ui_frame *frame, uint16_t x, uint16_t y,
                              uint16_t w, uint8_t progress_255)
{
    den_ui_rect r;
    uint16_t fill_w;

    if (progress_255 == 0u)
    {
        return;
    }
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_HAIRLINE_ROLE);

    fill_w = (progress_255 == 255u)
                 ? w
                 : (uint16_t)(((uint32_t)w * (uint32_t)progress_255) >> 8);
    if (fill_w == 0u)
    {
        fill_w = 1u;
    }
    r.w = fill_w;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void sync_first_row(den_ui_audiobooks *books)
{
    den_ui_list_sync_first_row(books->count, books->selected, &books->first_row,
                               DEN_UI_AUDIOBOOKS_COLS, DEN_UI_AUDIOBOOKS_ROWS);
}

void den_ui_audiobooks_init(den_ui_audiobooks *books,
                            const den_ui_audiobook_item *items, uint32_t count)
{
    if (books == NULL)
    {
        return;
    }
    books->items = items;
    books->count = count;
    books->selected = 0u;
    books->first_row = 0u;
    books->count_text = NULL;
    books->room_state = DEN_UI_ROOM_QUIET;
    books->ladder_letter = 0u;
    books->items_base = 0u;
    books->items_window = 0u;
}

void den_ui_audiobooks_move(den_ui_audiobooks *books, int32_t delta)
{
    int64_t next;

    if ((books == NULL) || (books->count == 0u))
    {
        return;
    }
    next = (int64_t)books->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)books->count)
    {
        next = (int64_t)(books->count - 1u);
    }
    books->selected = (uint32_t)next;
    sync_first_row(books);
}

void den_ui_audiobooks_select(den_ui_audiobooks *books, uint32_t index)
{
    if ((books == NULL) || (books->count == 0u))
    {
        return;
    }
    if (index >= books->count)
    {
        index = books->count - 1u;
    }
    books->selected = index;
    sync_first_row(books);
}

uint8_t den_ui_audiobooks_press_center(const den_ui_audiobooks *books,
                                       uint32_t *out_index)
{
    if ((books == NULL) || (books->count == 0u) ||
        (books->selected >= books->count))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = books->selected;
    }
    return 1u;
}

den_err den_ui_audiobooks_draw(den_ui_frame *frame,
                               const den_ui_audiobooks *books)
{
    den_ui_rect full;
    uint32_t row;
    uint32_t col;
    uint32_t idx;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (books == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((books->count > 0u) && (books->items == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Audiobooks", books->count_text,
                              books->room_state);

    if (books->count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, AB_GRID_X0, 56,
                               "No audiobooks", DEN_UI_MUTED);
        return DEN_OK;
    }

    idx = books->first_row * DEN_UI_AUDIOBOOKS_COLS;
    for (row = 0u; row < DEN_UI_AUDIOBOOKS_ROWS; row++)
    {
        uint16_t y = (uint16_t)(AB_GRID_Y0 + row * AB_ROW_STEP);
        for (col = 0u; col < DEN_UI_AUDIOBOOKS_COLS; col++)
        {
            uint16_t x;
            const den_ui_audiobook_item *item;
            den_ui_role title_role;

            if (idx >= books->count)
            {
                break;
            }
            x = (uint16_t)(AB_GRID_X0 + col * AB_COL_STEP);
            item = audiobooks_item_at(books, idx);
            if (item == NULL)
            {
                idx++;
                continue;
            }
            den_ui_albums_draw_cover_68(frame, x, y, item->cover_68,
                                        item->cover_kind);
            draw_progress_bar(frame, x,
                              (uint16_t)(y + DEN_UI_AUDIOBOOKS_TILE_SIZE - 2u),
                              DEN_UI_AUDIOBOOKS_TILE_SIZE, item->progress_255);
            if (idx == books->selected)
            {
                draw_selection_ring(frame, x, y);
                title_role = DEN_UI_ACCENT;
            }
            else
            {
                title_role = DEN_UI_INK;
            }
            den_ui_type_draw_clipped(
                frame, DEN_UI_BODY, x,
                (int16_t)(y + DEN_UI_AUDIOBOOKS_TILE_SIZE + 13u),
                AB_TEXT_MAX_W, item->title, title_role);
            den_ui_type_draw_clipped(
                frame, DEN_UI_META, x,
                (int16_t)(y + DEN_UI_AUDIOBOOKS_TILE_SIZE + 25u),
                AB_TEXT_MAX_W, item->author, DEN_UI_MUTED);
            idx++;
        }
    }

    if (books->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, books->ladder_letter);
    }
    return DEN_OK;
}
