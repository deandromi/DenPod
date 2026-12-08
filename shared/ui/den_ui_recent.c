/* den_ui_recent.c — DenPod Recently added editorial list screen (RA2). */
#include "den_ui_recent.h"
#include "den_ui_list.h"

#define RECENT_MARGIN 12u
#define RECENT_Y0 42u
#define RECENT_STEP 33u
#define RECENT_COVER_SIZE 20u
#define RECENT_TITLE_X 42u

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void fill_clipped_rgb(den_ui_frame *frame, uint16_t x, uint16_t y,
                             uint16_t w, uint16_t h, den_rgb565 color)
{
    uint16_t x0 = x;
    uint16_t y0 = y;
    uint16_t x1 = (uint16_t)(x + w);
    uint16_t y1 = (uint16_t)(y + h);
    uint16_t cx1 = (uint16_t)(frame->clip.x + frame->clip.w);
    uint16_t cy1 = (uint16_t)(frame->clip.y + frame->clip.h);

    if (x0 < frame->clip.x)
    {
        x0 = frame->clip.x;
    }
    if (y0 < frame->clip.y)
    {
        y0 = frame->clip.y;
    }
    if (x1 > cx1)
    {
        x1 = cx1;
    }
    if (y1 > cy1)
    {
        y1 = cy1;
    }
    if ((x1 > x0) && (y1 > y0))
    {
        den_fb_fill_rect(frame->fb, x0, y0, (uint16_t)(x1 - x0),
                         (uint16_t)(y1 - y0), color);
    }
}

static void draw_mini_cover_20(den_ui_frame *frame, uint16_t x, uint16_t y,
                               const den_rgb565 *cover_20, uint8_t kind)
{
    static const uint8_t pal[6][9] = {
        { 0x1Eu, 0x2Du, 0x3Du, 0x2Eu, 0x4Au, 0x62u, 0xE8u, 0xDFu, 0xCEu },
        { 0x2Cu, 0x22u, 0x1Eu, 0x6Bu, 0x34u, 0x23u, 0xEFu, 0xE6u, 0xD8u },
        { 0x1Cu, 0x28u, 0x26u, 0x37u, 0x5Au, 0x53u, 0xE4u, 0xECu, 0xE9u },
        { 0x2Bu, 0x26u, 0x2Du, 0x58u, 0x4Bu, 0x5Cu, 0xEDu, 0xE7u, 0xEEu },
        { 0x2Fu, 0x2Au, 0x22u, 0x75u, 0x65u, 0x4Du, 0xF2u, 0xECu, 0xE1u },
        { 0x24u, 0x29u, 0x2Eu, 0x4Au, 0x58u, 0x66u, 0xEAu, 0xECu, 0xEFu }
    };
    const uint8_t *p;
    den_rgb565 bg;
    den_rgb565 mid;
    den_rgb565 fg;

    if (cover_20 != NULL)
    {
        uint16_t row;
        uint16_t col;
        uint16_t cx1 = (uint16_t)(frame->clip.x + frame->clip.w);
        uint16_t cy1 = (uint16_t)(frame->clip.y + frame->clip.h);

        for (row = 0u; row < RECENT_COVER_SIZE; row++)
        {
            uint16_t py = (uint16_t)(y + row);
            if ((py < frame->clip.y) || (py >= cy1) || (py >= DEN_FB_H))
            {
                continue;
            }
            for (col = 0u; col < RECENT_COVER_SIZE; col++)
            {
                uint16_t px = (uint16_t)(x + col);
                if ((px < frame->clip.x) || (px >= cx1) || (px >= DEN_FB_W))
                {
                    continue;
                }
                den_fb_fill_rect(
                    frame->fb, px, py, 1u, 1u,
                    cover_20[((uint32_t)row * RECENT_COVER_SIZE) + col]);
            }
        }
        return;
    }

    p = pal[kind % 6u];
    bg = rgb888_to_565(p[0], p[1], p[2]);
    mid = rgb888_to_565(p[3], p[4], p[5]);
    fg = rgb888_to_565(p[6], p[7], p[8]);
    fill_clipped_rgb(frame, x, y, RECENT_COVER_SIZE, RECENT_COVER_SIZE, bg);
    fill_clipped_rgb(frame, (uint16_t)(x + 3u), (uint16_t)(y + 3u), 14u, 10u,
                     mid);
    fill_clipped_rgb(frame, (uint16_t)(x + 7u), (uint16_t)(y + 5u), 6u, 6u,
                     fg);
    fill_clipped_rgb(frame, (uint16_t)(x + 3u), (uint16_t)(y + 15u), 9u, 2u,
                     fg);
}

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

static void sync_first(den_ui_recent *recent)
{
    if (recent->count == 0u)
    {
        recent->first = 0u;
        return;
    }
    if (recent->selected < recent->first)
    {
        recent->first = recent->selected;
    }
    if ((recent->selected - recent->first) >= DEN_UI_RECENT_ROWS)
    {
        recent->first = recent->selected - DEN_UI_RECENT_ROWS + 1u;
    }
}

void den_ui_recent_init(den_ui_recent *recent, const den_ui_recent_item *items,
                        uint32_t count)
{
    if (recent == NULL)
    {
        return;
    }
    recent->items = items;
    recent->count = count;
    recent->selected = 0u;
    recent->first = 0u;
    recent->count_text = NULL;
    recent->room_state = DEN_UI_ROOM_QUIET;
    recent->ladder_letter = 0u;
}

void den_ui_recent_move(den_ui_recent *recent, int32_t delta)
{
    int64_t next;

    if ((recent == NULL) || (recent->count == 0u))
    {
        return;
    }
    next = (int64_t)recent->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)recent->count)
    {
        next = (int64_t)(recent->count - 1u);
    }
    recent->selected = (uint32_t)next;
    sync_first(recent);
}

void den_ui_recent_select(den_ui_recent *recent, uint32_t index)
{
    if ((recent == NULL) || (recent->count == 0u))
    {
        return;
    }
    if (index >= recent->count)
    {
        index = recent->count - 1u;
    }
    recent->selected = index;
    sync_first(recent);
}

uint8_t den_ui_recent_press_center(const den_ui_recent *recent,
                                   uint32_t *out_index)
{
    if ((recent == NULL) || (recent->count == 0u) ||
        (recent->selected >= recent->count))
    {
        return 0u;
    }
    if (out_index != NULL)
    {
        *out_index = recent->selected;
    }
    return 1u;
}

den_err den_ui_recent_draw(den_ui_frame *frame, const den_ui_recent *recent)
{
    den_ui_rect full;
    uint32_t row;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (recent == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((recent->count > 0u) && (recent->items == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Recently added", recent->count_text,
                              recent->room_state);

    if (recent->count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, RECENT_MARGIN, 56,
                               "No recent albums", DEN_UI_MUTED);
        return DEN_OK;
    }

    for (row = 0u; row < DEN_UI_RECENT_ROWS; row++)
    {
        uint32_t idx = recent->first + row;
        uint16_t y = (uint16_t)(RECENT_Y0 + row * RECENT_STEP);
        const den_ui_recent_item *item;
        uint32_t meta_w = 0u;
        uint16_t title_max_w;
        den_ui_role title_role;

        if (idx >= recent->count)
        {
            break;
        }
        item = &recent->items[idx];
        title_role = (idx == recent->selected) ? DEN_UI_ACCENT : DEN_UI_INK;

        if (idx == recent->selected)
        {
            den_ui_rect bar;

            bar.x = 0u;
            bar.y = (uint16_t)(y + 3u);
            bar.w = 3u;
            bar.h = 22u;
            (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
        }

        draw_mini_cover_20(frame, RECENT_MARGIN, (uint16_t)(y + 4u),
                           item->cover_20, item->cover_kind);

        if (item->meta != NULL)
        {
            meta_w = den_ui_type_width(DEN_UI_META, item->meta);
            if (meta_w < (DEN_FB_W - RECENT_TITLE_X - 24u))
            {
                uint16_t mx = (uint16_t)(DEN_FB_W - RECENT_MARGIN - meta_w);
                (void)den_ui_type_draw(frame, DEN_UI_META, mx,
                                       (int16_t)(y + 18u), item->meta,
                                       DEN_UI_MUTED);
            }
        }

        title_max_w = ((meta_w > 0u) && (meta_w < (DEN_FB_W - RECENT_TITLE_X - 24u)))
                          ? (uint16_t)(DEN_FB_W - RECENT_MARGIN - meta_w -
                                       RECENT_TITLE_X - 8u)
                          : (uint16_t)(DEN_FB_W - RECENT_MARGIN - RECENT_TITLE_X);
        draw_clipped_text(frame, DEN_UI_NAME, RECENT_TITLE_X,
                          (uint16_t)(y + 19u), title_max_w, item->title,
                          title_role);
    }

    if (recent->ladder_letter != 0u)
    {
        (void)den_ui_list_draw_ladder(frame, recent->ladder_letter);
    }
    return DEN_OK;
}
