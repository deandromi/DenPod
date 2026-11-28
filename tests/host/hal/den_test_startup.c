/* den_test_startup.c — §10.8's order and §10.9's limits.
 *
 * The order has one rule that is not obvious and is the reason this suite
 * exists: the index opens only after the panel has a picture, because a screen
 * that waits for a disk is worse than a disk that waits for a screen. That is
 * checked by the panel step setting a flag and the index step refusing to run
 * without it — so a table that got the groups wrong fails here rather than on a
 * device.
 */
#include "den_check.h"

#include "den_fake_time.h"
#include "den_startup.h"
#include "den_time.h"

typedef struct
{
    den_startup_step step;
    uint32_t         work_us;   /* how long it says it has left */
    uint32_t         total_us;  /* how long it needs in total */
    int              fail;      /* return an error instead of finishing */
    int             *flag;      /* set when it finishes; may be NULL */
    int             *requires;  /* the flag this step must see before it runs */
} fake_step;

static den_startup s_startup;

static den_err step_fn(den_startup_step *self, den_time_t deadline)
{
    fake_step *fs = (fake_step *)self;

    if ((fs->requires != 0) && (*fs->requires == 0))
    {
        /* The dependency §10.8 states, checked by the step that has it: the
         * index may not open before the panel has a picture. */
        return DEN_ERR_ARGUMENT;
    }
    if (fs->fail != 0)
    {
        return DEN_ERR_TIMEOUT;
    }
    den_fake_time_advance(fs->work_us);
    if (fs->total_us > fs->work_us)
    {
        fs->total_us -= fs->work_us;
    }
    else
    {
        fs->total_us = 0u;
    }
    if (fs->total_us > 0u)
    {
        return DEN_ERR_BUSY;
    }
    if (fs->flag != 0)
    {
        *fs->flag = 1;
    }
    (void)deadline;
    return DEN_OK;
}

static void make(fake_step *fs, const char *name, uint32_t timeout_us,
                 uint32_t work_us, uint32_t total_us, uint8_t group,
                 uint8_t on_expiry, int *flag)
{
    fs->step.name = name;
    fs->step.timeout_us = timeout_us;
    fs->step.step = step_fn;
    fs->step.group = group;
    fs->step.on_expiry = on_expiry;
    fs->work_us = work_us;
    fs->total_us = total_us;
    fs->fail = 0;
    fs->flag = flag;
    fs->requires = 0;
}

static void setup(void)
{
    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    (void)den_startup_init(&s_startup);
}

static void test_panel_and_ata_together_then_the_rest(void)
{
    fake_step ata;
    fake_step panel;
    fake_step index;
    int panel_done = 0;
    int index_done = 0;
    uint32_t guard;

    setup();
    make(&ata, "ata", 2000000u, 3000u, 3000u, 0u, DEN_START_REFUSE, 0);
    make(&panel, "panel", 200000u, 5000u, 5000u, 0u, DEN_START_REFUSE, &panel_done);
    /* Group 1 is after the group-0 barrier: the index cannot run first even
     * when it is registered before... it is registered after, so this also
     * checks that the barrier is the group and not the order. */
    make(&index, "index", 1000000u, 2000u, 2000u, 1u, DEN_START_DEGRADE, &index_done);
    index.requires = &panel_done;

    DEN_CHECK_EQ(den_startup_add(&s_startup, &ata.step), DEN_OK);
    DEN_CHECK_EQ(den_startup_add(&s_startup, &panel.step), DEN_OK);
    DEN_CHECK_EQ(den_startup_add(&s_startup, &index.step), DEN_OK);

    for (guard = 0u; guard < 20u; guard++)
    {
        if (den_startup_poll(&s_startup, den_fake_time_read()) == DEN_OK)
        {
            break;
        }
    }

    DEN_CHECK_EQ(den_startup_outcome(&s_startup), DEN_START_OK);
    DEN_CHECK_EQ(panel_done, 1);
    DEN_CHECK_EQ(index_done, 1);
    DEN_CHECK(den_startup_failed_step(&s_startup) == 0);
}

static void test_a_refusal_stops_the_sequence(void)
{
    fake_step ata;
    fake_step panel;
    uint32_t guard;

    setup();
    make(&ata, "ata", 2000000u, 100u, 5000000u, 0u, DEN_START_REFUSE, 0);
    make(&panel, "panel", 200000u, 100u, 100u, 0u, DEN_START_REFUSE, 0);

    (void)den_startup_add(&s_startup, &ata.step);
    (void)den_startup_add(&s_startup, &panel.step);

    /* §10.9's limits are time, so the suite advances time: 100 ms per pass
     * against a 2 s limit means the refusal is arithmetic and not a race. */
    for (guard = 0u; guard < 60u; guard++)
    {
        if (den_startup_poll(&s_startup, den_fake_time_read()) == DEN_ERR_TIMEOUT)
        {
            break;
        }
        den_fake_time_advance(100000u);
    }
    DEN_CHECK_EQ(den_startup_outcome(&s_startup), DEN_START_REFUSED);
    DEN_CHECK_STR(den_startup_failed_step(&s_startup), "ata");

    /* Polling a refused sequence changes nothing; it does not try again. */
    {
        const uint32_t before = den_startup_polls(&s_startup);

        DEN_CHECK_EQ(den_startup_poll(&s_startup, den_fake_time_read()), DEN_ERR_TIMEOUT);
        DEN_CHECK_EQ(den_startup_polls(&s_startup), before);
    }
}

static void test_the_index_degrades_instead_of_refusing(void)
{
    fake_step ata;
    fake_step index;
    fake_step audio;
    uint32_t guard;
    int audio_done = 0;

    setup();
    make(&ata, "ata", 2000000u, 100u, 100u, 0u, DEN_START_REFUSE, 0);
    /* §10.9's last row: an index that cannot be opened is not a refusal,
     * because the music is still there. */
    make(&index, "index", 100000u, 100u, 4000000u, 1u, DEN_START_DEGRADE, 0);
    make(&audio, "audio", 400000u, 100u, 100u, 2u, DEN_START_REFUSE, &audio_done);

    (void)den_startup_add(&s_startup, &ata.step);
    (void)den_startup_add(&s_startup, &index.step);
    (void)den_startup_add(&s_startup, &audio.step);

    for (guard = 0u; guard < 60u; guard++)
    {
        if (den_startup_poll(&s_startup, den_fake_time_read()) == DEN_OK)
        {
            break;
        }
        den_fake_time_advance(40000u);
    }
    DEN_CHECK_EQ(den_startup_outcome(&s_startup), DEN_START_DEGRADED);
    DEN_CHECK_STR(den_startup_failed_step(&s_startup), "index");
    DEN_CHECK_EQ(audio_done, 1); /* the sequence carried on */
}

static void test_the_order_is_checked_not_agreed(void)
{
    fake_step late;
    fake_step early;

    setup();
    make(&late, "index", 1000u, 0u, 0u, 2u, DEN_START_REFUSE, 0);
    make(&early, "panel", 1000u, 0u, 0u, 0u, DEN_START_REFUSE, 0);

    DEN_CHECK_EQ(den_startup_add(&s_startup, &late.step), DEN_OK);
    DEN_CHECK_EQ(den_startup_add(&s_startup, &early.step), DEN_ERR_ARGUMENT);
}

static void test_a_step_that_overruns_its_limit_is_not_done(void)
{
    fake_step slow;

    setup();
    /* The pre-call check is passed at time 0; the step then spends 2 ms inside
     * a 1 ms limit and returns success. The header promises the limit is
     * checked on the way out too, so success at 2 ms is a refusal, not a done
     * step that happens to be late. */
    make(&slow, "slow", 1000u, 2000u, 2000u, 0u, DEN_START_REFUSE, 0);
    DEN_CHECK_EQ(den_startup_add(&s_startup, &slow.step), DEN_OK);

    DEN_CHECK_EQ(den_startup_poll(&s_startup, den_fake_time_read()),
                 DEN_ERR_TIMEOUT);
    DEN_CHECK_EQ(den_startup_outcome(&s_startup), DEN_START_REFUSED);
    DEN_CHECK_STR(den_startup_failed_step(&s_startup), "slow");
}

static void test_a_zero_limit_is_refused_at_add(void)
{
    fake_step unbounded;

    setup();
    /* §10.9 gives every waiting step a limit. Silence is not a bound, and the
     * engine cannot tell "no limit stated" from "finished" once it runs. */
    make(&unbounded, "unbounded", 0u, 0u, 0u, 0u, DEN_START_REFUSE, 0);
    DEN_CHECK_EQ(den_startup_add(&s_startup, &unbounded.step),
                 DEN_ERR_ARGUMENT);
}

static void test_an_immediate_failure_uses_the_same_class(void)
{
    fake_step ata;
    uint32_t guard;

    setup();
    make(&ata, "ata", 2000000u, 0u, 0u, 0u, DEN_START_REFUSE, 0);
    ata.fail = 1;
    (void)den_startup_add(&s_startup, &ata.step);

    for (guard = 0u; guard < 4u; guard++)
    {
        if (den_startup_poll(&s_startup, den_fake_time_read()) == DEN_ERR_TIMEOUT)
        {
            break;
        }
    }
    DEN_CHECK_EQ(den_startup_outcome(&s_startup), DEN_START_REFUSED);
    DEN_CHECK_STR(den_startup_failed_step(&s_startup), "ata");
}

static void test_a_step_that_needs_several_polls(void)
{
    fake_step panel;
    uint32_t guard;

    setup();
    /* 5 polls of 1 ms, each inside a 10 ms limit. */
    make(&panel, "panel", 10000u, 1000u, 5000u, 0u, DEN_START_REFUSE, 0);
    (void)den_startup_add(&s_startup, &panel.step);

    for (guard = 0u; guard < 10u; guard++)
    {
        if (den_startup_poll(&s_startup, den_fake_time_read()) == DEN_OK)
        {
            break;
        }
    }
    DEN_CHECK_EQ(den_startup_outcome(&s_startup), DEN_START_OK);
    DEN_CHECK(den_startup_polls(&s_startup) >= 5u);
}

static void test_null_and_empty(void)
{
    den_startup empty;

    DEN_CHECK_EQ(den_startup_init(0), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_startup_init(&empty), DEN_OK);
    DEN_CHECK_EQ(den_startup_poll(&empty, 0u), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_startup_outcome(0), DEN_START_RUNNING);
    DEN_CHECK_EQ(den_startup_finished(&empty), 0);
    DEN_CHECK(den_startup_failed_step(&empty) == 0);
}

int main(void)
{
    test_panel_and_ata_together_then_the_rest();
    test_a_refusal_stops_the_sequence();
    test_the_index_degrades_instead_of_refusing();
    test_the_order_is_checked_not_agreed();
    test_a_step_that_overruns_its_limit_is_not_done();
    test_a_zero_limit_is_refused_at_add();
    test_an_immediate_failure_uses_the_same_class();
    test_a_step_that_needs_several_polls();
    test_null_and_empty();
    return den_check_report("startup");
}
