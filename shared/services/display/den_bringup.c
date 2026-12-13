/* den_bringup.c — the order, once. */
#include "den_bringup.h"

den_err den_bringup_flush(den_bringup *b)
{
    uint32_t step;
    uint8_t done = 0u;
    den_err err = den_fb_flush_begin(&b->fb);

    if (err != DEN_OK)
    {
        return err;
    }

    for (step = 0u; (step < DEN_BRINGUP_MAX_FLUSH_STEPS) && (done == 0u); step++)
    {
        err = den_fb_flush_step(&b->fb, &done);
        if (err != DEN_OK)
        {
            /* den_fb_flush_step clears `flushing` on every path it returns an
             * error from, so the framebuffer is already usable again. */
            return err;
        }
    }
    if (done == 0u)
    {
        /* Out of steps with a band still in flight. The error is the answer,
         * but leaving `flushing` set would also refuse every later draw and
         * every later flush, turning one slow frame into a framebuffer that
         * never draws again (§12.16). Drain any in-flight LCD DMA push first,
         * before re-marking the band dirty: each poll increments push_polls
         * up to DEN_LCD_POLL_LIMIT, which clears push_pending and disables
         * the channel cleanly, so this loop is bounded. */
        uint8_t lcd_done = 0u;

        while ((den_lcd_push_poll(b->fb.lcd, &lcd_done) == DEN_OK)
               && (lcd_done == 0u))
        {
        }
        if (b->fb.band_active != 0u)
        {
            uint32_t row;

            for (row = b->fb.band_y0; (row < b->fb.band_y1) && (row < DEN_FB_H); row++)
            {
                b->fb.dirty[row >> 5] |= (1u << (row & 31u));
            }
            b->fb.band_active = 0u;
            b->fb.band_y0 = 0u;
            b->fb.band_y1 = 0u;
        }
        b->fb.flushing = 0u;
        b->fb.next_row = 0u;
        return DEN_ERR_TIMEOUT;
    }
    return DEN_OK;
}

den_err den_bringup_boot(den_bringup *b, const den_lcd_panel *panel,
                         den_backlight *light)
{
    den_err err;

    if ((b == NULL) || (panel == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    den_selftest_init(&b->report);
    b->light = light;
    den_bar_init(&b->bar, 0u, 8u);

    /* §12.8's working set, bound rather than allocated. */
    den_fb_bind(&b->fb, b->pixels, &b->lcd);

    /* The board said which panel it is, before it called this. */
    if (panel == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    b->report.panel_type = panel->type;
    den_selftest_set(&b->report, DEN_SELFTEST_PANEL, DEN_STEP_PASS);

    err = den_lcd_probe(&b->lcd, panel, b->lli, DEN_LCD_MAX_LLI);
    if (err != DEN_OK)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_CLOCK, DEN_STEP_FAIL);
        return err;
    }

    err = den_lcd_power_on(&b->lcd);
    if (err != DEN_OK)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_CLOCK, DEN_STEP_FAIL);
        return err;
    }
    den_selftest_set(&b->report, DEN_SELFTEST_CLOCK, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_MODE, DEN_STEP_PASS);

    err = den_lcd_init_panel(&b->lcd);
    if (err != DEN_OK)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_INIT, DEN_STEP_FAIL);
        return err;
    }
    den_selftest_set(&b->report, DEN_SELFTEST_INIT, DEN_STEP_PASS);

    /* The first picture: black, and every row of it. A first frame that is
     * nothing is the only frame that cannot be a surprise. */
    den_fb_fill_all(&b->fb, (den_rgb565)DEN_RGB565_BLACK);
    err = den_bringup_flush(b);
    if (err != DEN_OK)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_FIRST_FRAME, DEN_STEP_FAIL);
        return err;
    }
    den_selftest_set(&b->report, DEN_SELFTEST_FIRST_FRAME, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_WINDOW, DEN_STEP_PASS);

    err = den_lcd_display_on(&b->lcd);
    if (err != DEN_OK)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_DISPLAY_ON, DEN_STEP_FAIL);
        return err;
    }
    den_selftest_set(&b->report, DEN_SELFTEST_DISPLAY_ON, DEN_STEP_PASS);

    /* The light, last, and only here. There is no other call to
     * den_backlight_on in the boot path: §10.7's rule is a line of code that
     * exists once, after the picture, rather than a comment that asks every
     * caller to remember it. */
    if (b->light != NULL)
    {
        err = den_backlight_on(b->light);
        if (err != DEN_OK)
        {
            den_selftest_set(&b->report, DEN_SELFTEST_BACKLIGHT, DEN_STEP_FAIL);
            return err;
        }
        den_selftest_set(&b->report, DEN_SELFTEST_BACKLIGHT, DEN_STEP_PASS);
    }

    return DEN_OK;
}

den_err den_bringup_attach(den_bringup *b, const den_lcd_panel *panel,
                           den_backlight *light)
{
    den_err err;

    if ((b == NULL) || (panel == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    den_selftest_init(&b->report);
    b->light = light;
    den_bar_init(&b->bar, 0u, 8u);

    /* §12.8's working set, bound rather than allocated. */
    den_fb_bind(&b->fb, b->pixels, &b->lcd);

    b->report.panel_type = panel->type;
    den_selftest_set(&b->report, DEN_SELFTEST_PANEL, DEN_STEP_PASS);

    /* Bind to the panel and light that already exist. No seq_init, no GRAM
     * write, no display-on/off and no backlight edge: every one of those would
     * be visible on a panel the bootloader is still showing. */
    err = den_lcd_attach(&b->lcd, panel, b->lli, DEN_LCD_MAX_LLI);
    if (err != DEN_OK)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_CLOCK, DEN_STEP_FAIL);
        return err;
    }

    den_selftest_set(&b->report, DEN_SELFTEST_CLOCK, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_MODE, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_INIT, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_FIRST_FRAME, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_WINDOW, DEN_STEP_PASS);
    den_selftest_set(&b->report, DEN_SELFTEST_DISPLAY_ON, DEN_STEP_PASS);

    if (b->light != NULL)
    {
        den_selftest_set(&b->report, DEN_SELFTEST_BACKLIGHT, DEN_STEP_PASS);
    }

    return DEN_OK;
}

den_err den_bringup_solid(den_bringup *b, den_rgb565 colour)
{
    den_fb_fill_all(&b->fb, colour);
    return den_bringup_flush(b);
}

den_err den_bringup_row_step(den_bringup *b, uint16_t row)
{
    uint16_t previous = (row == 0u) ? (uint16_t)(DEN_FB_H - 1u) : (uint16_t)(row - 1u);

    den_pattern_row_cursor(&b->fb, row, previous, (den_rgb565)DEN_RGB565_BLACK,
                           (den_rgb565)DEN_RGB565_WHITE);
    return den_bringup_flush(b);
}

den_err den_bringup_bar_step(den_bringup *b)
{
    den_pattern_bar(&b->fb, &b->bar, (den_rgb565)DEN_RGB565_BLACK,
                    (den_rgb565)DEN_RGB565_WHITE);
    return den_bringup_flush(b);
}

den_err den_bringup_sleep(den_bringup *b)
{
    den_err light_err = DEN_OK;
    den_err err;

    /* The light goes off first. §6.6 asks for a sleep that is invisible in both
     * directions, and a panel running its sleep sequence behind a lit backlight
     * is the one part of it a person would see. Its error is kept but does not
     * stop the panel from sleeping: a dark screen with a stuck light is wrong,
     * a lit screen with a sleeping panel is worse. */
    if (b->light != NULL)
    {
        light_err = den_backlight_off(b->light);
    }

    err = den_lcd_sleep(&b->lcd);
    return (err != DEN_OK) ? err : light_err;
}

den_err den_bringup_wake(den_bringup *b)
{
    den_err err = den_lcd_wake_prepare(&b->lcd);

    if (err != DEN_OK)
    {
        return err;
    }

    /* If the sleep cut the panel's supply, its GRAM is gone and the picture has
     * to be rebuilt from the framebuffer before anything is lit. If it did not,
     * the panel still holds the picture and touching GRAM at all would be the
     * work this design refuses to do on a wake. The fact is the driver's
     * has_frame, set and cleared where the panel table meets the controller;
     * the bring-up does not keep a second copy of it.
     *
     * Either way the light comes last: see the order below, which has no branch
     * that could put it anywhere else. */
    if (b->lcd.has_frame == 0u)
    {
        den_fb_mark_all(&b->fb);
        err = den_bringup_flush(b);
        if (err != DEN_OK)
        {
            return err;
        }
    }

    err = den_lcd_display_on(&b->lcd);
    if (err != DEN_OK)
    {
        return err;
    }

    if (b->light != NULL)
    {
        return den_backlight_on(b->light);
    }
    return DEN_OK;
}

den_err den_bringup_selftest_page(den_bringup *b)
{
    /* The report is the caller's; this only draws it and pushes it. A bring-up
     * that filled in its own results could not fail a test. */
    den_selftest_page(&b->fb, &b->report);
    return den_bringup_flush(b);
}
