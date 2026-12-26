/* DenPod HAL — battery load interlock and SoC reset. */
#ifndef DEN_POWER_H
#define DEN_POWER_H

#include <stdint.h>

/* 3670 mV is the existing 10% point on the board's discharge curve.
 * The chosen recovery margin is 120 mV and three consecutive ADC readings.
 * Callers take recovery readings one second apart. */
#define DEN_POWER_LOW_MV 3670u
#define DEN_POWER_RESUME_MV 3790u
#define DEN_POWER_RECOVERY_SAMPLES 3u

typedef enum den_power_mode
{
    DEN_POWER_RUN,
    DEN_POWER_CHARGE_HOLD,
    DEN_POWER_OFF
} den_power_mode;

typedef enum den_power_supply
{
    DEN_POWER_SUPPLY_UNKNOWN,
    DEN_POWER_SUPPLY_ABSENT,
    DEN_POWER_SUPPLY_PRESENT
} den_power_supply;

typedef struct den_power_guard
{
    den_power_mode mode;
    uint8_t recovery;
} den_power_guard;

/* A zero voltage means an unavailable ADC reading. Use it on a failed
 * conversion or a confirmed detach between conversions. Never infer
 * detach from an I2C failure or count a cached sample toward recovery. */
static inline den_power_mode den_power_guard_sample(den_power_guard *guard,
                                                    uint16_t millivolts,
                                                    den_power_supply supply)
{
    if (guard->mode == DEN_POWER_OFF)
        return DEN_POWER_OFF;
    if (guard->mode == DEN_POWER_RUN)
    {
        if ((millivolts != 0u && millivolts < DEN_POWER_LOW_MV)
            || (millivolts == 0u && supply == DEN_POWER_SUPPLY_PRESENT))
            guard->mode = (supply == DEN_POWER_SUPPLY_ABSENT)
                ? DEN_POWER_OFF : DEN_POWER_CHARGE_HOLD;
    }
    else if (supply == DEN_POWER_SUPPLY_ABSENT)
    {
        /* Until recovery is proven, removing the supply means standby. */
        guard->mode = DEN_POWER_OFF;
    }
    else if (supply == DEN_POWER_SUPPLY_PRESENT
             && millivolts >= DEN_POWER_RESUME_MV)
    {
        if (++guard->recovery == DEN_POWER_RECOVERY_SAMPLES)
        {
            guard->mode = DEN_POWER_RUN;
            guard->recovery = 0u;
        }
    }
    else
    {
        guard->recovery = 0u;
    }
    return guard->mode;
}

/* A plugged-in restart may have just shed a load that pulled the cell
 * below the floor. Require the upper threshold before admitting startup
 * loads, even if the unloaded voltage has already bounced back. */
static inline den_power_mode den_power_guard_start(den_power_guard *guard,
                                                   uint16_t millivolts,
                                                   den_power_supply supply)
{
    if (guard->mode == DEN_POWER_RUN && supply == DEN_POWER_SUPPLY_PRESENT
        && millivolts < DEN_POWER_RESUME_MV)
    {
        guard->mode = DEN_POWER_CHARGE_HOLD;
        return guard->mode;
    }
    return den_power_guard_sample(guard, millivolts, supply);
}

/* Reset the SoC. Never returns: the core restarts at the first stage, which is
 * the only recovery path a first image can offer (§1.5).
 *
 * The write is the donor's: `system_reboot()` stores 0x100000 into WDTCON and
 * spins. Its meaning is undocumented; its use is not — it is what reboots this
 * device every time its firmware asks to.
 */
void den_power_reset(void) __attribute__((noreturn));

#endif /* DEN_POWER_H */
