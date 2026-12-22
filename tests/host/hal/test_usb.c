/* SPDX-License-Identifier: GPL-2.0-or-later */
/* den_test_usb.c — the OTG core and its PHY as a register model.
 *
 * §12.17: the driver under test is the device's own source. This file is the
 * chip: a register file at the two addresses the S5L8702 gives the PHY and the
 * core, plus the handful of side effects the suite has to cause — a SETUP
 * packet arriving, an IN packet completing, an OUT packet carrying data.
 *
 * The addresses and bits are repeated here rather than read from
 * den_regs_s5l8702.h, so the driver and the model are two copies of the chip
 * that have to agree (§12.17, the same rule den_fake_panel.c follows). A typo
 * in one is then a failing case instead of two files that agree with each
 * other and not with the hardware.
 *
 * The model also owns the board's VBUS answer, because that is one register on
 * the PMU behind the I2C model in ../fake/. Its case is here rather than in the
 * bus suite because it is the USB path's input, and this is the suite that
 * knows what to do with it.
 */
#include <stdint.h>
#include <string.h>

#include "den_board_6g.h"
#include "den_clock.h"
#include "den_fake_clock.h"
#include "den_fake_i2c.h"
#include "den_pmu.h"
#include "den_test.h"
#include "den_usb.h"

/* --- the chip, as addresses ------------------------------------------------ */

#define PHY_BASE 0x3C400000u
#define PHY_WORDS 64u
#define OTG_BASE 0x38400000u
#define OTG_WORDS 1024u             /* 0x000..0xFFC, enough for PCGCCTL */

#define R_OPHYPWR 0x00u
#define R_OPHYCLK 0x04u
#define R_ORSTCON 0x08u
#define R_OPHYUNK3 0x18u
#define R_OPHYUNK1 0x1Cu
#define R_OPHYUNK2 0x44u

#define R_GAHBCFG 0x008u
#define R_GUSBCFG 0x00Cu
#define R_GRSTCTL 0x010u
#define R_GINTSTS 0x014u
#define R_GINTMSK 0x018u
#define R_GRXFSIZ 0x024u
#define R_GNPTXFSIZ 0x028u
#define R_GHWCFG2 0x048u
#define R_GHWCFG3 0x04Cu
#define R_GHWCFG4 0x050u
#define R_DIEPTXF1 0x104u
#define R_DIEPTXF2 0x108u
#define R_DCFG 0x800u
#define R_DCTL 0x804u
#define R_DSTS 0x808u
#define R_DIEPMSK 0x810u
#define R_DOEPMSK 0x814u
#define R_DAINT 0x818u
#define R_DAINTMSK 0x81Cu
#define R_DTHRCTL 0x830u
#define R_PCGCCTL 0xE00u

#define R_DIEPCTL(n) (0x900u + (0x20u * (n)))
#define R_DIEPINT(n) (0x908u + (0x20u * (n)))
#define R_DIEPTSIZ(n) (0x910u + (0x20u * (n)))
#define R_DIEPDMA(n) (0x914u + (0x20u * (n)))
#define R_DOEPCTL(n) (0xB00u + (0x20u * (n)))
#define R_DOEPINT(n) (0xB08u + (0x20u * (n)))
#define R_DOEPTSIZ(n) (0xB10u + (0x20u * (n)))
#define R_DOEPDMA(n) (0xB14u + (0x20u * (n)))

/* Bits. The model uses the same spellings as the driver's private block. */
#define B_GAHBCFG_GINT (1u << 0)
#define B_GAHBCFG_DMAEN (1u << 5)
#define B_GRSTCTL_AHBIDL (1u << 31)
#define B_GINTSTS_OEPINT (1u << 19)
#define B_GINTSTS_IEPINT (1u << 18)
#define B_GINTSTS_ENUMDNE (1u << 13)
#define B_GINTSTS_USBRST (1u << 12)
#define B_DCTL_SDIS (1u << 1)
#define B_EPCTL_EPENA (1u << 31)
#define B_EPCTL_SETD0PIDEF (1u << 28)
#define B_EPCTL_STALL (1u << 21)
#define B_EPCTL_EPTYP_MASK (0x3u << 18)
#define B_EPCTL_USBAEP (1u << 15)
#define B_EPINT_XFRC (1u << 0)
/* Bit 3: STUP in OUT, TOC (timeout) in IN — the model spells both. */
#define B_EPINT_TOC (1u << 3)
#define B_EPINT_STUP (1u << 3)
#define B_TSIZ_PKTCNT_MASK (0x3FFu << 19)
#define B_TSIZ_XFERSIZE_MASK 0x7FFFFu

#define FIFO_RX_WORDS 0x360u
#define FIFO_NPTX_WORDS 0x40u
#define FIFO_PTX_WORDS 0x180u

/* --- the model's state ----------------------------------------------------- */

static uint32_t s_phy[PHY_WORDS];
static uint32_t s_otg[OTG_WORDS];
static uint32_t s_phy_writes;
static uint32_t s_grstctl_writes;
static uint8_t s_grstctl_stuck;
static uint32_t s_cache_cleans;
static uint32_t s_cache_bytes;
static uint32_t s_waits;
static uint32_t s_wait_us;
static uint32_t s_ghwcfg2_stall_reads; /* reads that still answer zero */
static den_usb *s_dut;

static uint32_t *otg_slot(uint32_t offset)
{
    return &s_otg[offset >> 2];
}

static int is_ep_int(uint32_t offset)
{
    uint32_t ep;

    for (ep = 0u; ep <= DEN_USB_BULK_EPS; ep++)
    {
        if ((offset == R_DIEPINT(ep)) || (offset == R_DOEPINT(ep)))
        {
            return 1;
        }
    }
    return 0;
}

static uint32_t model_daint(void)
{
    uint32_t value = 0u;
    uint32_t ep;

    for (ep = 0u; ep <= DEN_USB_BULK_EPS; ep++)
    {
        if (*otg_slot(R_DIEPINT(ep)) != 0u)
        {
            value |= 1u << ep;
        }
        if (*otg_slot(R_DOEPINT(ep)) != 0u)
        {
            value |= 1u << (16u + ep);
        }
    }
    return value;
}

uint32_t den_hw_read32(uint32_t address)
{
    if ((address >= 0x3C500000u) && (address < 0x3C500100u))
    {
        return den_fake_clock_read(address);
    }
    if ((address >= 0x3C600000u) && (address < 0x3C600100u))
    {
        return fp_i2c_read(address);
    }
    if ((address >= PHY_BASE) && (address < (PHY_BASE + 0x100u)))
    {
        return s_phy[(address - PHY_BASE) >> 2];
    }
    if ((address >= OTG_BASE) && (address < (OTG_BASE + 0x1000u)))
    {
        uint32_t offset = address - OTG_BASE;

        if (offset == R_GRSTCTL)
        {
            return (s_grstctl_stuck != 0u) ? 0u : B_GRSTCTL_AHBIDL;
        }
        if (offset == R_DAINT)
        {
            return model_daint();
        }
        if ((offset == R_GHWCFG2) && (s_ghwcfg2_stall_reads != 0u))
        {
            /* A core still settling after the PHY sequence: zero for a few
             * reads, then the real value. */
            s_ghwcfg2_stall_reads--;
            return 0u;
        }
        return s_otg[offset >> 2];
    }
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if ((address >= 0x3C500000u) && (address < 0x3C500100u))
    {
        den_fake_clock_write(address, value);
        return;
    }
    if ((address >= 0x3C600000u) && (address < 0x3C600100u))
    {
        fp_i2c_write(address, value);
        return;
    }
    if ((address >= PHY_BASE) && (address < (PHY_BASE + 0x100u)))
    {
        s_phy[(address - PHY_BASE) >> 2] = value;
        s_phy_writes++;
        return;
    }
    if ((address >= OTG_BASE) && (address < (OTG_BASE + 0x1000u)))
    {
        uint32_t offset = address - OTG_BASE;

        if (offset == R_GRSTCTL)
        {
            /* The core clears a reset or flush command when it is done. */
            s_grstctl_writes++;
            return;
        }
        if (offset == R_GINTSTS)
        {
            *otg_slot(offset) &= ~value;
            return;
        }
        if (is_ep_int(offset) != 0)
        {
            *otg_slot(offset) &= ~value;
            return;
        }
        *otg_slot(offset) = value;
    }
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    s_cache_cleans++;
    s_cache_bytes += bytes;
}

void den_hw_wait_us(uint32_t us)
{
    s_waits++;
    s_wait_us += us;
}

static void model_reset(void)
{
    memset(s_phy, 0, sizeof s_phy);
    memset(s_otg, 0, sizeof s_otg);
    s_phy_writes = 0u;
    s_grstctl_writes = 0u;
    s_grstctl_stuck = 0u;
    s_cache_cleans = 0u;
    s_cache_bytes = 0u;
    s_waits = 0u;
    s_wait_us = 0u;
    s_ghwcfg2_stall_reads = 0u;
    s_dut = NULL;

    /* A core with nine endpoints, internal DMA, dedicated FIFOs and the
     * S5L8702's 0x820 words. Source: GHWCFG2/3/4 layouts in the donor's
     * usb-designware.c usb_dw_check_hw(). */
    *otg_slot(R_GHWCFG2) = 0x00002010u; /* 9 EPs, DMA at 2 */
    *otg_slot(R_GHWCFG3) = 0x08200000u; /* 0x820 words */
    *otg_slot(R_GHWCFG4) = 0x0E000000u; /* dedicated, 3 TX FIFOs */

    den_fake_clock_reset();
    fp_i2c_reset();
}

/* The host has to cause what the core does. These are the four events the
 * driver's poll handles, plus the two completions. */
static void model_irq(uint32_t bits)
{
    *otg_slot(R_GINTSTS) |= bits;
}

static void model_setup(const uint8_t bytes[8])
{
    uintptr_t dma = (uintptr_t)s_dut->ep0_setup;

    memcpy((void *)dma, bytes, 8u);
    *otg_slot(R_DOEPTSIZ(0)) &= ~0x7Fu;
    *otg_slot(R_DOEPINT(0)) |= B_EPINT_STUP;
    model_irq(B_GINTSTS_OEPINT);
}

static void model_ep0_in_complete(void)
{
    *otg_slot(R_DIEPTSIZ(0)) &= ~0x7Fu;
    *otg_slot(R_DIEPINT(0)) |= B_EPINT_XFRC;
    model_irq(B_GINTSTS_IEPINT);
}

static void model_ep0_in_timeout(void)
{
    *otg_slot(R_DIEPINT(0)) |= B_EPINT_TOC;
    model_irq(B_GINTSTS_IEPINT);
}

static void model_ep0_out_complete(void)
{
    *otg_slot(R_DOEPTSIZ(0)) &= ~0x7Fu;
    *otg_slot(R_DOEPINT(0)) |= B_EPINT_XFRC;
    model_irq(B_GINTSTS_OEPINT);
}

static void model_bulk_in_complete(uint8_t ep)
{
    *otg_slot(R_DIEPTSIZ(ep)) &= ~B_TSIZ_XFERSIZE_MASK;
    *otg_slot(R_DIEPINT(ep)) |= B_EPINT_XFRC;
    model_irq(B_GINTSTS_IEPINT);
}

static void model_bulk_out_complete(uint8_t ep, const uint8_t *data,
                                    uint32_t len)
{
    uint32_t *tsiz = otg_slot(R_DOEPTSIZ(ep));
    uint32_t total = *tsiz & B_TSIZ_XFERSIZE_MASK;
    uintptr_t dma = s_dut->bulk[ep][DEN_USB_DIR_OUT].address;

    memcpy((void *)dma, data, len);
    *tsiz = (*tsiz & ~B_TSIZ_XFERSIZE_MASK) | (total - len);
    *otg_slot(R_DOEPINT(ep)) |= B_EPINT_XFRC;
    model_irq(B_GINTSTS_OEPINT);
}

/* --- the suite's capture --------------------------------------------------- */

#define REPLY_NONE 0u
#define REPLY_ACK 1u
#define REPLY_SEND 2u
#define REPLY_STALL 3u

typedef struct test_capture
{
    den_usb *usb;

    uint32_t setup_calls;
    uint32_t reset_calls;
    uint32_t configured_calls;
    uint32_t in_calls;
    uint32_t out_calls;

    den_usb_setup setup;
    uint32_t setup_data_len;

    uint8_t configuration;
    /* What EP0 looked like *inside* the configured callback. A SET_CONFIGURATION
     * answer is only race-free if the bulk endpoints were enabled before the
     * status ZLP was armed, so the suite records both facts at the call. */
    uint8_t configured_ep0_state;
    uint32_t configured_diepctl;

    uint8_t in_ep;
    uint32_t in_len;

    uint8_t out_ep;
    const void *out_data;
    uint32_t out_len;

    uint8_t reply_mode;
    uint8_t reply[64] __attribute__((aligned(4)));
    uint32_t reply_len;
    den_err reply_err;
} test_capture;

static test_capture g_cap;
static den_usb g_usb;

static void on_setup(void *ctx, const den_usb_setup *setup,
                     const void *data, uint32_t len)
{
    test_capture *c = (test_capture *)ctx;

    c->setup_calls++;
    c->setup = *setup;
    c->setup_data_len = len;
    (void)data;

    if (c->reply_mode == REPLY_SEND)
    {
        c->reply_err = den_usb_ep0_send(c->usb, c->reply, c->reply_len);
    }
    else if (c->reply_mode == REPLY_ACK)
    {
        c->reply_err = den_usb_ep0_ack(c->usb);
    }
    else if (c->reply_mode == REPLY_STALL)
    {
        c->reply_err = den_usb_ep0_stall(c->usb);
    }
}

static void on_bulk_out(void *ctx, uint8_t ep, const void *data, uint32_t len)
{
    test_capture *c = (test_capture *)ctx;

    c->out_calls++;
    c->out_ep = ep;
    c->out_data = data;
    c->out_len = len;
}

static void on_bulk_in(void *ctx, uint8_t ep, uint32_t len)
{
    test_capture *c = (test_capture *)ctx;

    c->in_calls++;
    c->in_ep = ep;
    c->in_len = len;
}

static void on_bus_reset(void *ctx)
{
    test_capture *c = (test_capture *)ctx;

    c->reset_calls++;
}

static void on_configured(void *ctx, uint8_t configuration)
{
    test_capture *c = (test_capture *)ctx;

    c->configured_calls++;
    c->configuration = configuration;
    c->configured_ep0_state = c->usb->ep0_state;
    c->configured_diepctl = *otg_slot(R_DIEPCTL(0));
}

static const den_usb_callbacks g_callbacks =
{
    on_setup,
    on_bulk_out,
    on_bulk_in,
    on_bus_reset,
    on_configured
};

static void fresh(void)
{
    memset(&g_usb, 0, sizeof g_usb);
    memset(&g_cap, 0, sizeof g_cap);
    model_reset();
    g_cap.usb = &g_usb;
    s_dut = &g_usb;
}

static int init_ok(void)
{
    CHECK_EQ(den_usb_init(&g_usb, &g_callbacks, &g_cap), DEN_OK);
    CHECK_EQ(g_usb.initialised, 1u);
    return 0;
}

static uint32_t reg(uint32_t offset)
{
    return *otg_slot(offset);
}

/* --- the cases ------------------------------------------------------------- */

static int case_init_refuses_the_qemu_core(void)
{
    fresh();
    *otg_slot(R_GHWCFG2) = 0u;

    CHECK_EQ(den_usb_init(&g_usb, &g_callbacks, &g_cap),
             DEN_ERR_UNSUPPORTED);
    CHECK_EQ(g_usb.initialised, 0u);
    CHECK_EQ(g_usb.powered, 0u);
    /* PHY-first (the donor's order): the PHY sequence ran before the bounded
     * GHWCFG2 poll gave up, and the refusal powered it back down — OPHYPWR
     * all ones, ORSTCON shutdown, PCGCCTL stopped — with both gates closed. */
    CHECK(s_phy_writes > 0u);
    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0xFu);
    CHECK_EQ(s_phy[R_ORSTCON >> 2], 7u);
    CHECK_EQ(reg(R_PCGCCTL), 1u);
    CHECK(s_wait_us >= 10000u); /* the bounded poll, not an unbounded hang */
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 0);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 0);
    return 0;
}

static int case_init_tolerates_a_settling_core(void)
{
    fresh();
    s_ghwcfg2_stall_reads = 3u; /* GHWCFG2 reads zero three times, then real */

    CHECK_EQ(init_ok(), 0);
    CHECK_EQ(s_ghwcfg2_stall_reads, 0u);
    CHECK_EQ(g_usb.powered, 1u);
    CHECK_EQ(reg(R_PCGCCTL), 0u); /* PHY clock on, as the donor leaves it */
    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 1);
    return 0;
}

static int case_init_times_out_and_powers_off(void)
{
    fresh();
    s_grstctl_stuck = 1u; /* AHBIDL never comes back */

    CHECK_EQ(den_usb_init(&g_usb, &g_callbacks, &g_cap), DEN_ERR_TIMEOUT);
    CHECK_EQ(g_usb.initialised, 0u);
    CHECK_EQ(g_usb.powered, 0u);
    CHECK_EQ(g_usb.timeouts, 1u);
    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0xFu);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 0);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 0);
    return 0;
}

static int case_init_powers_and_configures(void)
{
    fresh();
    CHECK_EQ(init_ok(), 0);

    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 1);

    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0u);
    CHECK_EQ(s_phy[R_OPHYUNK1 >> 2], 1u);
    CHECK_EQ(s_phy[R_OPHYUNK2 >> 2], 0xE3Fu);
    CHECK_EQ(s_phy[R_OPHYUNK3 >> 2], 0x600u);
    CHECK_EQ(s_phy[R_OPHYCLK >> 2], 0u);
    CHECK_EQ(s_phy[R_ORSTCON >> 2], 0u);
    CHECK_EQ(reg(R_PCGCCTL), 0u); /* PHY clock on before the GHWCFG checks */
    CHECK_EQ(reg(R_DIEPMSK), B_EPINT_XFRC | B_EPINT_TOC);

    CHECK_EQ(reg(R_GRXFSIZ), FIFO_RX_WORDS);
    CHECK_EQ(reg(R_GNPTXFSIZ), (FIFO_NPTX_WORDS << 16) | FIFO_RX_WORDS);
    CHECK_EQ(reg(R_DIEPTXF1),
             (FIFO_PTX_WORDS << 16) | (FIFO_RX_WORDS + FIFO_NPTX_WORDS));
    CHECK_EQ(reg(R_DIEPTXF2),
             (FIFO_PTX_WORDS << 16)
             | (FIFO_RX_WORDS + FIFO_NPTX_WORDS + FIFO_PTX_WORDS));

    CHECK((reg(R_GAHBCFG) & (B_GAHBCFG_GINT | B_GAHBCFG_DMAEN))
          == (B_GAHBCFG_GINT | B_GAHBCFG_DMAEN));
    CHECK_EQ(reg(R_GINTMSK),
             B_GINTSTS_USBRST | B_GINTSTS_ENUMDNE
             | B_GINTSTS_IEPINT | B_GINTSTS_OEPINT);
    CHECK_EQ(reg(R_DCTL) & B_DCTL_SDIS, 0u); /* soft-connected */
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_SETUP);
    CHECK(s_grstctl_writes >= 2u); /* CSRST and the FIFO flush */
    CHECK(s_wait_us > 400u);       /* PHY settle before the core was touched */
    return 0;
}

static int case_reset_enumeration_and_address(void)
{
    fresh();
    CHECK_EQ(init_ok(), 0);

    model_irq(B_GINTSTS_USBRST);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.reset_calls, 1u);
    CHECK_EQ(g_usb.resets, 1u);
    CHECK_EQ(g_usb.configured, 0u);
    CHECK_EQ(reg(R_DCFG) & 0x7F0u, 0u);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);

    /* DSTS[2:1] = 00 is high speed. */
    *otg_slot(R_DSTS) = 0u;
    model_irq(B_GINTSTS_ENUMDNE);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.high_speed, 1u);

    /* 01 is full speed. */
    *otg_slot(R_DSTS) = 4u;
    model_irq(B_GINTSTS_ENUMDNE);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.high_speed, 0u);

    CHECK_EQ(den_usb_set_address(&g_usb, 9u), DEN_OK);
    CHECK_EQ(reg(R_DCFG) & 0x7F0u, 9u << 4);
    CHECK_EQ(g_usb.address, 9u);
    CHECK_EQ(den_usb_set_address(&g_usb, 128u), DEN_ERR_ARGUMENT);

    /* A bus reset puts the address back to zero as the core does. */
    model_irq(B_GINTSTS_USBRST);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.reset_calls, 2u);
    CHECK_EQ(reg(R_DCFG) & 0x7F0u, 0u);
    return 0;
}

static int case_ep0_setup_then_data_in(void)
{
    static const uint8_t setup[8] =
    {
        0x80u, 0x06u, 0x00u, 0x01u, 0x00u, 0x00u, 0x12u, 0x00u
    };

    fresh();
    CHECK_EQ(init_ok(), 0);

    g_cap.reply_mode = REPLY_SEND;
    g_cap.reply_len = 18u;
    g_cap.reply[0] = 0x12u;
    g_cap.reply[1] = 0x01u;

    model_setup(setup);
    den_usb_poll(&g_usb);

    CHECK_EQ(g_cap.setup_calls, 1u);
    CHECK_EQ(g_cap.setup.bmRequestType, 0x80u);
    CHECK_EQ(g_cap.setup.bRequest, 6u);
    CHECK_EQ(g_cap.setup.wValue, 0x0100u);
    CHECK_EQ(g_cap.setup.wLength, 18u);
    CHECK_EQ(g_cap.reply_err, DEN_OK);
    CHECK_EQ(reg(R_DIEPDMA(0)), (uint32_t)(uintptr_t)g_cap.reply);
    CHECK_EQ(reg(R_DIEPTSIZ(0)) & B_TSIZ_XFERSIZE_MASK, 18u);
    CHECK_EQ((reg(R_DIEPTSIZ(0)) & B_TSIZ_PKTCNT_MASK) >> 19, 1u);
    CHECK_EQ(reg(R_DIEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_DATA_IN);

    model_ep0_in_complete();
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STATUS_OUT);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);

    model_ep0_out_complete();
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_SETUP);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);
    return 0;
}

static int case_ep0_toc_timeout_rearms_setup(void)
{
    static const uint8_t setup[8] =
    {
        0x80u, 0x06u, 0x00u, 0x01u, 0x00u, 0x00u, 0x12u, 0x00u
    };

    fresh();
    CHECK_EQ(init_ok(), 0);

    g_cap.reply_mode = REPLY_SEND;
    g_cap.reply_len = 18u;
    g_cap.reply[0] = 0x12u;
    g_cap.reply[1] = 0x01u;

    model_setup(setup);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_DATA_IN);
    CHECK_EQ(g_usb.timeouts, 0u);

    /* The host never answers the IN packet: TOC fires, the transfer is
     * aborted back through IDLE, counted, and EP0 SETUP is re-armed so the
     * next request is not wedged. */
    model_ep0_in_timeout();
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.timeouts, 1u);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_SETUP);
    CHECK_EQ(reg(R_DIEPCTL(0)) & B_EPCTL_EPENA, 0u);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);

    /* And EP0 answers the next SETUP as usual. */
    g_cap.reply_mode = REPLY_NONE;
    model_setup(setup);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.setup_calls, 2u);
    return 0;
}

static int case_ep0_ack_and_stall(void)
{
    static const uint8_t vendor_out[8] =
    {
        0x40u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    static const uint8_t vendor_in[8] =
    {
        0xC0u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    fresh();
    CHECK_EQ(init_ok(), 0);

    /* No data stage: the caller acknowledges, and the status is an IN packet
     * because the request was host-to-device. */
    g_cap.reply_mode = REPLY_ACK;
    model_setup(vendor_out);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.setup_calls, 1u);
    CHECK_EQ(g_cap.reply_err, DEN_OK);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STATUS_IN);
    CHECK_EQ(reg(R_DIEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);
    model_ep0_in_complete();
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_SETUP);

    /* STALL is two bits, and a new SETUP clears both. */
    g_cap.reply_mode = REPLY_STALL;
    model_setup(vendor_in);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.reply_err, DEN_OK);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STALLED);
    CHECK_EQ(reg(R_DIEPCTL(0)) & B_EPCTL_STALL, B_EPCTL_STALL);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_STALL, B_EPCTL_STALL);

    g_cap.reply_mode = REPLY_NONE;
    model_setup(vendor_out);
    den_usb_poll(&g_usb);
    CHECK_EQ(reg(R_DIEPCTL(0)) & B_EPCTL_STALL, 0u);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_STALL, 0u);
    return 0;
}

static int case_set_address_waits_for_status(void)
{
    static const uint8_t address_nine[8] =
    {
        0x00u, 0x05u, 0x09u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    static const uint8_t address_ten[8] =
    {
        0x00u, 0x05u, 0x0Au, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    static const uint8_t address_invalid[8] =
    {
        0x00u, 0x05u, 0x80u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    fresh();
    CHECK_EQ(init_ok(), 0);

    model_setup(address_nine);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STATUS_IN);
    CHECK_EQ(g_usb.address_pending, 1u);
    CHECK_EQ(g_usb.pending_address, 9u);
    CHECK_EQ(g_usb.address, 0u);
    CHECK_EQ(reg(R_DCFG) & 0x7F0u, 0u);

    model_ep0_in_complete();
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.address_pending, 0u);
    CHECK_EQ(g_usb.address, 9u);
    CHECK_EQ(reg(R_DCFG) & 0x7F0u, 9u << 4);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_SETUP);

    /* A reset before the status completion cancels the deferred address. */
    model_setup(address_ten);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.address_pending, 1u);
    CHECK_EQ(g_usb.address, 9u);
    model_irq(B_GINTSTS_USBRST);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.address_pending, 0u);
    CHECK_EQ(g_usb.address, 0u);
    CHECK_EQ(reg(R_DCFG) & 0x7F0u, 0u);

    model_setup(address_invalid);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STALLED);
    CHECK_EQ(g_usb.address_pending, 0u);
    CHECK_EQ(g_usb.address, 0u);

    /* An EP0-IN timeout also cancels the deferred request; a later status
     * must never apply its stale address. */
    model_setup(address_ten);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.address_pending, 1u);
    CHECK_EQ(g_usb.pending_address, 10u);
    model_ep0_in_timeout();
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_SETUP);
    CHECK_EQ(g_usb.address_pending, 0u);
    CHECK_EQ(g_usb.pending_address, 0u);
    CHECK_EQ(g_usb.address, 0u);
    return 0;
}

static int case_set_configuration_is_the_driver_s(void)
{
    static const uint8_t configure[8] =
    {
        0x00u, 0x09u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    static const uint8_t unconfigure[8] =
    {
        0x00u, 0x09u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    fresh();
    CHECK_EQ(init_ok(), 0);

    model_setup(configure);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.setup_calls, 0u); /* controller housekeeping */
    CHECK_EQ(g_cap.configured_calls, 1u);
    CHECK_EQ(g_cap.configuration, 1u);
    CHECK_EQ(g_usb.configured, 1u);
    CHECK_EQ(g_usb.configuration, 1u);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STATUS_IN);

    /* The callback ran before the status ZLP was armed: at the call EP0 was
     * still in SETUP and neither direction had EPENA. If it ran afterwards,
     * a host that sent its first bulk packet on seeing the status would find
     * the endpoint disabled. */
    CHECK_EQ(g_cap.configured_ep0_state, DEN_USB_EP0_SETUP);
    CHECK_EQ(g_cap.configured_diepctl & B_EPCTL_EPENA, 0u);

    model_ep0_in_complete();
    den_usb_poll(&g_usb);

    model_setup(unconfigure);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.configured_calls, 2u);
    CHECK_EQ(g_cap.configuration, 0u);
    CHECK_EQ(g_usb.configured, 0u);
    CHECK_EQ(g_usb.configuration, 0u);
    return 0;
}

static int case_bulk_endpoints(void)
{
    static uint8_t tx[100] __attribute__((aligned(4)));
    static uint8_t rx[64] __attribute__((aligned(4)));
    static const uint8_t payload[10] =
    {
        0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u, 0x70u, 0x80u,
        0x90u, 0xA0u
    };
    fresh();
    CHECK_EQ(init_ok(), 0);

    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 1u, DEN_USB_DIR_IN), DEN_OK);
    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 1u, DEN_USB_DIR_OUT), DEN_OK);
    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 2u, DEN_USB_DIR_IN), DEN_OK);
    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 2u, DEN_USB_DIR_OUT), DEN_OK);

    CHECK_EQ(reg(R_DIEPCTL(1)) & B_EPCTL_USBAEP, B_EPCTL_USBAEP);
    CHECK_EQ(reg(R_DIEPCTL(1)) & B_EPCTL_EPTYP_MASK, 2u << 18);
    CHECK_EQ(reg(R_DIEPCTL(1)) & 0x7FFu, DEN_USB_BULK_MAX_PACKET);
    CHECK_EQ((reg(R_DIEPCTL(2)) >> 22) & 0xFu, 2u);
    CHECK_EQ(reg(R_DOEPCTL(2)) & B_EPCTL_USBAEP, B_EPCTL_USBAEP);

    memset(tx, 0x5A, sizeof tx);
    s_cache_cleans = 0u;
    s_cache_bytes = 0u;
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, tx, 100u), DEN_OK);
    CHECK_EQ(s_cache_cleans, 1u);
    CHECK_EQ(s_cache_bytes, 100u);
    CHECK_EQ(reg(R_DIEPDMA(1)), (uint32_t)(uintptr_t)tx);
    CHECK_EQ((reg(R_DIEPTSIZ(1)) & B_TSIZ_PKTCNT_MASK) >> 19, 2u);
    CHECK_EQ(reg(R_DIEPTSIZ(1)) & B_TSIZ_XFERSIZE_MASK, 100u);
    CHECK_EQ(reg(R_DIEPCTL(1)) & B_EPCTL_EPENA, B_EPCTL_EPENA);

    /* One transfer per endpoint: the second is busy, not queued. */
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, tx, 10u), DEN_ERR_BUSY);

    model_bulk_in_complete(1u);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.in_calls, 1u);
    CHECK_EQ(g_cap.in_ep, 1u);
    CHECK_EQ(g_cap.in_len, 100u);

    CHECK_EQ(den_usb_bulk_rx(&g_usb, 2u, rx, 64u), DEN_OK);
    CHECK_EQ(reg(R_DOEPDMA(2)), (uint32_t)(uintptr_t)rx);
    CHECK_EQ(reg(R_DOEPCTL(2)) & B_EPCTL_EPENA, B_EPCTL_EPENA);

    model_bulk_out_complete(2u, payload, 10u);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.out_calls, 1u);
    CHECK_EQ(g_cap.out_ep, 2u);
    CHECK_EQ(g_cap.out_len, 10u);

    /* A host callback receives the direct, dereferenceable buffer address;
     * the device build supplies the uncached alias under the same contract. */
    CHECK_EQ((uintptr_t)g_cap.out_data, (uintptr_t)rx);
    CHECK_EQ(memcmp(g_cap.out_data, payload, 10u), 0);

    CHECK_EQ(den_usb_bulk_stall(&g_usb, 1u, DEN_USB_DIR_IN, 1u), DEN_OK);
    CHECK_EQ(reg(R_DIEPCTL(1)) & B_EPCTL_STALL, B_EPCTL_STALL);
    CHECK_EQ(den_usb_bulk_stall(&g_usb, 1u, DEN_USB_DIR_IN, 0u), DEN_OK);
    CHECK_EQ(reg(R_DIEPCTL(1)) & B_EPCTL_STALL, 0u);
    return 0;
}

/* DSTS[2:1] = 00 is the core saying high speed. The bulk endpoint must then
 * advertise the 512-byte maximum packet, reset its data toggle, and count
 * packets at 512 bytes: (len + 511) >> 9, never a divide. */
static int case_bulk_high_speed(void)
{
    static uint8_t tx[1000] __attribute__((aligned(4)));

    fresh();
    CHECK_EQ(init_ok(), 0);
    CHECK_EQ(den_usb_bulk_max_packet(NULL), DEN_USB_BULK_MAX_PACKET_FS);

    *otg_slot(R_DSTS) = 0u;
    model_irq(B_GINTSTS_ENUMDNE);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.high_speed, 1u);
    CHECK_EQ(den_usb_bulk_max_packet(&g_usb), DEN_USB_BULK_MAX_PACKET_HS);

    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 1u, DEN_USB_DIR_IN), DEN_OK);
    CHECK_EQ(reg(R_DIEPCTL(1)) & 0x7FFu, DEN_USB_BULK_MAX_PACKET_HS);
    CHECK_EQ(reg(R_DIEPCTL(1)) & B_EPCTL_SETD0PIDEF, B_EPCTL_SETD0PIDEF);

    memset(tx, 0x5A, sizeof tx);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, tx, 1000u), DEN_OK);
    CHECK_EQ((reg(R_DIEPTSIZ(1)) & B_TSIZ_PKTCNT_MASK) >> 19, 2u);
    CHECK_EQ(reg(R_DIEPTSIZ(1)) & B_TSIZ_XFERSIZE_MASK, 1000u);
    return 0;
}

/* DSTS[2:1] = 01 is full speed: 64-byte packets and the same toggle reset. */
static int case_bulk_full_speed(void)
{
    static uint8_t tx[100] __attribute__((aligned(4)));

    fresh();
    CHECK_EQ(init_ok(), 0);

    *otg_slot(R_DSTS) = 2u;
    model_irq(B_GINTSTS_ENUMDNE);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.high_speed, 0u);
    CHECK_EQ(den_usb_bulk_max_packet(&g_usb), DEN_USB_BULK_MAX_PACKET_FS);

    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 2u, DEN_USB_DIR_OUT), DEN_OK);
    CHECK_EQ(reg(R_DOEPCTL(2)) & 0x7FFu, DEN_USB_BULK_MAX_PACKET_FS);
    CHECK_EQ(reg(R_DOEPCTL(2)) & B_EPCTL_SETD0PIDEF, B_EPCTL_SETD0PIDEF);

    memset(tx, 0x5A, sizeof tx);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, tx, 100u), DEN_ERR_STATE);
    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 1u, DEN_USB_DIR_IN), DEN_OK);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, tx, 100u), DEN_OK);
    CHECK_EQ((reg(R_DIEPTSIZ(1)) & B_TSIZ_PKTCNT_MASK) >> 19, 2u);
    return 0;
}

static int case_stop_powers_down(void)
{
    fresh();
    CHECK_EQ(init_ok(), 0);

    CHECK_EQ(den_usb_stop(&g_usb), DEN_OK);
    CHECK_EQ(g_usb.initialised, 0u);
    CHECK_EQ(g_usb.powered, 0u);
    CHECK_EQ(reg(R_DCTL) & B_DCTL_SDIS, B_DCTL_SDIS);
    CHECK_EQ(reg(R_PCGCCTL), 1u);
    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0xFu);
    CHECK_EQ(s_phy[R_ORSTCON >> 2], 7u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 0);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 0);

    CHECK_EQ(den_usb_stop(&g_usb), DEN_ERR_STATE);
    return 0;
}

/* A cable leaves and comes back, and the controller is brought up a second time
 * with the display, the wheel and the timer already running: that is the cable
 * appearing after boot, which is the one path a cold boot never exercises.
 *
 * den_usb_stop() leaves the PHY shut down (PCGCCTL stopped, OPHYPWR all ones,
 * ORSTCON shutdown) and both gates closed. The second den_usb_init() has to
 * recover every one of those, re-enable the core's DMA, arm EP0 and clear the
 * soft disconnect so the host sees a fresh attach. Nothing in the sequence may
 * assume the core was cold, so the test starts from the state stop left. */
static int case_reinit_after_stop_attaches(void)
{
    fresh();
    CHECK_EQ(init_ok(), 0);
    CHECK_EQ(den_usb_stop(&g_usb), DEN_OK);

    /* The previous cycle really did leave the PHY down and the gates closed. */
    CHECK_EQ(reg(R_PCGCCTL), 1u);
    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0xFu);
    CHECK_EQ(s_phy[R_ORSTCON >> 2], 7u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 0);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 0);

    /* A second bring-up from that state is the hotplug path. */
    CHECK_EQ(den_usb_init(&g_usb, &g_callbacks, &g_cap), DEN_OK);
    CHECK_EQ(g_usb.initialised, 1u);
    CHECK_EQ(g_usb.powered, 1u);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBOTG), 1);
    CHECK_EQ(den_fake_clock_enabled(DEN_CLOCK_GATE_USBPHY), 1);
    CHECK_EQ(reg(R_PCGCCTL), 0u);            /* PHY clock running again */
    CHECK_EQ(s_phy[R_OPHYPWR >> 2], 0u);     /* no longer powered down */
    CHECK_EQ(s_phy[R_OPHYUNK1 >> 2], 1u);
    CHECK_EQ(s_phy[R_OPHYUNK2 >> 2], 0xE3Fu);
    CHECK_EQ(s_phy[R_OPHYUNK3 >> 2], 0x600u);
    CHECK_EQ(s_phy[R_ORSTCON >> 2], 0u);     /* reset released, not shutdown */
    CHECK_EQ(reg(R_GAHBCFG) & B_GAHBCFG_DMAEN, B_GAHBCFG_DMAEN);
    CHECK_EQ(reg(R_GINTMSK),
             B_GINTSTS_USBRST | B_GINTSTS_ENUMDNE
             | B_GINTSTS_IEPINT | B_GINTSTS_OEPINT);
    CHECK_EQ(reg(R_DCTL) & B_DCTL_SDIS, 0u); /* re-attached to the host */
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);

    /* And the host's reset on the new cable is answered as it was on the first. */
    model_irq(B_GINTSTS_USBRST);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_cap.reset_calls, 1u);
    CHECK_EQ(g_usb.resets, 1u);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_EPENA, B_EPCTL_EPENA);
    return 0;
}

static int case_guards(void)
{
    static uint8_t byte = 0u;
    static uint8_t words[8] __attribute__((aligned(4)));
    den_usb cold;

    fresh();
    memset(&cold, 0, sizeof cold);

    CHECK_EQ(den_usb_init(NULL, &g_callbacks, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_stop(NULL), DEN_ERR_ARGUMENT);
    den_usb_poll(NULL);

    CHECK_EQ(den_usb_ep0_send(&cold, &byte, 0u), DEN_ERR_STATE);
    CHECK_EQ(den_usb_ep0_ack(&cold), DEN_ERR_STATE);
    CHECK_EQ(den_usb_ep0_stall(&cold), DEN_ERR_STATE);
    CHECK_EQ(den_usb_set_address(&cold, 1u), DEN_ERR_STATE);
    CHECK_EQ(den_usb_ep_enable_bulk(&cold, 1u, DEN_USB_DIR_IN),
             DEN_ERR_STATE);
    CHECK_EQ(den_usb_bulk_tx(&cold, 1u, &byte, 1u), DEN_ERR_STATE);
    CHECK_EQ(den_usb_bulk_rx(&cold, 1u, &byte, 1u), DEN_ERR_STATE);
    CHECK_EQ(den_usb_bulk_stall(&cold, 1u, DEN_USB_DIR_IN, 1u),
             DEN_ERR_STATE);

    CHECK_EQ(init_ok(), 0);

    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 0u, DEN_USB_DIR_IN),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 3u, DEN_USB_DIR_IN),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 1u, 2u), DEN_ERR_ARGUMENT);

    CHECK_EQ(den_usb_ep_enable_bulk(&g_usb, 1u, DEN_USB_DIR_IN), DEN_OK);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, &byte, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, &byte,
                             DEN_USB_BULK_MAX_XFER + 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_bulk_tx(&g_usb, 1u, &words[1], 1u),
             DEN_ERR_ARGUMENT);

    /* EP0 refuses more than its one packet. */
    g_usb.setup.bmRequestType = 0x80u;
    CHECK_EQ(den_usb_ep0_send(&g_usb, &byte,
                              DEN_USB_EP0_MAX_PACKET + 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_ep0_send(&g_usb, NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_usb_ep0_send(&g_usb, &words[1], 1u), DEN_ERR_ARGUMENT);
    return 0;
}

static int case_board_reports_vbus(void)
{
    den_pmu pmu;
    uint8_t connected = 0u;

    fp_i2c_reset();
    den_fake_clock_reset();
    memset(&pmu, 0, sizeof pmu);

    CHECK_EQ(den_board_6g_usb_vbus(NULL, &connected), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_board_6g_usb_vbus(&pmu, &connected), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_pmu_init(&pmu), DEN_OK);
    CHECK_EQ(den_board_6g_usb_vbus(&pmu, NULL), DEN_ERR_ARGUMENT);

    fp_i2c_set_register(0x12u, 0x00u);
    CHECK_EQ(den_board_6g_usb_vbus(&pmu, &connected), DEN_OK);
    CHECK_EQ(connected, 0u);

    fp_i2c_set_register(0x12u, 0x04u);
    CHECK_EQ(den_board_6g_usb_vbus(&pmu, &connected), DEN_OK);
    CHECK_EQ(connected, 1u);

    fp_i2c_set_register(0x12u, 0xFBu);
    CHECK_EQ(den_board_6g_usb_vbus(&pmu, &connected), DEN_OK);
    CHECK_EQ(connected, 0u);
    return 0;
}

static int case_ep0_out_cleans_cache_and_in_zlp_status(void)
{
    static const uint8_t ep0_out_8[8] =
    {
        0x21u, 0x09u, 0x00u, 0x02u, 0x00u, 0x00u, 0x08u, 0x00u
    };
    static const uint8_t ep0_out_too_long[8] =
    {
        0x21u, 0x09u, 0x00u, 0x02u, 0x00u, 0x00u, 0x41u, 0x00u
    };
    static const uint8_t ep0_in_zlp[8] =
    {
        0x80u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    fresh();
    CHECK_EQ(init_ok(), 0);

    /* EP0 OUT data stage MUST clean ep0_data before arming DOEPDMA even if no
     * status stage has run yet. */
    s_cache_cleans = 0u;
    s_cache_bytes = 0u;
    model_setup(ep0_out_8);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_DATA_OUT);
    CHECK_EQ(s_cache_cleans, 1u);
    CHECK_EQ(s_cache_bytes, (uint32_t)sizeof g_usb.ep0_data);

    /* IN with wLength == 0 has NO data stage, so ack must arm STATUS_IN. */
    g_cap.reply_mode = REPLY_ACK;
    model_setup(ep0_in_zlp);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STATUS_IN);

    /* EP0 OUT with wLength > 64 must stall instead of silently truncating. */
    g_cap.reply_mode = REPLY_NONE;
    model_setup(ep0_out_too_long);
    den_usb_poll(&g_usb);
    CHECK_EQ(g_usb.ep0_state, DEN_USB_EP0_STALLED);
    CHECK_EQ(reg(R_DIEPCTL(0)) & B_EPCTL_STALL, B_EPCTL_STALL);
    CHECK_EQ(reg(R_DOEPCTL(0)) & B_EPCTL_STALL, B_EPCTL_STALL);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] =
    {
        { "init refuses the qemu core", case_init_refuses_the_qemu_core },
        { "init tolerates a settling core", case_init_tolerates_a_settling_core },
        { "init times out and powers off", case_init_times_out_and_powers_off },
        { "init powers and configures", case_init_powers_and_configures },
        { "reset, enumeration and address", case_reset_enumeration_and_address },
        { "set address waits for status", case_set_address_waits_for_status },
        { "ep0 setup then data in", case_ep0_setup_then_data_in },
        { "ep0 toc timeout re-arms setup", case_ep0_toc_timeout_rearms_setup },
        { "ep0 ack and stall", case_ep0_ack_and_stall },
        { "set configuration is the driver's", case_set_configuration_is_the_driver_s },
        { "bulk endpoints", case_bulk_endpoints },
        { "bulk high speed packet size", case_bulk_high_speed },
        { "bulk full speed packet size", case_bulk_full_speed },
        { "stop powers down", case_stop_powers_down },
        { "re-init after stop attaches", case_reinit_after_stop_attaches },
        { "guards", case_guards },
        { "board reports vbus", case_board_reports_vbus },
        { "ep0 out cleans cache and in zlp status",
          case_ep0_out_cleans_cache_and_in_zlp_status }
    };

    return den_test_run("usb", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
