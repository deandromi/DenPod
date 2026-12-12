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
#include "den_boot_info.h"
#include "den_codec.h"
#include "den_i2s.h"
#include "den_timer.h"
#include "den_app.h"
#include "den_library_bridge.h"
#include "den_playback_bridge.h"
#include "den_pmu.h"
#include "den_power.h"
#include "den_prefs.h"
#include "den_promote.h"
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

/* §11.2's last jump, in .bss: the CS42L55 and the S5L8702's IIS transmitter.
 * Both are brought up after the panel has a picture, because a codec that is
 * powered but never un-muted costs nothing and a dark screen costs a boot. */
static den_codec      s_codec;
static den_i2s        s_i2s;

/* What den_start copies out of the page before it zeroes .bss (see its own
 * comment there). The raw bytes are kept so den_main can decode them once the
 * clock and the PMU are up, and `valid` says whether the page decoded. */
static uint8_t        s_boot_info_raw[DEN_BOOT_INFO_BYTES];
static uint8_t        s_have_boot_info;
static uint8_t        s_boot_info_valid;
static den_boot_info  s_boot_info;

/* Written after den_start has zeroed .bss, from the page the bootloader passed.
 * A static would be zeroed by the loop; this is why it is assigned last. */
static uint8_t s_warm_boot;

/* §3.6's battery reading: the PMU's ADC is polled once every two seconds, which
 * is the screen's own cadence and not a display refresh. */
#define DEN_MAIN_BATTERY_MS 2000u

static uint32_t s_battery_ms;
static uint8_t s_battery_seen;

static uint32_t s_clock_last_us;
static uint32_t s_clock_ms_acc;
static uint32_t s_clock_rem_us;

/* The bridge's monotonic millisecond clock, accumulated from deltas on the
 * wrapping 32-bit microsecond timer so dividing by DEN_US_PER_MS never jumps
 * backwards every 71.6 minutes. DEN_US_PER_MS is a constant, so division and
 * modulo compile without helper calls (§1.2, §13.9). */
static uint32_t fw_clock_ms(void *context)
{
    uint32_t now = den_timer_now_us();
    uint32_t delta = now - s_clock_last_us;

    (void)context;
    s_clock_last_us = now;
    s_clock_rem_us += delta;
    s_clock_ms_acc += s_clock_rem_us / DEN_US_PER_MS;
    s_clock_rem_us %= DEN_US_PER_MS;
    return s_clock_ms_acc;
}

/* §3.6's charging screen, on the PMU's own cadence: one ADC conversion every
 * two seconds, and the screen decides for itself whether the cable owns it. A
 * refused reading is not an error: the previous one stays on the screen. */
static void fw_poll_battery(uint32_t now)
{
    den_battery_status batt;

    if ((s_battery_seen != 0u)
        && ((uint32_t)(now - s_battery_ms) < DEN_MAIN_BATTERY_MS))
        return;
    s_battery_seen = 1u;
    s_battery_ms = now;
    if (den_board_6g_battery(&s_pmu, &batt) == DEN_OK)
        (void)den_app_update_battery(&s_app, &batt, s_usb.active);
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

static void fw_import_companion_settings(void)
{
    uint8_t buf[DEN_PREFS_SETTINGS_BIN_BYTES];
    size_t got = 0u;

    if (den_library_bridge_read_settings_bin(&s_library, buf, &got) == 0) {
        (void)den_app_import_settings_bin(&s_app, buf, got);
    }
}

static uint8_t s_reclaim_pending;
static uint32_t s_reclaim_ms;

/* The cable has left and the bridge has stopped: take the drive back, re-read
 * its partitions (the companion may have changed them) and rebuild the index.
 * Leaves s_storage_released set if reopen refuses so the main loop can retry. */
static void fw_reclaim_after_usb(void)
{
    if ((s_storage_released == 0u) || (s_storage.open != 0u))
        return;
    if (den_storage_reopen(&s_storage) != DEN_OK)
        return;
    s_storage_released = 0u;
    s_reclaim_pending = 0u;
    fw_bind_prefs();
    den_library_bridge_init(&s_library, &s_app);
    if (den_library_bridge_open_hfs(&s_library, &s_storage) == DEN_OK)
    {
        (void)den_app_set_library(&s_app, &s_library);
        den_playback_bridge_bind_library(&s_playback, &s_library);
        fw_import_companion_settings();
        den_playback_bridge_restore_queue(&s_playback);
    }
    else if (s_library.degraded != 0u)
    {
        s_app.ui_router.error.code_text = s_library.error_code;
        s_app.ui_router.error.title = s_library.error_title;
        s_app.ui_router.error.detail_text = s_library.error_detail;
        s_app.ui_router.error.safe_mode_available = 1u;
        (void)den_prefs_log_failure(&s_prefs, DEN_PREFS_FAIL_SRC_FIRMWARE,
                                    9u, 1u, 0u);
        (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ERROR);
    }
}

/* The index is group 1 in §10.8, so it opens after the panel has a picture. */
static void fw_open_library(void)
{
    den_library_bridge_init(&s_library, &s_app);
    if ((s_storage.open != 0u)
        && (den_library_bridge_open_hfs(&s_library, &s_storage) == DEN_OK))
    {
        (void)den_app_set_library(&s_app, &s_library);
    }
}

/* §10.5's promotion as den_promote asks for it: the drive for the write, the
 * settings store for the record when it does not land. */
static den_err fw_promote_slot(void *context, uint32_t slot)
{
    return den_storage_promote_slot((den_storage *)context, slot);
}

static den_err fw_promote_active(void *context)
{
    return den_storage_promote_active((den_storage *)context);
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

    /* §10.5's page: decode it once. The magic alone said "the panel is lit";
     * the decoded page says whether the image was verified and which slot it
     * came from, which is the fact promotion needs. A page that does not decode
     * is not one this build wrote, and the boot stays cold (§10.7). */
    if (s_have_boot_info != 0u) {
        if (den_boot_info_decode(s_boot_info_raw, &s_boot_info)
            == DEN_REFUSE_NONE) {
            s_boot_info_valid = 1u;
            s_warm_boot = 1u;
        }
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

    /* §10.5's promotion, and only after the program's own self-test: the panel
     * came up, the wheel polls, the clock and the PMU answered — the image has
     * proven itself, so the slot the bootloader started it from is marked good.
     * A drive that did not open is no promotion; a refusal is counted by
     * den_storage and the device boots on.
     *
     * The handoff page names the slot only when it is one this build wrote. An
     * older bootloader's page (or none) cannot, so the fallback asks the state
     * which slot is active; a page that says the image was not verified is not
     * a promotion either. A promotion that fails is recorded, not discarded:
     * with the result void-cast, a device that never promoted looked exactly
     * like a device that had nothing to promote (den_promote.h). */
    if (s_storage.open != 0u) {
        den_promote_io promote;

        promote.promote_context = &s_storage;
        promote.log_context = &s_prefs;
        promote.promote_slot = fw_promote_slot;
        promote.promote_active = fw_promote_active;
        promote.log_failure = den_promote_log_to_prefs;
        den_promote_after_self_test(&promote, s_boot_info_valid,
                                    s_boot_info.verified, s_boot_info.slot);
    }

    /* §10.8 group 1 and the audio path: the panel has a picture, so the index
     * may open. The playback bridge is composed even when the index is absent —
     * an empty queue is the stopped state, not an error. */
    fw_open_library();
    den_playback_bridge_init(&s_playback, &s_app);
    if (s_library.open != 0u) {
        den_playback_bridge_bind_library(&s_playback, &s_library);
        fw_import_companion_settings();
        den_playback_bridge_restore_queue(&s_playback);
    } else if ((s_storage.open != 0u) && (s_library.degraded != 0u)) {
        s_app.ui_router.error.code_text = s_library.error_code;
        s_app.ui_router.error.title = s_library.error_title;
        s_app.ui_router.error.detail_text = s_library.error_detail;
        s_app.ui_router.error.safe_mode_available = 1u;
        (void)den_prefs_log_failure(&s_prefs, DEN_PREFS_FAIL_SRC_FIRMWARE,
                                    9u, 0u, 0u);
        (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ERROR);
    }

    /* §11.2's last jump: the codec and the transmitter. Either can refuse and
     * the other is still bound; both refusing leaves the composed path ending
     * at the ring, which is a quiet device and not a failed boot (§11.7's
     * output is measured on a bench, not here). */
    {
        den_codec *codec = NULL;
        den_i2s *i2s = NULL;

        if (den_codec_init(&s_codec, &s_pmu) == DEN_OK) {
            codec = &s_codec;
        }
        if (den_i2s_init(&s_i2s, 44100u) == DEN_OK) {
            i2s = &s_i2s;
        }
        den_playback_bridge_bind_audio(&s_playback, codec, i2s);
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

        fw_poll_battery(fw_clock_ms(NULL));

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
                (void)den_codec_power_off(&s_codec);
                (void)den_i2s_stop(&s_i2s);
                den_usb_bridge_shutdown(&s_usb);
                den_storage_release(&s_storage);
                if (den_board_6g_power_off(&s_pmu) != DEN_OK) {
                    den_power_reset();
                }
                for (;;) {
                }
            }

            den_usb_bridge_poll(&s_usb);
            if (s_usb.should_reset != 0u) {
                den_power_reset();
            }
            if ((s_usb.active != 0u) && (was_usb_active == 0u)) {
                was_usb_active = 1u;
                s_reclaim_pending = 0u;
                (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_SYNC);
            } else if (s_usb.active == 0u) {
                if (was_usb_active != 0u) {
                    was_usb_active = 0u;
                    s_reclaim_pending = 1u;
                    s_reclaim_ms = now - DEN_MAIN_VBUS_MS;
                    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
                } else if ((s_storage_released != 0u) && (s_usb.vbus == 0u)
                           && (s_reclaim_pending == 0u)) {
                    /* Storage was released for VBUS before a failed connect:
                     * reclaim once VBUS leaves even though active stayed 0. */
                    s_reclaim_pending = 1u;
                    s_reclaim_ms = now - DEN_MAIN_VBUS_MS;
                }
                if ((s_reclaim_pending != 0u)
                    && ((uint32_t)(now - s_reclaim_ms) >= DEN_MAIN_VBUS_MS)) {
                    s_reclaim_ms = now;
                    fw_reclaim_after_usb();
                }
            }

            /* §3.6's cable, after USB data state settles so a host connection
             * enters Sync first and Charging stays for wall adapters. */
            fw_poll_battery(now);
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
    uint8_t page[DEN_BOOT_INFO_BYTES];
    uint8_t warm = 0u;
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof page; ++i) {
        page[i] = 0u;
    }

    if (boot_info != NULL) {
        const uint8_t *bytes = (const uint8_t *)boot_info;

        /* The whole page is copied *before* .bss is zeroed: it lives outside
         * this image, but the copy is a local and the loop below cannot reach
         * it. A page that decodes is the warm handoff's own proof; the magic
         * is kept as the fallback a page from an older bootloader still reads
         * as (§10.7). */
        for (i = 0u; i < (uint32_t)sizeof page; ++i) {
            page[i] = bytes[i];
        }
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
    s_have_boot_info = (boot_info != NULL) ? 1u : 0u;
    s_boot_info_valid = 0u;
    for (i = 0u; i < (uint32_t)sizeof page; ++i) {
        s_boot_info_raw[i] = page[i];
    }

    den_main();

    /* den_main is noreturn. If it ever returned, stopping is the only safe
     * answer, exactly as entry.S says: a second attempt at boot is not. */
    for (;;) {
    }
}
