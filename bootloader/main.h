/* DenPod bootloader — the program itself (§12.14).
 *
 * What this image is: the smallest thing that proves DenPod code runs on the
 * device. It builds the cache map of §12.4, turns it on, starts the clock,
 * and stops in a defined place. It does not draw, does not touch the disk,
 * does not load a firmware and does not power off — every one of those is a
 * session of its own, and a first image that tries them all cannot tell you
 * which part failed.
 */
#ifndef MAIN_H
#define MAIN_H

#include <stdint.h>

/* The bootloader's C entry. Called once from bootloader/entry.S, with the
 * stack set and .bss zeroed. Never returns. */
void den_main(void);

/* Turn the section table on: TTBR, all domains manager, TLB and caches
 * invalidated, then the MMU, the data cache and the instruction cache enabled,
 * then the write buffer drained.
 *
 * Returns nothing and cannot fail. After this call every address the image
 * uses is translated by the table den_mmu_build() wrote, and code that runs
 * from a section not mapped by it — or not mapped identity — stops executing.
 *
 * This is the program's symbol, not the HAL's: implemented in bootloader/entry.S
 * with the rest of §13.4's closed list, which keeps cp15 assembly in the one
 * file that exists to hold it and leaves den_mmu.c plain C. den_mmu.h owns the
 * table contract; this header owns the step that turns it on. */
void den_mmu_enable(void);

/* The last line of the image. An exception, or a path that ran out of things
 * to do, arrives here: interrupts are masked, the SoC is asked to reset, and
 * the CPU spins until it does. Implemented in bootloader/entry.S, in four
 * instructions and without a stack, so that it works from any mode and any
 * state — including the state where the stack is what went wrong.
 *
 * It resets rather than halting on purpose. A 6G has no reset button: its
 * Menu+Select gesture is read by software, so an image that spins for ever
 * leaves a device nobody can bring back until the battery drains. A reset
 * costs one register write and always returns control to Apple's first stage,
 * which is the only recovery path §1.5 gives a first image. */
void den_halt(void) __attribute__((noreturn));

/* Leave this image for the verified one (§10.3's last step).
 *
 * `entry` is the manifest's load address and `boot_info` is the page built by
 * den_boot_flow.c; it is passed in r0, the one argument the firmware's entry
 * takes (§12.15), with sp set to the 64 KiB firmware stack top (0x0c000000).
 * Implemented in bootloader/entry.S with the rest of §13.4's closed list,
 * because the cache clean and the branch are instructions C cannot express.
 * Never returns. */
void den_boot_jump(uint32_t entry, const void *boot_info)
    __attribute__((noreturn));

#endif /* MAIN_H */
