/* den_ui_battery.c — the header battery icon. Every pixel goes through
 * den_ui_fill, so the frame clip decides what survives. */
#include "den_ui_battery.h"

/* 6x8 lightning bolt, one byte per row, bit 5 leftmost. Drawn at
 * x=262..267, y=12..19, centred on the inner cavity. */
static const uint8_t den_ui_battery_bolt[8] = {
    0x0Cu, /* 001100 */
    0x0Eu, /* 001110 */
    0x1Eu, /* 011110 */
    0x0Cu, /* 001100 */
    0x18u, /* 011000 */
    0x18u, /* 011000 */
    0x08u, /* 001000 */
    0x08u  /* 001000 */
};

static den_err den_ui_battery_fill(den_ui_frame *frame, uint16_t x,
                                   uint16_t y, uint16_t w, uint16_t h,
                                   den_ui_role role)
{
    den_ui_rect rect;

    rect.x = x;
    rect.y = y;
    rect.w = w;
    rect.h = h;
    return den_ui_fill(frame, rect, role);
}

den_err den_ui_battery_draw(const den_ui_frame *frame,
                            uint8_t percent_255, uint8_t charging)
{
    /* den_ui_fill updates the frame's counters, so drawing needs the
     * mutable frame the fb pointee already is; the caller's frame object
     * is the one that was bound. */
    den_ui_frame *draw_frame;
    uint32_t fill_w;
    den_ui_role outline_role;
    den_ui_role fill_role;
    den_err err;
    uint32_t bx;
    uint32_t by;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((frame->fb == NULL) || (frame->fb->pixels == NULL))
    {
        return DEN_ERR_STATE;
    }
    draw_frame = (den_ui_frame *)frame;

    fill_w = (((uint32_t)percent_255 * 16u) + 128u) >> 8;
    if (fill_w > 16u)
    {
        fill_w = 16u;
    }
    if ((percent_255 > 0u) && (fill_w == 0u))
    {
        fill_w = 1u;
    }

    if (charging != 0u)
    {
        outline_role = DEN_UI_ACCENT;
        fill_role = DEN_UI_ACCENT;
    }
    else
    {
        outline_role = DEN_UI_MUTED;
        fill_role = DEN_UI_INK;
    }

    err = den_ui_battery_fill(draw_frame,
                              (uint16_t)DEN_UI_BATTERY_X,
                              (uint16_t)DEN_UI_BATTERY_Y,
                              (uint16_t)DEN_UI_BATTERY_W, 1u, outline_role);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_ui_battery_fill(
        draw_frame, (uint16_t)DEN_UI_BATTERY_X,
        (uint16_t)(DEN_UI_BATTERY_Y + DEN_UI_BATTERY_H - 1u),
        (uint16_t)DEN_UI_BATTERY_W, 1u, outline_role);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_ui_battery_fill(draw_frame,
                              (uint16_t)DEN_UI_BATTERY_X,
                              (uint16_t)(DEN_UI_BATTERY_Y + 1u), 1u, 8u,
                              outline_role);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_ui_battery_fill(
        draw_frame,
        (uint16_t)(DEN_UI_BATTERY_X + DEN_UI_BATTERY_W - 1u),
        (uint16_t)(DEN_UI_BATTERY_Y + 1u), 1u, 8u, outline_role);
    if (err != DEN_OK)
    {
        return err;
    }
    /* Terminal nub: x=275, y=14, 2x4. */
    err = den_ui_battery_fill(
        draw_frame, (uint16_t)(DEN_UI_BATTERY_X + DEN_UI_BATTERY_W),
        (uint16_t)(DEN_UI_BATTERY_Y + 3u), 2u, 4u, outline_role);
    if (err != DEN_OK)
    {
        return err;
    }

    if (fill_w > 0u)
    {
        err = den_ui_battery_fill(draw_frame,
                                  (uint16_t)(DEN_UI_BATTERY_X + 2u),
                                  (uint16_t)(DEN_UI_BATTERY_Y + 2u),
                                  (uint16_t)fill_w, 6u, fill_role);
        if (err != DEN_OK)
        {
            return err;
        }
    }

    if (charging != 0u)
    {
        for (by = 0u; by < 8u; by++)
        {
            for (bx = 0u; bx < 6u; bx++)
            {
                uint32_t x;
                uint32_t y;
                den_ui_role bolt_role;

                if (((uint32_t)den_ui_battery_bolt[by] >> (5u - bx)) == 0u)
                {
                    continue;
                }
                if (((uint32_t)den_ui_battery_bolt[by] >> (5u - bx)) & 1u)
                {
                    x = DEN_UI_BATTERY_X + 7u + bx;
                    y = DEN_UI_BATTERY_Y + 1u + by;
                    if ((x >= (DEN_UI_BATTERY_X + 2u)) &&
                        (x < (DEN_UI_BATTERY_X + 2u + fill_w)) &&
                        (y >= (DEN_UI_BATTERY_Y + 2u)) &&
                        (y < (DEN_UI_BATTERY_Y + 8u)))
                    {
                        bolt_role = DEN_UI_GROUND;
                    }
                    else
                    {
                        bolt_role = DEN_UI_INK;
                    }
                    err = den_ui_battery_fill(draw_frame, (uint16_t)x,
                                              (uint16_t)y, 1u, 1u, bolt_role);
                    if (err != DEN_OK)
                    {
                        return err;
                    }
                }
            }
        }
    }
    return DEN_OK;
}
