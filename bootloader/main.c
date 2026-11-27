/* DenPod bootloader — the program itself. See main.h. */
#include <stdint.h>

#include "den_board.h"
#include "den_error.h"
#include "den_mmu.h"
#include "den_power.h"
#include "den_timer.h"
#include "main.h"

/* How long the image stays alive before it asks the SoC to start again.
 * Provisional, and labelled as such per §14.2: long enough that a person can
 * plug a cable in and see whether anything enumerates, short enough that
 * holding Menu+Select catches a cycle within seconds. It is a chosen number
 * waiting for the measurement that replaces it. */
#define DEN_BOOT_DELAY_US 5000000u

/* The translation table is an output section, not a C object: its address is
 * a board fact (den_board.h) and the linker script places it there, so this
 * file cannot disagree with den_mmu_enable() about where it is. */
extern uint32_t _ttb_start[];

void den_main(void)
{
    /* §12.4: one table, built once, never changed. Cacheability is the only
     * thing it decides, so it is done before anything touches a peripheral —
     * an uncached register window is the difference between a write that
     * happens and a write that is coalesced. */
    den_mmu_build(_ttb_start);
    den_mmu_enable();

    /* The one clock this image needs. Its result is not reported: this image
     * has nowhere to report to (§12.14 gives the bootloader no screen and
     * this one no disk), which is exactly the gap §9.5's state partition
     * exists to close. So a clock that does not start is not an error to
     * handle — it is a reason to start over. */
    if (den_timer_init() != DEN_OK) {
        den_power_reset();
    }

    /* Stay alive for a while, then ask for a reset. The wait is bounded by
     * the timer that was just proven to tick, so it cannot become an
     * unbounded spin: a counter that stops would already have failed the
     * init above. */
    {
        uint32_t start = den_timer_now_us();
        while (den_timer_elapsed_us(start) < DEN_BOOT_DELAY_US) {
        }
    }

    den_power_reset();
}
