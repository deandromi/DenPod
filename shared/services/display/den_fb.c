/* den_fb.c — the framebuffer, the dirty rows, and the flush state machine.
 *
 * The interesting number in this file is not the byte count, it is that the two
 * paths differ only in what is pushed: a full redraw and a one-row redraw pay
 * exactly the same window-setup cost (eight writes for the 8-bit command set,
 * nine for the 16-bit one), so the win on a one-row redraw is entirely the DMA
 * range and the cache cleaning that goes with it.
 */
#include "den_fb.h"

static den_err fb_check_rect(const den_fb *fb, uint16_t x, uint16_t y,
                             uint16_t w, uint16_t h)
{
    if ((fb == NULL) || (fb->pixels == NULL))
    {
        return DEN_ERR_STATE;
    }
    if ((w == 0u) || (h == 0u)
        || ((uint32_t)x + (uint32_t)w > (uint32_t)DEN_FB_W)
        || ((uint32_t)y + (uint32_t)h > (uint32_t)DEN_FB_H))
    {
        return DEN_ERR_ARGUMENT;
    }
    return DEN_OK;
}

void den_fb_bind(den_fb *fb, den_rgb565 *pixels, den_lcd *lcd)
{
    uint32_t i;

    fb->pixels = pixels;
    fb->lcd = lcd;
    fb->next_row = 0u;
    fb->band_y0 = 0u;
    fb->band_y1 = 0u;
    fb->band_active = 0u;
    fb->flushing = 0u;

    for (i = 0u; i < DEN_FB_DIRTY_WORDS; i++)
    {
        fb->dirty[i] = 0u;
    }

    fb->stat.flushes = 0u;
    fb->stat.bands = 0u;
    fb->stat.rows = 0u;
    fb->stat.bytes = 0u;
    fb->stat.dirty_marks = 0u;
}

void den_fb_mark_row(den_fb *fb, uint16_t y)
{
    if (fb == NULL)
    {
        return;
    }
    if (y >= DEN_FB_H)
    {
        return;
    }
    fb->dirty[y >> 5] |= (1u << (y & 31u));
    fb->stat.dirty_marks++;
}

void den_fb_mark_all(den_fb *fb)
{
    uint32_t i;

    if (fb == NULL)
    {
        return;
    }
    for (i = 0u; i < DEN_FB_DIRTY_WORDS; i++)
    {
        fb->dirty[i] = 0xFFFFFFFFu;
    }
    fb->next_row = 0u;
    fb->stat.dirty_marks += DEN_FB_H;
}

void den_fb_mark_rect(den_fb *fb, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    uint32_t row;

    if (fb_check_rect(fb, x, y, w, h) != DEN_OK)
    {
        return;
    }
    for (row = y; row < (uint32_t)y + (uint32_t)h; row++)
    {
        den_fb_mark_row(fb, (uint16_t)row);
    }
}

static uint8_t fb_row_is_dirty(const den_fb *fb, uint16_t y)
{
    return (uint8_t)((fb->dirty[y >> 5] >> (y & 31u)) & 1u);
}

static void fb_set_row(den_fb *fb, uint16_t y)
{
    fb->dirty[y >> 5] |= (1u << (y & 31u));
}

static void fb_clear_row(den_fb *fb, uint16_t y)
{
    fb->dirty[y >> 5] &= ~(1u << (y & 31u));
}

uint32_t den_fb_dirty_rows(const den_fb *fb)
{
    uint32_t row;
    uint32_t count = 0u;

    if (fb == NULL)
    {
        return 0u;
    }

    for (row = 0u; row < DEN_FB_H; row++)
    {
        if (fb_row_is_dirty(fb, (uint16_t)row) != 0u)
        {
            count++;
        }
    }
    return count;
}

/* Drawing while a flush is in flight would mark rows the running state machine
 * has already passed, and they would sit unpushed until the next flush — a stale
 * screen that looks like a driver bug. The contract is in the header; this makes
 * it refuse rather than mislead. */
static uint8_t fb_can_draw(const den_fb *fb)
{
    return (uint8_t)((fb != NULL) && (fb->pixels != NULL)
                     && (fb->flushing == 0u));
}

void den_fb_fill_all(den_fb *fb, den_rgb565 colour)
{
    uint32_t i;

    if (fb_can_draw(fb) == 0u)
    {
        return;
    }
    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        fb->pixels[i] = colour;
    }
    den_fb_mark_all(fb);
}

void den_fb_fill_rect(den_fb *fb, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      den_rgb565 colour)
{
    uint32_t row;
    uint32_t col;

    if ((fb_can_draw(fb) == 0u) || (fb_check_rect(fb, x, y, w, h) != DEN_OK))
    {
        return;
    }
    for (row = y; row < (uint32_t)y + (uint32_t)h; row++)
    {
        den_rgb565 *p = fb->pixels + (row * DEN_FB_W) + x;

        for (col = 0u; col < w; col++)
        {
            p[col] = colour;
        }
    }
    den_fb_mark_rect(fb, x, y, w, h);
}

den_err den_fb_flush_begin(den_fb *fb)
{
    if ((fb == NULL) || (fb->pixels == NULL) || (fb->lcd == NULL))
    {
        return DEN_ERR_STATE;
    }
    if (fb->flushing != 0u)
    {
        return DEN_ERR_BUSY;
    }

    fb->flushing = 1u;
    fb->next_row = 0u;
    fb->band_y0 = 0u;
    fb->band_y1 = 0u;
    fb->band_active = 0u;
    return DEN_OK;
}

/* Find the next gap-free run of dirty rows at or after `from`.
 * Returns 0 if there is none; otherwise fills *y0 and *y1 (exclusive). */
static uint8_t fb_next_band(const den_fb *fb, uint16_t from,
                            uint16_t *y0, uint16_t *y1)
{
    uint32_t row;
    uint32_t end;

    for (row = from; row < DEN_FB_H; row++)
    {
        if (fb_row_is_dirty(fb, (uint16_t)row) != 0u)
        {
            *y0 = (uint16_t)row;
            end = row;
            while ((end < DEN_FB_H) && (fb_row_is_dirty(fb, (uint16_t)end) != 0u))
            {
                end++;
            }
            *y1 = (uint16_t)end;
            return 1u;
        }
    }
    return 0u;
}

den_err den_fb_flush_step(den_fb *fb, uint8_t *done)
{
    uint16_t y0;
    uint16_t y1;
    uint32_t row;
    uint8_t finished;
    den_err err;

    if ((fb == NULL) || (done == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (fb->flushing == 0u)
    {
        *done = 1u;
        return DEN_OK;
    }

    /* Finish what is in flight before anything else touches the controller. */
    err = den_lcd_push_poll(fb->lcd, &finished);
    if (err != DEN_OK)
    {
        if (fb->band_active != 0u)
        {
            for (row = fb->band_y0; row < fb->band_y1; row++)
            {
                fb_set_row(fb, (uint16_t)row);
            }
            fb->band_active = 0u;
            fb->band_y0 = 0u;
            fb->band_y1 = 0u;
        }
        fb->flushing = 0u;
        fb->next_row = 0u;
        *done = 0u;
        return err;
    }
    if (finished == 0u)
    {
        *done = 0u;
        return DEN_OK;
    }
    fb->band_active = 0u;

    if (fb_next_band(fb, fb->next_row, &y0, &y1) == 0u)
    {
        fb->flushing = 0u;
        fb->stat.flushes++;
        *done = 1u;
        return DEN_OK;
    }

    err = den_lcd_window(fb->lcd, 0u, y0, (uint16_t)DEN_FB_W,
                         (uint16_t)(y1 - y0));
    if (err != DEN_OK)
    {
        fb->flushing = 0u;
        *done = 0u;
        return err;
    }

    err = den_lcd_push_start(fb->lcd,
                             fb->pixels + ((uint32_t)y0 * DEN_FB_W),
                             (uint32_t)(y1 - y0) * DEN_FB_W);
    if (err != DEN_OK)
    {
        fb->flushing = 0u;
        *done = 0u;
        return err;
    }

    /* The rows are cleared from dirty so partial steps match the queue
     * contract, while band_y0..band_y1 retains ownership until poll retires
     * the transfer cleanly. */
    for (row = y0; row < y1; row++)
    {
        fb_clear_row(fb, (uint16_t)row);
    }
    fb->band_y0 = y0;
    fb->band_y1 = y1;
    fb->band_active = 1u;

    fb->stat.bands++;
    fb->stat.rows += (uint32_t)(y1 - y0);
    fb->stat.bytes += (uint32_t)(y1 - y0) * DEN_FB_ROW_BYTES;

    fb->next_row = y1;
    *done = 0u;
    return DEN_OK;
}
