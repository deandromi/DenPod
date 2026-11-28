/* den_startup.h — §10.8's order and §10.9's limits, as an engine.
 *
 * The order is not a suggestion about efficiency; it is a dependency chain, and
 * two of its rules are load-bearing:
 *
 *   ATA and the panel come up together, because they wait on different hardware
 *   and neither waits on the other. That is a group of steps in flight at once.
 *
 *   The index opens only after the panel has a picture, because a screen that
 *   waits for a disk is worse than a disk that waits for a screen. That is the
 *   group barrier: the panel is in an earlier group than the index.
 *
 * Steps in one group are advanced in registration order on every poll, so a
 * slow step in group 0 does not stop its neighbour in group 0 from progressing —
 * which is what "come up together" has to mean when there is one thread of
 * control (§12.11).
 *
 * §10.9 gives every step that waits on hardware a limit, and reaching it is a
 * refusal rather than a longer wait. Two of those limits are not refusals: an
 * index that will not open degrades the device instead of stopping it, because
 * the music is still there (§8.9). That difference is the `on_expiry` field,
 * and it is the only place a step's failure is allowed to be survivable.
 *
 * What this engine cannot do is catch a step that never returns. There is one
 * thread; a hanging step is the watchdog's business (§12.11), and the timeout
 * here is checked on the way in and on the way out, not during.
 */
#ifndef DEN_STARTUP_H
#define DEN_STARTUP_H

#include <stdint.h>

#include "den_err.h"
#include "den_time.h"

#define DEN_STARTUP_MAX_STEPS  8u
#define DEN_STARTUP_MAX_GROUPS 4u

/* What a failed or expired step costs. */
#define DEN_START_REFUSE  0u /* stop: the device cannot be what it promised */
#define DEN_START_DEGRADE 1u /* continue: something is missing, the device is not */

/* Where the whole sequence is. */
#define DEN_START_RUNNING  0u
#define DEN_START_OK       1u
#define DEN_START_REFUSED  2u
#define DEN_START_DEGRADED 3u

typedef struct den_startup_step den_startup_step;

/* One step of §10.8. Returns DEN_OK when it has finished, DEN_ERR_BUSY while it has
 * work left (§12.12: a state machine that has not completed is not an error),
 * or any other status to fail immediately. `deadline` is the step's own limit
 * as an absolute time, so a step that needs several polls can stop itself
 * before the engine has to. */
typedef den_err (*den_startup_step_fn)(den_startup_step *self, den_time_t deadline);

struct den_startup_step
{
    const char         *name;
    uint32_t            timeout_us; /* §10.9's limit for this step */
    den_startup_step_fn step;
    uint8_t             group;      /* equal groups may be in flight together */
    uint8_t             on_expiry;  /* DEN_START_REFUSE or DEN_START_DEGRADE */
};

typedef struct
{
    den_startup_step *steps[DEN_STARTUP_MAX_STEPS];
    den_time_t        started[DEN_STARTUP_MAX_STEPS];
    uint8_t           begun[DEN_STARTUP_MAX_STEPS];
    uint8_t           done[DEN_STARTUP_MAX_STEPS];
    uint8_t           failed[DEN_STARTUP_MAX_STEPS];
    uint8_t           count;
    uint8_t           group;    /* the group currently in flight */
    uint8_t           outcome;
    uint8_t           failed_index; /* the first step that failed, for the report */
    uint8_t           degraded;
    uint32_t          polls;
} den_startup;

den_err den_startup_init(den_startup *startup);

/* Steps must be added in non-decreasing group order, and a group number must be
 * below DEN_STARTUP_MAX_GROUPS. Adding a step to an earlier group after a later
 * one is DEN_ERR_ARGUMENT: the order is the design, so it is checked rather than
 * agreed (§12.2's rule for the layer allow-list, applied here).
 *
 * Returns DEN_ERR_FULL when the table is full and DEN_ERR_ARGUMENT for a step
 * with no name, no step function, no timeout, or a group that goes backwards.
 * A zero timeout is refused because §10.9 gives every waiting step a limit, and
 * a step that states no bound is a step whose overrun cannot be judged. */
den_err den_startup_add(den_startup *startup, den_startup_step *step);

/* Advances every step of the current group that is still running. Returns
 * DEN_ERR_BUSY while it is running (which is not an error), DEN_OK when it has
 * finished — including a degrade, because a degrade is a finished sequence, not
 * a failed one — and DEN_ERR_TIMEOUT for a refusal. The caller reads
 * den_startup_outcome() to tell OK from DEGRADED. */
den_err den_startup_poll(den_startup *startup, den_time_t now);

uint8_t     den_startup_outcome(const den_startup *startup);
int         den_startup_finished(const den_startup *startup);
uint32_t    den_startup_polls(const den_startup *startup);
const char *den_startup_failed_step(const den_startup *startup);

#endif /* DEN_STARTUP_H */
