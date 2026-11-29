/* SPDX-License-Identifier: GPL-2.0-or-later */
/* den_test_i2c.c — the bus, the PMU behind it, and the light on top.
 *
 * Three layers in one suite because they are one cable: the controller's
 * handshake, the chip's register file, and the three values the backlight
 * writes. The model is at the register level (../fake/den_fake_i2c.c), so what
 * is tested is the driver's sequence, not an API it calls into.
 *
 * The panel model judges *when* the light may come on. That judgement is not
 * re-tested here: this suite never boots a panel, so a backlight write is
 * expected to raise `faults_light_before_picture` and the assertions below
 * ignore it deliberately. The ordering has its own cases in test_display.c.
 */
#include <string.h>

#include "den_backlight.h"
#include "den_clock.h"
#include "den_fake_clock.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_i2c.h"
#include "den_pmu.h"
#include "den_test.h"

static den_pmu g_pmu;
static den_backlight g_light;

/* A brightness for the tests. Not a product decision: §5.5 owns how bright the
 * screen is, and this number only has to be distinguishable from its
 * neighbours — and, since LEDOUT is six bits, inside 0x00..0x3F. */
#define TEST_LEVEL 0x20u

static void fresh(void)
{
    fp_i2c_reset();
    den_fake_clock_reset();
    memset(&g_pmu, 0, sizeof g_pmu);
    memset(&g_light, 0, sizeof g_light);
}

static int boot_pmu(void)
{
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_backlight_init(&g_light, &g_pmu, (uint8_t)TEST_LEVEL), DEN_OK);
    return 0;
}

/* --- the bus --------------------------------------------------------------- */

static int case_bus_round_trip(void)
{
    uint8_t value = 0u;

    fresh();
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);

    CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0xABu), DEN_OK);
    CHECK_EQ(fp_i2c_register(0x10u), 0xABu);
    CHECK_EQ(fp_i2c_get()->register_writes, 1u);
    CHECK_EQ(fp_i2c_get()->starts, 1u);
    CHECK_EQ(fp_i2c_get()->stops, 1u);

    CHECK_EQ(den_pmu_read(&g_pmu, 0x10u, &value), DEN_OK);
    CHECK_EQ(value, 0xABu);
    CHECK_EQ(fp_i2c_get()->register_reads, 1u);
    CHECK_EQ(g_pmu.writes, 1u);
    CHECK_EQ(g_pmu.reads, 1u);
    return 0;
}

static int case_bus_auto_increment(void)
{
    static const uint8_t two[2] = { 1u, 2u };

    fresh();
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_i2c_write(&g_pmu.i2c, DEN_I2C_PMU_ADDRESS, 0x20u, two, 2u),
             DEN_OK);
    CHECK_EQ(fp_i2c_register(0x20u), 1u);
    CHECK_EQ(fp_i2c_register(0x21u), 2u);
    CHECK_EQ(fp_i2c_get()->bytes, 3u); /* sub-address plus two values */
    return 0;
}

static int case_bus_refuses_a_missing_chip(void)
{
    uint8_t value = 0u;

    fresh();
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    fp_i2c_set_nack(1u);

    CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0x55u), DEN_ERR_UNSUPPORTED);
    CHECK_EQ(g_pmu.i2c.nacks, 1u);
    CHECK_EQ(g_pmu.writes, 0u); /* a failed write is not counted as one */
    CHECK_EQ(den_pmu_read(&g_pmu, 0x10u, &value), DEN_ERR_UNSUPPORTED);
    return 0;
}

static int case_bus_refuses_to_hang(void)
{
    fresh();
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    fp_i2c_set_stuck(DEN_I2C_POLL_LIMIT);

    CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0x55u), DEN_ERR_TIMEOUT);
    CHECK(g_pmu.i2c.timeouts >= 1u);
    CHECK(g_pmu.i2c.polls > 0u);

    /* And the bus is usable again once the controller answers: a refusal is not
     * a wedged driver. */
    fp_i2c_set_stuck(0u);
    CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0x55u), DEN_OK);
    CHECK_EQ(fp_i2c_register(0x10u), 0x55u);
    return 0;
}

static int case_bus_guards(void)
{
    uint8_t value = 0u;
    den_i2c cold;

    fresh();
    memset(&cold, 0, sizeof cold);

    CHECK_EQ(den_i2c_init(NULL, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_pmu_init(NULL), DEN_ERR_ARGUMENT);

    /* Never initialised: the controller's clock is off and a transfer would be
     * a write into a gated block. */
    CHECK_EQ(den_i2c_write(&cold, DEN_I2C_PMU_ADDRESS, 0u, &value, 1u),
             DEN_ERR_STATE);

    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_i2c_write(&g_pmu.i2c, DEN_I2C_PMU_ADDRESS, 0u, NULL, 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_i2c_write(&g_pmu.i2c, DEN_I2C_PMU_ADDRESS, 0u, &value, 0u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_i2c_read(&g_pmu.i2c, DEN_I2C_PMU_ADDRESS, 0u, NULL, 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_pmu_read(&g_pmu, 0u, NULL), DEN_ERR_ARGUMENT);
    return 0;
}

/* --- the clock gates ------------------------------------------------------- */

static int case_the_bus_clock_is_one_gate(void)
{
    den_i2c second;

    fresh();

    /* The controller's gate is off until init opens it, and the two buses are
     * adjacent bits, not adjacent words: I2C0 is gate 36, I2C1 gate 38. The
     * model aborts on any clock address that is not a PWRCON word, so the old
     * `gate 36 + 32` spelling of bus 1 cannot pass here. */
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C0), 0);
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C0), 1);

    /* A finished transfer gates the block off again, which is what the
     * shutdown path is for. A subsequent write and read must re-ungate it
     * before touching controller registers, then gate it back off. */
    CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0xABu), DEN_OK);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C0), 0);

    {
        uint8_t readback = 0u;

        CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0xCDu), DEN_OK);
        CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C0), 0);
        CHECK_EQ(den_pmu_read(&g_pmu, 0x10u, &readback), DEN_OK);
        CHECK_EQ(readback, 0xCDu);
        CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C0), 0);
    }

    memset(&second, 0, sizeof second);
    CHECK_EQ(den_i2c_init(&second, 1u), DEN_OK);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C1), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_I2C0), 0);
    return 0;
}

static int case_bus_has_one_poll_budget(void)
{
    fresh();
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);

    /* The block answers until it is addressed, then reports busy for ever and
     * never raises an acknowledge-able bit. Both waits are therefore stuck at
     * once: with one budget per wait that is 200,000 squared reads and the
     * suite never returns; with one budget per transaction it is exactly
     * DEN_I2C_POLL_LIMIT reads and a refusal. */
    fp_i2c_set_hang(1u);
    CHECK_EQ(den_pmu_write(&g_pmu, 0x10u, 0x55u), DEN_ERR_TIMEOUT);
    CHECK_EQ(g_pmu.i2c.timeouts, 1u);
    CHECK_EQ(g_pmu.i2c.polls, DEN_I2C_POLL_LIMIT);
    CHECK_EQ(g_pmu.writes, 0u); /* a failed write is not counted as one */
    return 0;
}

/* --- the light ------------------------------------------------------------- */

static int case_light_init_leaves_it_dark(void)
{
    CHECK_EQ(boot_pmu(), 0);

    /* The driver, then the three values, then the one that matters: the donor's
     * init switches the light on; this one must not (§10.7). */
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LEDCTL), DEN_BACKLIGHT_LEDCTL_VALUE);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_DIMSTEP), DEN_BACKLIGHT_DIMSTEP_VALUE);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), (uint8_t)TEST_LEVEL);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 0u);
    CHECK_EQ(g_light.on, 0u);
    CHECK_EQ(g_light.edges, 0u);
    CHECK_EQ(fp_get()->light_on, 0u);
    return 0;
}

static int case_light_switches(void)
{
    CHECK_EQ(boot_pmu(), 0);

    CHECK_EQ(den_backlight_on(&g_light), DEN_OK);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 1u);
    CHECK_EQ(g_light.on, 1u);
    CHECK_EQ(g_light.edges, 1u);

    /* Twice is not an error and not a second edge: a shutdown path calls off
     * more than once and must not be told the hardware failed. */
    CHECK_EQ(den_backlight_off(&g_light), DEN_OK);
    CHECK_EQ(den_backlight_off(&g_light), DEN_OK);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_LIGHT_ON), 0u);
    CHECK_EQ(g_light.on, 0u);
    CHECK_EQ(g_light.edges, 2u);

    CHECK_EQ(den_backlight_level(&g_light, 0x30u), DEN_OK);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS), 0x30u);
    CHECK_EQ(g_light.level, 0x30u);
    return 0;
}

static int case_light_guards(void)
{
    den_backlight cold;
    den_pmu other;

    fresh();
    memset(&cold, 0, sizeof cold);
    memset(&other, 0, sizeof other);

    CHECK_EQ(den_backlight_init(NULL, &g_pmu, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_init(&g_light, NULL, 1u), DEN_ERR_ARGUMENT);
    /* Not initialised: a light that was never programmed has no level to
     * switch on at. */
    CHECK_EQ(den_backlight_init(&g_light, &other, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_on(&cold), DEN_ERR_STATE);
    CHECK_EQ(den_backlight_off(&cold), DEN_ERR_STATE);
    CHECK_EQ(den_backlight_level(&cold, 1u), DEN_ERR_STATE);

    /* LEDOUT (0x28) is six bits: 0x00..0x3F, donor ipod6g.h:250-252. A value
     * above it is not a brighter light, it is a register value the chip does
     * not have — and 0x80 is what once put the strings out. Refused at init
     * and refused at the level setter, so neither can reach the bus. */
    CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    CHECK_EQ(den_backlight_init(&g_light, &g_pmu, 0x40u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_init(&g_light, &g_pmu, 0x80u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_init(&g_light, &g_pmu,
                                (uint8_t)DEN_BACKLIGHT_LEVEL_MAX), DEN_OK);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS),
             (uint8_t)DEN_BACKLIGHT_LEVEL_MAX);
    CHECK_EQ(den_backlight_level(&g_light, 0x40u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_backlight_level(&g_light, 0x80u), DEN_ERR_ARGUMENT);
    CHECK_EQ(fp_i2c_register(DEN_PMU_REG_BRIGHTNESS),
             (uint8_t)DEN_BACKLIGHT_LEVEL_MAX);  /* a refusal writes nothing */
    return 0;
}

static int case_light_reports_a_dead_bus(void)
{
    CHECK_EQ(boot_pmu(), 0);

    fp_i2c_set_nack(1u);
    CHECK_EQ(den_backlight_on(&g_light), DEN_ERR_UNSUPPORTED);
    CHECK_EQ(g_light.on, 0u); /* the driver does not believe a write that failed */
    CHECK_EQ(g_light.edges, 0u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "bus round trip", case_bus_round_trip },
        { "bus auto increment", case_bus_auto_increment },
        { "a missing chip is a refusal", case_bus_refuses_a_missing_chip },
        { "a stuck bus is a refusal", case_bus_refuses_to_hang },
        { "one poll budget per transaction", case_bus_has_one_poll_budget },
        { "bus guards", case_bus_guards },
        { "the bus clock is one gate", case_the_bus_clock_is_one_gate },
        { "the light starts dark", case_light_init_leaves_it_dark },
        { "the light switches", case_light_switches },
        { "light guards", case_light_guards },
        { "a dead bus leaves the light off", case_light_reports_a_dead_bus }
    };

    return den_test_run("hal/i2c", cases, (int)(sizeof cases / sizeof cases[0]));
}
