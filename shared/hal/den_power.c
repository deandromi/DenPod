/* DenPod HAL — reset. See den_power.h for why this is not a power-off. */
#include <stdint.h>

#include "den_power.h"
#include "den_regs_s5l8702.h"

void den_power_reset(void)
{
    DEN_WDTCON = DEN_WDTCON_RESET;

    /* The reset takes a few cycles. Spinning here rather than returning keeps
     * the contract honest: a caller cannot accidentally continue on a chip
     * that is about to restart underneath it. */
    for (;;) {
    }
}
