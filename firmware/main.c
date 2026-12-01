/* DenPod firmware — the program itself. See main.h.
 *
 * §10.8's first item is the clock, and it is already running: the bootloader
 * started timer E and the counter survives the jump, so this program installs
 * den_timer_now_us as core's time source instead of initialising a second owner
 * for one counter (den_timer.h). The read needs no state of this image's — the
 * register is the counter — which is what lets one clock serve two images.
 * There is one error vocabulary (§12.15), in shared/core/den_err.h, and this
 * file includes no second one.
 *
 * What this program composes, in §10.8's order: the PMU and the light, the
 * panel (warm or cold), the drive and §9.5's partition, then §9.9's index and
 * the audio path. The first two are steps of den_app's sequence; the drive, the
 * index and the audio path are opened here because they are board facts and
 * bridges, not screens. §12.2's arrow still points one way: nothing under
 * shared/ includes this directory.
 *
 * The handshake from §10.5 is still a reported seam. What this file does read
 * from the bootloader's page is one fact: whether the panel it handed over is
 * already lit (§10.7's warm handoff). The page's wire form begins with the
 * eight magic bytes; a page that does not is not one this image claims to
 * understand, and the boot is cold. */
#include "den_backlight.h"
#include "den_board_6g.h"
#include "den_timer.h"
#include "den_app.h"
#include "den_library_bridge.h"
#include "den_playback_bridge.h"
#include "den_pmu.h"
#include "den_power.h"
#include "den_prefs.h"
#include "den_storage.h"
#include "den_usb_bridge.h"
#include "main.h"

/* One instance of each, in .bss. §12.10 gives every subsystem an arena sized at
 * compile time rather than an allocator, and this is where the firmware's lives:
 * the framebuffer inside den_app is §12.8's working set (153,600 bytes, derived
 * from the panel, not chosen), and none of these names is visible outside
 * this program. It is also the one file allowed to know which board it is on
 * (§12.3). */
static den_app        s_app;
static den_pmu        s_pmu;
static den_backlight  s_light;
static den_usb_bridge s_usb;
static den_storage    s_storage;
static den_prefs      s_prefs;
static den_library_bridge s_library;
static den_playback_bridge s_playback;

/* Written after den_start has zeroed .bss, from the page the bootloader passed.
 * A static would be zeroed by the loop; this is why it is assigned last. */
static uint8_t s_warm_boot;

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

/* The cable sample that decides whether the drive belongs to the bridge. The
 * USB bridge already samples VBUS every DEN_USB_BRIDGE_VBUS_MS; this one exists
 * only while the storage window is open, so a cable that appears is seen one
 * pass before the bridge would power the same rail. */
#define DEN_MAIN_VBUS_MS 20u

static uint32_t s_last_vbus_ms;
static uint8_t s_vbus_seen;
static uint8_t s_storage_released; /* the rail was given to the bridge */

/* Open §9.5's partition through the storage window, if the MBR named one. A
 * partition that is absent or whose headers do not validate is not an error:
 * settings then live for the session, exactly as they did before a drive was
 * composed (§9.4: never format on device). */
static void fw_bind_prefs(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    if (s_storage.open == 0u)
        return;
    if (!den_storage_state_window(&s_storage, &base, &length))
        return;
    if (den_prefs_open(&s_prefs, &s_storage.ata, &s_storage.ident, base, length,
                       NULL, NULL)
        == DEN_OK)
    {
        (void)den_app_set_prefs(&s_app, &s_prefs);
    }
}

/* Release the drive before a cable makes the USB bridge power the same rail. */
static void fw_release_for_usb(uint32_t now)
{
    uint8_t vbus = 0u;

    if (s_storage.open == 0u)
        return;
    if ((s_vbus_seen != 0u)
        && ((uint32_t)(now - s_last_vbus_ms) < DEN_MAIN_VBUS_MS))
        return;
    s_vbus_seen = 1u;
    s_last_vbus_ms = now;
    if (den_board_6g_usb_vbus(&s_pmu, &vbus) != DEN_OK)
        return;
    if (vbus == 0u)
        return;

    /* The bridge is about to own the rail. The player stops, the settings
     * unbind, and §9.5's window is closed before the controller is touched. */
    den_playback_bridge_stop(&s_playback);
    (void)den_app_set_prefs(&s_app, NULL);
    den_library_bridge_close(&s_library);
    (void)den_app_set_library(&s_app, NULL);
    den_playback_bridge_bind_library(&s_playback, NULL);
    den_storage_release(&s_storage);
    s_storage_released = 1u;
}

/* The cable has left and the bridge has stopped: take the drive back, re-read
 * its partitions (the companion may have changed them) and rebuild the index. */
static void fw_reclaim_after_usb(void)
{
    if ((s_storage_released == 0u) || (s_storage.open != 0u))
        return;
    s_storage_released = 0u;
    if (den_storage_reopen(&s_storage) != DEN_OK)
        return;
    fw_bind_prefs();
    den_library_bridge_init(&s_library, &s_app);
    if (den_library_bridge_open_hfs(&s_library, &s_storage) == DEN_OK)
    {
        (void)den_app_set_library(&s_app, &s_library);
        den_playback_bridge_bind_library(&s_playback, &s_library);
    }
}

/* The index is group 1 in §10.8, so it opens after the panel has a picture. A
 * missing volume or index leaves the library bound to nothing; the screens then
 * open empty rather than the program refusing to boot. */
static void fw_open_library(void)
{
    den_library_bridge_init(&s_library, &s_app);
    if ((s_storage.open != 0u)
        && (den_library_bridge_open_hfs(&s_library, &s_storage) == DEN_OK))
    {
        (void)den_app_set_library(&s_app, &s_library);
        den_playback_bridge_bind_library(&s_playback, &s_library);
    }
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

    /* The light, programmed and left **off** on a cold boot (§10.7). On a warm
     * handoff the bootloader's light is already on and den_backlight_attach
     * changes nothing — the panel it is showing stays visible through the
     * firmware's own start. */
    if (s_warm_boot != 0u) {
        if (den_backlight_attach(&s_light, &s_pmu,
                                 (uint8_t)DEN_MAIN_LIGHT_LEVEL) != DEN_OK) {
            den_power_reset();
        }
    } else if (den_backlight_init(&s_light, &s_pmu,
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
    (void)den_app_set_warm_boot(&s_app, s_warm_boot);

    /* The mass-storage bridge is bound and idle: connecting the OTG core is
     * what a cable does, and a device that is not plugged in must not power a
     * PHY it cannot use. The clock is the one above, not a second owner of the
     * counter (§10.8). */
    if (den_usb_bridge_init(&s_usb, &s_pmu, fw_clock_ms, NULL) != DEN_OK) {
        den_power_reset();
    }

    /* §10.8's order, to completion, before the loop. The pass that finishes it
     * draws §4.1's Root screen. A refused panel is a reset (§10.9), not a dark
     * device that pretends to have booted.
     *
     * The panel comes first because a spun-down drive can take ten seconds to
     * answer IDENTIFY, and a warm handoff exists to keep the bootloader's frame
     * visible — not to replace it with ten seconds of nothing while the MBR is
     * read. The state partition and the index follow below. */
    for (;;) {
        den_err status = den_app_poll(&s_app);

        if (status == DEN_OK) {
            break;
        }
        if (status != DEN_ERR_BUSY) {
            den_power_reset();
        }
    }

    /* §9.5: the drive, then the state partition through the window the MBR
     * named. A drive that answers nothing is not a refusal to boot; the
     * settings then live for the session (§9.4). The binding happens after the
     * boot, so den_app_set_prefs restores the accent and the timeout now. */
    if (den_storage_open(&s_storage, &s_pmu, fw_clock_ms, NULL) == DEN_OK) {
        fw_bind_prefs();
    }

    /* §10.8 group 1 and the audio path: the panel has a picture, so the index
     * may open. The playback bridge is composed even when the index is absent —
     * an empty queue is the stopped state, not an error. */
    fw_open_library();
    den_playback_bridge_init(&s_playback, &s_app);
    if (s_library.open != 0u) {
        den_playback_bridge_bind_library(&s_playback, &s_library);
    }
    (void)den_app_set_playback(&s_app, &s_playback);

    /* §12.11's loop: one pass per poll, no sleep, no timer interrupt, and the
     * watchdog inside den_sched measuring each participant against the slice it
     * declared. The only error this loop can see is DEN_ERR_TIMEOUT, and only
     * while §10.8's order is still running; a booted image returns DEN_OK from
     * every pass.
     *
     * The bridge runs beside the screen. `should_reset` is its one answer to
     * the program: an ejected volume, or a cable that left with bytes written,
     * is a volume the next boot must not trust without reading it again. */
    {
        uint8_t was_usb_active = 0u;

        for (;;) {
            uint32_t now = fw_clock_ms(NULL);

            /* The drive belongs to one owner at a time: the cable wins, and the
             * release happens before the bridge powers the rail. */
            fw_release_for_usb(now);

            if (den_app_poll(&s_app) == DEN_ERR_TIMEOUT) {
                den_power_reset();
            }

            /* §4.1's sleep timer fired: den_app has already cleared it, dropped
             * the light and marked the flag. The program turns the device off
             * through the PMU's own standby path — the same act as the power
             * button — after stopping the cable and the drive, so a write is
             * never cut in half. */
            if (s_app.sleep_expired != 0u) {
                s_app.sleep_expired = 0u;
                den_playback_bridge_stop(&s_playback);
                den_usb_bridge_shutdown(&s_usb);
                den_storage_release(&s_storage);
                (void)den_board_6g_power_off(&s_pmu);
                for (;;) {
                }
            }

            den_usb_bridge_poll(&s_usb);
            if ((s_usb.active != 0u) && (was_usb_active == 0u)) {
                was_usb_active = 1u;
                (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_SYNC);
            } else if ((s_usb.active == 0u) && (was_usb_active != 0u)) {
                was_usb_active = 0u;
                fw_reclaim_after_usb();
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
 * would be an undefined symbol at link time rather than a quiet byte loop.
 *
 * The warm flag is read *before* the zeroing, into a local: the bootloader's
 * page is outside .bss, and the answer is the only thing this program needs
 * from it before the panel step runs. It is stored after the loop because a
 * static would otherwise be cleared with everything else. */
void den_start(const void *boot_info)
{
    static const uint8_t magic[8] = {
        'D', 'E', 'N', 'P', 'I', 'N', 'F', 'O'
    };
    volatile uint32_t *word;
    uint8_t warm = 0u;
    uint32_t i;

    if (boot_info != NULL) {
        const uint8_t *page = (const uint8_t *)boot_info;

        warm = 1u;
        for (i = 0u; i < 8u; ++i) {
            if (page[i] != magic[i]) {
                warm = 0u;
                break;
            }
        }
    }

    for (word = (volatile uint32_t *)_bss_start;
         word < (volatile uint32_t *)_bss_end; word++) {
        *word = 0u;
    }

    s_warm_boot = warm;

    den_main();

    /* den_main is noreturn. If it ever returned, stopping is the only safe
     * answer, exactly as entry.S says: a second attempt at boot is not. */
    for (;;) {
    }
}
