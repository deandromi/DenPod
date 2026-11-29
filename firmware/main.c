/* DenPod firmware — the program itself. See main.h.
 *
 * §10.8's first item is the clock, and it is already running: the bootloader
 * started timer E and the counter survives the jump, so this program installs
 * den_timer_now_us as core's time source instead of initialising a second owner
 * for one counter (den_timer.h). The read needs no state of this image's — the
 * register is the counter — which is what lets one clock serve two images.
 * There is one error vocabulary (§12.15), in shared/core/den_err.h, and this
 * file includes no second one. */
#include "den_backlight.h"
#include "den_board_6g.h"
#include "den_timer.h"
#include "den_app.h"
#include "den_pmu.h"
#include "den_power.h"
#include "main.h"

/* One instance of each, in .bss. §12.10 gives every subsystem an arena sized at
 * compile time rather than an allocator, and this is where the firmware's lives:
 * the framebuffer inside den_app is §12.8's working set (153,600 bytes, derived
 * from the panel, not chosen), and none of these three names is visible outside
 * this program. It is also the one file allowed to know which board it is on
 * (§12.3). */
static den_app       s_app;
static den_pmu       s_pmu;
static den_backlight s_light;

/* The ends of .bss, from firmware.ld. They are addresses, not objects: the
 * script aligns both to the word the loop below stores, which is why the type
 * here is a word pointer and the cast needs no alignment repair. */
extern uint8_t _bss_start[];
extern uint8_t _bss_end[];

/* §5.5 owns how bright the screen is and no setting exists yet, so this is a
 * provisional value (§14.2): Rockbox's own default for the chip, enough to see a
 * test pattern on a bench. The setting replaces it.
 *
 * The PCF5063x's LEDOUT register (0x28) is six bits wide, 0x00..0x3F: Rockbox's
 * ipod6g target header bounds the setting at MAX_BRIGHTNESS_SETTING 0x3F and
 * defaults to DEFAULT_BRIGHTNESS_SETTING 0x20 (pcf5063x.h names 0x28 LEDOUT).
 * This value was 0x80, which was not half of the range — the chip kept the low
 * six bits, saw 0x00, and drove no current, so the panel stayed dark. */
#define DEN_MAIN_LIGHT_LEVEL 0x20u

/* The click wheel's raw word, before board/6g provides the real reader.
 *
 * Provisional, and deliberately the idlest possible answer: zero is no phase
 * bit and no contact closed, which is a wheel nobody is touching. It is a
 * function and not an inline lambda because den_wheel_read_fn is a pointer, and
 * §12.3 keeps the address of the wheel's port out of every file but the board's
 * — so this one cannot read the hardware and does not pretend to. board/6g hands
 * den_app_init its own reader and this stub goes away. */
static uint32_t wheel_read_provisional(void)
{
    return 0u;
}

void den_main(void)
{
    /* §10.8's first item is the clock, and it is already running: the
     * bootloader started timer E and the counter survives the jump. This
     * installs the register read as core's time source; it starts no second
     * counter and needs no per-image state (den_timer.h). */
    if (den_time_init(den_timer_now_us) != DEN_OK) {
        den_power_reset();
    }

    /* The PMU, bound and not initialised: den_pmu_init touches the bus
     * controller — idempotent by its own contract — and writes no register of
     * the power chip. Writing a PMU register this early is how a device loses a
     * rail, which is why the module refuses to guess. */
    if (den_pmu_init(&s_pmu) != DEN_OK) {
        den_power_reset();
    }

    /* The light, programmed and left **off** (§10.7). It comes on inside
     * den_bringup_boot, after the first frame is in GRAM and the display is on,
     * and there is no other call to den_backlight_on in this program. */
    if (den_backlight_init(&s_light, &s_pmu,
                           (uint8_t)DEN_MAIN_LIGHT_LEVEL) != DEN_OK) {
        den_power_reset();
    }

    /* The fourth argument is the wheel's raw reader: the idle stub above, named
     * rather than passed as NULL so the placeholder is visible where the real
     * one will go. board/6g owns the wheel's port (§12.3) and has no reader yet;
     * the day it does, this argument is that function and nothing else here
     * changes. */
    if (den_app_init(&s_app, den_board_6g_panel(), &s_light,
                     wheel_read_provisional) != DEN_OK) {
        den_power_reset();
    }

    /* §12.11's loop: one pass per poll, no sleep, no timer interrupt, and the
     * watchdog inside den_sched measuring each participant against the slice it
     * declared. The only error this loop can see is DEN_ERR_TIMEOUT, and only
     * while §10.8's order is still running: the engine makes a refusal sticky,
     * so it returns that status on every pass after the failed step, and a
     * booted image returns DEN_OK from every pass. So the reset below answers a
     * refused boot — there is no degraded screen to show, because this image
     * has no screen to degrade, and §10.5's three-start rule is how a device
     * comes back from it — and it is not reached once the order has finished. */
    for (;;) {
        if (den_app_poll(&s_app) == DEN_ERR_TIMEOUT) {
            den_power_reset();
        }
    }
}

/* §13.4's entry, written in C: the bootloader's branch to the image base lands
 * here (firmware.ld's ENTRY and KEEP(*(.text.entry))). The stack, the MMU, the
 * clock and the PMU are already set, so the only thing this does is what
 * entry.S does in assembly for the bootloader — zero .bss — and hand over to
 * den_main.
 *
 * The loop is word-wide because firmware.ld aligns _bss_start and _bss_end to
 * four bytes. It is volatile so the compiler cannot replace it with a memset
 * libcall: there is no libc in this image (-nostdlib), and a call it invented
 * would be an undefined symbol at link time rather than a quiet byte loop. */
void den_start(const void *boot_info)
{
    volatile uint32_t *word;

    (void)boot_info; /* §10.5's hand-off: accepted, not read yet (§10.5 seam) */

    for (word = (volatile uint32_t *)_bss_start;
         word < (volatile uint32_t *)_bss_end; word++) {
        *word = 0u;
    }

    den_main();

    /* den_main is noreturn. If it ever returned, stopping is the only safe
     * answer, exactly as entry.S says: a second attempt at boot is not. */
    for (;;) {
    }
}
