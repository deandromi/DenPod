/* DenPod HAL — the one clock a boot needs: a free-running microsecond counter.
 *
 * §10.8 puts "clock and PMU" first in the boot order, and §10.9 gives every
 * wait a limit. A limit needs something that counts, so this is the smallest
 * useful thing: timer E, clocked from ECLK at a fixed 12 MHz and divided to
 * 1 MHz, running free and never reset.
 *
 * It does not touch the PLL. The first stage hands over with CG16_SYS on PLL0
 * at 108 MHz (donor `syscon_preinit`), which is enough for an image whose job
 * is to prove it runs; reconfiguring a PLL with no way to report a failure is
 * a risk this image does not need to take.
 */
#ifndef DEN_TIMER_H
#define DEN_TIMER_H

#include <stdint.h>

#include "den_err.h"

/* The counter ticks once per microsecond. Anything that needs milliseconds
 * divides by DEN_US_PER_MS, which is a constant and therefore a multiply. */
#define DEN_US_PER_MS 1000u

/* A bound on polling, not a time: before den_timer_init() returns there is no
 * timer to measure a timeout with. Labelled a bound rather than a measurement
 * for the reason §14.2 gives. */
#define DEN_TIMER_SPIN_LIMIT 1000000u

/* Bring up ECLK and start timer E.
 *
 * Returns DEN_OK, or DEN_ERR_TIMEOUT if the clock gate did not read back or the
 * counter did not move within DEN_TIMER_SPIN_LIMIT reads — which on a device
 * means the clock tree is not in the state the donor documents, and guessing
 * further would be worse than stopping.
 */
den_err den_timer_init(void);

/* Microseconds since the counter started. Wraps at 2^32 µs, about 71.6
 * minutes; subtract two readings rather than comparing them.
 *
 * Returns 0 before den_timer_init() has succeeded — never a plausible
 * duration, so a caller that skipped the init cannot mistake it for one.
 */
uint32_t den_timer_now_us(void);

/* now - start, correct across the wrap. Returns 0 if less than `start`. */
uint32_t den_timer_elapsed_us(uint32_t start);

#endif /* DEN_TIMER_H */
