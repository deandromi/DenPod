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
#include "den_block.h"
#include "den_board.h"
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
#include "den_update.h"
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
/* The update check's workspace, in .bss like every other arena here: its
 * 4 KiB chunk must never sit on the stack. */
static den_update_work s_update_work;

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
static den_battery_status s_battery_last;
static uint8_t s_battery_valid;
static uint8_t s_battery_failures;
static den_power_guard s_battery_guard;
static uint32_t s_supply_ms;
static uint8_t s_power_supplies;

#define DEN_MAIN_CHARGE_BATTERY_MS 1000u
#define DEN_MAIN_CHARGE_SUPPLY_MS 100u

/* The hold switch, read at the wheel's own cadence: the PMU read behind
 * den_board_6g_hold is I2C, so it is throttled to every 20 ms here and the
 * last answer is OR'd into the raw wheel word den_input polls. */
static uint32_t s_hold_ms;
static uint8_t s_hold_seen;
static uint8_t s_hold_state;

static uint32_t s_clock_last_us;
static uint32_t s_clock_ms_acc;
static uint32_t s_clock_rem_us;

/* Wave 4's adaptive poll cadence. Lit (or plugged): the battery ADC every
 * 2 s, the hold switch and the USB bridge every 20 ms — the numbers this
 * loop has always run at. Dark and unplugged (pocket playback): the ADC
 * stretches to 30 s and Hold to 40 ms and USB to 100 ms, because nothing on a dark,
 * cable-less device can arrive faster than a pocket allows. The loop
 * rewrites all three each pass from the same condition. */
#define DEN_MAIN_BATTERY_DARK_MS 30000u
#define DEN_MAIN_POLL_MS 20u
#define DEN_MAIN_POLL_DARK_MS 100u

static uint32_t s_battery_interval_ms = DEN_MAIN_BATTERY_MS;
static uint32_t s_hold_interval_ms = DEN_MAIN_POLL_MS;
static uint32_t s_usb_interval_ms = DEN_MAIN_POLL_MS;
static uint32_t s_usb_poll_ms;

/* The governor's memory: when the disk last worked, the counters it was
 * last seen at, the perf level actually applied (the board's own state is
 * the read-back, this is the loop's "did it change" — one write per change,
 * never per pass), and the hold level the wheel rail was last set for. */
static uint32_t s_last_disk_active_ms;
static uint32_t s_last_wake_count;
static uint32_t s_last_prefetch_reads;
static uint8_t s_perf_level = DEN_BOARD_PERF_NORMAL;
static uint8_t s_wheel_power_seen;
static uint8_t s_wheel_power_last;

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

/* Wave 4's LCD clock gate, bound into den_app: the panel's sleep gates the
 * LCD clock and its wake restores it, in den_app's own transition order. */
static void fw_lcd_clock_cb(void *context, uint8_t on)
{
    (void)context;
    (void)den_board_6g_lcd_clock(on);
}

/* The wheel word den_app's input service polls: the board's raw word plus
 * the hold switch OR'd in (§6.6). The hold read is I2C, throttled to every
 * 20 ms when lit and 40 ms on dark battery power. The first wheel poll
 * after that interval samples the switch again. */
static uint32_t fw_wheel_read(void)
{
    uint32_t raw = 0u;
    uint32_t now = fw_clock_ms(NULL);

    if ((s_hold_seen == 0u)
        || ((uint32_t)(now - s_hold_ms) >= s_hold_interval_ms))
    {
        uint8_t held = 0u;

        s_hold_seen = 1u;
        s_hold_ms = now;
        if (den_board_6g_hold(&s_pmu, &held) == DEN_OK)
            s_hold_state = held;
    }
    /* Never poll the peripheral while its clock is gated. */
    if ((s_hold_state != 0u) || ((s_wheel_power_seen != 0u) && (s_wheel_power_last != 0u)))
        return DEN_WHEEL_RAW_HOLD;
    raw = den_board_6g_wheel_read();
    return raw;
}

static den_power_supply fw_read_supply(void)
{
    if (den_pmu_read_supplies(&s_pmu, &s_power_supplies) != DEN_OK)
        return DEN_POWER_SUPPLY_UNKNOWN;
    return s_power_supplies != 0u ? DEN_POWER_SUPPLY_PRESENT
                                  : DEN_POWER_SUPPLY_ABSENT;
}

static void fw_set_charge_hold(uint8_t held)
{
    den_app_set_charge_hold(&s_app, held);
    den_usb_bridge_set_charge_hold(&s_usb, held);
    if (held == 0u)
    {
        if (den_board_6g_set_cpu_perf(&s_pmu, DEN_BOARD_PERF_NORMAL) == DEN_OK)
            s_perf_level = DEN_BOARD_PERF_NORMAL;
        return;
    }

    /* Park an already-running drive; never wake a sleeping drive for a
     * state append. An older bootloader may have left an unbound rail on. */
    if (s_storage.open != 0u)
        (void)den_storage_sleep(&s_storage, 1u);
    else if (s_usb.rail_on == 0u)
        (void)den_board_6g_ata_power(&s_pmu, 0u);
    if (den_board_6g_set_cpu_perf(&s_pmu, DEN_BOARD_PERF_CRUISE) == DEN_OK)
        s_perf_level = DEN_BOARD_PERF_CRUISE;
}

static void fw_poll_battery(uint32_t now, uint8_t force)
{
    den_battery_status batt;
    den_power_mode previous = s_battery_guard.mode;
    den_power_supply supply;
    uint32_t interval = (previous == DEN_POWER_CHARGE_HOLD)
        ? DEN_MAIN_CHARGE_BATTERY_MS : s_battery_interval_ms;
    uint8_t initial = (uint8_t)(s_battery_seen == 0u);
    uint8_t valid;
    uint16_t millivolts;

    if ((force == 0u || previous == DEN_POWER_CHARGE_HOLD)
        && s_battery_seen != 0u && now - s_battery_ms < interval)
    {
        if (previous == DEN_POWER_CHARGE_HOLD
            && now - s_supply_ms >= DEN_MAIN_CHARGE_SUPPLY_MS)
        {
            s_supply_ms = now;
            if (fw_read_supply() == DEN_POWER_SUPPLY_ABSENT)
                (void)den_power_guard_sample(&s_battery_guard, 0u,
                                              DEN_POWER_SUPPLY_ABSENT);
        }
        return;
    }

    s_battery_seen = 1u;
    s_battery_ms = now;
    s_supply_ms = now;
    valid = (uint8_t)(den_board_6g_battery(&s_pmu, &batt) == DEN_OK);
    supply = fw_read_supply();
    if (valid != 0u && supply == DEN_POWER_SUPPLY_UNKNOWN
        && (batt.usb_present != 0u || batt.charging != 0u || batt.full != 0u))
        supply = DEN_POWER_SUPPLY_PRESENT;
    millivolts = (valid != 0u) ? batt.millivolts : 0u;
    if (initial != 0u)
        (void)den_power_guard_start(&s_battery_guard, millivolts, supply);
    else
        (void)den_power_guard_sample(&s_battery_guard, millivolts, supply);
    if (s_battery_guard.mode == DEN_POWER_OFF)
        return;
    if (previous != s_battery_guard.mode)
        fw_set_charge_hold((uint8_t)(s_battery_guard.mode == DEN_POWER_CHARGE_HOLD));

    if (valid != 0u)
    {
        s_battery_last = batt;
        s_battery_valid = 1u;
        s_battery_failures = 0u;
        (void)den_app_update_battery(&s_app, &batt, s_usb.active);
    }
    else if (s_battery_valid != 0u && supply == DEN_POWER_SUPPLY_ABSENT
             && ++s_battery_failures >= 3u)
    {
        den_battery_status gone = s_battery_last;

        gone.usb_present = 0u;
        gone.charging = 0u;
        gone.full = 0u;
        (void)den_app_update_battery(&s_app, &gone, s_usb.active);
        s_battery_failures = 0u;
    }
}

static uint32_t s_shutdown_retry_ms;
static uint8_t s_shutdown_retry_pending;

static den_err fw_shutdown_usb(uint32_t now)
{
    if (s_shutdown_retry_pending &&
        now - s_shutdown_retry_ms < DEN_USB_BRIDGE_RETRY_MS)
        return DEN_ERR_BUSY;
    den_err err = den_usb_bridge_shutdown(&s_usb);
    s_shutdown_retry_pending = (uint8_t)(err != DEN_OK);
    s_shutdown_retry_ms = now;
    return err;
}

static void fw_power_off(uint8_t low_battery) __attribute__((noreturn));

static void fw_power_off(uint8_t low_battery)
{
    if (low_battery != 0u)
    {
        den_playback_bridge_charge_hold(&s_playback);
        den_usb_bridge_set_charge_hold(&s_usb, 1u);
    }
    if (den_board_6g_set_cpu_perf(&s_pmu, DEN_BOARD_PERF_NORMAL) == DEN_OK)
        s_perf_level = DEN_BOARD_PERF_NORMAL;
    if (s_storage.open != 0u && s_library.open != 0u
        && (low_battery == 0u || s_storage.disk_sleeping == 0u))
        den_playback_bridge_save_queue(&s_playback);

    if (low_battery == 0u)
        den_playback_bridge_stop(&s_playback);
    (void)den_codec_power_off(&s_codec);
    (void)den_i2s_stop(&s_i2s);
    den_app_blank_display(&s_app);
    den_storage_release(&s_storage);
    for (;;)
    {
        (void)den_board_6g_power_off(&s_pmu);
        (void)den_board_6g_idle_us(1000000u);
    }
}

/* The low-load pass still runs input, display and USB power negotiation.
 * Media access and reset/standby requests belong to the normal loop. */
static uint8_t fw_service_charge_hold(uint32_t now)
{
    uint32_t idle_us;

    if (s_battery_guard.mode == DEN_POWER_OFF)
        fw_power_off(1u);
    if (s_battery_guard.mode != DEN_POWER_CHARGE_HOLD)
        return 0u;

    (void)den_app_poll(&s_app);
    if (now - s_usb_poll_ms >= DEN_MAIN_POLL_MS)
    {
        s_usb_poll_ms = now;
        den_usb_bridge_poll(&s_usb);
    }
    idle_us = den_app_desired_idle_us(&s_app, 0u, 0u);
    if ((s_power_supplies & DEN_PMU_SUPPLY_USB) != 0u && idle_us > DEN_MAIN_POLL_MS * 1000u)
        idle_us = DEN_MAIN_POLL_MS * 1000u;
    (void)den_board_6g_idle_us(idle_us);
    return 1u;
}

static void fw_wait_for_charge_recovery(uint8_t force_sample)
{
    for (;;) {
        uint32_t now = fw_clock_ms(NULL);

        fw_poll_battery(now, force_sample);
        if (fw_service_charge_hold(now) == 0u)
            return;
        force_sample = 0u;
    }
}

/* Wave 4's startup bindings, after the clocks, the PMU, the panel and the
 * drive are up: the unused IRAM1 clock goes (nothing runs from it once the
 * DRAM copy is the program), the playback bridge borrows the PMU for its
 * lazy codec power-off, den_app learns the LCD clock gate, and every disk
 * wait in storage yields into the audio DMA pump so playback never
 * stutters through a spin-up. Rebound after a post-USB reopen, whose open
 * zeroes the yield pair again. */
static void fw_bind_power_hooks(void)
{
    (void)den_board_6g_disable_unused_sram();
    den_playback_bridge_bind_pmu(&s_playback, &s_pmu);
    den_app_set_lcd_clock(&s_app, fw_lcd_clock_cb, NULL);
    den_storage_set_yield(&s_storage, den_playback_bridge_service_dma_only,
                           &s_playback);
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

/* The board this program is built for, matching the bootloader's
 * DEN_BOOT_BOARD_ID: the update envelope must name the same board. */
#define DEN_MAIN_BOARD_ID 1u

static uint8_t s_storage_released; /* the rail was given to the bridge */
/* A reclaim queued while VBUS stayed high (charger-idle or eject) is
 * latched for this attach, so the session is not reclaimed twice; the
 * latch clears only when VBUS falls to 0. */
static uint8_t s_usb_session_reclaimed;
/* The drive belongs to USB from the first VBUS sample until a reclaim
 * (or a give-up) completes — set even when storage never opened, so a
 * cable present at boot goes straight to USB without opening the drive
 * first, and the bridge is never polled while storage owns the rail. */
static uint8_t s_usb_session_owned;

/* Open §9.5's partition through the storage window, if the MBR named one. A
 * partition that is absent or whose headers do not validate is not an error:
 * settings then live for the session, exactly as they did before a drive was
 * composed (§9.4: never format on device). */
static void fw_bind_prefs(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    uint64_t music_base;
    uint64_t music_length;

    (void)den_app_set_prefs(&s_app, NULL);
    den_prefs_close(&s_prefs);
    if ((s_storage.open == 0u)
        || !den_storage_music_window(&s_storage, &music_base, &music_length)
        || !den_storage_state_window(&s_storage, &base, &length))
        return;
    if (den_prefs_open(&s_prefs, &s_storage.ata, &s_storage.ident, base, length,
                       music_base, music_length, NULL, NULL)
        == DEN_OK)
    {
        (void)den_app_set_prefs(&s_app, &s_prefs);
    }
}

/* Release the drive to the bridge. Called only once the bridge reports a
 * host (`active`: a bus reset, SETUP or configuration was seen) — never
 * on VBUS alone. bridge_phy_start touches only the USB PHY and binds a
 * media-absent LUN; the ATA rail is powered solely by the enumeration
 * step that follows host activity, and that step's first slice is the
 * 300 ms rail settle, so releasing on the pass after `active` rises is
 * still before any IDENTIFY. A wall charger therefore never stops
 * playback or closes the library at all. The validated music window is
 * captured into the bridge before the rail is given up (and cleared
 * when none was validated, never stale). */
static void fw_release_for_usb(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    if (s_usb_session_owned != 0u)
        return;

    if ((s_storage.open != 0u)
        && (den_storage_music_window(&s_storage, &base, &length) != 0))
    {
        den_usb_bridge_set_music_window(
            &s_usb, base >> DEN_BLOCK_SECTOR_LOG2,
            length >> DEN_BLOCK_SECTOR_LOG2);
    }
    else
    {
        den_usb_bridge_set_music_window(&s_usb, 0u, 0u);
    }

    /* The bridge is about to own the rail. Save the queue while its prefs and
     * library are still bound, then stop the player (which writes a newer
     * spoken resume), unbind settings, and close §9.5's window before the
     * controller is touched. Restore treats the dedicated resume as newer
     * than the queue's elapsed fallback. */
    (void)den_playback_bridge_queue_cancel(&s_playback);
    den_playback_bridge_save_queue(&s_playback);
    den_playback_bridge_stop(&s_playback);
    (void)den_app_set_prefs(&s_app, NULL);
    den_prefs_close(&s_prefs);
    den_library_bridge_close(&s_library);
    (void)den_app_set_library(&s_app, NULL);
    den_playback_bridge_bind_library(&s_playback, NULL);
    if (s_storage.open != 0u)
        den_storage_release(&s_storage);
    s_storage_released = 1u;
    s_usb_session_owned = 1u;
    s_usb_session_reclaimed = 0u;
}

/* Whether the bridge may be polled this pass. In its pre-ATA states
 * (detached, PHY-up awaiting a host, charger-idle, eject-latched) it
 * touches no ATA register, so it may run beside an open storage window
 * — that is how a host is ever seen. In ENUMERATING or READY it owns
 * the rail, so storage must already be released (session owned, or the
 * drive closed) before another poll advances it. */
static uint8_t fw_bridge_poll_allowed(void)
{
    if ((s_storage.open == 0u) || (s_usb_session_owned != 0u))
        return 1u;
    switch (s_usb.state)
    {
    case DEN_USB_BRIDGE_DETACHED:
    case DEN_USB_BRIDGE_PHY_UP_NO_HOST:
    case DEN_USB_BRIDGE_CHARGER_IDLE:
    case DEN_USB_BRIDGE_EJECTED_LATCHED:
        return 1u;
    default:
        return 0u;
    }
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
static uint8_t s_reclaim_attempts;

/* Bounded reclaim retries at DEN_USB_BRIDGE_RETRY_MS: five attempts, then
 * the Error screen (whose Centre retries through the same reopen path)
 * instead of power-cycling the drive every few milliseconds forever. */
#define DEN_MAIN_RECLAIM_ATTEMPTS 5u

/* The library bridge's degraded outcome on the Error screen, with its
 * safe-mode offer. One place: boot, reclaim and Centre-retry all land here. */
static void fw_show_library_error(uint32_t log_detail)
{
    s_app.ui_router.error.code_text = s_library.error_code;
    s_app.ui_router.error.title = s_library.error_title;
    s_app.ui_router.error.detail_text = s_library.error_detail;
    s_app.ui_router.error.safe_mode_available = 1u;
    (void)den_prefs_log_failure(&s_prefs, DEN_PREFS_FAIL_SRC_FIRMWARE, 9u,
                                log_detail, 0u);
    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ERROR);
}

/* A staged update package on a clean volume: stage it into the inactive
 * slot and reboot into it. A refusal is logged and the boot continues;
 * no package is DEN_UPDATE_NONE and stays silent. */
static void fw_check_staged_update(void)
{
    den_update_result res;

    if ((s_storage.open == 0u) || (s_library.has_filesystem == 0u)
        || (s_library.filesystem.volume.journal_dirty != 0u))
        return;
    res = den_update_apply_from_hfs(&s_storage, &s_library.filesystem,
                                    DEN_UPDATE_DEFAULT_PATH,
                                    DEN_MAIN_BOARD_ID, &s_update_work);
    if (res == DEN_UPDATE_STAGED_REBOOT)
    {
        if (s_playback.app != NULL)
            den_playback_bridge_stop(&s_playback);
        den_storage_release(&s_storage);
        fw_wait_for_charge_recovery(1u);
        den_power_reset();
    }
    else if ((res >= DEN_UPDATE_REFUSED_FORMAT)
             && (res <= DEN_UPDATE_REFUSED_IO))
    {
        (void)den_prefs_log_failure(&s_prefs, DEN_PREFS_FAIL_SRC_FIRMWARE,
                                    DEN_UPDATE_FAILURE_CODE(res),
                                    (uint32_t)res, 0u);
    }
}

/* Reopen the drive, rebind prefs and the index, and restore the queue.
 * Returns 1 when the library opened (the caller shows the Root). Shared
 * by the post-USB reclaim and the Error screen's Centre retry. */
static uint8_t fw_reopen_and_bind_library(void)
{
    if (den_storage_reopen(&s_storage) != DEN_OK)
        return 0u;
    s_storage_released = 0u;
    s_usb_session_owned = 0u;
    s_reclaim_pending = 0u;
    s_reclaim_attempts = 0u;
    fw_bind_power_hooks();
    fw_bind_prefs();
    den_library_bridge_init(&s_library, &s_app);
    {
        den_err open_err = den_library_bridge_open_hfs(&s_library, &s_storage);

        /* Even an index-missing return carries a clean filesystem, so the
         * update check runs before that refusal is handled below. */
        if (s_library.has_filesystem != 0u)
            fw_check_staged_update();
        if (open_err == DEN_OK)
        {
            (void)den_app_set_library(&s_app, &s_library);
            den_playback_bridge_bind_library(&s_playback, &s_library);
            fw_import_companion_settings();
            den_playback_bridge_restore_queue(&s_playback);
            return 1u;
        }
    }
    if (s_library.degraded != 0u)
        fw_show_library_error(1u);
    return 0u;
}

/* The cable has left and the bridge has stopped: take the drive back, re-read
 * its partitions (the companion may have changed them) and rebuild the index.
 * Throttled by the caller to DEN_USB_BRIDGE_RETRY_MS between attempts. */
static void fw_reclaim_after_usb(void)
{
    if ((s_usb_session_owned == 0u) || (s_storage.open != 0u))
        return;
    if (fw_reopen_and_bind_library() != 0u)
    {
        (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
        return;
    }
    if (s_storage.open != 0u)
        return; /* the drive is back; only the library degraded (Error shown) */
    s_reclaim_attempts++;
    if (s_reclaim_attempts >= DEN_MAIN_RECLAIM_ATTEMPTS)
    {
        /* Give up cleanly: ownership ends, the Error screen stands, and
         * Centre-to-retry (or the next cable) drives the next attempt. */
        s_reclaim_pending = 0u;
        s_reclaim_attempts = 0u;
        s_usb_session_owned = 0u;
        s_app.ui_router.error.code_text = "E-04";
        s_app.ui_router.error.title = "Disk read timeout";
        s_app.ui_router.error.detail_text =
            "Code E-04 - Drive did not answer after USB";
        s_app.ui_router.error.safe_mode_available = 1u;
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
static uint8_t s_update_confirmed;

static den_err fw_promote_slot(void *context, uint32_t slot)
{
    return den_storage_promote_slot((den_storage *)context, slot, &s_update_confirmed);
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
                     fw_wheel_read) != DEN_OK) {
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
        /* Only DEN_ERR_ARGUMENT resets: the panel step now degrades on
         * expiry (a slow panel still boots), so a reset here on anything
         * else would loop a slow-but-working panel forever. */
        if (status == DEN_ERR_ARGUMENT) {
            den_power_reset();
        }
    }

    /* Older bootloaders can hand off with a depleted cell and VBUS high.
     * Check before this firmware opens storage or powers the codec. */
    den_app_set_lcd_clock(&s_app, fw_lcd_clock_cb, NULL);
    fw_wait_for_charge_recovery(0u);

    /* §9.5: the drive, then the state partition through the window the MBR
     * named. A cable on the port at boot does not skip this open: the
     * bridge polls beside the open drive in its pre-ATA states and the
     * session is released only when a host actually speaks (see
     * fw_release_for_usb), so a wall charger at boot still boots to
     * music. A drive that answers nothing is an E-04 the person can
     * retry from the Error screen, not an empty silent Root. The
     * binding happens after the boot, so den_app_set_prefs restores the
     * accent and the timeout now. */
    if (den_storage_open(&s_storage, &s_pmu, fw_clock_ms, NULL) == DEN_OK) {
        fw_bind_prefs();
    } else if (s_usb.active == 0u) {
        s_app.ui_router.error.code_text = "E-04";
        s_app.ui_router.error.title = "Disk read timeout";
        s_app.ui_router.error.detail_text =
            "Code E-04 - Drive did not answer at boot";
        s_app.ui_router.error.safe_mode_available = 1u;
        (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ERROR);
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
    if (s_library.has_filesystem != 0u)
        fw_check_staged_update();
    den_playback_bridge_init(&s_playback, &s_app);
    if (s_library.open != 0u) {
        den_playback_bridge_bind_library(&s_playback, &s_library);
        fw_import_companion_settings();
        den_playback_bridge_restore_queue(&s_playback);
    } else if ((s_storage.open != 0u) && (s_library.degraded != 0u)) {
        fw_show_library_error(0u);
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
    fw_bind_power_hooks();

    /* §12.11's loop: one pass per poll, no sleep, no timer interrupt, and the
     * watchdog inside den_sched measuring each participant against the slice it
     * declared. The only error this loop can see is DEN_ERR_TIMEOUT, and only
     * while §10.8's order is still running; a booted image returns DEN_OK from
     * every pass.
     *
     * The bridge runs beside the screen. `should_reset` is its one answer to
     * the program, and it is narrow: only a cable that left after a write
     * whose flush refused is a volume the next boot must not reuse blind. */
    {
        uint8_t was_usb_active = 0u;
        uint8_t was_charger_idle = 0u;

        if (s_update_confirmed != 0u)
            den_app_confirm_update(&s_app);

        for (;;) {
            uint32_t now = fw_clock_ms(NULL);

            fw_poll_battery(now, 0u);
            if (fw_service_charge_hold(now) != 0u)
                continue;

            if (den_app_poll(&s_app) == DEN_ERR_TIMEOUT) {
                den_power_reset();
            }

            /* Error screen, Centre: retry the failed drive/library open
             * through the same path the post-USB reclaim uses. Success
             * shows the Root; failure leaves an updated Error screen. */
            if (den_ui_router_take_error_retry(&s_app.ui_router) != 0u) {
                uint8_t ok = 0u;

                if (s_usb.active == 0u) {
                    ok = fw_reopen_and_bind_library();
                }
                if (ok != 0u) {
                    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
                } else if (s_storage.open == 0u) {
                    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ERROR);
                }
            }

            if (s_app.auto_standby_due != 0u || s_app.sleep_expired != 0u) {
                fw_poll_battery(now, 1u);
                if (fw_service_charge_hold(now) != 0u)
                    continue;
                if (fw_read_supply() == DEN_POWER_SUPPLY_ABSENT)
                {
                    if (fw_shutdown_usb(now) == DEN_OK)
                        fw_power_off(0u);
                }
                else
                {
                    if (s_app.sleep_expired != 0u)
                        den_playback_bridge_charge_hold(&s_playback);
                    s_app.auto_standby_due = 0u;
                    s_app.sleep_expired = 0u;
                }
            }

            /* Wave 4's per-pass power state, before anything polls at a
             * cadence this pass chooses: the adaptive poll intervals (dark
             * and unplugged stretches the ADC to 30 s and Hold to 40 ms and
             * USB to 100 ms), and the clickwheel rail, which follows Hold so
             * the wheel controller is unpowered exactly while it is blocked.
             * The standby interlock is assigned after both polls below. */
            if ((s_app.light_off != 0u) && (s_power_supplies == 0u)
                && (s_usb.vbus == 0u) && (s_usb.active == 0u)) {
                s_battery_interval_ms = DEN_MAIN_BATTERY_DARK_MS;
                s_hold_interval_ms = 2u * DEN_MAIN_POLL_MS;
                s_usb_interval_ms = DEN_MAIN_POLL_DARK_MS;
            } else {
                s_battery_interval_ms = DEN_MAIN_BATTERY_MS;
                s_hold_interval_ms = DEN_MAIN_POLL_MS;
                s_usb_interval_ms = DEN_MAIN_POLL_MS;
            }
            if ((s_wheel_power_seen == 0u)
                || (s_hold_state != s_wheel_power_last)) {
                if (den_board_6g_wheel_power(
                        &s_pmu, (uint8_t)((s_hold_state != 0u) ? 0u : 1u)) == DEN_OK) {
                    s_wheel_power_last = s_hold_state;
                    s_wheel_power_seen = 1u;
                }
            }

            /* den_app_poll owns the sliding window and its repaint. */
            if (s_app.library_changed != 0u)
                s_last_disk_active_ms = now;

            /* The bridge may not power the ATA rail while storage owns it:
             * fw_bridge_poll_allowed runs it beside the open drive only
             * in its pre-ATA states. The pass a host is seen (`active`
             * rises) releases the drive below, still inside the rail
             * settle, before any IDENTIFY is attempted. */
            if ((fw_bridge_poll_allowed() != 0u)
                && ((uint32_t)(now - s_usb_poll_ms) >= s_usb_interval_ms)) {
                uint8_t had_vbus = s_usb.vbus;

                s_usb_poll_ms = now;
                den_usb_bridge_poll(&s_usb);
                if (s_usb.vbus != had_vbus) {
                    fw_poll_battery(now, 1u);
                    if (fw_service_charge_hold(now) != 0u)
                        continue;
                }
            }
            if (s_usb.should_reset != 0u) {
                fw_poll_battery(now, 1u);
                if (fw_service_charge_hold(now) != 0u)
                    continue;
                den_power_reset();
            }
            if ((s_usb.active != 0u) && (s_usb_session_owned == 0u)) {
                fw_release_for_usb();
            }
            if (s_usb.vbus == 0u) {
                s_usb_session_reclaimed = 0u;
            }

            /* USB mode always takes over: while the bridge is active the
             * Sync screen is level-asserted every pass, from any screen
             * the person was on. */
            if (s_usb.active != 0u) {
                was_usb_active = 1u;
                was_charger_idle = 0u;
                s_reclaim_pending = 0u;
                s_reclaim_attempts = 0u;
                if (s_app.ui_router.active != DEN_UI_SCREEN_SYNC) {
                    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_SYNC);
                }
            } else {
                if (was_usb_active != 0u) {
                    was_usb_active = 0u;
                    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
                    if ((s_usb.vbus == 0u) && (s_usb_session_owned != 0u)
                        && (s_reclaim_pending == 0u)) {
                        /* First reclaim attempt is immediate; the loop
                         * below throttles retries to DEN_USB_BRIDGE_RETRY_MS. */
                        s_reclaim_pending = 1u;
                        s_reclaim_ms = now - DEN_USB_BRIDGE_RETRY_MS;
                    }
                }
                /* A wall charger (VBUS, no host): the bridge kept the PHY
                 * up and dropped `active`; show Charging once, on entry. */
                if (s_usb.state == DEN_USB_BRIDGE_CHARGER_IDLE) {
                    if (was_charger_idle == 0u) {
                        was_charger_idle = 1u;
                        den_app_force_charging(&s_app);
                    }
                } else {
                    was_charger_idle = 0u;
                }
                if ((s_usb_session_owned != 0u)
                    && (s_usb_session_reclaimed == 0u)
                    && ((s_usb.state == DEN_USB_BRIDGE_EJECTED_LATCHED)
                        || (s_usb.state == DEN_USB_BRIDGE_CHARGER_IDLE))) {
                    /* The host ejected, or the cable settled as a charger,
                     * while the session was still USB's: take the drive
                     * back now, VBUS high or not. The latch keeps this
                     * to once per attach and clears when VBUS falls. */
                    s_usb_session_reclaimed = 1u;
                    if (s_reclaim_pending == 0u) {
                        s_reclaim_pending = 1u;
                        s_reclaim_ms = now - DEN_USB_BRIDGE_RETRY_MS;
                    }
                }
                if ((s_usb_session_owned != 0u) && (s_usb.vbus == 0u)
                    && (s_reclaim_pending == 0u)) {
                    /* Released for VBUS before the bridge ever went active
                     * (charger timeout, unsupported core, eject): reclaim
                     * once VBUS leaves all the same. */
                    s_reclaim_pending = 1u;
                    s_reclaim_ms = now - DEN_USB_BRIDGE_RETRY_MS;
                }
                if ((s_reclaim_pending != 0u)
                    && ((uint32_t)(now - s_reclaim_ms)
                        >= DEN_USB_BRIDGE_RETRY_MS)) {
                    s_reclaim_ms = now;
                    fw_reclaim_after_usb();
                }
            }

            /* One standby-interlock owner, after both USB and battery polling:
             * an older battery answer can neither clear a newer VBUS sample
             * nor set the flag after the cable has gone. Plugged VBUS, a USB
             * session, or the Charging screen all block automatic standby. */
            s_app.charging_active =
                ((s_power_supplies != 0u) || (s_usb.vbus != 0u) || (s_usb.active != 0u)
                 || (s_app.ui_router.active == DEN_UI_SCREEN_CHARGING))
                    ? 1u
                    : 0u;

            /* Wave 4's governor, last in the pass: track the disk's last
             * work (a wake, a prefetch read, or a burst still filling),
             * wake it at full clocks before anything needs it, sleep it
             * when den_app's policy says the ring can run alone, apply the
             * CPU level only when it actually changes, and park in WFI
             * for whatever budget the policy grants. */
            {
                uint8_t usb_active = den_usb_bridge_needs_boost(&s_usb);
                uint8_t needs_boost =
                    den_playback_bridge_needs_cpu_boost(&s_playback);
                uint8_t disk_sleeping = s_storage.disk_sleeping;
                uint8_t disk_can_sleep =
                    den_playback_bridge_disk_can_sleep(&s_playback);
                /* A paused decoder keeps its partial burst for resume.
                 * It does no reads, so it must not prevent WFI or standby. */
                uint8_t busy_io =
                    ((s_playback.prefetch_filling != 0u)
                     && (den_playback_bridge_is_playing(&s_playback) != 0u)) ? 1u : 0u;
                uint8_t target;
                uint32_t idle_us;

                if ((s_storage.wake_count != s_last_wake_count)
                    || (s_playback.prefetch_reads != s_last_prefetch_reads)) {
                    s_last_wake_count = s_storage.wake_count;
                    s_last_prefetch_reads = s_playback.prefetch_reads;
                    s_last_disk_active_ms = now;
                }
                if (busy_io != 0u) {
                    s_last_disk_active_ms = now;
                }

                /* A sleeping disk that is about to be needed — a burst
                 * filling, or the bridge saying it can no longer sleep —
                 * is woken with HCLK already at BOOST, so the ATA PIO
                 * itself never runs at a divided clock. */
                if ((s_storage.open != 0u) && (disk_sleeping != 0u)
                    && (s_usb_session_owned == 0u)
                    && ((busy_io != 0u)
                        || (disk_can_sleep == 0u))) {
                    if (den_board_6g_set_cpu_perf(&s_pmu,
                                                  DEN_BOARD_PERF_BOOST)
                        == DEN_OK) {
                        s_perf_level = DEN_BOARD_PERF_BOOST;
                    }
                    if (den_storage_wake(&s_storage) == DEN_OK) {
                        s_last_disk_active_ms = now;
                    }
                    disk_sleeping = s_storage.disk_sleeping;
                }

                if ((s_storage.open != 0u)
                    && (s_usb_session_owned == 0u)
                    && (den_app_should_sleep_disk(
                            &s_app, s_storage.open, disk_sleeping,
                            disk_can_sleep, s_last_disk_active_ms, now)
                        != 0u)) {
                    (void)den_storage_sleep(&s_storage, 1u);
                    disk_sleeping = s_storage.disk_sleeping;
                }

                /* The governor's recent-input window subtracts
                 * last_input_us, so it takes den_time_now's epoch here —
                 * not `now`, the accumulated fw_clock_ms above, whose
                 * epoch parted from den_time's at the first wrap. The
                 * disk-sleep call keeps `now`: both of its arguments are
                 * fw_clock_ms values. */
                target = den_app_desired_cpu_perf(
                    &s_app, usb_active, disk_sleeping, needs_boost,
                    den_time_now());
                if (target != s_perf_level) {
                    if (den_board_6g_set_cpu_perf(&s_pmu, target) == DEN_OK) {
                        s_perf_level = target;
                    }
                }

                idle_us = den_app_desired_idle_us(&s_app, usb_active,
                                                  busy_io);
                /* A late host must still get the normal cable poll cadence. */
                if ((idle_us != 0u) && (s_usb.vbus != 0u)) {
                    uint32_t elapsed = fw_clock_ms(NULL) - s_usb_poll_ms;
                    uint32_t remaining = (elapsed >= s_usb_interval_ms)
                        ? 0u : (s_usb_interval_ms - elapsed) * 1000u;
                    if (idle_us > remaining)
                        idle_us = remaining;
                }
                if (idle_us > 0u) {
                    (void)den_board_6g_idle_us(idle_us);
                }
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
