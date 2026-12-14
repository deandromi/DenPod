/* Host suite: the CS42L55 codec, its clock and its reset line.
 *
 * The model is at the register level: `den_i2c.c` drives the real controller
 * handshake against `den_fake_i2c.c`, the codec answers at 0x94 with its own
 * register file, and this file models the two things that are not on the bus —
 * CLKCON3 and port 3's data register. The four den_hw functions below are the
 * whole fake HAL for this binary, so what is tested is the driver's sequence.
 *
 * What it cannot say is that the chip makes a sound (§14.5): the register
 * values are the donor's and the ordering is asserted, but only a device with a
 * speaker proves the codec.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_check.h"
#include "den_codec.h"
#include "den_fake_clock.h"
#include "den_fake_i2c.h"
#include "den_pmu.h"

/* --- the fake HAL --------------------------------------------------------- */

#define FAKE_IIC_LO 0x3C600000u
#define FAKE_IIC_HI 0x3C600100u
#define FAKE_PWRCON_LO 0x3C500048u
#define FAKE_PWRCON_HI 0x3C500050u
#define FAKE_CLKCON3 0x3C50000Cu
#define FAKE_PDAT3 0x3CF00064u
#define FAKE_GPIO_LO 0x3CF00000u
#define FAKE_GPIO_HI 0x3CF00200u

static uint32_t s_clkcon3;
static uint32_t s_clkcon3_writes;
static uint8_t s_clkcon3_masked;
static uint32_t s_pdat3;
static uint32_t s_waits;
static uint32_t s_max_wait;
static uint32_t s_cache_calls;

static void unexpected(uint32_t address)
{
    fprintf(stderr, "codec suite: 0x%08x is outside the model\n",
            (unsigned)address);
    abort();
}

uint32_t den_hw_read32(uint32_t address)
{
    if ((address >= FAKE_IIC_LO) && (address < FAKE_IIC_HI)) {
        return fp_i2c_read(address);
    }
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        return den_fake_clock_read(address);
    }
    if (address == FAKE_CLKCON3) {
        return s_clkcon3;
    }
    if ((address >= FAKE_GPIO_LO) && (address < FAKE_GPIO_HI)) {
        return (address == FAKE_PDAT3) ? s_pdat3 : 0u;
    }
    unexpected(address);
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if ((address >= FAKE_IIC_LO) && (address < FAKE_IIC_HI)) {
        fp_i2c_write(address, value);
        return;
    }
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        den_fake_clock_write(address, value);
        return;
    }
    if (address == FAKE_CLKCON3) {
        s_clkcon3 = value;
        s_clkcon3_writes++;
        if ((value & 0x8000u) != 0u) {
            s_clkcon3_masked = 1u;
        }
        return;
    }
    if ((address >= FAKE_GPIO_LO) && (address < FAKE_GPIO_HI)) {
        if (address == FAKE_PDAT3) {
            s_pdat3 = value;
        }
        return;
    }
    unexpected(address);
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    (void)bytes;
    s_cache_calls++;
}

void den_hw_wait_us(uint32_t us)
{
    s_waits += us;
    if (us > s_max_wait) {
        s_max_wait = us;
    }
}

/* --- the fixture ---------------------------------------------------------- */

static den_pmu g_pmu;
static den_codec g_codec;

/* Upper half of CLKCON3 belongs to other owners; put a recognisable value
 * there so a write that clobbers it is a failure and not a coincidence. */
#define CLKCON3_OTHER_BITS 0xA5000000u

static void fresh(void)
{
    fp_i2c_reset();
    den_fake_clock_reset();
    memset(&g_pmu, 0, sizeof g_pmu);
    memset(&g_codec, 0, sizeof g_codec);
    s_clkcon3 = CLKCON3_OTHER_BITS;
    s_clkcon3_writes = 0u;
    s_clkcon3_masked = 0u;
    s_pdat3 = 0u;
    s_waits = 0u;
    s_max_wait = 0u;
    s_cache_calls = 0u;
}

static void boot(void)
{
    DEN_CHECK_EQ(den_pmu_init(&g_pmu), DEN_OK);
}

/* The codec's register numbers, as the model names hardware. They are repeated
 * here on purpose: a driver that wrote the wrong one must fail a test rather
 * than agree with this file. */
#define REG_HIDDENCTL 0x00u
#define REG_PWRCTL1 0x02u
#define REG_PWRCTL2 0x03u
#define REG_CLKCTL1 0x04u
#define REG_CLKCTL2 0x05u
#define REG_CLSHCTL 0x06u
#define REG_MISCCTL 0x07u
#define REG_PLAYCTL 0x0Fu
#define REG_MSTAVOL 0x18u
#define REG_MSTBVOL 0x19u
#define REG_HPACTL 0x1Au
#define REG_HPBCTL 0x1Bu
#define REG_LINEACTL 0x1Cu
#define REG_LINEBCTL 0x1Du

#define PMU_REG_LDO3 0x34u

/* --- init ----------------------------------------------------------------- */

static void case_init_sequence(void)
{
    fresh();
    boot();

    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);
    DEN_CHECK_EQ(g_codec.initialised, 1u);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 44100u);
    DEN_CHECK_EQ(g_codec.muted, 1u);
    DEN_CHECK_EQ(g_codec.volume, 0u);
    DEN_CHECK(g_codec.bus_writes > 20u);

    /* LDO3 on, and the clock released to OSC0 with the high half preserved. */
    DEN_CHECK_EQ(fp_i2c_register(PMU_REG_LDO3), 1u);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0u);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFF0000u, CLKCON3_OTHER_BITS);

    /* Reset was released: the pin is high, after the donor's ten-millisecond
     * pause. The bus's own 5 µs byte waits are also counted, so the reset hold
     * is the longest single wait. */
    DEN_CHECK((s_pdat3 & 0x08u) != 0u);
    DEN_CHECK_EQ(s_max_wait, 10000u);

    /* The hidden block was unlocked, written and locked. */
    DEN_CHECK_EQ(fp_i2c_codec_register(0x2Eu), 0x30u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x32u), 0x07u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x33u), 0xFFu);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x34u), 0xF8u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x35u), 0xDCu);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x36u), 0xFCu);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x37u), 0xACu);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x3Au), 0xF8u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x3Cu), 0xD3u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x3Du), 0x23u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x3Eu), 0x81u);
    DEN_CHECK_EQ(fp_i2c_codec_register(0x3Fu), 0x46u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HIDDENCTL), 0x00u);

    /* The output path, exactly as the donor configures it. */
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PWRCTL2), 0xAFu);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL1), 0x2Eu);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x0Bu);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_MISCCTL), 0x1Cu);
    /* 0x0E: PDN_CHRG|PDN_ADCA|PDN_ADCB, PDN_CODEC=0 — the DAC is powered on. */
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PWRCTL1), 0x0Eu);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLSHCTL), 0x30u);

    /* Digital master at 0 dB (§11.10) and line at 0 dB behind a powered-down
     * amplifier. */
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_MSTAVOL), 0x00u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_MSTBVOL), 0x00u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_LINEACTL), 0x00u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_LINEBCTL), 0x00u);

    /* Quiet until the caller asks: -60 dB and the master mute engaged. */
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPACTL), 0x44u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPBCTL), 0x44u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PLAYCTL), 0x83u);
}

static void case_init_refuses_a_silent_bus(void)
{
    fresh();
    boot();
    fp_i2c_set_nack(1u);

    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(g_codec.initialised, 0u);
}

static void case_init_guards(void)
{
    fresh();
    boot();

    DEN_CHECK_EQ(den_codec_init(NULL, &g_pmu), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_codec_init(&g_codec, NULL), DEN_ERR_ARGUMENT);

    {
        den_pmu cold;

        memset(&cold, 0, sizeof cold);
        DEN_CHECK_EQ(den_codec_init(&g_codec, &cold), DEN_ERR_ARGUMENT);
    }

    /* And every other call refuses before init. */
    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 44100u), DEN_ERR_STATE);
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 10u, 0u), DEN_ERR_STATE);
    DEN_CHECK_EQ(den_codec_set_mute(&g_codec, 0u), DEN_ERR_STATE);
    DEN_CHECK_EQ(den_codec_power_off(&g_codec), DEN_OK); /* nothing to undo */
    DEN_CHECK_EQ(den_codec_power_off(NULL), DEN_ERR_ARGUMENT);
}

/* --- rate ----------------------------------------------------------------- */

static void case_rate(void)
{
    fresh();
    boot();
    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);

    /* 44.1 and 48 stay on the 12 MHz MCLK and touch only CLKCTL2. */
    s_clkcon3_writes = 0u;
    s_clkcon3_masked = 0u;
    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 48000u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x09u);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 48000u);
    DEN_CHECK_EQ(s_clkcon3_writes, 0u);

    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 44100u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x0Bu);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 44100u);
    DEN_CHECK_EQ(s_clkcon3_writes, 0u);

    /* §11.5's 32 kHz path: the codec runs in its 48 kHz mode (0x09) while
     * CLKCON3 selects PLL2 / 3 / 9 = 8 MHz (0x3028). The switch masks CLKCON3
     * bit 15 and waits 100 us, as the donor's sink_set_freq does. */
    {
        uint32_t writes = fp_i2c_get()->codec_writes;
        uint32_t waits_before = s_waits;

        DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 32000u), DEN_OK);
        DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x09u);
        DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0x3028u);
        DEN_CHECK_EQ(s_clkcon3 & 0xFFFF0000u, CLKCON3_OTHER_BITS);
        DEN_CHECK_EQ(g_codec.sample_rate_hz, 32000u);
        DEN_CHECK_EQ(g_codec.mclk_8mhz, 1u);
        DEN_CHECK_EQ(s_clkcon3_writes, 2u);
        DEN_CHECK_EQ(s_clkcon3_masked, 1u);
        DEN_CHECK(s_waits - waits_before >= 100u);
        DEN_CHECK(fp_i2c_get()->codec_writes > writes);
    }

    /* Leaving 32 kHz restores 12 MHz through the same masked switch. */
    {
        uint32_t waits_before = s_waits;

        s_clkcon3_writes = 0u;
        s_clkcon3_masked = 0u;
        DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 44100u), DEN_OK);
        DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x0Bu);
        DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0u);
        DEN_CHECK_EQ(s_clkcon3 & 0xFFFF0000u, CLKCON3_OTHER_BITS);
        DEN_CHECK_EQ(g_codec.sample_rate_hz, 44100u);
        DEN_CHECK_EQ(g_codec.mclk_8mhz, 0u);
        DEN_CHECK_EQ(s_clkcon3_writes, 2u);
        DEN_CHECK_EQ(s_clkcon3_masked, 1u);
        DEN_CHECK(s_waits - waits_before >= 100u);
    }

    /* A rate the codec is not clocked for is refused and nothing is written. */
    {
        uint32_t writes = fp_i2c_get()->codec_writes;

        s_clkcon3_writes = 0u;
        DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 22050u), DEN_ERR_UNSUPPORTED);
        DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 8000u), DEN_ERR_UNSUPPORTED);
        DEN_CHECK_EQ(fp_i2c_get()->codec_writes, writes);
        DEN_CHECK_EQ(s_clkcon3_writes, 0u);
        DEN_CHECK_EQ(g_codec.sample_rate_hz, 44100u);
    }
}

/* --- MCLK switch failure rollback ---------------------------------------- */

static void case_rate_mclk_rollback(void)
{
    fresh();
    boot();
    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);

    /* A failed 44.1 -> 32 kHz switch leaves CLKCON3 at 12 MHz and the state
     * fields on the old rate. */
    fp_i2c_set_nack(1u);
    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 32000u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0u);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFF0000u, CLKCON3_OTHER_BITS);
    DEN_CHECK_EQ((s_clkcon3 & 0x8000u), 0u);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 44100u);
    DEN_CHECK_EQ(g_codec.mclk_8mhz, 0u);

    /* With the bus restored, the same switch succeeds. */
    fp_i2c_set_nack(0u);
    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 32000u), DEN_OK);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0x3028u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x09u);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 32000u);
    DEN_CHECK_EQ(g_codec.mclk_8mhz, 1u);

    /* A failed 32 kHz -> 44.1 kHz switch rolls CLKCON3 back to 8 MHz and keeps
     * the 32 kHz state, so a later retry can still leave cleanly. */
    fp_i2c_set_nack(1u);
    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 44100u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0x3028u);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFF0000u, CLKCON3_OTHER_BITS);
    DEN_CHECK_EQ((s_clkcon3 & 0x8000u), 0u);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 32000u);
    DEN_CHECK_EQ(g_codec.mclk_8mhz, 1u);

    fp_i2c_set_nack(0u);
    DEN_CHECK_EQ(den_codec_set_rate(&g_codec, 44100u), DEN_OK);
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFFu, 0u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_CLKCTL2), 0x0Bu);
    DEN_CHECK_EQ(g_codec.sample_rate_hz, 44100u);
    DEN_CHECK_EQ(g_codec.mclk_8mhz, 0u);
}

/* --- the volume ladder ---------------------------------------------------- */

static int attenuation_of(uint8_t reg)
{
    /* 7-bit two's complement: 0 is 0 dB, 0x44 is -60 dB. */
    if (reg == 0u) {
        return 0;
    }
    return 128 - (int)reg;
}

static void case_volume_mapping(void)
{
    int v;

    DEN_CHECK_EQ(den_codec_volume_register(255u, 0u), 0x00u); /* 0 dB */
    DEN_CHECK_EQ(den_codec_volume_register(0u, 0u), 0x44u);   /* -60 dB */
    DEN_CHECK_EQ(den_codec_volume_register(128u, 0u), 0x62u); /* -30 dB */
    DEN_CHECK_EQ(den_codec_volume_register(64u, 0u), 0x53u);  /* -45 dB */

    /* The limit is a ceiling on attenuation: the loudest knob position may not
     * be louder than DEN_CODEC_VOLUME_LIMIT_DB below full scale. */
    DEN_CHECK_EQ(den_codec_volume_register(255u, 1u), 0x6Cu); /* -20 dB */
    DEN_CHECK_EQ(den_codec_volume_register(0u, 1u), 0x44u);

    for (v = 0; v < 256; v++) {
        uint8_t plain = den_codec_volume_register((uint8_t)v, 0u);
        uint8_t limited = den_codec_volume_register((uint8_t)v, 1u);

        /* Attenuation never decreases as the knob turns up... (the register
         * value is the attenuation, so it never rises). */
        if (v > 0) {
            uint8_t previous = den_codec_volume_register((uint8_t)(v - 1), 0u);

            DEN_CHECK(attenuation_of(previous) >= attenuation_of(plain));
        }

        /* The limit never lets a louder value through... */
        DEN_CHECK(attenuation_of(limited) >= 20);
        DEN_CHECK(attenuation_of(limited) >= attenuation_of(plain));

        /* ...the plain mapping never produces gain (a code of 1..67 would be
         * +1..+67 dB, which this path must never ask for)... */
        DEN_CHECK((plain == 0u) || (plain >= 0x44u));
        DEN_CHECK(attenuation_of(plain) <= 60);

        /* ...and the mute bit is not part of the volume. */
        DEN_CHECK((plain & 0x80u) == 0u);
    }
}

static void case_set_volume(void)
{
    uint8_t expected;

    fresh();
    boot();
    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);

    expected = den_codec_volume_register(200u, 0u);
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 200u, 0u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPACTL), expected);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPBCTL), expected);
    DEN_CHECK_EQ(g_codec.volume, 200u);
    DEN_CHECK_EQ(g_codec.limit_enabled, 0u);

    expected = den_codec_volume_register(255u, 1u);
    DEN_CHECK_EQ(den_codec_set_volume(&g_codec, 255u, 1u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPACTL), expected);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPBCTL), expected);
    DEN_CHECK_EQ(g_codec.limit_enabled, 1u);
}

/* --- mute ----------------------------------------------------------------- */

static void case_mute(void)
{
    fresh();
    boot();
    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);

    DEN_CHECK_EQ(den_codec_set_mute(&g_codec, 0u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PLAYCTL), 0x80u); /* DSP down, audible */
    DEN_CHECK_EQ(g_codec.muted, 0u);

    DEN_CHECK_EQ(den_codec_set_mute(&g_codec, 0u), DEN_OK); /* idempotent */
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PLAYCTL), 0x80u);

    DEN_CHECK_EQ(den_codec_set_mute(&g_codec, 1u), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PLAYCTL), 0x83u);
    DEN_CHECK_EQ(g_codec.muted, 1u);

    /* The volume registers are untouched by the mute: §11.10's pause is a bit,
     * not a fade. */
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPACTL), 0x44u);
}

/* --- power down ----------------------------------------------------------- */

static void case_power_off(void)
{
    uint32_t writes;

    fresh();
    boot();
    DEN_CHECK_EQ(den_codec_init(&g_codec, &g_pmu), DEN_OK);
    DEN_CHECK_EQ(den_codec_set_mute(&g_codec, 0u), DEN_OK);

    DEN_CHECK_EQ(den_codec_power_off(&g_codec), DEN_OK);
    DEN_CHECK_EQ(g_codec.initialised, 0u);
    DEN_CHECK_EQ(g_codec.muted, 1u);

    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PLAYCTL), 0x83u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPACTL), 0x80u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_HPBCTL), 0x80u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_LINEACTL), 0x80u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_LINEBCTL), 0x80u);
    DEN_CHECK_EQ(fp_i2c_codec_register(REG_PWRCTL1), 0x0Fu);

    DEN_CHECK_EQ(fp_i2c_register(PMU_REG_LDO3), 0u);
    DEN_CHECK((s_pdat3 & 0x08u) == 0u);       /* held in reset */
    DEN_CHECK((s_clkcon3 & 0x8000u) != 0u);   /* MCLK masked */
    DEN_CHECK_EQ(s_clkcon3 & 0xFFFF0000u, CLKCON3_OTHER_BITS);

    /* A second call is the same answer and no more traffic. */
    writes = fp_i2c_get()->codec_writes;
    DEN_CHECK_EQ(den_codec_power_off(&g_codec), DEN_OK);
    DEN_CHECK_EQ(fp_i2c_get()->codec_writes, writes);
}

int main(void)
{
    case_init_sequence();
    case_init_refuses_a_silent_bus();
    case_init_guards();
    case_rate();
    case_rate_mclk_rollback();
    case_volume_mapping();
    case_set_volume();
    case_mute();
    case_power_off();

    return den_check_report("den_test_codec");
}
