/* DenPod bootloader — the program itself. See main.h.
 *
 * The boot of §10.8, in its order: the cache map, the clock, the panel, the
 * disk, verification, and the jump. §10.7 is the part that shapes the picture:
 * the panel may not flash, so the frame is in GRAM before the display is told
 * to show it and the backlight is told to light it — one function owns that
 * order, den_boot_splash_show().
 *
 * §10.10 is why the disk is the only thing consulted about what comes next:
 * this image does not know whether there is music. den_boot_decide() verifies
 * the slot manifest and the payload on disk against it first (den_verify_slot());
 * only a verified decision reaches boot_load_verified(), which copies that
 * image from its disk slot into `s_decision.verified.load_address` in SDRAM;
 * and den_boot_jump() then cleans the caches and branches there with the
 * boot-info page as the firmware's one argument. The jump lands on the address
 * the manifest names because this image put the verified bytes there, not
 * because something else was already there.
 *
 * A refusal is the room of §5.3 in its error state, a brief dwell so it can be
 * seen, and a reset (§10.5's fallback ends here; §8.3 owns what the firmware
 * shows when it is the one that failed).
 */
#include <stdint.h>

#include "den_backlight.h"
#include "den_boot_dfu.h"
#include "den_boot_diag.h"
#include "den_boot_disk.h"
#include "den_boot_flow.h"
#include "den_boot_info.h"
#include "den_boot_refuse.h"
#include "den_boot_service.h"
#include "den_boot_splash.h"
#include "den_board.h"
#include "den_board_6g.h"
#include "den_err.h"
#include "den_mmu.h"
#include "den_pmu.h"
#include "den_power.h"
#include "den_records.h"
#include "den_sha256.h"
#include "den_time.h"
#include "den_timer.h"
#include "main.h"

/* PROVISIONAL (§14.2), and the same placeholder the suites use
 * (tests/host/boot/bootimage.py DEV_BOARD): §1.2 names the SoC, not a board id,
 * so a number invented here would be a fact without a source. The first device
 * experiment that settles the board's identity replaces it in both places. */
#define DEN_BOOT_BOARD_ID 1u

/* The 8 MiB firmware slot at the bottom of DRAM: 0x08000000..0x087FFFFF.
 * Capping at the slot ceiling protects `.dram_bss` (`0x08800000+`) from being
 * overwritten before an ATA load failure jumps to boot_refuse(). */
#define DEN_BOOT_LOAD_MIN DEN_BOARD_DRAM_BASE
#define DEN_BOOT_LOAD_MAX (DEN_BOARD_DRAM_BASE + DEN_IMAGE_MAX_BYTES - 1u)

/* A chosen number (§14.2): long enough to photograph the refusal code drawn
 * under the mark — three bands of pips to read and focus — short enough that
 * holding Menu+Select catches a cycle within seconds. §10.6's 300 ms budget is
 * for the jump, not for a refusal that is meant to be read. */
#define DEN_BOOT_ERROR_DWELL_US 4000000u

/* One of each, in .bss (§12.10: arenas sized at compile time, no heap). The
 * splash is the largest item at about 5.6 KiB, which is what keeps the MOVE
 * window honest: the same picture in a framebuffer would be 153,600 bytes.
 *
 * s_splash is the exception: it lives in .dram_bss (DRAM_SCRATCH, 0x08800000+)
 * because PL080 DMAC0 can master SDRAM but not IRAM, and den_lcd hands the DMA
 * controller s_splash.lli, s_splash.row and s_splash.logo directly. Rockbox's
 * boot.lds puts its dma_buf in DRAM for the same reason. Its bytes are zeroed
 * by den_main() after den_board_6g_preinit() has brought SDRAM up — before that
 * the memory does not exist, so nothing here may touch it. */
static den_boot_splash s_splash __attribute__((section(".dram_bss")));
static den_boot_service s_service __attribute__((section(".dram_bss")));
static den_boot_disk s_disk;
static den_boot_state s_state;
static den_boot_state_cache s_cache;
static den_boot_decision s_decision;

/* The state's last_reason as it stood before den_boot_decide ran. The decision
 * itself writes last_reason (mark_failed, note_refusal), so reading s_state
 * after the call would see the reason the decision just recorded rather than
 * the one the previous boot left — and the first terminal NO_IMAGE would be
 * deduped against itself and never logged. This snapshot is what
 * den_boot_refuse_should_log compares against. */
static uint32_t s_pre_decision_last_reason;

/* §12.15's hand-off page in its wire form. den_boot_decision carries the fields
 * as a struct; the firmware is given the 128-byte encoded page, with its
 * "DENPINFO" magic and CRC, because that is the one shape both programs agreed
 * to and den_boot_info_decode() is what the other side will use. It lives in
 * IRAM .bss beside the decision it is built from; den_boot_jump() cleans the
 * D-cache before branching, so the page the firmware reads is the one written
 * here. */
static uint8_t s_info_page[DEN_BOOT_INFO_BYTES];

/* The PMU handle used by the pre-MMU preinit. It must not live in .dram_bss:
 * den_board_6g_preinit() talks to the PMU over I2C and then programs the MIU,
 * so the DRAM that section sits in is not addressable until it has returned. */
static den_pmu s_pre_pmu;

/* The translation table is an output section, not a C object: its address is a
 * board fact and the linker script places it there, so this file cannot
 * disagree with den_mmu_enable() about where it is. */
extern uint32_t _ttb_start[];

/* The DMAC0 arena's bounds, from the same script: NOLOAD means main.c owns the
 * zeroing, because only den_main() knows the moment SDRAM became usable. */
extern uint32_t _dram_bss_start[];
extern uint32_t _dram_bss_end[];

static uint32_t boot_clock_last_us;
static uint32_t boot_clock_ms_acc;
static uint32_t boot_clock_rem_us;

static uint32_t boot_clock_ms(void *context)
{
    /* Extend 32-bit microsecond deltas across wraps instead of dividing `now`
     * directly (which would jump backwards at 71.6 minutes). Constant divisor
     * compiles to a multiply-and-shift with no divide helper (§13.9). */
    uint32_t now = den_timer_now_us();
    uint32_t delta = now - boot_clock_last_us;
    uint32_t ms;

    (void)context;
    boot_clock_last_us = now;
    boot_clock_rem_us += delta;
    ms = boot_clock_rem_us / DEN_US_PER_MS;
    boot_clock_ms_acc += ms;
    boot_clock_rem_us -= ms * DEN_US_PER_MS;
    return boot_clock_ms_acc;
}

static void boot_dwell(uint32_t us)
{
    uint32_t start = den_timer_now_us();

    while (den_timer_elapsed_us(start) < us)
    {
    }
}

static den_power_supply boot_power_supply(uint8_t *sources)
{
    if (den_pmu_read_supplies(&s_pre_pmu, sources) != DEN_OK)
        return DEN_POWER_SUPPLY_UNKNOWN;
    return (*sources != 0u) ? DEN_POWER_SUPPLY_PRESENT : DEN_POWER_SUPPLY_ABSENT;
}

static void boot_low_power_off(void) __attribute__((noreturn));

static void boot_low_power_off(void)
{
    for (;;)
    {
        (void)den_board_6g_power_off(&s_pre_pmu);
        (void)den_board_6g_idle_us(1000000u);
    }
}

/* Poll the existing USB transport with a zero-sector medium. A host must
 * configure it to authorize charging. An idle PHY uses the normal firmware
 * wall-charger timeout. */
static void boot_precharge_usb(uint8_t sources, uint32_t *started,
                               uint8_t *charge_enabled)
{
    if ((sources & DEN_PMU_SUPPLY_USB) == 0u)
    {
        (void)den_boot_service_stop(&s_service);
        *charge_enabled = 0u;
        return;
    }
    if (s_service.active == 0u)
    {
        den_boot_service_media media;
        uint32_t now = den_timer_now_us();

        if (now - *started < 1000000u)
            return;

        *started = now;
        media = den_boot_service_disk_media(&s_disk);
        media.flush = NULL;
        if (den_boot_service_init(&s_service, &media, NULL, NULL, NULL,
                                  NULL, NULL, 0u) != DEN_OK
            || den_boot_service_start(&s_service) != DEN_OK)
            return;
        den_board_6g_usb_power(0u, 0u);
    }

    (void)den_boot_service_poll(&s_service);
    if (*charge_enabled == 0u
        && ((s_service.usb.configured != 0u)
            || (s_service.usb.resets == 0u && s_service.usb.setups == 0u
                && den_timer_elapsed_us(*started) >= 3000000u)))
    {
        den_board_6g_usb_power(1u, 0u);
        *charge_enabled = 1u;
    }
}

/* Pre-charge runs before the splash, ATA, and boot-attempt records.
 * The existing Service Mode USB transport can negotiate with no medium. */
static den_power_mode boot_check_battery(void)
{
    den_power_guard guard = {0};
    den_battery_status batt;
    uint8_t sources = 0u;
    uint16_t millivolts = 0u;
    uint32_t sampled;
    uint32_t supply_sampled;
    uint32_t usb_started;
    uint8_t charge_enabled = 0u;
    den_power_supply supply;

    if (den_board_6g_battery(&s_pre_pmu, &batt) == DEN_OK)
        millivolts = batt.millivolts;
    supply = boot_power_supply(&sources);
    (void)den_boot_service_battery_mode(&guard, millivolts, supply);
    if (guard.mode == DEN_POWER_OFF && millivolts == 0u)
        boot_low_power_off();
    if (guard.mode != DEN_POWER_CHARGE_HOLD)
        return guard.mode;

    if (s_splash.opened != 0u)
        (void)den_backlight_off(&s_splash.backlight);
    else
        (void)den_pmu_write(&s_pre_pmu, DEN_PMU_REG_LIGHT_ON, 0u);
    (void)den_board_6g_ata_power(&s_pre_pmu, 0u);
    (void)den_board_6g_set_cpu_perf(&s_pre_pmu, DEN_BOARD_PERF_CRUISE);
    sampled = den_timer_now_us();
    supply_sampled = sampled;
    usb_started = sampled - 1000000u;
    while (guard.mode == DEN_POWER_CHARGE_HOLD)
    {
        boot_precharge_usb(sources, &usb_started, &charge_enabled);
        (void)den_board_6g_idle_us(20000u);
        if (den_timer_elapsed_us(supply_sampled) >= 100000u)
        {
            supply_sampled = den_timer_now_us();
            supply = boot_power_supply(&sources);
            if (supply == DEN_POWER_SUPPLY_ABSENT)
                break;
        }
        if (den_timer_elapsed_us(sampled) >= 1000000u)
        {
            sampled = den_timer_now_us();
            millivolts = (den_board_6g_battery(&s_pre_pmu, &batt) == DEN_OK)
                ? batt.millivolts : 0u;
            supply = boot_power_supply(&sources);
            (void)den_boot_service_battery_mode(&guard, millivolts, supply);
        }
    }
    (void)den_boot_service_stop(&s_service);
    if (guard.mode != DEN_POWER_RUN)
        boot_low_power_off();
    (void)den_board_6g_set_cpu_perf(&s_pre_pmu, DEN_BOARD_PERF_NORMAL);
    return guard.mode;
}

static den_refusal boot_load_verified(den_sector_io *io,
                                      const den_verified *verified)
{
    uint64_t sector = den_slot_image_sector(verified->slot);
    uint8_t *dst = (uint8_t *)(uintptr_t)verified->load_address;
    uint32_t remaining = verified->image_length;
    uint32_t whole = remaining >> 9u;
    uint32_t tail = remaining & (DEN_SECTOR_BYTES - 1u);

    if (whole > 0u)
    {
        den_refusal refusal = io->read(io, sector, whole, dst);

        if (refusal != DEN_REFUSE_NONE)
        {
            return refusal;
        }
        sector += whole;
        dst += (whole << 9u);
    }
    if (tail > 0u)
    {
        uint8_t buf[DEN_SECTOR_BYTES];
        den_refusal refusal = io->read(io, sector, 1u, buf);
        uint32_t i;

        if (refusal != DEN_REFUSE_NONE)
        {
            return refusal;
        }
        for (i = 0u; i < tail; i++)
        {
            dst[i] = buf[i];
        }
    }
    return DEN_REFUSE_NONE;
}

/* The third band of a step-4 refusal when a state *was* loaded. The eight bits
 * are what the decision actually had in front of it, because "the decision
 * refused" is the one refusal whose cause is not a return value:
 *
 *   7     always 1, so a loaded state is never mistaken for the loaded=0 form
 *   6..5  slot 0 state (0 empty, 1 trying, 2 good, 3 failed)
 *   4..3  slot 0 attempts, 0..3
 *   2..1  slot 1 state
 *   0     active slot
 *
 * The loaded=0 form is not derived here. It is `den_boot_diag_probe()`'s, which
 * reads the two record sectors raw through the same seam and fills both the band
 * and the grid above the mark: bit 7 clear, bit 6 the header magic, bit 5 the
 * magic at the 4 KiB form of the record area, bit 4 the magic in the near
 * window, bit 3 the state sector read twice identical, bit 2 the drive's MBR
 * signature, bit 1 the state sector's non-zero byte, and bit 0 the sentinel.
 * The bit that distinguishes the two forms is bit 7, and it is the reason the
 * loaded form has no spare bit to spend. */
static uint8_t boot_step4_loaded_diag(void)
{
    return (uint8_t)(0x80u
                     | ((uint32_t)(s_state.slot_state[0] & 3u) << 5)
                     | ((uint32_t)(s_state.attempts[0] & 3u) << 3)
                     | ((uint32_t)(s_state.slot_state[1] & 3u) << 1)
                     | (uint32_t)(s_state.active_slot & 1u));
}

/* Every refusal ends in the same place: §5.3's error room, the code of this
 * refusal drawn under it, a dwell, then recovery or shutdown. There is
 * no path from a refusal to a jump, which is what §10.3's "any one failing
 * means no jump" means in code.
 *
 * `step` is which step refused, 1..5, and it is the number in each call below:
 * 1 the board's ATA power, 2 the disk open, 3 the state read, 4 the decision,
 * 5 the load. `detail` is that failure's own number — a den_err enumerator for
 * the two HAL steps, a den_refusal for the three boot-flow ones — and
 * den_boot_splash_code() shows its low five bits. den_err's enumerators are
 * 1..6, so the detail is the value itself and not its negation.
 *
 * `diag` is the third band, eight bits left to right (MSB first). Steps 1, 2,
 * 3 and 5 set bit 0 alone, the build sentinel; step 4 passes the decision's
 * evidence (boot_step4_loaded_diag() or den_boot_diag_probe()'s band above);
 * step 0 is the unreachable fall-through and also carries the sentinel, so no
 * refusal is an all-grey band by accident.
 *
 * `grid` is the step-4 grid above the mark, or NULL on every other refusal: it
 * is drawn after the error mark and before the code, so the picture's order is
 * mark, grid, bands and a photograph never has to guess which call made a
 * window. */
static void boot_refuse(uint32_t step, uint32_t detail, uint8_t diag,
                        const uint8_t (*grid)[2]) __attribute__((noreturn));

/* Tri-state VBUS sample for refusal settling and Service Mode: a failed PMU
 * read is UNKNOWN, never evidence that the cable is absent or present. */
static uint8_t boot_vbus_sample(void *context)
{
    uint8_t connected = 0u;

    (void)context;
    if (den_board_6g_usb_vbus(&s_splash.pmu, &connected) != DEN_OK)
    {
        return DEN_BOOT_VBUS_UNKNOWN;
    }
    return (connected != 0u) ? DEN_BOOT_VBUS_CONNECTED : DEN_BOOT_VBUS_ABSENT;
}

static uint8_t boot_vbus_read(void *context)
{
    return boot_vbus_sample(context);
}

/* After a host eject in Service Mode the cable (and therefore VBUS) is
 * usually still up. Resetting at once would re-enumerate Service Mode in a
 * loop, so the reset waits here for VBUS to actually drop — the user
 * unplugging is what ends a host-ejected Service Mode session. */
/* Section 10.9: every wait on hardware has a limit. Fifteen seconds mirrors
 * the Service Mode entry wait in den_main (15000000u): long enough for a
 * user to unplug after a host eject, short enough that the reset that
 * follows is always reached. */
#define DEN_BOOT_VBUS_DROP_TIMEOUT_US 15000000u
static void boot_wait_vbus_drop(void)
{
    uint32_t start = den_timer_now_us();

    while ((boot_vbus_read(NULL) != DEN_BOOT_VBUS_ABSENT) &&
           (den_timer_elapsed_us(start) < DEN_BOOT_VBUS_DROP_TIMEOUT_US))
    {
        boot_dwell(10000u);
    }
}

static void boot_refuse(uint32_t step, uint32_t detail, uint8_t diag,
                        const uint8_t (*grid)[2])
{
    (void)den_boot_splash_error(&s_splash);
    if (grid != NULL)
    {
        (void)den_boot_splash_grid(&s_splash, grid);
    }
    (void)den_boot_splash_code(&s_splash, step, detail,
                               den_boot_disk_ceata_strap(), diag);
    {
        den_boot_service_media media = den_boot_service_disk_media(&s_disk);
        uint16_t code = (uint16_t)(((step & 0xFFu) << 8) | (detail & 0xFFu));
        uint8_t terminal = den_boot_refuse_is_terminal(step, detail);

        if (s_disk.ready == 0u)
        {
            /* No answered IDENTIFY whose sector count can be trusted (a
             * failed open can leave one behind). Present a 0-sector
             * medium instead: Service Mode still enumerates over USB
             * with media_present = false, so a dead drive reaches
             * diagnostics/recovery rather than being skipped. */
            media.total_sectors_512 = 0u;
        }
        else if (den_boot_refuse_should_log(step, detail,
                                             (step == 4u)
                                                 ? s_pre_decision_last_reason
                                                 : s_state.last_reason,
                                             s_cache.loaded)
                 != 0u)
        {
            (void)den_boot_service_log_refusal(&media, step, detail, diag);
        }
        boot_dwell(DEN_BOOT_ERROR_DWELL_US);

        if (terminal != 0u)
        {
            /* NO_IMAGE is terminal: den_bootstate_choose has already marked
             * every eligible slot failed, so a reset only repeats the disk
             * spin-up, the refusal-log write and the dwell until the battery
             * is empty. Settle VBUS with a bounded wait — a PMU read failure
             * is not proof the cable is absent, and a brief glitch is not a
             * connection — then either serve a confirmed cable or power off.
             * Reset is a last resort if power stays on. */
            uint8_t vbus = den_boot_refuse_vbus_settle(
                boot_vbus_sample, NULL, den_timer_now_us,
                DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                DEN_BOOT_REFUSE_VBUS_TIMEOUT_US);

            if (vbus == DEN_BOOT_VBUS_CONNECTED)
            {
                if (den_boot_service_init(&s_service, &media, NULL,
                                          den_board_6g_wheel_read,
                                          den_timer_now_us, boot_vbus_read,
                                          NULL, code)
                    == DEN_OK)
                {
                    (void)den_boot_service_run(&s_service);
                    if (s_service.ejected != 0u)
                    {
                        boot_wait_vbus_drop();
                    }
                }
                /* A service init or USB failure on a terminal refusal powers
                 * off rather than resetting into the same refusal. */
            }
            (void)den_board_6g_power_off(&s_splash.pmu);
            /* The PMU write can return before the supply falls. Give it
             * one second (chosen bound) before the emergency reset. */
            boot_dwell(1000000u);
            den_power_reset();
        }

        /* Non-terminal refusal: offer Service Mode on a connected cable,
         * then reset so a transient failure gets a fresh boot. */
        if (boot_vbus_read(NULL) == DEN_BOOT_VBUS_CONNECTED)
        {
            if (den_boot_service_init(&s_service, &media, NULL,
                                      den_board_6g_wheel_read,
                                      den_timer_now_us, boot_vbus_read, NULL,
                                      code)
                == DEN_OK)
            {
                (void)den_boot_service_run(&s_service);
                if (s_service.ejected != 0u)
                {
                    boot_wait_vbus_drop();
                }
            }
        }
        den_power_reset();
    }
    boot_dwell(DEN_BOOT_ERROR_DWELL_US);
    den_power_reset();
}

/* Zero `.dram_bss` word by word. The linker placed it NOLOAD, and the entry
 * code only clears `.bss` in IRAM1, so this is the one place the DMAC0 arena's
 * initial state is defined. It runs after the MMU is on and after
 * den_board_6g_preinit() has programmed the MIU: touching 0x08800000 before
 * that is a write into a memory controller that is not listening. No libc and
 * no memset — this image links -nostdlib. The stores are volatile because the
 * cache must see them as real writes, not something the compiler may elide.
 *
 * Two words are written and read back before the whole range is trusted: a
 * mapping that faults or is not backed by answering memory should be a refusal,
 * not a silent zeroing of whatever the address happens to return. The probe
 * goes through the MMU's uncached alias, `_dram_bss_start + 0x40000000`
 * (0x48800000), which den_mmu_build() maps back to the same 0x08800000 with the
 * cache bits clear: the D-cache cannot answer the read back out of a line it
 * just wrote, so the pattern has to come from real SDRAM. Nothing has touched
 * the range before this point — the first access to these addresses is this
 * probe — so there is no dirty line for the alias to disagree with. Returns 1
 * on success, 0 when the probe does not match. */
static uint8_t boot_zero_dram_bss(void)
{
    volatile uint32_t *probe =
        (volatile uint32_t *)((uintptr_t)_dram_bss_start +
                              DEN_BOARD_UNCACHED_OFFSET);
    uint32_t *p = _dram_bss_start;
    const uint32_t *end = _dram_bss_end;

    if ((uint32_t)(end - p) >= 2u)
    {
        probe[0] = 0xA55AA55Au;
        probe[1] = 0x5AA55AA5u;
        if ((probe[0] != 0xA55AA55Au) || (probe[1] != 0x5AA55AA5u))
        {
            return 0u;
        }
    }

    while (p < end)
    {
        *(volatile uint32_t *)p = 0u;
        ++p;
    }
    return 1u;
}

/* The pre-splash fatal paths have no picture to show, so the PMU's own light is
 * the only output: den_backlight_init() programs the driver, the dim step and
 * the level and leaves the light off, then blink it `blinks` times — 200 ms on,
 * 200 ms off — and hold an extra 600 ms so the count can be read after the
 * reset. The timing is boot_dwell() on the 1 MHz counter den_timer_init()
 * already started; there is no second wait path. The count is the code: 1 the
 * board preinit, 2 DRAM, 3 the panel open, 4 the first frame. The handle is a
 * local on the IRAM1 stack — 16 bytes — because this diagnostic must not depend
 * on .dram_bss, which is exactly what may have just failed. */
static void boot_fail_blink(uint32_t blinks)
{
    den_backlight light;
    uint32_t i;

    if (den_backlight_init(&light, &s_pre_pmu,
                           (uint8_t)DEN_BOOT_SPLASH_LIGHT_LEVEL) != DEN_OK)
    {
        return;
    }

    for (i = 0u; i < blinks; i++)
    {
        (void)den_backlight_on(&light);
        boot_dwell(200000u);
        (void)den_backlight_off(&light);
        boot_dwell(200000u);
    }
    boot_dwell(600000u);
}

void den_main(void)
{
    den_verify_context context;
    den_refusal refusal;
    den_err err;
    uint8_t want_service = 0u;
    den_power_mode battery_mode;

    /* §10.8 and Rockbox's system_preinit() order: the timer is registers only,
     * then the board's cold-boot preinit (clocks, GPIO, PMU rails, MIU SDRAM),
     * and only then the MMU and caches. The MMU table itself can be built at any
     * point — it is plain writes into MOVE — but leaving the caches on while
     * the MIU is still cold would make the first DRAM access a cache miss into
     * memory that is not there yet. */
    if (den_timer_init() != DEN_OK)
    {
        den_power_reset();
    }
    if (den_time_init(den_timer_now_us) != DEN_OK)
    {
        den_power_reset();
    }

    /* Program 6G clocks, GPIO muxes, PMU rails (3.0V LDO3 for LCD, GPOCFG
     * for backlight NFET, 1.8V DOWN2/MEMLDO for SDRAM) and MIU SDRAM before
     * touching the panel or loading firmware into DRAM. s_pre_pmu is in IRAM1:
     * the PMU is reached over I2C, but the MIU this step programs is what makes
     * s_splash's .dram_bss address exist. */
    if (den_pmu_init(&s_pre_pmu) != DEN_OK)
    {
        den_power_reset();
    }
    if (den_board_6g_preinit(&s_pre_pmu) != DEN_OK)
    {
        boot_fail_blink(1u);
        den_power_reset();
    }

    /* §12.4: only now, with SDRAM initialized, turn on the cacheability table
     * and its caches. The table maps the DRAM that den_board_6g_preinit() just
     * brought up, including the .dram_bss the DMA arena will use. */
    den_mmu_build(_ttb_start);
    den_mmu_enable();

    /* SDRAM is live and mapped; give the DMAC0 arena its defined initial state.
     * A range that does not read back is a reset with two blinks, not a silent
     * zeroing of memory that is not answering. */
    if (boot_zero_dram_bss() == 0u)
    {
        boot_fail_blink(2u);
        den_power_reset();
    }

    battery_mode = boot_check_battery();

    /* The panel, and only a picture on it: the backlight is programmed off by
     * den_boot_splash_open() and comes on inside show(), after the frame
     * (§10.7). A panel that does not come up leaves nowhere to report, so the
     * answer is a reset — with three blinks for the open and four for the first
     * frame — rather than a silent continue. */
    if (den_boot_splash_open(&s_splash) != DEN_OK)
    {
        boot_fail_blink(3u);
        if (battery_mode == DEN_POWER_OFF)
            boot_low_power_off();
        den_power_reset();
    }
    if (den_boot_splash_show(&s_splash) != DEN_OK)
    {
        boot_fail_blink(4u);
        if (battery_mode == DEN_POWER_OFF)
            boot_low_power_off();
        den_power_reset();
    }

    /* Preserve the unplugged low-battery indication before standby. */
    if (battery_mode == DEN_POWER_OFF)
    {
        den_boot_service_low_battery_shutdown(&s_splash, NULL, boot_dwell);
        /* A charger can arrive while the warning is visible. */
        if (boot_check_battery() != DEN_POWER_RUN)
            boot_low_power_off();
        (void)den_boot_splash_show(&s_splash);
    }

    /* §1.5's one recovery path, before anything this image could break. The
     * wheel is up and the mark is already lit, so a Menu+Select hold parks the
     * boot here — no ATA rail, no disk, no DRAM load, no jump — and lets the
     * S5L8702's PMU run its own DFU countdown. A wheel that did not come up
     * skips the check rather than refusing the boot: the repair gesture must
     * not be the reason a boot fails, and a read of an uninitialised
     * controller must not be mistaken for a held pair. Released contacts fall
     * through to the normal order below.
     *
     * The Play+Select Service Mode hold is sampled here too, BEFORE the ATA
     * power/open below: a dead or hanging disk must not be able to keep the
     * device out of Service Mode. den_boot_dfu_wait()'s settle window runs
     * first (it is the only settle this boot has), then the hold is polled
     * across a short debounced window so contact bounce cannot enter
     * Service Mode and a hold begun just after the settle still counts. */
    err = den_board_6g_wheel_init();
    if (err == DEN_OK)
    {
        den_boot_dfu_wait(den_board_6g_wheel_read, den_timer_now_us);
        if (den_boot_service_hold_requested(den_board_6g_wheel_read,
                                            den_timer_now_us) != 0u)
        {
            want_service = 1u;
        }
    }

    /* §10.8's "ATA and the panel come up together": the panel has a picture
     * before the disk is powered, so a disk that never answers is not a blank
     * screen. When Service Mode was requested the disk is best-effort: a
     * failed power/open falls through with s_disk.ready == 0 and the
     * 0-sector dead-disk media in the Service Mode block below, so USB
     * still enumerates for diagnostics/recovery over a dead drive. */
    err = den_board_6g_ata_power(&s_splash.pmu, 1u);
    if (err != DEN_OK)
    {
        if (want_service == 0u)
        {
            boot_refuse(1u, (uint32_t)err, 0x01u, NULL);
        }
    }
    else
    {
        err = den_boot_disk_open(&s_disk, boot_clock_ms, NULL);
        if ((err != DEN_OK) && (want_service == 0u))
        {
            boot_refuse(2u, (uint32_t)err, 0x01u, NULL);
        }
    }

    if (want_service != 0u)
    {
        den_boot_service_media media = den_boot_service_disk_media(&s_disk);
        uint32_t wait_start = den_timer_now_us();

        if (s_disk.ready == 0u)
        {
            /* Dead / never-identified disk: 0-sector media, withdrawn
             * medium — INQUIRY answers, media commands return NOT READY. */
            media.total_sectors_512 = 0u;
        }

        (void)den_boot_splash_error(&s_splash);
        (void)den_boot_splash_code(&s_splash, 0u, 0u,
                                   den_boot_disk_ceata_strap(), 0x81u);
        while ((boot_vbus_read(NULL) != DEN_BOOT_VBUS_CONNECTED)
               && (den_timer_elapsed_us(wait_start) < 15000000u))
        {
            if ((den_board_6g_wheel_read()
                 & (DEN_WHEEL_RAW_MENU | DEN_WHEEL_RAW_CENTRE))
                == (DEN_WHEEL_RAW_MENU | DEN_WHEEL_RAW_CENTRE))
                break;
        }
        if ((boot_vbus_read(NULL) == DEN_BOOT_VBUS_CONNECTED)
            && (den_boot_service_init(&s_service, &media, NULL,
                                      den_board_6g_wheel_read,
                                      den_timer_now_us, boot_vbus_read, NULL,
                                      0u)
                == DEN_OK))
        {
            (void)den_boot_service_run(&s_service);
            if (s_service.ejected != 0u)
            {
                boot_wait_vbus_drop();
            }
        }
        den_power_reset();
    }

    /* Apple's 6G/7G Disk Mode shrouds the leading firmware partition, so records
     * written over USB at 8 MiB land after it on raw ATA. Locate the validated
     * DENPBOOT header once here before state_read and boot_decide run. */
    (void)den_boot_disk_locate_records(&s_disk);

    /* §10.5: which slot may be tried is the boot state's answer. A state that
     * cannot be read is not a reason to invent one (§10.10). */
    refusal = den_state_read(&s_disk.io, &s_state, &s_cache);
    if (refusal != DEN_REFUSE_NONE)
    {
        boot_refuse(3u, refusal, 0x01u, NULL);
    }

    context.board_id = DEN_BOOT_BOARD_ID;
    context.window.load_min = DEN_BOARD_DRAM_BASE;
    context.window.load_max = DEN_BOOT_LOAD_MAX;

    /* Snapshot last_reason before the decision can rewrite it, so the
     * refusal log's dedup compares against what the previous boot left. */
    s_pre_decision_last_reason = s_state.last_reason;
    refusal = den_boot_decide(&s_disk.io, &context, &s_state, &s_cache,
                              &s_decision);
    if (refusal != DEN_REFUSE_NONE)
    {
        /* A state that loaded is described by its own bits; a decision with no
         * state is described by what the record area and the drive's first
         * sector actually hold, which is den_boot_diag_probe()'s report and is
         * also the only refusal with a grid above the mark. */
        den_boot_diag_report report;

        if (s_cache.loaded != 0u)
        {
            boot_refuse(4u, refusal, boot_step4_loaded_diag(), NULL);
        }
        den_boot_diag_probe_raw(&s_disk.io, den_boot_disk_raw_read_context,
                                &s_disk, s_disk.ident.sectors, &report);
        boot_refuse(4u, refusal, report.diag, report.rows);
    }

    /* The window above bounds the image inside the 8 MiB slot; the exact
     * load address is pinned to the slot base here, on the verified
     * decision. Pinning by window alone (load_min == load_max ==
     * DEN_BOARD_DRAM_BASE) cannot express this: den_verify_slot() also
     * requires the image to end inside the window
     * (load_max - load_address >= image_length - 1), so that window would
     * refuse every image longer than one byte. The exact check below
     * keeps den_verify.c's reusable window check — and its host suites —
     * unchanged while the device only ever loads at 0x08000000. */
    if (s_decision.verified.load_address != DEN_BOARD_DRAM_BASE)
    {
        boot_refuse(4u, (uint32_t)DEN_REFUSE_RANGE,
                    boot_step4_loaded_diag(), NULL);
    }

    refusal = boot_load_verified(&s_disk.io, &s_decision.verified);
    if (refusal != DEN_REFUSE_NONE)
    {
        boot_refuse(5u, refusal, 0x01u, NULL);
    }

    {
        /* Re-hash the loaded DRAM bytes before branching so a second-pass read
         * glitch or swapped sector cannot execute unverified code (TOCTOU). */
        uint8_t dram_digest[DEN_SHA256_BYTES];
        uint32_t i;

        den_sha256_hash(
            (const uint8_t *)(uintptr_t)s_decision.verified.load_address,
            (size_t)s_decision.verified.image_length, dram_digest);
        for (i = 0u; i < DEN_SHA256_BYTES; i++)
        {
            if (dram_digest[i] != s_decision.verified.image_sha256[i])
            {
                boot_refuse(5u, (uint32_t)DEN_REFUSE_DIGEST, 0x03u, NULL);
            }
        }
    }

    /* §10.3's last step. The decision is encoded into §12.15's wire page —
     * "DENPINFO", version, length, fields and CRC — and that page is the
     * firmware's one argument; main.h's den_boot_jump() does not return. The
     * encode cannot fail with two non-NULL arrays, but a page that was not
     * written is a hand-off that lies, so it is refused like any other step-5
     * failure (diag bit 1 instead of the sentinel). */
    if (den_boot_info_encode(&s_decision.info,
                             s_info_page) != DEN_REFUSE_NONE)
    {
        boot_refuse(5u, (uint32_t)DEN_REFUSE_ARGUMENT, 0x02u, NULL);
    }
    den_boot_jump(s_decision.verified.load_address, s_info_page);

    /* provably unreachable; a compiler that cannot see a 128-byte enum-free
     * struct does not know den_boot_jump does not return, and a fall-through
     * that reset instead of jumping would be the one boot that lies. Step 0 is
     * not one of the five, so this shows the error mark with the step and
     * detail bands clear and only the diag sentinel lit, and it can be told
     * apart from every refusal above. */
    boot_refuse(0u, 0u, 0x01u, NULL);
}
