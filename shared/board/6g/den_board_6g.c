/* den_board_6g.c — the 6G's panel tables.
 *
 * Everything in this file is a transcription of the donor (§16.6), named so it
 * can be checked:
 *
 *   firmware/target/arm/s5l8702/ipod6g/lcd-6g.c        the four panel types
 *   firmware/target/arm/s5l8702/lcd-s5l8702.c          the two command sets
 *   firmware/export/s5l87xx.h                          PDAT6, bit 5:4
 *
 * Three deliberate differences from the donor, all of them §10.7's:
 *
 *  1. Display-on is not part of any init sequence. It is its own table, and the
 *     display service calls it only after the frame it wants to show is in
 *     GRAM. That is the whole of "the panel may not flash".
 *  2. The donor's `MREG16(n), reg, v0..vn` writes a run of consecutive
 *     registers. Here each register is written explicitly, so the table can be
 *     read without knowing the increment rule; the bus sees the same writes.
 *  3. The donor's `DELAY16(n)` is `n << 6` microseconds. The microseconds are
 *     written out, including where the donor's comment disagrees with its own
 *     arithmetic (it says "1024 usecs" for a 1280-microsecond delay).
 */
#include "den_board_6g.h"
#include "den_clock.h"
#include "den_hw.h"
#include "den_time.h"

#define C(n) DEN_LCD_CMD(n)
#define U(n) DEN_LCD_US(n)
#define M(n) DEN_LCD_MS(n)
#define END_ DEN_LCD_END

/* DEN_LCD_US(n) carries n in the high byte of a 16-bit word, so it holds at
 * most 255 µs — and it holds its operand *unchanged*, not clamped: U(1280)
 * became 1280 << 8 truncated to zero and the wait the table asked for was no
 * wait at all. The deep-standby release needs 1280 µs after each of its six
 * NOPs, so the delay is spelled as the six encoded waits that add up to it.
 * 250 is the largest whole number of µs the encoding carries that still leaves
 * room for the remainder. */
#define U1280 U(250), U(250), U(250), U(250), U(250), U(30)

/* Clock control and GPIO, S5L8702: CLK_BASE 0x3C500000, GPIO_BASE 0x3CF00000
 * with port stride 1 << 5. */
#define DEN_CLKCON0 0x3C500000u
#define DEN_CLKCON0_SDR_DISABLE (1u << 31)

/* Perf-level clock registers (Wave 1A). Same addresses as DEN_CLKCON0_ADDR /
 * DEN_CLKCON1_ADDR / DEN_SM1_DIV_ADDR in den_regs_s5l8702.h; this board file
 * keeps its own spelling beside DEN_CLKCON0, as it does for GPIOCMD. */
#define DEN_BOARD_CLKCON1 0x3C500004u
#define DEN_BOARD_CLKCON0_CPU_DIV_BIT (1u << 15)
#define DEN_BOARD_CLKCON0_CPU_DIV_BUSY 0x7E000000u
#define DEN_BOARD_CLKCON1_PRESERVE 0x808080C0u
#define DEN_BOARD_SM1_DIV 0x38501000u

/* DOWN1 (core) regulator: OUT 0x13 = 1100 mV, 0x0F = 1000 mV; CTL 0x02 is
 * the 30 us DVM step time the perf levels rely on between clock and voltage. */
#define DEN_BOARD_PMU_DOWN1OUT 0x1Eu
#define DEN_BOARD_PMU_DOWN1CTL 0x20u
#define DEN_BOARD_DOWN1_1100MV 0x13u
#define DEN_BOARD_DOWN1_1000MV 0x0Fu
#define DEN_BOARD_DOWN1CTL_30US 0x02u

/* LDO6 (clickwheel) control: 0x04 is the GPIO2-gated enable from the
 * cold-boot table, 0x00 is off (PCF5063x LDOxCTL source bits). */
#define DEN_BOARD_PMU_LDO6CTL 0x38u
#define DEN_BOARD_LDO6_GPIO2_ON 0x04u
#define DEN_BOARD_LDO6_OFF 0x00u

/* Timer F + VIC0 wake (den_board_6g_idle_us). Same addresses as den_regs. */
#define DEN_BOARD_TFCON 0x3C7000C0u
#define DEN_BOARD_TFCMD 0x3C7000C4u
#define DEN_BOARD_TFDATA0 0x3C7000C8u
#define DEN_BOARD_TFPRE 0x3C7000D0u
#define DEN_BOARD_TSTAT 0x3C700118u
#define DEN_BOARD_TSTAT_CLEAR (0x07u << 16)
#define DEN_BOARD_VIC0_INTENABLE 0x38E00010u
#define DEN_BOARD_VIC0_INTENCLEAR 0x38E00014u
#define DEN_BOARD_VIC0_WAKE_MASK ((1u << 7) | (1u << 16) | (1u << 23))

#define DEN_GPIO_BASE 0x3CF00000u
#define DEN_GPIO_STRIDE 0x20u
#define DEN_GPIO_GROUPS 16u
#define DEN_PDAT6 0x3CF000C4u
#define DEN_PDAT6_PANEL_MASK 0x30u
#define DEN_PCON14 (DEN_GPIO_BASE + (14u * DEN_GPIO_STRIDE))

/* GPIOCMD: GPIO_BASE + 0x200 on the S5L8702. One write is one pin command.
 * The same address is DEN_GPIOCMD_ADDR in den_regs_s5l8702.h (HAL lane);
 * this board file keeps its own spelling beside its other GPIO facts. */
#define DEN_GPIOCMD_ADDR (DEN_GPIO_BASE + 0x200u)

/* S5L8702 clickwheel controller (donor s5l87xx.h WHEEL_BASE 0x3C200000). */
#define DEN_WHEEL_BASE 0x3C200000u
#define DEN_WHEEL_CON  (DEN_WHEEL_BASE + 0x00u)
#define DEN_WHEEL_GO   (DEN_WHEEL_BASE + 0x04u)
#define DEN_WHEEL_DIV  (DEN_WHEEL_BASE + 0x08u)
#define DEN_WHEEL_UNK  (DEN_WHEEL_BASE + 0x10u)
#define DEN_WHEEL_INT  (DEN_WHEEL_BASE + 0x14u)
#define DEN_WHEEL_RX   (DEN_WHEEL_BASE + 0x18u)
#define DEN_WHEEL_TX   (DEN_WHEEL_BASE + 0x1Cu)

#define DEN_WHEEL_POSITIONS      96u
#define DEN_WHEEL_FIFO_DRAIN_MAX 16u

/* Raw bit values matching shared/hal/den_wheel.h's DEN_WHEEL_RAW_* layout. */
#define DEN_BOARD_WHEEL_PHASE_A 0x0001u
#define DEN_BOARD_WHEEL_PHASE_B 0x0002u
#define DEN_BOARD_WHEEL_CENTRE  0x0004u
#define DEN_BOARD_WHEEL_PLAY    0x0008u
#define DEN_BOARD_WHEEL_MENU    0x0010u
#define DEN_BOARD_WHEEL_PREV    0x0040u
#define DEN_BOARD_WHEEL_NEXT    0x0080u

/* S5L8702 MIU (SDRAM controller). Donor firmware/export/s5l87xx.h. */
#define DEN_MIU_BASE 0x38100000u
#define DEN_MIU_CON (DEN_MIU_BASE + 0x00u)
#define DEN_MIU_COM (DEN_MIU_BASE + 0x04u)
#define DEN_MIU_AREF (DEN_MIU_BASE + 0x08u)
#define DEN_MIU_MRS (DEN_MIU_BASE + 0x0Cu)
#define DEN_MIU_SDPARA (DEN_MIU_BASE + 0x10u)

#define DEN_PMU_REG_AUTOENA 0x1Bu

/* OOCSTAT (PCF50635 reg 0x12) reports the external supply comparator's live,
 * debounced level: bit 2 is `EXTON2`, "EXTON2 voltage is above threshold"
 * (PCF50633 user manual, Table 14). The donor's ipod6g/pmu-6g.c names the same
 * bit `EXTON2` and uses it as "a charger/host is present" — its runtime handler
 * reads this register on both edges, so the same read is valid from a poll. */
#define DEN_PMU_REG_OOCSTAT 0x12u
#define DEN_PMU_OOCSTAT_EXTON2 0x04u

/* GPIOSTAT (PCF50635 reg 0x87): GPIO2 is the hold switch, active-low. Donor
 * ipod6g/pmu-target.h names the register and bit; pmu-6g.c inverts the bit. */
#define DEN_PMU_REG_GPIOSTAT 0x87u
#define DEN_PMU_GPIOSTAT_GPIO2 0x02u

/* Battery and charge state. Register numbers and field values are
 * `firmware/export/pcf5063x.h`; the channel's configuration is the donor's
 * (`ipod6g/adc-6g.c`, ADC_BATTERY): BATSNS in subtractive mode, 4-sample
 * average, 10-bit. */
#define DEN_PMU_REG_MBCS1 0x4Bu
#define DEN_PMU_REG_MBCS2 0x4Cu
#define DEN_PMU_REG_ADCC3 0x52u
#define DEN_PMU_REG_ADCC2 0x53u
#define DEN_PMU_REG_ADCC1 0x54u
#define DEN_PMU_REG_ADCS1 0x55u
#define DEN_PMU_REG_ADCS3 0x57u

#define DEN_PMU_ADCC1_BATSNS_SUBTR 0x10u
#define DEN_PMU_ADCC1_AVERAGE_4 0x04u
#define DEN_PMU_ADCC1_ADCSTART 0x01u
#define DEN_PMU_ADCS3_ADCRDY 0x80u
#define DEN_PMU_ADCS3_ADCDAT1L_MASK 0x03u

#define DEN_PMU_MBCS1_ADAPTPRES 0x04u
#define DEN_PMU_MBCS2_MBC_MASK 0x0Fu
#define DEN_PMU_MBC_USB_PRE 0x01u
#define DEN_PMU_MBC_USB_PRE_WAIT 0x02u
#define DEN_PMU_MBC_USB_FAST 0x03u
#define DEN_PMU_MBC_USB_FAST_WAIT 0x04u
#define DEN_PMU_MBC_ADP_PRE 0x06u
#define DEN_PMU_MBC_ADP_PRE_WAIT 0x07u
#define DEN_PMU_MBC_ADP_FAST 0x08u
#define DEN_PMU_MBC_ADP_FAST_WAIT 0x09u
#define DEN_PMU_MBC_BAT_FULL 0x0Au

/* The conversion's constants, from the donor's `pmu_adc_raw2mv()`: 2000 mV
 * full scale for the subtractive channel, 2250 mV offset, 10-bit (1023 steps).
 * The denominator is a compile-time constant, so the division is folded into a
 * multiply and a shift and no object carries `__aeabi_uidiv`. */
#define DEN_PMU_ADC_FULL_SCALE_MV 2000u
#define DEN_PMU_ADC_SUBTR_OFFSET_MV 2250u
#define DEN_PMU_ADC_10BIT_MAX 1023u

/* A 10-bit conversion at the PMU's ADC clock is well under a millisecond.
 * The 100 ms time bound is chosen (§14.2), not measured; real conversion and
 * I2C timing remain a §14.7 device item. The poll count is an independent
 * backstop for a frozen clock, so neither transactions nor time can hang the
 * only thread (§10.9). */
#define DEN_BOARD_6G_ADC_TIMEOUT_US 100000u
#define DEN_BOARD_6G_ADC_POLLS 20000u

/* The two registers that survived a hibernation, read before the cold-boot
 * table clears them. Donor ipod6g/pmu-6g.c pmu_is_hibernated(): the OF drives
 * GPIO3 low while the SDRAM is hibernated, and COLDBOOT in OOCSHDWN is clear
 * when the device came from NoPower instead of a clean off. */
#define DEN_PMU_REG_OOCSHDWN 0x0Cu
#define DEN_PMU_REG_GPIO3CFG 0x16u
#define DEN_PMU_OOCSHDWN_COLDBOOT 0x08u
#define DEN_PMU_GPIO3CFG_MASK 0x07u

/* Standby entry. OOCWAKE (0x0D) selects which external supplies can wake the
 * PMU: EXTON1 is bit 1 (0x02) and EXTON2 bit 2 (0x04) (donor power-6g.c
 * power_off() passes PCF5063X_OOCWAKE_EXTON2 | PCF5063X_OOCWAKE_EXTON1).
 * OOCSHDWN (0x0C) bit 0 is GOSTDBY: writing it puts the chip into standby,
 * which on this board is the power-off state (donor pmu-6g.c
 * pmu_enter_standby() writes 1 there). */
#define DEN_PMU_REG_OOCWAKE 0x0Du
#define DEN_PMU_OOCWAKE_EXTON1 0x02u
#define DEN_PMU_OOCWAKE_EXTON2 0x04u
#define DEN_PMU_OOCSHDWN_GOSTDBY 0x01u

/* --- panel 0: 8-bit command set ------------------------------------------- */

static const uint16_t panel0_init[] =
{
    C(0), 0x11u,            /* Sleep Out */
    M(30),                  /* donor: SLEEP 3 ticks */
    C(1), 0x35u, 0x00u,     /* Tearing Effect Line On */
    C(1), 0x3Au, 0x06u,     /* Pixel Format Set: RGB565, one transfer */
    C(1), 0x36u, 0x00u,     /* Memory Access Control */
    C(0), 0x13u,            /* Normal Mode On */
    END_
};

static const uint16_t panel0_on[] =
{
    C(0), 0x29u,            /* Display On */
    END_
};

static const uint16_t panel0_off[] =
{
    C(0), 0x28u,            /* Display Off */
    END_
};

/* --- panel 1: 8-bit command set, a different controller ------------------- */

static const uint16_t panel1_init[] =
{
    C(21), 0xB0u,
        0x3Au, 0x3Au, 0x80u, 0x80u, 0x0Au, 0x0Au, 0x0Au, 0x0Au,
        0x0Au, 0x0Au, 0x0Au, 0x0Au, 0x3Cu, 0x30u, 0x0Fu, 0x00u,
        0x01u, 0x54u, 0x06u, 0x66u, 0x66u,
    C(1), 0xB8u, 0xD8u,
    C(30), 0xB1u,
        0x14u, 0x59u, 0x00u, 0x15u, 0x57u, 0x27u, 0x04u, 0x85u,
        0x14u, 0x59u, 0x00u, 0x15u, 0x57u, 0x27u, 0x04u, 0x85u,
        0x14u, 0x09u, 0x15u, 0x57u, 0x27u, 0x04u, 0x05u,
        0x14u, 0x09u, 0x15u, 0x57u, 0x27u, 0x04u, 0x05u,
    C(1), 0xD2u, 0x01u,
    C(13), 0xE0u,
        0x00u, 0x00u, 0x00u, 0x05u, 0x0Bu, 0x12u, 0x16u, 0x1Fu,
        0x25u, 0x22u, 0x24u, 0x29u, 0x1Cu,
    C(13), 0xE1u,
        0x08u, 0x01u, 0x01u, 0x06u, 0x0Bu, 0x11u, 0x15u, 0x1Fu,
        0x27u, 0x26u, 0x29u, 0x2Fu, 0x1Eu,
    C(13), 0xE2u,
        0x07u, 0x01u, 0x01u, 0x05u, 0x09u, 0x0Fu, 0x13u, 0x1Eu,
        0x26u, 0x25u, 0x28u, 0x2Eu, 0x1Eu,
    C(13), 0xE3u,
        0x00u, 0x00u, 0x00u, 0x05u, 0x0Bu, 0x12u, 0x16u, 0x1Fu,
        0x25u, 0x22u, 0x24u, 0x29u, 0x1Cu,
    C(13), 0xE4u,
        0x08u, 0x01u, 0x01u, 0x06u, 0x0Bu, 0x11u, 0x15u, 0x1Fu,
        0x27u, 0x26u, 0x29u, 0x2Fu, 0x1Eu,
    C(13), 0xE5u,
        0x07u, 0x01u, 0x01u, 0x05u, 0x09u, 0x0Fu, 0x13u, 0x1Eu,
        0x26u, 0x25u, 0x28u, 0x2Eu, 0x1Eu,
    C(1), 0x3Au, 0x06u,     /* Pixel Format Set */
    C(1), 0xC2u, 0x00u,     /* Power Control */
    C(1), 0x35u, 0x00u,     /* Tearing Effect Line On */
    C(0), 0x11u,            /* Sleep Out */
    M(60),
    C(0), 0x13u,            /* Normal Mode On */
    END_
};

static const uint16_t panel1_on[] =
{
    C(0), 0x29u,            /* Display On */
    END_
};

/* --- panels 2 and 3: 16-bit register set ---------------------------------- */

/* The deep-standby release: six NOPs with 1280 µs between them, because the
 * panel has been without power and needs time to come up before it hears a
 * register write (donor comment: "release from deep standby mode"). The donor
 * writes this delay as DELAY16(20), which is 20 << 6 = 1280 µs; U1280 is that
 * number in a form the sequence word can carry. */
static const uint16_t panel23_init[] =
{
    C(0), 0x000u, U1280,
    C(0), 0x000u, U1280,
    C(0), 0x000u, U1280,
    C(0), 0x000u, U1280,
    C(0), 0x000u, U1280,
    C(0), 0x000u, U1280,

    /* display settings */
    C(1), 0x008u, 0x0808u,
    C(1), 0x010u, 0x0013u,
    C(1), 0x011u, 0x0300u,
    C(1), 0x012u, 0x0101u,
    C(1), 0x013u, 0x0A03u,
    C(1), 0x014u, 0x0A0Eu,
    C(1), 0x015u, 0x0A19u,
    C(1), 0x016u, 0x2402u,
    C(1), 0x018u, 0x0001u,
    C(1), 0x090u, 0x0021u,

    /* gamma, three banks of fourteen */
    C(1), 0x300u, 0x0307u, C(1), 0x301u, 0x0003u, C(1), 0x302u, 0x0402u,
    C(1), 0x303u, 0x0303u, C(1), 0x304u, 0x0300u, C(1), 0x305u, 0x0407u,
    C(1), 0x306u, 0x1C04u, C(1), 0x307u, 0x0307u, C(1), 0x308u, 0x0003u,
    C(1), 0x309u, 0x0402u, C(1), 0x30Au, 0x0303u, C(1), 0x30Bu, 0x0300u,
    C(1), 0x30Cu, 0x0407u, C(1), 0x30Du, 0x1C04u,

    C(1), 0x310u, 0x0707u, C(1), 0x311u, 0x0407u, C(1), 0x312u, 0x0306u,
    C(1), 0x313u, 0x0303u, C(1), 0x314u, 0x0300u, C(1), 0x315u, 0x0407u,
    C(1), 0x316u, 0x1C01u, C(1), 0x317u, 0x0707u, C(1), 0x318u, 0x0407u,
    C(1), 0x319u, 0x0306u, C(1), 0x31Au, 0x0303u, C(1), 0x31Bu, 0x0300u,
    C(1), 0x31Cu, 0x0407u, C(1), 0x31Du, 0x1C01u,

    C(1), 0x320u, 0x0206u, C(1), 0x321u, 0x0102u, C(1), 0x322u, 0x0404u,
    C(1), 0x323u, 0x0303u, C(1), 0x324u, 0x0300u, C(1), 0x325u, 0x0407u,
    C(1), 0x326u, 0x1C1Fu, C(1), 0x327u, 0x0206u, C(1), 0x328u, 0x0102u,
    C(1), 0x329u, 0x0404u, C(1), 0x32Au, 0x0303u, C(1), 0x32Bu, 0x0300u,
    C(1), 0x32Cu, 0x0407u, C(1), 0x32Du, 0x1C1Fu,

    /* GRAM and base image */
    C(1), 0x400u, 0x001Du,
    C(1), 0x401u, 0x0001u,
    C(1), 0x205u, 0x0060u,

    /* power */
    C(1), 0x007u, 0x0001u,
    C(1), 0x031u, 0x0071u,
    C(1), 0x110u, 0x0001u,
    C(1), 0x100u, 0x17B0u,
    C(1), 0x101u, 0x0220u,
    C(1), 0x102u, 0x00BDu,
    C(1), 0x103u, 0x1500u,
    C(1), 0x104u, 0x0103u,
    C(1), 0x105u, 0x0105u,

    /* the settle, then the display controller's own start */
    C(1), 0x007u, 0x0021u,
    C(1), 0x001u, 0x0110u,
    C(1), 0x003u, 0x0230u,
    C(1), 0x002u, 0x0500u,
    C(1), 0x007u, 0x0031u,
    C(1), 0x030u, 0x0007u,
    M(30),
    C(1), 0x030u, 0x03FFu,
    M(60),
    C(1), 0x007u, 0x0072u,
    M(150),
    END_
};

static const uint16_t panel23_on[] =
{
    C(1), 0x007u, 0x0173u,  /* Display On */
    END_
};

static const uint16_t panel23_off[] =
{
    C(1), 0x007u, 0x0172u,  /* Display Off */
    END_
};

/* Deep standby. The donor disables the last step (0x100 = 0x0704) because it
 * crashed Rockbox after a few seconds; that stays disabled here, with the
 * reason carried rather than the crash. */
static const uint16_t panel23_sleep[] =
{
    C(1), 0x007u, 0x0172u,  /* Display Off */
    C(1), 0x030u, 0x03FFu,
    M(90),
    C(1), 0x007u, 0x0120u,
    C(1), 0x030u, 0x0000u,
    C(1), 0x100u, 0x0780u,
    C(1), 0x007u, 0x0000u,

    /* power supply off: this is where the panel's GRAM is lost */
    C(1), 0x101u, 0x0260u,
    C(1), 0x102u, 0x00A9u,
    M(30),
    C(1), 0x100u, 0x0700u,
    END_
};

/* --- the two 8-bit panels share one sleep and one awake sequence --------- */

static const uint16_t panel8_sleep[] =
{
    C(0), 0x28u,            /* Display Off */
    M(50),
    C(0), 0x10u,            /* Sleep In */
    M(50),
    END_
};

static const uint16_t panel8_awake[] =
{
    C(0), 0x11u,            /* Sleep Out */
    M(60),
    END_
};

/* --- the table the board reports ----------------------------------------- */

/* Four entries and a two-bit index, so the index cannot leave the table and no
 * branch is needed to keep it there — which is also what §12.6 asks of a board
 * file: facts, not logic. */
static const den_lcd_panel panels[DEN_BOARD_6G_PANEL_TYPES] =
{
    {
        .width = (uint16_t)DEN_BOARD_6G_PANEL_W,
        .height = (uint16_t)DEN_BOARD_6G_PANEL_H,
        .type = 0u,
        .cmd_width = (uint8_t)DEN_LCD_CMD_8,
        .sleep_powers_off = 0u,
        .seq_init = panel0_init,
        .seq_on = panel0_on,
        .seq_off = panel0_off,
        .seq_sleep = panel8_sleep,
        .seq_awake = panel8_awake
    },
    {
        .width = (uint16_t)DEN_BOARD_6G_PANEL_W,
        .height = (uint16_t)DEN_BOARD_6G_PANEL_H,
        .type = 1u,
        .cmd_width = (uint8_t)DEN_LCD_CMD_8,
        .sleep_powers_off = 0u,
        .seq_init = panel1_init,
        .seq_on = panel1_on,
        .seq_off = panel0_off,
        .seq_sleep = panel8_sleep,
        .seq_awake = panel8_awake
    },
    {
        .width = (uint16_t)DEN_BOARD_6G_PANEL_W,
        .height = (uint16_t)DEN_BOARD_6G_PANEL_H,
        .type = 2u,
        .cmd_width = (uint8_t)DEN_LCD_CMD_16,
        .sleep_powers_off = 1u,
        .seq_init = panel23_init,
        .seq_on = panel23_on,
        .seq_off = panel23_off,
        .seq_sleep = panel23_sleep,
        .seq_awake = panel23_init
    },
    {
        .width = (uint16_t)DEN_BOARD_6G_PANEL_W,
        .height = (uint16_t)DEN_BOARD_6G_PANEL_H,
        .type = 3u,
        .cmd_width = (uint8_t)DEN_LCD_CMD_16,
        .sleep_powers_off = 1u,
        .seq_init = panel23_init,
        .seq_on = panel23_on,
        .seq_off = panel23_off,
        .seq_sleep = panel23_sleep,
        .seq_awake = panel23_init
    }
};

/* 6G GPIO pin functions, ports 0..15. Donor gpio-s5l8702.c (IPOD_6G). */
static const uint32_t gpio_pcon[DEN_GPIO_GROUPS] =
{
    0x5322222Fu, 0xEEEEEE00u, 0x2332EEEEu, 0x3333E222u,
    0x33333333u, 0x33333333u, 0x3F000E33u, 0xEEEEEEEEu,
    0xEEEEEEEEu, 0xEEEEEEEEu, 0xE0EEEEEEu, 0xEE00EE0Eu,
    0xEEEE0EEEu, 0xEEEEEEEEu, 0xEE2222EEu, 0xEEEE0EEEu
};

/* PCF50635 cold-boot rail and GPO configuration. Donor ipod6g/pmu-6g.c
 * pmu_preinit(): enables 3.0V LDO3 for the LCD, DOWN2/MEMLDO 1.8V for SDRAM,
 * GPOCFG=1 for the backlight boost NFET, and leaves HDD AUTOLDO off. */
static const uint8_t pmu_init_pairs[][2] =
{
    { 0x0Cu, 0x00u }, /* OOCSHDWN */
    { 0x2Du, 0x15u }, { 0x2Eu, 0x01u }, /* LDO1: 3000 mV, on */
    { 0x2Fu, 0x15u }, { 0x30u, 0x01u }, /* LDO2: 3000 mV, on */
    { 0x31u, 0x15u }, { 0x32u, 0x01u }, /* LDO3 (LCD): 3000 mV, on */
    { 0x33u, 0x09u }, { 0x34u, 0x01u }, /* LDO4 (codec): 1800 mV, on */
    { 0x35u, 0x15u }, { 0x36u, 0x00u }, /* LDO5: off */
    { 0x37u, 0x15u }, { 0x38u, 0x04u }, /* LDO6 (wheel): 3000 mV on GPIO2 */
    { 0x39u, 0x18u }, { 0x3Au, 0x00u }, /* HCLDO: off */
    { 0x3Bu, 0x00u }, { 0x3Cu, 0x8Cu }, /* STBYCTL1, STBYCTL2 */
    { 0x13u, 0x03u }, { 0x14u, 0x00u }, /* GPIOCTL, GPIO1CFG */
    { 0x15u, 0x00u }, { 0x16u, 0x07u }, /* GPIO2CFG, GPIO3CFG */
    { 0x22u, 0x2Fu }, { 0x23u, 0x01u }, /* DOWN2 (SDRAM): 1800 mV, on */
    { 0x24u, 0x00u }, { 0x25u, 0x10u }, /* DOWN2CTL, DOWN2MXC */
    { DEN_BOARD_PMU_DOWN1CTL, DEN_BOARD_DOWN1CTL_30US }, /* DOWN1CTL: 30 us DVM step */
    { 0x26u, 0x09u }, { 0x27u, 0x01u }, /* MEMLDO (SDRAM): 1800 mV, on */
    { 0x1Au, 0x6Fu }, { 0x1Bu, 0x00u }, /* AUTOLDO (HDD): 3400 mV, off */
    { 0x1Cu, 0x00u }, { 0x1Du, 0x59u }, /* AUTOCTL, AUTOMXC */
    { 0x19u, 0x08u }, { 0x58u, 0x00u }, /* SVMCTL, reserved */
    { 0x07u, 0xFFu }, { 0x08u, 0xFFu }, /* INT1M, INT2M */
    { 0x09u, 0xFFu }, { 0x0Au, 0xFFu }, /* INT3M, INT4M */
    { 0x0Bu, 0xFFu }, { 0x86u, 0xFFu }, /* INT5M, INT6M */
    { 0x0Du, 0xDFu }, { 0x0Eu, 0xAAu }, /* OOCWAKE, OOCTIM1 */
    { 0x0Fu, 0x4Au }, { 0x10u, 0x05u }, /* OOCTIM2, OOCMODE */
    { 0x11u, 0x27u },                   /* OOCCTL */
    { 0x17u, 0x01u },                   /* GPOCFG: LED NFET drive */
    { 0x29u, 0x00u }, { 0x2Au, 0x05u }, /* LEDENA off, LEDCTL */
    { 0x2Bu, 0x06u }                    /* LEDDIM */
};

/* The SDRAM controller's bring-up. Source: Rockbox
 * `system-s5l8702.c` miu_preinit(), with its `selfrefreshing` argument named
 * for what the caller knows: `hibernated` is 1 when the SDRAM kept its contents
 * through the last power state, so the part is already in self-refresh and its
 * mode registers are still programmed. Rockbox writes MIUCON = 0x11 first in
 * that case and skips the MRS and EMRS writes; it still does the controllers'
 * own register programming, because MIUCON = 0x80D comes after. */
static void miu_preinit(uint8_t hibernated)
{
    uint32_t i;

    if (hibernated != 0u)
    {
        den_hw_write32(DEN_MIU_CON, 0x11u);
    }

    den_hw_write32(DEN_MIU_CON, 0x80Du);
    den_hw_write32(DEN_MIU_BASE + 0xF0u, 0u);
    den_hw_write32(DEN_MIU_AREF, 0x6105Du);
    den_hw_write32(DEN_MIU_SDPARA, 0x1FB621u);

    den_hw_write32(DEN_MIU_BASE + 0x200u, 0x1845u);
    den_hw_write32(DEN_MIU_BASE + 0x204u, 0x1845u);
    den_hw_write32(DEN_MIU_BASE + 0x210u, 0x1800u);
    den_hw_write32(DEN_MIU_BASE + 0x214u, 0x1800u);
    den_hw_write32(DEN_MIU_BASE + 0x220u, 0x1845u);
    den_hw_write32(DEN_MIU_BASE + 0x224u, 0x1845u);
    den_hw_write32(DEN_MIU_BASE + 0x230u, 0x1885u);
    den_hw_write32(DEN_MIU_BASE + 0x234u, 0x1885u);
    den_hw_write32(DEN_MIU_BASE + 0x14u, 0x19u);
    den_hw_write32(DEN_MIU_BASE + 0x18u, 0x19u);
    den_hw_write32(DEN_MIU_BASE + 0x1Cu, 0x790682Bu);
    den_hw_write32(DEN_MIU_BASE + 0x314u,
                   den_hw_read32(DEN_MIU_BASE + 0x314u) & ~0x10u);

    for (i = 0u; i < 0x24u; i++)
    {
        uint32_t reg = DEN_MIU_BASE + 0x2Cu + (i * 4u);

        den_hw_write32(reg, den_hw_read32(reg) & ~(1u << 24));
    }

    den_hw_write32(DEN_MIU_BASE + 0x1CCu, 0x540u);
    den_hw_write32(DEN_MIU_BASE + 0x1D4u,
                   den_hw_read32(DEN_MIU_BASE + 0x1D4u) | 0x80u);

    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x233u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x333u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x333u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);
    den_hw_write32(DEN_MIU_COM, 0x33u);

    if (hibernated == 0u)
    {
        den_hw_write32(DEN_MIU_MRS, 0x33u);
        den_hw_write32(DEN_MIU_COM, 0x133u);
        den_hw_write32(DEN_MIU_COM, 0x33u);
        den_hw_write32(DEN_MIU_COM, 0x33u);
        den_hw_write32(DEN_MIU_COM, 0x33u);

        den_hw_write32(DEN_MIU_MRS, 0x8040u);
        den_hw_write32(DEN_MIU_COM, 0x133u);
        den_hw_write32(DEN_MIU_COM, 0x33u);
        den_hw_write32(DEN_MIU_COM, 0x33u);
        den_hw_write32(DEN_MIU_COM, 0x33u);
    }

    den_hw_write32(DEN_MIU_AREF, den_hw_read32(DEN_MIU_AREF) | 0x61000u);
}

den_err den_board_6g_preinit(den_pmu *pmu)
{
    uint32_t i;
    uint32_t count = (uint32_t)(sizeof pmu_init_pairs / sizeof pmu_init_pairs[0]);
    uint8_t gpio3cfg = 0u;
    uint8_t oocshdwn = 0u;
    uint8_t hibernated;
    uint8_t irq_dummy;
    den_err err;

    if ((pmu == NULL) || (pmu->initialised == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }

    den_hw_write32(DEN_CLKCON0,
                   den_hw_read32(DEN_CLKCON0) & ~DEN_CLKCON0_SDR_DISABLE);
    err = den_clock_enable(DEN_CLOCK_GATE_SMX);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_SM1);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_GPIO);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_TIMER);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_DMAC0);
    if (err != DEN_OK)
    {
        return err;
    }

    for (i = 0u; i < DEN_GPIO_GROUPS; i++)
    {
        uint32_t base = DEN_GPIO_BASE + (i * DEN_GPIO_STRIDE);

        den_hw_write32(base + 0x00u, gpio_pcon[i]);
        den_hw_write32(base + 0x0Cu, 0u);
        den_hw_write32(base + 0x10u, 0u);
    }

    /* Ask the PMU, before the table below writes 0x0C = 0, whether this boot
     * came out of hibernation: the SDRAM then still holds what it held and the
     * memory controller must not be put through a mode-register init it would
     * have to recover from. The order is the donor's (pmu_is_hibernated() runs
     * just before pmu_preinit()), and it is load-bearing — COLDBOOT is one of
     * the bits the table clears. */
    err = den_pmu_read(pmu, DEN_PMU_REG_GPIO3CFG, &gpio3cfg);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_pmu_read(pmu, DEN_PMU_REG_OOCSHDWN, &oocshdwn);
    if (err != DEN_OK)
    {
        return err;
    }
    hibernated = (((oocshdwn & DEN_PMU_OOCSHDWN_COLDBOOT) == 0u)
                  && ((gpio3cfg & DEN_PMU_GPIO3CFG_MASK) == 0u)) ? 1u : 0u;

    for (i = 0u; i < count; i++)
    {
        err = den_pmu_write(pmu, pmu_init_pairs[i][0], pmu_init_pairs[i][1]);
        if (err != DEN_OK)
        {
            return err;
        }
    }

    /* Clear latched PMU interrupts after masking them above. */
    for (i = 0x02u; i <= 0x06u; i++)
    {
        err = den_pmu_read(pmu, (uint8_t)i, &irq_dummy);
        if (err != DEN_OK)
        {
            return err;
        }
    }
    err = den_pmu_read(pmu, 0x85u, &irq_dummy);
    if (err != DEN_OK)
    {
        return err;
    }

    /* Let LDO3 (LCD 3.0V) and DOWN2/MEMLDO (SDRAM 1.8V) settle. */
    den_hw_wait_us(2000u);

    miu_preinit(hibernated);
    return DEN_OK;
}

den_err den_board_6g_ata_power(den_pmu *pmu, uint8_t on)
{
    if ((pmu == NULL) || (pmu->initialised == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }
    return den_pmu_write(pmu, DEN_PMU_REG_AUTOENA, (on != 0u) ? 1u : 0u);
}

den_err den_board_6g_power_off(den_pmu *pmu)
{
    den_err err;

    if ((pmu == NULL) || (pmu->initialised == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }

    /* The disk is the one rail that must not spin back up from standby. */
    err = den_board_6g_ata_power(pmu, 0u);
    if (err != DEN_OK)
    {
        return err;
    }

    err = den_pmu_write(pmu, DEN_PMU_REG_OOCWAKE,
                        (uint8_t)(DEN_PMU_OOCWAKE_EXTON1
                                  | DEN_PMU_OOCWAKE_EXTON2));
    if (err != DEN_OK)
    {
        return err;
    }

    /* Last, because this is the write that removes the supply. */
    return den_pmu_write(pmu, DEN_PMU_REG_OOCSHDWN,
                         DEN_PMU_OOCSHDWN_GOSTDBY);
}

den_err den_board_6g_usb_vbus(den_pmu *pmu, uint8_t *connected)
{
    uint8_t status = 0u;
    den_err err;

    if ((pmu == NULL) || (pmu->initialised == 0u) || (connected == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    err = den_pmu_read(pmu, DEN_PMU_REG_OOCSTAT, &status);
    if (err != DEN_OK)
    {
        return err;
    }

    *connected = ((status & DEN_PMU_OOCSTAT_EXTON2) != 0u) ? 1u : 0u;
    return DEN_OK;
}

den_err den_board_6g_hold(den_pmu *pmu, uint8_t *held)
{
    uint8_t status = 0u;
    den_err err;

    if ((pmu == NULL) || (pmu->initialised == 0u) || (held == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    err = den_pmu_read(pmu, DEN_PMU_REG_GPIOSTAT, &status);
    if (err != DEN_OK)
    {
        return err;
    }

    /* GPIO2 is active-low: clear is held, set is released. */
    *held = ((status & DEN_PMU_GPIOSTAT_GPIO2) == 0u) ? 1u : 0u;
    return DEN_OK;
}

void den_board_6g_usb_power(uint8_t high_power, uint8_t suspend)
{
    /* Port 11 pin 7: LTC4066 SUSP. High stops any USB draw (USB suspend). */
    den_hw_write32(DEN_GPIOCMD_ADDR,
                   0xb070eu | ((suspend != 0u) ? 1u : 0u));
    /* Port 11 pin 6: LTC4066 HPWR. High selects 500 mA, low 100 mA. */
    den_hw_write32(DEN_GPIOCMD_ADDR,
                   0xb060eu | ((high_power != 0u) ? 1u : 0u));
    /* Port 12 pin 1: disable battery charge while the USB commitment is
     * below the high-power limit, so a weak source is not oscillated by the
     * charge current on top of the device's own draw. */
    den_hw_write32(DEN_GPIOCMD_ADDR,
                   0xc010eu | ((high_power != 0u) ? 0u : 1u));
}

/* The donor's discharge curve, one point per 10%: `percent_to_volt_discharge`
 * in `powermgmt-6g.c`. Each point also carries the segment's slope in 8.8
 * fixed point, computed from the two voltages beside it so the interpolation
 * below is a multiply and a shift — a divide by (v_hi - v_lo) would be a
 * variable divisor and a libgcc call (§1.2). The slope of the last point is
 * unused. */
typedef struct den_board_6g_battery_point
{
    uint16_t millivolts;
    uint16_t percent;
    uint16_t slope256;
} den_board_6g_battery_point;

static const den_board_6g_battery_point den_board_6g_battery_curve[] =
{
    { 3500u,   0u, 15u }, /*  10% / 170 mV = 0.0588 %/mV */
    { 3670u,  10u, 51u }, /*  10% /  50 mV = 0.2    %/mV */
    { 3720u,  20u, 85u }, /*  10% /  30 mV = 0.333  %/mV */
    { 3750u,  30u, 128u }, /* 10% /  20 mV = 0.5    %/mV */
    { 3770u,  40u, 85u }, /*  10% /  30 mV = 0.333  %/mV */
    { 3800u,  50u, 42u }, /*  10% /  60 mV = 0.166  %/mV */
    { 3860u,  60u, 42u }, /*  10% /  60 mV = 0.166  %/mV */
    { 3920u,  70u, 42u }, /*  10% /  60 mV = 0.166  %/mV */
    { 3980u,  80u, 28u }, /*  10% /  90 mV = 0.111  %/mV */
    { 4070u,  90u, 25u }, /*  10% / 100 mV = 0.1    %/mV */
    { 4170u, 100u,  0u }
};

#define DEN_BOARD_6G_BATTERY_POINTS \
    ((uint32_t)(sizeof den_board_6g_battery_curve \
                / sizeof den_board_6g_battery_curve[0]))

/* 2000 mV / 1023 is 1.955 mV per step; with the 2250 mV subtractive offset the
 * full-scale reading is 4250 mV. Rounded, because a battery reading that always
 * loses the last millivolt is a reading that reads low for its whole life. */
static uint16_t den_board_6g_battery_mv(uint16_t raw)
{
    uint32_t mv = (((uint32_t)raw * DEN_PMU_ADC_FULL_SCALE_MV) + 511u)
                  / DEN_PMU_ADC_10BIT_MAX;

    return (uint16_t)(mv + DEN_PMU_ADC_SUBTR_OFFSET_MV);
}

static uint8_t den_board_6g_battery_percent(uint16_t millivolts)
{
    uint32_t i;

    if (millivolts <= den_board_6g_battery_curve[0].millivolts)
    {
        return 0u;
    }
    if (millivolts
        >= den_board_6g_battery_curve[DEN_BOARD_6G_BATTERY_POINTS - 1u]
               .millivolts)
    {
        return 100u;
    }

    for (i = 0u; (i + 1u) < DEN_BOARD_6G_BATTERY_POINTS; i++)
    {
        const den_board_6g_battery_point *lo = &den_board_6g_battery_curve[i];
        const den_board_6g_battery_point *hi = &den_board_6g_battery_curve[i + 1u];

        if (millivolts < hi->millivolts)
        {
            uint32_t span = (uint32_t)millivolts - (uint32_t)lo->millivolts;
            uint32_t percent = (uint32_t)lo->percent
                             + ((span * (uint32_t)lo->slope256) >> 8);

            return (uint8_t)percent;
        }
    }
    return 100u;
}

den_err den_board_6g_battery(den_pmu *pmu, den_battery_status *out)
{
    den_err err;
    uint8_t adcs1 = 0u;
    uint8_t adcs3 = 0u;
    uint8_t oocstat = 0u;
    uint8_t mbcs1 = 0u;
    uint8_t mbcs2 = 0u;
    uint32_t budget;
    den_time_t adc_started;
    uint16_t raw;
    uint8_t usb_present;
    uint8_t adapter_present;
    uint8_t mbc;

    if ((pmu == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (pmu->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }

    /* Arm the channel: divider off, ratio off, BATSNS subtractive, four-sample
     * average, 10-bit, start. Source: the donor's `pmu_read_adc()`. */
    err = den_pmu_write(pmu, DEN_PMU_REG_ADCC3, 0u);
    if (err == DEN_OK)
    {
        err = den_pmu_write(pmu, DEN_PMU_REG_ADCC2, 0u);
    }
    if (err == DEN_OK)
    {
        err = den_pmu_write(pmu, DEN_PMU_REG_ADCC1,
                            (uint8_t)(DEN_PMU_ADCC1_BATSNS_SUBTR
                                      | DEN_PMU_ADCC1_AVERAGE_4
                                      | DEN_PMU_ADCC1_ADCSTART));
    }
    if (err != DEN_OK)
    {
        return err;
    }

    /* Bounded wait for ADCRDY in both time and transactions. Source: the
     * donor's loop has no bound at all; §10.9 requires both backstops here. */
    adc_started = den_time_now();
    for (budget = 0u; ; budget++)
    {
        if ((den_time_since(adc_started) >= DEN_BOARD_6G_ADC_TIMEOUT_US)
            || (budget >= DEN_BOARD_6G_ADC_POLLS))
        {
            return DEN_ERR_TIMEOUT;
        }
        err = den_pmu_read(pmu, DEN_PMU_REG_ADCS3, &adcs3);
        if (err != DEN_OK)
        {
            return err;
        }
        if ((adcs3 & DEN_PMU_ADCS3_ADCRDY) != 0u)
        {
            break;
        }
    }

    err = den_pmu_read(pmu, DEN_PMU_REG_ADCS1, &adcs1);
    if (err != DEN_OK)
    {
        return err;
    }
    raw = (uint16_t)(((uint32_t)adcs1 << 2)
                     | (uint32_t)(adcs3 & DEN_PMU_ADCS3_ADCDAT1L_MASK));

    /* The charge state machine and the supply comparators. */
    err = den_pmu_read(pmu, DEN_PMU_REG_OOCSTAT, &oocstat);
    if (err == DEN_OK)
    {
        err = den_pmu_read(pmu, DEN_PMU_REG_MBCS1, &mbcs1);
    }
    if (err == DEN_OK)
    {
        err = den_pmu_read(pmu, DEN_PMU_REG_MBCS2, &mbcs2);
    }
    if (err != DEN_OK)
    {
        return err;
    }

    usb_present = ((oocstat & DEN_PMU_OOCSTAT_EXTON2) != 0u) ? 1u : 0u;
    adapter_present = ((mbcs1 & DEN_PMU_MBCS1_ADAPTPRES) != 0u) ? 1u : 0u;
    mbc = (uint8_t)(mbcs2 & DEN_PMU_MBCS2_MBC_MASK);

    out->millivolts = den_board_6g_battery_mv(raw);
    out->percent = den_board_6g_battery_percent(out->millivolts);
    out->usb_present = usb_present;

    /* A charge phase is any state between "pre-charge" and "fast charge",
     * whichever supply drives it; USB_SUSPEND (5) and HALT (11) are not
     * charge phases and PLAY (0) is the idle state. */
    out->charging = ((mbc == DEN_PMU_MBC_USB_PRE)
                     || (mbc == DEN_PMU_MBC_USB_PRE_WAIT)
                     || (mbc == DEN_PMU_MBC_USB_FAST)
                     || (mbc == DEN_PMU_MBC_USB_FAST_WAIT)
                     || (mbc == DEN_PMU_MBC_ADP_PRE)
                     || (mbc == DEN_PMU_MBC_ADP_PRE_WAIT)
                     || (mbc == DEN_PMU_MBC_ADP_FAST)
                     || (mbc == DEN_PMU_MBC_ADP_FAST_WAIT))
                    ? 1u : 0u;

    /* "Full" only means something while something is supplying: without a
     * cable the same MBC value can be a leftover from the last charge. */
    out->full = ((mbc == DEN_PMU_MBC_BAT_FULL)
                 && ((usb_present != 0u) || (adapter_present != 0u))) ? 1u : 0u;
    return DEN_OK;
}

const den_lcd_panel *den_board_6g_panel(void)
{
    /* The straps are two bits and the table has four entries: the index is the
     * board's whole opinion about which panel is fitted. */
    uint32_t index;

    (void)den_clock_enable(DEN_CLOCK_GATE_GPIO);
    index = (den_hw_read32(DEN_PDAT6) & DEN_PDAT6_PANEL_MASK) >> 4;

    /* The mask above is two bits, so the index is already 0..3. The `& 3u` is
     * the array's bound written next to the array: a strap read that changes
     * shape must not be able to index `panels` out of its four entries. */
    return &panels[index & 3u];
}

/* State for translating S5L8702 clickwheel packets into polled quadrature and
 * button bits. Every access runs from the single main-loop pass (§1.2). */
static uint32_t s_wheel_buttons;
static uint8_t  s_wheel_touched;
static uint8_t  s_wheel_virt_pos;
/* Absolute touch position is not a quadrature phase. A fresh touch can
 * land anywhere without advancing the phase seen by the input service. */
static uint8_t  s_wheel_phase;
static uint8_t  s_wheel_target_pos;

static uint32_t wheel_decode_buttons(uint32_t pkt, uint32_t shift)
{
    uint32_t bits = 0u;

    if ((pkt & (0x01u << shift)) != 0u)
    {
        bits |= DEN_BOARD_WHEEL_CENTRE;
    }
    if ((pkt & (0x02u << shift)) != 0u)
    {
        bits |= DEN_BOARD_WHEEL_NEXT;
    }
    if ((pkt & (0x04u << shift)) != 0u)
    {
        bits |= DEN_BOARD_WHEEL_PREV;
    }
    if ((pkt & (0x08u << shift)) != 0u)
    {
        bits |= DEN_BOARD_WHEEL_PLAY;
    }
    if ((pkt & (0x10u << shift)) != 0u)
    {
        bits |= DEN_BOARD_WHEEL_MENU;
    }
    return bits;
}

den_err den_board_6g_wheel_init(void)
{
    uint32_t pcon14;
    den_err err;

    s_wheel_buttons = 0u;
    s_wheel_touched = 0u;
    s_wheel_phase = 0u;
    s_wheel_virt_pos = 0u;
    s_wheel_target_pos = 0u;

    err = den_clock_enable(DEN_CLOCK_GATE_GPIO);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_CWHEEL);
    if (err != DEN_OK)
    {
        return err;
    }

    pcon14 = den_hw_read32(DEN_PCON14);
    den_hw_write32(DEN_PCON14, (pcon14 & ~0x00FFFF00u) | 0x00222200u);

    den_hw_write32(DEN_WHEEL_CON, 0u);
    den_hw_write32(DEN_WHEEL_INT, 7u);
    den_hw_write32(DEN_WHEEL_UNK, 1u);
    den_hw_write32(DEN_WHEEL_CON, 0x00380000u);
    den_hw_write32(DEN_WHEEL_DIV, 0x00020000u);
    den_hw_write32(DEN_WHEEL_TX,  0x8000023Au);
    den_hw_write32(DEN_WHEEL_GO,  den_hw_read32(DEN_WHEEL_GO) | 1u);
    return DEN_OK;
}

static int32_t wheel_distance(uint8_t from, uint8_t to)
{
    int32_t diff = (int32_t)to - (int32_t)from;
    if (diff < -((int32_t)DEN_WHEEL_POSITIONS / 2))
        diff += (int32_t)DEN_WHEEL_POSITIONS;
    else if (diff > ((int32_t)DEN_WHEEL_POSITIONS / 2))
        diff -= (int32_t)DEN_WHEEL_POSITIONS;
    return diff;
}

uint32_t den_board_6g_wheel_read(void)
{
    static const uint32_t phase_bits[4] = {
        0u,
        DEN_BOARD_WHEEL_PHASE_B,
        DEN_BOARD_WHEEL_PHASE_A | DEN_BOARD_WHEEL_PHASE_B,
        DEN_BOARD_WHEEL_PHASE_A
    };
    uint32_t i;

    for (i = 0u; i < DEN_WHEEL_FIFO_DRAIN_MAX; i++)
    {
        uint32_t int_flags = den_hw_read32(DEN_WHEEL_INT) & 0x07u;

        if (int_flags == 0u)
        {
            break;
        }
        if ((int_flags & 1u) != 0u)
        {
            uint32_t pkt = den_hw_read32(DEN_WHEEL_RX);

            if ((pkt & 0x800000FFu) == 0x8000001Au)
            {
                s_wheel_buttons = wheel_decode_buttons(pkt, 8u);
                if ((pkt & 0x40000000u) != 0u)
                {
                    uint8_t pos = (uint8_t)((pkt >> 16) & 0x7Fu);

                    if (pos < DEN_WHEEL_POSITIONS)
                    {
                        if (s_wheel_touched == 0u)
                        {
                            s_wheel_touched = 1u;
                            s_wheel_virt_pos = pos;
                        }
                        else
                        {
                            int32_t pending = wheel_distance(s_wheel_virt_pos,
                                                             s_wheel_target_pos);
                            int32_t motion = wheel_distance(s_wheel_target_pos, pos);
                            /* Drop unreported motion on reversal. Keep the
                             * phase so the decoder sees one legal edge. */
                            if (((pending > 0) && (motion < 0))
                                || ((pending < 0) && (motion > 0)))
                                s_wheel_virt_pos = s_wheel_target_pos;
                        }
                        s_wheel_target_pos = pos;
                    }
                }
                else
                {
                    s_wheel_touched = 0u;
                }
            }
            else if ((pkt & 0x8000FFFFu) == 0x8000023Au)
            {
                s_wheel_buttons = wheel_decode_buttons(pkt, 16u);
            }
        }
        den_hw_write32(DEN_WHEEL_INT, int_flags);
    }

    if ((s_wheel_touched != 0u) && (s_wheel_virt_pos != s_wheel_target_pos))
    {
        int32_t diff = wheel_distance(s_wheel_virt_pos, s_wheel_target_pos);
        if (diff > 0)
        {
            s_wheel_phase = (uint8_t)((s_wheel_phase + 1u) & 3u);
            s_wheel_virt_pos = (uint8_t)(s_wheel_virt_pos + 1u);
            if (s_wheel_virt_pos >= DEN_WHEEL_POSITIONS)
            {
                s_wheel_virt_pos = 0u;
            }
        }
        else if (diff < 0)
        {
            s_wheel_phase = (uint8_t)((s_wheel_phase + 3u) & 3u);
            if (s_wheel_virt_pos == 0u)
            {
                s_wheel_virt_pos = (uint8_t)(DEN_WHEEL_POSITIONS - 1u);
            }
            else
            {
                s_wheel_virt_pos = (uint8_t)(s_wheel_virt_pos - 1u);
            }
        }
    }

    return s_wheel_buttons | phase_bits[s_wheel_phase];
}

/* --- CPU perf levels, WFI idle and peripheral power gates (Wave 1A) -------
 *
 * Compact by necessity: this file is linked into the bootloader image
 * (129,024-byte ceiling), so the perf levels are three small tables and one
 * step helper, not a state machine per level. */

static const uint32_t den_board_clkcon1_by_perf[3] = {
    0x00404101u, /* BOOST:  216/108/54 MHz */
    0x40404101u, /* NORMAL: 108/108/54 MHz */
    0x41414301u  /* CRUISE:  54/54/27 MHz  */
};
static const uint32_t den_board_sm1_div_by_perf[3] = { 3u, 3u, 1u };
static const uint8_t den_board_down1out_by_perf[3] = {
    DEN_BOARD_DOWN1_1100MV, DEN_BOARD_DOWN1_1100MV, DEN_BOARD_DOWN1_1000MV
};

/* The level the clocks were last successfully moved to. Boots at NORMAL,
 * which is the level the ROM/PLL bring-up already runs at. */
static uint8_t s_cpu_perf = DEN_BOARD_PERF_NORMAL;

uint8_t den_board_6g_cpu_perf(void)
{
    return s_cpu_perf;
}

/* Apply one level's clock dividers. SM1 first, then CLKCON1 read-modify-write
 * over the four divider fields ([30:24], [22:16], [14:8], [5:0]) preserving
 * bits 31/23/15/7:6. When [30:24] changes, CLKCON0's CPU-div bit is cleared
 * before the write and its busy bits polled after — bounded by
 * DEN_CLOCK_SPIN_LIMIT so a register that never updates (host fake, QEMU)
 * exhausts the count instead of hanging the caller. */
static void den_board_perf_apply_clocks(uint8_t level)
{
    uint32_t cur;
    uint32_t next;
    uint32_t spins;

    den_hw_write32(DEN_BOARD_SM1_DIV, den_board_sm1_div_by_perf[level]);
    cur = den_hw_read32(DEN_BOARD_CLKCON1);
    next = (cur & DEN_BOARD_CLKCON1_PRESERVE)
           | (den_board_clkcon1_by_perf[level] & ~DEN_BOARD_CLKCON1_PRESERVE);
    if (((cur ^ next) & 0x7F000000u) != 0u)
    {
        uint32_t clkcon0 = den_hw_read32(DEN_CLKCON0);

        if ((clkcon0 & DEN_BOARD_CLKCON0_CPU_DIV_BIT) != 0u)
        {
            den_hw_write32(DEN_CLKCON0,
                           clkcon0 & ~DEN_BOARD_CLKCON0_CPU_DIV_BIT);
        }
        den_hw_write32(DEN_BOARD_CLKCON1, next);
        for (spins = 0u; spins < DEN_CLOCK_SPIN_LIMIT; spins++)
        {
            if ((den_hw_read32(DEN_CLKCON0)
                 & DEN_BOARD_CLKCON0_CPU_DIV_BUSY) == 0u)
            {
                break;
            }
        }
    }
    else
    {
        den_hw_write32(DEN_BOARD_CLKCON1, next);
    }
}

/* One adjacent step. Up (toward BOOST): voltage first, then clocks, so the
 * core never runs fast on the cruise voltage. Down: clocks first, then the
 * voltage is lowered onto a core that is already slow. `s_cpu_perf` moves
 * with the clocks; a refused downward voltage write therefore leaves the
 * recorded level at the new (slow-clock, high-voltage) state it really is. */
static den_err den_board_perf_step(den_pmu *pmu, uint8_t from, uint8_t to)
{
    den_err err;

    if (to < from)
    {
        if (den_board_down1out_by_perf[to] != den_board_down1out_by_perf[from])
        {
            err = den_pmu_write(pmu, DEN_BOARD_PMU_DOWN1OUT,
                                den_board_down1out_by_perf[to]);
            if (err != DEN_OK)
            {
                return err;
            }
        }
        den_board_perf_apply_clocks(to);
        s_cpu_perf = to;
        return DEN_OK;
    }

    den_board_perf_apply_clocks(to);
    s_cpu_perf = to;
    if (den_board_down1out_by_perf[to] != den_board_down1out_by_perf[from])
    {
        err = den_pmu_write(pmu, DEN_BOARD_PMU_DOWN1OUT,
                            den_board_down1out_by_perf[to]);
        if (err != DEN_OK)
        {
            return err;
        }
    }
    return DEN_OK;
}

den_err den_board_6g_set_cpu_perf(den_pmu *pmu, uint8_t level)
{
    den_err err;

    if ((pmu == NULL) || (pmu->initialised == 0u)
        || (level > (uint8_t)DEN_BOARD_PERF_CRUISE))
    {
        return DEN_ERR_ARGUMENT;
    }

    while (s_cpu_perf != level)
    {
        uint8_t next = (level < s_cpu_perf)
                       ? (uint8_t)(s_cpu_perf - 1u)
                       : (uint8_t)(s_cpu_perf + 1u);

        err = den_board_perf_step(pmu, s_cpu_perf, next);
        if (err != DEN_OK)
        {
            return err;
        }
    }
    return DEN_OK;
}

den_err den_board_6g_idle_us(uint32_t max_us)
{
    uint32_t vic;

    if (max_us == 0u)
    {
        return DEN_OK;
    }

    /* Timer F in interval mode on ECLK at 1 MHz (TFPRE 11 on 12 MHz ECLK):
     * TFCON = enable | ECLK/1 source | interval. Clear pending, load the
     * interval, then clear+enable. CPSR I stays set throughout: WFI exits
     * on any enabled VIC IRQ asserting nIRQ (ARM926EJ-S TRM), so enabling
     * TIMER32 | DMAC0 | WHEEL in VIC0 is the whole wake mechanism and no
     * handler or vector is needed. */
    den_hw_write32(DEN_BOARD_TFPRE, 11u);
    den_hw_write32(DEN_BOARD_TFCON, (1u << 12) | (4u << 8) | (1u << 6));
    den_hw_write32(DEN_BOARD_TSTAT, DEN_BOARD_TSTAT_CLEAR);
    den_hw_write32(DEN_BOARD_TFDATA0, max_us);
    den_hw_write32(DEN_BOARD_TFCMD, 0x03u);

    vic = den_hw_read32(DEN_BOARD_VIC0_INTENABLE);
    den_hw_write32(DEN_BOARD_VIC0_INTENABLE, vic | DEN_BOARD_VIC0_WAKE_MASK);

    den_hw_wfi();

    den_hw_write32(DEN_BOARD_TFCMD, 0u);
    den_hw_write32(DEN_BOARD_TSTAT, DEN_BOARD_TSTAT_CLEAR);
    /* Clear only the wake bits this idle enabled. Bits that were already
     * set in INTENABLE belong to another owner and must survive the sleep;
     * clearing the whole mask would silently disarm a pre-existing wake
     * source. */
    den_hw_write32(DEN_BOARD_VIC0_INTENCLEAR,
                   DEN_BOARD_VIC0_WAKE_MASK & ~vic);
    return DEN_OK;
}

den_err den_board_6g_wheel_power(den_pmu *pmu, uint8_t on)
{
    den_err err;
    uint8_t status = 0u;
    uint8_t held;

    if ((pmu == NULL) || (pmu->initialised == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }

    if (on == 0u)
    {
        s_wheel_buttons = 0u;
        s_wheel_touched = 0u;
        err = den_clock_disable(DEN_CLOCK_GATE_CWHEEL);
        if (err != DEN_OK)
        {
            return err;
        }
        return den_pmu_write(pmu, DEN_BOARD_PMU_LDO6CTL, DEN_BOARD_LDO6_OFF);
    }

    /* GPIO2-gated LDO6 (0x04): the rail follows the hold pin in hardware, so
     * this cannot power the wheel while Hold is engaged. The clock gate is
     * only opened when the switch is in fact released (GPIO2 set). */
    err = den_pmu_write(pmu, DEN_BOARD_PMU_LDO6CTL, DEN_BOARD_LDO6_GPIO2_ON);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_pmu_read(pmu, DEN_PMU_REG_GPIOSTAT, &status);
    if (err != DEN_OK)
    {
        return err;
    }
    held = ((status & DEN_PMU_GPIOSTAT_GPIO2) == 0u) ? 1u : 0u;
    if (held != 0u)
    {
        return den_clock_disable(DEN_CLOCK_GATE_CWHEEL);
    }
    return den_clock_enable(DEN_CLOCK_GATE_CWHEEL);
}

den_err den_board_6g_lcd_clock(uint8_t on)
{
    /* Only the LCD gate. DMAC0 (gate 25) is shared by the LCD channel and
     * the I2S audio channel; gating it here would stop audio playback, so
     * it is never touched from display power management. */
    return (on != 0u) ? den_clock_enable(DEN_CLOCK_GATE_LCD)
                      : den_clock_disable(DEN_CLOCK_GATE_LCD);
}

den_err den_board_6g_disable_unused_sram(void)
{
    /* SM1/IRAM1 only: DenPod runs from DRAM (see the header). SMX, the SDRAM
     * controller DenPod does run on, is untouched. */
    return den_clock_disable(DEN_CLOCK_GATE_SM1);
}
