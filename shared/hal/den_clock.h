/* den_clock.h — the clock-gate block, and the one base address for it.
 *
 * §12.3 says a register address lives in the HAL and nowhere else. It also says
 * one module has one implementation, and this one exists because the gate had
 * three: the LCD computed PWRCON0 at 0x3C500028, while the bus and the timer
 * both used 0x3C500048. The S5L8702's PWRCON(i) is 0x3C500048 + 4*i — 0x28 is
 * the S5L8700's register — so the LCD was the outlier, and each suite's fake
 * agreed with its own driver because neither fake could see the other address.
 *
 * The gate numbers are chip facts from the donor (`firmware/export/s5l87xx.h`,
 * CLOCKGATE_*), not board facts. A *set* bit masks a gate off, so enabling a
 * gate means clearing its bit; that polarity is the donor's `clockgate_enable`
 * and it is the same in both functions below.
 *
 * The gates this tree uses are named here so there is one spelling of each:
 * the LCD, both I2C controllers, timer E, the two SDRAM controllers and GPIO.
 * Adding a gate is adding a name to this header, not a fourth copy of the base.
 */
#ifndef DEN_CLOCK_H
#define DEN_CLOCK_H

#include <stdint.h>

#include "den_err.h"

/* The S5L8702 uses PWRCON0 and PWRCON1, 32 gates each. The donor says so in
 * the comment above its PWRCON(i) mapping, and no gate above 63 is named
 * anywhere in this tree. */
#define DEN_CLOCK_GATES 64u

/* Donor: CLOCKGATE_LCD 1, CLOCKGATE_USBOTG 2, CLOCKGATE_SMx 3, CLOCKGATE_SM1 4,
 * CLOCKGATE_DMAC0 25, CLOCKGATE_CWHEEL 33, CLOCKGATE_USBPHY 35,
 * CLOCKGATE_I2C0 36, CLOCKGATE_TIMER 37, CLOCKGATE_I2C1 38, CLOCKGATE_GPIO 44.
 * The two I2C controllers are adjacent bits, not adjacent words: the earlier
 * driver's `36 + 32` for bus 1 named gate 68 instead. SMx and SM1 are the two
 * SDRAM controllers' clocks, which the donor's syscon_preinit opens together
 * with timer and GPIO and nothing ever closes. USBOTG and USBPHY straddle the
 * PWRCON0/PWRCON1 boundary, which is why the gate number and not a word offset
 * is the interface. */
#define DEN_CLOCK_GATE_LCD    1u
#define DEN_CLOCK_GATE_USBOTG 2u
#define DEN_CLOCK_GATE_SMX    3u
#define DEN_CLOCK_GATE_SM1    4u
#define DEN_CLOCK_GATE_ATA    5u
#define DEN_CLOCK_GATE_DMAC0  25u
#define DEN_CLOCK_GATE_CWHEEL 33u
#define DEN_CLOCK_GATE_USBPHY 35u
#define DEN_CLOCK_GATE_I2C0   36u
#define DEN_CLOCK_GATE_TIMER  37u
#define DEN_CLOCK_GATE_I2C1   38u
#define DEN_CLOCK_GATE_I2S0   39u
#define DEN_CLOCK_GATE_GPIO   44u

/* Bound for divider-busy/readback polls (e.g. CLKCON0 CPU-div status after a
 * perf-level change): a register that never updates its busy bits — a host
 * fake, QEMU — must exhaust the count and proceed, never hang. */
#define DEN_CLOCK_SPIN_LIMIT 4096u

/* Clear (enable) or set (disable) one gate. DEN_ERR_ARGUMENT for a gate number
 * this block does not have; there is no other failure a register write can
 * report. */
den_err den_clock_enable(uint32_t gate);
den_err den_clock_disable(uint32_t gate);

#endif /* DEN_CLOCK_H */
