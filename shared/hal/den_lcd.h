/* den_lcd.h — the S5L8702 LCD interface controller and the PL080 channel that
 * feeds it.
 *
 * §12.16: one framebuffer in DRAM, fed to the panel by DMA, redrawn by dirty
 * rows. This header is the bottom half of that sentence and nothing above it.
 *
 * What the hardware actually is, because the design leans on it: the panel on
 * this board is an 8080-parallel MPU panel with its own GRAM (ILI9320/9326
 * class). The S5L8702 does not scan a framebuffer out to the panel; it pushes
 * pixels into the panel's GRAM through a window, by DMA, from DRAM. Three
 * consequences the rest of the design already assumed:
 *
 *   - the picture in DRAM survives a panel that has forgotten its own GRAM,
 *     which is what makes one framebuffer and no double buffer enough;
 *   - a dirty *row* is a contiguous run of DRAM and becomes one DMA band, so
 *     redrawing one row is one window and one short transfer;
 *   - the panel keeps showing what it has while the controller is idle, so a
 *     wake needs no repaint to avoid a flash — only the discipline not to
 *     touch the panel before the content is there.
 *
 * The command values below are the donor's (§16.6): they are a description of
 * a chip, not a design, and they are carried with the sequence they came in.
 */
#ifndef DEN_LCD_H_INCLUDED
#define DEN_LCD_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_err.h"

/* The two command sets this board is seen with (§16.6, donor
 * firmware/target/arm/s5l8702/ipod6g/lcd-6g.c). */
typedef enum den_lcd_cmd_width
{
    DEN_LCD_CMD_8 = 0,  /* commands 0x2a/0x2b/0x2c, one byte each */
    DEN_LCD_CMD_16 = 1  /* registers 0x210/0x211/0x212/0x213/0x202 */
} den_lcd_cmd_width;

/* A panel's bring-up is data, not code: the sequence language is the donor's,
 * renamed, and every table in board/ is a transcription of a donor table.
 *
 *   DEN_LCD_CMD(n) | command, then n data words
 *   DEN_LCD_US(n)                  wait
 *   DEN_LCD_MS(n)
 *   DEN_LCD_END
 */
enum
{
    DEN_LCD_OP_END = 0,
    DEN_LCD_OP_CMD = 1,
    DEN_LCD_OP_US = 2,
    DEN_LCD_OP_MS = 3
};

#define DEN_LCD_CMD(n) ((uint16_t)(DEN_LCD_OP_CMD | ((uint16_t)(n) << 8)))
#define DEN_LCD_US(n) ((uint16_t)(DEN_LCD_OP_US | ((uint16_t)(n) << 8)))
#define DEN_LCD_MS(n) ((uint16_t)(DEN_LCD_OP_MS | ((uint16_t)(n) << 8)))
#define DEN_LCD_END ((uint16_t)DEN_LCD_OP_END)

typedef struct den_lcd_panel
{
    uint16_t width;             /* the panel's own geometry, never the driver's */
    uint16_t height;
    uint8_t type;
    uint8_t cmd_width;          /* den_lcd_cmd_width */
    uint8_t sleep_powers_off;   /* the sleep sequence cuts the panel's supply,
                                 * so its GRAM is gone when it comes back */
    const uint16_t *seq_init;   /* everything up to, not including, display on */
    const uint16_t *seq_on;     /* display on, and nothing else */
    const uint16_t *seq_off;    /* display off */
    const uint16_t *seq_sleep;  /* display off, then sleep in */
    const uint16_t *seq_awake;  /* supply and sleep out, up to not-including on */
} den_lcd_panel;

/* One PL080 descriptor: the DMA gathers across a list of these (§12.9), which
 * is why a 153,600-byte frame does not need one contiguous transfer. */
typedef struct den_dma_lli
{
    uint32_t src;
    uint32_t dst;
    uint32_t link;      /* next descriptor, low two bits are the bus attribute */
    uint32_t control;
} den_dma_lli;

#define DEN_LCD_DMA_MAX_COUNT 4095u     /* DMACCxCONTROL count is 12 bits */
#define DEN_LCD_MAX_LLI 20u             /* ceil(320*240 / 4095) = 19 */

/* The time columns are measured on core's clock (den_time.h, §12.2), which the
 * caller installs once for the whole image; without a source they read zero and
 * the work counters still stand. */
typedef struct den_lcd_stat
{
    uint32_t pushes;        /* completed band transfers */
    uint32_t frames;        /* completed full-frame transfers */
    uint32_t rows;          /* rows pushed, summed */
    uint32_t pixels;        /* 16-bit transfers, summed */
    uint32_t bytes;         /* bytes read from DRAM by the DMA, summed */
    uint32_t llis;          /* descriptors built, summed */
    uint32_t cache_lines;   /* 32-byte lines cleaned, summed */
    uint32_t cmd_writes;    /* writes to LCD_WCMD and LCD_WDATA */
    uint32_t busy_polls;    /* reads of the controller's busy bit */
    uint32_t window_setups; /* windows programmed, summed */

    /* Filled from core's clock after a push. On the host these measure the
     * model; on a device they are the fill time §14.7 is waiting for. */
    uint32_t us_last;
    uint32_t us_max;
} den_lcd_stat;

typedef struct den_lcd
{
    const den_lcd_panel *panel;
    den_dma_lli *lli;       /* arena, supplied by the caller (§12.10) */
    uint32_t lli_count;
    uint32_t chunk;         /* descriptors in the transfer in flight */
    uint32_t t_start;
    uint32_t push_polls;    /* polls spent waiting for the active DMA band */
    den_err push_error;     /* stop reason held until ACTIVE falls */
    den_lcd_stat stat;
    uint8_t initialised;    /* the panel has run its init sequence once */
    uint8_t display_on;
    uint8_t powered;        /* controller clock and bus mode are live */
    uint8_t push_pending;
    uint8_t has_frame;      /* a push has completed since probe: GRAM holds a
                             * frame, so the light may be allowed on */
} den_lcd;

/* Bind the controller to a panel and an arena. No hardware is touched. */
den_err den_lcd_probe(den_lcd *lcd, const den_lcd_panel *panel,
                      den_dma_lli *lli_arena, uint32_t lli_count);

/* Bind to a panel the bootloader already brought up, for a warm handoff from
 * the bootloader to the firmware: probe's validation and binding, the clock
 * gates and bus mode den_lcd_power_on installs, and nothing else. It never runs
 * the panel's init sequence, never writes GRAM and never changes the display
 * on/off state — the bootloader's picture and its lit panel are exactly what
 * must survive. The driver's flags say so: initialised, display_on, has_frame
 * and powered are all set, because the panel in front of us is already showing
 * one. */
den_err den_lcd_attach(den_lcd *lcd, const den_lcd_panel *panel,
                       den_dma_lli *lli_arena, uint32_t lli_count);

/* Clock gate, phase timing, command-mode select. Idempotent; no panel traffic,
 * so it may run before anything else in the boot order (§10.8). */
den_err den_lcd_power_on(den_lcd *lcd);

/* Run the panel's init sequence. Refuses if it already ran: on this design that
 * is the difference between a cold start and a wake, and a second init is how a
 * wake becomes a flash. */
den_err den_lcd_init_panel(den_lcd *lcd);

/* Display on. Refused unless a push has completed since probe, which is the
 * checkable half of §10.7: the frame that should be visible is already in GRAM.
 * The other half — that it is the *right* frame — is the caller's, and the panel
 * model in the host suite is the second opinion. */
den_err den_lcd_display_on(den_lcd *lcd);
den_err den_lcd_display_off(den_lcd *lcd);

/* Program the GRAM write window and the memory-write command. */
den_err den_lcd_window(den_lcd *lcd, uint16_t x, uint16_t y,
                       uint16_t w, uint16_t h);

/* Start a transfer of `n_pixels` 16-bit pixels from DRAM into the window.
 *
 * Returns as soon as the channel is running: no spin on hardware (§12.12).
 * den_lcd_push_poll() is the completion half, driven from the yield loop.
 * `done` means the source buffer is free. After a timeout or bus error the
 * driver disables the channel but keeps `push_pending` set until ACTIVE falls;
 * meanwhile poll returns DEN_OK with `done == 0`. The drain is bounded by
 * DEN_LCD_POLL_LIMIT polls: a controller that never drops ACTIVE force-retires
 * and the saved error is returned with `done == 1`. Callers must not reuse or
 * overwrite the source while `push_pending` is set.
 */
den_err den_lcd_push_start(den_lcd *lcd, const void *pixels, uint32_t n_pixels);
den_err den_lcd_push_poll(den_lcd *lcd, uint8_t *done);

/* Panel sleep, and the wake that must not flash.
 *
 * wake_prepare() restores the clock gate, the command mode and the panel's
 * supply/sleep-out, and stops there. It never writes GRAM and never re-runs a
 * whole boot init unless the sleep itself powered the panel down — in which
 * case the panel's GRAM is gone and the caller must repaint before
 * den_lcd_display_on(). */
den_err den_lcd_sleep(den_lcd *lcd);
den_err den_lcd_wake_prepare(den_lcd *lcd);

#endif /* DEN_LCD_H_INCLUDED */
