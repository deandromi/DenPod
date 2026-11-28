/* den_watchdog.h — the part of §12.11 that names the culprit.
 *
 * "A watchdog on the yield loop, which reports the part that failed to yield
 * rather than resetting silently." That sentence is the whole contract, and the
 * contract has two halves:
 *
 *   it reports, so the slip survives the pass and can be read afterwards;
 *   it does not reset, so there is no reboot path in this module at all.
 *
 * The honest limit has to be written down, because it is the first thing anyone
 * assumes away. A cooperative scheduler cannot interrupt a participant that
 * never returns: there is no second thread (§12.11) and no timer interrupt that
 * decodes or draws (§1.2, §12.11). What it *can* do is put the participant's
 * declared slice in the participant's own hands as an absolute deadline, and
 * then measure what actually happened and say whose name it happened under. A
 * forgotten yield inside a bounded slice therefore costs one late pass and a
 * named report, not a frozen device; a forgotten yield inside an unbounded loop
 * costs the device, which is why the slice is handed in rather than remembered.
 */
#ifndef DEN_WATCHDOG_H
#define DEN_WATCHDOG_H

#include <stdint.h>

#include "den_time.h"

/* How many slips are kept. The oldest is overwritten; the counters below are
 * never overwritten, so "how often" is answerable even after the history is
 * gone. Eight is a diagnostic decision, not a measured one. */
#define DEN_WATCHDOG_SLIPS 8u

/* How many distinct participant names the tally remembers. One per scheduler
 * slot: a table smaller than DEN_SCHED_MAX_PARTICIPANTS cannot name the tail,
 * so the one-line report would blame an innocent participant. den_sched.c
 * asserts the two bounds agree at compile time. */
#define DEN_WATCHDOG_NAMES 12u

#define DEN_WATCHDOG_SLICE 1u /* a participant used more than it declared */
#define DEN_WATCHDOG_PASS  2u /* the whole pass missed its deadline */

typedef struct
{
    const char *participant; /* NULL for a pass report: no single part to blame */
    uint32_t    declared_us;
    uint32_t    actual_us;
    uint32_t    pass;        /* which pass, counted from 0 by the scheduler */
    uint8_t     kind;
} den_watchdog_report;

/* Called once per slip, on the same stack that found it. It is a report and not
 * a log sink: the design has no writable filesystem on the boot path (§9.4),
 * so a device build counts, remembers and lets the caller decide. */
typedef void (*den_watchdog_report_fn)(const den_watchdog_report *report);

typedef struct
{
    const char *name;
    uint32_t    slips;
} den_watchdog_tally;

typedef struct
{
    den_watchdog_report_fn on_slip;
    den_watchdog_report    slips[DEN_WATCHDOG_SLIPS];
    den_watchdog_tally     names[DEN_WATCHDOG_NAMES];
    uint8_t                name_count;
    uint32_t               total;
    uint32_t               slice_slips;
    uint32_t               pass_slips;
} den_watchdog;

void den_watchdog_init(den_watchdog *watchdog, den_watchdog_report_fn on_slip);

/* A participant returned after spending more than it declared. `declared_us`
 * of zero means "this part declares no bound", which is recorded as a slip of
 * kind SLICE with a zero budget: a participant that will not state its worst
 * case is a finding, not an exemption (§12.10 says the same about memory). */
void den_watchdog_slice(den_watchdog *watchdog, const char *participant,
                        uint32_t declared_us, uint32_t actual_us, uint32_t pass);

/* The pass took longer than its deadline, so §6.7's 33 ms was already broken
 * before anyone asked. Called once per pass, after the last participant. */
void den_watchdog_pass(den_watchdog *watchdog, uint32_t deadline_us,
                       uint32_t actual_us, uint32_t pass);

uint32_t den_watchdog_total(const den_watchdog *watchdog);
uint32_t den_watchdog_slice_slips(const den_watchdog *watchdog);
uint32_t den_watchdog_pass_slips(const den_watchdog *watchdog);

/* index 0 is the most recent slip. Returns NULL past the end of the history. */
const den_watchdog_report *den_watchdog_slip(const den_watchdog *watchdog,
                                             uint32_t index);

/* The name reported most often, for a one-line device report. NULL when there
 * has never been a slip. This is a counter and not a history: it survives a
 * history that has been overwritten. */
const char *den_watchdog_worst(const den_watchdog *watchdog);

#endif /* DEN_WATCHDOG_H */
