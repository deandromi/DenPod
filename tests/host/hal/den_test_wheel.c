/* den_test_wheel.c — the click wheel, decoded.
 *
 * §1.2: polled once per pass, no interrupt. §6.4's six meanings — direction,
 * centre, play, menu, hold, and the click that the centre is — decoded and
 * nothing else: no acceleration, no row, no selection. §6.2 is frozen and this
 * file must not be able to express it.
 */
#include "den_check.h"

#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_time.h"
#include "den_wheel.h"

static den_wheel        s_wheel;
static den_wheel_event  s_event;

static void setup(void)
{
    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    den_fake_wheel_reset();
    (void)den_wheel_init(&s_wheel, den_fake_wheel_read);
    /* The first poll only establishes the phase; it is not a tick. */
    (void)den_wheel_poll(&s_wheel, &s_event);
}

static void settle(uint32_t us)
{
    den_fake_time_advance(us);
}

static void one_detent(int direction)
{
    int i;

    for (i = 0; i < 4; i++)
    {
        den_fake_wheel_quarter(direction);
        (void)den_wheel_poll(&s_wheel, &s_event);
    }
}

static void test_still(void)
{
    setup();
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 0);
    DEN_CHECK_EQ(s_event.dir, DEN_WHEEL_DIR_NONE);
    DEN_CHECK_EQ(s_event.delta, 0);
    DEN_CHECK_EQ(s_event.pressed, 0u);
    DEN_CHECK_EQ(s_event.hold, 0u);
}

static void test_direction(void)
{
    setup();
    one_detent(+1);
    DEN_CHECK_EQ(s_event.turns, 1);
    DEN_CHECK_EQ(s_event.dir, DEN_WHEEL_DIR_DOWN);

    setup();
    one_detent(-1);
    DEN_CHECK_EQ(s_event.turns, -1);
    DEN_CHECK_EQ(s_event.dir, DEN_WHEEL_DIR_UP);
}

static void test_a_turn_split_across_passes(void)
{
    /* Two transitions in one pass and two in the next still make one detent,
     * which is the whole reason the quarter steps are kept. */
    setup();
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 0);
    DEN_CHECK_EQ(s_event.delta, 0);

    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 1);
    DEN_CHECK_EQ(s_event.delta, 1);
}

static void test_a_turn_collapsed_into_one_sample(void)
{
    /* A whole detent between two polls is invisible, and that is a property of
     * §1.2 rather than a bug: it is why the poll interval is measured (the
     * measurement build reports it) and why §6.2's ceiling exists. Recording it
     * here means nobody "fixes" the decoder into inventing a tick it never saw. */
    setup();
    den_fake_wheel_turn(1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 0);
    DEN_CHECK_EQ(s_event.delta, 0);
}

static void test_bounce_is_not_a_tick(void)
{
    /* A pair two steps apart is not something one turn can produce, so it
     * decodes as nothing rather than as a quarter step in one direction. */
    setup();
    den_fake_wheel_set_phase(0u);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_set_phase(3u); /* 00 -> 11: two bits, not one */
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 0);
    DEN_CHECK_EQ(s_event.delta, 0);
}

static void test_button_debounce_and_edge(void)
{
    setup();
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 1);

    /* The window starts when the change is *observed*, not when the switch
     * moved: a polled input cannot know that the contact closed between two
     * passes. So the first poll after the press opens the window. */
    (void)den_wheel_poll(&s_wheel, &s_event);
    settle(DEN_WHEEL_DEBOUNCE_US - 1u);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.pressed, 0u); /* not still long enough to be a press */
    DEN_CHECK_EQ(s_event.down, 0u);

    settle(1u);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.pressed, DEN_WHEEL_BTN_CENTRE);
    DEN_CHECK_EQ(s_event.down, DEN_WHEEL_BTN_CENTRE);

    settle(DEN_WHEEL_DEBOUNCE_US);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.pressed, 0u); /* held, not pressed again */
    DEN_CHECK_EQ(s_event.down, DEN_WHEEL_BTN_CENTRE);

    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 0);
    (void)den_wheel_poll(&s_wheel, &s_event); /* the window opens here */
    settle(DEN_WHEEL_DEBOUNCE_US);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.down, 0u);
    DEN_CHECK_EQ(s_event.pressed, 0u); /* a release is not a press */
}

static void test_every_button(void)
{
    setup();
    den_fake_wheel_press(DEN_WHEEL_RAW_PLAY | DEN_WHEEL_RAW_MENU, 1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    settle(DEN_WHEEL_DEBOUNCE_US);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.pressed, (DEN_WHEEL_BTN_PLAY | DEN_WHEEL_BTN_MENU));
    DEN_CHECK_EQ(s_event.turns, 0); /* a press is not a turn */
}

static void test_hold(void)
{
    setup();
    DEN_CHECK_EQ(s_event.hold, 0u);
    den_fake_wheel_press(DEN_WHEEL_RAW_HOLD, 1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    settle(DEN_WHEEL_DEBOUNCE_US);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.hold, 1u);
    DEN_CHECK_EQ(s_event.hold_changed, 1u);

    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.hold_changed, 0u); /* the change is reported once */
}

static void test_delta_accumulates_and_resets(void)
{
    setup();
    one_detent(+1);
    one_detent(+1);
    DEN_CHECK_EQ(s_event.delta, 2);
    one_detent(-1);
    DEN_CHECK_EQ(s_event.delta, 1);
    den_wheel_reset_delta(&s_wheel);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.delta, 0);
}

static void test_saturation(void)
{
    /* Past the limit the delta stops rather than wrapping: a wrap would show a
     * hard flick as a turn the other way, which is the one wrong answer a
     * person would notice. The accumulator is clamped at ±32767 ticks. */
    long i;

    setup();
    for (i = 0; i < (long)DEN_WHEEL_DELTA_LIMIT + 10; i++)
    {
        one_detent(+1);
    }
    DEN_CHECK_EQ(s_event.delta, DEN_WHEEL_DELTA_LIMIT);
}

static void test_no_reader(void)
{
    den_wheel wheel;

    DEN_CHECK_EQ(den_wheel_init(&wheel, 0), DEN_ERR_INVALID);
    DEN_CHECK_EQ(den_wheel_poll(0, &s_event), DEN_ERR_INVALID);
    DEN_CHECK_EQ(den_wheel_poll(&s_wheel, 0), DEN_ERR_INVALID);
    wheel.read = 0;
    DEN_CHECK_EQ(den_wheel_poll(&wheel, &s_event), DEN_ERR_NOT_READY);
}

static void test_prev_and_next(void)
{
    /* §6.1: "Everything else is five buttons." Prev and next are contacts the
     * raw word carries; they debounce like the other three, and what they
     * *mean* is §6.4's matrix — the consumer's, not this file's. */
    setup();
    den_fake_wheel_press(DEN_WHEEL_RAW_PREV, 1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    settle(DEN_WHEEL_DEBOUNCE_US);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.pressed, DEN_WHEEL_BTN_PREV);
    DEN_CHECK_EQ(s_event.down, DEN_WHEEL_BTN_PREV);

    den_fake_wheel_press(DEN_WHEEL_RAW_NEXT, 1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    settle(DEN_WHEEL_DEBOUNCE_US);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.pressed, DEN_WHEEL_BTN_NEXT);
    DEN_CHECK_EQ(s_event.down, (uint8_t)(DEN_WHEEL_BTN_PREV | DEN_WHEEL_BTN_NEXT));
    DEN_CHECK_EQ(s_event.turns, 0); /* a press is not a turn */
}

static void test_the_remainder_decays(void)
{
    /* The mechanism of §6.2's noise floor: sub-detent movement that sits
     * still past the caller's window is discarded, so a wheel nobody is
     * touching cannot random-walk its way into a tick. The window is an
     * argument because the number is a decision about feel, and that belongs
     * above this file. */
    setup();
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);

    /* one microsecond short of the window: the three quarters survive */
    settle(999999u);
    (void)den_wheel_expire(&s_wheel, 1000000u);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 1);

    /* past it: three quarters decay, and the next quarter is the first of a
     * fresh detent rather than the fourth of a stale one */
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    settle(1000000u);
    (void)den_wheel_expire(&s_wheel, 1000000u);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 0);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    den_fake_wheel_quarter(+1);
    (void)den_wheel_poll(&s_wheel, &s_event);
    DEN_CHECK_EQ(s_event.turns, 1);

    DEN_CHECK_EQ(den_wheel_expire(0, 1000000u), DEN_ERR_INVALID);
}

int main(void)
{
    test_still();
    test_direction();
    test_a_turn_split_across_passes();
    test_a_turn_collapsed_into_one_sample();
    test_bounce_is_not_a_tick();
    test_button_debounce_and_edge();
    test_every_button();
    test_hold();
    test_delta_accumulates_and_resets();
    test_saturation();
    test_no_reader();
    test_prev_and_next();
    test_the_remainder_decays();
    return den_check_report("wheel");
}
