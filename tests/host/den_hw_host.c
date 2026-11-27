/* den_hw_host.c — the register seam, answered by the model in den_fake_panel.c.
 *
 * This is the whole of the host HAL: four functions. Everything above them —
 * the command sequences, the window arithmetic, the descriptor chain, the
 * dirty-row state machine and the wake order — is the device's own source, so a
 * green suite says something about the firmware and not about a copy of it.
 */
#include "den_hw.h"
#include "den_fake_panel.h"

uint32_t den_hw_read32(uint32_t addr)
{
    return fp_read(addr);
}

void den_hw_write32(uint32_t addr, uint32_t value)
{
    fp_write(addr, value);
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    fp_note_cache_clean(bytes);
}

void den_hw_wait_us(uint32_t us)
{
    fp_note_wait_us(us);
}
