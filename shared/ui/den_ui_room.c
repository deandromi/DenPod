/* den_ui_room.c — integer-only rendering of §5.3's Vinyl Corner Studio (L3a-1). */
#include "den_ui_room.h"

static den_rgb565 rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (den_rgb565)((((uint16_t)(r >> 3)) << 11) |
                        (((uint16_t)(g >> 2)) << 5) |
                        ((uint16_t)(b >> 3)));
}

static void fill_clipped_rgb(den_ui_frame *frame, int32_t x, int32_t y,
                             int32_t w, int32_t h, den_rgb565 color)
{
    int32_t cx0 = (int32_t)frame->clip.x;
    int32_t cy0 = (int32_t)frame->clip.y;
    int32_t cx1 = cx0 + (int32_t)frame->clip.w;
    int32_t cy1 = cy0 + (int32_t)frame->clip.h;
    int32_t x0 = (x > cx0) ? x : cx0;
    int32_t y0 = (y > cy0) ? y : cy0;
    int32_t x1 = ((x + w) < cx1) ? (x + w) : cx1;
    int32_t y1 = ((y + h) < cy1) ? (y + h) : cy1;

    if ((x1 > x0) && (y1 > y0))
    {
        den_fb_fill_rect(frame->fb, (uint16_t)x0, (uint16_t)y0,
                         (uint16_t)(x1 - x0), (uint16_t)(y1 - y0), color);
    }
}

static void room_rect_rgb(den_ui_frame *frame, int32_t ox, int32_t oy,
                          int32_t s, int32_t rx, int32_t ry, int32_t rw,
                          int32_t rh, den_rgb565 color)
{
    fill_clipped_rgb(frame, ox + rx * s, oy + ry * s, rw * s, rh * s, color);
}

static void room_rect_role(den_ui_frame *frame, int32_t ox, int32_t oy,
                           int32_t s, int32_t rx, int32_t ry, int32_t rw,
                           int32_t rh, den_ui_role role)
{
    int32_t x = ox + rx * s;
    int32_t y = oy + ry * s;
    int32_t w = rw * s;
    int32_t h = rh * s;

    if ((x >= 0) && (y >= 0) && (w > 0) && (h > 0))
    {
        den_ui_rect r;

        r.x = (uint16_t)x;
        r.y = (uint16_t)y;
        r.w = (uint16_t)w;
        r.h = (uint16_t)h;
        (void)den_ui_fill(frame, r, role);
    }
}

static void room_line_rgb(den_ui_frame *frame, int32_t ox, int32_t oy,
                          int32_t s, int32_t x0, int32_t y0, int32_t x1,
                          int32_t y1, den_rgb565 color)
{
    int32_t dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = (y1 >= y0) ? (y0 - y1) : (y1 - y0);
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;

    for (;;)
    {
        fill_clipped_rgb(frame, ox + x0 * s, oy + y0 * s, s, s, color);
        if ((x0 == x1) && (y0 == y1))
        {
            break;
        }
        {
            int32_t e2 = err + err;
            if (e2 >= dy)
            {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx)
            {
                err += dx;
                y0 += sy;
            }
        }
    }
}

den_err den_ui_room_draw_scaled(den_ui_frame *frame, uint16_t x, uint16_t y,
                                uint8_t scale, den_ui_room_state state)
{
    int32_t ox = (int32_t)x;
    int32_t oy = (int32_t)y;
    int32_t s = (scale == 0u) ? 1 : (int32_t)scale;
    den_rgb565 soft_l = rgb888_to_565(0xF6u, 0xF3u, 0xEDu);
    den_rgb565 soft_r = rgb888_to_565(0xEAu, 0xE4u, 0xD7u);
    den_rgb565 wall_col;
    den_rgb565 state_col;
    den_rgb565 ink_col = rgb888_to_565(0x14u, 0x12u, 0x0Eu);
    den_rgb565 hair_col = rgb888_to_565(0xDAu, 0xD2u, 0xC2u);
    den_rgb565 muted_col = rgb888_to_565(0x6Eu, 0x65u, 0x59u);
    int32_t row;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((uint32_t)state > (uint32_t)DEN_UI_ROOM_ERROR)
    {
        return DEN_ERR_ARGUMENT;
    }

    wall_col = (state == DEN_UI_ROOM_ERROR)
                   ? rgb888_to_565(0x2Eu, 0x5Bu, 0x88u)
                   : ink_col;
    if (state == DEN_UI_ROOM_PLAYING)
    {
        state_col = (frame->palette != NULL)
                        ? frame->palette->rgb[DEN_UI_ACCENT]
                        : rgb888_to_565(0xB4u, 0x55u, 0x2Au);
    }
    else if (state == DEN_UI_ROOM_SYNCING)
    {
        state_col = rgb888_to_565(0x2Eu, 0x6Fu, 0x4Eu);
    }
    else if (state == DEN_UI_ROOM_ERROR)
    {
        state_col = rgb888_to_565(0x2Eu, 0x5Bu, 0x88u);
    }
    else
    {
        state_col = muted_col;
    }

    /* Shaded left & right walls (isometric corner, y = 5..18) */
    for (row = 0; row < 7; row++)
    {
        room_rect_rgb(frame, ox, oy, s, 5 + row, 9 - (row >> 1), 1, 7, soft_l);
        room_rect_rgb(frame, ox, oy, s, 12 + row, 6 + (row >> 1), 1, 7, soft_r);
    }

    /* Vinyl shelf on right wall + 3 record spines */
    room_line_rgb(frame, ox, oy, s, 14, 11, 18, 13, muted_col);
    room_rect_rgb(frame, ox, oy, s, 14, 9, 1, 2, state_col);
    room_rect_rgb(frame, ox, oy, s, 16, 10, 1, 2, ink_col);
    room_rect_rgb(frame, ox, oy, s, 17, 11, 1, 2, muted_col);

    /* Inner corner crease & floor diamond border */
    room_line_rgb(frame, ox, oy, s, 12, 5, 12, 12, hair_col);
    room_line_rgb(frame, ox, oy, s, 5, 16, 12, 20, hair_col);
    room_line_rgb(frame, ox, oy, s, 19, 16, 12, 20, hair_col);

    /* Outer open-top walls */
    room_line_rgb(frame, ox, oy, s, 12, 5, 5, 9, wall_col);
    room_line_rgb(frame, ox, oy, s, 12, 5, 19, 9, wall_col);
    room_line_rgb(frame, ox, oy, s, 5, 9, 5, 16, wall_col);
    room_line_rgb(frame, ox, oy, s, 19, 9, 19, 16, wall_col);

    /* Doorway on upper-left wall */
    room_rect_rgb(frame, ox, oy, s, 7, 10, 2, 5, state_col);
    room_rect_rgb(frame, ox, oy, s, 8, 12, 1, 1,
                  rgb888_to_565(0xFFu, 0xFFu, 0xFFu));

    /* Isometric vinyl record + center label + tonearm on floor */
    room_rect_rgb(frame, ox, oy, s, 9, 15, 7, 3, ink_col);
    room_rect_rgb(frame, ox, oy, s, 10, 14, 5, 5, ink_col);
    room_rect_rgb(frame, ox, oy, s, 11, 16, 3, 1, state_col);
    room_line_rgb(frame, ox, oy, s, 16, 15, 14, 17, state_col);

    /* Double acoustic arcs above when playing */
    if (state == DEN_UI_ROOM_PLAYING)
    {
        room_rect_role(frame, ox, oy, s, 10, 3, 4, 1, DEN_UI_ACCENT);
        room_rect_role(frame, ox, oy, s, 9, 1, 6, 1, DEN_UI_ACCENT);
    }

    return DEN_OK;
}

den_err den_ui_room_draw(den_ui_frame *frame, uint16_t x, uint16_t y,
                         den_ui_room_state state)
{
    return den_ui_room_draw_scaled(frame, x, y, 1u, state);
}
