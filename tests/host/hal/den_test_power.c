/* Host suite: Wave 1A power primitives — CPU perf levels, the zero-handler
 * WFI idle, and the peripheral power gates.
 *
 * The model is the register file, not the driver: CLKCON0/1, SM1_DIV, Timer F
 * and VIC0 are stored words answered by this file, the PMU answers through
 * the shared I2C model (`den_fake_i2c.c`), the clock gates through
 * `den_fake_clock.c`, and `den_hw_wfi` through `den_fake_hw.c`. Every
 * den_hw_write32 is logged with its address and value, which is what makes
 * the DVM ordering provable: a DOWN1OUT write is three I2C data bytes
 * (address, register 0x1E, value) in the same log as the CLKCON1 writes, so
 * "voltage before clocks up / after clocks down" is an index comparison,
 * not a claim.
 *
 * The board's perf state is a static in den_board_6g.c and cannot be reset
 * by a fixture, so each case first presets the fake clock registers to the
 * level the board believes it is at (`preset_for_current`) and then moves.
 * What a green run says is `tested` (§14.5): the sequences and orderings are
 * the donor's. That the silicon takes the new dividers is the bench's.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_ata_6g.h"
#include "den_board_6g.h"
#include "den_check.h"
#include "den_clock.h"
#include "den_fake_clock.h"
#include "den_fake_hw.h"
#include "den_fake_i2c.h"
#include "den_pmu.h"

/* --- the fake HAL --------------------------------------------------------- */

#define R_CLKCON0 0x3C500000u
#define R_CLKCON1 0x3C500004u
#define R_SM1_DIV 0x38501000u
#define R_IIC_DS 0x3C60000Cu
#define R_TFCON 0x3C7000C0u
#define R_TFCMD 0x3C7000C4u
#define R_TFDATA0 0x3C7000C8u
#define R_TFPRE 0x3C7000D0u
#define R_TSTAT 0x3C700118u
#define R_VIC0_INTENABLE 0x38E00010u
#define R_VIC0_INTENCLEAR 0x38E00014u

#define FAKE_PWRCON_LO 0x3C500048u
#define FAKE_PWRCON_HI 0x3C500050u
#define FAKE_IIC_LO 0x3C600000u
#define FAKE_IIC_HI 0x3C600100u
#define FAKE_GPIO_LO 0x3CF00000u
#define FAKE_GPIO_HI 0x3CF00200u

#define CLKCON0_CPU_DIV_BIT (1u << 15)
#define CLKCON0_BUSY_MASK 0x7E000000u
#define REG_DOWN1OUT 0x1Eu
#define REG_LDO6CTL 0x38u
#define REG_GPIOSTAT 0x87u
#define WAKE_MASK ((1u << 7) | (1u << 16) | (1u << 23))

typedef struct log_entry
{
    uint32_t addr;
    uint32_t value;
} log_entry;

#define LOG_MAX 1024u
static log_entry s_log[LOG_MAX];
static uint32_t s_log_count;

static uint32_t s_clkcon0;
static uint32_t s_clkcon1;
static uint32_t s_sm1_div;
static uint32_t s_tfcon;
static uint32_t s_tfcmd;
static uint32_t s_tfdata0;
static uint32_t s_tfpre;
static uint32_t s_tstat;
static uint32_t s_vic_enable;
static uint32_t s_clkcon0_reads;
static uint32_t s_busy_reads_left; /* CLKCON0 reads left that report busy */

static den_pmu g_pmu;

static void unexpected(uint32_t address)
{
    fprintf(stderr, "power suite: 0x%08x is outside the model\n",
            (unsigned)address);
    abort();
}

uint32_t den_hw_read32(uint32_t address)
{
    if (address == R_CLKCON0) {
        s_clkcon0_reads++;
        if (s_busy_reads_left != 0u) {
            s_busy_reads_left--;
            return s_clkcon0 | CLKCON0_BUSY_MASK;
        }
        return s_clkcon0 & ~CLKCON0_BUSY_MASK;
    }
    if (address == R_CLKCON1) {
        return s_clkcon1;
    }
    if (address == R_SM1_DIV) {
        return s_sm1_div;
    }
    if (address == R_TFCON) {
        return s_tfcon;
    }
    if (address == R_TFCMD) {
        return s_tfcmd;
    }
    if (address == R_TFDATA0) {
        return s_tfdata0;
    }
    if (address == R_TFPRE) {
        return s_tfpre;
    }
    if (address == R_TSTAT) {
        return s_tstat;
    }
    if (address == R_VIC0_INTENABLE) {
        return s_vic_enable;
    }
    if (address == R_VIC0_INTENCLEAR) {
        return 0u;
    }
    if ((address >= FAKE_IIC_LO) && (address < FAKE_IIC_HI)) {
        return fp_i2c_read(address);
    }
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        return den_fake_clock_read(address);
    }
    if ((address >= FAKE_GPIO_LO) && (address < FAKE_GPIO_HI)) {
        return 0u;
    }
    unexpected(address);
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if (s_log_count < LOG_MAX) {
        s_log[s_log_count].addr = address;
        s_log[s_log_count].value = value;
        s_log_count++;
    }

    if (address == R_CLKCON0) {
        s_clkcon0 = value;
        return;
    }
    if (address == R_CLKCON1) {
        s_clkcon1 = value;
        return;
    }
    if (address == R_SM1_DIV) {
        s_sm1_div = value;
        return;
    }
    if (address == R_TFCON) {
        s_tfcon = value;
        return;
    }
    if (address == R_TFCMD) {
        s_tfcmd = value;
        return;
    }
    if (address == R_TFDATA0) {
        s_tfdata0 = value;
        return;
    }
    if (address == R_TFPRE) {
        s_tfpre = value;
        return;
    }
    if (address == R_TSTAT) {
        s_tstat = value;
        return;
    }
    if (address == R_VIC0_INTENABLE) {
        s_vic_enable = value;
        return;
    }
    if (address == R_VIC0_INTENCLEAR) {
        s_vic_enable &= ~value;
        return;
    }
    if ((address >= FAKE_IIC_LO) && (address < FAKE_IIC_HI)) {
        fp_i2c_write(address, value);
        return;
    }
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        den_fake_clock_write(address, value);
        return;
    }
    if ((address >= FAKE_GPIO_LO) && (address < FAKE_GPIO_HI)) {
        return;
    }
    unexpected(address);
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    (void)bytes;
}

void den_hw_wait_us(uint32_t us)
{
    (void)us;
}

/* --- the fixture ---------------------------------------------------------- */

static void fresh(void)
{
    fp_i2c_reset();
    den_fake_clock_reset();
    den_fake_hw_reset();
    memset(&g_pmu, 0, sizeof g_pmu);
    s_clkcon0 = 0u;
    s_clkcon1 = 0u;
    s_sm1_div = 0u;
    s_tfcon = 0u;
    s_tfcmd = 0u;
    s_tfdata0 = 0u;
    s_tfpre = 0u;
    s_tstat = 0u;
    s_vic_enable = 0u;
    s_clkcon0_reads = 0u;
    s_busy_reads_left = 0u;
    DEN_CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
    s_log_count = 0u; /* the log starts at the call under test */
}

/* The perf tables, repeated here as the model's copy of the chip's numbers. */
static const uint32_t s_expect_clkcon1[3] = {
    0x00404101u, 0x40404101u, 0x41414301u
};
static const uint32_t s_expect_sm1[3] = { 3u, 3u, 1u };

/* Preset the fake clock registers to the level the board state records, so a
 * case can start by moving from wherever the previous case left it. */
static void preset_for_current(void)
{
    s_clkcon1 = s_expect_clkcon1[den_board_6g_cpu_perf()];
    s_sm1_div = s_expect_sm1[den_board_6g_cpu_perf()];
}

/* First log index at or after `start` with this address and value, or -1. */
static int log_find(uint32_t addr, uint32_t value, uint32_t start)
{
    uint32_t i;

    for (i = start; i < s_log_count; i++) {
        if ((s_log[i].addr == addr) && (s_log[i].value == value)) {
            return (int)i;
        }
    }
    return -1;
}

/* The log index of a PMU register write's value byte: the IICDS write whose
 * value is `val` and whose previous IICDS write was the register number. */
static int log_find_pmu(uint8_t reg, uint8_t val)
{
    uint32_t i;
    int prev = -1;

    for (i = 0u; i < s_log_count; i++) {
        if (s_log[i].addr == R_IIC_DS) {
            if ((prev >= 0) && (s_log[prev].value == (uint32_t)reg)
                && (s_log[i].value == (uint32_t)val)) {
                return (int)i;
            }
            prev = (int)i;
        }
    }
    return -1;
}

/* The n-th (0-based) write to `addr`, or -1 when there is no such write. */
static int log_nth(uint32_t addr, uint32_t n, uint32_t *value)
{
    uint32_t i;

    for (i = 0u; i < s_log_count; i++) {
        if (s_log[i].addr == addr) {
            if (n == 0u) {
                *value = s_log[i].value;
                return (int)i;
            }
            n--;
        }
    }
    return -1;
}

static uint32_t log_count_addr(uint32_t addr)
{
    uint32_t i;
    uint32_t count = 0u;

    for (i = 0u; i < s_log_count; i++) {
        if (s_log[i].addr == addr) {
            count++;
        }
    }
    return count;
}

/* --- perf levels ---------------------------------------------------------- */

static void case_boot_default_is_normal(void)
{
    /* Must run first: the board state's static boots at NORMAL. */
    fresh();
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_NORMAL);
}

static void case_normal_to_cruise_lowers_voltage_after_clocks(void)
{
    int clk_idx;
    int pmu_idx;

    fresh();
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_NORMAL);

    /* Reserved CLKCON1 bits set, CPU-div bit set, busy for a few reads: the
     * step must preserve the reserved bits, clear the div bit (the [30:24]
     * field changes 0x40 -> 0x41) and poll the busy bits to completion. */
    s_clkcon1 |= 0x808080C0u;
    s_clkcon0 = CLKCON0_CPU_DIV_BIT;
    s_busy_reads_left = 3u;
    s_clkcon0_reads = 0u;

    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_CRUISE),
                 DEN_OK);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_CRUISE);
    DEN_CHECK_EQ(s_sm1_div, 1u);
    DEN_CHECK_EQ(s_clkcon1, 0x808080C0u | 0x41414301u);
    DEN_CHECK_EQ(s_clkcon0 & CLKCON0_CPU_DIV_BIT, 0u);
    DEN_CHECK_EQ(s_busy_reads_left, 0u);
    DEN_CHECK(s_clkcon0_reads > 0u);
    DEN_CHECK_EQ(s_clkcon0_reads <= DEN_CLOCK_SPIN_LIMIT, 1);

    DEN_CHECK_EQ(fp_i2c_register(REG_DOWN1OUT), 0x0Fu); /* 1000 mV */
    clk_idx = log_find(R_CLKCON1, 0x808080C0u | 0x41414301u, 0u);
    pmu_idx = log_find_pmu(REG_DOWN1OUT, 0x0Fu);
    DEN_CHECK(clk_idx >= 0);
    DEN_CHECK(pmu_idx > clk_idx); /* voltage lowered AFTER the clocks */
}

static void case_cruise_to_boost_raises_voltage_first_through_normal(void)
{
    uint32_t first = 0u;
    uint32_t second = 0u;
    int first_idx;
    int second_idx;
    int pmu_idx;

    fresh();
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_CRUISE);

    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_BOOST),
                 DEN_OK);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_BOOST);
    DEN_CHECK_EQ(s_sm1_div, 3u);
    DEN_CHECK_EQ(s_clkcon1, 0x00404101u);
    DEN_CHECK_EQ(fp_i2c_register(REG_DOWN1OUT), 0x13u); /* 1100 mV */

    /* BOOST <-> CRUISE steps through NORMAL: two CLKCON1 writes, in order. */
    DEN_CHECK_EQ(log_count_addr(R_CLKCON1), 2u);
    first_idx = log_nth(R_CLKCON1, 0u, &first);
    second_idx = log_nth(R_CLKCON1, 1u, &second);
    DEN_CHECK_EQ(first, 0x40404101u);
    DEN_CHECK_EQ(second, 0x00404101u);

    /* The raise to 1100 mV precedes even the first (upward) clock step. */
    pmu_idx = log_find_pmu(REG_DOWN1OUT, 0x13u);
    DEN_CHECK(pmu_idx >= 0);
    DEN_CHECK(pmu_idx < first_idx);
    DEN_CHECK(second_idx > first_idx);
}

static void case_boost_to_cruise_steps_down_then_lowers_voltage(void)
{
    uint32_t first = 0u;
    uint32_t second = 0u;
    int second_idx;
    int pmu_idx;

    fresh();
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_BOOST);

    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_CRUISE),
                 DEN_OK);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_CRUISE);
    DEN_CHECK_EQ(s_clkcon1, 0x41414301u);
    DEN_CHECK_EQ(fp_i2c_register(REG_DOWN1OUT), 0x0Fu);

    DEN_CHECK_EQ(log_count_addr(R_CLKCON1), 2u);
    DEN_CHECK(log_nth(R_CLKCON1, 0u, &first) >= 0);
    second_idx = log_nth(R_CLKCON1, 1u, &second);
    DEN_CHECK_EQ(first, 0x40404101u);
    DEN_CHECK_EQ(second, 0x41414301u);

    /* No voltage change on the way down until the last clock step is done. */
    pmu_idx = log_find_pmu(REG_DOWN1OUT, 0x0Fu);
    DEN_CHECK(pmu_idx > second_idx);
}

static void case_adjacent_steps(void)
{
    fresh();
    preset_for_current();

    /* BOOST -> NORMAL: same voltage (0x13), so no DOWN1OUT write at all. */
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_BOOST),
                 DEN_OK);
    s_log_count = 0u;
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_NORMAL),
                 DEN_OK);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_NORMAL);
    DEN_CHECK_EQ(s_clkcon1, 0x40404101u);
    DEN_CHECK_EQ(log_find_pmu(REG_DOWN1OUT, 0x13u), -1);
    DEN_CHECK_EQ(log_find_pmu(REG_DOWN1OUT, 0x0Fu), -1);

    /* NORMAL -> BOOST: still 0x13, still no voltage write. */
    s_log_count = 0u;
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_BOOST),
                 DEN_OK);
    DEN_CHECK_EQ(log_find_pmu(REG_DOWN1OUT, 0x13u), -1);
    DEN_CHECK_EQ(log_count_addr(R_CLKCON1), 1u);
}

static void case_same_level_is_quiet_and_guards(void)
{
    den_pmu cold;
    uint32_t writes_before;

    fresh();
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_NORMAL),
                 DEN_OK);

    s_log_count = 0u;
    writes_before = fp_i2c_get()->register_writes;
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_NORMAL),
                 DEN_OK);
    DEN_CHECK_EQ(s_log_count, 0u);
    DEN_CHECK_EQ(fp_i2c_get()->register_writes, writes_before);

    /* Out-of-range level and bad PMUs refuse before a register is touched. */
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, 3u), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(NULL, DEN_BOARD_PERF_BOOST),
                 DEN_ERR_ARGUMENT);
    memset(&cold, 0, sizeof cold);
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&cold, DEN_BOARD_PERF_BOOST),
                 DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(s_log_count, 0u);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_NORMAL);
}

static void case_busy_never_clears_is_bounded(void)
{
    fresh();
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_NORMAL);

    /* A fake whose busy bits never clear (the host/QEMU case in the spec):
     * the poll exhausts DEN_CLOCK_SPIN_LIMIT plus the one div-bit read and
     * the call still succeeds with the new level applied. */
    s_busy_reads_left = 1000000u;
    s_clkcon0_reads = 0u;
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_CRUISE),
                 DEN_OK);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_CRUISE);
    DEN_CHECK_EQ(s_clkcon1, 0x41414301u);
    DEN_CHECK_EQ(s_clkcon0_reads, DEN_CLOCK_SPIN_LIMIT + 1u);
    DEN_CHECK(s_busy_reads_left > 0u);
}

static void case_voltage_refusal_blocks_a_step_up(void)
{
    fresh();
    preset_for_current();
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_CRUISE);

    /* The bus refuses the DOWN1OUT raise: an upward step must not touch the
     * clocks at all (running 108 MHz on the cruise voltage is the failure
     * the ordering exists to prevent), and the recorded level stays put. */
    fp_i2c_set_nack(1u);
    s_log_count = 0u;
    DEN_CHECK_EQ(den_board_6g_set_cpu_perf(&g_pmu, DEN_BOARD_PERF_NORMAL),
                 DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(den_board_6g_cpu_perf(), DEN_BOARD_PERF_CRUISE);
    DEN_CHECK_EQ(log_count_addr(R_CLKCON1), 0u);
    DEN_CHECK_EQ(s_clkcon1, 0x41414301u);
    fp_i2c_set_nack(0u);
}

/* --- idle ----------------------------------------------------------------- */

static void case_idle_us(void)
{
    int tfpre_idx;
    int tfdata_idx;
    int tfcmd_idx;
    int clear_idx;

    fresh();
    s_vic_enable = (1u << 5); /* some other source, already enabled */
    den_fake_hw_set_wakeup_us(500u);

    DEN_CHECK_EQ(den_board_6g_idle_us(5000u), DEN_OK);
    DEN_CHECK_EQ(den_fake_hw_wfi_calls(), 1u);
    DEN_CHECK_EQ(den_fake_hw_time_us(), 500u);

    /* Timer F: 1 MHz tick, interval mode on ECLK, loaded, clear+enabled —
     * and torn down (TFCMD 0, TSTAT cleared) after the wake. */
    DEN_CHECK_EQ(s_tfpre, 11u);
    DEN_CHECK_EQ(s_tfcon, (1u << 12) | (4u << 8) | (1u << 6));
    DEN_CHECK_EQ(s_tfdata0, 5000u);
    DEN_CHECK_EQ(s_tfcmd, 0u);
    DEN_CHECK_EQ(s_tstat, (0x07u << 16));

    /* VIC0: the other source survives; the wake mask was enabled for the
     * sleep and cleared again after it. */
    DEN_CHECK_EQ(s_vic_enable, (1u << 5));
    DEN_CHECK(log_find(R_VIC0_INTENABLE, (1u << 5) | WAKE_MASK, 0u) >= 0);
    DEN_CHECK(log_find(R_VIC0_INTENCLEAR, WAKE_MASK, 0u) >= 0);

    tfpre_idx = log_find(R_TFPRE, 11u, 0u);
    tfdata_idx = log_find(R_TFDATA0, 5000u, 0u);
    tfcmd_idx = log_find(R_TFCMD, 0x03u, 0u);
    clear_idx = log_find(R_VIC0_INTENCLEAR, WAKE_MASK, 0u);
    DEN_CHECK(tfpre_idx >= 0);
    DEN_CHECK(tfpre_idx < tfdata_idx);
    DEN_CHECK(tfdata_idx < tfcmd_idx);
    DEN_CHECK(tfcmd_idx < clear_idx);

    /* A zero interval is an immediate OK: no WFI, no registers. */
    s_log_count = 0u;
    DEN_CHECK_EQ(den_board_6g_idle_us(0u), DEN_OK);
    DEN_CHECK_EQ(den_fake_hw_wfi_calls(), 1u);
    DEN_CHECK_EQ(s_log_count, 0u);

    /* Without a configured wakeup interval a WFI costs no fake time. */
    den_fake_hw_set_wakeup_us(0u);
    DEN_CHECK_EQ(den_board_6g_idle_us(120u), DEN_OK);
    DEN_CHECK_EQ(den_fake_hw_wfi_calls(), 2u);
    DEN_CHECK_EQ(den_fake_hw_time_us(), 500u);
    DEN_CHECK_EQ(s_tfdata0, 120u);
}

/* H6 regression: a wake-mask bit that another owner enabled before idle_us
 * must survive the sleep. Clearing the whole mask on the way out would
 * silently disarm a pre-existing wake source. */
static void case_idle_preserves_preenabled_wake_bits(void)
{
    fresh();

    /* Bit 7 is in the wake mask and was already enabled by another owner.
     * Bit 5 is outside the mask entirely. */
    s_vic_enable = (1u << 7) | (1u << 5);
    den_fake_hw_set_wakeup_us(500u);

    DEN_CHECK_EQ(den_board_6g_idle_us(5000u), DEN_OK);
    DEN_CHECK_EQ(den_fake_hw_wfi_calls(), 1u);

    /* Both pre-existing enables survive: bit 7 because the clear mask
     * excludes bits that were already set, bit 5 because it was never in
     * the wake mask at all. */
    DEN_CHECK_EQ(s_vic_enable, (1u << 7) | (1u << 5));

    /* The INTENCLEAR write must not have included bit 7. */
    DEN_CHECK(log_find(R_VIC0_INTENCLEAR, (1u << 7), 0u) < 0);

    /* The wake-mask bits that were NOT pre-enabled (16, 23) are cleared. */
    DEN_CHECK(log_find(R_VIC0_INTENCLEAR, (1u << 16) | (1u << 23), 0u) >= 0);
}

/* --- peripheral power gates ----------------------------------------------- */

static void case_wheel_power(void)
{
    den_pmu cold;

    fresh();

    /* Released (GPIO2 set): LDO6 GPIO2-gated on, clock gate open. */
    fp_i2c_set_register(REG_GPIOSTAT, 0x02u);
    DEN_CHECK_EQ(den_board_6g_wheel_power(&g_pmu, 1u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_register(REG_LDO6CTL), 0x04u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_CWHEEL), 1);

    /* Idempotent: the same call again lands on the same state. */
    DEN_CHECK_EQ(den_board_6g_wheel_power(&g_pmu, 1u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_register(REG_LDO6CTL), 0x04u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_CWHEEL), 1);

    /* Off: clock gated, rail cleared. */
    DEN_CHECK_EQ(den_board_6g_wheel_power(&g_pmu, 0u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_register(REG_LDO6CTL), 0x00u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_CWHEEL), 0);
    DEN_CHECK_EQ(den_board_6g_wheel_power(&g_pmu, 0u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_register(REG_LDO6CTL), 0x00u);

    /* On Hold (GPIO2 clear, active-low): the rail is put in its GPIO2-gated
     * mode — hardware keeps it off while held — and the clock gate stays
     * off, so nothing about the wheel is powered by the call. */
    fp_i2c_set_register(REG_GPIOSTAT, 0x00u);
    DEN_CHECK_EQ(den_board_6g_wheel_power(&g_pmu, 1u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_register(REG_LDO6CTL), 0x04u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_CWHEEL), 0);

    DEN_CHECK_EQ(den_board_6g_wheel_power(NULL, 1u), DEN_ERR_ARGUMENT);
    memset(&cold, 0, sizeof cold);
    DEN_CHECK_EQ(den_board_6g_wheel_power(&cold, 1u), DEN_ERR_ARGUMENT);
}

static void case_lcd_clock_gates_only_the_lcd(void)
{
    fresh();

    /* DMAC0 is shared with I2S: gating the LCD must never gate DMAC0. */
    DEN_CHECK_EQ(den_clock_enable(DEN_CLOCK_GATE_DMAC0), DEN_OK);
    DEN_CHECK_EQ(den_board_6g_lcd_clock(1u), DEN_OK);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);

    DEN_CHECK_EQ(den_board_6g_lcd_clock(0u), DEN_OK);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 0);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);

    DEN_CHECK_EQ(den_board_6g_lcd_clock(1u), DEN_OK);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_LCD), 1);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0), 1);
}

static void case_disable_unused_sram_gates_only_sm1(void)
{
    fresh();
    DEN_CHECK_EQ(den_clock_enable(DEN_CLOCK_GATE_SM1), DEN_OK);
    DEN_CHECK_EQ(den_clock_enable(DEN_CLOCK_GATE_SMX), DEN_OK);

    DEN_CHECK_EQ(den_board_6g_disable_unused_sram(), DEN_OK);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_SM1), 0);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_SMX), 1);
}

static void case_ata_shutdown_gates_the_controller(void)
{
    fresh();
    DEN_CHECK_EQ(den_clock_enable(DEN_ATA_6G_CLOCK_GATE), DEN_OK);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 1);

    den_ata_6g_shutdown();
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 0);

    /* Idempotent: a second shutdown is the same state. */
    den_ata_6g_shutdown();
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 0);
}

int main(void)
{
    case_boot_default_is_normal();
    case_normal_to_cruise_lowers_voltage_after_clocks();
    case_cruise_to_boost_raises_voltage_first_through_normal();
    case_boost_to_cruise_steps_down_then_lowers_voltage();
    case_adjacent_steps();
    case_same_level_is_quiet_and_guards();
    case_busy_never_clears_is_bounded();
    case_voltage_refusal_blocks_a_step_up();
    case_idle_us();
    case_idle_preserves_preenabled_wake_bits();
    case_wheel_power();
    case_lcd_clock_gates_only_the_lcd();
    case_disable_unused_sram_gates_only_sm1();
    case_ata_shutdown_gates_the_controller();

    return den_check_report("den_test_power");
}
