/* Host suite: the refusal terminal-state policy and the bounded VBUS settle.
 *
 * Three claims, each about a decision the recovery path depends on. A NO_IMAGE
 * refusal is terminal — a reset only repeats it — while every other refusal may
 * be transient and resets. A terminal refusal whose reason is already on the
 * record does not append a second copy. And a VBUS reading is trusted only
 * after it holds stable inside a bounded window, so a glitching cable or a PMU
 * that drops reads can neither force Service Mode on nor power the device off
 * by mistake.
 *
 * The VBUS model is a function pointer returning the tri-state the module
 * defines, so the suite drives the exact samples the board would present —
 * including read failures, which are not the same fact as an absent cable.
 */
#include <stdint.h>

#include "den_boot_refuse.h"
#include "den_boot_types.h"
#include "den_test.h"

/* --- scripted VBUS + clock model ----------------------------------------- */

/* Each entry is one sample the fake reader returns, in order. When the
 * script is exhausted the last entry repeats, so a "stable" tail is one
 * entry and a "keeps failing" tail is a script of UNKNOWNs. */
static uint8_t s_script[64];
static uint32_t s_script_len;
static uint32_t s_script_pos;
static uint32_t s_reads;

/* The fake clock advances a fixed step per call, like the hold-window stub
 * in test_boot_service.c. Polynomial steps let a case place samples at
 * exact elapsed times inside the settle window. */
static uint32_t s_clock_us;
static uint32_t s_clock_step_us;
static uint32_t s_clock_calls;

static uint8_t scripted_vbus(void *context)
{
    uint8_t sample;

    (void)context;
    ++s_reads;
    if (s_script_pos < s_script_len)
    {
        sample = s_script[s_script_pos];
        ++s_script_pos;
    }
    else if (s_script_len > 0u)
    {
        sample = s_script[s_script_len - 1u];
    }
    else
    {
        sample = DEN_BOOT_VBUS_UNKNOWN;
    }
    return sample;
}

static uint32_t scripted_now(void)
{
    uint32_t now = s_clock_us;

    ++s_clock_calls;
    s_clock_us += s_clock_step_us;
    return now;
}

static void script_reset(const uint8_t *samples, uint32_t count,
                         uint32_t start_us, uint32_t step_us)
{
    uint32_t i;

    for (i = 0u; i < count && i < 64u; ++i)
    {
        s_script[i] = samples[i];
    }
    s_script_len = (count < 64u) ? count : 64u;
    s_script_pos = 0u;
    s_reads = 0u;
    s_clock_us = start_us;
    s_clock_step_us = step_us;
    s_clock_calls = 0u;
}

/* --- den_boot_refuse_is_terminal ----------------------------------------- */

static int case_terminal_only_no_image(void)
{
    /* The photographed 04/11/F8: step 4, DEN_REFUSE_NO_IMAGE. */
    CHECK_EQ(den_boot_refuse_is_terminal(4u, (uint32_t)DEN_REFUSE_NO_IMAGE), 1u);

    /* Every other step-4 refusal may be transient and resets. */
    CHECK_EQ(den_boot_refuse_is_terminal(4u, (uint32_t)DEN_REFUSE_DIGEST), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(4u, (uint32_t)DEN_REFUSE_SIGNATURE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(4u, (uint32_t)DEN_REFUSE_STATE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(4u, (uint32_t)DEN_REFUSE_IO), 0u);

    /* NO_IMAGE on any other step is not the decision's no-image. */
    CHECK_EQ(den_boot_refuse_is_terminal(1u, (uint32_t)DEN_REFUSE_NO_IMAGE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(2u, (uint32_t)DEN_REFUSE_NO_IMAGE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(3u, (uint32_t)DEN_REFUSE_NO_IMAGE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(5u, (uint32_t)DEN_REFUSE_NO_IMAGE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(0u, (uint32_t)DEN_REFUSE_NO_IMAGE), 0u);

    /* The other steps with their own details are all non-terminal. */
    CHECK_EQ(den_boot_refuse_is_terminal(1u, 1u), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(2u, 2u), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(3u, (uint32_t)DEN_REFUSE_STATE), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(5u, (uint32_t)DEN_REFUSE_DIGEST), 0u);
    CHECK_EQ(den_boot_refuse_is_terminal(5u, (uint32_t)DEN_REFUSE_IO), 0u);
    return 0;
}

/* --- den_boot_refuse_should_log ------------------------------------------ */

static int case_should_log_dedup(void)
{
    /* Non-terminal refusals always log: each one may be a new failure. */
    CHECK_EQ(den_boot_refuse_should_log(4u, (uint32_t)DEN_REFUSE_DIGEST,
                                         (uint32_t)DEN_REFUSE_NO_IMAGE, 1u),
             1u);
    CHECK_EQ(den_boot_refuse_should_log(1u, 1u, 0u, 0u), 1u);
    CHECK_EQ(den_boot_refuse_should_log(5u, (uint32_t)DEN_REFUSE_IO,
                                         (uint32_t)DEN_REFUSE_IO, 1u),
             1u);

    /* Terminal NO_IMAGE with the same reason already on the loaded state:
     * skip — the failure is recorded, appending would churn the log. */
    CHECK_EQ(den_boot_refuse_should_log(4u, (uint32_t)DEN_REFUSE_NO_IMAGE,
                                         (uint32_t)DEN_REFUSE_NO_IMAGE, 1u),
             0u);

    /* Terminal NO_IMAGE with a different last reason: log — this is a new
     * failure the record does not yet describe. */
    CHECK_EQ(den_boot_refuse_should_log(4u, (uint32_t)DEN_REFUSE_NO_IMAGE,
                                         (uint32_t)DEN_REFUSE_DIGEST, 1u),
             1u);
    CHECK_EQ(den_boot_refuse_should_log(4u, (uint32_t)DEN_REFUSE_NO_IMAGE,
                                         0u, 1u),
             1u);

    /* Terminal NO_IMAGE with no loaded state: log — there is no record to
     * dedup against. */
    CHECK_EQ(den_boot_refuse_should_log(4u, (uint32_t)DEN_REFUSE_NO_IMAGE,
                                         (uint32_t)DEN_REFUSE_NO_IMAGE, 0u),
             1u);
    return 0;
}

/* --- den_boot_refuse_vbus_settle ----------------------------------------- */

static int case_vbus_stable_connected(void)
{
    /* Cable attached and stays attached: the first sample sets the
     * candidate, and the value is returned once it has held for the full
     * settle window. */
    static const uint8_t script[] = { DEN_BOOT_VBUS_CONNECTED };

    script_reset(script, 1u, 0u, 10000u); /* 10 ms per clock tick */
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_CONNECTED);
    /* 100 ms settle at 10 ms per tick: the candidate is set on the first
     * sample, then 10 more ticks elapse before the window closes. */
    CHECK(s_reads >= 2u);
    return 0;
}

static int case_vbus_stable_absent(void)
{
    static const uint8_t script[] = { DEN_BOOT_VBUS_ABSENT };

    script_reset(script, 1u, 0u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_ABSENT);
    return 0;
}

static int case_vbus_glitch_never_stable(void)
{
    /* A cable that alternates every sample never holds for the settle
     * window; the timeout expires and the answer is UNKNOWN, not a false
     * connected or a false absent. */
    static const uint8_t script[] = {
        DEN_BOOT_VBUS_CONNECTED, DEN_BOOT_VBUS_ABSENT,
        DEN_BOOT_VBUS_CONNECTED, DEN_BOOT_VBUS_ABSENT
    };

    script_reset(script, 4u, 0u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          50000u /* 50 ms timeout */),
             DEN_BOOT_VBUS_UNKNOWN);
    return 0;
}

static int case_vbus_pmu_read_failure_is_not_absent(void)
{
    /* Every read fails: the PMU is not answering. This must not be treated
     * as "cable absent" — the timeout expires and the answer is UNKNOWN. */
    static const uint8_t script[] = { DEN_BOOT_VBUS_UNKNOWN };

    script_reset(script, 1u, 0u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          50000u),
             DEN_BOOT_VBUS_UNKNOWN);
    return 0;
}

static int case_vbus_failure_then_stable(void)
{
    /* The PMU drops reads while the cable is being attached, then answers
     * consistently. The failures reset the stability window; once the
     * reads succeed and hold, the connected value is returned. */
    static const uint8_t script[] = {
        DEN_BOOT_VBUS_UNKNOWN, DEN_BOOT_VBUS_UNKNOWN,
        DEN_BOOT_VBUS_CONNECTED
    };

    script_reset(script, 3u, 0u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_CONNECTED);
    return 0;
}

static int case_vbus_stable_then_glitch_resets_window(void)
{
    /* Connected holds briefly, then a glitch to absent resets the window.
     * The final stable value is what gets returned, not the earlier one. */
    static const uint8_t script[] = {
        DEN_BOOT_VBUS_CONNECTED, DEN_BOOT_VBUS_CONNECTED,
        DEN_BOOT_VBUS_ABSENT
    };

    /* 10 ms ticks: samples at t=0 (conn), t=10 (conn), t=20 (absent),
     * then absent repeats. The absent candidate sets at t=20 and must hold
     * for 100 ms — until t=120. The timeout is 200 ms, so it completes. */
    script_reset(script, 3u, 0u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          200000u),
             DEN_BOOT_VBUS_ABSENT);
    return 0;
}

static int case_vbus_settle_zero_is_single_sample(void)
{
    /* A zero settle window trusts the first non-failed sample immediately. */
    static const uint8_t script[] = { DEN_BOOT_VBUS_CONNECTED };

    script_reset(script, 1u, 0u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          0u, DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_CONNECTED);
    CHECK_EQ(s_reads, 1u);

    script_reset(script, 1u, 0u, 10000u);
    s_script[0] = DEN_BOOT_VBUS_ABSENT;
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          0u, DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_ABSENT);
    CHECK_EQ(s_reads, 1u);
    return 0;
}

static int case_vbus_null_reader(void)
{
    /* No reader means no answer, immediately — not a spin. */
    CHECK_EQ(den_boot_refuse_vbus_settle(NULL, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_UNKNOWN);
    return 0;
}

static int case_vbus_no_clock_single_sample(void)
{
    /* Without a clock there is no stability window: one sample, and a
     * failed read stays unknown rather than being guessed. */
    static const uint8_t script_connected[] = { DEN_BOOT_VBUS_CONNECTED };
    static const uint8_t script_unknown[] = { DEN_BOOT_VBUS_UNKNOWN };

    script_reset(script_connected, 1u, 0u, 0u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, NULL,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_CONNECTED);
    CHECK_EQ(s_reads, 1u);
    CHECK_EQ(s_clock_calls, 0u);

    script_reset(script_unknown, 1u, 0u, 0u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, NULL,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_UNKNOWN);
    CHECK_EQ(s_reads, 1u);
    return 0;
}

static int case_vbus_timeout_is_bounded(void)
{
    /* A reader that never provides a stable value still returns inside the
     * timeout. The clock advances 1 ms per call and the timeout is 50 ms,
     * so the loop must exit after roughly 50 iterations — not spin. */
    static const uint8_t script[] = { DEN_BOOT_VBUS_UNKNOWN };

    script_reset(script, 1u, 0u, 1000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          50000u),
             DEN_BOOT_VBUS_UNKNOWN);
    /* start + one now per loop iteration; 50 ms at 1 ms per tick. */
    CHECK(s_clock_calls <= 60u);
    CHECK(s_clock_calls >= 50u);
    return 0;
}

static int case_vbus_clock_wrap(void)
{
    /* The settle window crosses the 32-bit microsecond wrap. Unsigned
     * subtraction keeps the measurement exact. */
    static const uint8_t script[] = { DEN_BOOT_VBUS_CONNECTED };

    /* Start 50 ms before the wrap; 10 ms ticks. The candidate sets at
     * t=0xFFFFFF38 (50 ms before wrap) and the 100 ms settle window closes
     * 50 ms after the wrap. */
    script_reset(script, 1u, 0xFFFFFF38u, 10000u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_CONNECTED);
    return 0;
}

static int case_vbus_sample_ceiling_backstop(void)
{
    /* A clock that never advances must not spin forever: the internal
     * sample ceiling returns UNKNOWN even when the timeout never elapses. */
    static const uint8_t script[] = { DEN_BOOT_VBUS_UNKNOWN };

    /* step_us = 0: the clock value never changes, so now - start is always
     * 0 and the timeout never fires. The sample ceiling is the only exit. */
    script_reset(script, 1u, 0u, 0u);
    CHECK_EQ(den_boot_refuse_vbus_settle(scripted_vbus, NULL, scripted_now,
                                          DEN_BOOT_REFUSE_VBUS_SETTLE_US,
                                          DEN_BOOT_REFUSE_VBUS_TIMEOUT_US),
             DEN_BOOT_VBUS_UNKNOWN);
    /* The ceiling is 1,000,000 samples; verify we got there and stopped. */
    CHECK_EQ(s_reads, 1000000u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "only step-4 NO_IMAGE is terminal", case_terminal_only_no_image },
    { "refusal log dedup on recorded NO_IMAGE", case_should_log_dedup },
    { "VBUS stable connected", case_vbus_stable_connected },
    { "VBUS stable absent", case_vbus_stable_absent },
    { "VBUS glitch never stabilises", case_vbus_glitch_never_stable },
    { "PMU read failure is not proof of absence",
      case_vbus_pmu_read_failure_is_not_absent },
    { "PMU failure then stable connects", case_vbus_failure_then_stable },
    { "glitch after stable resets the window",
      case_vbus_stable_then_glitch_resets_window },
    { "zero settle window is a single sample",
      case_vbus_settle_zero_is_single_sample },
    { "NULL reader is immediately unknown", case_vbus_null_reader },
    { "no clock degrades to one sample", case_vbus_no_clock_single_sample },
    { "timeout bounds the wait", case_vbus_timeout_is_bounded },
    { "settle window survives clock wrap", case_vbus_clock_wrap },
    { "sample ceiling stops a frozen clock",
      case_vbus_sample_ceiling_backstop }
};

int main(void)
{
    return den_test_run("boot refuse", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
