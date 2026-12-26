/* den_pmu.c — one I2C address, one byte at a time. */
#include <stdint.h>

#include <stddef.h>

#include "den_pmu.h"

#define DEN_PMU_OOCSTAT 0x12u
#define DEN_PMU_OOCSTAT_EXTON2 0x04u
#define DEN_PMU_MBCS1 0x4Bu
#define DEN_PMU_MBCS1_ADAPTPRES 0x04u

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

den_err den_pmu_read_supplies(den_pmu *pmu, uint8_t *supplies)
{
    /* Same OOCSTAT.EXTON2 and MBCS1.ADAPTPRES as the board's ADC reading. */
    uint8_t usb;
    uint8_t adapter;
    den_err err;

    if (supplies == NULL)
        return DEN_ERR_ARGUMENT;
    err = den_pmu_read(pmu, DEN_PMU_OOCSTAT, &usb);
    if (err == DEN_OK)
        err = den_pmu_read(pmu, DEN_PMU_MBCS1, &adapter);
    if (err == DEN_OK)
        *supplies = (uint8_t)(((usb & DEN_PMU_OOCSTAT_EXTON2) != 0u ? DEN_PMU_SUPPLY_USB : 0u)
                      | ((adapter & DEN_PMU_MBCS1_ADAPTPRES) != 0u ? DEN_PMU_SUPPLY_ADAPTER : 0u));
    return err;
}
