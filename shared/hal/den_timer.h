/* DenPod HAL — the one clock a boot needs: a free-running microsecond counter.
 *
 * §10.8 puts "clock and PMU" first in the boot order, and §10.9 gives every
 * wait a limit. A limit needs something that counts, so this is the smallest
 * useful thing: timer E, clocked from ECLK at a fixed 12 MHz and divided to
 * 1 MHz, running free and never reset.
 *
 * By §10.8's order the counter outlives the image that starts it: the
 * bootloader configures it with den_timer_init(), the firmware reads the same
 * register after the jump, and a read needs no software state and no second
 * init — which is exactly what §10.8's order asks for.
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

/* A bound on den_timer_init()'s poll, not a time: init is proving that the
 * counter moves, so it cannot yet use the counter to bound its own wait.
 * Labelled a bound rather than a measurement for the reason §14.2 gives. */
#define DEN_TIMER_SPIN_LIMIT 1000000u

/* Bring up ECLK and start timer E — the one configuration of the counter.
 *
 * Called by the image that owns the clock, which §10.8 makes the bootloader.
 * A second call clears the counter and restarts it at zero, which is why a
 * later image does not call it: the firmware adopts the running counter.
 *
 * Returns DEN_OK, or DEN_ERR_TIMEOUT if the clock gate did not read back or the
 * counter did not move within DEN_TIMER_SPIN_LIMIT reads — which on a device
 * means the clock tree is not in the state the donor documents, and guessing
 * further would be worse than stopping.
 */
den_err den_timer_init(void);

/* The counter's current value, in microseconds. Wraps at 2^32 µs, about 71.6
 * minutes; subtract two readings rather than comparing them.
 *
 * The read is unconditional. The register counts from the moment the image
 * that configured it started it, and it survives the jump, so the firmware
 * gets a live count without calling den_timer_init — the second init §10.8
 * forbids. There is no per-image "ready" flag: the register is the state, and
 * a flag could only disagree with it.
 *
 * Zero is therefore a reading, not a sentinel: a counter that has not moved
 * since it was cleared reads zero, and so does one whose clock has stopped.
 * The image that starts the counter is the one that proves it moves —
 * den_timer_init() does that and refuses to return DEN_OK otherwise — and a
 * later image inherits that proof rather than repeating it.
 */
uint32_t den_timer_now_us(void);

/* now - start, correct across the wrap: the subtraction is unsigned, so it is
 * exact for any elapsed time below 2^32 µs (about 71.6 minutes). */
uint32_t den_timer_elapsed_us(uint32_t start);

#endif /* DEN_TIMER_H */
