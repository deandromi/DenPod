/* den_test_input.c — the wheel as events: §6.2's curve, §6.6's hold.
 *
 * Every expectation below is hand-computed against the constants in
 * den_input.h, with the fake clock stepped pass by pass: a tick lands on the
 * pass where its fourth quarter is decoded, which is the model the
 * measurement build uses and the only honest one for a polled wheel (§1.2).
 *
 * The five buttons and the switch pass through the wheel HAL's debounce, so
 * their cases here are about §6.6's gate, not about the switch itself. The
 * debounce window opens when a change is *observed* by a poll — a polled
 * input cannot know when the contact actually moved — which is why every
 * press below is followed by an observation poll and then the settle.
 *
 * These numbers are `tested` (§14.5): a Mac against the fake wheel. The feel
 * constants the curve is pinned to are unconfirmed until a device tunes them,
 * and the suite says so where it leans on one.
 */
#include "den_check.h"

#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_input.h"
#include "den_time.h"
#include "den_wheel.h"

static den_input       s_input;
static den_input_event s_event;

static void setup(void)
{
    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    den_fake_wheel_reset();
    (void)den_input_init(&s_input, den_fake_wheel_read);
    /* The first poll establishes the wheel's phase; it is not a tick. */
    (void)den_input_poll(&s_input, &s_event);
}

/* One quarter of a detent, then a pass `us` later: the movement waits for the
 * poll, which is the unkind ordering — the kind one proves nothing. */
static void quarter_pass(int direction, uint32_t us)
{
    den_fake_wheel_quarter(direction);
    den_fake_time_advance(us);
    (void)den_input_poll(&s_input, &s_event);
}

static void turn(int direction, uint32_t us_per_pass, int ticks)
{
    int i;

    for (i = 0; i < (ticks * 4); i++)
    {
        quarter_pass(direction, us_per_pass);
    }
}

/* A quiet pass: the clock moves, the wheel does not. */
static void quiet_pass(uint32_t us)
{
    den_fake_time_advance(us);
    (void)den_input_poll(&s_input, &s_event);
}

/* A contact change, observed and then settled: the event is reported by the
 * poll after the debounce window, which is the earliest a polled input can
 * know about it. */
static void press(uint32_t raw_mask, int down)
{
    den_fake_wheel_press(raw_mask, down);
    (void)den_input_poll(&s_input, &s_event); /* the window opens here */
    quiet_pass(DEN_WHEEL_DEBOUNCE_US);
}

static void test_still(void)
{
    setup();
    quiet_pass(20000u);
    DEN_CHECK_EQ(s_event.rows, 0);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.hold_changed, 0u);
    DEN_CHECK_EQ(s_event.ladder, 0u);
    DEN_CHECK_EQ(den_input_window_rows(&s_input), 0u);
}

static void test_a_slow_turn_moves_a_row_at_a_time(void)
{
    int tick;

    /* §6.2: "A slow turn moves a row at a time." Three and a third ticks per
     * second is deliberately slow; the window never holds more than two, so
     * the curve stays at its knee of one row per tick. */
    setup();
    for (tick = 0; tick < 6; tick++)
    {
        int q;

        for (q = 0; q < 4; q++)
        {
            quarter_pass(+1, 75000u);
        }
        DEN_CHECK_EQ(s_event.rows, 1);
        DEN_CHECK_EQ(s_event.ladder, 0u);
    }
    DEN_CHECK_EQ(den_input_window_rows(&s_input), 2u);
}

static void test_rows_grow_with_speed_and_not_in_steps(void)
{
    int pass_no;
    int tick = 0;

    /* Twelve and a half ticks per second: past the knee on the fifth tick,
     * at which point the curve earns an eighth of a row more per tick. The
     * eighth itself is invisible for a while — that is the point: a stepped
     * multiplier would floor it away forever, and the carried fraction makes
     * it surface as the second row on the ninth tick. */
    setup();
    for (pass_no = 1; pass_no <= 36; pass_no++)
    {
        quarter_pass(+1, 20000u);
        if ((pass_no % 4) == 0)
        {
            tick++;
            if (tick == 4)
            {
                DEN_CHECK_EQ(s_event.rows, 1); /* c == 4: still at the knee */
            }
            if (tick == 5)
            {
                DEN_CHECK_EQ(s_event.rows, 1); /* 1.125 rows: carried, not rounded away */
            }
            if (tick == 8)
            {
                DEN_CHECK_EQ(s_event.rows, 1); /* 1.25 rows per tick, still one */
                DEN_CHECK_EQ(den_input_window_rows(&s_input), 6u);
            }
            if (tick == 9)
            {
                DEN_CHECK_EQ(s_event.rows, 2); /* the carried fraction surfaces */
                DEN_CHECK_EQ(den_input_window_rows(&s_input), 7u);
                /* §6.2: "appears once the wheel covers more than six rows in
                 * under 400 milliseconds" — the ladder's own threshold. */
                DEN_CHECK_EQ(s_event.ladder, 1u);
            }
        }
    }
}

static void test_the_ceiling(void)
{
    int pass_no;
    int tick = 0;

    /* Fifty ticks per second: the curve reaches its ceiling of three rows per
     * tick and stops there, no matter how long the flick keeps going. That
     * cap is §6.2's overshoot guarantee, and this is its arithmetic. */
    setup();
    for (pass_no = 1; pass_no <= 200; pass_no++)
    {
        quarter_pass(+1, 5000u);
        if ((pass_no % 4) == 0)
        {
            tick++;
            DEN_CHECK(s_event.rows >= 1);
            DEN_CHECK(s_event.rows <= 3);
            if (tick >= 21)
            {
                DEN_CHECK_EQ(s_event.rows, 3);
                DEN_CHECK_EQ(s_event.ladder, 1u);
            }
        }
    }
}

static void test_a_reversal_resets_immediately(void)
{
    setup();
    turn(+1, 5000u, 30); /* fast: three rows per tick */
    DEN_CHECK_EQ(s_event.rows, 3);

    /* §6.2: "A reversal resets the acceleration immediately. Turning back is
     * almost always fine adjustment, and it should behave like one." One row
     * back, exactly, no matter how fast the burst it interrupted was. */
    turn(-1, 5000u, 1);
    DEN_CHECK_EQ(s_event.rows, -1);

    /* and the curve builds again from that fresh start */
    turn(-1, 5000u, 10);
    DEN_CHECK(s_event.rows <= -1);
    DEN_CHECK(s_event.rows >= -3);
    DEN_CHECK_EQ(s_event.ladder, 1u);
}

static void test_no_momentum_and_the_ladder_expires(void)
{
    int i;

    /* §6.2: "Momentum: none. The list stops when the wheel stops." Rows are
     * emitted on ticks and on nothing else, and 400 ms after the last one the
     * window is empty and the ladder is gone with it. */
    setup();
    turn(+1, 5000u, 30);
    DEN_CHECK_EQ(s_event.rows, 3);

    for (i = 0; i < 30; i++)
    {
        quiet_pass(20000u);
        DEN_CHECK_EQ(s_event.rows, 0);
    }
    DEN_CHECK_EQ(den_input_window_rows(&s_input), 0u);
    DEN_CHECK_EQ(s_event.ladder, 0u);
}

static void test_the_noise_floor_is_low(void)
{
    int i;

    /* (a) The drip: one quarter every 1.1 seconds never completes a detent,
     * because each one decays before the next arrives. A wheel leaking like
     * this on a table moves nothing at all — §6.2's "selection crawls" is
     * exactly what must not happen. */
    setup();
    for (i = 0; i < 8; i++)
    {
        quarter_pass(+1, 1100000u);
        DEN_CHECK_EQ(s_event.rows, 0);
    }
    DEN_CHECK_EQ(den_input_window_rows(&s_input), 0u);

    /* (b) The deliberate turn: a detent completed in 400 ms, slower than any
     * thumb needs to go, and the floor never eats it ("a slow deliberate turn
     * must never be eaten by it"). */
    setup();
    for (i = 0; i < 4; i++)
    {
        quarter_pass(+1, 100000u);
    }
    DEN_CHECK_EQ(s_event.rows, 1);

    /* (c) A detent abandoned three quarters in is discarded, not banked: the
     * movement after the pause is the first of a fresh detent, not the fourth
     * of a stale one. */
    setup();
    quarter_pass(+1, 100000u);
    quarter_pass(+1, 100000u);
    quarter_pass(+1, 100000u);
    quiet_pass(1100000u); /* the wheel lies still: the three quarters decay */
    quarter_pass(+1, 100000u);
    DEN_CHECK_EQ(s_event.rows, 0);
    quarter_pass(+1, 100000u);
    quarter_pass(+1, 100000u);
    quarter_pass(+1, 100000u);
    DEN_CHECK_EQ(s_event.rows, 1);
}

static void test_hold_blocks_everything(void)
{
    setup();

    /* the switch, debounced like a button and reported on its own edges */
    press(DEN_WHEEL_RAW_HOLD, 1);
    DEN_CHECK_EQ(s_event.hold, 1u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);
    quiet_pass(20000u);
    DEN_CHECK_EQ(s_event.hold_changed, 0u); /* the change is reported once */

    /* §6.6: "The hold switch blocks the wheel and every button" — a turned
     * wheel produces no rows, no history, no ladder. */
    turn(+1, 5000u, 10);
    DEN_CHECK_EQ(s_event.rows, 0);
    DEN_CHECK_EQ(s_event.ladder, 0u);
    DEN_CHECK_EQ(den_input_window_rows(&s_input), 0u);

    /* a centre press under hold is nothing at all */
    press(DEN_WHEEL_RAW_CENTRE, 1);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);

    /* hold comes off while the button is still down: the flip reports nothing
     * else, and the blocked button stays suppressed until its real release */
    press(DEN_WHEEL_RAW_HOLD, 0);
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);
    DEN_CHECK_EQ(s_event.rows, 0);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);

    /* another button behaves normally, but Centre must not be adopted as a
     * fresh down state on the next pass */
    press(DEN_WHEEL_RAW_PLAY, 1);
    DEN_CHECK_EQ(s_event.pressed, DEN_INPUT_BTN_PLAY);
    DEN_CHECK_EQ(s_event.down, DEN_INPUT_BTN_PLAY);

    /* once Centre is really released it clears the block; a fresh press then
     * behaves normally again */
    press(DEN_WHEEL_RAW_CENTRE, 0);
    DEN_CHECK_EQ(s_event.down, DEN_INPUT_BTN_PLAY);
    press(DEN_WHEEL_RAW_CENTRE, 1);
    DEN_CHECK_EQ(s_event.pressed, DEN_INPUT_BTN_CENTRE);
    DEN_CHECK_EQ(s_event.down, (uint8_t)(DEN_INPUT_BTN_CENTRE | DEN_INPUT_BTN_PLAY));
}

static void test_a_button_released_under_hold_leaves_no_stale_block(void)
{
    setup();

    press(DEN_WHEEL_RAW_HOLD, 1);
    DEN_CHECK_EQ(s_event.hold, 1u);

    /* Centre pressed and released entirely under Hold: both passes are
     * blocked, and the release is real — the button is up. */
    press(DEN_WHEEL_RAW_CENTRE, 1);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);
    press(DEN_WHEEL_RAW_CENTRE, 0);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);

    /* Hold comes off with every button up. The block list is reconciled with
     * the buttons really down at the flip, not ORed forward: a released
     * button keeps no stale bit past it (H3), so no later pass can inherit a
     * block this button never earned. The check is on the service's own
     * state because the stale bit is the defect; the per-pass clear below
     * the flip used to mask it before it could swallow an edge. */
    press(DEN_WHEEL_RAW_HOLD, 0);
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);
    DEN_CHECK_EQ(s_input.blocked_down, 0u);

    /* The fresh press after the flip fires normally. */
    press(DEN_WHEEL_RAW_CENTRE, 1);
    DEN_CHECK_EQ(s_event.pressed, DEN_INPUT_BTN_CENTRE);
    DEN_CHECK_EQ(s_event.down, DEN_INPUT_BTN_CENTRE);
}

static void test_a_button_down_on_the_flip_pass_stays_blocked_until_release(void)
{
    setup();

    press(DEN_WHEEL_RAW_HOLD, 1);
    DEN_CHECK_EQ(s_event.hold, 1u);

    /* Hold comes off and Centre goes down between the same two polls, so the
     * debounce settles both on one pass: the flip pass carries Centre's
     * edge. §6.6: the flipping pass reports the flip and nothing else. */
    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 0);
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 1);
    (void)den_input_poll(&s_input, &s_event); /* observes the word; not settled */
    DEN_CHECK_EQ(s_event.hold, 1u);
    quiet_pass(DEN_WHEEL_DEBOUNCE_US);        /* settles: the flip pass */
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);

    /* The button that went down on the flip pass is not adopted as a fresh
     * down state on the next pass: it stays suppressed until its real
     * release, so no Menu hold §6.6 forbids can start from it. */
    quiet_pass(20000u);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.down, 0u);

    /* The real release clears the block... */
    press(DEN_WHEEL_RAW_CENTRE, 0);
    DEN_CHECK_EQ(s_event.down, 0u);

    /* ...and a fresh press afterwards fires normally. */
    press(DEN_WHEEL_RAW_CENTRE, 1);
    DEN_CHECK_EQ(s_event.pressed, DEN_INPUT_BTN_CENTRE);
    DEN_CHECK_EQ(s_event.down, DEN_INPUT_BTN_CENTRE);
}

static void test_a_tick_on_the_flipping_pass_is_dropped(void)
{
    setup();

    /* hold on, and three quarters of a detent banked under it */
    press(DEN_WHEEL_RAW_HOLD, 1);
    quarter_pass(+1, 5000u);
    quarter_pass(+1, 5000u);
    quarter_pass(+1, 5000u);

    /* the fourth quarter is decoded on the very pass where hold comes off:
     * that tick cannot be attributed to either state of the switch, so it is
     * dropped — the flipping pass reports the flip and nothing else */
    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 0);
    (void)den_input_poll(&s_input, &s_event); /* observes the change */
    den_fake_wheel_quarter(+1);
    quiet_pass(DEN_WHEEL_DEBOUNCE_US);
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);
    DEN_CHECK_EQ(s_event.rows, 0);

    /* the wheel then resumes as a fresh burst: one row per tick again */
    turn(+1, 5000u, 1);
    DEN_CHECK_EQ(s_event.rows, 1);
}

static int32_t rows_magnitude(int32_t rows)
{
    return (rows < 0) ? -rows : rows;
}

/* The fractional-speed curve, in one direction: the expectations are the
 * hand-computed positive-direction ones, read as magnitudes, so the two
 * directions are pinned to the same quantization of the same continuous
 * rate — the extra row surfaces on the ninth tick either way, and the
 * ladder (more than six rows in the window) fires on that tick either way. */
static void fractional_case(int direction)
{
    int pass_no;
    int tick = 0;

    setup();
    for (pass_no = 1; pass_no <= 36; pass_no++)
    {
        quarter_pass(direction, 20000u);
        if ((pass_no % 4) == 0)
        {
            tick++;
            if (direction > 0)
            {
                DEN_CHECK(s_event.rows > 0);
            }
            else
            {
                DEN_CHECK(s_event.rows < 0);
            }
            if (tick == 4)
            {
                DEN_CHECK_EQ(rows_magnitude(s_event.rows), 1);
                DEN_CHECK_EQ(s_event.ladder, 0u);
            }
            if (tick == 5)
            {
                DEN_CHECK_EQ(rows_magnitude(s_event.rows), 1); /* carried, not spent early */
            }
            if (tick == 8)
            {
                DEN_CHECK_EQ(rows_magnitude(s_event.rows), 1);
                DEN_CHECK_EQ(den_input_window_rows(&s_input), 6u);
                DEN_CHECK_EQ(s_event.ladder, 0u);
            }
            if (tick == 9)
            {
                DEN_CHECK_EQ(rows_magnitude(s_event.rows), 2);
                DEN_CHECK_EQ(den_input_window_rows(&s_input), 7u);
                DEN_CHECK_EQ(s_event.ladder, 1u);
            }
        }
    }
}

static void test_rows_grow_the_same_way_up_the_list(void)
{
    fractional_case(+1);
    fractional_case(-1);
}

static void test_the_ceiling_in_reverse(void)
{
    int pass_no;
    int tick = 0;

    /* The ceiling mirrored: fifty ticks per second up-list reaches the same
     * three rows per tick and stops there, negative. */
    setup();
    for (pass_no = 1; pass_no <= 200; pass_no++)
    {
        quarter_pass(-1, 5000u);
        if ((pass_no % 4) == 0)
        {
            tick++;
            DEN_CHECK(s_event.rows <= -1);
            DEN_CHECK(s_event.rows >= -3);
            if (tick >= 21)
            {
                DEN_CHECK_EQ(s_event.rows, -3);
                DEN_CHECK_EQ(s_event.ladder, 1u);
            }
        }
    }
}

static void test_a_reversal_after_a_negative_fractional_burst(void)
{
    int pass_no;

    /* Eight ticks up-list at fractional speed end with a carried fraction
     * and the ladder up. One tick back is fine adjustment, exactly one row,
     * whatever the burst it interrupted had earned. */
    setup();
    for (pass_no = 1; pass_no <= 32; pass_no++)
    {
        quarter_pass(-1, 20000u);
    }
    DEN_CHECK_EQ(s_event.rows, -1);

    turn(+1, 5000u, 1);
    DEN_CHECK_EQ(s_event.rows, 1);
    DEN_CHECK_EQ(s_event.ladder, 0u);
}

static void test_a_partial_detent_banked_under_hold_is_dropped(void)
{
    int i;

    /* Three quarters-decoded under Hold are blocked movement, not a banked
     * start: when Hold comes off on a quiet pass (no quarter on the flip,
     * so nothing drains the remainder), the next single quarter must not
     * complete the blocked detent. A full fresh detent is needed. */
    setup();
    press(DEN_WHEEL_RAW_HOLD, 1);
    DEN_CHECK_EQ(s_event.hold, 1u);

    for (i = 0; i < 3; i++)
    {
        quarter_pass(+1, 5000u);
    }
    DEN_CHECK_EQ(s_event.rows, 0);

    press(DEN_WHEEL_RAW_HOLD, 0);
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);
    DEN_CHECK_EQ(s_event.rows, 0);

    quarter_pass(+1, 5000u);
    DEN_CHECK_EQ(s_event.rows, 0); /* not the fourth quarter of a blocked detent */

    for (i = 0; i < 3; i++)
    {
        quarter_pass(+1, 5000u);
    }
    DEN_CHECK_EQ(s_event.rows, 1); /* a full fresh detent after the flip */
}

static void test_a_partial_detent_banked_before_hold_is_dropped(void)
{
    int i;

    /* The same remainder, banked just before Hold engages and released
     * again within the noise-floor window: the flips drop it either way. */
    setup();
    for (i = 0; i < 3; i++)
    {
        quarter_pass(+1, 5000u);
    }
    DEN_CHECK_EQ(s_event.rows, 0);

    press(DEN_WHEEL_RAW_HOLD, 1);
    press(DEN_WHEEL_RAW_HOLD, 0);
    DEN_CHECK_EQ(s_event.hold, 0u);
    DEN_CHECK_EQ(s_event.rows, 0);

    quarter_pass(+1, 5000u);
    DEN_CHECK_EQ(s_event.rows, 0);

    for (i = 0; i < 3; i++)
    {
        quarter_pass(+1, 5000u);
    }
    DEN_CHECK_EQ(s_event.rows, 1);
}

static void test_the_five_buttons(void)
{
    static const struct
    {
        uint32_t raw;
        uint8_t  button;
    } k_five[5] = {
        { DEN_WHEEL_RAW_CENTRE, DEN_INPUT_BTN_CENTRE },
        { DEN_WHEEL_RAW_PLAY,   DEN_INPUT_BTN_PLAY },
        { DEN_WHEEL_RAW_MENU,   DEN_INPUT_BTN_MENU },
        { DEN_WHEEL_RAW_PREV,   DEN_INPUT_BTN_PREV },
        { DEN_WHEEL_RAW_NEXT,   DEN_INPUT_BTN_NEXT },
    };
    int i;

    /* §6.1: "Everything else is five buttons." Each one: an edge on the press,
     * state while held, no edge on the release, and no rows ever. */
    for (i = 0; i < 5; i++)
    {
        setup();
        press(k_five[i].raw, 1);
        DEN_CHECK_EQ(s_event.pressed, k_five[i].button);
        DEN_CHECK_EQ(s_event.down, k_five[i].button);
        DEN_CHECK_EQ(s_event.rows, 0);

        quiet_pass(DEN_WHEEL_DEBOUNCE_US);
        DEN_CHECK_EQ(s_event.pressed, 0u); /* held, not pressed again */
        DEN_CHECK_EQ(s_event.down, k_five[i].button);

        press(k_five[i].raw, 0);
        DEN_CHECK_EQ(s_event.pressed, 0u); /* a release is not a press */
        DEN_CHECK_EQ(s_event.down, 0u);
    }
}

static void test_the_sign_is_the_list_direction(void)
{
    setup();
    turn(+1, 75000u, 1);
    DEN_CHECK_EQ(s_event.rows, 1); /* forward: later in the list */
    turn(-1, 75000u, 1);
    DEN_CHECK_EQ(s_event.rows, -1); /* back: earlier in the list */
}

static void test_a_faster_pass_evicts_the_oldest(void)
{
    int pass_no;

    /* A burst whose passes outrun the ring's capacity: the oldest live entry
     * is evicted rather than the window growing without bound, and the
     * eviction must leave the sums exact and the ceiling in force. */
    setup();
    for (pass_no = 0; pass_no < 400; pass_no++)
    {
        quarter_pass(+1, 1000u);
        if ((pass_no % 4) == 3)
        {
            DEN_CHECK(s_event.rows >= 1);
            DEN_CHECK(s_event.rows <= 3);
        }
    }
    DEN_CHECK_EQ(s_event.ladder, 1u);
    /* 96 live entries at three rows each is the bound the eviction maintains */
    DEN_CHECK(den_input_window_rows(&s_input) <= 288u);
}

static void test_errors(void)
{
    den_input zero;

    DEN_CHECK_EQ(den_input_init(0, den_fake_wheel_read), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_input_init(&zero, 0), DEN_ERR_ARGUMENT);
    setup();
    DEN_CHECK_EQ(den_input_poll(0, &s_event), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_input_poll(&s_input, 0), DEN_ERR_ARGUMENT);

    /* a service that was never given a reader refuses rather than crashing */
    zero.wheel.read = 0;
    DEN_CHECK_EQ(den_input_poll(&zero, &s_event), DEN_ERR_STATE);
    DEN_CHECK_EQ(den_input_window_rows(0), 0u);
}

int main(void)
{
    test_still();
    test_a_slow_turn_moves_a_row_at_a_time();
    test_rows_grow_with_speed_and_not_in_steps();
    test_the_ceiling();
    test_a_reversal_resets_immediately();
    test_no_momentum_and_the_ladder_expires();
    test_the_noise_floor_is_low();
    test_hold_blocks_everything();
    test_a_button_released_under_hold_leaves_no_stale_block();
    test_a_button_down_on_the_flip_pass_stays_blocked_until_release();
    test_a_tick_on_the_flipping_pass_is_dropped();
    test_rows_grow_the_same_way_up_the_list();
    test_the_ceiling_in_reverse();
    test_a_reversal_after_a_negative_fractional_burst();
    test_a_partial_detent_banked_under_hold_is_dropped();
    test_a_partial_detent_banked_before_hold_is_dropped();
    test_the_five_buttons();
    test_the_sign_is_the_list_direction();
    test_a_faster_pass_evicts_the_oldest();
    test_errors();
    return den_check_report("input");
}
