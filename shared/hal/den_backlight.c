/* den_backlight.c — three register writes, and the one that waits. */
#include <stdint.h>

#include <stddef.h>

#include "den_backlight.h"

den_err den_backlight_init(den_backlight *backlight, den_pmu *pmu, uint8_t level)
{
    den_err err;

    if ((backlight == NULL) || (pmu == NULL) || (pmu->initialised == 0u)) {
        return DEN_ERR_ARGUMENT;
    }
    /* LEDOUT is six bits (0x00..0x3F), and the register is not a brightness
     * that saturates at its top: a value above 0x3F is a caller bug, and the
     * one this project has seen is 0x80 putting the strings out. Refuse it
     * here so the mistake cannot reach the bus and read as dead hardware. */
    if (level > (uint8_t)DEN_BACKLIGHT_LEVEL_MAX) {
        return DEN_ERR_ARGUMENT;
    }

    backlight->pmu = pmu;
    backlight->level = level;
    backlight->on = 0u;
    backlight->initialised = 0u;
    backlight->edges = 0u;

    err = den_pmu_write(pmu, DEN_PMU_REG_LEDCTL, DEN_BACKLIGHT_LEDCTL_VALUE);
    if (err == DEN_OK) {
        err = den_pmu_write(pmu, DEN_PMU_REG_DIMSTEP,
                            DEN_BACKLIGHT_DIMSTEP_VALUE);
    }
    if (err == DEN_OK) {
        err = den_pmu_write(pmu, DEN_PMU_REG_BRIGHTNESS, level);
    }
    if (err == DEN_OK) {
        /* The one departure from the donor, and it is the whole point of this
         * file: init leaves the light off (§10.7). */
        err = den_pmu_write(pmu, DEN_PMU_REG_LIGHT_ON, 0u);
    }
    if (err != DEN_OK) {
        return err;
    }

    backlight->initialised = 1u;
    return DEN_OK;
}

den_err den_backlight_attach(den_backlight *backlight, den_pmu *pmu,
                             uint8_t level)
{
    if ((backlight == NULL) || (pmu == NULL) || (pmu->initialised == 0u)) {
        return DEN_ERR_ARGUMENT;
    }
    if (level > (uint8_t)DEN_BACKLIGHT_LEVEL_MAX) {
        return DEN_ERR_ARGUMENT;
    }

    /* No writes at all: the PMU's LEDOUT and LEDENA are the bootloader's, and
     * touching either would be the flash the handoff exists to avoid. */
    backlight->pmu = pmu;
    backlight->level = level;
    backlight->on = 1u;
    backlight->initialised = 1u;
    backlight->edges = 0u;
    return DEN_OK;
}

den_err den_backlight_on(den_backlight *backlight)
{
    den_err err;

    if ((backlight == NULL) || (backlight->initialised == 0u)) {
        return DEN_ERR_STATE;
    }

    err = den_pmu_write(backlight->pmu, DEN_PMU_REG_LIGHT_ON, 1u);
    if (err == DEN_OK) {
        backlight->on = 1u;
        backlight->edges++;
    }
    return err;
}

den_err den_backlight_off(den_backlight *backlight)
{
    den_err err;

    if ((backlight == NULL) || (backlight->initialised == 0u)) {
        return DEN_ERR_STATE;
    }
    if (backlight->on == 0u) {
        return DEN_OK;
    }

    err = den_pmu_write(backlight->pmu, DEN_PMU_REG_LIGHT_ON, 0u);
    if (err == DEN_OK) {
        backlight->on = 0u;
        backlight->edges++;
    }
    return err;
}

den_err den_backlight_level(den_backlight *backlight, uint8_t level)
{
    den_err err;

    if ((backlight == NULL) || (backlight->initialised == 0u)) {
        return DEN_ERR_STATE;
    }
    if (level > (uint8_t)DEN_BACKLIGHT_LEVEL_MAX) {
        return DEN_ERR_ARGUMENT;
    }

    err = den_pmu_write(backlight->pmu, DEN_PMU_REG_BRIGHTNESS, level);
    if (err == DEN_OK) {
        backlight->level = level;
    }
    return err;
}
