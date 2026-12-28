/* den_pattern.c — solid fields, a checkerboard, a moving bar, a walking row and
 * the self-test page.
 *
 * Every function here writes pixels and marks rows dirty; none of them flushes.
 * That separation is the design: what changed and what has to reach the panel
 * are two different decisions, and only the caller knows when a frame is
 * finished.
 */
#include "den_pattern.h"

#define PAGE_MARGIN 16u
#define PAGE_CELL 24u
#define PAGE_GAP 8u
#define PAGE_STRIDE (PAGE_CELL + PAGE_GAP)
#define PAGE_STEP_Y 16u
#define PAGE_VERDICT_Y 56u
#define PAGE_VERDICT_H 8u
#define PAGE_TYPE_Y 80u

void den_selftest_init(den_selftest_report *report)
{
    uint32_t i;

    if (report == NULL)
    {
        return;
    }
    for (i = 0u; i < DEN_SELFTEST_STEPS; i++)
    {
        report->step[i] = DEN_STEP_NOT_RUN;
    }
    report->panel_type = 0u;
}

void den_selftest_set(den_selftest_report *report, den_selftest_step step,
                      den_step result)
{
    if ((report == NULL) || ((uint32_t)step >= DEN_SELFTEST_STEPS))
    {
        return;
    }
    report->step[(uint32_t)step] = result;
}

static uint32_t selftest_count(const den_selftest_report *report,
                               uint8_t wanted)
{
    uint32_t i;
    uint32_t count = 0u;

    if (report == NULL)
    {
        return 0u;
    }
    for (i = 0u; i < DEN_SELFTEST_STEPS; i++)
    {
        if (report->step[i] == wanted)
        {
            count++;
        }
    }
    return count;
}

uint32_t den_selftest_failed(const den_selftest_report *report)
{
    return selftest_count(report, DEN_STEP_FAIL);
}

uint32_t den_selftest_passed(const den_selftest_report *report)
{
    return selftest_count(report, DEN_STEP_PASS);
}

void den_pattern_checker(den_fb *fb, den_rgb565 a, den_rgb565 b, uint16_t cell)
{
    uint32_t y;
    uint32_t y_in_cell = 0u;
    uint32_t band = 0u;

    if ((fb == NULL) || (fb->pixels == NULL) || (cell == 0u)
        || (fb->flushing != 0u))
    {
        return;
    }

    /* Counting, not dividing: this chip has no integer divide (§1.2), so a
     * `x / cell` inside a per-pixel loop would be a library call per pixel.
     * §13.9's divide check is what keeps it gone. */
    for (y = 0u; y < DEN_FB_H; y++)
    {
        den_rgb565 *row = fb->pixels + (y * DEN_FB_W);
        uint32_t x;
        uint32_t x_in_cell = 0u;
        uint32_t column = 0u;
        uint32_t band_odd = band & 1u;

        for (x = 0u; x < DEN_FB_W; x++)
        {
            row[x] = (((band_odd + (column & 1u)) & 1u) != 0u) ? b : a;

            x_in_cell++;
            if (x_in_cell == (uint32_t)cell)
            {
                x_in_cell = 0u;
                column ^= 1u;
            }
        }

        y_in_cell++;
        if (y_in_cell == (uint32_t)cell)
        {
            y_in_cell = 0u;
            band++;
        }
    }
    den_fb_mark_all(fb);
}

void den_bar_init(den_bar *bar, uint16_t x, uint16_t width)
{
    if (bar == NULL)
    {
        return;
    }
    bar->x = x;
    bar->width = width;
}

void den_pattern_bar(den_fb *fb, den_bar *bar, den_rgb565 background,
                     den_rgb565 bar_colour)
{
    uint32_t next;

    /* A flush in flight refuses every draw (den_fb.h's contract), so the bar
     * refuses with it: stepping x while both fills are no-ops would leave the
     * panel showing the bar where it was while the model walked on, and the
     * next real step would erase columns nothing had drawn. */
    if ((fb == NULL) || (fb->pixels == NULL) || (fb->flushing != 0u)
        || (bar == NULL) || (bar->width == 0u)
        || ((uint32_t)bar->x + bar->width > DEN_FB_W))
    {
        return;
    }

    /* Erase where the bar is, step one pixel, draw where it went. One pixel per
     * frame is what makes tearing visible rather than inferred, and the whole
     * height makes it a full-frame push every frame — the worst case, counted. */
    den_fb_fill_rect(fb, bar->x, 0u, bar->width, (uint16_t)DEN_FB_H, background);

    next = (uint32_t)bar->x + 1u;
    if (next + bar->width > DEN_FB_W)
    {
        next = 0u;
    }
    bar->x = (uint16_t)next;

    den_fb_fill_rect(fb, bar->x, 0u, bar->width, (uint16_t)DEN_FB_H, bar_colour);
}

void den_pattern_row_cursor(den_fb *fb, uint16_t row, uint16_t previous_row,
                            den_rgb565 background, den_rgb565 colour)
{
    if ((fb == NULL) || (fb->pixels == NULL))
    {
        return;
    }
    if ((previous_row < DEN_FB_H) && (previous_row != row))
    {
        den_fb_fill_rect(fb, 0u, previous_row, (uint16_t)DEN_FB_W, 1u, background);
    }
    den_fb_fill_rect(fb, 0u, row, (uint16_t)DEN_FB_W, 1u, colour);
}

static den_rgb565 step_colour(den_step step)
{
    switch (step)
    {
        case DEN_STEP_PASS:
            return (den_rgb565)DEN_RGB565_GREEN;
        case DEN_STEP_FAIL:
            return (den_rgb565)DEN_RGB565_RED;
        case DEN_STEP_NOT_RUN:
        default:
            return (den_rgb565)DEN_RGB565_GREY;
    }
}

void den_selftest_page(den_fb *fb, const den_selftest_report *report)
{
    uint32_t i;
    uint32_t failed;
    uint32_t passed;
    den_rgb565 verdict;

    if ((fb == NULL) || (fb->pixels == NULL) || (report == NULL))
    {
        return;
    }

    den_fb_fill_all(fb, DEN_RGB565_BLACK);

    /* One cell per step, left to right, in the order the bring-up ran. */
    for (i = 0u; i < DEN_SELFTEST_STEPS; i++)
    {
        uint16_t x = (uint16_t)(PAGE_MARGIN + (i * PAGE_STRIDE));

        den_fb_fill_rect(fb, x, (uint16_t)PAGE_STEP_Y, (uint16_t)PAGE_CELL,
                         (uint16_t)PAGE_CELL, step_colour(report->step[i]));
    }

    /* One bar for the whole: green only when every step passed, red when any
     * step failed, grey while the answer is still "not yet". */
    failed = den_selftest_failed(report);
    passed = den_selftest_passed(report);

    if (failed != 0u)
    {
        verdict = (den_rgb565)DEN_RGB565_RED;
    }
    else if (passed == DEN_SELFTEST_STEPS)
    {
        verdict = (den_rgb565)DEN_RGB565_GREEN;
    }
    else
    {
        verdict = (den_rgb565)DEN_RGB565_GREY;
    }

    den_fb_fill_rect(fb, 0u, (uint16_t)PAGE_VERDICT_Y, (uint16_t)DEN_FB_W,
                     (uint16_t)PAGE_VERDICT_H, verdict);

    /* The panel type as a unary count of filled cells: type 0 is one cell,
     * type 3 is four. A count is a pattern; a digit would need a font. */
    for (i = 0u; i <= (uint32_t)report->panel_type; i++)
    {
        uint16_t x = (uint16_t)(PAGE_MARGIN + (i * PAGE_STRIDE));

        if (i >= DEN_SELFTEST_STEPS)
        {
            break;
        }
        den_fb_fill_rect(fb, x, (uint16_t)PAGE_TYPE_Y, (uint16_t)PAGE_CELL,
                         (uint16_t)PAGE_CELL, (den_rgb565)DEN_RGB565_WHITE);
    }
}

void den_selftest_write(const den_selftest_report *report, den_selftest_sink sink)
{
    if ((report == NULL) || (sink == NULL))
    {
        return;
    }
    sink(report);
}
