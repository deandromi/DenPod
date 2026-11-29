/* den_i2c.c — the S5L8702's I2C controller in master mode, bounded.
 *
 * The sequence is the donor's (Rockbox `i2c-s5l8702.c`), step for step, because
 * the parts of it that look redundant are the parts that make the bus work:
 * the second write to IICCON releases the byte, and the pair of bits in IICSTA2
 * is acknowledged together. What is ours is the bound: every wait returns a
 * refusal instead of spinning forever (§10.9), and every wait is counted, so a
 * device that fails can say how far it got.
 */
#include <stdint.h>

#include <stddef.h>

#include "den_clock.h"
#include "den_hw.h"
#include "den_i2c.h"

/* Register map, bus 0. Source: `s5l87xx.h` IIC_BASE 0x3C600000 with a 0x300000
 * stride between the two controllers, and `i2c-s5l8702.c` for the bit values. */
#define DEN_IIC_BASE 0x3C600000u
#define DEN_IIC_STRIDE 0x300000u
#define DEN_IIC_CON 0x00u
#define DEN_IIC_STAT 0x04u
#define DEN_IIC_ADD 0x08u
#define DEN_IIC_DS 0x0Cu
#define DEN_IIC_READY 0x10u /* non-zero means the block is still working */
#define DEN_IIC_SRCCLK 0x14u /* 1 selects ECLK (donor IICUNK14) */
#define DEN_IIC_UNK18 0x18u
#define DEN_IIC_STA2 0x20u

#define DEN_PCON3 0x3CF00060u
#define DEN_PCON3_I2C0_MASK 0x00000FF0u
#define DEN_PCON3_I2C0_VAL 0x00000220u

#define DEN_IIC_STAT_NAK 0x01u   /* read as 1 when the slave did not answer */
#define DEN_IIC_STAT_BUSY 0x20u  /* a byte is in flight */
#define DEN_IIC_STA2_CLEAR 0x2100u /* bits 8 and 13, write-clear */
#define DEN_IIC_STA2_INIT 0x3F00u

#define DEN_IIC_CON_ACK 0x80u
#define DEN_IIC_CON_STOP 0x10u
#define DEN_IIC_MODE_WRITE 0xC0u
#define DEN_IIC_MODE_READ 0x80u
#define DEN_IIC_ISSUE 0x30u

static uint32_t i2c_gate(const den_i2c *i2c)
{
    /* Donor `s5l87xx.h`: CLOCKGATE_I2C0 36 and CLOCKGATE_I2C1 38. The second
     * controller is the next bit, not the next word; den_clock owns both the
     * numbers and the PWRCON base. */
    return (i2c->bus == 1u) ? DEN_CLOCK_GATE_I2C1 : DEN_CLOCK_GATE_I2C0;
}

static uint32_t iic_address(const den_i2c *i2c, uint32_t offset)
{
    return DEN_IIC_BASE + (DEN_IIC_STRIDE * (uint32_t)i2c->bus) + offset;
}

/* One poll budget per transaction, not per wait. `budget` is the number of
 * register reads this handshake may still make; every wait below spends from
 * the same counter, so a controller that is slow in the ready loop cannot
 * multiply the bound of the byte loop (the old nested loops reached
 * DEN_I2C_POLL_LIMIT squared reads). */
static den_err i2c_poll(den_i2c *i2c, uint32_t *budget)
{
    if (*budget == 0u) {
        return DEN_ERR_TIMEOUT;
    }
    (*budget)--;
    i2c->polls++;
    return DEN_OK;
}

/* Wait until the block reports itself ready. Bounded, and counted. */
static den_err i2c_wait_ready(den_i2c *i2c, uint32_t *budget)
{
    for (;;) {
        if (i2c_poll(i2c, budget) != DEN_OK) {
            return DEN_ERR_TIMEOUT;
        }
        if (den_hw_read32(iic_address(i2c, DEN_IIC_READY)) == 0u) {
            return DEN_OK;
        }
    }
}

/* Clear the two acknowledge-able bits in IICSTA2: writing 1 to bits 8 and 13
 * clears them and leaves every other bit as it was. The OR is the donor's
 * (`i2c_wait_io()`), and it keeps the two bits the driver owns from being a
 * whole-word overwrite of a register with other owners. */
static void i2c_clear_sta2(den_i2c *i2c)
{
    den_hw_write32(iic_address(i2c, DEN_IIC_STA2),
                   den_hw_read32(iic_address(i2c, DEN_IIC_STA2))
                       | DEN_IIC_STA2_CLEAR);
}

/* Wait for the byte to complete: the busy bit drops, or one of the two
 * acknowledge-able bits in IICSTA2 rises. Both are then cleared, which is the
 * donor's order and the only way the next byte starts.
 *
 * A wait that runs out still clears them: IICSTA2 latches, so a timeout that
 * walked away leaving its bits set would make the *next* transfer's first
 * wait look complete before the byte had moved. */
static den_err i2c_wait_io(den_i2c *i2c, uint32_t *budget)
{
    uint32_t sta2 = 0u;

    for (;;) {
        if (i2c_poll(i2c, budget) != DEN_OK) {
            i2c_clear_sta2(i2c);
            return DEN_ERR_TIMEOUT;
        }
        if ((den_hw_read32(iic_address(i2c, DEN_IIC_STAT)) & DEN_IIC_STAT_BUSY)
            == 0u) {
            break;
        }
        if (i2c_poll(i2c, budget) != DEN_OK) {
            i2c_clear_sta2(i2c);
            return DEN_ERR_TIMEOUT;
        }
        sta2 = den_hw_read32(iic_address(i2c, DEN_IIC_STA2));
        if ((sta2 & DEN_IIC_STA2_CLEAR) != 0u) {
            break;
        }
        if (i2c_wait_ready(i2c, budget) != DEN_OK) {
            i2c_clear_sta2(i2c);
            return DEN_ERR_TIMEOUT;
        }
    }

    i2c_clear_sta2(i2c);
    return DEN_OK;
}

static den_err i2c_start(den_i2c *i2c, uint8_t slave, uint8_t read,
                         uint32_t *budget)
{
    uint32_t mode = (read != 0u) ? DEN_IIC_MODE_READ : DEN_IIC_MODE_WRITE;
    den_err err;

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }

    /* ACK generated, interrupts disabled, clock select 0. The donor's comment
     * marks the clock field as unconfirmed; the value is carried, not derived. */
    den_hw_write32(iic_address(i2c, DEN_IIC_CON), DEN_IIC_CON_ACK);

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_STAT), mode);

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_DS),
                   (uint32_t)slave | ((uint32_t)read));

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_STAT), mode | DEN_IIC_ISSUE);

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }

    err = i2c_wait_io(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }

    if ((den_hw_read32(iic_address(i2c, DEN_IIC_STAT)) & DEN_IIC_STAT_NAK) != 0u) {
        i2c->nacks++;
        return DEN_ERR_UNSUPPORTED;
    }
    return DEN_OK;
}

/* One byte on the wire, and the acknowledgement that follows it. */
static den_err i2c_put(den_i2c *i2c, uint8_t value, uint32_t *budget)
{
    den_err err;

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_DS), (uint32_t)value);
    /* The donor waits 5 µs here before releasing the byte. */
    den_hw_wait_us(5u);

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    /* Writing the same value back is the documented release. */
    den_hw_write32(iic_address(i2c, DEN_IIC_CON),
                   den_hw_read32(iic_address(i2c, DEN_IIC_CON)));

    i2c->bytes++;

    err = i2c_wait_io(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    if ((den_hw_read32(iic_address(i2c, DEN_IIC_STAT)) & DEN_IIC_STAT_NAK) != 0u) {
        i2c->nacks++;
        return DEN_ERR_UNSUPPORTED;
    }
    return DEN_OK;
}

static den_err i2c_get(den_i2c *i2c, uint8_t *value, uint8_t last,
                       uint32_t *budget)
{
    den_err err;
    uint32_t con;

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }

    /* The last byte is read with a NAK so the slave stops sending. */
    con = den_hw_read32(iic_address(i2c, DEN_IIC_CON));
    if (last != 0u) {
        con &= ~DEN_IIC_CON_ACK;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_CON), con);

    err = i2c_wait_io(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }

    *value = (uint8_t)(den_hw_read32(iic_address(i2c, DEN_IIC_DS)) & 0xFFu);
    i2c->bytes++;
    return DEN_OK;
}

static den_err i2c_stop(den_i2c *i2c, uint32_t *budget)
{
    den_err err;

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_STAT),
                   den_hw_read32(iic_address(i2c, DEN_IIC_STAT))
                       & ~DEN_IIC_STAT_BUSY);

    err = i2c_wait_ready(i2c, budget);
    if (err != DEN_OK) {
        return err;
    }
    /* STOP and clock-release: the donor writes 0x10 here rather than zero. */
    den_hw_write32(iic_address(i2c, DEN_IIC_CON), DEN_IIC_CON_STOP);
    return i2c_wait_io(i2c, budget);
}

/* Bring the block out of reach before returning, whatever happened on the bus.
 * A controller left ungated after a timeout is a clock that never stops. */
static void i2c_shutdown(den_i2c *i2c, uint32_t *budget)
{
    (void)i2c_wait_ready(i2c, budget);
    den_hw_write32(iic_address(i2c, DEN_IIC_STAT), 0u);
    (void)i2c_wait_ready(i2c, budget);

    (void)den_clock_disable(i2c_gate(i2c));
}

den_err den_i2c_init(den_i2c *i2c, uint8_t bus)
{
    den_err err;
    uint32_t budget = DEN_I2C_POLL_LIMIT;

    if (i2c == NULL) {
        return DEN_ERR_ARGUMENT;
    }
    if (bus > 1u) {
        return DEN_ERR_ARGUMENT;
    }

    i2c->bus = bus;
    i2c->initialised = 0u;
    i2c->transfers = 0u;
    i2c->bytes = 0u;
    i2c->polls = 0u;
    i2c->nacks = 0u;
    i2c->timeouts = 0u;

    /* Bus 0 SDA/SCL pin mux on port 3 pins 1..2 (donor i2c_preinit). */
    if (bus == 0u) {
        uint32_t pcon3;

        err = den_clock_enable(DEN_CLOCK_GATE_GPIO);
        if (err != DEN_OK) {
            return err;
        }
        pcon3 = den_hw_read32(DEN_PCON3);
        den_hw_write32(DEN_PCON3,
                       (pcon3 & ~DEN_PCON3_I2C0_MASK) | DEN_PCON3_I2C0_VAL);
    }

    /* Ungate the controller: a set bit masks the gate off. */
    err = den_clock_enable(i2c_gate(i2c));
    if (err != DEN_OK) {
        return err;
    }

    /* Donor i2c_preinit: own address 0x40, ECLK source, master Rx idle. */
    err = i2c_wait_ready(i2c, &budget);
    if (err == DEN_OK) {
        den_hw_write32(iic_address(i2c, DEN_IIC_ADD), 0x40u);
        err = i2c_wait_ready(i2c, &budget);
    }
    if (err == DEN_OK) {
        den_hw_write32(iic_address(i2c, DEN_IIC_SRCCLK), 1u);
        err = i2c_wait_ready(i2c, &budget);
    }
    if (err == DEN_OK) {
        den_hw_write32(iic_address(i2c, DEN_IIC_UNK18), 0u);
        err = i2c_wait_ready(i2c, &budget);
    }
    if (err == DEN_OK) {
        den_hw_write32(iic_address(i2c, DEN_IIC_STAT), DEN_IIC_MODE_READ);
        err = i2c_wait_ready(i2c, &budget);
    }
    if (err == DEN_OK) {
        den_hw_write32(iic_address(i2c, DEN_IIC_CON), 0u);
        err = i2c_wait_ready(i2c, &budget);
    }
    if (err != DEN_OK) {
        (void)den_clock_disable(i2c_gate(i2c));
        return err;
    }
    den_hw_write32(iic_address(i2c, DEN_IIC_STA2), DEN_IIC_STA2_INIT);

    /* Init polls do not belong to any transfer budget. */
    i2c->polls = 0u;
    i2c->initialised = 1u;
    return DEN_OK;
}

den_err den_i2c_write(den_i2c *i2c, uint8_t slave, uint8_t sub,
                      const uint8_t *data, uint32_t len)
{
    den_err err;
    uint32_t i;
    uint32_t budget = DEN_I2C_POLL_LIMIT;

    if ((i2c == NULL) || (data == NULL) || (len == 0u)) {
        return DEN_ERR_ARGUMENT;
    }
    if (i2c->initialised == 0u) {
        return DEN_ERR_STATE;
    }
    if (i2c->bus > 1u) {
        return DEN_ERR_ARGUMENT;
    }

    /* Previous transactions disable the clock in i2c_shutdown(); re-ungate
     * before touching controller registers. */
    err = den_clock_enable(i2c_gate(i2c));
    if (err != DEN_OK) {
        return err;
    }

    err = i2c_start(i2c, slave, 0u, &budget);
    if (err == DEN_OK) {
        err = i2c_put(i2c, sub, &budget);
    }
    for (i = 0u; (i < len) && (err == DEN_OK); i++) {
        err = i2c_put(i2c, data[i], &budget);
    }

    {
        den_err stop = i2c_stop(i2c, &budget);
        if (err == DEN_OK) {
            err = stop;
        }
    }
    i2c_shutdown(i2c, &budget);

    if (err == DEN_OK) {
        i2c->transfers++;
    }
    else if (err == DEN_ERR_TIMEOUT) {
        i2c->timeouts++;
    }
    return err;
}

den_err den_i2c_read(den_i2c *i2c, uint8_t slave, uint8_t sub,
                     uint8_t *data, uint32_t len)
{
    den_err err;
    uint32_t i;
    uint32_t budget = DEN_I2C_POLL_LIMIT;

    if ((i2c == NULL) || (data == NULL) || (len == 0u)) {
        return DEN_ERR_ARGUMENT;
    }
    if (i2c->initialised == 0u) {
        return DEN_ERR_STATE;
    }
    if (i2c->bus > 1u) {
        return DEN_ERR_ARGUMENT;
    }

    /* Previous transactions disable the clock in i2c_shutdown(); re-ungate
     * before touching controller registers. */
    err = den_clock_enable(i2c_gate(i2c));
    if (err != DEN_OK) {
        return err;
    }

    /* The sub-address is a write with no data, then a repeated start for the
     * read. The donor splits it the same way. */
    err = i2c_start(i2c, slave, 0u, &budget);
    if (err == DEN_OK) {
        err = i2c_put(i2c, sub, &budget);
    }
    if (err == DEN_OK) {
        err = i2c_stop(i2c, &budget);
    }
    if (err == DEN_OK) {
        err = i2c_start(i2c, slave, 1u, &budget);
    }
    for (i = 0u; (i < len) && (err == DEN_OK); i++) {
        err = i2c_get(i2c, &data[i], (uint8_t)((i + 1u == len) ? 1u : 0u),
                      &budget);
    }

    /* The STOP is written whatever happened above, exactly as the write path
     * does: a transaction that opened must close on the bus, because a
     * controller left mid-transfer holds the line and the next caller
     * inherits it. The first failure is the one reported — the stop is
     * cleanup, and a stop that also failed does not rewrite the reason the
     * read failed. */
    {
        den_err stop = i2c_stop(i2c, &budget);

        if (err == DEN_OK) {
            err = stop;
        }
    }
    i2c_shutdown(i2c, &budget);

    if (err == DEN_OK) {
        i2c->transfers++;
    }
    else if (err == DEN_ERR_TIMEOUT) {
        i2c->timeouts++;
    }
    return err;
}
