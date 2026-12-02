/* den_boot_splash.h — the boot picture, on a panel that has no framebuffer yet.
 *
 * §10.7 says the screen never flashes: the first thing the panel shows is a
 * picture that is already in its GRAM. The firmware has a 153,600-byte
 * framebuffer for that; this image does not. §1.4's MOVE window is 96,256 bytes
 * and the whole bootloader is smaller than one frame, so the splash is drawn
 * into two small buffers instead — a 120x120 logo and one 320-pixel row — and
 * pushed a window at a time.
 *
 * The mark is §5.3's Vinyl Corner Studio (L3a-1), drawn here at scale 5 so it is
 * 120x120. This module deliberately does not include `shared/ui/`: that layer
 * needs `den_fb`, and a second framebuffer in IRAM is the one thing that cannot
 * fit. The geometry and the colours are the same numbers `den_ui_room.c` uses,
 * and the host suite asserts the pixels that distinguish them.
 *
 * The order is the module's, because §10.7 is about the order: GRAM first, then
 * display on, then the backlight. `den_boot_splash_error()` repaints only the
 * logo's own window, which is legal while the light is on because it changes
 * 14,400 pixels of an already-lit panel instead of lighting an empty one.
 */
#ifndef DEN_BOOT_SPLASH_H
#define DEN_BOOT_SPLASH_H

#include <stdint.h>

#include "den_backlight.h"
#include "den_board_6g.h"
#include "den_err.h"
#include "den_lcd.h"
#include "den_pmu.h"

/* The mark is 24x24 units (§5.3); scale 5 makes it 120x120. The buffer lives in
 * `.dram_bss`, not in MOVE, so the larger mark costs no IRAM. */
#define DEN_BOOT_SPLASH_SCALE 5u
#define DEN_BOOT_SPLASH_LOGO_W (24u * DEN_BOOT_SPLASH_SCALE)
#define DEN_BOOT_SPLASH_LOGO_H (24u * DEN_BOOT_SPLASH_SCALE)
#define DEN_BOOT_SPLASH_LOGO_PIXELS (DEN_BOOT_SPLASH_LOGO_W * DEN_BOOT_SPLASH_LOGO_H)

/* A chosen number, labelled per §14.2: Rockbox's own default for the chip, enough
 * to see a splash on a bench. §5.5 owns the real setting.
 *
 * The PCF5063x's LEDOUT register (0x28) is six bits wide, 0x00..0x3F: Rockbox's
 * ipod6g target header bounds the setting at MAX_BRIGHTNESS_SETTING 0x3F and
 * defaults to DEFAULT_BRIGHTNESS_SETTING 0x20 (pcf5063x.h names 0x28 LEDOUT).
 * This value was 0x80, which the chip truncated to 0x00 — no current, no
 * light. */
#define DEN_BOOT_SPLASH_LIGHT_LEVEL 0x20u

/* A transfer that has not completed in this many polls is a refusal, not a
 * longer wait (§10.9). The host model completes in one or two. */
#define DEN_BOOT_SPLASH_POLL_LIMIT 100000u

typedef enum den_boot_splash_state
{
    DEN_BOOT_SPLASH_NORMAL = 0, /* the accent mark of §5.3, with its arcs */
    DEN_BOOT_SPLASH_ERROR,      /* the blue mark of §5.3's error state */
    DEN_BOOT_SPLASH_LOW_BATTERY /* the #C63A2E red mark for <10% battery cutoff */
} den_boot_splash_state;

/* Everything the picture needs, in one caller-owned arena (§12.10): no heap, and
 * no framebuffer. At 320x240 the two buffers below are 28,800 + 640 bytes, all
 * of it in `.dram_bss` (the DMA arena), so the mark's size does not reach the
 * MOVE window. */
typedef struct den_boot_splash
{
    den_lcd lcd;
    den_dma_lli lli[DEN_LCD_MAX_LLI];   /* §12.9: the DMA gathers descriptors */
    den_pmu pmu;
    den_backlight backlight;
    uint16_t logo[DEN_BOOT_SPLASH_LOGO_PIXELS];
    uint16_t row[DEN_BOARD_6G_PANEL_W];
    uint8_t opened;
    uint8_t lit;
} den_boot_splash;

/* Bind the panel, power it, run its init sequence, and program the backlight
 * **off**. No pixel is written and the light stays off, so this may run before
 * the disk is touched (§10.8's "ATA and the panel come up together").
 *
 * Returns DEN_ERR_ARGUMENT for a NULL, DEN_ERR_STATE for a panel that is not the
 * geometry this module draws for, or whatever the HAL returned. */
den_err den_boot_splash_open(den_boot_splash *splash);

/* Clear the panel's GRAM to white, draw the 120x120 mark in its centre, then turn
 * the display on and the backlight on — in that order, which is §10.7. */
den_err den_boot_splash_show(den_boot_splash *splash);

/* Repaint the mark in §5.3's error state, in its own window. Legal after
 * den_boot_splash_show() because the panel already holds a frame and the light
 * is already on; the rest of the screen is not redrawn. */
den_err den_boot_splash_error(den_boot_splash *splash);

/* Repaint the mark in #C63A2E (empty/critical red room) or blank the 120x120
 * mark window to white for the §8 low-battery blink before power-off. */
den_err den_boot_splash_low_battery(den_boot_splash *splash);
den_err den_boot_splash_blank(den_boot_splash *splash);

/* The grid above the mark: eight rows of two bytes, MSB first, drawn as two
 * groups of eight 5x5 pips — the row's first byte at x=84, the second at x=166,
 * both on a 9 px pitch — at eight y values on a 6 px pitch (4..46), so the grid
 * ends at y=50, nine pixels above the 120x120 mark's top at y=60. Lit pips are
 * the error blue, unlit ones the hairline grey, so a dark cell and a bright one
 * read the same in any light.
 *
 * It is the step-4 report's own bytes (den_boot_diag_report.rows): sixteen bytes
 * of sector content that no band of eight bits can carry, for the case where the
 * band says "the record is not where I looked" and this says what is there.
 *
 * Legal after den_boot_splash_show() for the same reason as the error mark. The
 * mark's own window (y=60..179) and the three bands are untouched; the grid ends
 * at y=50. Returns DEN_ERR_STATE for a NULL or a picture that has not been
 * shown, or whatever a window or transfer returned. */
den_err den_boot_splash_grid(den_boot_splash *splash,
                             const uint8_t rows[8][2]);

/* The refusal code, below the mark: three bands of 12x12 pips that say which
 * boot step refused, what it returned and what the decision saw, so a
 * photograph of a stuck device is a record instead of a guess (§14.7).
 *
 * `step` lights the first band left to right, 1..5: 1 the board's ATA power,
 * 2 the disk open, 3 the state read, 4 the decision, 5 the load. `detail` is
 * the refusal's own number in bits 4..0, lit left to right in the second band;
 * its last pip is the CE-ATA strap, in the accent colour when set. `diag` is
 * the third band, bits 7..0 left to right (MSB first), and means whatever the
 * caller's step says it means: on step 4 it is the decision's own evidence,
 * and on the other steps bit 0 is set as a build sentinel so a band is never
 * mistaken for an unlit one. A pip that is not lit is hairline grey, so a dark
 * band and a bright band read the same in any light.
 *
 * Legal after den_boot_splash_show() for the same reason as the error mark: the
 * panel is lit and this repaints small windows inside an existing frame.
 *
 * Returns DEN_ERR_STATE for a NULL or a picture that has not been shown, or
 * whatever a window or transfer returned. */
den_err den_boot_splash_code(den_boot_splash *splash, uint32_t step,
                             uint32_t detail, uint8_t ceata, uint8_t diag);

#endif /* DEN_BOOT_SPLASH_H */
