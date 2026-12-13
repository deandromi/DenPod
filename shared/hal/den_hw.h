/* den_hw.h — the one place a register address becomes a pointer.
 *
 * §12.3: registers only in the HAL. This file is the seam that makes that
 * checkable: above it every peripheral function takes a struct and returns an
 * error, and the only raw addresses in the tree are the ones the HAL passes in
 * here.
 *
 * §12.17: the HAL is the only seam, so the same HAL source is compiled twice —
 * against den_hw_device.c for the device, and against the host model in
 * tests/host/. A test that runs the real command sequences, the real descriptor
 * chain and the real wake path on a Mac is evidence; one that runs a copy of
 * them is not.
 */
#ifndef DEN_HW_H_INCLUDED
#define DEN_HW_H_INCLUDED

#include <stdint.h>

uint32_t den_hw_read32(uint32_t addr);
void den_hw_write32(uint32_t addr, uint32_t value);

/* Clean the data cache for a range that a DMA engine is about to read.
 *
 * Only the range that changed is cleaned, which is what makes a dirty-row
 * redraw cheaper than a full one by more than the byte count suggests: the
 * cleaning cost is per 32-byte line, and one row is 640 bytes = 20 lines
 * against 153,600 bytes = 4,800 lines (ARM926EJ-S TRM, 32-byte cache lines).
 * A board build implements this with the CP15 clean-by-MVA loop; the host
 * build counts the lines and does nothing, and the count is the number the
 * tests report.
 */
void den_hw_clean_dcache(const void *base, uint32_t bytes);

/* Wait at least `us` microseconds. Panel sequences carry their own delays and
 * a panel that is talked to too early is a panel that shows nothing, so this is
 * part of the HAL rather than a convenience. */
void den_hw_wait_us(uint32_t us);

/* Wait for interrupt: execute the ARM926EJ-S WFI (`MCR p15, 0, Rd, c7, c0, 4`)
 * and return when an enabled VIC IRQ asserts nIRQ. Zero-handler by design:
 * the caller enables exactly the wake sources it wants in VIC0INTENABLE and
 * keeps CPSR I set — on this core WFI exits whenever an enabled VIC IRQ
 * asserts nIRQ even with I=1, so no entry.S vector or handler is involved.
 * The host fake counts calls (and may advance its fake clock) instead of
 * sleeping. The only inline asm is in den_hw_device.c (this seam's body). */
void den_hw_wfi(void);

#endif /* DEN_HW_H_INCLUDED */
