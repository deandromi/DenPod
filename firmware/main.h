/* DenPod firmware — the program itself (§12.6).
 *
 * What this image is today: §10.8's order as far as the steps it composes —
 * the clock the bootloader started, the PMU and the light, the panel — then
 * §12.11's loop with two participants. The input participant polls the wheel
 * once per pass through den_input (§6.2, §6.4, §6.6) and hands the router §4.6's
 * events; the display participant pushes one band of the rows a screen marked
 * dirty. The pass that ends the order paints §4.1's Root screen, so what the
 * glass holds after the light comes on is the product's first screen and not a
 * test pattern.
 *
 * The state partition, the index, audio and playback have their modules on
 * `main`, but no step here composes them: den_gaps.c names each as a gap and
 * the code does not open it. The wheel's raw reader is the same kind of
 * absence — an idle stub until board/6g provides the port's reader.
 *
 * What it is not yet: a booted image. firmware.ld places it at the bottom of
 * DRAM and den_start below is the first instruction of the payload, but §13.4
 * closes assembly to the bootloader's entry and vector table, so the entry is
 * this C stub and not a second .S. The stack the stub needs is the
 * bootloader's: it is set before the branch to 0x08000000. The handshake from
 * §10.5 — the promotion — is still a reported seam, not code.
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

/* The image's first instruction (firmware.ld, ENTRY(den_start)), reached by the
 * bootloader's branch to the image base. `.text.entry` is KEPT first in .text so
 * the ELF's entry field and the first payload byte are the same place.
 *
 * The bootloader has already set the stack pointer (§10.8) and the MMU, so this
 * does the one thing the bootloader's entry.S does in assembly and §13.4 keeps
 * out of this directory: zero .bss, which is NOLOAD and arrives holding whatever
 * DRAM held before. Then it calls den_main, which never returns; if it ever did,
 * the loop here is the safe answer, as in entry.S.
 *
 * `boot_info` is the bootloader's hand-off from §10.5. Nothing reads it yet —
 * the promotion is a reported seam, not code — and it is accepted rather than
 * invented so the entry signature does not change when it is. */
void den_start(const void *boot_info)
    __attribute__((section(".text.entry")));

#endif /* DEN_MAIN_H_INCLUDED */
