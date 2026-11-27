/* DenPod HAL — timer E. See den_timer.h for the contract. */
#include <stdint.h>

#include "den_board.h"
#include "den_err.h"
#include "den_regs_s5l8702.h"
#include "den_timer.h"

/* CG16_RTIME: source OSC0, both dividers 1, output not masked. The value is
 * zero because every field in it is the "one" this design wants; writing it
 * through a named constant keeps the two bits that matter visible. */
#define DEN_RTIME_VALUE                                                    \
    ((uint16_t)((DEN_CG16_SEL_OSC << 12) | (DEN_CG16_DIV_ONE << 0) |       \
                (DEN_CG16_DIV_ONE << 4)))

/* ECLK 12 MHz divided by (DEN_TEPRE + 1) is 1 MHz, one tick per microsecond. */
#define DEN_TEPRE_VALUE ((uint32_t)((DEN_BOARD_ECLK_HZ / 1000000u) - 1u))

static uint8_t den_timer_ready;

static void den_clockgate_enable(uint32_t gate)
{
    uint32_t index = gate >> 5;
    uint32_t bit = 1u << (gate & 0x1fu);

    DEN_PWRCON(index) &= ~bit;
}

den_err den_timer_init(void)
{
    uint32_t spin;
    uint32_t first;

    den_timer_ready = 0u;

    /* CG16_RTIME has to be running before the timer block is ungated. The
     * read-back is the only confirmation available: the gate reports the
     * value it latched, and a value that does not latch means the write went
     * nowhere (donor `cg16_config_rtime` polls the same way). */
    DEN_PLLMODE &= ~DEN_PLLMODE_OSCSEL_BIT;
    DEN_CG16_RTIME = DEN_RTIME_VALUE;
    for (spin = 0u; spin < DEN_TIMER_SPIN_LIMIT; ++spin) {
        if (DEN_CG16_RTIME == DEN_RTIME_VALUE) {
            break;
        }
    }
    if (DEN_CG16_RTIME != DEN_RTIME_VALUE) {
        return DEN_ERR_TIMEOUT;
    }

    den_clockgate_enable(DEN_CLOCKGATE_TIMER);

    /* ECLK/1, ECLK as the source, interval mode, then start from zero. */
    DEN_TECON = DEN_TECON_VALUE;
    DEN_TEPRE = DEN_TEPRE_VALUE;
    DEN_TEDATA0 = 0xffffffffu;
    DEN_TECMD = DEN_TECMD_CLEAR | DEN_TECMD_ENABLE;

    /* A counter that does not move is a counter that is not being clocked,
     * and every limit in §10.9 would then expire instantly or never. */
    first = DEN_TECNT;
    for (spin = 0u; spin < DEN_TIMER_SPIN_LIMIT; ++spin) {
        if (DEN_TECNT != first) {
            den_timer_ready = 1u;
            return DEN_OK;
        }
    }

    return DEN_ERR_TIMEOUT;
}

uint32_t den_timer_now_us(void)
{
    if (den_timer_ready == 0u) {
        return 0u;
    }
    return DEN_TECNT;
}

uint32_t den_timer_elapsed_us(uint32_t start)
{
    return (uint32_t)(den_timer_now_us() - start);
}
