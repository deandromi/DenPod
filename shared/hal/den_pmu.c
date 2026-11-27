/* den_pmu.c — one I2C address, one byte at a time. */
#include <stdint.h>

#include <stddef.h>

#include "den_pmu.h"

den_err den_pmu_init(den_pmu *pmu)
{
    den_err err;

    if (pmu == NULL) {
        return DEN_ERR_ARGUMENT;
    }

    pmu->initialised = 0u;
    pmu->writes = 0u;
    pmu->reads = 0u;

    err = den_i2c_init(&pmu->i2c, 0u);
    if (err != DEN_OK) {
        return err;
    }

    pmu->initialised = 1u;
    return DEN_OK;
}

den_err den_pmu_write(den_pmu *pmu, uint8_t reg, uint8_t value)
{
    den_err err;

    if (pmu == NULL) {
        return DEN_ERR_ARGUMENT;
    }
    if (pmu->initialised == 0u) {
        return DEN_ERR_STATE;
    }

    err = den_i2c_write(&pmu->i2c, DEN_I2C_PMU_ADDRESS, reg, &value, 1u);
    if (err == DEN_OK) {
        pmu->writes++;
    }
    return err;
}

den_err den_pmu_read(den_pmu *pmu, uint8_t reg, uint8_t *value)
{
    den_err err;

    if ((pmu == NULL) || (value == NULL)) {
        return DEN_ERR_ARGUMENT;
    }
    if (pmu->initialised == 0u) {
        return DEN_ERR_STATE;
    }

    err = den_i2c_read(&pmu->i2c, DEN_I2C_PMU_ADDRESS, reg, value, 1u);
    if (err == DEN_OK) {
        pmu->reads++;
    }
    return err;
}
