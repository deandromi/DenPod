/* den_boot_dfu.c — see den_boot_dfu.h.
 *
 * Three steps and no state: settle, sample, hold. There is no timeout of this
 * module's own, because the only clock that matters here is the PMU's DFU
 * countdown, and a software timer that fired first would turn a deliberate
 * repair hold into a normal boot.
 */
#include <stddef.h>

#include "den_boot_dfu.h"

void den_boot_dfu_wait(uint32_t (*wheel_read)(void), uint32_t (*now_us)(void))
{
    uint32_t start;
    uint32_t raw;

    if (wheel_read == NULL)
    {
        return;
    }

    /* Let the contacts settle before the first sample. The subtraction is
     * unsigned and therefore exact across the counter's 71-minute wrap
     * (den_timer.h). */
    if (now_us != NULL)
    {
        start = now_us();
        while ((uint32_t)(now_us() - start) < DEN_BOOT_DFU_SETTLE_US)
        {
        }
    }

    raw = wheel_read();
    if ((raw & DEN_BOOT_DFU_HOLD_RAW) != DEN_BOOT_DFU_HOLD_RAW)
    {
        return;
    }

    /* Both contacts are held. Stay here and keep asking: the moment either one
     * opens this is a normal boot again, and the caller continues where it was.
     * Nothing in this loop powers a rail, opens a disk or touches DRAM, so the
     * PMU's timer is free to run. */
    while ((wheel_read() & DEN_BOOT_DFU_HOLD_RAW) == DEN_BOOT_DFU_HOLD_RAW)
    {
    }
}
