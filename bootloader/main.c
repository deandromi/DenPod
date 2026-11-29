/* DenPod bootloader — the program itself. See main.h.
 *
 * The boot of §10.8, in its order: the cache map, the clock, the panel, the
 * disk, verification, and the jump. §10.7 is the part that shapes the picture:
 * the panel may not flash, so the frame is in GRAM before the display is told
 * to show it and the backlight is told to light it — one function owns that
 * order, den_boot_splash_show().
 *
 * §10.10 is why the disk is the only thing consulted about what comes next:
 * this image does not know whether there is music. It verifies the image the
 * manifest names and jumps to the address the manifest gives. **Nothing here
 * copies the image to that address** — den_verify hashes it where it sits on
 * disk, and §10.3's list does not name a load step — so the jump lands on
 * whatever the manifest's `load_address` holds. That is the design as written,
 * and whether a loader belongs in this image is the owner's decision, not this
 * branch's.
 *
 * A refusal is the room of §5.3 in its error state, a brief dwell so it can be
 * seen, and a reset (§10.5's fallback ends here; §8.3 owns what the firmware
 * shows when it is the one that failed).
 */
#include <stdint.h>

#include "den_backlight.h"
#include "den_boot_disk.h"
#include "den_boot_flow.h"
#include "den_boot_splash.h"
#include "den_board.h"
#include "den_board_6g.h"
#include "den_err.h"
#include "den_mmu.h"
#include "den_pmu.h"
#include "den_power.h"
#include "den_records.h"
#include "den_time.h"
#include "den_timer.h"
#include "main.h"

/* PROVISIONAL (§14.2), and the same placeholder the suites use
 * (tests/host/boot/bootimage.py DEV_BOARD): §1.2 names the SoC, not a board id,
 * so a number invented here would be a fact without a source. The first device
 * experiment that settles the board's identity replaces it in both places. */
#define DEN_BOOT_BOARD_ID 1u

/* §1.2's DRAM, as the board file records it: 0x08000000..0x0c000000, exclusive
 * of the end. A manifest whose image would land outside it is refused by
 * den_verify_slot (§10.3). */
#define DEN_BOOT_LOAD_MIN DEN_BOARD_DRAM_BASE
#define DEN_BOOT_LOAD_MAX (DEN_BOARD_DRAM_BASE + DEN_BOARD_DRAM_SIZE - 1u)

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
static den_boot_disk s_disk;
static den_boot_state s_state;
static den_boot_state_cache s_cache;
static den_boot_decision s_decision;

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

static uint32_t boot_clock_ms(void *context)
{
    /* den_ata's limits are milliseconds (§10.9). The timer's count is
     * microseconds and the divisor is a constant, so this is a multiply and a
     * shift, not a divide helper (§13.9). Unsigned wrap at 71 minutes keeps
     * working: every difference in den_ata is unsigned. */
    (void)context;
    return den_timer_now_us() / DEN_US_PER_MS;
}

static void boot_dwell(uint32_t us)
{
    uint32_t start = den_timer_now_us();

    while (den_timer_elapsed_us(start) < us)
    {
    }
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

/* Does `buffer` begin with `magic`? No <string.h> in this image (§13.8), and a
 * refusal diagnostic is not a place to grow a dependency. */
static uint8_t bytes_match(const uint8_t *buffer, const char *magic,
                           uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++)
    {
        if (buffer[i] != (uint8_t)magic[i])
        {
            return 0u;
        }
    }
    return 1u;
}

static uint8_t sector_is_all(const uint8_t *sector, uint8_t value)
{
    uint32_t i;

    for (i = 0u; i < DEN_SECTOR_BYTES; i++)
    {
        if (sector[i] != value)
        {
            return 0u;
        }
    }
    return 1u;
}

static uint8_t sector_any_nonzero(const uint8_t *sector)
{
    uint32_t i;

    for (i = 0u; i < DEN_SECTOR_BYTES; i++)
    {
        if (sector[i] != 0u)
        {
            return 1u;
        }
    }
    return 0u;
}

/* The third band of a step-4 refusal: what the decision actually had in front
 * of it, because "the decision refused" is the one refusal whose cause is not
 * a return value. When a state was loaded, bits 7..0 are:
 *
 *   7     always 1, so a loaded state is never mistaken for the loaded=0 form
 *   6..5  slot 0 state (0 empty, 1 trying, 2 good, 3 failed)
 *   4..3  slot 0 attempts, 0..3
 *   2..1  slot 1 state
 *   0     active slot
 *
 * When no state loaded, the two record sectors are read raw and the bits are:
 *
 *   7     always 0, which distinguishes this form from the one above
 *   6     the header read OK and starts with DENPBOOT
 *   5     the state0 read OK and the whole sector is 0x00
 *   4     the state0 read OK and the whole sector is 0xFF
 *   3     the state0 read OK and starts with DENPSTAT
 *   2     the state0 read OK and starts with EDPN (a byte-swapped read)
 *   1     the state0 read OK and has any non-zero byte
 *   0     always 1, a build sentinel so loaded=0 is never an all-grey band
 *
 * The reads are the seam's own `read` at the record sectors, after the state
 * read already refused to call either copy valid. Their refusal is data here,
 * not a second refusal: this function runs on the way to a refusal. */
static uint8_t boot_step4_diag(void)
{
    uint8_t sector[DEN_SECTOR_BYTES];
    uint8_t diag;

    if (s_cache.loaded != 0u)
    {
        return (uint8_t)(0x80u
                         | ((uint32_t)(s_state.slot_state[0] & 3u) << 5)
                         | ((uint32_t)(s_state.attempts[0] & 3u) << 3)
                         | ((uint32_t)(s_state.slot_state[1] & 3u) << 1)
                         | (uint32_t)(s_state.active_slot & 1u));
    }

    diag = 0x01u;
    if ((s_disk.io.read(&s_disk.io, DEN_RECORDS_SECTOR + DEN_SEC_HEADER, 1u,
                        sector) == DEN_REFUSE_NONE)
        && (bytes_match(sector, DEN_HEADER_MAGIC, 8u) != 0u))
    {
        diag = (uint8_t)(diag | 0x40u);
    }

    if (s_disk.io.read(&s_disk.io, DEN_RECORDS_SECTOR + DEN_SEC_STATE0, 1u,
                       sector) == DEN_REFUSE_NONE)
    {
        if (sector_is_all(sector, 0x00u) != 0u)
        {
            diag = (uint8_t)(diag | 0x20u);
        }
        if (sector_is_all(sector, 0xffu) != 0u)
        {
            diag = (uint8_t)(diag | 0x10u);
        }
        if (bytes_match(sector, DEN_STATE_MAGIC, 8u) != 0u)
        {
            diag = (uint8_t)(diag | 0x08u);
        }
        if (bytes_match(sector, "EDPN", 4u) != 0u)
        {
            diag = (uint8_t)(diag | 0x04u);
        }
        if (sector_any_nonzero(sector) != 0u)
        {
            diag = (uint8_t)(diag | 0x02u);
        }
    }
    return diag;
}

/* Every refusal ends in the same place: §5.3's error room, the code of this
 * refusal drawn under it, a dwell, and the SoC asked to start again. There is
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
 * evidence from boot_step4_diag(); step 0 is the unreachable fall-through and
 * also carries the sentinel, so no refusal is an all-grey band by accident. */
static void boot_refuse(uint32_t step, uint32_t detail, uint8_t diag)
    __attribute__((noreturn));

static void boot_refuse(uint32_t step, uint32_t detail, uint8_t diag)
{
    (void)den_boot_splash_error(&s_splash);
    (void)den_boot_splash_code(&s_splash, step, detail,
                               den_boot_disk_ceata_strap(), diag);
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

    /* The panel, and only a picture on it: the backlight is programmed off by
     * den_boot_splash_open() and comes on inside show(), after the frame
     * (§10.7). A panel that does not come up leaves nowhere to report, so the
     * answer is a reset — with three blinks for the open and four for the first
     * frame — rather than a silent continue. */
    if (den_boot_splash_open(&s_splash) != DEN_OK)
    {
        boot_fail_blink(3u);
        den_power_reset();
    }
    if (den_boot_splash_show(&s_splash) != DEN_OK)
    {
        boot_fail_blink(4u);
        den_power_reset();
    }

    /* §10.8's "ATA and the panel come up together": the panel has a picture
     * before the disk is powered, so a disk that never answers is not a blank
     * screen. */
    err = den_board_6g_ata_power(&s_splash.pmu, 1u);
    if (err != DEN_OK)
    {
        boot_refuse(1u, (uint32_t)err, 0x01u);
    }
    err = den_boot_disk_open(&s_disk, boot_clock_ms, NULL);
    if (err != DEN_OK)
    {
        boot_refuse(2u, (uint32_t)err, 0x01u);
    }

    /* §10.5: which slot may be tried is the boot state's answer. A state that
     * cannot be read is not a reason to invent one (§10.10). */
    refusal = den_state_read(&s_disk.io, &s_state, &s_cache);
    if (refusal != DEN_REFUSE_NONE)
    {
        boot_refuse(3u, refusal, 0x01u);
    }

    context.board_id = DEN_BOOT_BOARD_ID;
    context.window.load_min = DEN_BOOT_LOAD_MIN;
    context.window.load_max = DEN_BOOT_LOAD_MAX;

    refusal = den_boot_decide(&s_disk.io, &context, &s_state, &s_cache,
                              &s_decision);
    if (refusal != DEN_REFUSE_NONE)
    {
        boot_refuse(4u, refusal, boot_step4_diag());
    }

    refusal = boot_load_verified(&s_disk.io, &s_decision.verified);
    if (refusal != DEN_REFUSE_NONE)
    {
        boot_refuse(5u, refusal, 0x01u);
    }

    /* §10.3's last step. The page is passed as the firmware's one argument and
     * main.h's den_boot_jump() does not return. */
    den_boot_jump(s_decision.verified.load_address, &s_decision.info);

    /* provably unreachable; a compiler that cannot see a 128-byte enum-free
     * struct does not know den_boot_jump does not return, and a fall-through
     * that reset instead of jumping would be the one boot that lies. Step 0 is
     * not one of the five, so this shows the error mark with the step and
     * detail bands clear and only the diag sentinel lit, and it can be told
     * apart from every refusal above. */
    boot_refuse(0u, 0u, 0x01u);
}
