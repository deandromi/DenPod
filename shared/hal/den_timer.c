/* DenPod HAL — timer E. See den_timer.h for the contract. */
#include <stdint.h>

#include "den_board.h"
#include "den_err.h"
#include "den_regs_s5l8702.h"
#include "den_timer.h"

/* §12.17: this module's register access has two bodies. The device build
 * addresses the chip directly, as the boot image always has — that image
 * carries no den_hw body (mk/boot.mk) and no libc either. The host build
 * reads the same addresses through den_hw.h, because a Mac cannot dereference
 * 0x3c7000b4 and the host suite is the only way this module's behaviour is
 * tested at all. The clock logic below them is one implementation; only the
 * access differs, and the addresses still come from den_regs_s5l8702.h.
 *
 * DEN_TIMER_HOST is defined by the host builds (mk/firmware.mk and
 * tests/host/hal/Makefile) and by nothing that becomes an image. */
#if defined(DEN_TIMER_HOST)
#include "den_hw.h"
/* den_regs_s5l8702.h names each register as an lvalue at a fixed address, so
 * &(reg) is that address without an access: the unary & of a dereference is
 * the pointer, and no load happens on the host. The seam then answers it. */
#define DEN_TIMER_READ(reg) den_hw_read32((uint32_t)(uintptr_t)&(reg))
#define DEN_TIMER_WRITE(reg, value) \
    den_hw_write32((uint32_t)(uintptr_t)&(reg), (uint32_t)(value))
#else
#define DEN_TIMER_READ(reg) (reg)
#define DEN_TIMER_WRITE(reg, value) ((reg) = (value))
#endif

/* CG16_RTIME: source OSC0, both dividers 1, output not masked. The value is
 * zero because every field in it is the "one" this design wants; writing it
 * through a named constant keeps the two bits that matter visible. */
#define DEN_RTIME_VALUE                                                    \
    ((uint16_t)((DEN_CG16_SEL_OSC << 12) | (DEN_CG16_DIV_ONE << 0) |       \
                (DEN_CG16_DIV_ONE << 4)))

/* ECLK 12 MHz divided by (DEN_TEPRE + 1) is 1 MHz, one tick per microsecond. */
#define DEN_TEPRE_VALUE ((uint32_t)((DEN_BOARD_ECLK_HZ / 1000000u) - 1u))

static void den_clockgate_enable(uint32_t gate)
{
    uint32_t index = gate >> 5;
    uint32_t bit = 1u << (gate & 0x1fu);

    DEN_TIMER_WRITE(DEN_PWRCON(index),
                    DEN_TIMER_READ(DEN_PWRCON(index)) & ~bit);
}

den_err den_timer_init(void)
{
    uint32_t spin;
    uint32_t first;

    /* CG16_RTIME has to be running before the timer block is ungated. The
     * read-back is the only confirmation available: the gate reports the
     * value it latched, and a value that does not latch means the write went
     * nowhere (donor `cg16_config_rtime` polls the same way). */
    DEN_TIMER_WRITE(DEN_PLLMODE,
                    DEN_TIMER_READ(DEN_PLLMODE) & ~DEN_PLLMODE_OSCSEL_BIT);
    DEN_TIMER_WRITE(DEN_CG16_RTIME, DEN_RTIME_VALUE);
    for (spin = 0u; spin < DEN_TIMER_SPIN_LIMIT; ++spin) {
        if (DEN_TIMER_READ(DEN_CG16_RTIME) == DEN_RTIME_VALUE) {
            break;
        }
    }
    if (DEN_TIMER_READ(DEN_CG16_RTIME) != DEN_RTIME_VALUE) {
        return DEN_ERR_TIMEOUT;
    }

    den_clockgate_enable(DEN_CLOCKGATE_TIMER);

    /* ECLK/1, ECLK as the source, interval mode, then start from zero. */
    DEN_TIMER_WRITE(DEN_TECON, DEN_TECON_VALUE);
    DEN_TIMER_WRITE(DEN_TEPRE, DEN_TEPRE_VALUE);
    DEN_TIMER_WRITE(DEN_TEDATA0, 0xffffffffu);
    DEN_TIMER_WRITE(DEN_TECMD, DEN_TECMD_CLEAR | DEN_TECMD_ENABLE);

    /* A counter that does not move is a counter that is not being clocked,
     * and every limit in §10.9 would then expire instantly or never. */
    first = DEN_TIMER_READ(DEN_TECNT);
    for (spin = 0u; spin < DEN_TIMER_SPIN_LIMIT; ++spin) {
        if (DEN_TIMER_READ(DEN_TECNT) != first) {
            return DEN_OK;
        }
    }

    return DEN_ERR_TIMEOUT;
}

uint32_t den_timer_now_us(void)
{
    /* A read of the hardware, and nothing else. The bootloader's init is what
     * proved the counter moves; this image reads the running count without
     * owning a second copy of that fact (den_timer.h). */
    return DEN_TIMER_READ(DEN_TECNT);
}

uint32_t den_timer_elapsed_us(uint32_t start)
{
    return (uint32_t)(den_timer_now_us() - start);
}
