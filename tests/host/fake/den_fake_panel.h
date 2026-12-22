/* den_fake_panel.h — the panel, its GRAM, the controller and the DMA channel,
 * as a model a Mac can run.
 *
 * §12.17: the HAL is the only seam, so this file sits under the real HAL and
 * answers the same register writes the chip would. What it models is chosen to
 * make the claims of this session checkable and nothing else:
 *
 *   - GRAM per pixel, so a pattern can be read back and compared;
 *   - coverage per row, so "was there a picture before the light" is a fact;
 *   - the window cursor, so a dirty-row band lands on the rows it names;
 *   - the PL080 descriptor walk, so descriptor counts are the driver's own,
 *     and its raw terminal-count status, so a frame completes when the
 *     channel has retired and not one poll earlier — and, like the chip,
 *     only when the last descriptor set DMACCxControl.I;
 *   - the panel's sleep and power-off behaviour, including the loss of GRAM
 *     when the sleep sequence cuts the supply;
 *   - the backlight, because what a person sees is the glass **and** its light:
 *     a light switched on over an empty panel is the white flash §10.7 forbids,
 *     and a panel put to sleep while lit shows its sleep sequence.
 *
 * What it does not model, and this is the honest part: scan-out, so it says
 * nothing about tearing; and time, so it says nothing about the fill time. Both
 * need the device (§14.5: tested is not run).
 */
#ifndef DEN_FAKE_PANEL_H_INCLUDED
#define DEN_FAKE_PANEL_H_INCLUDED

#include <stdint.h>

#define FP_W 320u
#define FP_H 240u

typedef enum fp_event_kind
{
    FP_EV_CMD = 1,
    FP_EV_DATA = 2,
    FP_EV_DISPLAY_ON = 3,
    FP_EV_DISPLAY_OFF = 4,
    FP_EV_SLEEP_IN = 5,
    FP_EV_SLEEP_OUT = 6,
    FP_EV_POWER_OFF = 7,
    FP_EV_POWER_ON = 8,
    FP_EV_DMA = 9,
    FP_EV_WINDOW = 10
} fp_event_kind;

typedef struct fp_event
{
    uint16_t kind;
    uint16_t arg;
} fp_event;

#define FP_MAX_EVENTS 512u
#define FP_MAX_REGIONS 8u

/* Fault counters. Any of these non-zero is a failed test, and each names the
 * way a wake or a first picture goes wrong in practice. */
typedef struct fp_state
{
    uint32_t faults_lit_without_frame;  /* display on with rows never written */
    uint32_t faults_gram_while_asleep;  /* the panel was talked to while asleep */
    uint32_t faults_alignment;          /* a window the panel cannot show */
    uint32_t faults_light_before_picture; /* the backlight came on too early */
    uint32_t faults_slept_lit;          /* the panel slept with its light on */

    uint32_t pixels_written;
    uint32_t windows;
    uint32_t dma_transfers;
    uint32_t dma_llis;
    uint32_t dma_words;
    uint32_t cmd_writes;

    uint32_t events;
    fp_event log[FP_MAX_EVENTS];

    uint32_t wait_us;                   /* total microseconds requested */
    uint32_t cache_lines;               /* lines the driver asked to be cleaned */

    uint32_t gpiocmd;                   /* last GPIOCMD write (GPIO_BASE+0x200) */
    uint32_t gpiocmd_writes;
    uint32_t gpiocmd_hist[12];

    uint8_t display_on;
    uint8_t light_on;                   /* the backlight, as the PMU reports it */
    uint8_t asleep;
    uint8_t powered;                    /* the panel's supply */
    uint8_t rows_covered;               /* 0..240 */
} fp_state;

void fp_reset(void);

/* Where "DRAM" is, for the DMA model. The driver hands the controller 32-bit bus
 * addresses — the device's truth — and the host's pointers are wider, so the
 * model needs to be told which host buffers those addresses name. Registering
 * the framebuffer and the descriptor arena is the whole of it. */
void fp_register_region(const void *base, uint32_t bytes);

/* The wiring. Called by the suite before the driver is probed; the panel type
 * also has to be visible to the board module through PDAT6, which fp_reset and
 * this function keep in step. */
void fp_configure(uint16_t panel_type, uint16_t cmd_width, uint16_t w, uint16_t h,
                  uint8_t sleep_powers_off);

uint32_t fp_read(uint32_t addr);
void fp_write(uint32_t addr, uint32_t value);

/* Cache maintenance and waits arrive here so the counters are the driver's. */
void fp_note_cache_clean(uint32_t bytes);
void fp_note_wait_us(uint32_t us);

/* The backlight, reported by the PMU model when its register 0x29 changes.
 * The judge lives here because visibility is one fact, not two: the panel and
 * its light are what a person sees, and §10.7 is about the light. */
void fp_note_light(uint8_t on);

const fp_state *fp_get(void);
uint16_t fp_pixel(uint16_t x, uint16_t y);
uint32_t fp_hash(void);

/* How many polls the fake channel stays active after it is enabled. The driver
 * must survive more than one, because the real one is not instant. */
void fp_set_dma_polls(uint32_t polls);

/* How many polls ACTIVE remains set after the channel enable is cleared while
 * a transfer is in flight. Zero models an immediate stop. */
void fp_set_dma_disable_polls(uint32_t polls);

/* Inject a PL080 DMA bus error (RAWINTERRSTS bit 0) on the next transfer enable,
 * without copying pixels into GRAM. */
void fp_set_dma_error(uint8_t on);

#endif /* DEN_FAKE_PANEL_H_INCLUDED */
