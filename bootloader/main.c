/* DenPod bootloader — the program itself. See main.h. */
#include <stdint.h>

#include "den_board.h"
#include "den_error.h"
#include "den_mmu.h"
#include "den_timer.h"
#include "main.h"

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
     * exists to close. */
    (void)den_timer_init();

    den_halt();
}
