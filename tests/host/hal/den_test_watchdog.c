/* den_test_watchdog.c — §14.9's "The watchdog: that it reports the part that
 * failed to yield".
 *
 * The suite has to prove two halves separately, because they are separate
 * promises: that a slip produces a name, and that nothing in this module resets
 * anything. There is no reset function to call and therefore no way to write the
 * second test as a negative one, so what is checked instead is that the report
 * survives: reading it twice returns the same slip, and the counters keep
 * counting after the history has been overwritten.
 */
#include "den_check.h"

#include "den_sched.h"
#include "den_watchdog.h"

static int s_callbacks;

static void on_slip(const den_watchdog_report *report)
{
    s_callbacks++;
    (void)report;
}

static void test_within_budget_is_silent(void)
{
    den_watchdog watchdog;

    den_watchdog_init(&watchdog, on_slip);
    den_watchdog_slice(&watchdog, "wheel", 1000u, 1000u, 0u);
    den_watchdog_pass(&watchdog, 33000u, 12000u, 0u);
    DEN_CHECK_EQ(den_watchdog_total(&watchdog), 0u);
    DEN_CHECK_EQ(s_callbacks, 0);
    DEN_CHECK(den_watchdog_worst(&watchdog) == 0);
}

static void test_a_slip_names_the_part(void)
{
    den_watchdog watchdog;
    const den_watchdog_report *slip;

    den_watchdog_init(&watchdog, on_slip);
    den_watchdog_slice(&watchdog, "decoder", 2000u, 9001u, 41u);

    DEN_CHECK_EQ(den_watchdog_total(&watchdog), 1u);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&watchdog), 1u);
    DEN_CHECK_EQ(s_callbacks, 1);
    slip = den_watchdog_slip(&watchdog, 0u);
    DEN_CHECK(slip != 0);
    DEN_CHECK_STR(slip->participant, "decoder");
    DEN_CHECK_EQ(slip->declared_us, 2000u);
    DEN_CHECK_EQ(slip->actual_us, 9001u);
    DEN_CHECK_EQ(slip->pass, 41u);
    DEN_CHECK_EQ(slip->kind, DEN_WATCHDOG_SLICE);
    DEN_CHECK_STR(den_watchdog_worst(&watchdog), "decoder");
}

static void test_the_report_survives_being_read(void)
{
    den_watchdog watchdog;

    den_watchdog_init(&watchdog, 0);
    den_watchdog_slice(&watchdog, "audio", 500u, 600u, 3u);
    DEN_CHECK(den_watchdog_slip(&watchdog, 0u) == den_watchdog_slip(&watchdog, 0u));
    DEN_CHECK_EQ(den_watchdog_slip(&watchdog, 0u)->actual_us, 600u);
}

static void test_the_history_is_bounded_and_the_count_is_not(void)
{
    den_watchdog watchdog;
    uint32_t i;

    den_watchdog_init(&watchdog, 0);
    for (i = 0u; i < 12u; i++)
    {
        den_watchdog_slice(&watchdog, "decoder", 100u, 200u, i);
    }
    DEN_CHECK_EQ(den_watchdog_total(&watchdog), 12u);
    DEN_CHECK_EQ(den_watchdog_slip(&watchdog, 0u)->pass, 11u); /* newest first */
    DEN_CHECK_EQ(den_watchdog_slip(&watchdog, 7u)->pass, 4u);
    DEN_CHECK(den_watchdog_slip(&watchdog, 8u) == 0);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&watchdog), 12u);
}

static void test_a_pass_slip_has_no_participant(void)
{
    den_watchdog watchdog;

    den_watchdog_init(&watchdog, 0);
    den_watchdog_pass(&watchdog, 33000u, 33001u, 9u);
    DEN_CHECK_EQ(den_watchdog_pass_slips(&watchdog), 1u);
    DEN_CHECK(den_watchdog_slip(&watchdog, 0u)->participant == 0);
    DEN_CHECK_EQ(den_watchdog_slip(&watchdog, 0u)->kind, DEN_WATCHDOG_PASS);
}

static void test_zero_declared_is_a_slip(void)
{
    den_watchdog watchdog;

    den_watchdog_init(&watchdog, 0);
    den_watchdog_slice(&watchdog, "unbounded", 0u, 1u, 0u);
    DEN_CHECK_EQ(den_watchdog_slice_slips(&watchdog), 1u);
}

static void test_worst_keeps_the_worst(void)
{
    den_watchdog watchdog;
    uint32_t i;

    den_watchdog_init(&watchdog, 0);
    for (i = 0u; i < 3u; i++)
    {
        den_watchdog_slice(&watchdog, "decoder", 100u, 200u, i);
    }
    den_watchdog_slice(&watchdog, "index", 100u, 200u, 3u);
    DEN_CHECK_STR(den_watchdog_worst(&watchdog), "decoder");

    den_watchdog_init(&watchdog, 0);
    den_watchdog_slice(&watchdog, "index", 100u, 200u, 0u);
    for (i = 0u; i < 4u; i++)
    {
        den_watchdog_slice(&watchdog, "decoder", 100u, 200u, i + 1u);
    }
    DEN_CHECK_STR(den_watchdog_worst(&watchdog), "decoder");
}

static void test_every_scheduler_slot_can_be_named(void)
{
    /* The tally is what a one-line report reads. A scheduler with twelve
     * participants whose table remembers eight names reports the wrong part
     * for the last four, which is worse than no report: it names an innocent
     * one. The compile-time assert in den_sched.c keeps the bound from
     * drifting again. */
    static const char *const names[DEN_SCHED_MAX_PARTICIPANTS] = {
        "p0", "p1", "p2", "p3", "p4", "p5",
        "p6", "p7", "p8", "p9", "p10", "p11"
    };
    den_watchdog watchdog;
    uint32_t i;

    den_watchdog_init(&watchdog, 0);
    for (i = 0u; i < DEN_SCHED_MAX_PARTICIPANTS; i++)
    {
        den_watchdog_slice(&watchdog, names[i], 100u, 200u, i);
    }
    /* The last slot slips twice, so it has to win the tally outright. */
    den_watchdog_slice(&watchdog, names[DEN_SCHED_MAX_PARTICIPANTS - 1u],
                       100u, 200u, DEN_SCHED_MAX_PARTICIPANTS);
    DEN_CHECK_STR(den_watchdog_worst(&watchdog),
                  names[DEN_SCHED_MAX_PARTICIPANTS - 1u]);
}

static void test_null_is_survivable(void)
{
    den_watchdog_slice(0, "x", 1u, 2u, 0u);
    den_watchdog_pass(0, 1u, 2u, 0u);
    DEN_CHECK_EQ(den_watchdog_total(0), 0u);
    DEN_CHECK(den_watchdog_slip(0, 0u) == 0);
    DEN_CHECK(den_watchdog_worst(0) == 0);
}

int main(void)
{
    test_within_budget_is_silent();
    test_a_slip_names_the_part();
    test_the_report_survives_being_read();
    test_the_history_is_bounded_and_the_count_is_not();
    test_a_pass_slip_has_no_participant();
    test_zero_declared_is_a_slip();
    test_worst_keeps_the_worst();
    test_every_scheduler_slot_can_be_named();
    test_null_is_survivable();
    return den_check_report("watchdog");
}
