/* den_ui_podcasts.c — DenPod Podcasts 3x2 show grid screen (PC1). */
#include "den_ui_podcasts.h"
#include "den_ui_list.h"

#define PC_GRID_X0 12u
#define PC_GRID_Y0 42u
#define PC_COL_STEP 102u
#define PC_ROW_STEP 98u
#define PC_TEXT_MAX_W 92u
#define PC_RING_PAD 2u

static void draw_clipped_text(den_ui_frame *frame, den_ui_style style,
                              uint16_t x, uint16_t y, uint16_t max_w,
                              const char *text, den_ui_role role)
{
    den_ui_rect saved;
    uint16_t right;
    uint16_t s_right;
    uint16_t nx;
    uint16_t nr;
    uint16_t nw;

    if ((text == NULL) || (max_w == 0u))
    {
        return;
    }
    saved = frame->clip;
    right = (uint16_t)(x + max_w);
    s_right = (uint16_t)(saved.x + saved.w);
    nx = (x > saved.x) ? x : saved.x;
    nr = (right < s_right) ? right : s_right;
    nw = (nr > nx) ? (uint16_t)(nr - nx) : 0u;
    den_ui_frame_set_clip(frame, nx, saved.y, nw, saved.h);
    (void)den_ui_type_draw(frame, style, x, (int16_t)y, text, role);
    den_ui_frame_set_clip(frame, saved.x, saved.y, saved.w, saved.h);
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
    uint32_t first_idx;

    if (podcasts->count == 0u)
    {
        podcasts->first_row = 0u;
        return;
    }
    first_idx = podcasts->first_row * DEN_UI_PODCASTS_COLS;
    while (podcasts->selected < first_idx)
    {
        podcasts->first_row--;
        first_idx -= DEN_UI_PODCASTS_COLS;
    }
    /* Distance, not first_idx + a page: the sum wraps in the last page of the
     * index space. See den_ui_albums.c's copy of this arithmetic. */
    while ((podcasts->selected - first_idx) >=
           (DEN_UI_PODCASTS_COLS * DEN_UI_PODCASTS_ROWS))
    {
        podcasts->first_row++;
        first_idx += DEN_UI_PODCASTS_COLS;
    }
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
            item = &podcasts->items[idx];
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
            draw_clipped_text(frame, DEN_UI_BODY, x,
                              (uint16_t)(y + DEN_UI_PODCASTS_TILE_SIZE + 13u),
                              PC_TEXT_MAX_W, item->title, title_role);
            draw_clipped_text(frame, DEN_UI_META, x,
                              (uint16_t)(y + DEN_UI_PODCASTS_TILE_SIZE + 25u),
                              PC_TEXT_MAX_W, item->meta, DEN_UI_MUTED);
            idx++;
        }
    }

    if (podcasts->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, podcasts->ladder_letter);
    }
    return DEN_OK;
}
