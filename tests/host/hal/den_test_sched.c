/* den_test_sched.c — §12.11's pass, and the two things it must get right.
 *
 * First: the order. §11.13 reserves the wheel's slot, so the input participant
 * is registered first and a busy decoder after it cannot delay the poll §6.7's
 * 33 ms is measured from.
 *
 * Second: the measurement. Every participant that declares a slice is measured
 * against it, by name, and a forgotten yield is a report instead of a freeze.
 */
#include "den_check.h"

#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_sched.h"
#include "den_time.h"
#include "den_watchdog.h"
#include "den_wheel.h"
#include "den_wheel_bar.h"

#define MAX_PARTS 5

/* The first-member idiom of den_sched.h: the participant is the first member of
 * the module's own state, so the step function can find its state without a
 * void pointer (§12.19 forbids the void pointer, not the cast). */
typedef struct
{
    den_sched_participant part;
    uint32_t              spend_us;
    int                   tag;
} fake_part;

static int   s_order[MAX_PARTS * 8];
static int   s_order_len;
static den_watchdog s_watchdog;
static den_sched    s_sched;

static void note(int tag)
{
    if (s_order_len < (int)(sizeof(s_order) / sizeof(s_order[0])))
    {
        s_order[s_order_len] = tag;
        s_order_len++;
    }
}

static void fake_step(den_sched_participant *self, den_time_t deadline)
{
    fake_part *part = (fake_part *)self;

    note(part->tag);
    den_fake_time_advance(part->spend_us);
    (void)deadline;
}

static void setup(void)
{
    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    s_order_len = 0;
    den_watchdog_init(&s_watchdog, 0);
    (void)den_sched_init(&s_sched, &s_watchdog, DEN_SCHED_PASS_DEADLINE_US);
}

static void make(fake_part *part, const char *name, uint32_t slice_us,
                 uint32_t spend_us, int tag)
{
    part->part.name = name;
    part->part.slice_us = slice_us;
    part->part.step = fake_step;
    part->spend_us = spend_us;
    part->tag = tag;
}

static void test_order_and_measurement(void)
{
    fake_part a;
    fake_part b;
    fake_part c;

    setup();
    make(&a, "wheel", 500u, 300u, 1);
    make(&b, "state", 3000u, 1200u, 2);
    make(&c, "decoder", 9000u, 4000u, 3);
    DEN_CHECK_EQ(den_sched_add(&s_sched, &a.part), DEN_OK);
    DEN_CHECK_EQ(den_sched_add(&s_sched, &b.part), DEN_OK);
    DEN_CHECK_EQ(den_sched_add(&s_sched, &c.part), DEN_OK);

    den_sched_pass(&s_sched);

    DEN_CHECK_EQ(s_order_len, 3);
    DEN_CHECK_EQ(s_order[0], 1);
    DEN_CHECK_EQ(s_order[1], 2);
    DEN_CHECK_EQ(s_order[2], 3);
    DEN_CHECK_EQ(den_sched_record_of(&s_sched, 1u)->last_us, 1200u);
    DEN_CHECK_EQ(den_sched_record_of(&s_sched, 2u)->last_us, 4000u);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&s_watchdog), 0u);
}

static void test_the_wheel_slot_is_reserved(void)
{
    /* The decoder's slice is ten times the wheel's, and the wheel is measured
     * first: what a participant spends cannot reach backwards in the pass. */
    fake_part wheel;
    fake_part decoder;

    setup();
    make(&wheel, "wheel", 1000u, 200u, 1);
    make(&decoder, "decoder", 20000u, 15000u, 2);
    (void)den_sched_add(&s_sched, &wheel.part);
    (void)den_sched_add(&s_sched, &decoder.part);

    den_sched_pass(&s_sched);
    DEN_CHECK_EQ(den_sched_record_of(&s_sched, 0u)->last_us, 200u);
    DEN_CHECK_EQ(s_order[0], 1);
}

static void test_a_forgotten_yield_is_named(void)
{
    fake_part wheel;
    fake_part greedy;

    setup();
    make(&wheel, "wheel", 1000u, 100u, 1);
    make(&greedy, "decoder", 2000u, 9000u, 2); /* declares 2 ms, spends 9 ms */
    (void)den_sched_add(&s_sched, &wheel.part);
    (void)den_sched_add(&s_sched, &greedy.part);

    den_sched_pass(&s_sched);

    /* The pass finished: no freeze, no reset — the device next asks who. */
    DEN_CHECK_EQ(den_sched_passes(&s_sched), 1u);
    DEN_CHECK_EQ(den_sched_record_of(&s_sched, 1u)->slips, 1u);
    DEN_CHECK_EQ(den_sched_record_of(&s_sched, 0u)->slips, 0u);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&s_watchdog), 1u);
    DEN_CHECK_STR(den_watchdog_slip(&s_watchdog, 0u)->participant, "decoder");
    DEN_CHECK_EQ(den_watchdog_slip(&s_watchdog, 0u)->declared_us, 2000u);
    DEN_CHECK_EQ(den_watchdog_slip(&s_watchdog, 0u)->actual_us, 9000u);
    DEN_CHECK_STR(den_watchdog_worst(&s_watchdog), "decoder");
}

static void test_the_pass_deadline_is_one_report_per_pass(void)
{
    fake_part a;
    fake_part b;

    setup();
    make(&a, "first", 20000u, 20000u, 1);
    make(&b, "second", 20000u, 20000u, 2);
    (void)den_sched_add(&s_sched, &a.part);
    (void)den_sched_add(&s_sched, &b.part);

    den_sched_pass(&s_sched); /* 40 ms against §6.7's 33 ms */

    DEN_CHECK_EQ(den_watchdog_pass_slips(&s_watchdog), 1u);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&s_watchdog), 0u);
    DEN_CHECK(den_sched_pass_us(&s_sched) >= DEN_SCHED_PASS_DEADLINE_US);
    DEN_CHECK(den_sched_pass_max_us(&s_sched) == den_sched_pass_us(&s_sched));
    /* A pass report has no participant to blame, and says so. */
    DEN_CHECK(den_watchdog_slip(&s_watchdog, 0u)->participant == 0);
}

static void test_a_slice_of_zero_is_a_finding(void)
{
    fake_part quiet;

    setup();
    make(&quiet, "unbounded", 0u, 10u, 1);
    (void)den_sched_add(&s_sched, &quiet.part);
    den_sched_pass(&s_sched);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&s_watchdog), 1u);
    DEN_CHECK_STR(den_watchdog_worst(&s_watchdog), "unbounded");
}

static void test_table_limits(void)
{
    fake_part parts[MAX_PARTS + 8];
    uint32_t i;

    setup();
    for (i = 0u; i < (MAX_PARTS + 8u); i++)
    {
        make(&parts[i], "p", 1u, 0u, 0);
        (void)den_sched_add(&s_sched, &parts[i].part);
    }
    DEN_CHECK_EQ(den_sched_count(&s_sched), DEN_SCHED_MAX_PARTICIPANTS);
    DEN_CHECK_EQ(den_sched_add(&s_sched, &parts[0].part), DEN_ERR_FULL);
    DEN_CHECK_EQ(den_sched_add(&s_sched, 0), DEN_ERR_ARGUMENT);
}

static void test_a_total_run(void)
{
    /* §14.9's "a full pass with no missed yield": many passes, every
     * participant inside its slice, and therefore nothing in the report. */
    fake_part wheel;
    fake_part decoder;
    uint32_t i;

    setup();
    make(&wheel, "wheel", 1000u, 200u, 1);
    make(&decoder, "decoder", 4000u, 3000u, 2);
    (void)den_sched_add(&s_sched, &wheel.part);
    (void)den_sched_add(&s_sched, &decoder.part);

    for (i = 0u; i < 500u; i++)
    {
        den_sched_pass(&s_sched);
    }
    DEN_CHECK_EQ(den_sched_passes(&s_sched), 500u);
    DEN_CHECK_EQ(den_watchdog_total(&s_watchdog), 0u);
    DEN_CHECK_EQ(den_watchdog_worst(&s_watchdog) == 0, 1);
}

/* §6.7's deadline, proved with a clock the suite owns.
 *
 * The host measurement cannot prove 33 ms: a Mac deschedules the process and the
 * maximum becomes a fact about macOS. This can. The fake clock advances only
 * when a participant says so, so the latency of a tick is exactly the sum of the
 * declared slices that sit between the tick and the next poll — arithmetic
 * rather than luck, and the same arithmetic the firmware runs.
 *
 * The turn is modelled where it really happens: *after* the input participant
 * has already looked at the wheel in that pass, so the tick waits for everything
 * that is left in the pass. That is the worst case a once-per-pass poll has.
 */
#define LATENCY_W 64u
#define LATENCY_H 24u
#define BUSY_PARTS 3

typedef struct
{
    den_sched_participant part;
    den_wheel             wheel;
    den_wheel_bar         bar;
    den_time_t            pending_us;
    uint32_t              ticks;
    uint32_t              worst_us;
    uint32_t              over_deadline;
} input_fixture;

typedef struct
{
    den_sched_participant part;
    uint32_t              spend_us;
} spend_part;

typedef struct
{
    den_sched_participant part;
    uint32_t              quarters;
    input_fixture        *sink;
} turn_fixture;

static uint16_t      s_latency_canvas[LATENCY_W * LATENCY_H];
static input_fixture s_input_fixture;
static turn_fixture  s_turn_fixture;
static spend_part    s_spend[BUSY_PARTS];

static void latency_input_step(den_sched_participant *self, den_time_t deadline)
{
    input_fixture *in = (input_fixture *)self;
    den_wheel_event event;

    if (den_wheel_poll(&in->wheel, &event) != DEN_OK)
    {
        return;
    }
    if (event.turns != 0)
    {
        (void)den_wheel_bar_update(&in->bar, event.delta);
        in->ticks++;
        if (in->pending_us != 0u)
        {
            const uint32_t latency = den_time_since(in->pending_us);

            if (latency > in->worst_us)
            {
                in->worst_us = latency;
            }
            if (latency >= DEN_SCHED_PASS_DEADLINE_US)
            {
                in->over_deadline++;
            }
            in->pending_us = 0u;
        }
    }
    (void)deadline;
}

static void latency_turn_step(den_sched_participant *self, den_time_t deadline)
{
    turn_fixture *turn = (turn_fixture *)self;

    den_fake_wheel_quarter(+1);
    turn->quarters++;
    if (turn->quarters == 4u)
    {
        turn->quarters = 0u;
        turn->sink->pending_us = den_time_now();
    }
    (void)deadline;
}

static void spend_step(den_sched_participant *self, den_time_t deadline)
{
    spend_part *part = (spend_part *)self;

    den_fake_time_advance(part->spend_us);
    (void)deadline;
}

static void latency_setup(uint32_t spend_us, uint32_t passes, uint32_t *declared_us)
{
    uint8_t i;

    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    den_fake_wheel_reset();
    den_watchdog_init(&s_watchdog, 0);
    (void)den_sched_init(&s_sched, &s_watchdog, DEN_SCHED_PASS_DEADLINE_US);

    s_input_fixture.part.name = "input";
    /* A declared slice is a declaration and not a formality: zero says "I did
     * not state my worst case", which the watchdog reports every pass. */
    s_input_fixture.part.slice_us = 2000u;
    s_input_fixture.part.step = latency_input_step;
    s_input_fixture.pending_us = 0u;
    s_input_fixture.ticks = 0u;
    s_input_fixture.worst_us = 0u;
    s_input_fixture.over_deadline = 0u;
    (void)den_wheel_init(&s_input_fixture.wheel, den_fake_wheel_read);
    (void)den_wheel_bar_init(&s_input_fixture.bar, s_latency_canvas, LATENCY_W,
                             LATENCY_H, LATENCY_W, 0xFFFFu, 0x0000u);

    s_turn_fixture.part.name = "wheel-model";
    s_turn_fixture.part.slice_us = 100u;
    s_turn_fixture.part.step = latency_turn_step;
    s_turn_fixture.quarters = 0u;
    s_turn_fixture.sink = &s_input_fixture;

    (void)den_sched_add(&s_sched, &s_input_fixture.part); /* §11.13's slot */
    (void)den_sched_add(&s_sched, &s_turn_fixture.part);

    *declared_us = 0u;
    for (i = 0u; i < BUSY_PARTS; i++)
    {
        s_spend[i].part.name = "decoder";
        s_spend[i].part.slice_us = spend_us;
        s_spend[i].part.step = spend_step;
        s_spend[i].spend_us = spend_us;
        *declared_us += spend_us;
        (void)den_sched_add(&s_sched, &s_spend[i].part);
    }

    {
        uint32_t pass;

        for (pass = 0u; pass < passes; pass++)
        {
            den_sched_pass(&s_sched);
        }
    }
}

static void test_the_deadline_is_one_pass_under_load(void)
{
    uint32_t declared = 0u;

    /* 3 x 10,000 us = 30,000 us of decoder behind the wheel, which fits §6.7's
     * 33,000 with the input's own slice to spare. */
    latency_setup(10000u, 40u, &declared);
    DEN_CHECK_EQ(declared, 30000u);
    DEN_CHECK(s_input_fixture.ticks >= 9u);
    DEN_CHECK_EQ(s_input_fixture.over_deadline, 0u);
    DEN_CHECK_EQ(s_input_fixture.worst_us, 30000u); /* exactly what was declared */
    DEN_CHECK_EQ(den_watchdog_pass_slips(&s_watchdog), 0u);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&s_watchdog), 0u);
}

static void test_the_deadline_is_missed_when_the_slices_do_not_fit(void)
{
    uint32_t declared = 0u;

    /* 3 x 12,000 us = 36,000 us, so the pass cannot fit and the tick waits
     * longer than §6.7 allows. The design does not pretend otherwise: the pass
     * deadline is reported, and the number says why. A pass that cannot fit its
     * slices is a budget error with a measurement attached. */
    latency_setup(12000u, 40u, &declared);
    DEN_CHECK_EQ(declared, 36000u);
    DEN_CHECK(s_input_fixture.worst_us > DEN_SCHED_PASS_DEADLINE_US);
    DEN_CHECK(den_watchdog_pass_slips(&s_watchdog) > 0u);
}

int main(void)
{
    test_order_and_measurement();
    test_the_wheel_slot_is_reserved();
    test_a_forgotten_yield_is_named();
    test_the_pass_deadline_is_one_report_per_pass();
    test_a_slice_of_zero_is_a_finding();
    test_table_limits();
    test_a_total_run();
    test_the_deadline_is_one_pass_under_load();
    test_the_deadline_is_missed_when_the_slices_do_not_fit();
    return den_check_report("scheduler");
}
