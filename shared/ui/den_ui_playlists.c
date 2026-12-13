/* den_ui_playlists.c — DenPod Playlists 3x2 cover/mosaic grid screen (PL3). */
#include "den_ui_playlists.h"
#include "den_ui_list.h"

#define PLAYLISTS_GRID_X0 12u
#define PLAYLISTS_GRID_Y0 42u
#define PLAYLISTS_COL_STEP 102u
#define PLAYLISTS_ROW_STEP 98u
#define PLAYLISTS_TEXT_MAX_W 92u
#define PLAYLISTS_RING_PAD 2u
#define PLAYLISTS_QUAD_SIZE 33u
#define PLAYLISTS_MOSAIC_GAP 2u

/* Windowed lookup: items[k] holds logical index (items_base + k). A logical
 * index outside [items_base, items_base + items_window) has no entry here;
 * items_window == 0 with items_base == 0 is the legacy full array, so
 * items_at(idx) == &items[idx] in that case. */
static const den_ui_playlist_item *playlists_item_at(
    const den_ui_playlists *playlists, uint32_t idx)
{
    uint32_t local;

    if ((playlists == NULL) || (playlists->items == NULL) ||
        (idx < playlists->items_base))
    {
        return NULL;
    }
    local = idx - playlists->items_base;
    if ((playlists->items_window != 0u) && (local >= playlists->items_window))
    {
        return NULL;
    }
    return &playlists->items[local];
}

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void draw_mini_quad_33(den_ui_frame *frame, uint16_t x, uint16_t y,
                              uint8_t kind)
{
    static const uint8_t pal[6][9] = {
        { 0x1Eu, 0x2Du, 0x3Du, 0x2Eu, 0x4Au, 0x62u, 0xE8u, 0xDFu, 0xCEu },
        { 0x2Cu, 0x22u, 0x1Eu, 0x6Bu, 0x34u, 0x23u, 0xEFu, 0xE6u, 0xD8u },
        { 0x1Cu, 0x28u, 0x26u, 0x37u, 0x5Au, 0x53u, 0xE4u, 0xECu, 0xE9u },
        { 0x2Bu, 0x26u, 0x2Du, 0x58u, 0x4Bu, 0x5Cu, 0xEDu, 0xE7u, 0xEEu },
        { 0x2Fu, 0x2Au, 0x22u, 0x75u, 0x65u, 0x4Du, 0xF2u, 0xECu, 0xE1u },
        { 0x24u, 0x29u, 0x2Eu, 0x4Au, 0x58u, 0x66u, 0xEAu, 0xECu, 0xEFu }
    };
    const uint8_t *p = pal[kind % 6u];
    den_rgb565 bg = rgb888_to_565(p[0], p[1], p[2]);
    den_rgb565 mid = rgb888_to_565(p[3], p[4], p[5]);
    den_rgb565 fg = rgb888_to_565(p[6], p[7], p[8]);
    den_ui_rect r;

    den_ui_frame_fill_clipped_rgb(frame, x, y, PLAYLISTS_QUAD_SIZE,
                                  PLAYLISTS_QUAD_SIZE, bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 4u),
                                  (uint16_t)(y + 4u), 25u, 17u, mid);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 11u),
                                  (uint16_t)(y + 8u), 10u, 10u, fg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 15u),
                                  (uint16_t)(y + 12u), 2u, 2u, bg);
    den_ui_frame_fill_clipped_rgb(frame, (uint16_t)(x + 4u),
                                  (uint16_t)(y + 25u), 16u, 2u, fg);

    r.x = (uint16_t)(x + 4u);
    r.y = (uint16_t)(y + 28u);
    r.w = 10u;
    r.h = 2u;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

void den_ui_playlists_draw_mosaic_68(den_ui_frame *frame, uint16_t x,
                                     uint16_t y, const den_rgb565 *cover_68,
                                     const uint8_t kinds[4])
{
    static const uint8_t default_kinds[4] = { 0u, 1u, 2u, 3u };
    const uint8_t *k = (kinds != NULL) ? kinds : default_kinds;
    den_ui_rect bg;
    uint16_t step;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return;
    }
    if (cover_68 != NULL)
    {
        den_ui_albums_draw_cover_68(frame, x, y, cover_68, 0u);
        return;
    }

    bg.x = x;
    bg.y = y;
    bg.w = DEN_UI_PLAYLISTS_TILE_SIZE;
    bg.h = DEN_UI_PLAYLISTS_TILE_SIZE;
    (void)den_ui_fill(frame, bg, DEN_UI_HAIRLINE_ROLE);

    step = (uint16_t)(PLAYLISTS_QUAD_SIZE + PLAYLISTS_MOSAIC_GAP);
    draw_mini_quad_33(frame, x, y, k[0]);
    draw_mini_quad_33(frame, (uint16_t)(x + step), y, k[1]);
    draw_mini_quad_33(frame, x, (uint16_t)(y + step), k[2]);
    draw_mini_quad_33(frame, (uint16_t)(x + step), (uint16_t)(y + step), k[3]);
}

static void draw_selection_ring(den_ui_frame *frame, uint16_t x, uint16_t y)
{
    den_ui_rect r;
    uint16_t outer = (uint16_t)(DEN_UI_PLAYLISTS_TILE_SIZE +
                                2u * PLAYLISTS_RING_PAD);
    uint16_t rx = (uint16_t)(x - PLAYLISTS_RING_PAD);
    uint16_t ry = (uint16_t)(y - PLAYLISTS_RING_PAD);

    r.x = rx;
    r.y = ry;
    r.w = outer;
    r.h = PLAYLISTS_RING_PAD;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = (uint16_t)(y + DEN_UI_PLAYLISTS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.y = ry;
    r.w = PLAYLISTS_RING_PAD;
    r.h = outer;
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);

    r.x = (uint16_t)(x + DEN_UI_PLAYLISTS_TILE_SIZE);
    (void)den_ui_fill(frame, r, DEN_UI_ACCENT);
}

static void sync_first_row(den_ui_playlists *playlists)
{
    den_ui_list_sync_first_row(playlists->count, playlists->selected,
                               &playlists->first_row, DEN_UI_PLAYLISTS_COLS,
                               DEN_UI_PLAYLISTS_ROWS);
}

void den_ui_playlists_init(den_ui_playlists *playlists,
                           const den_ui_playlist_item *items, uint32_t count)
{
    if (playlists == NULL)
    {
        return;
    }
    playlists->items = items;
    playlists->count = count;
    playlists->selected = 0u;
    playlists->first_row = 0u;
    playlists->count_text = NULL;
    playlists->room_state = DEN_UI_ROOM_QUIET;
    playlists->ladder_letter = 0u;
    playlists->items_base = 0u;
    playlists->items_window = 0u;
}

void den_ui_playlists_move(den_ui_playlists *playlists, int32_t delta)
{
    int64_t next;

    if ((playlists == NULL) || (playlists->count == 0u))
    {
        return;
    }
    next = (int64_t)playlists->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)playlists->count)
    {
        next = (int64_t)(playlists->count - 1u);
    }
    playlists->selected = (uint32_t)next;
    sync_first_row(playlists);
}

void den_ui_playlists_select(den_ui_playlists *playlists, uint32_t index)
{
    if ((playlists == NULL) || (playlists->count == 0u))
    {
        return;
    }
    if (index >= playlists->count)
    {
        index = playlists->count - 1u;
    }
    playlists->selected = index;
    sync_first_row(playlists);
}

uint8_t den_ui_playlists_press_center(const den_ui_playlists *playlists,
                                      uint32_t *out_index)
{
    if ((playlists == NULL) || (playlists->count == 0u) ||
        (playlists->selected >= playlists->count))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = playlists->selected;
    }
    return 1u;
}

den_err den_ui_playlists_draw(den_ui_frame *frame,
                              const den_ui_playlists *playlists)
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
    if (playlists == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((playlists->count > 0u) && (playlists->items == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Playlists", playlists->count_text,
                              playlists->room_state);

    if (playlists->count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, PLAYLISTS_GRID_X0, 56,
                               "No playlists", DEN_UI_MUTED);
        return DEN_OK;
    }

    idx = playlists->first_row * DEN_UI_PLAYLISTS_COLS;
    for (row = 0u; row < DEN_UI_PLAYLISTS_ROWS; row++)
    {
        uint16_t y = (uint16_t)(PLAYLISTS_GRID_Y0 + row * PLAYLISTS_ROW_STEP);
        for (col = 0u; col < DEN_UI_PLAYLISTS_COLS; col++)
        {
            uint16_t x;
            const den_ui_playlist_item *item;
            den_ui_role title_role;

            if (idx >= playlists->count)
            {
                break;
            }
            x = (uint16_t)(PLAYLISTS_GRID_X0 + col * PLAYLISTS_COL_STEP);
            item = playlists_item_at(playlists, idx);
            if (item == NULL)
            {
                idx++;
                continue;
            }
            den_ui_playlists_draw_mosaic_68(frame, x, y, item->cover_68,
                                            item->mosaic_kinds);
            if (idx == playlists->selected)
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
                (int16_t)(y + DEN_UI_PLAYLISTS_TILE_SIZE + 13u),
                PLAYLISTS_TEXT_MAX_W, item->title, title_role);
            den_ui_type_draw_clipped(
                frame, DEN_UI_META, x,
                (int16_t)(y + DEN_UI_PLAYLISTS_TILE_SIZE + 25u),
                PLAYLISTS_TEXT_MAX_W, item->meta, DEN_UI_MUTED);
            idx++;
        }
    }

    if (playlists->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, playlists->ladder_letter);
    }
    return DEN_OK;
}
