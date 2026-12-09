/* den_sched.c — one pass, one order, one measurement per participant.
 */
#include "den_sched.h"

/* The watchdog's tally must be able to name every participant this scheduler
 * can register (§12.11). A smaller table silently drops the tail, and the
 * report then names an innocent part; the bound is a compile-time agreement,
 * not a comment. C99 has no static_assert, so the typedef is the assert. */
typedef char den_sched_watchdog_names_cover_participants[
    (DEN_WATCHDOG_NAMES >= DEN_SCHED_MAX_PARTICIPANTS) ? 1 : -1];

den_err den_sched_init(den_sched *sched, den_watchdog *watchdog,
                       uint32_t pass_deadline_us)
{
    uint8_t i;

    if (sched == 0)
    {
        return DEN_ERR_ARGUMENT;
    }
    for (i = 0u; i < DEN_SCHED_MAX_PARTICIPANTS; i++)
    {
        sched->parts[i] = 0;
        sched->rec[i].last_us = 0u;
        sched->rec[i].max_us = 0u;
        sched->rec[i].passes = 0u;
        sched->rec[i].slips = 0u;
    }
    sched->watchdog = watchdog;
    sched->count = 0u;
    sched->pass_deadline_us = pass_deadline_us;
    sched->passes = 0u;
    sched->pass_us = 0u;
    sched->pass_max_us = 0u;
    return DEN_OK;
}

den_err den_sched_add(den_sched *sched, den_sched_participant *part)
{
    if ((sched == 0) || (part == 0) || (part->step == 0) || (part->name == 0)
        || (part->slice_us > 0x7FFFFFFFu))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (sched->count >= DEN_SCHED_MAX_PARTICIPANTS)
    {
        return DEN_ERR_FULL;
    }
    sched->parts[sched->count] = part;
    sched->count++;
    return DEN_OK;
}

void den_sched_pass(den_sched *sched)
{
    uint8_t    i;
    den_time_t pass_start;
    den_time_t used;

    if ((sched == 0) || (sched->count == 0u))
    {
        return;
    }

    pass_start = den_time_now();

    for (i = 0u; i < sched->count; i++)
    {
        den_sched_participant *part = sched->parts[i];
        const den_time_t start = den_time_now();
        const den_time_t deadline = den_time_add_us(start, part->slice_us);
        den_sched_record *record = &sched->rec[i];

        part->step(part, deadline);

        used = den_time_since(start);
        record->last_us = used;
        record->max_us = den_time_max_u32(record->max_us, used);
        record->passes++;
        if (used > part->slice_us)
        {
            record->slips++;
        }
        /* The name travels with the number: a report that says "something took
         * 9 ms" is the report §12.11 exists to replace. */
        den_watchdog_slice(sched->watchdog, part->name, part->slice_us, used,
                           sched->passes);
    }

    sched->pass_us = den_time_since(pass_start);
    sched->pass_max_us = den_time_max_u32(sched->pass_max_us, sched->pass_us);
    den_watchdog_pass(sched->watchdog, sched->pass_deadline_us, sched->pass_us,
                      sched->passes);
    sched->passes++;
}

uint8_t den_sched_count(const den_sched *sched)
{
    return (sched == 0) ? 0u : sched->count;
}

uint32_t den_sched_passes(const den_sched *sched)
{
    return (sched == 0) ? 0u : sched->passes;
}

uint32_t den_sched_pass_us(const den_sched *sched)
{
    return (sched == 0) ? 0u : sched->pass_us;
}

uint32_t den_sched_pass_max_us(const den_sched *sched)
{
    return (sched == 0) ? 0u : sched->pass_max_us;
}

const den_sched_record *den_sched_record_of(const den_sched *sched, uint8_t index)
{
    if ((sched == 0) || (index >= sched->count))
    {
        return 0;
    }
    return &sched->rec[index];
}

const char *den_sched_name_of(const den_sched *sched, uint8_t index)
{
    if ((sched == 0) || (index >= sched->count))
    {
        return 0;
    }
    return sched->parts[index]->name;
}
