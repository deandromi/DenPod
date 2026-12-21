/* den_boot_refuse.c — see den_boot_refuse.h. */

#include "den_boot_refuse.h"

#include <stddef.h>

#include "den_boot_types.h"

/* Backstop on the sample count inside den_boot_refuse_vbus_settle(). The
 * timeout already bounds the wait when the clock advances; this ceiling
 * bounds it when the clock does not. At one sample per microsecond it
 * allows a full second of real time before refusing to continue, which is
 * far past any settle window this module is called with. */
#define DEN_BOOT_REFUSE_VBUS_MAX_SAMPLES 1000000u

uint8_t den_boot_refuse_is_terminal(uint32_t step, uint32_t detail)
{
    /* Step 4 is the decision; DEN_REFUSE_NO_IMAGE means den_bootstate_choose
     * found no slot that may be tried. The state partition already records
     * the failure, so the next boot reaches the same refusal — a reset only
     * repeats the disk spin-up, the log write and the dwell. */
    return ((step == 4u) && (detail == (uint32_t)DEN_REFUSE_NO_IMAGE))
           ? 1u
           : 0u;
}

uint8_t den_boot_refuse_should_log(uint32_t step, uint32_t detail,
                                    uint32_t last_reason, uint8_t state_loaded)
{
    if (den_boot_refuse_is_terminal(step, detail) == 0u)
    {
        return 1u;
    }
    /* Terminal refusal whose loaded state already records this same reason:
     * the failure is on the record. Appending again would add an identical
     * record on every boot of what used to be a reset loop. */
    if ((state_loaded != 0u)
        && (last_reason == (uint32_t)DEN_REFUSE_NO_IMAGE))
    {
        return 0u;
    }
    return 1u;
}

uint8_t den_boot_refuse_vbus_settle(uint8_t (*vbus_read)(void *),
                                     void *context,
                                     uint32_t (*now_us)(void),
                                     uint32_t settle_us,
                                     uint32_t timeout_us)
{
    uint32_t start;
    uint32_t stable_since = 0u;
    uint32_t samples = 0u;
    uint8_t stable_value = DEN_BOOT_VBUS_UNKNOWN;
    uint8_t have_candidate = 0u;

    if (vbus_read == NULL)
    {
        return DEN_BOOT_VBUS_UNKNOWN;
    }

    if (now_us == NULL)
    {
        /* No clock: one sample, no stability window. A failed read stays
         * unknown — without a clock there is no bounded wait to hide in. */
        return vbus_read(context);
    }

    start = now_us();

    for (;;)
    {
        uint32_t now;
        uint8_t sample;

        if (samples >= DEN_BOOT_REFUSE_VBUS_MAX_SAMPLES)
        {
            return DEN_BOOT_VBUS_UNKNOWN;
        }
        ++samples;

        now = now_us();
        if ((uint32_t)(now - start) >= timeout_us)
        {
            return DEN_BOOT_VBUS_UNKNOWN;
        }

        sample = vbus_read(context);
        if (sample == DEN_BOOT_VBUS_UNKNOWN)
        {
            /* A failed read is not proof of absence. Drop the candidate and
             * keep waiting inside the timeout; a PMU that drops reads during
             * a cable attach must not produce a false stable value. */
            have_candidate = 0u;
            continue;
        }

        if ((have_candidate == 0u) || (sample != stable_value))
        {
            stable_value = sample;
            stable_since = now;
            have_candidate = 1u;
            if (settle_us == 0u)
            {
                return stable_value;
            }
            continue;
        }

        if ((uint32_t)(now - stable_since) >= settle_us)
        {
            return stable_value;
        }
    }
}
