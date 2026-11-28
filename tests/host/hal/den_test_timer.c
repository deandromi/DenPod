/* den_test_timer.c — timer E, and the read the firmware depends on.
 *
 * The fault this suite was written against: `den_timer.c` kept a per-image
 * "ready" flag, `den_timer_now_us()` returned 0 until `den_timer_init()` set
 * it, and the firmware deliberately does not call the init — §10.8 gives one
 * clock one owner, the bootloader. The counter was running and every read was
 * zero, so §10.9's limits and §12.11's slice had no time to measure.
 *
 * The fix is that the read is the hardware's: the register is the state.
 * These cases run the real `den_timer.c` against the register model, so the
 * first case is the firmware's situation by construction — a running counter,
 * no init call, a nonzero reading that advances.
 */
#include "den_check.h"

#include "den_clock.h"
#include "den_fake_clock.h"
#include "den_fake_timer.h"
#include "den_timer.h"

static void test_a_running_counter_reads_without_an_init(void)
{
    den_fake_timer_reset();
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_TIMER), 0);
    den_fake_timer_run(0x00010000u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_TIMER), 1);

    /* The bootloader's residue, and this image has configured nothing. */
    DEN_CHECK_EQ(den_timer_now_us(), 0x00010000u);
    DEN_CHECK_EQ(den_fake_timer_writes(), 0u);

    den_fake_timer_advance(250u);

    DEN_CHECK_EQ(den_timer_now_us(), 0x00010000u + 250u);
    /* A read is not a configuration, so the count of writes did not move. */
    DEN_CHECK_EQ(den_fake_timer_writes(), 0u);
}

static void test_elapsed_is_correct_across_the_wrap(void)
{
    uint32_t start;

    den_fake_timer_reset();
    den_fake_timer_run(0xFFFFFF00u);
    start = den_timer_now_us();
    den_fake_timer_advance(0x300u);

    /* 0xFFFFFF00 + 0x300 wraps to 0x200; the subtraction is unsigned. */
    DEN_CHECK_EQ(den_timer_elapsed_us(start), 0x300u);
}

static void test_zero_is_a_reading_not_a_sentinel(void)
{
    den_fake_timer_reset();

    /* Stopped at zero, which used to mean "not initialised" and now means
     * only what the register says. */
    DEN_CHECK_EQ(den_timer_now_us(), 0u);

    den_fake_timer_run(0u);
    DEN_CHECK_EQ(den_timer_now_us(), 0u); /* running, before the first tick */

    den_fake_timer_advance(1u);
    DEN_CHECK_EQ(den_timer_now_us(), 1u);
}

static void test_init_configures_the_counter(void)
{
    den_fake_timer_reset();
    den_fake_timer_set_per_read(1u);

    DEN_CHECK_EQ(den_timer_init(), DEN_OK);
    DEN_CHECK_EQ(den_fake_timer_running(), 1);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_TIMER), 1);
    /* Seven writes: PLLMODE, CG16_RTIME, the timer gate, TECON, TEPRE,
     * TEDATA0 and TECMD. This is the configuration, and the only one:
     * nothing above this module writes the clock. */
    DEN_CHECK_EQ(den_fake_timer_writes(), 7u);
    DEN_CHECK(den_timer_now_us() != 0u);
}

static void test_init_refuses_a_counter_that_does_not_move(void)
{
    /* The write lands, but no clock arrives, so TECNT stays put and the poll
     * spends its whole bound before refusing. */
    den_fake_timer_reset();

    DEN_CHECK_EQ(den_timer_init(), DEN_ERR_TIMEOUT);
}

int main(void)
{
    test_a_running_counter_reads_without_an_init();
    test_elapsed_is_correct_across_the_wrap();
    test_zero_is_a_reading_not_a_sentinel();
    test_init_configures_the_counter();
    test_init_refuses_a_counter_that_does_not_move();
    return den_check_report("timer");
}
