/* den_measure_loop.c — the numbers, on a host, with the command that produces them.
 *
 * §14.10: "measured by a named counter compiled into a debug build, never
 * estimated, and the number appears next to the promise that depends on it."
 * This is that build. It answers three questions and refuses to answer a fourth.
 *
 *   the poll interval — how often §1.2's single poll actually happens;
 *   the worst tick-to-pixel latency — §6.7's 33 ms, under two loads;
 *   the longest slice against its declaration — whether the slices hold.
 *
 * The fourth question is the one it refuses: what the device does. These numbers
 * are `tested` (§14.5) — a Mac against the fake HAL — and a host kernel
 * deschedules this process whenever it likes, so a host maximum is an upper bound
 * polluted by something that has nothing to do with the scheduler. That pollution
 * is printed as well: how many slices and how many passes overran for reasons the
 * scheduler did not cause.
 *
 * The model is deliberately unkind. The wheel turns *after* the poll that would
 * have seen it, from a participant registered behind the input one, so the tick
 * waits for everything that is left in the pass. A tick that arrives just before
 * a poll is the easy case and proves nothing; this is the hard one.
 *
 * Run: make -f mk/hal.mk measure
 */
#include <stdio.h>

#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_sched.h"
#include "den_time.h"
#include "den_watchdog.h"
#include "den_wheel.h"
#include "den_wheel_bar.h"

#define CANVAS_W 320u
#define CANVAS_H 240u
#define BUCKETS  41u /* one bucket per millisecond up to 40, then an overflow */

typedef struct
{
    den_sched_participant part;
    uint32_t              spend_us;
} busy_part;

/* The wheel model: a hardware event that arrives on its own schedule and is
 * noticed by the next poll. One quarter of a detent per pass, and a detent is
 * stamped on the pass where its fourth quarter lands. */
typedef struct
{
    den_sched_participant part;
    uint32_t              quarter_us;
    uint32_t              detents;
    uint32_t              stamped_us;
} turn_part;

typedef struct
{
    den_sched_participant part;
    den_wheel             wheel;
    den_wheel_bar         bar;
    uint32_t              polls;
    uint32_t              last_poll_us;
    uint32_t              min_interval_us;
    uint32_t              max_interval_us;
    uint64_t              interval_sum_us;
    uint32_t              worst_tick_to_pixel_us;
    uint32_t              buckets[BUCKETS];
    uint32_t              overflow;
    uint32_t              over_deadline;
    uint32_t              ticks;
} input_part;

static uint16_t     s_canvas[CANVAS_W * CANVAS_H];
static den_watchdog s_watchdog;
static den_sched    s_sched;
static input_part   s_input;
static turn_part    s_turn;
static busy_part    s_busy[3];
static uint32_t     s_pending_tick_us;

typedef struct
{
    uint32_t min_interval_us;
    uint32_t mean_interval_us;
    uint32_t max_interval_us;
    uint32_t p50_us;
    uint32_t p99_us;
    uint32_t worst_us;
    uint32_t worst_slice_us;
    const char *worst_slice_name;
    uint32_t pass_us;
    uint32_t pass_max_us;
    uint32_t ticks;
    uint32_t detents;
    uint32_t slice_slips;
    uint32_t pass_slips;
    uint32_t over_deadline;
    uint32_t declared_us;
} result;

static void busy_step(den_sched_participant *self, den_time_t deadline)
{
    busy_part *part = (busy_part *)self;
    const den_time_t start = den_time_now();

    while (den_time_since(start) < part->spend_us)
    {
        /* spin, as a fixed-point inner loop would */
    }
    (void)deadline;
}

static void turn_step(den_sched_participant *self, den_time_t deadline)
{
    turn_part *turn = (turn_part *)self;

    /* The event happens here, after the input participant has already looked at
     * the wheel in this pass. That is the whole point of this participant. */
    den_fake_wheel_quarter(+1);
    turn->quarter_us++;
    if (turn->quarter_us == 4u)
    {
        turn->quarter_us = 0u;
        turn->detents++;
        turn->stamped_us = den_time_now();
        s_pending_tick_us = turn->stamped_us;
    }
    (void)deadline;
}

static void note_latency(input_part *in, uint32_t latency)
{
    if (latency > in->worst_tick_to_pixel_us)
    {
        in->worst_tick_to_pixel_us = latency;
    }
    if (latency >= DEN_SCHED_PASS_DEADLINE_US)
    {
        in->over_deadline++;
    }
    if ((latency / 1000u) < (BUCKETS - 1u))
    {
        in->buckets[latency / 1000u]++;
    }
    else
    {
        in->overflow++;
    }
}

static void input_step(den_sched_participant *self, den_time_t deadline)
{
    input_part *in = (input_part *)self;
    const den_time_t poll_start = den_time_now();
    den_wheel_event event;

    if (in->polls != 0u)
    {
        const uint32_t interval = den_time_since(in->last_poll_us);

        if (interval < in->min_interval_us)
        {
            in->min_interval_us = interval;
        }
        if (interval > in->max_interval_us)
        {
            in->max_interval_us = interval;
        }
        in->interval_sum_us += interval;
    }
    in->last_poll_us = poll_start;
    in->polls++;

    if (den_wheel_poll(&in->wheel, &event) != DEN_OK)
    {
        return;
    }
    if (event.turns != 0)
    {
        /* The pixel is written here and the clock is read immediately after
         * it, inside the pass: the participants behind the wheel cannot be
         * blamed for latency they did not cause. */
        (void)den_wheel_bar_update(&in->bar, event.delta);
        in->ticks = (uint32_t)((int32_t)in->ticks + (int32_t)event.turns);
        if (s_pending_tick_us != 0u)
        {
            note_latency(in, den_time_since(s_pending_tick_us));
            s_pending_tick_us = 0u;
        }
    }
    (void)deadline;
}

static uint32_t percentile(const input_part *in, uint32_t permille)
{
    uint32_t total = 0u;
    uint32_t want;
    uint32_t running = 0u;
    uint32_t i;

    for (i = 0u; i < BUCKETS; i++)
    {
        total += in->buckets[i];
    }
    total += in->overflow;
    if (total == 0u)
    {
        return 0u;
    }
    want = (total * permille) / 1000u;
    for (i = 0u; i < BUCKETS; i++)
    {
        running += in->buckets[i];
        if (running > want)
        {
            return i * 1000u;
        }
    }
    return (BUCKETS - 1u) * 1000u;
}

/* One scenario: an empty canvas, a fresh watchdog, a fresh pass, and a load
 * split across three participants that spend exactly what they declare. */
static result run(const char *name, uint32_t passes, uint32_t slice_us)
{
    result out;
    uint32_t pass;
    uint32_t i;
    static const char *const k_names[3] = { "decoder", "index", "state" };

    (void)name;
    for (i = 0u; i < (CANVAS_W * CANVAS_H); i++)
    {
        s_canvas[i] = 0u;
    }
    den_fake_wheel_reset();
    den_watchdog_init(&s_watchdog, 0);
    s_pending_tick_us = 0u;

    (void)den_time_init(den_fake_time_real_read);
    (void)den_wheel_init(&s_input.wheel, den_fake_wheel_read);
    (void)den_wheel_bar_init(&s_input.bar, s_canvas, CANVAS_W, CANVAS_H,
                             CANVAS_W, 0xFFFFu, 0x0000u);
    s_input.part.name = "input";
    s_input.part.slice_us = 2000u;
    s_input.part.step = input_step;
    s_input.polls = 0u;
    s_input.last_poll_us = 0u;
    s_input.min_interval_us = 0xFFFFFFFFu;
    s_input.max_interval_us = 0u;
    s_input.interval_sum_us = 0u;
    s_input.worst_tick_to_pixel_us = 0u;
    s_input.overflow = 0u;
    s_input.over_deadline = 0u;
    s_input.ticks = 0u;
    for (i = 0u; i < BUCKETS; i++)
    {
        s_input.buckets[i] = 0u;
    }

    s_turn.part.name = "wheel-model";
    s_turn.part.slice_us = 100u;
    s_turn.part.step = turn_step;
    s_turn.quarter_us = 0u;
    s_turn.detents = 0u;
    s_turn.stamped_us = 0u;

    (void)den_sched_init(&s_sched, &s_watchdog, DEN_SCHED_PASS_DEADLINE_US);
    (void)den_sched_add(&s_sched, &s_input.part); /* §11.13's reserved slot */
    (void)den_sched_add(&s_sched, &s_turn.part);

    for (i = 0u; i < 3u; i++)
    {
        s_busy[i].part.name = k_names[i];
        s_busy[i].part.slice_us = slice_us;
        s_busy[i].part.step = busy_step;
        s_busy[i].spend_us = slice_us;
        (void)den_sched_add(&s_sched, &s_busy[i].part);
    }

    for (pass = 0u; pass < passes; pass++)
    {
        den_sched_pass(&s_sched);
    }

    out.min_interval_us = s_input.min_interval_us;
    out.mean_interval_us =
        (uint32_t)(s_input.interval_sum_us / ((s_input.polls == 0u) ? 1u : (s_input.polls - 1u)));
    out.max_interval_us = s_input.max_interval_us;
    out.p50_us = percentile(&s_input, 500u);
    out.p99_us = percentile(&s_input, 990u);
    out.worst_us = s_input.worst_tick_to_pixel_us;
    out.worst_slice_us = 0u;
    out.worst_slice_name = "none";
    for (i = 0u; i < den_sched_count(&s_sched); i++)
    {
        const den_sched_record *record = den_sched_record_of(&s_sched, (uint8_t)i);

        if (record->max_us > out.worst_slice_us)
        {
            out.worst_slice_us = record->max_us;
            out.worst_slice_name = den_sched_name_of(&s_sched, (uint8_t)i);
        }
    }
    out.pass_us = den_sched_pass_us(&s_sched);
    out.pass_max_us = den_sched_pass_max_us(&s_sched);
    out.ticks = s_input.ticks;
    out.detents = s_turn.detents;
    out.slice_slips = den_watchdog_slice_slips(&s_watchdog);
    out.pass_slips = den_watchdog_pass_slips(&s_watchdog);
    out.over_deadline = s_input.over_deadline;
    out.declared_us = s_input.part.slice_us + (3u * slice_us) + 100u;
    return out;
}

int main(void)
{
    /* The heavy load leaves a third of §6.7's deadline for the pass's own
     * overhead and for the input participant's slice, which is what a declared
     * budget has to do: a load that exactly fills the deadline has no margin and
     * therefore no promise. */
    const result light = run("light", 800u, 1500u);
    const result heavy = run("heavy", 400u, 6000u);

    printf("DenPod main loop — host measurement against the fake HAL\n\n");
    printf("%-18s %10s %10s\n", "declared per pass", "light", "heavy");
    printf("%-18s %10u %10u us\n", "load", (unsigned)light.declared_us,
           (unsigned)heavy.declared_us);
    printf("%-18s %10u %10u us\n", "poll min", (unsigned)light.min_interval_us,
           (unsigned)heavy.min_interval_us);
    printf("%-18s %10u %10u us\n", "poll mean", (unsigned)light.mean_interval_us,
           (unsigned)heavy.mean_interval_us);
    printf("%-18s %10u %10u us\n", "poll max", (unsigned)light.max_interval_us,
           (unsigned)heavy.max_interval_us);
    printf("%-18s %10u %10u us\n", "tick to pixel p50", (unsigned)light.p50_us,
           (unsigned)heavy.p50_us);
    printf("%-18s %10u %10u us\n", "tick to pixel p99", (unsigned)light.p99_us,
           (unsigned)heavy.p99_us);
    printf("%-18s %10u %10u us\n", "tick to pixel worst", (unsigned)light.worst_us,
           (unsigned)heavy.worst_us);
    printf("%-18s %10u %10u us\n", "pass worst", (unsigned)light.pass_max_us,
           (unsigned)heavy.pass_max_us);
    printf("%-18s %8u %-10s %6u %-10s\n", "longest slice",
           (unsigned)light.worst_slice_us, light.worst_slice_name,
           (unsigned)heavy.worst_slice_us, heavy.worst_slice_name);
    printf("%-18s %10u %10u\n", "ticks observed", (unsigned)light.ticks,
           (unsigned)heavy.ticks);
    printf("%-18s %10u %10u\n", "detents turned", (unsigned)light.detents,
           (unsigned)heavy.detents);
    printf("%-18s %10u %10u\n", "slice slips", (unsigned)light.slice_slips,
           (unsigned)heavy.slice_slips);
    printf("%-18s %10u %10u\n", "pass slips", (unsigned)light.pass_slips,
           (unsigned)heavy.pass_slips);
    printf("%-18s %10u %10u\n", "ticks over 33 ms", (unsigned)light.over_deadline,
           (unsigned)heavy.over_deadline);
    printf("\n§6.7 asks for 33000 us from a wheel tick to a changed pixel.\n");
    printf("  the mechanism bounds it by one pass, so a pass under 33000 us fits by\n"
           "  construction: light %u us, heavy %u us declared.\n",
           (unsigned)light.declared_us, (unsigned)heavy.declared_us);
    printf("  under the heavy load this host measured a worst case of %u us, and %u of\n"
           "  %u ticks missed the deadline; a miss here tracks a stalled pass in 'pass\n"
           "  worst', because a host that is not running this process is not measuring\n"
           "  this process.\n",
           (unsigned)heavy.worst_us, (unsigned)heavy.over_deadline,
           (unsigned)heavy.ticks);
    printf("\n  The proof of the deadline is not here. It is den_test_sched.c, where the\n"
           "  clock is a number the suite owns: 30,000 us declared behind the wheel gave a\n"
           "  worst tick-to-pixel of exactly 30,000 us, and 36,000 us declared missed it.\n"
           "  That is arithmetic rather than a Mac's luck, and it runs on every build.\n");
    printf("\nThese numbers are `tested` (§14.5): a Mac against the fake HAL. The device\n"
           "row of §14.7 stays open until a device runs it.\n");

    /* The exit code is the structural claim, not the host's luck. */
    return ((light.declared_us < DEN_SCHED_PASS_DEADLINE_US)
            && (heavy.declared_us < DEN_SCHED_PASS_DEADLINE_US)) ? 0 : 1;
}
