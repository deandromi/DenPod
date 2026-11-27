/* den_time.h — the clock the pass, the slices and the watchdog are measured on.
 *
 * §12.2 puts time in core. §1.2 says this machine has no atomics and no second
 * thread, so the clock is one plain read and no memory barrier is needed to
 * make it visible: §12.11 fixes one thread of control.
 *
 * §12.17: the source is injected rather than reached for, because the HAL is
 * the only seam. The firmware passes the board's timer, a suite passes the fake
 * clock in tests/host/fake, and this module never learns which.
 *
 * The count is 32-bit microseconds, so it wraps every 71 minutes. Every
 * difference below is unsigned, and unsigned arithmetic wraps by definition
 * (§1.2: no undefined behaviour is allowed to hide in a comparison), so a wrap
 * costs nothing and the keyboard-to-pixel deadline keeps working across it.
 */
#ifndef DEN_TIME_H
#define DEN_TIME_H

#include <stdint.h>

#include "den_status.h"

typedef uint32_t den_time_t;

/* Reads the free-running microsecond counter. Must never block and must never
 * be called from more than one place, which §12.11 already guarantees. */
typedef den_time_t (*den_time_read_fn)(void);

/* Installs the source. DEN_ERR_INVALID for a NULL. Calling it twice replaces
 * the source, which is what a test does between cases. */
den_status_t den_time_init(den_time_read_fn read);

/* 0 until a source is installed, which is a value a frozen clock would also
 * return — so a module that measures must be initialised after this one. */
den_time_t den_time_now(void);

/* Wrap-safe elapsed time. `then` must be no more than 2^31 µs (35 minutes) in
 * the past, which is a far longer span than any pass this design allows. */
den_time_t den_time_since(den_time_t then);

/* True when `now` has reached or passed `deadline`, across a wrap. This is the
 * only legal way to compare two timestamps here. */
int den_time_reached(den_time_t now, den_time_t deadline);

/* Saturating helpers, used by the measurement build and by any module that
 * keeps a worst case. A worst case that overflows reads as zero, which would
 * be a measurement that lies in the encouraging direction. */
uint32_t den_time_max_u32(uint32_t a, uint32_t b);
uint32_t den_time_add_us(den_time_t now, uint32_t us);

#endif /* DEN_TIME_H */
