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
#include "den_usb_bridge.h"
#include "main.h"

/* One instance of each, in .bss. §12.10 gives every subsystem an arena sized at
 * compile time rather than an allocator, and this is where the firmware's lives:
 * the framebuffer inside den_app is §12.8's working set (153,600 bytes, derived
 * from the panel, not chosen), and none of these four names is visible outside
 * this program. It is also the one file allowed to know which board it is on
 * (§12.3). */
static den_app        s_app;
static den_pmu        s_pmu;
static den_backlight  s_light;
static den_usb_bridge s_usb;

/* The bridge's clock, in milliseconds, from the counter the bootloader started.
 * `den_timer_now_us()` is a register read (den_timer.h) and DEN_US_PER_MS is a
 * constant, so the division is a multiply by a reciprocal rather than a call
 * into a divide helper; firmware-checks refuses the object if it ever becomes
 * one (§1.2, §13.9). The context is unused: the counter has no per-image
 * state. */
static uint32_t fw_clock_ms(void *context)
{
    (void)context;
    return (uint32_t)(den_timer_now_us() / DEN_US_PER_MS);
}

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

    /* Enable the S5L8702 clickwheel controller and pin mux before the input
     * participant starts polling den_board_6g_wheel_read(). */
    if (den_board_6g_wheel_init() != DEN_OK) {
        den_power_reset();
    }

    if (den_app_init(&s_app, den_board_6g_panel(), &s_light,
                     den_board_6g_wheel_read) != DEN_OK) {
        den_power_reset();
    }

    /* The mass-storage bridge is bound and idle: connecting the OTG core is
     * what a cable does, and a device that is not plugged in must not power a
     * PHY it cannot use. The clock is the one above, not a second owner of the
     * counter (§10.8). */
    if (den_usb_bridge_init(&s_usb, &s_pmu, fw_clock_ms, NULL) != DEN_OK) {
        den_power_reset();
    }

    /* §9.5's state partition, which is where §5.6's accent is remembered. It is
     * deliberately unbound: this image composes no partition-map reader yet
     * (den_gaps.c's "state partition opened" is still a gap), so there is no
     * base and length to hand den_prefs. A guessed offset is how a state log
     * lands on the music volume (§9.4), so the setting lives for the session
     * and §5.6's default boots. den_app_set_prefs accepts NULL for exactly
     * this build. */
    (void)den_app_set_prefs(&s_app, NULL);

    /* §12.11's loop: one pass per poll, no sleep, no timer interrupt, and the
     * watchdog inside den_sched measuring each participant against the slice it
     * declared. The only error this loop can see is DEN_ERR_TIMEOUT, and only
     * while §10.8's order is still running: the engine makes a refusal sticky,
     * so it returns that status on every pass after the failed step, and a
     * booted image returns DEN_OK from every pass. So the reset below answers a
     * refused boot — there is no degraded screen to show, because this image
     * has no screen to degrade, and §10.5's three-start rule is how a device
     * comes back from it — and it is not reached once the order has finished.
     *
     * The bridge runs beside the screen. `should_reset` is its one answer to
     * the program: an ejected volume, or a cable that left with bytes written,
     * is a volume the next boot must not trust without reading it again. */
    {
        uint8_t was_usb_active = 0u;

        for (;;) {
            if (den_app_poll(&s_app) == DEN_ERR_TIMEOUT) {
                den_power_reset();
            }
            /* §4.1's sleep timer fired: den_app has already cleared it, dropped
             * the light and marked the flag. This tree has no power-off —
             * den_power.h offers reset and nothing else, and writing a guessed
             * PCF5063x register is how a rail is lost — so the request is
             * consumed here and the dark panel is the sleep. A touch wakes it
             * through den_app's input participant. */
            if (s_app.sleep_expired != 0u) {
                s_app.sleep_expired = 0u;
            }
            den_usb_bridge_poll(&s_usb);
            if ((s_usb.active != 0u) && (was_usb_active == 0u)) {
                was_usb_active = 1u;
                (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_SYNC);
            } else if ((s_usb.active == 0u) && (was_usb_active != 0u)) {
                was_usb_active = 0u;
                (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
            }
            if (s_usb.should_reset != 0u) {
                den_power_reset();
            }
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
