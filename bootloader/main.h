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

/* Stop. An exception, or the end of den_main, arrives here: interrupts are
 * masked, the CPU spins, and nothing else in the image runs. A defined halt
 * is what makes "the screen stayed black" an answer instead of a guess
 * (§1.5). Implemented in bootloader/entry.S. */
void den_halt(void) __attribute__((noreturn));

#endif /* MAIN_H */
