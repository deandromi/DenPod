/* DenPod HAL — S5L8702 register addresses, private to the HAL implementation.
 *
 * Not a module header and not included from outside `shared/hal/`: §12.3 puts
 * every register write in the HAL, and this file is how a HAL module names
 * one. Addresses and bit meanings are the donor's (`firmware/export/
 * s5l87xx.h`, `firmware/target/arm/s5l8702/`), which describe a chip rather
 * than a design (§12.5); where a meaning could not be confirmed the comment
 * says so.
 *
 * The audio blocks are named as plain addresses rather than DEN_REG32
 * lvalues: `den_codec.c` and `den_i2s.c` reach them through
 * `den_hw_read32`/`den_hw_write32`, which is the seam the host suite models
 * (§12.17). Raw lvalue dereferences are confined to the named device bodies
 * (`den_hw_device.c`, `den_clock.c`, `den_timer.c`, `den_power.c`); the HAL
 * check scans both literal dereferences and uses of these macros.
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
#define DEN_CG16_SEL_OSC 0x0u
#define DEN_CG16_DIV_ONE 0x0u

/* Per-gate clock enable lives in den_clock.h: the PWRCON base and the gate
 * numbers are one module's, so no HAL driver carries a second copy. */

/* PLL source select; clearing OSCSEL leaves CG16_SYS on OSC0, which is what
 * the first stage leaves behind as well. Source: syscon_preinit(). */
#define DEN_PLLMODE (DEN_REG32(0x3c500044u))
#define DEN_PLLMODE_OSCSEL_BIT (1u << 8)

/* CPU clock dividers (Wave 1A perf levels). Source: Rockbox S5L8702 donor
 * `soc_set_system_divs` (CLK_BASE 0x3C500000; CLKCON0 +0x00, CLKCON1 +0x04).
 * CLKCON1 fields updated by that routine: [30:24], [22:16], [14:8], [5:0];
 * bits 31, 23, 15 and 7:6 are preserved. CLKCON0 bit 15 is the CPU divider
 * select and bits 30:25 (0x7E000000) are its busy/readback status. */
#define DEN_CLKCON0_ADDR 0x3C500000u
#define DEN_CLKCON1_ADDR 0x3C500004u
#define DEN_CLKCON0_CPU_DIV_BIT (1u << 15)
#define DEN_CLKCON0_CPU_DIV_BUSY 0x7E000000u
#define DEN_CLKCON1_PRESERVE_MASK 0x808080C0u

/* SM1 (IRAM1) divider: SM1_BASE 0x38500000 + 0x1000. Source: donor. */
#define DEN_SM1_BASE_ADDR 0x38500000u
#define DEN_SM1_DIV_ADDR (DEN_SM1_BASE_ADDR + 0x1000u)

/* PCF50635 DOWN1 (core) regulator registers, as PMU sub-addresses (the codec
 * registers below are the same kind of fact). DOWN1OUT 0x13 = 1100 mV,
 * 0x0F = 1000 mV; DOWN1CTL 0x02 sets the 30 us DVM step time. The board file
 * carries its own copy beside its other DEN_PMU_REG_* facts. */
#define DEN_PMU_REG_DOWN1OUT 0x1Eu
#define DEN_PMU_REG_DOWN1CTL 0x20u
#define DEN_PMU_DOWN1OUT_1100MV 0x13u
#define DEN_PMU_DOWN1OUT_1000MV 0x0Fu
#define DEN_PMU_DOWN1CTL_30US 0x02u

/* --- Timer F: the one-shot interval timer used to bound a WFI sleep -------- */

/* Source: `s5l87xx.h` TIMER_BASE 0x3C700000, timer F offsets. TFPRE divides
 * ECLK (12 MHz): 11 gives the 1 MHz tick `den_board_6g_idle_us` counts in.
 * TSTAT pending bits for timers E/F/A live at [18:16]; writing 0x07 << 16
 * clears them. */
#define DEN_TFCON_ADDR 0x3C7000C0u
#define DEN_TFCMD_ADDR 0x3C7000C4u
#define DEN_TFDATA0_ADDR 0x3C7000C8u
#define DEN_TFPRE_ADDR 0x3C7000D0u
#define DEN_TSTAT_ADDR 0x3C700118u
#define DEN_TFCON DEN_TFCON_ADDR
#define DEN_TFCMD DEN_TFCMD_ADDR
#define DEN_TFDATA0 DEN_TFDATA0_ADDR
#define DEN_TFPRE DEN_TFPRE_ADDR
#define DEN_TSTAT DEN_TSTAT_ADDR
#define DEN_TSTAT_TF_CLEAR (0x07u << 16)
#define DEN_TFPRE_1MHZ 11u
#define DEN_TFCON_INTERVAL_VALUE ((1u << 12) | (4u << 8) | (1u << 6))
#define DEN_TFCMD_CLEAR_ENABLE 0x03u

/* --- VIC0: the wake sources an idle sleep enables -------------------------- */

/* Source: `s5l87xx.h` VIC0_BASE 0x38E00000. The wake mask is IRQ_TIMER32
 * (bit 7), IRQ_DMAC0 (bit 16) and IRQ_WHEEL (bit 23): a DMA retirement, a
 * wheel packet or the Timer F expiry must end the sleep even though the CPU
 * takes no handler (CPSR I stays set; see den_board_6g_idle_us). */
#define DEN_VIC0_INTENABLE_ADDR 0x38E00010u
#define DEN_VIC0_INTENCLEAR_ADDR 0x38E00014u
#define DEN_VIC0_INTENABLE DEN_VIC0_INTENABLE_ADDR
#define DEN_VIC0_INTENCLEAR DEN_VIC0_INTENCLEAR_ADDR
#define DEN_VIC0_WAKE_MASK ((1u << 7) | (1u << 16) | (1u << 23))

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

/* --- The audio codec's clock, reset and supply -------------------------- */

/* CLKCON3 is the codec's MCLK divider on the S5L8702, at CLK_BASE + 0x0C.
 * Source: `s5l87xx.h`, the S5L8702 branch of the clock block (CLKCON3 is
 * CLK_BASE + 0x0C there; +0x10 is CLKCON4, and the S5L8700 branch's +0x10 is a
 * different chip's register — this was checked, not assumed).
 *
 * The donor (`ipod6g/cscodec-6g.c`) calls the whole low half "the codec clock":
 * clearing it selects OSC0 / 12 MHz with no division, and bit 15 masks the
 * output off. The high half is other owners' and is preserved.
 *
 * 32 kHz uses Rockbox's `pcm-s5l8702.c` `sink_set_freq()` trick, also recorded
 * in DenPod.md §11.5: the codec is run in its 48 kHz mode with MCLK reduced to
 * 8 MHz via PLL2 / 3 / 9 (`0x3028`), so LRCK comes out at 32 kHz. The donor's
 * comment says the S5L8702 I2S controller does not synchronise with the
 * CS42L55 at 32 kHz otherwise; this is the same chip value it writes. */
#define DEN_CLKCON3_ADDR 0x3C50000Cu
#define DEN_CLKCON3_LOW_MASK 0xFFFFu
#define DEN_CLKCON3_DISABLE_BIT 0x8000u
#define DEN_CLKCON3_MCLK_12MHZ 0x0000u /* OSC0 */
#define DEN_CLKCON3_MCLK_8MHZ 0x3028u   /* PLL2 / 3 / 9 -> 8 MHz */

/* Port 3 data, bit 3: the codec's active-low reset. Source: GPIO_BASE
 * 0x3CF00000 with a 0x20-byte port stride (`s5l87xx.h` PDAT(i)), and the
 * donor's `cscodec_reset()` which clears the bit to hold the codec in reset. */
#define DEN_PDAT3_ADDR 0x3CF00064u
#define DEN_PDAT3_CODEC_RESET_BIT (1u << 3)

/* --- GPIO command register ------------------------------------------------- */

/* GPIOCMD, GPIO_BASE + 0x200 on the S5L8702 (GPIO_BASE 0x3CF00000; the
 * S5L8720's +0x1E0 is a different chip). A write is one pin command word:
 * port, pin, function nibble, value bit. Source: `s5l87xx.h` GPIOCMD and the
 * donor's ipod6g/power-6g.c usb_charging_maxcurrent_change(). */
#define DEN_GPIO_BASE_ADDR 0x3CF00000u
#define DEN_GPIOCMD_ADDR (DEN_GPIO_BASE_ADDR + 0x200u)
#define DEN_GPIOCMD DEN_GPIOCMD_ADDR

/* --- IIS (I2S) transmit interface --------------------------------------- */

/* Source: `s5l87xx.h` I2S_BASE 0x3CA00000 and the register offsets beside it.
 * Only the transmit side is named: the design plays and does not record
 * (§11.1). The command values are the donor's (`pcm-s5l8702.c`):
 * 0x0B100019 for 16-bit stereo transmit and 0xE/0xA to start/stop the clock
 * domain; they are carried as chip knowledge (§16.6), not derived. */
#define DEN_I2S_BASE 0x3CA00000u
#define DEN_I2S_CLKCON (DEN_I2S_BASE + 0x00u)
#define DEN_I2S_TXCON (DEN_I2S_BASE + 0x04u)
#define DEN_I2S_TXCOM (DEN_I2S_BASE + 0x08u)
#define DEN_I2S_TXDB0 (DEN_I2S_BASE + 0x10u)
#define DEN_I2S_CLKDIV (DEN_I2S_BASE + 0x40u)

#define DEN_I2S_CLKCON_ON 1u
#define DEN_I2S_TXCON_16BIT_STEREO 0x0B100019u
#define DEN_I2S_TXCOM_START 0x0000000Eu
#define DEN_I2S_TXCOM_STOP 0x0000000Au

/* MCLK, in hertz: the donor configures the codec for OSC0 / 12 MHz with
 * MCLKDIV2 set, so the I2S divider is 12 MHz / rate. `pcm-s5l8702.c:210`.
 * The 32 kHz path runs the codec at 48 kHz with MCLK at 8 MHz and its I2S
 * divider at 250, giving 8 MHz / 250 = 32 kHz LRCK (§11.5). */
#define DEN_I2S_MCLK_HZ 12000000u
#define DEN_I2S_MCLK_8MHZ_HZ 8000000u

/* --- PL080 DMA controller 0, channel 2 ---------------------------------- */

/* Source: `s5l87xx.h` DMA0_BASE 0x38200000, `pl080.h` channel base
 * DMA0_BASE + 0x100 + 0x20 * n, and `pcm-s5l8702.c`, which gives the play
 * channel priority 2 (hence channel 2) and destination peripheral IIS0 TX. */
#define DEN_DMAC0_BASE 0x38200000u
#define DEN_DMAC0_CONFIG (DEN_DMAC0_BASE + 0x30u)
#define DEN_DMAC0_RAWINTTCSTS (DEN_DMAC0_BASE + 0x14u)
#define DEN_DMAC0_INTTCCLR (DEN_DMAC0_BASE + 0x08u)

#define DEN_DMAC0_CH2_BASE (DEN_DMAC0_BASE + 0x100u + (0x20u * 2u))
#define DEN_DMAC0_CH2_SRCADDR (DEN_DMAC0_CH2_BASE + 0x00u)
#define DEN_DMAC0_CH2_DSTADDR (DEN_DMAC0_CH2_BASE + 0x04u)
#define DEN_DMAC0_CH2_LINK (DEN_DMAC0_CH2_BASE + 0x08u)
#define DEN_DMAC0_CH2_CONTROL (DEN_DMAC0_CH2_BASE + 0x0Cu)
#define DEN_DMAC0_CH2_CONFIG (DEN_DMAC0_CH2_BASE + 0x10u)

/* --- The CS42L55 audio codec's register file ---------------------------- */

/* The codec is a chip on the PMU's I2C bus at address 0x94, so these are
 * sub-addresses rather than CPU addresses — but they are still the chip's
 * register numbers, and every one of them lives here for the same reason a
 * CPU register does: the driver names it, it does not spell it.
 * Source: `firmware/export/cs42l55.h`, one line per register. */
#define DEN_CODEC_REG_HIDDENCTL 0x00u
#define DEN_CODEC_REG_PWRCTL1 0x02u
#define DEN_CODEC_REG_PWRCTL2 0x03u
#define DEN_CODEC_REG_CLKCTL1 0x04u
#define DEN_CODEC_REG_CLKCTL2 0x05u
#define DEN_CODEC_REG_CLSHCTL 0x06u
#define DEN_CODEC_REG_MISCCTL 0x07u
#define DEN_CODEC_REG_PGAACTL 0x0Bu
#define DEN_CODEC_REG_PGABCTL 0x0Cu
#define DEN_CODEC_REG_PLAYCTL 0x0Fu
#define DEN_CODEC_REG_MSTAVOL 0x18u
#define DEN_CODEC_REG_MSTBVOL 0x19u
#define DEN_CODEC_REG_HPACTL 0x1Au
#define DEN_CODEC_REG_HPBCTL 0x1Bu
#define DEN_CODEC_REG_LINEACTL 0x1Cu
#define DEN_CODEC_REG_LINEBCTL 0x1Du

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
