/* den_sched.h — §12.11's one thread of control, made mechanical.
 *
 * Cooperative, single-threaded and sliced: each participant runs until it
 * returns, and returns at a boundary it declares. There is no preemption here
 * and there will not be one — the machine has no second thread, no atomics to
 * make two contexts safe (§1.2), and §12.11 makes "one stack of control" a
 * decision rather than an accident.
 *
 * What the scheduler therefore does not do is enforce the slice. It cannot:
 * whoever is running cannot be interrupted by the thing that scheduled it. What
 * it does instead is hand the participant an absolute deadline, measure what the
 * participant actually used, and pass every overrun to the watchdog with the
 * participant's name attached (§12.11). A forgotten yield therefore costs a
 * late pass and a named report, and the report is the mechanism that turns
 * "the device froze" into "the decoder overran by 9 ms on pass 41,204".
 *
 * Order is registration order and it is deliberate, not incidental. §11.13
 * reserves the wheel's slot: the input participant is registered first, so a
 * busy decoder cannot delay the poll that §6.7's 33 ms is measured from.
 */
#ifndef DEN_SCHED_H
#define DEN_SCHED_H

#include <stdint.h>

#include "den_status.h"
#include "den_time.h"
#include "den_watchdog.h"

#define DEN_SCHED_MAX_PARTICIPANTS 12u

/* §6.7: 33 ms from a wheel tick to a changed pixel, as a requirement. */
#define DEN_SCHED_PASS_DEADLINE_US 33000u

typedef struct den_sched_participant den_sched_participant;

/* Returns when it has done its unit of work for this pass. `deadline` is an
 * absolute time: a participant that cannot finish inside it must save its state
 * and return anyway (§11.13's decoder is the model, §12.12's state machines are
 * the same shape). Ignoring it is legal C and a reported fault. */
typedef void (*den_sched_step_fn)(den_sched_participant *self, den_time_t deadline);

/* A participant is embedded as the *first* member of the module's own state
 * struct, and the step function casts the pointer it is given back to that
 * struct. That is the one idiom here that would be a `void *` in most kernels,
 * and §12.19 forbids the `void *`: a pointer to a struct is a pointer to its
 * first member, so the cast is defined by the language rather than by
 * convention (C99 6.7.2.1p13).
 *
 * `slice_us` is what the module declares it will use per pass. Zero is not a
 * declaration: the watchdog records it as a slip with no bound stated.
 */
struct den_sched_participant
{
    const char       *name;
    uint32_t          slice_us;
    den_sched_step_fn step;
};

typedef struct
{
    den_time_t last_us;
    den_time_t max_us;
    uint32_t   passes;
    uint32_t   slips; /* how many of those passes overran the declared slice */
} den_sched_record;

typedef struct
{
    den_sched_participant *parts[DEN_SCHED_MAX_PARTICIPANTS];
    den_sched_record       rec[DEN_SCHED_MAX_PARTICIPANTS];
    den_watchdog          *watchdog; /* may be NULL: a build that only measures */
    uint8_t                count;
    uint32_t               pass_deadline_us;
    uint32_t               passes;
    uint32_t               pass_us;     /* the last pass */
    uint32_t               pass_max_us; /* the worst pass so far */
} den_sched;

/* `watchdog` may be NULL. `pass_deadline_us` of zero disables the pass check,
 * which is what a startup pass with a different budget uses. */
den_status_t den_sched_init(den_sched *sched, den_watchdog *watchdog,
                            uint32_t pass_deadline_us);

/* Returns DEN_ERR_FULL when the table is full and DEN_ERR_INVALID for a
 * participant with no step or no name. A participant with no name cannot be
 * reported, and a participant that cannot be reported is not schedulable. */
den_status_t den_sched_add(den_sched *sched, den_sched_participant *part);

/* One pass: every participant once, in registration order. Cheap enough to call
 * from the firmware's main loop and deterministic enough to unit test. */
void den_sched_pass(den_sched *sched);

uint8_t                     den_sched_count(const den_sched *sched);
uint32_t                    den_sched_passes(const den_sched *sched);
uint32_t                    den_sched_pass_us(const den_sched *sched);
uint32_t                    den_sched_pass_max_us(const den_sched *sched);
const den_sched_record     *den_sched_record_of(const den_sched *sched, uint8_t index);
const char                 *den_sched_name_of(const den_sched *sched, uint8_t index);

#endif /* DEN_SCHED_H */
