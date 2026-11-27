/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_clock.c — the firmware's clock is the bootloader's.
 *
 * §10.8's first item runs once. The bootloader calls `den_timer_init()` and
 * jumps only if the counter moves; the firmware must not reconfigure it — that
 * is the second init §10.8 forbids, and firmware-checks refuses the call. So
 * the firmware installs `den_timer_now_us` as core's source and reads a
 * counter another image started.
 *
 * Until this case existed, `den_timer_now_us()` returned 0 in exactly that
 * situation, because a per-image ready flag had never been set. Every §10.9
 * limit and the §12.11 slice then measured nothing. These cases drive the real
 * module — no init call — against the register model: a nonzero count, a
 * working elapsed, and a step limit that expires.
 */
#include "den_fake_timer.h"
#include "den_startup.h"
#include "den_test.h"
#include "den_time.h"
#include "den_timer.h"

/* A count the bootloader could plausibly leave: not zero, and far from the
 * 32-bit wrap that den_timer.h is built around. */
#define TEST_BOOT_COUNT 500000u

static uint32_t s_step_calls;

static den_err busy_step(den_startup_step *self, den_time_t deadline)
{
    (void)self;
    (void)deadline;
    s_step_calls++;
    return DEN_ERR_BUSY;
}

/* main.c's adoption, without the panel and the PMU: there is no
 * den_timer_init() here, and the count advances because the counter is
 * running. */
static int case_the_clock_is_the_bootloaders(void)
{
    den_fake_timer_reset();
    den_fake_timer_run(TEST_BOOT_COUNT);

    CHECK_EQ(den_time_init(den_timer_now_us), DEN_OK);
    CHECK_EQ(den_time_now(), TEST_BOOT_COUNT);
    CHECK_EQ(den_fake_timer_writes(), 0u); /* adopting is a read, not an init */

    den_fake_timer_advance(33000u); /* §6.7's one pass */

    CHECK_EQ(den_time_now(), TEST_BOOT_COUNT + 33000u);
    CHECK_EQ(den_time_since(TEST_BOOT_COUNT), 33000u);
    CHECK_EQ(den_fake_timer_writes(), 0u);
    return 0;
}

/* §10.9: a step that never finishes is refused when its limit is reached, and
 * the limit is measured on the counter the bootloader started. */
static int case_a_limit_expires_on_the_adopted_clock(void)
{
    den_startup      startup;
    den_startup_step step;

    den_fake_timer_reset();
    den_fake_timer_run(1000000u);
    CHECK_EQ(den_time_init(den_timer_now_us), DEN_OK);

    step.name = "wait";
    step.timeout_us = 1000u;
    step.step = busy_step;
    step.group = 0u;
    step.on_expiry = DEN_START_REFUSE;
    CHECK_EQ(den_startup_init(&startup), DEN_OK);
    CHECK_EQ(den_startup_add(&startup, &step), DEN_OK);

    s_step_calls = 0u;
    CHECK_EQ(den_startup_poll(&startup, den_time_now()), DEN_ERR_BUSY);
    den_fake_timer_advance(999u);
    CHECK_EQ(den_startup_poll(&startup, den_time_now()), DEN_ERR_BUSY);
    den_fake_timer_advance(1u);
    CHECK_EQ(den_startup_poll(&startup, den_time_now()), DEN_ERR_TIMEOUT);

    /* The third poll refused it before calling the step: a step long past its
     * limit does not get one more turn. */
    CHECK_EQ(den_startup_polls(&startup), 3u);
    CHECK_EQ(s_step_calls, 2u);
    CHECK_STR(den_startup_failed_step(&startup), "wait");
    CHECK_EQ(den_startup_outcome(&startup), DEN_START_REFUSED);
    CHECK_EQ(den_fake_timer_writes(), 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"the clock is the bootloader's", case_the_clock_is_the_bootloaders},
    {"a limit expires on the adopted clock",
     case_a_limit_expires_on_the_adopted_clock},
};

int main(void)
{
    return den_test_run("firmware-clock", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
