/* den_wheel_bar.h — the delta made visible, and nothing else.
 *
 * §3.2 freezes the look: no agent draws, colours, sets type or builds a screen.
 * Panel work is diagnostic only — solid fields and test patterns, because the
 * point is timing and correctness. This is that: one bar, as long as the delta,
 * one pixel column per event, no text anywhere, and the two colours passed in by
 * the caller so that no colour is chosen here.
 *
 * It exists for one reason, and it is a measurement reason: §6.7 asks for 33 ms
 * from a wheel tick to a changed pixel. A number like that needs a pixel to
 * change, and it needs the change to be countable — so the bar reports how many
 * columns it has painted and how many updates it took. A counter behind a
 * performance claim is §14.10's rule, and this is the cheapest honest one.
 *
 * It draws into a caller-supplied canvas rather than asking the panel for the
 * framebuffer, so the same code runs against a Mac buffer in a suite, against a
 * fake canvas in the measurement build, and against §12.16's one framebuffer on
 * the device. Nothing here knows a panel exists.
 */
#ifndef DEN_WHEEL_BAR_H
#define DEN_WHEEL_BAR_H

#include <stdint.h>

#include "den_status.h"

typedef struct
{
    uint16_t *canvas; /* width x height pixels, RGB565, one buffer (§12.16) */
    uint16_t  width;
    uint16_t  height;
    uint16_t  stride; /* pixels per row, which may exceed width */
    uint16_t  row0;   /* first row of the band the bar lives in */
    uint16_t  rows;   /* how many rows the band has */
    uint16_t  ink;
    uint16_t  paper;
    int32_t   delta;  /* the delta drawn last */
    uint16_t  extent; /* the bar's length in pixels, always >= 0 */
    uint32_t  columns; /* columns painted since init: the counter of §14.10 */
    uint32_t  updates;
    int8_t    side;    /* +1 grows right, -1 grows left, 0 nothing drawn yet */
} den_wheel_bar;

/* The band is the middle of the canvas unless den_wheel_bar_band() says
 * otherwise. DEN_ERR_INVALID for a NULL canvas, a zero size, or a stride
 * narrower than the width. */
den_status_t den_wheel_bar_init(den_wheel_bar *bar, uint16_t *canvas,
                                uint16_t width, uint16_t height,
                                uint16_t stride, uint16_t ink, uint16_t paper);

/* Places the bar in a horizontal band. DEN_ERR_INVALID when the band does not
 * fit inside the canvas. */
den_status_t den_wheel_bar_band(den_wheel_bar *bar, uint16_t row0, uint16_t rows);

/* Redraws only the columns that changed. A delta that grows by one paints one
 * column, which is the property a suite checks: "one pixel per event" is not a
 * description, it is an assertion. Returns DEN_ERR_NOT_READY before init. */
den_status_t den_wheel_bar_update(den_wheel_bar *bar, int32_t delta);

uint32_t den_wheel_bar_columns(const den_wheel_bar *bar);
uint32_t den_wheel_bar_updates(const den_wheel_bar *bar);

#endif /* DEN_WHEEL_BAR_H */
