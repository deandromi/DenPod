/* den_pmu.h — the power-management chip, as a register file reached over I2C.
 *
 * The 6G's PMU is a PCF5063x: one I2C address, one-byte registers, and the two
 * things this project asks of it now (the backlight and, later, the supplies).
 * It is a separate module from den_i2c because it is a separate part: the bus
 * belongs to the SoC, the register meanings belong to the chip, and a second
 * board with the same PMU keeps this file while a board with a different one
 * replaces it (§12.3).
 *
 * Nothing here interprets a register. The meanings are the backlight's, in
 * den_backlight.c, next to the comment that says where each value came from.
 */
#ifndef DEN_PMU_H_INCLUDED
#define DEN_PMU_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_i2c.h"

typedef struct den_pmu
{
    den_i2c i2c;
    uint8_t initialised;
    uint32_t writes;
    uint32_t reads;
} den_pmu;

/* Bind the chip to the bus. The PMU's own registers are untouched: a write to
 * an unknown register of a power chip is how a device loses a rail. */
den_err den_pmu_init(den_pmu *pmu);

/* Write one register. Returns what den_i2c_write returns, which is
 * DEN_ERR_UNSUPPORTED when the chip does not acknowledge. */
den_err den_pmu_write(den_pmu *pmu, uint8_t reg, uint8_t value);

/* Read one register. Used for read-modify-write of registers that share bits
 * with another owner, so that this project never writes a value it invented
 * over bits somebody else set. */
den_err den_pmu_read(den_pmu *pmu, uint8_t reg, uint8_t *value);

#endif /* DEN_PMU_H_INCLUDED */
