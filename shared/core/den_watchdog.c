/* den_watchdog.c — the counters and the ring. There is no reset path here, and
 * that absence is the design (§12.11): the watchdog reports.
 */
#include "den_watchdog.h"

static void tally_name(den_watchdog *watchdog, const char *name)
{
    uint8_t i;

    if (name == 0)
    {
        return;
    }
    /* Participants are identified by their own string literal, so this is a
     * pointer comparison and needs no string library (§12.18). */
    for (i = 0u; i < watchdog->name_count; i++)
    {
        if (watchdog->names[i].name == name)
        {
            watchdog->names[i].slips++;
            return;
        }
    }
    if (watchdog->name_count < DEN_WATCHDOG_NAMES)
    {
        watchdog->names[watchdog->name_count].name = name;
        watchdog->names[watchdog->name_count].slips = 1u;
        watchdog->name_count++;
    }
}

static void record(den_watchdog *watchdog, const den_watchdog_report *report)
{
    const uint32_t slot = watchdog->total % DEN_WATCHDOG_SLIPS;

    watchdog->slips[slot] = *report;
    watchdog->total++;
    if (report->kind == DEN_WATCHDOG_SLICE)
    {
        watchdog->slice_slips++;
        tally_name(watchdog, report->participant);
    }
    else
    {
        watchdog->pass_slips++;
    }
    if (watchdog->on_slip != 0)
    {
        watchdog->on_slip(report);
    }
}

void den_watchdog_init(den_watchdog *watchdog, den_watchdog_report_fn on_slip)
{
    uint32_t i;

    if (watchdog == 0)
    {
        return;
    }
    watchdog->on_slip = on_slip;
    watchdog->total = 0u;
    watchdog->slice_slips = 0u;
    watchdog->pass_slips = 0u;
    watchdog->name_count = 0u;
    for (i = 0u; i < DEN_WATCHDOG_SLIPS; i++)
    {
        watchdog->slips[i].participant = 0;
        watchdog->slips[i].declared_us = 0u;
        watchdog->slips[i].actual_us = 0u;
        watchdog->slips[i].pass = 0u;
        watchdog->slips[i].kind = 0u;
    }
    for (i = 0u; i < DEN_WATCHDOG_NAMES; i++)
    {
        watchdog->names[i].name = 0;
        watchdog->names[i].slips = 0u;
    }
}

void den_watchdog_slice(den_watchdog *watchdog, const char *participant,
                        uint32_t declared_us, uint32_t actual_us, uint32_t pass)
{
    den_watchdog_report report;

    if (watchdog == 0)
    {
        return;
    }
    /* Within the declared bound, nothing happened worth a name. A declaration
     * of zero is not a bound, so it is reported. */
    if ((declared_us != 0u) && (actual_us <= declared_us))
    {
        return;
    }
    report.participant = participant;
    report.declared_us = declared_us;
    report.actual_us = actual_us;
    report.pass = pass;
    report.kind = DEN_WATCHDOG_SLICE;
    record(watchdog, &report);
}

void den_watchdog_pass(den_watchdog *watchdog, uint32_t deadline_us,
                       uint32_t actual_us, uint32_t pass)
{
    den_watchdog_report report;

    if (watchdog == 0)
    {
        return;
    }
    if ((deadline_us == 0u) || (actual_us <= deadline_us))
    {
        return;
    }
    report.participant = 0;
    report.declared_us = deadline_us;
    report.actual_us = actual_us;
    report.pass = pass;
    report.kind = DEN_WATCHDOG_PASS;
    record(watchdog, &report);
}

uint32_t den_watchdog_total(const den_watchdog *watchdog)
{
    return (watchdog == 0) ? 0u : watchdog->total;
}

uint32_t den_watchdog_slice_slips(const den_watchdog *watchdog)
{
    return (watchdog == 0) ? 0u : watchdog->slice_slips;
}

uint32_t den_watchdog_pass_slips(const den_watchdog *watchdog)
{
    return (watchdog == 0) ? 0u : watchdog->pass_slips;
}

const den_watchdog_report *den_watchdog_slip(const den_watchdog *watchdog,
                                             uint32_t index)
{
    uint32_t slot;

    if (watchdog == 0)
    {
        return 0;
    }
    if ((index >= watchdog->total) || (index >= DEN_WATCHDOG_SLIPS))
    {
        return 0; /* the history is bounded; the counters above are not */
    }
    slot = (watchdog->total - 1u - index) % DEN_WATCHDOG_SLIPS;
    return &watchdog->slips[slot];
}

const char *den_watchdog_worst(const den_watchdog *watchdog)
{
    uint8_t i;
    const char *worst = 0;
    uint32_t most = 0u;

    if (watchdog == 0)
    {
        return 0;
    }
    for (i = 0u; i < watchdog->name_count; i++)
    {
        if (watchdog->names[i].slips > most)
        {
            most = watchdog->names[i].slips;
            worst = watchdog->names[i].name;
        }
    }
    return worst;
}
