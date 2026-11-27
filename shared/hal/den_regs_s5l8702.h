/* DenPod HAL — S5L8702 register addresses, private to the HAL implementation.
 *
 * Not a module header and not included from outside `shared/hal/`: §12.3 puts
 * every register write in the HAL, and this file is how a HAL module names
 * one. Addresses and bit meanings are the donor's (`firmware/export/
 * s5l87xx.h`, `firmware/target/arm/s5l8702/`), which describe a chip rather
 * than a design (§12.5); where a meaning could not be confirmed the comment
 * says so.
 */
#ifndef DEN_REGS_S5L8702_H
#define DEN_REGS_S5L8702_H

#include <stdint.h>

#define DEN_REG32(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define DEN_REG16(address) (*(volatile uint16_t *)(uintptr_t)(address))

/* --- Clock and power ---------------------------------------------------- */

/* CG16 gates are 16-bit halves of 32-bit registers.
 *   output = !DISABLE * SEL frequency / (DIV1 + 1) / (DIV2 + 1)
 * Source: `s5l87xx.h` CG16_x definitions and the comment above them. */
#define DEN_CG16_RTIME (DEN_REG16(0x3c500012u))
#define DEN_CG16_DISABLE_BIT 0x8000u
#define DEN_CG16_SEL_OSC 0x0u
#define DEN_CG16_DIV_ONE 0x0u

/* Per-gate clock enable: a *set* bit masks the gate off, so enabling a gate
 * means clearing its bit. Gate 37 is the timer block. Source: Rockbox
 * clockgate_enable() and CLOCKGATE_TIMER. */
#define DEN_PWRCON(index) (DEN_REG32(0x3c500048u + ((index) << 2)))
#define DEN_CLOCKGATE_TIMER 37u

/* PLL source select; clearing OSCSEL leaves CG16_SYS on OSC0, which is what
 * the first stage leaves behind as well. Source: syscon_preinit(). */
#define DEN_PLLMODE (DEN_REG32(0x3c500044u))
#define DEN_PLLMODE_OSCSEL_BIT (1u << 8)

/* --- The watchdog, used as the SoC's reset ------------------------------ */

/* WDTCON, and the value that resets the chip. Source: `s5l87xx.h` WDT_BASE
 * 0x3C800000 and the donor's `system_reboot()`, which is the code that runs
 * every time this device reboots under Rockbox. The bit's meaning is not
 * documented anywhere we have; the write is, and it is proven by use. */
#define DEN_WDTCON (DEN_REG32(0x3c800000u))
#define DEN_WDTCON_RESET 0x00100000u

/* --- Timer E: the free-running 1 MHz counter ---------------------------- */

#define DEN_TECON (DEN_REG32(0x3c7000a0u))
#define DEN_TECMD (DEN_REG32(0x3c7000a4u))
#define DEN_TEDATA0 (DEN_REG32(0x3c7000a8u))
#define DEN_TEPRE (DEN_REG32(0x3c7000b0u))
#define DEN_TECNT (DEN_REG32(0x3c7000b4u))

/* TECMD: bit 1 clears the counter, bit 0 enables it. */
#define DEN_TECMD_CLEAR (1u << 1)
#define DEN_TECMD_ENABLE (1u << 0)

/* TECON: bits 9:8 select the clock source (4 = ECLK / 1), bit 6 makes ECLK
 * the source rather than PCLK, bits 5:4 select interval mode (0).
 * Source: the bring-up carried from the donor in §16.6. */
#define DEN_TECON_VALUE ((4u << 8) | (1u << 6) | (0u << 4))

#endif /* DEN_REGS_S5L8702_H */
