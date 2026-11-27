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
#include "den_hw.h"

#define C(n) DEN_LCD_CMD(n)
#define U(n) DEN_LCD_US(n)
#define M(n) DEN_LCD_MS(n)
#define END_ DEN_LCD_END

/* PDAT6, S5L8702: GPIO_BASE 0x3CF00000, data at +0x04, port stride 1 << 5. */
#define DEN_PDAT6 0x3CF000C4u
#define DEN_PDAT6_PANEL_MASK 0x30u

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
 * register write (donor comment: "release from deep standby mode"). */
static const uint16_t panel23_init[] =
{
    C(0), 0x000u, U(1280),
    C(0), 0x000u, U(1280),
    C(0), 0x000u, U(1280),
    C(0), 0x000u, U(1280),
    C(0), 0x000u, U(1280),
    C(0), 0x000u, U(1280),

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

const den_lcd_panel *den_board_6g_panel(void)
{
    /* The straps are two bits and the table has four entries: the index is the
     * board's whole opinion about which panel is fitted. */
    uint32_t index = (den_hw_read32(DEN_PDAT6) & DEN_PDAT6_PANEL_MASK) >> 4;

    return &panels[index];
}
