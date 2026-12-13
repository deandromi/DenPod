/* den_ui_podcasts.c — DenPod Podcasts 3x2 show grid screen (PC1). */
#include "den_ui_podcasts.h"
#include "den_ui_list.h"

#define PC_GRID_X0 12u
#define PC_GRID_Y0 42u
#define PC_COL_STEP 102u
#define PC_ROW_STEP 98u
#define PC_TEXT_MAX_W 92u
#define PC_RING_PAD 2u

/* Windowed lookup: items[k] holds logical index (items_base + k). A logical
 * index outside [items_base, items_base + items_window) has no entry here;
 * items_window == 0 with items_base == 0 is the legacy full array, so
 * items_at(idx) == &items[idx] in that case. */
static const den_ui_podcast_item *podcasts_item_at(
    const den_ui_podcasts *podcasts, uint32_t idx)
{
    uint32_t local;

    if ((podcasts == NULL) || (podcasts->items == NULL) ||
        (idx < podcasts->items_base))
    {
        return NULL;
    }
    local = idx - podcasts->items_base;
    if ((podcasts->items_window != 0u) && (local >= podcasts->items_window))
    {
        return NULL;
    }
    return &podcasts->items[local];
}

static void draw_selection_ring(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    uint16_t outer = (uint16_t)(DEN_UI_PODCASTS_TILE_SIZE + 2u * PC_RING_PAD);
    uint16_t rx = (uint16_t)(x - PC_RING_PAD);
    uint16_t ry = (uint16_t)(y - PC_RING_PAD);

    r.x = rx;
    r.y = ry;
    r.w = outer;
    r.h = PC_RING_PAD;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = (uint16_t)(y + DEN_UI_PODCASTS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = ry;
    r.w = PC_RING_PAD;
    r.h = outer;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.x = (uint16_t)(x + DEN_UI_PODCASTS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void sync_first_row(den_ui_podcasts *podcasts)
{
    den_ui_list_sync_first_row(podcasts->count, podcasts->selected,
                               &podcasts->first_row, DEN_UI_PODCASTS_COLS,
                               DEN_UI_PODCASTS_ROWS);
}

void den_ui_podcasts_init(den_ui_podcasts *podcasts,
                          const den_ui_podcast_item *items, uint32_t count)
{
    if (podcasts == NULL)
    {
        return;
    }
    podcasts->items = items;
    podcasts->count = count;
    podcasts->selected = 0u;
    podcasts->first_row = 0u;
    podcasts->count_text = NULL;
    podcasts->room_state = DEN_UI_ROOM_QUIET;
    podcasts->ladder_letter = 0u;
    podcasts->items_base = 0u;
    podcasts->items_window = 0u;
}

void den_ui_podcasts_move(den_ui_podcasts *podcasts, int32_t delta)
{
    int64_t next;

    if ((podcasts == NULL) || (podcasts->count == 0u))
    {
        return;
    }
    next = (int64_t)podcasts->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)podcasts->count)
    {
        next = (int64_t)(podcasts->count - 1u);
    }
    podcasts->selected = (uint32_t)next;
    sync_first_row(podcasts);
}

void den_ui_podcasts_select(den_ui_podcasts *podcasts, uint32_t index)
{
    if ((podcasts == NULL) || (podcasts->count == 0u))
    {
        return;
    }
    if (index >= podcasts->count)
    {
        index = podcasts->count - 1u;
    }
    podcasts->selected = index;
    sync_first_row(podcasts);
}

uint8_t den_ui_podcasts_press_center(const den_ui_podcasts *podcasts,
                                     uint32_t *out_index)
{
    if ((podcasts == NULL) || (podcasts->count == 0u) ||
        (podcasts->selected >= podcasts->count))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = podcasts->selected;
    }
    return 1u;
}

den_err den_ui_podcasts_draw(den_ui_frame *frame,
                             const den_ui_podcasts *podcasts)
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
    if (podcasts == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((podcasts->count > 0u) && (podcasts->items == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Podcasts", podcasts->count_text,
                              podcasts->room_state);

    if (podcasts->count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, PC_GRID_X0, 56,
                               "No podcasts", DEN_UI_MUTED);
        return DEN_OK;
    }

    idx = podcasts->first_row * DEN_UI_PODCASTS_COLS;
    for (row = 0u; row < DEN_UI_PODCASTS_ROWS; row++)
    {
        uint16_t y = (uint16_t)(PC_GRID_Y0 + row * PC_ROW_STEP);
        for (col = 0u; col < DEN_UI_PODCASTS_COLS; col++)
        {
            uint16_t x;
            const den_ui_podcast_item *item;
            den_ui_role title_role;

            if (idx >= podcasts->count)
            {
                break;
            }
            x = (uint16_t)(PC_GRID_X0 + col * PC_COL_STEP);
            item = podcasts_item_at(podcasts, idx);
            if (item == NULL)
            {
                idx++;
                continue;
            }
            den_ui_albums_draw_cover_68(frame, x, y, item->cover_68,
                                        item->cover_kind);
            if (item->has_unplayed != 0u)
            {
                den_ui_rect dot;

                dot.x = (uint16_t)(x + DEN_UI_PODCASTS_TILE_SIZE - 8u);
                dot.y = (uint16_t)(y + 4u);
                dot.w = 4u;
                dot.h = 4u;
                (void)den_ui_fill(frame, dot, DEN_UI_ACCENT);
            }
            if (idx == podcasts->selected)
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
                (int16_t)(y + DEN_UI_PODCASTS_TILE_SIZE + 13u), PC_TEXT_MAX_W,
                item->title, title_role);
            den_ui_type_draw_clipped(
                frame, DEN_UI_META, x,
                (int16_t)(y + DEN_UI_PODCASTS_TILE_SIZE + 25u), PC_TEXT_MAX_W,
                item->meta, DEN_UI_MUTED);
            idx++;
        }
    }

    if (podcasts->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, podcasts->ladder_letter);
    }
    return DEN_OK;
}
