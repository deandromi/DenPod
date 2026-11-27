/* den_fake_timer.h — timer E and its clock gate, as a register model.
 *
 * This is the chip `shared/hal/den_timer.c` talks to, not a copy of the module
 * (§12.17). It is a den_hw.h body of its own: a binary that tests the clock
 * links this one, and a binary that tests the panel links den_hw_host.c,
 * because each suite models the registers it needs and a binary that linked
 * both would define the seam twice.
 *
 * The addresses are repeated in den_fake_timer.c on purpose, as in
 * den_fake_panel.c: the driver and the model each carry their own copy of the
 * chip, so a typo in one is a failing case instead of two files that agree
 * with each other and not with the hardware.
 *
 * What it models: the counter, the gate that clocks it, the write-only command
 * that starts it, and the read-back init uses to see its RTIME write latch.
 * What it does not: anything about how fast the count advances — the suite
 * says that, either per read or explicitly.
 */
#ifndef DEN_FAKE_TIMER_H
#define DEN_FAKE_TIMER_H

#include <stdint.h>

/* A cold block: nothing configured, the counter stopped at zero, every gate
 * off. The counter's value is the suite's from here. */
void den_fake_timer_reset(void);

/* What the bootloader leaves behind after den_timer_init(): the counter
 * running at `count`, with no configuration performed by whoever reads it. */
void den_fake_timer_run(uint32_t count);

/* Move the counter, as hardware time would. Only a running counter moves. */
void den_fake_timer_advance(uint32_t us);

/* How much the counter advances on each TECNT read. Zero by default, because
 * a suite that advances time explicitly is easier to read; one makes
 * den_timer_init()'s "did it move?" poll succeed. */
void den_fake_timer_set_per_read(uint32_t us);

/* Writes that reached a configuration register since reset: PLLMODE, RTIME,
 * the timer gate, TECON, TEPRE, TEDATA0, TECMD. The firmware path must leave
 * this at zero — adopting a running counter is a read. */
uint32_t den_fake_timer_writes(void);

int den_fake_timer_running(void);

#endif /* DEN_FAKE_TIMER_H */
