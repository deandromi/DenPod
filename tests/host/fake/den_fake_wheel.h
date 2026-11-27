/* den_fake_wheel.h — the model of the raw word the board would hand us.
 *
 * §3.1.1 makes tests/host/fake/ the hal lane's, because the fake HAL is a model
 * of the hardware that lane owns (§12.17). The model below is a switch and a
 * quadrature encoder, and nothing else: no acceleration, no noise floor, no
 * timing behaviour that belongs to §6.2.
 */
#ifndef DEN_FAKE_WHEEL_H
#define DEN_FAKE_WHEEL_H

#include <stdint.h>

void     den_fake_wheel_reset(void);

/* The raw word, exactly as den_wheel_read_fn returns it. */
void     den_fake_wheel_set_raw(uint32_t raw);
uint32_t den_fake_wheel_raw(void);
uint32_t den_fake_wheel_read(void);

/* The quadrature state, as 0..3 with A in bit 1 and B in bit 0. Turning one
 * detent forward walks 0 -> 1 -> 3 -> 2 -> 0; backward walks it reversed. */
void     den_fake_wheel_set_phase(uint8_t phase);

/* One quadrature transition, which is a quarter of a detent. A suite that polls
 * between transitions is modelling a wheel turned at a speed the pass can see;
 * a suite that calls it four times without polling is modelling one the pass
 * cannot, and both are real cases. */
void     den_fake_wheel_quarter(int direction);

/* A whole detent — four transitions — between two polls. §1.2 polls once per
 * pass, so a fast enough turn really is collapsed into a single sample and the
 * model has to be able to produce that: it is what bounds how fast a turn can
 * be counted, and the measurement build reports it rather than hiding it.
 * `detents` may be negative. */
void     den_fake_wheel_turn(int detents);

/* Contacts, as closures. */
void     den_fake_wheel_press(uint32_t raw_mask, int down);

#endif /* DEN_FAKE_WHEEL_H */
