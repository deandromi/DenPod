/* den_test_bar.c — the delta as a bar, and the assertion behind it.
 *
 * §3.2 allows exactly one thing on a panel from an agent: a diagnostic pattern.
 * This is that, and the property it exists to prove is countable rather than
 * aesthetic: one pixel column per event, so a test of §6.7's latency has a
 * pixel that changes and a count that says how many did.
 */
#include "den_check.h"

#include "den_wheel_bar.h"

#define W 64u
#define H 24u

static uint16_t     s_canvas[W * H];
static den_wheel_bar s_bar;

#define INK   0xF800u /* red, as a number a test can find */
#define PAPER 0x0000u

static void setup(void)
{
    uint32_t i;

    for (i = 0u; i < (W * H); i++)
    {
        s_canvas[i] = 0xDEADu; /* nothing may be left untouched when it should be painted */
    }
    DEN_CHECK_EQ(den_wheel_bar_init(&s_bar, s_canvas, W, H, W, INK, PAPER), DEN_OK);
}

static uint16_t at(uint16_t column, uint16_t row)
{
    return s_canvas[(uint32_t)row * W + column];
}

static void test_init_and_band(void)
{
    uint16_t rows;

    setup();
    rows = s_bar.rows;
    DEN_CHECK(rows > 0u);
    DEN_CHECK(den_wheel_bar_init(0, s_canvas, W, H, W, INK, PAPER) == DEN_ERR_ARGUMENT);
    DEN_CHECK(den_wheel_bar_init(&s_bar, 0, W, H, W, INK, PAPER) == DEN_ERR_ARGUMENT);
    DEN_CHECK(den_wheel_bar_init(&s_bar, s_canvas, W, H, (uint16_t)(W - 1u), INK, PAPER)
              == DEN_ERR_ARGUMENT); /* a stride narrower than the picture */
    DEN_CHECK(den_wheel_bar_band(&s_bar, 0u, H) == DEN_OK);
    DEN_CHECK(den_wheel_bar_band(&s_bar, (uint16_t)(H - 1u), 2u) == DEN_ERR_ARGUMENT);
}

static void test_zero_paints_nothing(void)
{
    setup();
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, 0), DEN_OK);
    DEN_CHECK_EQ(den_wheel_bar_columns(&s_bar), 0u);
    DEN_CHECK_EQ(den_wheel_bar_updates(&s_bar), 1u);
}

static void test_one_column_per_event(void)
{
    uint32_t i;

    setup();
    for (i = 1u; i <= 20u; i++)
    {
        DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, (int32_t)i), DEN_OK);
        DEN_CHECK_EQ(den_wheel_bar_columns(&s_bar), i); /* one column, every time */
    }
    /* And the column that was added is ink at the centre row of the band. */
    DEN_CHECK_EQ(at((uint16_t)((W / 2u) + 19u), s_bar.row0), INK);
    DEN_CHECK_EQ(at((uint16_t)(W / 2u), s_bar.row0), INK);
}

static void test_shrinking_rubs_out(void)
{
    setup();
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, 10), DEN_OK);
    DEN_CHECK_EQ(at((uint16_t)((W / 2u) + 9u), s_bar.row0), INK);
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, 3), DEN_OK);
    DEN_CHECK_EQ(at((uint16_t)((W / 2u) + 9u), s_bar.row0), PAPER);
    DEN_CHECK_EQ(at((uint16_t)((W / 2u) + 2u), s_bar.row0), INK);
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, 0), DEN_OK);
    DEN_CHECK_EQ(at((uint16_t)(W / 2u), s_bar.row0), PAPER);
}

static void test_the_other_side(void)
{
    setup();
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, -4), DEN_OK);
    DEN_CHECK_EQ(at((uint16_t)((W / 2u) - 1u), s_bar.row0), INK);
    /* The other side is not painted at all, so it is still whatever the canvas
     * held: what matters is that it is not ink. */
    DEN_CHECK(at((uint16_t)((W / 2u) + 1u), s_bar.row0) != INK);
}

static void test_a_reversal_costs_the_old_side(void)
{
    setup();
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, 5), DEN_OK);
    DEN_CHECK_EQ(den_wheel_bar_columns(&s_bar), 5u);
    /* The reversal rubs out five and paints one: the only update that paints
     * more than it adds, and it is counted rather than explained away. */
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, -1), DEN_OK);
    DEN_CHECK_EQ(den_wheel_bar_columns(&s_bar), 11u);
    DEN_CHECK_EQ(at((uint16_t)((W / 2u) + 1u), s_bar.row0), PAPER);
}

static void test_saturation_at_the_edge(void)
{
    setup();
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, 100000), DEN_OK);
    DEN_CHECK_EQ(s_bar.extent, (uint16_t)(W / 2u));
    DEN_CHECK_EQ(at((uint16_t)(W - 1u), s_bar.row0), INK);
}

static void test_int32_min_clamps_to_limit(void)
{
    /* HAL-01: negating INT32_MIN wraps under -fwrapv, so clamp_extent must
     * compare delta against -limit before negating. INT32_MIN must clamp
     * cleanly to the positive limit (left edge at extent W/2), not wrap to a
     * negative magnitude that truncates to extent 0. */
    setup();
    DEN_CHECK_EQ(den_wheel_bar_update(&s_bar, INT32_MIN), DEN_OK);
    DEN_CHECK_EQ(s_bar.extent, (uint16_t)(W / 2u));
    DEN_CHECK_EQ(at(0u, s_bar.row0), INK);
}

static void test_nothing_before_init(void)
{
    den_wheel_bar fresh;

    fresh.canvas = 0;
    DEN_CHECK_EQ(den_wheel_bar_update(&fresh, 1), DEN_ERR_STATE);
    DEN_CHECK_EQ(den_wheel_bar_update(0, 1), DEN_ERR_STATE);
    DEN_CHECK_EQ(den_wheel_bar_columns(0), 0u);
    DEN_CHECK_EQ(den_wheel_bar_updates(0), 0u);
}

int main(void)
{
    test_init_and_band();
    test_zero_paints_nothing();
    test_one_column_per_event();
    test_shrinking_rubs_out();
    test_the_other_side();
    test_a_reversal_costs_the_old_side();
    test_saturation_at_the_edge();
    test_int32_min_clamps_to_limit();
    test_nothing_before_init();
    return den_check_report("bar");
}
