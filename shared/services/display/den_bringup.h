/* den_bringup.h — the bring-up program's spine: what happens, in what order,
 * and what the self-test page is allowed to claim afterwards.
 *
 * This is the piece that makes §10.8's order real:
 *
 *     panel up  →  first frame in GRAM  →  display on  →  the rest
 *
 * and the piece that survives a sleep with §10.7 intact. It owns the working
 * set — one framebuffer, the descriptor arena, the panel state — so nothing
 * here allocates and nothing here is a global (§12.10, §13.14).
 */
#ifndef DEN_BRINGUP_H_INCLUDED
#define DEN_BRINGUP_H_INCLUDED

#include <stdint.h>

#include "den_backlight.h"
#include "den_err.h"
#include "den_fb.h"
#include "den_lcd.h"
#include "den_pattern.h"

/* How many steps a flush may take. A full 320x240 frame is one chain of 19 DMA
 * descriptors, and the channel is polled until it retires; the bound has to be
 * at least the panel's own poll limit — DEN_LCD_POLL_LIMIT — rather than a
 * small number that only survives a model which completes immediately. The 64
 * that stood here timed out on a real channel and left the framebuffer wedged. */
#define DEN_BRINGUP_MAX_FLUSH_STEPS 100256u

typedef struct den_bringup
{
    den_lcd lcd;
    den_fb fb;
    den_selftest_report report;
    den_bar bar;
    den_backlight *light;               /* may be NULL: a build with no PMU */
    den_dma_lli lli[DEN_LCD_MAX_LLI];   /* 320 bytes, derived: 19 descriptors */
    den_rgb565 pixels[DEN_FB_PIXELS];   /* 153,600 bytes, derived (§12.8) */
} den_bringup;

/* Clock, controller, panel, first frame, display on, **then** the light — in
 * that order, once.
 *
 * The panel is an argument, not a name: this spine never asks which board it is
 * on (§12.3), so the same code brings up a second board by being given a second
 * table. `light` is the same kind of argument and may be NULL, which is what a
 * build with no PMU passes: the panel is brought up and the report says the
 * light was not attempted, instead of the boot failing on a device that has one
 * fewer chip. */
den_err den_bringup_boot(den_bringup *b, const den_lcd_panel *panel,
                         den_backlight *light);

/* The warm handoff from the bootloader: the panel is already initialised, its
 * GRAM holds a frame, the display is on and — when `light` is not NULL — the
 * backlight is lit. Bind the working set and report the steps the bootloader
 * performed, without filling a black frame, without writing GRAM, and without
 * touching the light. That is the zero-flash path between two programs on the
 * same glass. */
den_err den_bringup_attach(den_bringup *b, const den_lcd_panel *panel,
                           den_backlight *light);

/* Fill the screen with one colour and push every row. */
den_err den_bringup_solid(den_bringup *b, den_rgb565 colour);

/* The dirty-row demonstration: one row, then the next, each costing two rows. */
den_err den_bringup_row_step(den_bringup *b, uint16_t row);

/* The tearing demonstration: a full-height bar, one pixel per frame. */
den_err den_bringup_bar_step(den_bringup *b);

/* Half the wake story: the panel is put to sleep, keeping what it shows. */
den_err den_bringup_sleep(den_bringup *b);

/* The other half, and the one rule: the panel is brought back, the frame is
 * updated from dirty rows or rebuilt if the supply was cut, and only then is the light
 * allowed on. There is no path through this function that lights a blank
 * panel. */
den_err den_bringup_wake(den_bringup *b);

den_err den_bringup_selftest_page(den_bringup *b);

/* Drive the flush state machine to completion. Used by the bring-up program and
 * by the suites; on a device the main loop calls den_fb_flush_step itself, which
 * is why the service exposes the step and this helper is the caller. */
den_err den_bringup_flush(den_bringup *b);

#endif /* DEN_BRINGUP_H_INCLUDED */
