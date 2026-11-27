/* DenPod firmware — the program itself (§12.6).
 *
 * What this image is today: §10.8's order as far as the modules on `main` allow
 * — the clock the bootloader started, the PMU and the light, the panel — then
 * §12.11's loop with one participant, the framebuffer flush. It opens nothing
 * that does not exist: the state partition, the index, audio and playback are
 * named in den_gaps.c and absent from the code.
 *
 * What it is not yet: a linked image. There is no linker script and no entry
 * stub in this directory, because §13.4 closes assembly to the bootloader's
 * entry and vector table and the load address is written by the companion into
 * §9.6's manifest. `den_main` is the symbol such a stub will call, and the
 * handshake from §10.5 — the promotion — is a reported seam, not code.
 */
#ifndef DEN_MAIN_H_INCLUDED
#define DEN_MAIN_H_INCLUDED

/* The firmware's C entry. Called once by the entry stub with the stack set and
 * .bss zeroed, with the MMU, the clock and the PMU already up (§10.8).
 *
 * Never returns: the loop at the end is the program. Everything that could end
 * it is a refusal, and a refusal resets (§10.5's three-start rule is how a
 * device comes back from an image that will not run). */
void den_main(void);

#endif /* DEN_MAIN_H_INCLUDED */
