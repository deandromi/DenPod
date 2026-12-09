/* den_startup.c — the group barrier and the per-step limits.
 */
#include "den_startup.h"

static void fail(den_startup *startup, uint8_t index)
{
    const uint8_t on_expiry = startup->steps[index]->on_expiry;

    startup->failed[index] = 1u;
    if (startup->failed_index == 0xFFu)
    {
        startup->failed_index = index;
    }
    if (on_expiry == DEN_START_DEGRADE)
    {
        /* §10.9: an index that will not open is not a refusal. The music is
         * still there, and §8.9's safe mode is what this condition is for. */
        startup->degraded = 1u;
        return;
    }
    startup->outcome = DEN_START_REFUSED;
}

den_err den_startup_init(den_startup *startup)
{
    uint8_t i;

    if (startup == 0)
    {
        return DEN_ERR_ARGUMENT;
    }
    for (i = 0u; i < DEN_STARTUP_MAX_STEPS; i++)
    {
        startup->steps[i] = 0;
        startup->begun[i] = 0u;
        startup->started[i] = 0u;
        startup->done[i] = 0u;
        startup->failed[i] = 0u;
    }
    startup->count = 0u;
    startup->group = 0u;
    startup->outcome = DEN_START_RUNNING;
    startup->failed_index = 0xFFu;
    startup->degraded = 0u;
    startup->polls = 0u;
    return DEN_OK;
}

den_err den_startup_add(den_startup *startup, den_startup_step *step)
{
    if ((startup == 0) || (step == 0) || (step->step == 0) || (step->name == 0))
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((step->timeout_us == 0u) || (step->timeout_us > 0x7FFFFFFFu))
    {
        /* §10.9 gives every step that waits on hardware a limit. A zero limit
         * states no bound, and >= 2^31 us breaks wrap-around comparison. */
        return DEN_ERR_ARGUMENT;
    }
    if (startup->polls != 0u)
    {
        return DEN_ERR_STATE;
    }
    if (step->group >= DEN_STARTUP_MAX_GROUPS)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (startup->count >= DEN_STARTUP_MAX_STEPS)
    {
        return DEN_ERR_FULL;
    }
    if ((startup->count != 0u)
        && (step->group < startup->steps[startup->count - 1u]->group))
    {
        return DEN_ERR_ARGUMENT; /* the table would describe a different order */
    }
    startup->steps[startup->count] = step;
    startup->count++;
    return DEN_OK;
}

static int group_resolved(const den_startup *startup)
{
    uint8_t i;

    for (i = 0u; i < startup->count; i++)
    {
        if (startup->steps[i]->group != startup->group)
        {
            continue;
        }
        if ((startup->done[i] == 0u) && (startup->failed[i] == 0u))
        {
            return 0;
        }
    }
    return 1;
}

static void clear_for_next_group(den_startup *startup)
{
    uint8_t i;

    for (i = 0u; i < startup->count; i++)
    {
        if (startup->steps[i]->group > startup->group)
        {
            startup->group = startup->steps[i]->group;
            return;
        }
    }
}

den_err den_startup_poll(den_startup *startup, den_time_t now)
{
    uint8_t i;

    if ((startup == 0) || (startup->count == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (startup->outcome == DEN_START_REFUSED)
    {
        return DEN_ERR_TIMEOUT;
    }
    if (startup->outcome != DEN_START_RUNNING)
    {
        return DEN_OK;
    }

    startup->polls++;

    for (i = 0u; i < startup->count; i++)
    {
        den_startup_step *step = startup->steps[i];
        den_time_t deadline;
        den_time_t clock_before;
        den_err status;

        if (step->group != startup->group)
        {
            continue;
        }
        if ((startup->done[i] != 0u) || (startup->failed[i] != 0u))
        {
            continue;
        }
        if (startup->begun[i] == 0u)
        {
            startup->begun[i] = 1u;
            /* A fake clock may legitimately start at zero, so "not begun" is
             * its own flag rather than a zero timestamp. */
            startup->started[i] = now;
        }
        deadline = den_time_add_us(startup->started[i], step->timeout_us);

        /* The limit is checked before the call as well as after it: a step that
         * is still busy long past its limit has already overrun, and calling it
         * one more time would only spend more of the same budget. */
        if ((step->timeout_us != 0u) && (den_time_reached(now, deadline) != 0))
        {
            fail(startup, i);
            continue;
        }

        clock_before = den_time_now();
        status = step->step(step, deadline);
        now = den_time_add_us(now, den_time_now() - clock_before);
        if (status == DEN_OK)
        {
            /* The header promises the limit is checked on the way out as well
             * as in: a step that blocked past its deadline and then returned
             * success has still overrun, and recording it done would turn the
             * limit into a suggestion. */
            if ((step->timeout_us != 0u)
                && (den_time_reached(now, deadline) != 0))
            {
                fail(startup, i);
            }
            else
            {
                startup->done[i] = 1u;
            }
        }
        else if (status != DEN_ERR_BUSY)
        {
            fail(startup, i);
        }
        if (startup->outcome == DEN_START_REFUSED)
        {
            return DEN_ERR_TIMEOUT;
        }
    }

    /* A refusal found by the pre-call check has to stop the sequence here: the
     * group may now look resolved precisely because the failing step was marked
     * failed, and finishing with DEN_START_OK would quietly turn a refusal into
     * a success. The suite caught exactly that. */
    if (startup->outcome == DEN_START_REFUSED)
    {
        return DEN_ERR_TIMEOUT;
    }

    if (group_resolved(startup) == 0)
    {
        return DEN_ERR_BUSY;
    }
    clear_for_next_group(startup);
    if (group_resolved(startup) == 0)
    {
        return DEN_ERR_BUSY;
    }

    startup->outcome = (startup->degraded != 0u) ? DEN_START_DEGRADED : DEN_START_OK;
    return DEN_OK;
}

uint8_t den_startup_outcome(const den_startup *startup)
{
    return (startup == 0) ? DEN_START_RUNNING : startup->outcome;
}

int den_startup_finished(const den_startup *startup)
{
    if (startup == 0)
    {
        return 0;
    }
    return ((startup->outcome == DEN_START_OK)
            || (startup->outcome == DEN_START_REFUSED)
            || (startup->outcome == DEN_START_DEGRADED)) ? 1 : 0;
}

uint32_t den_startup_polls(const den_startup *startup)
{
    return (startup == 0) ? 0u : startup->polls;
}

const char *den_startup_failed_step(const den_startup *startup)
{
    if ((startup == 0) || (startup->failed_index >= startup->count))
    {
        return 0;
    }
    return startup->steps[startup->failed_index]->name;
}
