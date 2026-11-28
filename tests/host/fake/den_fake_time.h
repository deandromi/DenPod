/* den_fake_time.h — the clock, twice: deterministic and real.
 *
 * §12.17's seam is the HAL, and time is core's, so the host needs both faces:
 *
 *   deterministic — the suite owns the number, so a debounce window and a
 *   timeout are tested as arithmetic instead of by sleeping. A test that sleeps
 *   is a test that fails on a loaded machine.
 *
 *   real — the measurement build needs a clock that means something, because
 *   §6.7's 33 ms is a claim about microseconds and not about a counter the test
 *   advances by hand.
 *
 * The real one reads CLOCK_MONOTONIC and keeps the low 32 bits, which is the
 * same wrap den_time.h is built for. It is a host clock: a number from it is
 * `tested` (§14.5) and never `run`.
 */
#ifndef DEN_FAKE_TIME_H
#define DEN_FAKE_TIME_H

#include <stdint.h>

/* Deterministic. Starts at zero, which is also why den_startup tracks "begun"
 * rather than using a zero timestamp as "not started". */
void     den_fake_time_reset(void);
void     den_fake_time_set(uint32_t us);
void     den_fake_time_advance(uint32_t us);

/* The one reader: it is both the den_time.h source and the value a suite
 * passes to den_startup_poll, because those are the same clock. */
uint32_t den_fake_time_read(void);

/* Real: microseconds since an arbitrary origin, low 32 bits. */
uint32_t den_fake_time_real_read(void);

#endif /* DEN_FAKE_TIME_H */
