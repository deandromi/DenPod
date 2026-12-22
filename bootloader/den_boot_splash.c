/* den_boot_splash.c — see den_boot_splash.h.
 *
 * Two buffers, one window at a time, and no framebuffer: the panel's controller
 * pushes pixels from wherever the DMA is pointed, so a 640-byte row is enough to
 * clear a 320x240 panel and a 28,800-byte square is enough to hold the mark.
 *
 * The drawing is `shared/ui/den_ui_room.c`'s integer algorithm at scale 5,
 * restated here because that layer needs den_fb and a 153,600-byte frame cannot
 * live in §1.4's MOVE window. The numbers are the design's, not this file's:
 * walls, ink, hairline, muted accent and accent come from §5.3, and the error
 * variant is the same blue the room uses.
 */
#include "den_boot_splash.h"

/* §5.3's palette, as RGB565. The values are 8-bit design colours (§5.3, §5.6);
 * this is the only conversion the image does, and it is shifts and masks. */
#define DEN_SPLASH(r, g, b)                                                \
    ((uint16_t)((((uint16_t)((r) >> 3)) << 11) |                           \
                (((uint16_t)((g) >> 2)) << 5) | ((uint16_t)((b) >> 3))))

#define SPLASH_WALL_LEFT  DEN_SPLASH(0xF6u, 0xF3u, 0xEDu)
#define SPLASH_WALL_RIGHT DEN_SPLASH(0xEAu, 0xE4u, 0xD7u)
#define SPLASH_INK        DEN_SPLASH(0x14u, 0x12u, 0x0Eu)
#define SPLASH_HAIR       DEN_SPLASH(0xDAu, 0xD2u, 0xC2u)
#define SPLASH_MUTED      DEN_SPLASH(0x6Eu, 0x65u, 0x59u)
#define SPLASH_ACCENT     DEN_SPLASH(0xB4u, 0x55u, 0x2Au)
#define SPLASH_ERROR      DEN_SPLASH(0x2Eu, 0x5Bu, 0x88u)
#define SPLASH_LOW_BATT   DEN_SPLASH(0xC6u, 0x3Au, 0x2Eu)
#define SPLASH_WHITE      DEN_SPLASH(0xFFu, 0xFFu, 0xFFu)

#define SPLASH_S ((int32_t)DEN_BOOT_SPLASH_SCALE)

/* The refusal code's three bands (den_boot_splash_code). The mark is 120x120 at
 * y=60..179, so the bands start at y=186 and leave 6 px of white above them and
 * 10 px below: step y=186..197, detail y=202..213, diag y=218..229, with y=230
 * through the panel's bottom edge at 240 white. A pip is 12x12 on an 18 px
 * pitch, so each band is centred on the panel's 160 px axis: the 5-pip step
 * band is 84 px wide and starts at 118, the 5-pip detail band plus its CE-ATA
 * strap is 102 px wide and starts at 109, and the 8-pip diag band is 138 px
 * wide and starts at 91. */
#define DEN_BOOT_CODE_PIP 12u
#define DEN_BOOT_CODE_PITCH 18u
#define DEN_BOOT_CODE_PIP_PIXELS (DEN_BOOT_CODE_PIP * DEN_BOOT_CODE_PIP)
#define DEN_BOOT_CODE_STEP_PIPS 5u
#define DEN_BOOT_CODE_STEP_X 118u
#define DEN_BOOT_CODE_STEP_Y 186u
#define DEN_BOOT_CODE_DETAIL_PIPS 5u
#define DEN_BOOT_CODE_DETAIL_X 109u
#define DEN_BOOT_CODE_DETAIL_Y 202u
#define DEN_BOOT_CODE_DIAG_PIPS 8u
#define DEN_BOOT_CODE_DIAG_X 91u
#define DEN_BOOT_CODE_DIAG_Y 218u

/* The grid above the mark (den_boot_splash_grid). Eight rows of 5x5 pips on a
 * 6 px vertical pitch, in two groups of eight on a 9 px horizontal pitch: the
 * row's first byte at x=84, its second at x=166. The grid spans y=4..50, nine
 * pixels above the mark's window at y=60. */
#define DEN_BOOT_GRID_PIPS 8u
#define DEN_BOOT_GRID_PIP 5u
#define DEN_BOOT_GRID_PITCH 9u
#define DEN_BOOT_GRID_LEFT 84u
#define DEN_BOOT_GRID_RIGHT 166u
#define DEN_BOOT_GRID_ROWS 8u
#define DEN_BOOT_GRID_PIP_PIXELS (DEN_BOOT_GRID_PIP * DEN_BOOT_GRID_PIP)

static const uint8_t den_boot_grid_y[DEN_BOOT_GRID_ROWS] = {
    4u, 10u, 16u, 22u, 28u, 34u, 40u, 46u
};

/* A rectangle in the logo's own buffer, clipped to it (the room's fill_clipped,
 * with the buffer's bounds instead of a frame's clip rectangle). */
static void logo_fill(den_boot_splash *splash, int32_t x, int32_t y,
                      int32_t w, int32_t h, uint16_t color)
{
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = ((x + w) > (int32_t)DEN_BOOT_SPLASH_LOGO_W)
                     ? (int32_t)DEN_BOOT_SPLASH_LOGO_W
                     : (x + w);
    int32_t y1 = ((y + h) > (int32_t)DEN_BOOT_SPLASH_LOGO_H)
                     ? (int32_t)DEN_BOOT_SPLASH_LOGO_H
                     : (y + h);
    int32_t yy;

    if ((x1 <= x0) || (y1 <= y0))
    {
        return;
    }
    for (yy = y0; yy < y1; yy++)
    {
        uint16_t *line = &splash->logo[(uint32_t)yy * DEN_BOOT_SPLASH_LOGO_W];
        int32_t xx;

        for (xx = x0; xx < x1; xx++)
        {
            line[(uint32_t)xx] = color;
        }
    }
}

/* A scaled one-unit rectangle, which is what most of the room is made of. */
static void logo_rect(den_boot_splash *splash, int32_t rx, int32_t ry,
                      int32_t rw, int32_t rh, uint16_t color)
{
    logo_fill(splash, rx * SPLASH_S, ry * SPLASH_S, rw * SPLASH_S,
              rh * SPLASH_S, color);
}

/* The room's Bresenham walk, one scaled square per step. */
static void logo_line(den_boot_splash *splash, int32_t x0, int32_t y0,
                      int32_t x1, int32_t y1, uint16_t color)
{
    int32_t dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = (y1 >= y0) ? (y0 - y1) : (y1 - y0);
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;

    for (;;)
    {
        logo_fill(splash, x0 * SPLASH_S, y0 * SPLASH_S, SPLASH_S, SPLASH_S,
                  color);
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

/* §5.3's Vinyl Corner Studio (L3a-1), 24x24 units at scale 5. */
static void logo_draw(den_boot_splash *splash, den_boot_splash_state state)
{
    uint16_t wall = (state == DEN_BOOT_SPLASH_ERROR)
                        ? SPLASH_ERROR
                        : ((state == DEN_BOOT_SPLASH_LOW_BATTERY)
                               ? SPLASH_LOW_BATT
                               : SPLASH_INK);
    uint16_t accent = (state == DEN_BOOT_SPLASH_ERROR)
                          ? SPLASH_ERROR
                          : ((state == DEN_BOOT_SPLASH_LOW_BATTERY)
                                 ? SPLASH_LOW_BATT
                                 : SPLASH_ACCENT);
    int32_t row;

    /* The whole window is the soft wall the mark sits on. */
    logo_fill(splash, 0, 0, (int32_t)DEN_BOOT_SPLASH_LOGO_W,
              (int32_t)DEN_BOOT_SPLASH_LOGO_H, SPLASH_WHITE);

    /* Shaded left and right walls (isometric corner, y = 5..18). */
    for (row = 0; row < 7; row++)
    {
        logo_rect(splash, 5 + row, 9 - (row >> 1), 1, 7, SPLASH_WALL_LEFT);
        logo_rect(splash, 12 + row, 6 + (row >> 1), 1, 7, SPLASH_WALL_RIGHT);
    }

    /* Vinyl shelf on the right wall, and its three record spines. */
    logo_line(splash, 14, 11, 18, 13, SPLASH_MUTED);
    logo_rect(splash, 14, 9, 1, 2, accent);
    logo_rect(splash, 16, 10, 1, 2, SPLASH_INK);
    logo_rect(splash, 17, 11, 1, 2, SPLASH_MUTED);

    /* Inner corner crease and the floor's diamond border. */
    logo_line(splash, 12, 5, 12, 12, SPLASH_HAIR);
    logo_line(splash, 5, 16, 12, 20, SPLASH_HAIR);
    logo_line(splash, 19, 16, 12, 20, SPLASH_HAIR);

    /* The outer walls, open at the top. */
    logo_line(splash, 12, 5, 5, 9, wall);
    logo_line(splash, 12, 5, 19, 9, wall);
    logo_line(splash, 5, 9, 5, 16, wall);
    logo_line(splash, 19, 9, 19, 16, wall);

    /* The doorway on the upper-left wall, with its handle. */
    logo_rect(splash, 7, 10, 2, 5, accent);
    logo_rect(splash, 8, 12, 1, 1, SPLASH_WHITE);

    /* The isometric record, its label, and the tonearm on the floor. */
    logo_rect(splash, 9, 15, 7, 3, SPLASH_INK);
    logo_rect(splash, 10, 14, 5, 5, SPLASH_INK);
    logo_rect(splash, 11, 16, 3, 1, accent);
    logo_line(splash, 16, 15, 14, 17, accent);

    /* The double acoustic arcs say "playing"; the error state does not. */
    if (state == DEN_BOOT_SPLASH_NORMAL)
    {
        logo_rect(splash, 10, 3, 4, 1, SPLASH_ACCENT);
        logo_rect(splash, 9, 1, 6, 1, SPLASH_ACCENT);
    }
}

/* One transfer, polled to completion. §12.12: no spin inside the driver; the
 * caller owns the loop, and reaching its limit is DEN_ERR_TIMEOUT (§10.9). */
static den_err push_wait(den_boot_splash *splash, const uint16_t *pixels,
                         uint32_t count)
{
    den_err err;
    uint32_t poll;

    err = den_lcd_push_start(&splash->lcd, pixels, count);
    if (err != DEN_OK)
    {
        return err;
    }
    for (poll = 0u; poll < DEN_BOOT_SPLASH_POLL_LIMIT; poll++)
    {
        uint8_t done = 0u;

        err = den_lcd_push_poll(&splash->lcd, &done);
        if (err != DEN_OK)
        {
            return err;
        }
        if (done != 0u)
        {
            return DEN_OK;
        }
    }
    return DEN_ERR_TIMEOUT;
}

/* One pip: a square of one colour, filled from the row buffer. The refusal
 * code's pips are 12x12 and the grid's are 5x5; both are inside the 320-pixel
 * buffer, so a pip is one window and one transfer rather than one per row. */
static den_err draw_pip(den_boot_splash *splash, uint32_t x, uint32_t y,
                        uint32_t size, uint16_t color)
{
    uint32_t pixels = size * size;
    uint32_t i;
    den_err err;

    if (splash->lcd.push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }
    for (i = 0u; i < pixels; i++)
    {
        splash->row[i] = color;
    }
    err = den_lcd_window(&splash->lcd, (uint16_t)x, (uint16_t)y,
                         (uint16_t)size, (uint16_t)size);
    if (err != DEN_OK)
    {
        return err;
    }
    return push_wait(splash, splash->row, pixels);
}

/* One row at a time: a window per row is a window per 640 bytes, which is the
 * whole point of a row buffer on a panel with no framebuffer behind it. */
static den_err clear_white(den_boot_splash *splash)
{
    uint32_t width = (uint32_t)splash->lcd.panel->width;
    uint32_t height = (uint32_t)splash->lcd.panel->height;
    uint32_t x;
    uint32_t y;
    den_err err;

    if (splash->lcd.push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }
    for (x = 0u; x < width; x++)
    {
        splash->row[x] = SPLASH_WHITE;
    }

    for (y = 0u; y < height; y++)
    {
        err = den_lcd_window(&splash->lcd, 0u, (uint16_t)y, (uint16_t)width,
                             1u);
        if (err != DEN_OK)
        {
            return err;
        }
        err = push_wait(splash, splash->row, width);
        if (err != DEN_OK)
        {
            return err;
        }
    }
    return DEN_OK;
}

/* The logo's own 120x120 window, centred on whatever panel the board reports. */
static den_err paint_mark(den_boot_splash *splash, den_boot_splash_state state)
{
    uint32_t x = ((uint32_t)splash->lcd.panel->width - DEN_BOOT_SPLASH_LOGO_W) / 2u;
    uint32_t y = ((uint32_t)splash->lcd.panel->height - DEN_BOOT_SPLASH_LOGO_H) / 2u;
    den_err err;

    if (splash->lcd.push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }
    logo_draw(splash, state);
    err = den_lcd_window(&splash->lcd, (uint16_t)x, (uint16_t)y,
                         (uint16_t)DEN_BOOT_SPLASH_LOGO_W,
                         (uint16_t)DEN_BOOT_SPLASH_LOGO_H);
    if (err != DEN_OK)
    {
        return err;
    }
    return push_wait(splash, splash->logo, DEN_BOOT_SPLASH_LOGO_PIXELS);
}

den_err den_boot_splash_open(den_boot_splash *splash)
{
    const den_lcd_panel *panel;
    den_err err;

    if (splash == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    splash->opened = 0u;
    splash->lit = 0u;

    panel = den_board_6g_panel();
    if ((panel == NULL) || (panel->width != (uint16_t)DEN_BOARD_6G_PANEL_W)
        || (panel->height != (uint16_t)DEN_BOARD_6G_PANEL_H))
    {
        return DEN_ERR_STATE;
    }

    /* The PMU and the light first, then the panel. The backlight is programmed
     * and left off before den_lcd touches a register (§10.7), so no panel
     * sequence — power-on included — can light an empty glass. */
    err = den_pmu_init(&splash->pmu);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_backlight_init(&splash->backlight, &splash->pmu,
                             (uint8_t)DEN_BOOT_SPLASH_LIGHT_LEVEL);
    if (err != DEN_OK)
    {
        return err;
    }

    err = den_lcd_probe(&splash->lcd, panel, splash->lli,
                        (uint32_t)DEN_LCD_MAX_LLI);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_lcd_power_on(&splash->lcd);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_lcd_init_panel(&splash->lcd);
    if (err != DEN_OK)
    {
        return err;
    }

    splash->opened = 1u;
    return DEN_OK;
}

den_err den_boot_splash_show(den_boot_splash *splash)
{
    den_err err;

    if ((splash == NULL) || (splash->opened == 0u))
    {
        return DEN_ERR_STATE;
    }

    err = clear_white(splash);
    if (err != DEN_OK)
    {
        return err;
    }
    err = paint_mark(splash, DEN_BOOT_SPLASH_NORMAL);
    if (err != DEN_OK)
    {
        return err;
    }

    /* §10.7, in this order and no other: the frame is in GRAM, then the panel is
     * told to show it, then the light behind it comes on. */
    err = den_lcd_display_on(&splash->lcd);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_backlight_on(&splash->backlight);
    if (err != DEN_OK)
    {
        return err;
    }
    splash->lit = 1u;
    return DEN_OK;
}

den_err den_boot_splash_error(den_boot_splash *splash)
{
    if ((splash == NULL) || (splash->lit == 0u))
    {
        return DEN_ERR_STATE;
    }
    return paint_mark(splash, DEN_BOOT_SPLASH_ERROR);
}

den_err den_boot_splash_low_battery(den_boot_splash *splash)
{
    if ((splash == NULL) || (splash->lit == 0u))
    {
        return DEN_ERR_STATE;
    }
    return paint_mark(splash, DEN_BOOT_SPLASH_LOW_BATTERY);
}

den_err den_boot_splash_blank(den_boot_splash *splash)
{
    uint32_t x;
    uint32_t y;
    den_err err;

    if ((splash == NULL) || (splash->lit == 0u))
    {
        return DEN_ERR_STATE;
    }
    if (splash->lcd.push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }
    x = ((uint32_t)splash->lcd.panel->width - DEN_BOOT_SPLASH_LOGO_W) / 2u;
    y = ((uint32_t)splash->lcd.panel->height - DEN_BOOT_SPLASH_LOGO_H) / 2u;
    logo_fill(splash, 0, 0, (int32_t)DEN_BOOT_SPLASH_LOGO_W,
              (int32_t)DEN_BOOT_SPLASH_LOGO_H, SPLASH_WHITE);
    err = den_lcd_window(&splash->lcd, (uint16_t)x, (uint16_t)y,
                         (uint16_t)DEN_BOOT_SPLASH_LOGO_W,
                         (uint16_t)DEN_BOOT_SPLASH_LOGO_H);
    if (err != DEN_OK)
    {
        return err;
    }
    return push_wait(splash, splash->logo, DEN_BOOT_SPLASH_LOGO_PIXELS);
}

den_err den_boot_splash_grid(den_boot_splash *splash, const uint8_t rows[8][2])
{
    uint32_t row;

    if ((splash == NULL) || (splash->lit == 0u) || (rows == NULL))
    {
        return DEN_ERR_STATE;
    }

    for (row = 0u; row < DEN_BOOT_GRID_ROWS; row++)
    {
        uint32_t y = (uint32_t)den_boot_grid_y[row];
        uint32_t bit;

        for (bit = 0u; bit < DEN_BOOT_GRID_PIPS; bit++)
        {
            uint32_t mask = 0x80u >> bit;
            uint16_t left = (((uint32_t)rows[row][0] & mask) != 0u)
                                ? SPLASH_ERROR
                                : SPLASH_HAIR;
            uint16_t right = (((uint32_t)rows[row][1] & mask) != 0u)
                                 ? SPLASH_ERROR
                                 : SPLASH_HAIR;
            den_err err;

            err = draw_pip(splash,
                           DEN_BOOT_GRID_LEFT + (bit * DEN_BOOT_GRID_PITCH), y,
                           DEN_BOOT_GRID_PIP, left);
            if (err != DEN_OK)
            {
                return err;
            }
            err = draw_pip(splash,
                           DEN_BOOT_GRID_RIGHT + (bit * DEN_BOOT_GRID_PITCH), y,
                           DEN_BOOT_GRID_PIP, right);
            if (err != DEN_OK)
            {
                return err;
            }
        }
    }
    return DEN_OK;
}

den_err den_boot_splash_code(den_boot_splash *splash, uint32_t step,
                             uint32_t detail, uint8_t ceata, uint8_t diag)
{
    uint32_t i;
    den_err err;

    if ((splash == NULL) || (splash->lit == 0u))
    {
        return DEN_ERR_STATE;
    }

    for (i = 0u; i < DEN_BOOT_CODE_STEP_PIPS; i++)
    {
        err = draw_pip(splash,
                       DEN_BOOT_CODE_STEP_X + (i * DEN_BOOT_CODE_PITCH),
                       DEN_BOOT_CODE_STEP_Y, DEN_BOOT_CODE_PIP,
                       (i < step) ? SPLASH_ERROR : SPLASH_HAIR);
        if (err != DEN_OK)
        {
            return err;
        }
    }

    for (i = 0u; i < DEN_BOOT_CODE_DETAIL_PIPS; i++)
    {
        uint32_t bit =
            (detail >> (DEN_BOOT_CODE_DETAIL_PIPS - 1u - i)) & 1u;

        err = draw_pip(splash,
                       DEN_BOOT_CODE_DETAIL_X + (i * DEN_BOOT_CODE_PITCH),
                       DEN_BOOT_CODE_DETAIL_Y, DEN_BOOT_CODE_PIP,
                       (bit != 0u) ? SPLASH_ERROR : SPLASH_HAIR);
        if (err != DEN_OK)
        {
            return err;
        }
    }

    /* The diagnostic band, MSB first: eight bits left to right, so the same
     * value reads the same way from any camera angle. */
    for (i = 0u; i < DEN_BOOT_CODE_DIAG_PIPS; i++)
    {
        uint32_t bit =
            ((uint32_t)diag >> (DEN_BOOT_CODE_DIAG_PIPS - 1u - i)) & 1u;

        err = draw_pip(splash,
                       DEN_BOOT_CODE_DIAG_X + (i * DEN_BOOT_CODE_PITCH),
                       DEN_BOOT_CODE_DIAG_Y, DEN_BOOT_CODE_PIP,
                       (bit != 0u) ? SPLASH_ERROR : SPLASH_HAIR);
        if (err != DEN_OK)
        {
            return err;
        }
    }

    /* The strap pip, rightmost: whether the drive needs the CE-ATA command
     * path is the one bit a reader cannot infer from the code itself. */
    return draw_pip(splash,
                    DEN_BOOT_CODE_DETAIL_X
                        + (DEN_BOOT_CODE_DETAIL_PIPS * DEN_BOOT_CODE_PITCH),
                    DEN_BOOT_CODE_DETAIL_Y, DEN_BOOT_CODE_PIP,
                    (ceata != 0u) ? SPLASH_ACCENT : SPLASH_HAIR);
}
