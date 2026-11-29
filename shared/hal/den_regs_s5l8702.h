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

/* Per-gate clock enable lives in den_clock.h: the PWRCON base and the gate
 * numbers are one module's, so no HAL driver carries a second copy. */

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

/* --- USB 2.0 OTG core and its PHY --------------------------------------- */

/* The core is a Synopsys DesignWare DWC-OTG in device mode. Addresses are the
 * donor's: `firmware/export/s5l87xx.h` has OTGBASE 0x38400000 and PHYBASE
 * 0x3C400000 for CONFIG_CPU == S5L8702, and `firmware/export/
 * usb-designware.h` names every offset below. The driver reaches them through
 * den_hw.h, so this header names addresses and never turns one into a pointer
 * (§12.3).
 *
 * The PHY block is a register file of its own and three of its registers are
 * still unexplained in the donor (`OPHYUNK1/2/3`). They are named as the donor
 * names them rather than guessed at; §16.6 is the rule that says to carry such
 * a register with a comment instead of inventing a meaning. */
#define DEN_USBPHY_BASE 0x3C400000u

#define DEN_USBPHY_OPHYPWR  (DEN_USBPHY_BASE + 0x00u)  /* PHY power down */
#define DEN_USBPHY_OPHYCLK  (DEN_USBPHY_BASE + 0x04u)  /* PHY clock select */
#define DEN_USBPHY_ORSTCON  (DEN_USBPHY_BASE + 0x08u)  /* PHY software reset */
#define DEN_USBPHY_OPHYUNK3 (DEN_USBPHY_BASE + 0x18u)
#define DEN_USBPHY_OPHYUNK1 (DEN_USBPHY_BASE + 0x1Cu)
#define DEN_USBPHY_OPHYUNK2 (DEN_USBPHY_BASE + 0x44u)

/* The OTG core. GOTGCTL..GLPMCFG are the global block; the device block starts
 * at 0x800 and the endpoints at 0x900 (IN) and 0xB00 (OUT), each endpoint a
 * 0x20-byte stride. */
#define DEN_OTG_BASE 0x38400000u

#define DEN_OTG_GOTGCTL   (DEN_OTG_BASE + 0x000u)
#define DEN_OTG_GOTGINT   (DEN_OTG_BASE + 0x004u)
#define DEN_OTG_GAHBCFG   (DEN_OTG_BASE + 0x008u)
#define DEN_OTG_GUSBCFG   (DEN_OTG_BASE + 0x00Cu)
#define DEN_OTG_GRSTCTL   (DEN_OTG_BASE + 0x010u)
#define DEN_OTG_GINTSTS   (DEN_OTG_BASE + 0x014u)
#define DEN_OTG_GINTMSK   (DEN_OTG_BASE + 0x018u)
#define DEN_OTG_GRXFSIZ   (DEN_OTG_BASE + 0x024u)
#define DEN_OTG_GNPTXFSIZ (DEN_OTG_BASE + 0x028u)
#define DEN_OTG_GHWCFG1   (DEN_OTG_BASE + 0x044u)
#define DEN_OTG_GHWCFG2   (DEN_OTG_BASE + 0x048u)
#define DEN_OTG_GHWCFG3   (DEN_OTG_BASE + 0x04Cu)
#define DEN_OTG_GHWCFG4   (DEN_OTG_BASE + 0x050u)

/* Dedicated transmit FIFO 1 starts at 0x104; FIFO n at 0x104 + 4*(n-1). */
#define DEN_OTG_DIEPTXF1  (DEN_OTG_BASE + 0x104u)
#define DEN_OTG_DIEPTXF2  (DEN_OTG_BASE + 0x108u)

#define DEN_OTG_DCFG      (DEN_OTG_BASE + 0x800u)
#define DEN_OTG_DCTL      (DEN_OTG_BASE + 0x804u)
#define DEN_OTG_DSTS      (DEN_OTG_BASE + 0x808u)
#define DEN_OTG_DIEPMSK   (DEN_OTG_BASE + 0x810u)
#define DEN_OTG_DOEPMSK   (DEN_OTG_BASE + 0x814u)
#define DEN_OTG_DAINT     (DEN_OTG_BASE + 0x818u)
#define DEN_OTG_DAINTMSK  (DEN_OTG_BASE + 0x81Cu)
#define DEN_OTG_DTHRCTL   (DEN_OTG_BASE + 0x830u)

#define DEN_OTG_DIEPCTL(n) (DEN_OTG_BASE + 0x900u + (0x20u * (n)))
#define DEN_OTG_DIEPINT(n) (DEN_OTG_BASE + 0x908u + (0x20u * (n)))
#define DEN_OTG_DIEPTSIZ(n) (DEN_OTG_BASE + 0x910u + (0x20u * (n)))
#define DEN_OTG_DIEPDMA(n) (DEN_OTG_BASE + 0x914u + (0x20u * (n)))

#define DEN_OTG_DOEPCTL(n) (DEN_OTG_BASE + 0xB00u + (0x20u * (n)))
#define DEN_OTG_DOEPINT(n) (DEN_OTG_BASE + 0xB08u + (0x20u * (n)))
#define DEN_OTG_DOEPTSIZ(n) (DEN_OTG_BASE + 0xB10u + (0x20u * (n)))
#define DEN_OTG_DOEPDMA(n) (DEN_OTG_BASE + 0xB14u + (0x20u * (n)))

#define DEN_OTG_PCGCCTL   (DEN_OTG_BASE + 0xE00u)
#define DEN_OTG_DFIFO(n)  (DEN_OTG_BASE + 0x1000u + (0x1000u * (n)))

#endif /* DEN_REGS_S5L8702_H */
