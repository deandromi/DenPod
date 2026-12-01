/* den_fake_i2c.h — the I2C controller and the PMU behind it, as a model.
 *
 * The bus is modelled at the register level, not at the API level, because the
 * thing worth testing is the driver's sequence: the address phase, the release
 * write to IICCON, the write-clear pair in IICSTA2, and the STOP. A model that
 * answered den_i2c_write() directly would test nothing but the model.
 *
 * On top of that it is a real register file for the PMU, so a test can assert
 * *what* was written (0x2A = 0x05 and not something else) as well as when.
 *
 * Knobs, because a bus that always works tests one branch:
 *
 *   fp_i2c_set_nack()   every byte is refused: there is no chip on the board
 *   fp_i2c_set_stuck()  the ready bit never drops: the controller is hung
 *   fp_i2c_set_hang()   once addressed, the block reports busy for ever and
 *                       never acknowledges; this is the nested-wait fixture,
 *                       and a driver with two budgets never returns from it
 *   fp_i2c_set_adc()    the value the PMU's next BATSNS conversion returns
 *   fp_i2c_set_adc_never_ready()
 *                       ADCRDY stays clear: the ADC's timeout fixture
 *   fp_i2c_reset()      a fresh controller, a fresh PMU and codec, the knobs
 *                       cleared
 *
 * Two chips answer: the PMU at 0xE6 and the codec at 0x94. Each has its own
 * register file, because the point of the model is to check which address a
 * driver wrote, not only what value it wrote.
 */
#ifndef DEN_FAKE_I2C_H_INCLUDED
#define DEN_FAKE_I2C_H_INCLUDED

#include <stdint.h>

#define FP_I2C_REGS 256u

/* The two chips this bus model answers. The PMU is the board's; the codec is
 * the audio path's, at 0x94 in the 8-bit form the S5L8702 puts on the wire
 * (`den_codec.h`). Anything else is a NAK, which is the same refusal a missing
 * chip produces. */
#define FP_I2C_PMU_ADDRESS 0xE6u
#define FP_I2C_CODEC_ADDRESS 0x94u

typedef struct fp_i2c_state
{
    uint32_t starts;
    uint32_t stops;
    uint32_t bytes;      /* bytes clocked in either direction */
    uint32_t register_writes;
    uint32_t register_reads;
    uint32_t codec_writes; /* the codec's register file, written */
    uint8_t  addressed;  /* the address phase happened */
    uint8_t  reading;
    uint8_t  nacked;
} fp_i2c_state;

void fp_i2c_reset(void);

/* The controller. */
uint32_t fp_i2c_read(uint32_t addr);
void fp_i2c_write(uint32_t addr, uint32_t value);

/* The chips behind it. */
uint8_t fp_i2c_register(uint8_t reg);
void fp_i2c_set_register(uint8_t reg, uint8_t value);
uint8_t fp_i2c_codec_register(uint8_t reg);
void fp_i2c_set_codec_register(uint8_t reg, uint8_t value);

/* The PMU's ADC. `raw10` is the 10-bit conversion the next ADCSTART returns;
 * `never_ready` makes ADCRDY stay clear, which is the fixture for the bounded
 * wait's timeout. */
void fp_i2c_set_adc(uint16_t raw10);
void fp_i2c_set_adc_never_ready(uint8_t on);

/* Fault injection. */
void fp_i2c_set_nack(uint8_t on);
void fp_i2c_set_stuck(uint32_t polls);
void fp_i2c_set_hang(uint8_t on);

const fp_i2c_state *fp_i2c_get(void);

#endif /* DEN_FAKE_I2C_H_INCLUDED */
