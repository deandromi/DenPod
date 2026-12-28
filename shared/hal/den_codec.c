/* den_codec.c — the CS42L55, in the order the donor brings it up.
 *
 * Every value in this file is the donor's and is named here so it can be
 * checked against `firmware/export/cs42l55.h` and
 * `firmware/drivers/audio/cs42l55.c`. The three things this module adds to the
 * donor's code are not values: they are a quieter ending to init (master mute
 * engaged, §11.10), a refusal for a rate the codec has no clock for, and a
 * volume mapping that is integer from end to end.
 */
#include <stdint.h>

#include <stddef.h>

#include "den_codec.h"
#include "den_hw.h"
#include "den_regs_s5l8702.h"

/* --- the chip's register file -------------------------------------------- */

/* The register numbers are DEN_CODEC_REG_* in den_regs_s5l8702.h; what lives
 * here is the value each register takes. */

/* The hidden block is unlocked, written, and locked again. Source:
 * `audiohw_preinit()`, including its comment about not knowing what the values
 * mean. */
#define CODEC_HIDDENCTL_UNLOCK 0x99u
#define CODEC_HIDDENCTL_LOCK 0x00u

/* Source: the named bits in `cs42l55.h`. */
#define CODEC_PWRCTL1_ALL_DOWN 0x0Fu /* PDN_CODEC | PDN_ADCA | PDN_ADCB | PDN_CHRG */
#define CODEC_PWRCTL1_CODEC_UP 0x0Eu /* PDN_CHRG | PDN_ADCA | PDN_ADCB (PDN_CODEC=0: DAC on) */
#define CODEC_PWRCTL2_LINEOUT_OFF_HP_ON 0xAFu
#define CODEC_CLKCTL1_MASTER_MCLKDIV2 0x2Eu
#define CODEC_MISCCTL_VALUE 0x1Cu /* UNDOC4 | ANLGZC | DIGSFT */
#define CODEC_PLAYCTL_DSP_OFF 0x80u
#define CODEC_PLAYCTL_MUTE 0x03u /* MSTAMUTE | MSTBMUTE */
#define CODEC_HP_MUTE 0x80u
#define CODEC_CLSHCTL_VALUE 0x30u /* ADPTPWR_SIGNAL */
#define CODEC_CLKCTL2_44100HZ 0x0Bu
#define CODEC_CLKCTL2_48000HZ 0x09u
/* 32 kHz runs the codec in its 48 kHz mode with MCLK at 8 MHz (§11.5). */
#define CODEC_CLKCTL2_32000HZ CODEC_CLKCTL2_48000HZ

/* Mask, selection and release settle time for a CLKCON3 MCLK switch.
 * Source: Rockbox `pcm-s5l8702.c` `sink_set_freq()` (bit 15 mask, 100 us
 * delay, then clear the mask), recorded in DenPod.md §11.5. */
#define CODEC_MCLK_SWITCH_US 100u

/* The PMU's LDO4 register: 0x2E is LDO1's enable byte and each LDO is two
 * bytes apart (LDO3 is 0x32 for the LCD), so LDO4 is 0x2E + (3 << 1) = 0x34.
 * Source: donor `pmu-6g.c` `pmu_ldo_power_on()`, and `cscodec_power()` passes
 * LDO index 3 (0-based -> LDO4). */
#define CODEC_PMU_REG_LDO4 (0x2Eu + (3u << 1))

/* Ten milliseconds: the donor sleeps HZ/100 between asserting and releasing
 * reset. */
#define CODEC_RESET_HOLD_US 10000u

/* --- bus helpers ---------------------------------------------------------- */

static den_err codec_write(den_codec *codec, uint8_t reg, uint8_t value)
{
    den_err err;
    uint8_t data = value;

    /* The codec is not the PMU: it sits at its own address on the same bus, so
     * the write goes to den_i2c directly rather than through den_pmu_write
     * (which is bound to the PMU address and counts the PMU's traffic). */
    err = den_i2c_write(&codec->pmu->i2c, DEN_CODEC_I2C_ADDRESS, reg, &data, 1u);
    if (err == DEN_OK) {
        codec->bus_writes++;
    }
    return err;
}

/* The clock is cleared to OSC0 / 12 MHz / no division, which is the codec's
 * MCLK, and masked off by bit 15 on the way down. Source: the donor's
 * `cscodec_clock()`. The upper half of CLKCON3 belongs to other owners and is
 * preserved by the read-modify-write. */
static void codec_clock(uint8_t on)
{
    uint32_t value = den_hw_read32(DEN_CLKCON3_ADDR);

    if (on != 0u) {
        value &= ~DEN_CLKCON3_LOW_MASK;
    } else {
        value |= DEN_CLKCON3_DISABLE_BIT;
    }
    den_hw_write32(DEN_CLKCON3_ADDR, value);
}

/* Move the codec's MCLK between the 12 MHz oscillator and the 8 MHz PLL2
 * selection without glitching the clock: mask bit 15, write the low half,
 * wait 100 us, then release the mask. The upper half belongs to other owners
 * and is preserved. Source: Rockbox `pcm-s5l8702.c` `sink_set_freq()` and
 * DenPod.md §11.5. */
static void codec_set_mclk(uint32_t selection)
{
    uint32_t value = den_hw_read32(DEN_CLKCON3_ADDR);

    value = (value & ~DEN_CLKCON3_LOW_MASK) | DEN_CLKCON3_DISABLE_BIT
            | selection;
    den_hw_write32(DEN_CLKCON3_ADDR, value);
    den_hw_wait_us(CODEC_MCLK_SWITCH_US);
    den_hw_write32(DEN_CLKCON3_ADDR, value & ~DEN_CLKCON3_DISABLE_BIT);
}

/* Active-low reset on port 3 bit 3. Source: the donor's `cscodec_reset()`. */
static void codec_reset(uint8_t assert_reset)
{
    uint32_t value = den_hw_read32(DEN_PDAT3_ADDR);

    if (assert_reset != 0u) {
        value &= ~DEN_PDAT3_CODEC_RESET_BIT;
    } else {
        value |= DEN_PDAT3_CODEC_RESET_BIT;
    }
    den_hw_write32(DEN_PDAT3_ADDR, value);
}

/* The ordered writes after the reset pulse: unlock, the hidden values, lock,
 * then the output path. Source: `audiohw_preinit()`, step for step. */
static const uint8_t codec_init_sequence[][2] =
{
    { DEN_CODEC_REG_HIDDENCTL, CODEC_HIDDENCTL_UNLOCK },
    { 0x2Eu, 0x30u }, /* HIDDEN2E_DEFAULT */
    { 0x32u, 0x07u }, /* HIDDEN32_DEFAULT */
    { 0x33u, 0xFFu }, /* HIDDEN33_DEFAULT */
    { 0x34u, 0xF8u }, /* HIDDEN34_DEFAULT */
    { 0x35u, 0xDCu }, /* HIDDEN35_DEFAULT */
    { 0x36u, 0xFCu }, /* HIDDEN36_DEFAULT */
    { 0x37u, 0xACu }, /* HIDDEN37_DEFAULT */
    { 0x3Au, 0xF8u }, /* HIDDEN3A_DEFAULT */
    { 0x3Cu, 0xD3u }, /* HIDDEN3C_DEFAULT */
    { 0x3Du, 0x23u }, /* HIDDEN3D_DEFAULT */
    { 0x3Eu, 0x81u }, /* HIDDEN3E_DEFAULT */
    { 0x3Fu, 0x46u }, /* HIDDEN3F_DEFAULT */
    { DEN_CODEC_REG_HIDDENCTL, CODEC_HIDDENCTL_LOCK },
    { DEN_CODEC_REG_PWRCTL2, CODEC_PWRCTL2_LINEOUT_OFF_HP_ON },
    { DEN_CODEC_REG_CLKCTL1, CODEC_CLKCTL1_MASTER_MCLKDIV2 },
    { DEN_CODEC_REG_CLKCTL2, CODEC_CLKCTL2_44100HZ },
    { DEN_CODEC_REG_MISCCTL, CODEC_MISCCTL_VALUE },
    { DEN_CODEC_REG_PWRCTL1, CODEC_PWRCTL1_ALL_DOWN },
    { DEN_CODEC_REG_PLAYCTL, 0x83u }, /* PDN_DSP | both mutes */
    { DEN_CODEC_REG_PGAACTL, 0x00u },
    { DEN_CODEC_REG_PGABCTL, 0x00u },
    { DEN_CODEC_REG_HPACTL, CODEC_HP_MUTE },
    { DEN_CODEC_REG_HPBCTL, CODEC_HP_MUTE },
    { DEN_CODEC_REG_LINEACTL, CODEC_HP_MUTE },
    { DEN_CODEC_REG_LINEBCTL, CODEC_HP_MUTE },
    { DEN_CODEC_REG_PWRCTL1, CODEC_PWRCTL1_CODEC_UP }
};

/* The output path at 0 dB, mirroring the donor's `audiohw_postinit()`. The line
 * registers are at 0 dB but their amplifiers stay powered down (PWRCTL2 above),
 * which is §11.10's "off by default": a dock cannot be attenuated twice by an
 * output that is not driven. */
static const uint8_t codec_output_sequence[][2] =
{
    { DEN_CODEC_REG_MSTAVOL, 0x00u },
    { DEN_CODEC_REG_MSTBVOL, 0x00u },
    { DEN_CODEC_REG_LINEACTL, 0x00u },
    { DEN_CODEC_REG_LINEBCTL, 0x00u },
    { DEN_CODEC_REG_CLSHCTL, CODEC_CLSHCTL_VALUE }
};

static den_err codec_write_table(den_codec *codec, const uint8_t table[][2],
                                 uint32_t count)
{
    den_err err = DEN_OK;
    uint32_t i;

    for (i = 0u; (i < count) && (err == DEN_OK); i++) {
        err = codec_write(codec, table[i][0], table[i][1]);
    }
    return err;
}

/* --- the public mapping --------------------------------------------------- */

uint8_t den_codec_volume_register(uint8_t vol_255, uint8_t limit_enabled)
{
    /* att = 60 - round(vol * 60 / 256). Multiplying by the span and shifting by
     * 8 is the whole ladder: no divide, and the rounding term makes 255 map to
     * 0 dB and 0 to -60 dB exactly. */
    uint32_t att = (uint32_t)DEN_CODEC_ATTEN_DB_MAX
                 - ((((uint32_t)vol_255 * (uint32_t)DEN_CODEC_ATTEN_DB_MAX)
                     + 128u) >> 8);

    if ((limit_enabled != 0u) && (att < (uint32_t)DEN_CODEC_VOLUME_LIMIT_DB)) {
        att = (uint32_t)DEN_CODEC_VOLUME_LIMIT_DB;
    }

    /* The field is the attenuation in 7-bit two's complement: 0 is 0 dB, 0x44
     * is -60 dB. Source: `vol_tenthdb2hw()` and HPxVOL's width. */
    return (uint8_t)((256u - att) & 0x7Fu);
}

static den_err codec_rail_and_clock_off(den_codec *codec)
{
    codec_reset(1u);
    codec_clock(0u);
    return den_pmu_write(codec->pmu, (uint8_t)CODEC_PMU_REG_LDO4, 0u);
}

/* --- the API -------------------------------------------------------------- */

den_err den_codec_init(den_codec *codec, den_pmu *pmu)
{
    den_err err;

    if ((codec == NULL) || (pmu == NULL) || (pmu->initialised == 0u)) {
        return DEN_ERR_ARGUMENT;
    }

    codec->pmu = pmu;
    codec->sample_rate_hz = 0u;
    codec->bus_writes = 0u;
    codec->volume = 0u;
    codec->limit_enabled = 0u;
    codec->muted = 1u;
    codec->initialised = 0u;
    codec->mclk_8mhz = 0u;

    /* Supply first, then MCLK, then reset — the donor's order, and the only
     * order in which the chip is not clocked before it is powered. */
    err = den_pmu_write(pmu, (uint8_t)CODEC_PMU_REG_LDO4, 1u);
    if (err != DEN_OK) {
        return err;
    }
    codec_clock(1u);
    codec_reset(1u);
    den_hw_wait_us(CODEC_RESET_HOLD_US);
    codec_reset(0u);

    err = codec_write_table(codec, codec_init_sequence,
                            (uint32_t)(sizeof codec_init_sequence
                                       / sizeof codec_init_sequence[0]));
    if (err == DEN_OK) {
        err = codec_write_table(codec, codec_output_sequence,
                                (uint32_t)(sizeof codec_output_sequence
                                           / sizeof codec_output_sequence[0]));
    }
    if (err != DEN_OK) {
        (void)codec_rail_and_clock_off(codec);
        return err;
    }

    codec->sample_rate_hz = 44100u; /* CLKCTL2 above */
    codec->initialised = 1u;

    /* Volume 0 through the one mapping, then the master mute: two calls, so the
     * initial state and every later state are written by the same code. */
    err = den_codec_set_volume(codec, 0u, 0u);
    if (err == DEN_OK) {
        err = den_codec_set_mute(codec, 1u);
    }
    if (err != DEN_OK) {
        (void)codec_rail_and_clock_off(codec);
        codec->initialised = 0u;
        codec->sample_rate_hz = 0u;
        codec->mclk_8mhz = 0u;
    }
    return err;
}

den_err den_codec_set_rate(den_codec *codec, uint32_t sample_rate_hz)
{
    den_err err;
    uint8_t clkctl2;
    uint8_t want_8mhz = 0u;

    if ((codec == NULL) || (codec->initialised == 0u)) {
        return DEN_ERR_STATE;
    }

    if (sample_rate_hz == 44100u) {
        clkctl2 = CODEC_CLKCTL2_44100HZ;
    } else if (sample_rate_hz == 48000u) {
        clkctl2 = CODEC_CLKCTL2_48000HZ;
    } else if (sample_rate_hz == 32000u) {
        clkctl2 = CODEC_CLKCTL2_32000HZ;
        want_8mhz = 1u;
    } else {
        return DEN_ERR_UNSUPPORTED;
    }

    if (codec->mclk_8mhz != want_8mhz) {
        uint8_t previous_8mhz = codec->mclk_8mhz;

        codec_set_mclk((want_8mhz != 0u) ? DEN_CLKCON3_MCLK_8MHZ
                                         : DEN_CLKCON3_MCLK_12MHZ);
        err = codec_write(codec, DEN_CODEC_REG_CLKCTL2, clkctl2);
        if (err != DEN_OK) {
            /* Leave the clock as the failed write found it. */
            codec_set_mclk((previous_8mhz != 0u) ? DEN_CLKCON3_MCLK_8MHZ
                                                : DEN_CLKCON3_MCLK_12MHZ);
            return err;
        }
        codec->mclk_8mhz = want_8mhz;
    } else {
        err = codec_write(codec, DEN_CODEC_REG_CLKCTL2, clkctl2);
    }

    if (err == DEN_OK) {
        codec->sample_rate_hz = sample_rate_hz;
    }
    return err;
}

den_err den_codec_set_volume(den_codec *codec, uint8_t vol_255,
                             uint8_t limit_enabled)
{
    den_err err;
    uint8_t value;

    if ((codec == NULL) || (codec->initialised == 0u)) {
        return DEN_ERR_STATE;
    }

    value = den_codec_volume_register(vol_255, limit_enabled);

    err = codec_write(codec, DEN_CODEC_REG_HPACTL, value);
    if (err == DEN_OK) {
        err = codec_write(codec, DEN_CODEC_REG_HPBCTL, value);
        if (err != DEN_OK) {
            /* The second channel refused after the first accepted: put the
             * first back so the pair stays matched and the software state
             * remains a truthful description of the hardware. A rollback
             * that also fails leaves the bus error as the answer — the
             * caller knows the volume is not what it asked for. */
            uint8_t previous = den_codec_volume_register(codec->volume,
                                                         codec->limit_enabled);
            (void)codec_write(codec, DEN_CODEC_REG_HPACTL, previous);
        }
    }
    if (err == DEN_OK) {
        codec->volume = vol_255;
        codec->limit_enabled = (limit_enabled != 0u) ? 1u : 0u;
    }
    return err;
}

den_err den_codec_set_mute(den_codec *codec, uint8_t muted)
{
    den_err err;
    uint8_t value = CODEC_PLAYCTL_DSP_OFF;

    if ((codec == NULL) || (codec->initialised == 0u)) {
        return DEN_ERR_STATE;
    }

    if (muted != 0u) {
        value = (uint8_t)(value | CODEC_PLAYCTL_MUTE);
    }

    /* PLAYCTL is this module's alone: the DSP power bit is the only other bit
     * in it and nothing here uses the codec's tone block (§11.11 keeps the
     * equaliser in software), so a direct write cannot clear someone else's
     * setting. The donor's `audiohw_mute()` does a read-modify-write for the
     * same two bits; the value it produces is this one. */
    err = codec_write(codec, DEN_CODEC_REG_PLAYCTL, value);
    if (err == DEN_OK) {
        codec->muted = (muted != 0u) ? 1u : 0u;
    }
    return err;
}

den_err den_codec_power_off(den_codec *codec)
{
    den_err err;

    if (codec == NULL) {
        return DEN_ERR_ARGUMENT;
    }
    if (codec->initialised == 0u) {
        return DEN_OK;
    }

    /* The donor's `audiohw_close()`: mute the master, mute both outputs, power
     * the codec block down, then take the clock and the rail. */
    err = codec_write(codec, DEN_CODEC_REG_PLAYCTL,
                      (uint8_t)(CODEC_PLAYCTL_DSP_OFF | CODEC_PLAYCTL_MUTE));
    if (err == DEN_OK) {
        err = codec_write(codec, DEN_CODEC_REG_HPACTL, CODEC_HP_MUTE);
    }
    if (err == DEN_OK) {
        err = codec_write(codec, DEN_CODEC_REG_HPBCTL, CODEC_HP_MUTE);
    }
    if (err == DEN_OK) {
        err = codec_write(codec, DEN_CODEC_REG_LINEACTL, CODEC_HP_MUTE);
    }
    if (err == DEN_OK) {
        err = codec_write(codec, DEN_CODEC_REG_LINEBCTL, CODEC_HP_MUTE);
    }
    if (err == DEN_OK) {
        err = codec_write(codec, DEN_CODEC_REG_PWRCTL1, CODEC_PWRCTL1_ALL_DOWN);
    }

    {
        den_err rail = codec_rail_and_clock_off(codec);

        if (err == DEN_OK) {
            err = rail;
        }
    }

    codec->muted = 1u;
    codec->initialised = 0u;
    codec->mclk_8mhz = 0u;
    return err;
}
