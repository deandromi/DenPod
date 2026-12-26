/* den_pmu.h — the power-management chip, as a register file reached over I2C.
 *
 * The 6G's PCF5063x uses one I2C address and one-byte registers.
 * The bus controller belongs to den_i2c, and the live supply comparators
 * belong to this chip. Backlight programming lives in den_backlight.c.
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

#define DEN_PMU_SUPPLY_USB 0x01u
#define DEN_PMU_SUPPLY_ADAPTER 0x02u

/* Live PCF50635 supply comparators. A failing read leaves supplies unchanged. */
den_err den_pmu_read_supplies(den_pmu *pmu, uint8_t *supplies);

#endif /* DEN_PMU_H_INCLUDED */
