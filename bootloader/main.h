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

/* The bootloader's C entry. Called once from bootloader/entry.S, with the
 * stack set and .bss zeroed. Never returns. */
void den_main(void);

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

#endif /* MAIN_H */
