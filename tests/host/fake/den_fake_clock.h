/* den_fake_clock.h — the clock gates as a model, by number.
 *
 * §12.17's fake HAL models the chip, not the driver. This one owns the gate
 * block alone so both den_hw bodies in this lane (den_fake_timer.c and
 * den_hw_host.c) answer it identically; before it existed, each fake carried
 * its own copy of PWRCON and each copy agreed with its own driver. That is how
 * the LCD's 0x3C500028 survived: no model was ever asked for the address the
 * other driver used.
 *
 * A gate is a number here. The address is decoded once, in one place, and an
 * address that is not a PWRCON word aborts the test with the address printed:
 * a driver that invents a second clock register must fail loudly, not read
 * zero and pass.
 */
#ifndef DEN_FAKE_CLOCK_H
#define DEN_FAKE_CLOCK_H

#include <stdint.h>

/* The two PWRCON words the S5L8702 has. This is the model's bound, not the
 * driver's: the driver's bound is DEN_CLOCK_GATES in den_clock.h. */
#define DEN_FAKE_CLOCK_GATES 64u

/* Every gate masked off, as an unconfigured block reads (remember: the bit is
 * active low, so 0xFFFFFFFF means off). */
void den_fake_clock_reset(void);

/* The register interface, for a den_hw body to forward a clock-block access
 * to. An address outside PWRCON0/PWRCON1 is a failed test. */
uint32_t den_fake_clock_read(uint32_t address);
void den_fake_clock_write(uint32_t address, uint32_t value);

/* Whether gate `gate` is enabled (its mask bit is clear). */
int den_fake_clock_enabled(uint32_t gate);

/* Model a bootloader that left a gate enabled. */
void den_fake_clock_set_gate(uint32_t gate, uint8_t enabled);

#endif /* DEN_FAKE_CLOCK_H */
