/* den_clock.h — the clock the firmware measures on, adopted rather than
 * started.
 *
 * §10.8 puts "clock and PMU" before either of our programs does anything, so
 * the timer is already running when the bootloader jumps: timer E is clocked
 * from ECLK, divided to 1 MHz, free-running and never reset (den_timer.h). The
 * firmware therefore installs that counter as core's time source and does not
 * initialise it a second time. A second init is not fatal — it is idempotent —
 * but it would be a claim that the firmware owns the clock, and then the boot
 * sequence would have two owners for one counter.
 *
 * **Why this file exists at all, and it is a defect rather than a design.** The
 * one function it calls is declared in den_timer.h, which includes den_error.h;
 * den_error.h and den_err.h both declare DEN_OK, DEN_ERR_ARGUMENT and
 * DEN_ERR_UNSUPPORTED as enumerators, so no translation unit may include both.
 * The firmware needs den_timer.h (the clock) and den_pmu.h (the light), and
 * they sit on opposite sides of that split. One seam file per side is the only
 * way to hold both without editing two other lanes' headers: this is the
 * den_error side, main.c is the den_err side, and den_clock.h itself includes
 * neither. Reported to the integrator with the two ways out — one vocabulary in
 * core, or the timer and the power modules re-homed onto den_err.
 */
#ifndef DEN_CLOCK_H_INCLUDED
#define DEN_CLOCK_H_INCLUDED

#include <stdint.h>

/* The bootloader's microsecond counter, as core's den_time_read_fn. Wraps at
 * 2^32 µs (§den_time.h's note); it is the same wrap either way, because it is
 * the same counter. */
uint32_t den_firmware_clock_us(void);

#endif /* DEN_CLOCK_H_INCLUDED */
