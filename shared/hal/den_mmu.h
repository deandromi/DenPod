/* DenPod HAL — the one thing the MMU is for (§12.4).
 *
 * Not virtual memory: one section table, identity-mapped in 1 MiB pieces,
 * built once at boot and never changed. What it decides is cacheability:
 *
 *   DRAM and the on-chip SRAM   cached   the firmware does not run at the
 *                                        speed of an uncached bus
 *   the peripheral window       uncached or a register write is coalesced in
 *                                        a write buffer and the device does
 *                                        something inexplicable
 *   everything below the
 *   peripheral window again
 *   at +0x40000000              uncached the useful one: a DMA buffer gets an
 *                                        address the CPU can read and write
 *                                        while the device is also reading it,
 *                                        with no cache cleaning in the hot
 *                                        path (§12.9's audio ring)
 *
 * Nothing outside this module writes cp15, and nothing outside it decides
 * what is cacheable.
 */
#ifndef DEN_MMU_H
#define DEN_MMU_H

#include <stdint.h>

/* 4 GiB of address space in 1 MiB sections (§12.4). */
#define DEN_MMU_SECTION_COUNT 4096u

/* Fill `table` with the 4096 section descriptors of §12.4.
 *
 * `table` must point at DEN_BOARD_TTB_SIZE bytes of writable memory that is
 * 16 KiB aligned; in the image that is the linker's `.ttb` output section.
 * Returns nothing and cannot fail: the table is a constant of the board.
 *
 * Call before the program enables the table. Writes no register.
 *
 * Enabling it is the program's step, not the HAL's: `den_mmu_enable` is
 * implemented in bootloader/entry.S and declared in bootloader/main.h, which
 * keeps cp15 assembly in the one file that exists to hold it and leaves this
 * module plain C. The table can then be built and read on a Mac, which is how
 * §14.9's per-module host suite checks it.
 */
void den_mmu_build(uint32_t *table);

#endif /* DEN_MMU_H */
