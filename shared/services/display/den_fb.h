/* den_fb.h — one framebuffer, redrawn by dirty rows (§12.16).
 *
 * There is one buffer and there is no second one. §12.16 refuses a double
 * buffer for a reason that is worth repeating where the code is: 150 KiB of
 * tear-free pixels is 150 KiB the audio ring would rather have, and this panel
 * keeps its own GRAM, so the picture in DRAM is not competing with a scan-out
 * for the same bytes.
 *
 * The numbers:
 *   framebuffer  320 * 240 * 2 = 153,600 bytes   derived (§12.8)
 *   one row      640 bytes                       derived
 *   one row, cleaned 20 cache lines of 32        derived (ARM926EJ-S)
 *
 * Contract, because it is what makes the dirty-row path safe: a caller marks
 * rows, then flushes. It may not write pixels while a flush is in flight, and
 * the flush is a state machine driven from the yield loop rather than a loop
 * that waits on hardware (§12.12).
 */
#ifndef DEN_FB_H_INCLUDED
#define DEN_FB_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_lcd.h"

#define DEN_FB_W 320u
#define DEN_FB_H 240u
#define DEN_FB_PIXELS (DEN_FB_W * DEN_FB_H)         /* 76,800 */
#define DEN_FB_BYTES (DEN_FB_PIXELS * 2u)           /* 153,600 */
#define DEN_FB_ROW_BYTES (DEN_FB_W * 2u)            /* 640 */
#define DEN_FB_DIRTY_WORDS ((DEN_FB_H + 31u) / 32u) /* 8 words = 240 bits */

typedef uint16_t den_rgb565;

/* Primaries and the two ends. Test patterns are allowed to be ugly; §5's
 * palette, dither and type are frozen and none of them appears here. */
#define DEN_RGB565_BLACK 0x0000u
#define DEN_RGB565_WHITE 0xFFFFu
#define DEN_RGB565_RED 0xF800u
#define DEN_RGB565_GREEN 0x07E0u
#define DEN_RGB565_BLUE 0x001Fu
#define DEN_RGB565_GREY 0x4208u

typedef struct den_fb_stat
{
    uint32_t flushes;      /* completed flush sequences */
    uint32_t bands;        /* window setups, one per DMA transfer */
    uint32_t rows;         /* rows pushed, summed */
    uint32_t bytes;        /* bytes handed to the DMA, summed */
    uint32_t dirty_marks;  /* rows marked, summed — changes, not redraws */
} den_fb_stat;

typedef struct den_fb
{
    den_rgb565 *pixels;    /* 76,800 pixels: the only buffer there is */
    den_lcd *lcd;
    uint32_t dirty[DEN_FB_DIRTY_WORDS];
    uint16_t next_row;     /* where the flush resumes looking */
    uint16_t band_y0;      /* start row of the DMA band currently in flight */
    uint16_t band_y1;      /* exclusive end row of the band in flight */
    uint8_t band_active;   /* non-zero while a DMA band has not yet retired */
    uint8_t flushing;
    den_fb_stat stat;
} den_fb;

void den_fb_bind(den_fb *fb, den_rgb565 *pixels, den_lcd *lcd);

void den_fb_mark_all(den_fb *fb);
void den_fb_mark_row(den_fb *fb, uint16_t y);
void den_fb_mark_rect(den_fb *fb, uint16_t x, uint16_t y, uint16_t w, uint16_t h);
uint32_t den_fb_dirty_rows(const den_fb *fb);

void den_fb_fill_all(den_fb *fb, den_rgb565 colour);
void den_fb_fill_rect(den_fb *fb, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      den_rgb565 colour);

/* Start a flush. Clears the previous sequence's counters of work, not of
 * history: `stat` accumulates for the life of the bind. */
den_err den_fb_flush_begin(den_fb *fb);

/* One step: completes the band in flight, then starts the next gap-free run of
 * dirty rows. `done` is set when nothing is left. Each step does at most one
 * window setup and at most one DMA start. */
den_err den_fb_flush_step(den_fb *fb, uint8_t *done);

#endif /* DEN_FB_H_INCLUDED */
