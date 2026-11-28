/* den_i2c.h — the S5L8702's built-in I2C controller, master mode, one byte at a
 * time.
 *
 * §10.7 makes the backlight part of the screen, and the backlight is a register
 * on the PMU, and the PMU is on I2C. So this file is what stands between a lit
 * panel and a person seeing it.
 *
 * Two rules from the design shaped it:
 *
 *   - §10.9: every wait on hardware has a limit, and reaching it is a refusal.
 *     The donor's driver spins (`while (IICUNK10(bus));`, `while (...)`), which
 *     on a missing PMU is a device that hangs instead of a device that reports.
 *     Every loop here is bounded, counted, and returns DEN_ERR_TIMEOUT.
 *   - §13.9: no register above the HAL. The addresses are in this file and go
 *     out through the den_hw.h seam, so the host suite runs this same code
 *     against a model of the bus.
 *
 * The sequence is the donor's (Rockbox `i2c-s5l8702.c`), including the parts
 * that are unexplained: the write to IICCON that carries no new value is the
 * documented way to release the byte, and the two acknowledged bits in IICSTA2
 * are written as a pair. Where a value's meaning is unrecorded, the comment says
 * so rather than inventing one (§16.6).
 */
#ifndef DEN_I2C_H_INCLUDED
#define DEN_I2C_H_INCLUDED

#include <stdint.h>

#include "den_err.h"

/* The PMU answers here. A property of the PCF5063x, not of the board: the part
 * has one address and every board that fits it hears the same one. */
#define DEN_I2C_PMU_ADDRESS 0xE6u

/* How many register reads one transaction may take before it is a refusal. At
 * the bus clock this controller runs at, a byte is tens of microseconds; the
 * limit is two orders of magnitude past that, so reaching it means the bus is
 * not answering, not that it is slow. The counter is created once per call and
 * passed through every wait: the ready loop and the byte loop cannot each spend
 * a fresh budget, which is how the old nesting reached the square of this
 * number. */
#define DEN_I2C_POLL_LIMIT 200000u

typedef struct den_i2c
{
    uint8_t  bus;         /* 0 or 1: the second controller is 0x300000 above */
    uint8_t  initialised;
    uint32_t transfers;   /* completed writes and reads */
    uint32_t bytes;       /* bytes put on the bus, sub-addresses included */
    uint32_t polls;       /* register reads made while waiting, summed */
    uint32_t nacks;       /* a slave that did not acknowledge */
    uint32_t timeouts;    /* a transaction that ran out of polls */
} den_i2c;

/* Ungate the controller's clock and set its timing. Idempotent. */
den_err den_i2c_init(den_i2c *i2c, uint8_t bus);

/* Write `len` bytes to `sub` on `slave`, in one transaction with a STOP.
 *
 * Returns DEN_OK, DEN_ERR_ARGUMENT (a NULL buffer or a zero length),
 * DEN_ERR_STATE (not initialised), DEN_ERR_TIMEOUT when a handshake ran out of
 * polls, or DEN_ERR_UNSUPPORTED when a slave did not acknowledge — the closest
 * this vocabulary has to "there is no device at that address" (§12.15). */
den_err den_i2c_write(den_i2c *i2c, uint8_t slave, uint8_t sub,
                      const uint8_t *data, uint32_t len);

/* Read `len` bytes from `sub` on `slave`: a write of the sub-address, a repeated
 * start, then the data. Same errors as the write. */
den_err den_i2c_read(den_i2c *i2c, uint8_t slave, uint8_t sub,
                     uint8_t *data, uint32_t len);

#endif /* DEN_I2C_H_INCLUDED */
