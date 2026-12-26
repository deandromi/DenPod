/* Host suite: the PCF50635 battery reading and charge status.
 *
 * The PMU model (`den_fake_i2c.c`) answers at the register level, including the
 * ADC's ready bit and its split 10-bit result, so the driver's arm/poll/read
 * sequence is what runs. The four den_hw functions below answer the CPU-side
 * addresses the bus and the clock gate use; nothing else is touched by
 * `den_board_6g_battery`.
 *
 * The arithmetic is asserted against the donor's own formula
 * (`pmu_adc_raw2mv`: raw * 2000 / 1023 + 2250) to the millivolt, and the
 * percentage against the donor's discharge curve at its breakpoints and between
 * them. The curve is nominal, not a measurement of this cell — that is still
 * §14.3's and §14.7's bench item.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_board_6g.h"
#include "den_check.h"
#include "den_fake_clock.h"
#include "den_fake_i2c.h"
#include "den_pmu.h"
#include "den_power.h"
#include "den_time.h"

/* --- the fake HAL --------------------------------------------------------- */

#define FAKE_IIC_LO 0x3C600000u
#define FAKE_IIC_HI 0x3C600100u
#define FAKE_PWRCON_LO 0x3C500048u
#define FAKE_PWRCON_HI 0x3C500050u
#define FAKE_GPIO_LO 0x3CF00000u
#define FAKE_GPIO_HI 0x3CF00200u
/* GPIOCMD itself, at GPIO_BASE + 0x200: just outside the range above. */
#define FAKE_GPIOCMD 0x3CF00200u

static uint32_t s_gpiocmd;
static uint32_t s_gpiocmd_writes;
static uint32_t s_gpiocmd_hist[16];

static void unexpected(uint32_t address)
{
    fprintf(stderr, "battery suite: 0x%08x is outside the model\n",
            (unsigned)address);
    abort();
}

uint32_t den_hw_read32(uint32_t address)
{
    if (address == FAKE_GPIOCMD) {
        return s_gpiocmd;
    }
    if ((address >= FAKE_IIC_LO) && (address < FAKE_IIC_HI)) {
        return fp_i2c_read(address);
    }
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        return den_fake_clock_read(address);
    }
    if ((address >= FAKE_GPIO_LO) && (address < FAKE_GPIO_HI)) {
        return 0u; /* no output pin matters to a battery reading */
    }
    unexpected(address);
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if (address == FAKE_GPIOCMD) {
        if (s_gpiocmd_writes < 16u) {
            s_gpiocmd_hist[s_gpiocmd_writes] = value;
        }
        s_gpiocmd_writes++;
        s_gpiocmd = value;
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

#define REG_MBCS1 0x4Bu
#define REG_MBCS2 0x4Cu
#define REG_ADCC3 0x52u
#define REG_ADCC2 0x53u
#define REG_ADCC1 0x54u
#define REG_OOCSTAT 0x12u
#define REG_GPIOSTAT 0x87u

#define OOCSTAT_EXTON2 0x04u
#define MBCS1_ADAPTPRES 0x04u

static den_pmu g_pmu;
static den_time_t s_time_now;
static uint32_t s_time_step_us;

static den_time_t fake_time_read(void)
{
    den_time_t current = s_time_now;
    s_time_now += s_time_step_us;
    return current;
}

static void fresh(void)
{
    fp_i2c_reset();
    den_fake_clock_reset();
    memset(&g_pmu, 0, sizeof g_pmu);
    s_time_now = 0u;
    s_time_step_us = 0u;
    DEN_CHECK_EQ(den_time_init(fake_time_read), DEN_OK);
    s_gpiocmd = 0u;
    s_gpiocmd_writes = 0u;
    memset(s_gpiocmd_hist, 0, sizeof s_gpiocmd_hist);
}

static void boot(void)
{
    DEN_CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
}

static void set_state(uint16_t raw, uint8_t oocstat, uint8_t mbcs1,
                      uint8_t mbcs2)
{
    fp_i2c_set_adc(raw);
    fp_i2c_set_adc_never_ready(0u);
    fp_i2c_set_register(REG_OOCSTAT, oocstat);
    fp_i2c_set_register(REG_MBCS1, mbcs1);
    fp_i2c_set_register(REG_MBCS2, mbcs2);
}

static den_battery_status read_battery(void)
{
    den_battery_status status;

    memset(&status, 0, sizeof status);
    status.millivolts = 0xFFFFu;
    status.percent = 0xFFu;
    DEN_CHECK_EQ(den_board_6g_battery(&g_pmu, &status), DEN_OK);
    return status;
}

/* --- the ADC -------------------------------------------------------------- */

static void case_conversion(void)
{
    den_battery_status status;

    fresh();
    boot();

    /* Empty cell: 2250 mV from the subtractive offset alone. */
    set_state(0u, 0u, 0u, 0u);
    status = read_battery();
    DEN_CHECK_EQ(status.millivolts, 2250u);
    DEN_CHECK_EQ(status.percent, 0u);

    /* Full 10-bit scale: 2000 mV + 2250 mV. The low two bits come from ADCS3,
     * so this also proves the split read is reassembled. */
    set_state(1023u, 0u, 0u, 0u);
    status = read_battery();
    DEN_CHECK_EQ(status.millivolts, 4250u);
    DEN_CHECK_EQ(status.percent, 100u);

    /* Mid-scale, against the donor's arithmetic: (800 * 2000) / 1023 + 2250
     * = 3814 mV, which is 52% on the discharge curve. */
    set_state(800u, 0u, 0u, 0u);
    status = read_battery();
    DEN_CHECK_EQ(status.millivolts, 3814u);
    DEN_CHECK_EQ(status.percent, 52u);

    set_state(700u, 0u, 0u, 0u);
    status = read_battery();
    DEN_CHECK_EQ(status.millivolts, 3619u);
    DEN_CHECK_EQ(status.percent, 6u);

    /* The channel is armed exactly as the donor arms it: BATSNS subtractive,
     * four-sample average, 10-bit, start; divider and ratio off. */
    DEN_CHECK_EQ(fp_i2c_register(REG_ADCC3), 0x00u);
    DEN_CHECK_EQ(fp_i2c_register(REG_ADCC2), 0x00u);
    DEN_CHECK_EQ(fp_i2c_register(REG_ADCC1), 0x15u);
}

static void case_curve_is_monotonic(void)
{
    uint32_t raw;
    uint16_t previous_mv = 0u;
    uint8_t previous_percent = 0u;

    fresh();
    boot();

    for (raw = 0u; raw <= 1023u; raw++) {
        den_battery_status status;

        set_state((uint16_t)raw, 0u, 0u, 0u);
        status = read_battery();

        DEN_CHECK(status.millivolts >= previous_mv);
        DEN_CHECK(status.percent >= previous_percent);
        DEN_CHECK(status.percent <= 100u);

        /* The curve reaches both ends of the stated Li-Ion range. */
        if (status.millivolts <= 3400u) {
            DEN_CHECK_EQ(status.percent, 0u);
        }
        if (status.millivolts >= 4180u) {
            DEN_CHECK_EQ(status.percent, 100u);
        }
        previous_mv = status.millivolts;
        previous_percent = status.percent;
    }
}

/* --- charge status -------------------------------------------------------- */

static void case_usb_present_and_charging(void)
{
    den_battery_status status;

    fresh();
    boot();

    /* Cable in, fast charge: present, charging, not full. */
    set_state(800u, OOCSTAT_EXTON2, 0u, 0x03u);
    status = read_battery();
    DEN_CHECK_EQ(status.usb_present, 1u);
    DEN_CHECK_EQ(status.charging, 1u);
    DEN_CHECK_EQ(status.full, 0u);

    /* The chip's own full state with the cable still in. */
    set_state(800u, OOCSTAT_EXTON2, 0u, 0x0Au);
    status = read_battery();
    DEN_CHECK_EQ(status.usb_present, 1u);
    DEN_CHECK_EQ(status.charging, 0u);
    DEN_CHECK_EQ(status.full, 1u);

    /* A wall adapter: no USB VBUS, but MBCS1 says an adapter is present and the
     * state machine is in the adapter's fast-charge state. */
    set_state(800u, 0u, MBCS1_ADAPTPRES, 0x08u);
    status = read_battery();
    DEN_CHECK_EQ(status.usb_present, 0u);
    DEN_CHECK_EQ(status.charging, 1u);
    DEN_CHECK_EQ(status.full, 0u);

    /* Nothing plugged in: play, and a stale "full" is not reported. */
    set_state(800u, 0u, 0u, 0x00u);
    status = read_battery();
    DEN_CHECK_EQ(status.usb_present, 0u);
    DEN_CHECK_EQ(status.charging, 0u);
    DEN_CHECK_EQ(status.full, 0u);

    set_state(800u, 0u, 0u, 0x0Au);
    status = read_battery();
    DEN_CHECK_EQ(status.full, 0u);

    /* Suspend and halt are states, not charge phases. */
    set_state(800u, OOCSTAT_EXTON2, 0u, 0x05u);
    status = read_battery();
    DEN_CHECK_EQ(status.charging, 0u);

    set_state(800u, OOCSTAT_EXTON2, 0u, 0x0Bu);
    status = read_battery();
    DEN_CHECK_EQ(status.charging, 0u);
}

/* --- refusals ------------------------------------------------------------- */

static void case_timeout(void)
{
    den_battery_status status;
    den_battery_status untouched;
    uint32_t reads_before;
    uint32_t reads_after;

    /* A frozen clock cannot use the time bound, so the independent poll
     * backstop must still refuse. */
    fresh();
    boot();
    fp_i2c_set_adc(800u);
    fp_i2c_set_adc_never_ready(1u);
    reads_before = fp_i2c_get()->register_reads;

    memset(&status, 0, sizeof status);
    status.millivolts = 0x1234u;
    status.percent = 0x56u;
    status.charging = 0x78u;
    untouched = status;

    DEN_CHECK_EQ(den_board_6g_battery(&g_pmu, &status), DEN_ERR_TIMEOUT);
    reads_after = fp_i2c_get()->register_reads;
    DEN_CHECK(reads_after - reads_before >= 20000u);
    /* A refusal is not a reading: the caller's struct is untouched. */
    DEN_CHECK_EQ(status.millivolts, untouched.millivolts);
    DEN_CHECK_EQ(status.percent, untouched.percent);
    DEN_CHECK_EQ(status.charging, untouched.charging);

    /* With time advancing by 1 ms per read, the chosen 100 ms bound fires
     * long before the 20,000-transaction backstop. */
    fresh();
    boot();
    fp_i2c_set_adc(800u);
    fp_i2c_set_adc_never_ready(1u);
    s_time_step_us = 1000u;
    reads_before = fp_i2c_get()->register_reads;
    DEN_CHECK_EQ(den_board_6g_battery(&g_pmu, &status), DEN_ERR_TIMEOUT);
    reads_after = fp_i2c_get()->register_reads;
    DEN_CHECK(reads_after - reads_before < 1000u);
    DEN_CHECK(s_time_now >= 100000u);
    DEN_CHECK_EQ(status.millivolts, untouched.millivolts);
    DEN_CHECK_EQ(status.percent, untouched.percent);
    DEN_CHECK_EQ(status.charging, untouched.charging);
}

static void case_guards_and_bus_errors(void)
{
    den_battery_status status;
    den_pmu cold;

    fresh();
    boot();

    DEN_CHECK_EQ(den_board_6g_battery(NULL, &status), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_board_6g_battery(&g_pmu, NULL), DEN_ERR_ARGUMENT);

    memset(&cold, 0, sizeof cold);
    DEN_CHECK_EQ(den_board_6g_battery(&cold, &status), DEN_ERR_STATE);

    /* And a NAK is the bus's refusal, not a zero measurement. */
    fp_i2c_set_nack(1u);
    DEN_CHECK_EQ(den_board_6g_battery(&g_pmu, &status), DEN_ERR_UNSUPPORTED);
}

/* --- hold switch and USB current pins ------------------------------------- */

static void case_hold_switch(void)
{
    uint8_t held = 0u;
    den_pmu cold;

    fresh();
    boot();

    DEN_CHECK_EQ(den_board_6g_hold(NULL, &held), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_board_6g_hold(&g_pmu, NULL), DEN_ERR_ARGUMENT);

    memset(&cold, 0, sizeof cold);
    DEN_CHECK_EQ(den_board_6g_hold(&cold, &held), DEN_ERR_ARGUMENT);

    /* GPIO2 high: released. Low: held (active-low). Other bits are noise. */
    fp_i2c_set_register(REG_GPIOSTAT, 0x02u);
    DEN_CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_OK);
    DEN_CHECK_EQ(held, 0u);

    fp_i2c_set_register(REG_GPIOSTAT, 0x00u);
    DEN_CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_OK);
    DEN_CHECK_EQ(held, 1u);

    fp_i2c_set_register(REG_GPIOSTAT, 0xFFu);
    DEN_CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_OK);
    DEN_CHECK_EQ(held, 0u);

    fp_i2c_set_register(REG_GPIOSTAT, 0xFDu);
    DEN_CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_OK);
    DEN_CHECK_EQ(held, 1u);

    /* A NAK is the bus's refusal and leaves the output untouched. */
    held = 0xABu;
    fp_i2c_set_nack(1u);
    DEN_CHECK_EQ(den_board_6g_hold(&g_pmu, &held), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(held, 0xABu);
}

static void case_usb_power_pins(void)
{
    fresh();

    /* 100 mA, not suspended: SUSP low, HPWR low, charge disabled. */
    den_board_6g_usb_power(0u, 0u);
    DEN_CHECK_EQ(s_gpiocmd_writes, 3u);
    DEN_CHECK_EQ(s_gpiocmd_hist[0], 0xb070eu);
    DEN_CHECK_EQ(s_gpiocmd_hist[1], 0xb060eu);
    DEN_CHECK_EQ(s_gpiocmd_hist[2], 0xc010fu);

    /* 500 mA: HPWR high, charge enabled. */
    den_board_6g_usb_power(1u, 0u);
    DEN_CHECK_EQ(s_gpiocmd_writes, 6u);
    DEN_CHECK_EQ(s_gpiocmd_hist[3], 0xb070eu);
    DEN_CHECK_EQ(s_gpiocmd_hist[4], 0xb060fu);
    DEN_CHECK_EQ(s_gpiocmd_hist[5], 0xc010eu);

    /* Suspend at 100 mA: SUSP high, nothing drawn. */
    den_board_6g_usb_power(0u, 1u);
    DEN_CHECK_EQ(s_gpiocmd_writes, 9u);
    DEN_CHECK_EQ(s_gpiocmd_hist[6], 0xb070fu);
    DEN_CHECK_EQ(s_gpiocmd_hist[7], 0xb060eu);
    DEN_CHECK_EQ(s_gpiocmd_hist[8], 0xc010fu);

    /* Suspend flag with high power: SUSP and HPWR both high. */
    den_board_6g_usb_power(1u, 1u);
    DEN_CHECK_EQ(s_gpiocmd_writes, 12u);
    DEN_CHECK_EQ(s_gpiocmd_hist[9], 0xb070fu);
    DEN_CHECK_EQ(s_gpiocmd_hist[10], 0xb060fu);
    DEN_CHECK_EQ(s_gpiocmd_hist[11], 0xc010eu);
    DEN_CHECK_EQ(s_gpiocmd, 0xc010eu);
}

static void case_live_supplies(void)
{
    uint8_t supplies = 0xffu;

    fresh();
    boot();
    /* A stale charging phase cannot stand in for a live input. */
    set_state(800u, 0u, 0u, 0x03u);
    DEN_CHECK_EQ(den_pmu_read_supplies(&g_pmu, &supplies), DEN_OK);
    DEN_CHECK_EQ(supplies, 0u);

    fp_i2c_set_register(REG_OOCSTAT, OOCSTAT_EXTON2);
    DEN_CHECK_EQ(den_pmu_read_supplies(&g_pmu, &supplies), DEN_OK);
    DEN_CHECK_EQ(supplies, DEN_PMU_SUPPLY_USB);

    fp_i2c_set_register(REG_OOCSTAT, 0u);
    fp_i2c_set_register(REG_MBCS1, 0x04u);
    DEN_CHECK_EQ(den_pmu_read_supplies(&g_pmu, &supplies), DEN_OK);
    DEN_CHECK_EQ(supplies, DEN_PMU_SUPPLY_ADAPTER);

    g_pmu.initialised = 0u;
    DEN_CHECK_EQ(den_pmu_read_supplies(&g_pmu, &supplies), DEN_ERR_STATE);
    DEN_CHECK_EQ(supplies, DEN_PMU_SUPPLY_ADAPTER);
}

static void case_charge_guard(void)
{
    den_power_guard guard = {0};

    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_LOW_MV,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_RUN);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_LOW_MV - 1u,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_RESUME_MV - 1u,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(guard.recovery, 0u);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_RESUME_MV,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, 0u,
                                       DEN_POWER_SUPPLY_UNKNOWN), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(guard.recovery, 0u);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_RESUME_MV,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_RESUME_MV + 1u,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_RESUME_MV,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_RUN);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, DEN_POWER_LOW_MV - 1u,
                                       DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    DEN_CHECK_EQ(den_power_guard_sample(&guard, 0u,
                                       DEN_POWER_SUPPLY_ABSENT), DEN_POWER_OFF);
}

int main(void)
{
    case_conversion();
    case_curve_is_monotonic();
    case_usb_present_and_charging();
    case_timeout();
    case_guards_and_bus_errors();
    case_hold_switch();
    case_usb_power_pins();
    case_live_supplies();
    case_charge_guard();

    return den_check_report("den_test_battery");
}
