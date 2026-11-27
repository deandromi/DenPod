/* den_pattern.h — the patterns this session is allowed to draw, and the
 * self-test page that says what worked.
 *
 * §3.2 freezes the visual design: no colours from §5, no dither, no type, no
 * screen. Panel work is diagnostic only, so everything here is a solid field or
 * a test pattern, and the self-test "page" carries no letter and no digit: it
 * reports what happened in filled cells, because a pattern is the one thing a
 * blind bring-up can read off the panel without a font existing yet.
 */
#ifndef DEN_PATTERN_H_INCLUDED
#define DEN_PATTERN_H_INCLUDED

#include <stdint.h>

#include "den_fb.h"

#define DEN_SELFTEST_STEPS 9u

typedef enum den_step
{
    DEN_STEP_NOT_RUN = 0,
    DEN_STEP_PASS = 1,
    DEN_STEP_FAIL = 2
} den_step;

/* The steps, in the order the bring-up performs them. The names exist so the
 * report can be compared to the bring-up program; the page never spells them. */
typedef enum den_selftest_step
{
    DEN_SELFTEST_CLOCK = 0,     /* the controller's clock gate opened */
    DEN_SELFTEST_MODE,          /* the controller accepted a bus/pixel mode */
    DEN_SELFTEST_PANEL,         /* the straps named a panel we have a table for */
    DEN_SELFTEST_INIT,          /* the panel's init sequence completed */
    DEN_SELFTEST_FIRST_FRAME,   /* a full frame reached GRAM */
    DEN_SELFTEST_WINDOW,        /* a window was programmed and written */
    DEN_SELFTEST_DIRTY_ROW,     /* a one-row redraw completed */
    DEN_SELFTEST_DISPLAY_ON,    /* the panel was lit after its content */
    DEN_SELFTEST_BACKLIGHT      /* the light came on last (§10.7) */
} den_selftest_step;

typedef struct den_selftest_report
{
    den_step step[DEN_SELFTEST_STEPS];
    uint8_t panel_type;
} den_selftest_report;

/* The report's second destination. On a device this is the state log (§12.14);
 * on the host it is whatever the suite wants to look at. Typed, so nothing has
 * to invent a context pointer (§12.15). */
typedef void (*den_selftest_sink)(const den_selftest_report *report);

void den_selftest_init(den_selftest_report *report);
void den_selftest_set(den_selftest_report *report, den_selftest_step step,
                      den_step result);
uint32_t den_selftest_failed(const den_selftest_report *report);
uint32_t den_selftest_passed(const den_selftest_report *report);

/* --- patterns ------------------------------------------------------------- */

void den_pattern_solid(den_fb *fb, den_rgb565 colour);
void den_pattern_checker(den_fb *fb, den_rgb565 a, den_rgb565 b, uint16_t cell);

/* A bar that moves one pixel per call. It is the tearing demonstration, and it
 * is deliberately the *worst* case for redrawing: a full-height bar touches
 * every row, so every frame is a full frame. The counter says so. */
typedef struct den_bar
{
    uint16_t x;
    uint16_t width;
} den_bar;

void den_bar_init(den_bar *bar, uint16_t x, uint16_t width);
void den_pattern_bar(den_fb *fb, den_bar *bar, den_rgb565 background,
                     den_rgb565 bar_colour);

/* A single row that walks down the screen: the dirty-row demonstration, and the
 * case that costs two rows instead of two hundred and forty. */
void den_pattern_row_cursor(den_fb *fb, uint16_t row, uint16_t previous_row,
                            den_rgb565 background, den_rgb565 colour);

/* The self-test page: step cells, a verdict bar, and the panel type as a unary
 * count of filled cells. No letters, no digits. */
void den_selftest_page(den_fb *fb, const den_selftest_report *report);

/* Send the same report somewhere else, unchanged. */
void den_selftest_write(const den_selftest_report *report, den_selftest_sink sink);

#endif /* DEN_PATTERN_H_INCLUDED */
