/* den_fake_i2c.c — see den_fake_i2c.h. */
#include <string.h>

#include "den_fake_i2c.h"
#include "den_fake_panel.h"

/* The controller, bus 0. Source: `s5l87xx.h` IIC_BASE 0x3C600000, which is the
 * same address den_i2c.c uses — the model keeps its own copy on purpose, so a
 * wrong address in the driver is a failing test instead of two files agreeing
 * with each other and not with the chip. */
#define R_IIC_BASE 0x3C600000u
#define R_IIC_CON 0x00u
#define R_IIC_STAT 0x04u
#define R_IIC_DS 0x0Cu
#define R_IIC_READY 0x10u
#define R_IIC_STA2 0x20u

#define IIC_STAT_NAK 0x01u
#define IIC_STAT_START 0x20u
#define IIC_MODE_READ 0x80u

#define PMU_ADDRESS 0xE6u
#define CODEC_ADDRESS 0x94u

#define PMU_REG_ADCC1 0x54u
#define PMU_REG_ADCS1 0x55u
#define PMU_REG_ADCS3 0x57u
#define PMU_ADCC1_ADCSTART 0x01u
#define PMU_ADCS3_ADCRDY 0x80u

typedef enum device
{
    DEVICE_NONE = 0,
    DEVICE_PMU,
    DEVICE_CODEC
} device;

typedef enum phase
{
    PHASE_IDLE = 0,
    PHASE_ADDRESS,
    PHASE_WRITE_DATA,
    PHASE_READ_DATA
} phase;

typedef struct fp_i2c_model
{
    uint32_t stat;      /* the value the driver last wrote */
    uint32_t data;      /* IICDS */
    uint32_t con;
    uint32_t stuck;     /* remaining ready-bit reads that report busy */
    uint32_t nack_all;
    uint8_t  hang;      /* once addressed: busy for ever, never acknowledge */

    phase    ph;
    device   dev;       /* which chip answered the address phase */
    uint8_t  data_pending; /* an IICDS byte waiting for its release write */
    uint8_t  data_index;   /* bytes since the address phase: 0 is the register */
    uint8_t  selected;  /* the slave answered the address phase */
    uint8_t  reg;       /* the register the next data byte touches */
    uint8_t  regs[FP_I2C_REGS];
    uint8_t  codec_regs[FP_I2C_REGS];

    uint16_t adc_raw;         /* the next BATSNS conversion */
    uint8_t  adc_never_ready; /* ADCRDY stays clear: the timeout fixture */

    fp_i2c_state st;
} fp_i2c_model;

static fp_i2c_model m;

static int in_block(uint32_t addr)
{
    return (addr >= R_IIC_BASE) && (addr < (R_IIC_BASE + 0x100u));
}

void fp_i2c_reset(void)
{
    memset(&m, 0, sizeof m);
    m.st.addressed = 0u;
}

void fp_i2c_set_nack(uint8_t on)
{
    m.nack_all = (on != 0u) ? 1u : 0u;
}

void fp_i2c_set_stuck(uint32_t polls)
{
    m.stuck = polls;
}

void fp_i2c_set_hang(uint8_t on)
{
    m.hang = (on != 0u) ? 1u : 0u;
}

uint8_t fp_i2c_register(uint8_t reg)
{
    return m.regs[reg];
}

void fp_i2c_set_register(uint8_t reg, uint8_t value)
{
    m.regs[reg] = value;
}

uint8_t fp_i2c_codec_register(uint8_t reg)
{
    return m.codec_regs[reg];
}

void fp_i2c_set_codec_register(uint8_t reg, uint8_t value)
{
    m.codec_regs[reg] = value;
}

void fp_i2c_set_adc(uint16_t raw10)
{
    m.adc_raw = (uint16_t)(raw10 & 0x3FFu);
    /* A new conversion is pending: the previous ready bit is no data. */
    m.regs[PMU_REG_ADCS3] = 0u;
}

void fp_i2c_set_adc_never_ready(uint8_t on)
{
    m.adc_never_ready = (on != 0u) ? 1u : 0u;
}

const fp_i2c_state *fp_i2c_get(void)
{
    return &m.st;
}

/* The PMU's ADC is a state machine with one edge: writing ADCC1 with ADCSTART
 * set makes the next sample ready. The result is latched the way the chip
 * latches it — the high eight bits in ADCS1 and the low two in ADCS3 beside
 * ADCRDY — so the driver's split read is exercised, not bypassed. */
static void pmu_adc_start(void)
{
    if (m.adc_never_ready != 0u)
    {
        m.regs[PMU_REG_ADCS3] = 0u;
        return;
    }
    m.regs[PMU_REG_ADCS1] = (uint8_t)(m.adc_raw >> 2);
    m.regs[PMU_REG_ADCS3] = (uint8_t)(PMU_ADCS3_ADCRDY | (m.adc_raw & 0x03u));
}

/* The address byte: 0xE6 for the PMU and 0x94 for the codec, either one plus
 * its read bit. Anything else is a chip that is not on this board, which is the
 * NAK the driver must report. */
static void address_phase(uint32_t byte)
{
    uint8_t slave = (uint8_t)(byte & 0xFEu);

    m.st.starts++;
    m.st.addressed = 1u;
    m.st.reading = (uint8_t)((byte & 0x01u) != 0u);
    m.selected = 0u;
    m.st.nacked = 0u;
    m.data_index = 0u;
    m.dev = DEVICE_NONE;

    if (m.nack_all == 0u) {
        if (slave == PMU_ADDRESS) {
            m.dev = DEVICE_PMU;
        } else if (slave == CODEC_ADDRESS) {
            m.dev = DEVICE_CODEC;
        }
    }
    if (m.dev != DEVICE_NONE) {
        m.selected = 1u;
        m.ph = (m.st.reading != 0u) ? PHASE_READ_DATA : PHASE_WRITE_DATA;
    } else {
        m.st.nacked = 1u;
        m.ph = PHASE_IDLE;
    }
}

/* A data byte the driver put on the bus. The first one after the address phase
 * is the chip's register number; the rest are values, auto-incremented the way
 * the chip does. */
static void data_write(uint32_t byte)
{
    if (m.selected == 0u) {
        m.st.nacked = 1u;
        return;
    }

    if (m.ph == PHASE_WRITE_DATA) {
        if (m.data_index == 0u) {
            m.reg = (uint8_t)(byte & 0xFFu);
        } else if (m.dev == DEVICE_PMU) {
            m.regs[m.reg] = (uint8_t)(byte & 0xFFu);
            /* Register 0x29 is the light. The panel model judges whether it
             * was allowed to come on, so the cable between the two models is
             * one call and the rule stays in one place. */
            if (m.reg == 0x29u) {
                fp_note_light((uint8_t)(byte & 0xFFu));
            }
            if ((m.reg == PMU_REG_ADCC1)
                && ((byte & PMU_ADCC1_ADCSTART) != 0u)) {
                pmu_adc_start();
            }
            m.reg = (uint8_t)(m.reg + 1u);
            m.st.register_writes++;
        } else {
            m.codec_regs[m.reg] = (uint8_t)(byte & 0xFFu);
            m.reg = (uint8_t)(m.reg + 1u);
            m.st.codec_writes++;
        }
        m.data_index++;
        m.st.bytes++;
    }
}

static uint32_t data_read(void)
{
    uint8_t value = 0u;

    if ((m.selected != 0u) && (m.ph == PHASE_READ_DATA)) {
        if (m.dev == DEVICE_CODEC) {
            value = m.codec_regs[m.reg];
        } else {
            value = m.regs[m.reg];
        }
        m.reg = (uint8_t)(m.reg + 1u);
        m.st.register_reads++;
        m.st.bytes++;
    }
    return (uint32_t)value;
}

uint32_t fp_i2c_read(uint32_t addr)
{
    uint32_t offset = addr - R_IIC_BASE;

    if (!in_block(addr)) {
        return 0u;
    }

    switch (offset) {
        case R_IIC_READY:
            if ((m.hang != 0u) && (m.st.addressed != 0u)) {
                return 1u; /* addressed, and the block never lets go */
            }
            if (m.stuck != 0u) {
                m.stuck--;
                return 1u; /* "still working": the driver must give up */
            }
            return 0u;
        case R_IIC_DS:
            return data_read();
        case R_IIC_STAT:
            if ((m.hang != 0u) && (m.st.addressed != 0u)) {
                return IIC_STAT_START | 0x20u; /* busy, and no NAK to break it */
            }
            /* The byte completes at once, so bus-busy is never reported. The
             * NAK bit is what the driver actually tests, and it is the model's
             * only way of saying "nothing answered". */
            return (m.stat & ~IIC_STAT_START)
                   | ((m.st.nacked != 0u) ? IIC_STAT_NAK : 0u);
        case R_IIC_STA2:
            if ((m.hang != 0u) && (m.st.addressed != 0u)) {
                return 0u; /* no acknowledge-able bits: the inner wait runs */
            }
            return 0x2100u; /* both acknowledge-able bits, ready to clear */
        case R_IIC_CON:
            return m.con;
        default:
            return 0u;
    }
}

void fp_i2c_write(uint32_t addr, uint32_t value)
{
    uint32_t offset = addr - R_IIC_BASE;

    if (!in_block(addr)) {
        return;
    }

    switch (offset) {
        case R_IIC_CON:
            /* The release. The donor's driver hands a byte to the block with
             * IICDS and then writes IICCON back to itself; the byte moves on
             * that second write, not on the IICDS one. A write to IICCON with
             * no byte waiting is a mode change (the ACK bit, or the STOP that
             * i2c_stop writes) and must not fabricate traffic. */
            m.con = value;
            if ((m.data_pending != 0u) && (m.ph == PHASE_WRITE_DATA)) {
                m.data_pending = 0u;
                data_write(m.data);
            }
            break;

        case R_IIC_STAT: {
            /* The donor's flow is an edge, not a level: the driver writes the
             * mode with the start bit clear, then the same value with it set,
             * and the byte goes out on that rise. A level test would also fire
             * on the STOP write, which keeps bit 4. */
            uint32_t rising = ((value & IIC_STAT_START) != 0u)
                              && ((m.stat & IIC_STAT_START) == 0u);
            uint32_t stopping = ((value & IIC_STAT_START) == 0u)
                                && ((m.stat & IIC_STAT_START) != 0u);

            m.stat = value;

            if (rising) {
                /* A start is always an address phase: every transaction in
                 * den_i2c.c begins with one, and a repeated start begins the
                 * read half with one too. */
                m.data_pending = 0u;
                address_phase(m.data);
            }
            if (stopping) {
                m.st.stops++;
                m.ph = PHASE_IDLE;
                m.selected = 0u;
                m.data_index = 0u;
            }
            break;
        }
        case R_IIC_DS:
            m.data = value;
            m.data_pending = 1u;
            break;
        case R_IIC_STA2:
            /* write-clear: nothing to model beyond the read above */
            break;
        default:
            break;
    }
}
