/* den_clock.c — one register block, one implementation of the gate write.
 *
 * §12.17: the HAL source is compiled twice. The device build writes the chip
 * directly, because the boot image carries no den_hw body (mk/boot.mk) and no
 * libc either; the host build reads the same addresses through den_hw.h, as
 * den_timer.c does with the same DEN_TIMER_HOST switch. The host builds of
 * this lane and of the firmware suite define it.
 */
#include "den_clock.h"

/* The host build has no registers to dereference, so it goes through the seam.
 * DEN_TIMER_HOST is the explicit switch the lane and the firmware clock suite
 * already pass; the architecture is the fallback for a host build that was not
 * told, because a Mac is the build that is not ARM. An image is always the
 * direct body. */
#if defined(DEN_TIMER_HOST) || !defined(__arm__)
#define DEN_CLOCK_HOST 1
#include "den_hw.h"
#else
#include "den_regs_s5l8702.h"
#endif

/* PWRCON(i) = 0x3C500048 + 4*i on the S5L8702. Source: Rockbox
 * `firmware/export/s5l87xx.h`, the S5L8702 branch of PWRCON(i). */
#define DEN_CLOCK_PWRCON_BASE 0x3C500048u

static uint32_t clock_read(uint32_t address)
{
#if defined(DEN_CLOCK_HOST)
    return den_hw_read32(address);
#else
    return DEN_REG32(address);
#endif
}

static void clock_write(uint32_t address, uint32_t value)
{
#if defined(DEN_CLOCK_HOST)
    den_hw_write32(address, value);
#else
    DEN_REG32(address) = value;
#endif
}

/* A set bit masks a gate off, so `enable` clears the bit and `!enable` sets it.
 * Source: the donor's clockgate_enable(), which does the same under the same
 * active-low convention. */
static den_err clock_set(uint32_t gate, uint8_t enable)
{
    uint32_t address;
    uint32_t bit;
    uint32_t word;

    if (gate >= DEN_CLOCK_GATES)
    {
        return DEN_ERR_ARGUMENT;
    }
    address = DEN_CLOCK_PWRCON_BASE + (4u * (gate >> 5));
    bit = 1u << (gate & 0x1Fu);
    word = clock_read(address);
    clock_write(address, (enable != 0u) ? (word & ~bit) : (word | bit));
    return DEN_OK;
}

den_err den_clock_enable(uint32_t gate)
{
    return clock_set(gate, 1u);
}

den_err den_clock_disable(uint32_t gate)
{
    return clock_set(gate, 0u);
}
