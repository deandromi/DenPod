/* Host suite: the CS42L55 volume pair, written atomically or rolled back.
 *
 * H5 regression: den_codec_set_volume writes HPACTL then HPBCTL. When the
 * second write fails after the first accepted, the old code left the hardware
 * with one channel at the new volume and the other at the old, while the
 * software state still described the old volume — a divergence between what
 * the chip does and what the driver believes.
 *
 * This suite is deliberately standalone: it provides its own den_i2c_write
 * and den_pmu_write stubs rather than linking the real bus and PMU, because
 * the thing under test is the driver's rollback decision, not the I2C
 * handshake (which den_test_codec.c already covers against the register-level
 * bus model). The stub can refuse a named codec register, which the shared
 * fake cannot express.
 *
 * What a green run says is that the pair stays matched and the software state
 * stays truthful. That the chip makes a sound is the bench's (§14.5).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "den_check.h"
#include "den_codec.h"
#include "den_hw.h"
#include "den_regs_s5l8702.h"

/* --- the fake hardware ---------------------------------------------------- */

static uint32_t s_clkcon3;
static uint32_t s_pdat3;
static uint32_t s_wait_us_total;

uint32_t den_hw_read32(uint32_t address)
{
    if (address == DEN_CLKCON3_ADDR) {
        return s_clkcon3;
    }
    if (address == DEN_PDAT3_ADDR) {
        return s_pdat3;
    }
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if (address == DEN_CLKCON3_ADDR) {
        s_clkcon3 = value;
        return;
    }
    if (address == DEN_PDAT3_ADDR) {
        s_pdat3 = value;
        return;
    }
}

void den_hw_wait_us(uint32_t us)
{
    s_wait_us_total += us;
}

/* --- the fake bus --------------------------------------------------------- */

/* The codec's register file, as the chip would hold it. */
static uint8_t s_codec_regs[256];

/* Fault injection: when not DEN_CODEC_NO_FAIL, writes to this codec register
 * are refused with DEN_ERR_UNSUPPORTED (the same error the real bus returns
 * on a NAK). 0xFF is no valid codec register, so it is the "off" sentinel. */
#define DEN_CODEC_NO_FAIL 0xFFu
static uint8_t s_fail_register;
static uint32_t s_codec_writes;
static uint32_t s_write_log[64];
static uint32_t s_write_log_count;

den_err den_i2c_write(den_i2c *i2c, uint8_t slave, uint8_t sub,
                      const uint8_t *data, uint32_t len)
{
    (void)i2c;
    if ((slave != DEN_CODEC_I2C_ADDRESS) || (data == NULL) || (len == 0u)) {
        return DEN_ERR_ARGUMENT;
    }
    if ((s_fail_register != DEN_CODEC_NO_FAIL) && (sub == s_fail_register)) {
        return DEN_ERR_UNSUPPORTED;
    }
    s_codec_regs[sub] = data[0];
    s_codec_writes++;
    if (s_write_log_count < 64u) {
        s_write_log[s_write_log_count] = ((uint32_t)sub << 8) | (uint32_t)data[0];
        s_write_log_count++;
    }
    return DEN_OK;
}

/* The PMU stub: LDO4 and friends always answer. */
den_err den_pmu_write(den_pmu *pmu, uint8_t reg, uint8_t value)
{
    (void)pmu;
    (void)reg;
    (void)value;
    return DEN_OK;
}

/* --- the fixture ---------------------------------------------------------- */

static den_pmu g_pmu;
static den_codec g_codec;

static void fresh(void)
{
    memset(&g_pmu, 0, sizeof g_pmu);
    memset(&g_codec, 0, sizeof g_codec);
    memset(s_codec_regs, 0, sizeof s_codec_regs);
    s_clkcon3 = 0u;
    s_pdat3 = 0u;
    s_wait_us_total = 0u;
    s_fail_register = DEN_CODEC_NO_FAIL;
    s_codec_writes = 0u;
    s_write_log_count = 0u;
    g_pmu.initialised = 1u;
}

static void boot(void)
{
    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);
    DEN_CHECK_EQ(g_codec.initialised, 1u);
}

/* --- H5: the volume pair is atomic ---------------------------------------- */

static void case_volume_pair_rolls_back_on_second_write_failure(void)
{
    uint8_t old_value;
    uint8_t new_value;
    uint32_t writes_before;
    uint32_t i;
    int saw_rollback = 0;

    fresh();
    boot();

    /* Establish a known volume: 100. Both channels hold its register value. */
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 100u, 0u), DEN_OK);
    old_value = den_codec_volume_register(100u, 0u);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPACTL], old_value);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPBCTL], old_value);
    DEN_CHECK_EQ(g_codec.volume, 100u);

    /* Now ask for 200, but refuse the HPBCTL write. The HPACTL write
     * succeeds, HPBCTL fails, and the driver must roll HPACTL back. */
    new_value = den_codec_volume_register(200u, 0u);
    s_fail_register = DEN_CODEC_REG_HPBCTL;
    writes_before = s_codec_writes;
    s_write_log_count = 0u;

    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 200u, 0u), DEN_ERR_UNSUPPORTED);

    /* The software state must not have advanced: it still describes the
     * volume the hardware actually holds. */
    DEN_CHECK_EQ(g_codec.volume, 100u);
    DEN_CHECK_EQ(g_codec.limit_enabled, 0u);

    /* HPBCTL still holds the old value (its write was refused). */
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPBCTL], old_value);

    /* HPACTL must have been rolled back to the old value. The write log
     * proves the rollback happened: HPACTL new, HPBCTL new (refused),
     * HPACTL old (rollback). */
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPACTL], old_value);

    /* Walk the log: the first write is HPACTL=new, the second is the refused
     * HPBCTL (not logged — it failed), and the third must be HPACTL=old. */
    DEN_CHECK(s_write_log_count >= 2u);
    DEN_CHECK_EQ((uint8_t)(s_write_log[0] >> 8), DEN_CODEC_REG_HPACTL);
    DEN_CHECK_EQ((uint8_t)(s_write_log[0] & 0xFFu), new_value);
    /* The rollback write: HPACTL back to old. It is the last logged write. */
    for (i = 0u; i < s_write_log_count; i++) {
        if (((uint8_t)(s_write_log[i] >> 8) == DEN_CODEC_REG_HPACTL)
            && ((uint8_t)(s_write_log[i] & 0xFFu) == old_value)) {
            saw_rollback = 1;
        }
    }
    DEN_CHECK_EQ(saw_rollback, 1);
    DEN_CHECK(s_codec_writes > writes_before);

    /* With the bus healed, the same request succeeds and both channels
     * match. */
    s_fail_register = DEN_CODEC_NO_FAIL;
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 200u, 0u), DEN_OK);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPACTL], new_value);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPBCTL], new_value);
    DEN_CHECK_EQ(g_codec.volume, 200u);
}

static void case_volume_first_write_failure_leaves_state_untouched(void)
{
    uint8_t old_value;

    fresh();
    boot();

    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 100u, 0u), DEN_OK);
    old_value = den_codec_volume_register(100u, 0u);

    /* Refuse the HPACTL write: the pair never starts, no rollback is needed,
     * and the state must not move. */
    s_fail_register = DEN_CODEC_REG_HPACTL;
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 200u, 0u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(g_codec.volume, 100u);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPACTL], old_value);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPBCTL], old_value);
}

static void case_volume_limit_flag_rolls_back_too(void)
{
    fresh();
    boot();

    /* Establish volume 100 with the limit on. */
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 100u, 1u), DEN_OK);
    DEN_CHECK_EQ(g_codec.limit_enabled, 1u);

    /* Fail the second write of a limit-off request: the rollback must restore
     * the register value computed with the limit still on. */
    s_fail_register = DEN_CODEC_REG_HPBCTL;
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 255u, 0u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(g_codec.volume, 100u);
    DEN_CHECK_EQ(g_codec.limit_enabled, 1u);
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPACTL],
                 den_codec_volume_register(100u, 1u));
    DEN_CHECK_EQ(s_codec_regs[DEN_CODEC_REG_HPBCTL],
                 den_codec_volume_register(100u, 1u));
}

int main(void)
{
    case_volume_pair_rolls_back_on_second_write_failure();
    case_volume_first_write_failure_leaves_state_untouched();
    case_volume_limit_flag_rolls_back_too();

    return den_check_report("den_test_codec_volume");
}
