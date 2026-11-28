/* den_ui_room.c — integer Bresenham rendering of §5.3's isometric room. */
#include "den_ui_room.h"

static void ui_room_line(den_ui_frame *frame, int32_t x0, int32_t y0,
                         int32_t x1, int32_t y1, den_ui_role role)
{
    int32_t dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = (y1 >= y0) ? (y0 - y1) : (y1 - y0); /* negative abs(dy) */
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;

    for (;;)
    {
        if ((x0 >= 0) && (y0 >= 0))
        {
            den_ui_rect px;
            px.x = (uint16_t)x0;
            px.y = (uint16_t)y0;
            px.w = 1u;
            px.h = 1u;
            (void)den_ui_fill(frame, px, role);
        }
        if ((x0 == x1) && (y0 == y1))
        {
            break;
        }
        {
            int32_t e2 = err << 1;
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

den_err den_ui_room_draw(den_ui_frame *frame, uint16_t x, uint16_t y,
                         den_ui_room_state state)
{
    int32_t ox;
    int32_t oy;
    den_ui_role wall_role;
    den_ui_role door_role;

    if ((frame == NULL) || (frame->fb == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((uint32_t)state > (uint32_t)DEN_UI_ROOM_ERROR)
    {
        return DEN_ERR_ARGUMENT;
    }

    ox = (int32_t)x;
    oy = (int32_t)y;
    wall_role = (state == DEN_UI_ROOM_ERROR) ? DEN_UI_ACCENT : DEN_UI_MUTED;
    door_role = (state == DEN_UI_ROOM_QUIET) ? DEN_UI_MUTED : DEN_UI_ACCENT;

    /* Isometric open-top walls & floor */
    ui_room_line(frame, ox + 12, oy + 5,  ox + 4,  oy + 10, wall_role);
    ui_room_line(frame, ox + 12, oy + 5,  ox + 20, oy + 10, wall_role);
    ui_room_line(frame, ox + 4,  oy + 10, ox + 4,  oy + 18, wall_role);
    ui_room_line(frame, ox + 20, oy + 10, ox + 20, oy + 18, wall_role);
    ui_room_line(frame, ox + 12, oy + 5,  ox + 12, oy + 14, wall_role);
    ui_room_line(frame, ox + 4,  oy + 18, ox + 12, oy + 14, wall_role);
    ui_room_line(frame, ox + 20, oy + 18, ox + 12, oy + 14, wall_role);
    ui_room_line(frame, ox + 4,  oy + 18, ox + 12, oy + 23, wall_role);
    ui_room_line(frame, ox + 20, oy + 18, ox + 12, oy + 23, wall_role);

    /* Doorway on front-left edge */
    ui_room_line(frame, ox + 7, oy + 20, ox + 7,  oy + 14, door_role);
    ui_room_line(frame, ox + 7, oy + 14, ox + 10, oy + 16, door_role);
    ui_room_line(frame, ox + 10, oy + 16, ox + 10, oy + 22, door_role);

    if (state == DEN_UI_ROOM_PLAYING)
    {
        den_ui_rect dot1;
        den_ui_rect dot2;
        dot1.x = (uint16_t)(x + 11u);
        dot1.y = (uint16_t)(y + 2u);
        dot1.w = 2u;
        dot1.h = 2u;
        dot2.x = (uint16_t)(x + 15u);
        dot2.y = (uint16_t)y;
        dot2.w = 1u;
        dot2.h = 1u;
        (void)den_ui_fill(frame, dot1, DEN_UI_ACCENT);
        (void)den_ui_fill(frame, dot2, DEN_UI_ACCENT);
    }

    return DEN_OK;
}
