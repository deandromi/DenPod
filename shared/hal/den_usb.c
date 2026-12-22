/* den_usb.c — the polled DWC-OTG device driver.
 *
 * The sequences are the donor's and the departures are small, named here so a
 * reader can compare:
 *
 *  1. The donor is interrupt-driven and has a transfer queue per endpoint. This
 *     driver is polled (§12.11) and has one transfer per endpoint, because a
 *     mass-storage bridge alternates a command and a data phase and does not
 *     need a queue. `busy` is the whole of the queue state.
 *  2. The donor's `usb_dw_ep0_recv()` is called at every point where EP0 has
 *     nothing outstanding. The same arm is `usb_arm_ep0_setup()` here, and it
 *     is also what the bus-reset and enumeration paths call.
 *  3. SET_ADDRESS and SET_CONFIGURATION are the controller's own housekeeping,
 *     so the driver answers them and reports the second through `configured`.
 *     Everything else goes to `setup_request` with the request still in the
 *     caller's hands.
 *
 * What is deliberately absent: a FIFO-push loop (the core's DMA engine does
 * that), a transfer queue, an interrupt vector, and any wait on the host. The
 * only hardware waits are the core's reset handshakes, each counted against
 * DEN_USB_POLL_LIMIT, and reaching the limit is DEN_ERR_TIMEOUT (§10.9).
 *
 * Nothing here reads a device receive buffer through its cached pointer. The
 * core writes physical memory, the CPU reads `+0x40000000`, and device receive
 * callbacks are handed that alias; host callbacks receive the direct address.
 * The TX path is the other half: the caller's cached buffer is cleaned to the
 * point of coherency before EPDMA is armed.
 */
#include <stddef.h>

#include "den_usb.h"
#include "den_board.h"
#include "den_clock.h"
#include "den_hw.h"
#include "den_regs_s5l8702.h"

/* --- the core's bits, from the donor's usb-designware.h -------------------- */

#define USB_GAHBCFG_GINT (1u << 0)
#define USB_GAHBCFG_DMAEN (1u << 5)
#define USB_GAHBCFG_HBSTLEN(x) ((x) << 1)
#define USB_HBSTLEN_INCR8 5u

#define USB_GUSBCFG_PHYIF16 (1u << 3)
#define USB_GUSBCFG_TRDT(x) ((x) << 10)

#define USB_GRSTCTL_AHBIDL (1u << 31)
#define USB_GRSTCTL_TXFNUM(x) ((x) << 6)
#define USB_GRSTCTL_TXFFLSH (1u << 5)
#define USB_GRSTCTL_RXFFLSH (1u << 4)
#define USB_GRSTCTL_CSRST (1u << 0)

#define USB_GINTSTS_OEPINT (1u << 19)
#define USB_GINTSTS_IEPINT (1u << 18)
#define USB_GINTSTS_ENUMDNE (1u << 13)
#define USB_GINTSTS_USBRST (1u << 12)

#define USB_DCFG_NZLSOHSK (1u << 2)
#define USB_DCFG_DAD(x) ((x) << 4)
#define USB_DCFG_DAD_MASK 0x7F0u

#define USB_DCTL_SDIS (1u << 1)

#define USB_DSTS_SPEED_MASK 0x6u

#define USB_EPCTL_EPENA (1u << 31)
#define USB_EPCTL_SETD0PIDEF (1u << 28)
#define USB_EPCTL_SNAK (1u << 27)
#define USB_EPCTL_CNAK (1u << 26)
#define USB_EPCTL_DTXFNUM(x) ((x) << 22)
#define USB_EPCTL_STALL (1u << 21)
#define USB_EPCTL_EPTYP(x) ((x) << 18)
#define USB_EPCTL_USBAEP (1u << 15)

#define USB_EPTYP_CONTROL 0u
#define USB_EPTYP_BULK 2u

#define USB_EPINT_XFRC (1u << 0)
/* Bit 3 is STUP in an OUT endpoint's interrupt register and TOC (transfer
 * timeout) in an IN endpoint's: same number, different register. TOC is
 * enabled in DIEPMSK so a host that stops answering an EP0 IN transfer is
 * reported instead of wedging EP0 (donor usb-designware.c). */
#define USB_EPINT_TOC (1u << 3)
#define USB_EPINT_STUP (1u << 3)

#define USB_TSIZ_PKTCNT(x) ((x) << 19)
#define USB_TSIZ_XFERSIZE_MASK 0x7FFFFu
#define USB_EP0_TSIZ_XFERSIZE_MASK 0x7Fu

#define USB_DOEP0_STUPCNT_ONE (1u << 29)

#define USB_DTHRCTL_ARPEN (1u << 27)
#define USB_DTHRCTL_RXTHRLEN(x) ((x) << 17)
#define USB_DTHRCTL_RXTHREN (1u << 16)

#define USB_PCGCCTL_STOP_PHY 1u

/* The PHY's three unexplained registers, with the donor's values. USB_DW_CLOCK
 * for the 6G is 0 (config/ipod6g.h), which is the PHY clock select OPHYCLK
 * receives. */
#define USB_PHY_POWER_UP 0x00000000u
#define USB_PHY_POWER_DOWN 0x0000000Fu
#define USB_PHY_UNK1 0x00000001u
#define USB_PHY_UNK2 0x00000E3Fu
#define USB_PHY_UNK3 0x00000600u
#define USB_PHY_CLOCK 0x00000000u
#define USB_PHY_RESET_ASSERT 0x00000001u
#define USB_PHY_RESET_RELEASE 0x00000000u
#define USB_PHY_RESET_SHUTDOWN 0x00000007u

/* FIFO split: RX 864 words, non-periodic TX 64 words (EP0), and two dedicated
 * 384-word TX FIFOs for EP1 IN and EP2 IN. The donor's 3-FIFO split leaves
 * 0x820 - 0x360 - 0x40 - 3*0x180 = 0xA0 words, and this driver uses two of
 * those three. Source: usb-s5l8702.c `usb_dw_config` and usb-designware.c
 * usb_dw_init(). */
#define USB_RX_FIFO_WORDS 0x360u
#define USB_NPTX_FIFO_WORDS 0x40u
#define USB_PTX_FIFO_WORDS 0x180u
#define USB_FIFO_TOTAL_WORDS \
    (USB_RX_FIFO_WORDS + USB_NPTX_FIFO_WORDS + (2u * USB_PTX_FIFO_WORDS))

/* Standard requests the driver answers itself. */
#define USB_REQ_SET_ADDRESS 5u
#define USB_REQ_SET_CONFIGURATION 9u

static uint32_t usb_read(uint32_t address)
{
    return den_hw_read32(address);
}

static void usb_write(uint32_t address, uint32_t value)
{
    den_hw_write32(address, value);
}

/* The uncached alias of a DMA receive buffer. §12.4's board file owns the
 * offset; this file only applies it. Device callbacks receive this alias. A
 * host build cannot dereference it, so both its reads and its callbacks use the
 * direct address; the public contract names that per-build difference. */
static uintptr_t usb_rx_alias(uintptr_t address)
{
    return address + (uintptr_t)DEN_BOARD_UNCACHED_OFFSET;
}

#if defined(DEN_TIMER_HOST) || !defined(__arm__)
static uintptr_t usb_rx_callback_address(uintptr_t address)
{
    return address;
}

static uint32_t usb_rx_read(uintptr_t address)
{
    return *(const volatile uint32_t *)address;
}
#else
static uintptr_t usb_rx_callback_address(uintptr_t address)
{
    return usb_rx_alias(address);
}

static uint32_t usb_rx_read(uintptr_t address)
{
    return den_hw_read32((uint32_t)usb_rx_alias(address));
}
#endif

static void usb_zero(den_usb *usb)
{
    uint8_t *bytes = (uint8_t *)usb;
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof *usb; i++)
    {
        bytes[i] = 0u;
    }
}

static void usb_clean(den_usb *usb, const void *data, uint32_t bytes)
{
    if (bytes == 0u)
    {
        return;
    }
    den_hw_clean_dcache(data, bytes);
    usb->cache_cleans++;
    usb->cache_bytes += bytes;
}

/* Power the PHY down if this driver powered it up, then close both gates. Used
 * by stop and by every init failure after the PHY came on, so a refused init
 * cannot leave a clock running. */
static void usb_power_off(den_usb *usb)
{
    if (usb->powered != 0u)
    {
        usb_write(DEN_OTG_PCGCCTL, USB_PCGCCTL_STOP_PHY);
        den_hw_wait_us(10u);
        usb_write(DEN_USBPHY_OPHYPWR, USB_PHY_POWER_DOWN);
        den_hw_wait_us(10u);
        usb_write(DEN_USBPHY_ORSTCON, USB_PHY_RESET_SHUTDOWN);
        den_hw_wait_us(10u);
        usb->powered = 0u;
    }
    (void)den_clock_disable(DEN_CLOCK_GATE_USBPHY);
    (void)den_clock_disable(DEN_CLOCK_GATE_USBOTG);
}

/* A counted wait for bits in `mask` to become clear. */
static den_err usb_wait_clear(den_usb *usb, uint32_t address, uint32_t mask)
{
    uint32_t i;

    for (i = 0u; i < DEN_USB_POLL_LIMIT; i++)
    {
        if ((usb_read(address) & mask) == 0u)
        {
            return DEN_OK;
        }
    }
    usb->timeouts++;
    return DEN_ERR_TIMEOUT;
}

/* A counted wait for all of `mask` to become set. */
static den_err usb_wait_set(den_usb *usb, uint32_t address, uint32_t mask)
{
    uint32_t i;

    for (i = 0u; i < DEN_USB_POLL_LIMIT; i++)
    {
        if ((usb_read(address) & mask) == mask)
        {
            return DEN_OK;
        }
    }
    usb->timeouts++;
    return DEN_ERR_TIMEOUT;
}

static den_err usb_flush_fifos(den_usb *usb)
{
    den_err err;

    usb_write(DEN_OTG_GRSTCTL,
              USB_GRSTCTL_TXFFLSH | USB_GRSTCTL_RXFFLSH
              | USB_GRSTCTL_TXFNUM(0x10u));
    err = usb_wait_clear(usb, DEN_OTG_GRSTCTL,
                         USB_GRSTCTL_TXFFLSH | USB_GRSTCTL_RXFFLSH);
    if (err != DEN_OK)
    {
        return err;
    }
    den_hw_wait_us(1u);
    return DEN_OK;
}

static den_err usb_core_reset(den_usb *usb)
{
    den_err err;

    err = usb_wait_set(usb, DEN_OTG_GRSTCTL, USB_GRSTCTL_AHBIDL);
    if (err != DEN_OK)
    {
        return err;
    }
    usb_write(DEN_OTG_GRSTCTL, USB_GRSTCTL_CSRST);
    err = usb_wait_clear(usb, DEN_OTG_GRSTCTL, USB_GRSTCTL_CSRST);
    if (err != DEN_OK)
    {
        return err;
    }
    return usb_wait_set(usb, DEN_OTG_GRSTCTL, USB_GRSTCTL_AHBIDL);
}

/* Flush one dedicated TX FIFO (`fifo`: 0 for EP0 IN, 1..N for bulk IN). */
static void usb_flush_tx_fifo(den_usb *usb, uint32_t fifo)
{
    usb_write(DEN_OTG_GRSTCTL,
              USB_GRSTCTL_TXFFLSH | USB_GRSTCTL_TXFNUM(fifo));
    (void)usb_wait_clear(usb, DEN_OTG_GRSTCTL, USB_GRSTCTL_TXFFLSH);
}

/* Arm EP0 OUT with the eight-byte SETUP buffer. STUPCNT(1) allows exactly the
 * one setup packet the core will take before it is armed again, which is the
 * donor's `usb_dw_ep0_recv()` with its DMA address and SNAK so a control-OUT
 * data stage cannot overwrite ep0_setup before the data stage is armed. */
static void usb_arm_ep0_setup(den_usb *usb)
{
    den_hw_clean_dcache(&usb->ep0_setup[0], (uint32_t)sizeof usb->ep0_setup);
    usb_write(DEN_OTG_DOEPDMA(0u),
              (uint32_t)(uintptr_t)&usb->ep0_setup[0]);
    usb_write(DEN_OTG_DOEPTSIZ(0u),
              USB_DOEP0_STUPCNT_ONE | USB_TSIZ_PKTCNT(1u)
              | DEN_USB_EP0_MAX_PACKET);
    usb_write(DEN_OTG_DOEPCTL(0u),
              USB_EPCTL_EPENA | USB_EPCTL_SNAK | USB_EPCTL_USBAEP
              | USB_EPCTL_EPTYP(USB_EPTYP_CONTROL)
              | DEN_USB_EP0_MAX_PACKET);
    usb->ep0_state = DEN_USB_EP0_SETUP;
}

/* The status stage direction is the data stage's opposite, and a request with
 * no data stage (including IN with wLength == 0) has an IN status stage. */
static void usb_ep0_status(den_usb *usb)
{
    if ((usb->setup.wLength != 0u) && ((usb->setup.bmRequestType & 0x80u) != 0u))
    {
        den_hw_clean_dcache(&usb->ep0_data[0], (uint32_t)sizeof usb->ep0_data);
        usb_write(DEN_OTG_DOEPDMA(0u),
                  (uint32_t)(uintptr_t)&usb->ep0_data[0]);
        usb_write(DEN_OTG_DOEPTSIZ(0u),
                  USB_DOEP0_STUPCNT_ONE | USB_TSIZ_PKTCNT(1u) | 0u);
        usb_write(DEN_OTG_DOEPCTL(0u),
                  usb_read(DEN_OTG_DOEPCTL(0u)) | USB_EPCTL_EPENA
                  | USB_EPCTL_CNAK);
        usb->ep0_state = DEN_USB_EP0_STATUS_OUT;
    }
    else
    {
        den_hw_clean_dcache(&usb->ep0_data[0], (uint32_t)sizeof usb->ep0_data);
        usb_write(DEN_OTG_DIEPDMA(0u),
                  (uint32_t)(uintptr_t)&usb->ep0_data[0]);
        usb_write(DEN_OTG_DIEPTSIZ(0u), USB_TSIZ_PKTCNT(1u) | 0u);
        usb_write(DEN_OTG_DIEPCTL(0u),
                  usb_read(DEN_OTG_DIEPCTL(0u)) | USB_EPCTL_EPENA
                  | USB_EPCTL_CNAK);
        usb->ep0_state = DEN_USB_EP0_STATUS_IN;
    }
}

/* Drop every configured bulk endpoint and put EP0 back to control. This is the
 * donor's usb_dw_reset_endpoints() without the shared-FIFO bookkeeping the
 * S5L8702 does not need. */
static void usb_reset_endpoints(den_usb *usb)
{
    uint32_t ep;
    uint32_t dir;

    usb_flush_tx_fifo(usb, 0u);
    for (ep = 1u; ep <= DEN_USB_BULK_EPS; ep++)
    {
        for (dir = 0u; dir < 2u; dir++)
        {
            uint32_t ints;

            if (dir == DEN_USB_DIR_IN)
            {
                usb_flush_tx_fifo(usb, ep);
                ints = usb_read(DEN_OTG_DIEPINT(ep));
                usb_write(DEN_OTG_DIEPINT(ep), ints);
                usb_write(DEN_OTG_DIEPCTL(ep), 0u);
                usb_write(DEN_OTG_DIEPTSIZ(ep), 0u);
                usb_write(DEN_OTG_DIEPDMA(ep), 0u);
            }
            else
            {
                ints = usb_read(DEN_OTG_DOEPINT(ep));
                usb_write(DEN_OTG_DOEPINT(ep), ints);
                usb_write(DEN_OTG_DOEPCTL(ep), 0u);
                usb_write(DEN_OTG_DOEPTSIZ(ep), 0u);
                usb_write(DEN_OTG_DOEPDMA(ep), 0u);
            }
            usb->bulk[ep][dir].enabled = 0u;
            usb->bulk[ep][dir].busy = 0u;
            usb->bulk[ep][dir].length = 0u;
            usb->bulk[ep][dir].address = 0u;
        }
    }

    usb_write(DEN_OTG_DIEPINT(0u), usb_read(DEN_OTG_DIEPINT(0u)));
    usb_write(DEN_OTG_DOEPINT(0u), usb_read(DEN_OTG_DOEPINT(0u)));
    usb_write(DEN_OTG_DIEPCTL(0u),
              USB_EPCTL_USBAEP | USB_EPCTL_EPTYP(USB_EPTYP_CONTROL)
              | DEN_USB_EP0_MAX_PACKET);
    usb_write(DEN_OTG_DOEPCTL(0u),
              USB_EPCTL_USBAEP | USB_EPCTL_EPTYP(USB_EPTYP_CONTROL)
              | DEN_USB_EP0_MAX_PACKET);
    usb->ep0_state = DEN_USB_EP0_IDLE;
    usb->ep0_length = 0u;
}

static void usb_handle_reset(den_usb *usb)
{
    (void)den_usb_set_address(usb, 0u);
    usb_reset_endpoints(usb);
    usb->configured = 0u;
    usb->configuration = 0u;
    usb->resets++;
    usb_arm_ep0_setup(usb);
    if ((usb->cb != NULL) && (usb->cb->bus_reset != NULL))
    {
        usb->cb->bus_reset(usb->cb_ctx);
    }
}

static void usb_handle_enumdone(den_usb *usb)
{
    uint32_t dsts = usb_read(DEN_OTG_DSTS);

    /* DSTS[2:1]: 00 high speed, 01 full speed, 10 low speed. The donor's
     * usb_drv_port_speed() tests the same pair. */
    usb->high_speed = ((dsts & USB_DSTS_SPEED_MASK) == 0u) ? 1u : 0u;
    usb_arm_ep0_setup(usb);
}

/* Eight SETUP bytes, read through the uncached alias because the core wrote
 * them by DMA. */
static void usb_read_setup(den_usb *usb)
{
    uint32_t word0 = usb_rx_read((uintptr_t)&usb->ep0_setup[0]);
    uint32_t word1 = usb_rx_read((uintptr_t)&usb->ep0_setup[0] + 4u);

    usb->setup.bmRequestType = (uint8_t)(word0 & 0xFFu);
    usb->setup.bRequest = (uint8_t)((word0 >> 8) & 0xFFu);
    usb->setup.wValue = (uint16_t)((word0 >> 16) & 0xFFFFu);
    usb->setup.wIndex = (uint16_t)(word1 & 0xFFFFu);
    usb->setup.wLength = (uint16_t)((word1 >> 16) & 0xFFFFu);
}

static void usb_handle_setup(den_usb *usb)
{
    uint32_t ctl;

    usb_read_setup(usb);
    usb->setups++;
    /* A new SETUP cancels a previous request whose status never completed. */
    usb->address_pending = 0u;
    usb->pending_address = 0u;
    usb_flush_tx_fifo(usb, 0u);

    /* A SETUP cancels a STALL, as it does in the core. */
    ctl = usb_read(DEN_OTG_DIEPCTL(0u));
    usb_write(DEN_OTG_DIEPCTL(0u), ctl & ~USB_EPCTL_STALL);
    ctl = usb_read(DEN_OTG_DOEPCTL(0u));
    usb_write(DEN_OTG_DOEPCTL(0u), ctl & ~USB_EPCTL_STALL);

    if ((usb->setup.bmRequestType & 0x7Fu) == 0u)
    {
        if ((usb->setup.bRequest == USB_REQ_SET_ADDRESS)
            && (usb->setup.wLength == 0u))
        {
            if ((usb->setup.wValue > 127u) || (usb->setup.wIndex != 0u))
            {
                (void)den_usb_ep0_stall(usb);
                return;
            }
            usb->pending_address = (uint32_t)usb->setup.wValue;
            usb->address_pending = 1u;
            usb_ep0_status(usb);
            return;
        }
        if ((usb->setup.bRequest == USB_REQ_SET_CONFIGURATION)
            && (usb->setup.wLength == 0u))
        {
            uint8_t configuration = (uint8_t)(usb->setup.wValue & 0xFFu);

            usb->configuration = (uint32_t)usb->setup.wValue;
            usb->configured = (configuration != 0u) ? 1u : 0u;
            if (usb->configured == 0u)
            {
                usb_reset_endpoints(usb);
            }
            /* The callback enables the bulk endpoints, and that must happen
             * before the status ZLP is armed: the host is allowed to send the
             * first bulk packet the moment it sees the status complete, and an
             * endpoint enabled after that has already missed it. */
            if ((usb->cb != NULL) && (usb->cb->configured != NULL))
            {
                usb->cb->configured(usb->cb_ctx, configuration);
            }
            usb_ep0_status(usb);
            return;
        }
    }

    /* A host-to-device request with a data stage is received before the caller
     * sees the request, so the callback has the bytes it asked for. */
    if (((usb->setup.bmRequestType & 0x80u) == 0u)
        && (usb->setup.wLength != 0u))
    {
        uint32_t length = (uint32_t)usb->setup.wLength;

        if (length > DEN_USB_EP0_MAX_PACKET)
        {
            (void)den_usb_ep0_stall(usb);
            return;
        }
        /* Clean the buffer before DMA fills it so dirty cache lines cannot
         * overwrite the host's data stage. */
        usb_clean(usb, &usb->ep0_data[0], (uint32_t)sizeof usb->ep0_data);
        usb->ep0_length = length;
        usb_write(DEN_OTG_DOEPDMA(0u),
                  (uint32_t)(uintptr_t)&usb->ep0_data[0]);
        usb_write(DEN_OTG_DOEPTSIZ(0u),
                  USB_DOEP0_STUPCNT_ONE | USB_TSIZ_PKTCNT(1u) | length);
        usb_write(DEN_OTG_DOEPCTL(0u),
                  usb_read(DEN_OTG_DOEPCTL(0u)) | USB_EPCTL_EPENA
                  | USB_EPCTL_CNAK);
        usb->ep0_state = DEN_USB_EP0_DATA_OUT;
        return;
    }

    usb->ep0_state = DEN_USB_EP0_WAIT_REPLY;
    if ((usb->cb != NULL) && (usb->cb->setup_request != NULL))
    {
        usb->cb->setup_request(usb->cb_ctx, &usb->setup, NULL, 0u);
    }
}

static void usb_handle_ep0_in_complete(den_usb *usb)
{
    if (usb->ep0_state == DEN_USB_EP0_DATA_IN)
    {
        usb_ep0_status(usb);
        return;
    }
    if ((usb->ep0_state == DEN_USB_EP0_STATUS_IN)
        && (usb->address_pending != 0u))
    {
        /* DWC-otg applies SET_ADDRESS after the status stage, not while the
         * SETUP packet is being decoded. The host's next request may therefore
         * already use the new address when this completion is handled. */
        (void)den_usb_set_address(usb, (uint8_t)usb->pending_address);
    }
    usb_arm_ep0_setup(usb);
}

static void usb_handle_ep0_out_complete(den_usb *usb)
{
    if (usb->ep0_state == DEN_USB_EP0_STATUS_OUT)
    {
        usb_arm_ep0_setup(usb);
        return;
    }
    if (usb->ep0_state == DEN_USB_EP0_DATA_OUT)
    {
        uint32_t remaining = usb_read(DEN_OTG_DOEPTSIZ(0u))
                             & USB_EP0_TSIZ_XFERSIZE_MASK;
        uint32_t received = (remaining <= usb->ep0_length)
                            ? (usb->ep0_length - remaining) : 0u;

        usb->ep0_state = DEN_USB_EP0_WAIT_REPLY;
        if ((usb->cb != NULL) && (usb->cb->setup_request != NULL))
        {
            usb->cb->setup_request(
                usb->cb_ctx, &usb->setup,
                (const void *)(uintptr_t)usb_rx_callback_address(
                    (uintptr_t)&usb->ep0_data[0]),
                received);
        }
        return;
    }
    usb_arm_ep0_setup(usb);
}

static void usb_handle_bulk_in(den_usb *usb, uint8_t ep)
{
    den_usb_ep *state = &usb->bulk[ep][DEN_USB_DIR_IN];
    uint32_t remaining;
    uint32_t length;

    if (state->busy == 0u)
    {
        return;
    }
    remaining = usb_read(DEN_OTG_DIEPTSIZ(ep)) & USB_TSIZ_XFERSIZE_MASK;
    length = (remaining <= state->length) ? (state->length - remaining) : 0u;
    state->busy = 0u;
    if ((usb->cb != NULL) && (usb->cb->bulk_in_complete != NULL))
    {
        usb->cb->bulk_in_complete(usb->cb_ctx, ep, length);
    }
}

static void usb_handle_bulk_out(den_usb *usb, uint8_t ep)
{
    den_usb_ep *state = &usb->bulk[ep][DEN_USB_DIR_OUT];
    uint32_t remaining;
    uint32_t length;

    if (state->busy == 0u)
    {
        return;
    }
    remaining = usb_read(DEN_OTG_DOEPTSIZ(ep)) & USB_TSIZ_XFERSIZE_MASK;
    length = (remaining <= state->length) ? (state->length - remaining) : 0u;
    state->busy = 0u;
    if ((usb->cb != NULL) && (usb->cb->bulk_out_complete != NULL))
    {
        usb->cb->bulk_out_complete(
            usb->cb_ctx, ep,
            (const void *)(uintptr_t)usb_rx_callback_address(state->address), length);
    }
}

static void usb_handle_endpoint_irqs(den_usb *usb)
{
    uint32_t pass;

    /* A second endpoint can raise its interrupt while the first is handled.
     * Read DAINT again until it is empty, with the endpoint count as the bound;
     * the outer GINTSTS bit is cleared only after that. */
    for (pass = 0u; pass <= DEN_USB_BULK_EPS; pass++)
    {
        uint32_t daint = usb_read(DEN_OTG_DAINT) & usb_read(DEN_OTG_DAINTMSK);
        uint32_t ep;

        if (daint == 0u)
        {
            return;
        }

        for (ep = 0u; ep <= DEN_USB_BULK_EPS; ep++)
        {
            if ((daint & (1u << ep)) != 0u)
            {
                uint32_t ints = usb_read(DEN_OTG_DIEPINT(ep));

                usb_write(DEN_OTG_DIEPINT(ep), ints);
                if ((ep == 0u) && ((ints & USB_EPINT_TOC) != 0u))
                {
                    /* The host timed out on an EP0 IN transfer. Abort it the
                     * donor's way (usb_dw_abort_endpoint(): disable, flush),
                     * count it, and re-arm EP0 SETUP so the next request is
                     * not wedged behind a transfer that will never complete. */
                    usb->timeouts++;
                    usb->ep0_state = DEN_USB_EP0_IDLE;
                    usb->address_pending = 0u;
                    usb->pending_address = 0u;
                    usb_write(DEN_OTG_DIEPCTL(0u),
                              usb_read(DEN_OTG_DIEPCTL(0u))
                              & ~USB_EPCTL_EPENA);
                    usb_flush_tx_fifo(usb, 0u);
                    usb_arm_ep0_setup(usb);
                }
                else if ((ints & USB_EPINT_XFRC) != 0u)
                {
                    if (ep == 0u)
                    {
                        usb_handle_ep0_in_complete(usb);
                    }
                    else
                    {
                        usb_handle_bulk_in(usb, (uint8_t)ep);
                    }
                }
            }
            if ((daint & (1u << (16u + ep))) != 0u)
            {
                uint32_t ints = usb_read(DEN_OTG_DOEPINT(ep));

                usb_write(DEN_OTG_DOEPINT(ep), ints);
                if (ep == 0u)
                {
                    if ((ints & USB_EPINT_STUP) != 0u)
                    {
                        usb_handle_setup(usb);
                    }
                    else if ((ints & USB_EPINT_XFRC) != 0u)
                    {
                        usb_handle_ep0_out_complete(usb);
                    }
                }
                else if ((ints & USB_EPINT_XFRC) != 0u)
                {
                    usb_handle_bulk_out(usb, (uint8_t)ep);
                }
            }
        }
    }
}

den_err den_usb_init(den_usb *usb, const den_usb_callbacks *cb, void *cb_ctx)
{
    uint32_t ghwcfg2;
    uint32_t ghwcfg3;
    uint32_t ghwcfg4;
    uint32_t gusbcfg;
    uint32_t fifo_words;
    den_err err;

    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    usb_zero(usb);
    usb->cb = cb;
    usb->cb_ctx = cb_ctx;
    usb->ep0_state = DEN_USB_EP0_IDLE;

    err = den_clock_enable(DEN_CLOCK_GATE_USBOTG);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_USBPHY);
    if (err != DEN_OK)
    {
        (void)den_clock_disable(DEN_CLOCK_GATE_USBOTG);
        return err;
    }

    /* --- PHY first, as the donor does (usb-s5l8702.c
     * usb_dw_target_enable_clocks(), called before usb_dw_init()'s hardware
     * check): both clock gates, then power up, reset and clock select, then
     * the PHY clock on in PCGCCTL. The core's identity registers are only
     * meaningful once the PHY has come up, so GHWCFG checks follow. --- */
    usb_write(DEN_USBPHY_OPHYPWR, USB_PHY_POWER_UP);
    den_hw_wait_us(10u);
    usb_write(DEN_USBPHY_OPHYUNK1, USB_PHY_UNK1);
    usb_write(DEN_USBPHY_OPHYUNK2, USB_PHY_UNK2);
    usb_write(DEN_USBPHY_ORSTCON, USB_PHY_RESET_ASSERT);
    den_hw_wait_us(10u);
    usb_write(DEN_USBPHY_ORSTCON, USB_PHY_RESET_RELEASE);
    den_hw_wait_us(10u);
    usb_write(DEN_USBPHY_OPHYUNK3, USB_PHY_UNK3);
    usb_write(DEN_USBPHY_OPHYCLK, USB_PHY_CLOCK);
    den_hw_wait_us(400u);
    usb->powered = 1u;
    usb_write(DEN_OTG_PCGCCTL, 0u);

    /* Bounded poll for GHWCFG2: a core still settling after the PHY sequence
     * clears within a few polls, while QEMU's S5L8702 machine (OTG block
     * unmodelled, reads zero forever) and a board without the core still fail
     * quickly. Every refusal below powers the PHY back down and closes both
     * gates through usb_power_off(), so it cannot leave a clock running. */
    {
        uint32_t polls;

        ghwcfg2 = usb_read(DEN_OTG_GHWCFG2);
        for (polls = 0u; (polls < 100u) && (ghwcfg2 == 0u); polls++)
        {
            den_hw_wait_us(100u);
            ghwcfg2 = usb_read(DEN_OTG_GHWCFG2);
        }
    }
    if (ghwcfg2 == 0u)
    {
        usb_power_off(usb);
        return DEN_ERR_UNSUPPORTED;
    }
    /* GHWCFG2[4:3]: 2 = internal DMA. GHWCFG4[25]: dedicated TX FIFOs.
     * GHWCFG3[31:16]: total FIFO memory in 32-bit words. */
    if (((ghwcfg2 >> 3) & 0x3u) != 2u)
    {
        usb_power_off(usb);
        return DEN_ERR_UNSUPPORTED;
    }
    ghwcfg4 = usb_read(DEN_OTG_GHWCFG4);
    if ((ghwcfg4 & (1u << 25)) == 0u)
    {
        usb_power_off(usb);
        return DEN_ERR_UNSUPPORTED;
    }
    ghwcfg3 = usb_read(DEN_OTG_GHWCFG3);
    fifo_words = ghwcfg3 >> 16;
    if (fifo_words < USB_FIFO_TOTAL_WORDS)
    {
        usb_power_off(usb);
        return DEN_ERR_UNSUPPORTED;
    }

    /* The core's PHY interface: 16-bit UTMI+ with the donor's turnaround of 5
     * for the S5L8702. The type is checked on its own first, as
     * usb_dw_check_hw() does; the turnaround is written after the reset,
     * where usb_dw_init() writes it. */
    gusbcfg = USB_GUSBCFG_PHYIF16 | USB_GUSBCFG_TRDT(5u);
    usb_write(DEN_OTG_GUSBCFG, USB_GUSBCFG_PHYIF16);
    if ((usb_read(DEN_OTG_GUSBCFG) & USB_GUSBCFG_PHYIF16) == 0u)
    {
        usb_power_off(usb);
        return DEN_ERR_UNSUPPORTED;
    }

    den_hw_wait_us(100u);
    err = usb_core_reset(usb);
    if (err != DEN_OK)
    {
        usb_power_off(usb);
        return err;
    }

    /* --- FIFOs: one RX, one non-periodic TX for EP0, two for EP1/EP2 IN. --- */
    usb_write(DEN_OTG_GRXFSIZ, USB_RX_FIFO_WORDS);
    usb_write(DEN_OTG_GNPTXFSIZ,
              (USB_NPTX_FIFO_WORDS << 16) | USB_RX_FIFO_WORDS);
    usb_write(DEN_OTG_DIEPTXF1,
              (USB_PTX_FIFO_WORDS << 16)
              | (USB_RX_FIFO_WORDS + USB_NPTX_FIFO_WORDS));
    usb_write(DEN_OTG_DIEPTXF2,
              (USB_PTX_FIFO_WORDS << 16)
              | (USB_RX_FIFO_WORDS + USB_NPTX_FIFO_WORDS
                 + USB_PTX_FIFO_WORDS));
    err = usb_flush_fifos(usb);
    if (err != DEN_OK)
    {
        usb_power_off(usb);
        return err;
    }

    usb_write(DEN_OTG_GUSBCFG, gusbcfg);
    usb_write(DEN_OTG_GAHBCFG,
              USB_GAHBCFG_GINT | USB_GAHBCFG_HBSTLEN(USB_HBSTLEN_INCR8)
              | USB_GAHBCFG_DMAEN);
    usb_write(DEN_OTG_DCFG, USB_DCFG_NZLSOHSK);
    usb_write(DEN_OTG_DTHRCTL,
              USB_DTHRCTL_ARPEN | USB_DTHRCTL_RXTHRLEN(8u)
              | USB_DTHRCTL_RXTHREN);
    usb_write(DEN_OTG_DOEPMSK, USB_EPINT_STUP | USB_EPINT_XFRC);
    usb_write(DEN_OTG_DIEPMSK, USB_EPINT_XFRC | USB_EPINT_TOC);
    usb_write(DEN_OTG_DAINTMSK, 0xFFFFFFFFu);
    usb_write(DEN_OTG_GINTMSK,
              USB_GINTSTS_USBRST | USB_GINTSTS_ENUMDNE
              | USB_GINTSTS_IEPINT | USB_GINTSTS_OEPINT);

    usb_reset_endpoints(usb);
    usb_arm_ep0_setup(usb);

    /* Soft disconnect, let the host see a clean attach, then connect. */
    usb_write(DEN_OTG_DCTL, USB_DCTL_SDIS);
    den_hw_wait_us(3000u);
    usb_write(DEN_OTG_DCTL, usb_read(DEN_OTG_DCTL) & ~USB_DCTL_SDIS);

    usb->initialised = 1u;
    return DEN_OK;
}

den_err den_usb_stop(den_usb *usb)
{
    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }

    usb_write(DEN_OTG_DCTL, usb_read(DEN_OTG_DCTL) | USB_DCTL_SDIS);
    den_hw_wait_us(10u);

    usb_power_off(usb);

    usb->initialised = 0u;
    usb->configured = 0u;
    usb->configuration = 0u;
    usb->pending_address = 0u;
    usb->address_pending = 0u;
    usb->ep0_state = DEN_USB_EP0_IDLE;
    return DEN_OK;
}

void den_usb_poll(den_usb *usb)
{
    uint32_t pending;

    if ((usb == NULL) || (usb->initialised == 0u))
    {
        return;
    }

    usb->polls++;
    pending = usb_read(DEN_OTG_GINTSTS) & usb_read(DEN_OTG_GINTMSK);

    if ((pending & (USB_GINTSTS_IEPINT | USB_GINTSTS_OEPINT)) != 0u)
    {
        usb_handle_endpoint_irqs(usb);
        usb_write(DEN_OTG_GINTSTS,
                  USB_GINTSTS_IEPINT | USB_GINTSTS_OEPINT);
    }
    if ((pending & USB_GINTSTS_USBRST) != 0u)
    {
        usb_write(DEN_OTG_GINTSTS, USB_GINTSTS_USBRST);
        usb_handle_reset(usb);
    }
    if ((pending & USB_GINTSTS_ENUMDNE) != 0u)
    {
        usb_write(DEN_OTG_GINTSTS, USB_GINTSTS_ENUMDNE);
        usb_handle_enumdone(usb);
    }
}

den_err den_usb_ep0_send(den_usb *usb, const void *data, uint32_t len)
{
    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }
    if ((len > DEN_USB_EP0_MAX_PACKET)
        || (len > (uint32_t)usb->setup.wLength)
        || ((len != 0u) && (data == NULL))
        || ((data != NULL) && (((uintptr_t)data & 3u) != 0u)))
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((usb->setup.bmRequestType & 0x80u) == 0u)
    {
        return DEN_ERR_STATE;
    }

    usb_clean(usb, data, len);
    usb_write(DEN_OTG_DIEPDMA(0u),
              (uint32_t)(uintptr_t)((data != NULL) ? data : &usb->ep0_data[0]));
    usb_write(DEN_OTG_DIEPTSIZ(0u), USB_TSIZ_PKTCNT(1u) | len);
    usb_write(DEN_OTG_DIEPCTL(0u),
              usb_read(DEN_OTG_DIEPCTL(0u)) | USB_EPCTL_EPENA
              | USB_EPCTL_CNAK);
    usb->ep0_length = len;
    usb->ep0_state = DEN_USB_EP0_DATA_IN;
    return DEN_OK;
}

den_err den_usb_ep0_stall(den_usb *usb)
{
    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }

    usb_write(DEN_OTG_DIEPCTL(0u),
              usb_read(DEN_OTG_DIEPCTL(0u)) | USB_EPCTL_STALL);
    usb_write(DEN_OTG_DOEPCTL(0u),
              usb_read(DEN_OTG_DOEPCTL(0u)) | USB_EPCTL_STALL);
    usb->ep0_state = DEN_USB_EP0_STALLED;
    return DEN_OK;
}

den_err den_usb_ep0_ack(den_usb *usb)
{
    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }

    usb_ep0_status(usb);
    return DEN_OK;
}

den_err den_usb_set_address(den_usb *usb, uint8_t address)
{
    uint32_t dcfg;

    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (address > 127u)
    {
        return DEN_ERR_ARGUMENT;
    }

    dcfg = usb_read(DEN_OTG_DCFG) & ~USB_DCFG_DAD_MASK;
    usb_write(DEN_OTG_DCFG, dcfg | USB_DCFG_DAD((uint32_t)address));
    usb->address = (uint32_t)address;
    usb->pending_address = 0u;
    usb->address_pending = 0u;
    return DEN_OK;
}

uint32_t den_usb_bulk_max_packet(const den_usb *usb)
{
    if ((usb != NULL) && (usb->high_speed != 0u))
    {
        return DEN_USB_BULK_MAX_PACKET_HS;
    }
    return DEN_USB_BULK_MAX_PACKET_FS;
}

den_err den_usb_ep_enable_bulk(den_usb *usb, uint8_t ep, uint8_t dir)
{
    den_usb_ep *state;
    uint32_t ctl;
    uint32_t mps;

    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }
    if ((ep == 0u) || (ep > DEN_USB_BULK_EPS)
        || ((dir != DEN_USB_DIR_IN) && (dir != DEN_USB_DIR_OUT)))
    {
        return DEN_ERR_ARGUMENT;
    }

    mps = den_usb_bulk_max_packet(usb);
    ctl = USB_EPCTL_USBAEP | USB_EPCTL_SETD0PIDEF
          | USB_EPCTL_EPTYP(USB_EPTYP_BULK) | mps;
    if (dir == DEN_USB_DIR_IN)
    {
        ctl |= USB_EPCTL_DTXFNUM((uint32_t)ep);
        usb_write(DEN_OTG_DIEPINT(ep), usb_read(DEN_OTG_DIEPINT(ep)));
        usb_write(DEN_OTG_DIEPCTL(ep), ctl);
    }
    else
    {
        usb_write(DEN_OTG_DOEPINT(ep), usb_read(DEN_OTG_DOEPINT(ep)));
        usb_write(DEN_OTG_DOEPCTL(ep), ctl);
    }

    state = &usb->bulk[ep][dir];
    state->enabled = 1u;
    state->busy = 0u;
    state->length = 0u;
    state->address = 0u;
    return DEN_OK;
}

static den_err usb_bulk_arm(den_usb *usb, uint8_t ep, uint8_t dir,
                            const void *data, uint32_t len)
{
    den_usb_ep *state;
    uint32_t packets;
    uint32_t mps;
    uint32_t shift;
    uint32_t reg_dma;
    uint32_t reg_tsiz;
    uint32_t reg_ctl;

    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }
    if ((ep == 0u) || (ep > DEN_USB_BULK_EPS) || (data == NULL)
        || (len == 0u) || (len > DEN_USB_BULK_MAX_XFER)
        || (((uintptr_t)data & 3u) != 0u))
    {
        return DEN_ERR_ARGUMENT;
    }

    state = &usb->bulk[ep][dir];
    if (state->enabled == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (state->busy != 0u)
    {
        return DEN_ERR_BUSY;
    }

    /* The packet size is 64 at full speed and 512 at high speed, and the
     * transfer cap is 4096, so the count is a shift either way and never a
     * divide helper (§1.2). */
    mps = den_usb_bulk_max_packet(usb);
    shift = (mps == DEN_USB_BULK_MAX_PACKET_HS) ? 9u : 6u;
    packets = (len + (mps - 1u)) >> shift;

    /* Clean lines for both TX (host reads RAM) and RX (dirty lines evicted
     * after DMA would overwrite what the host sent). */
    usb_clean(usb, data, len);
    state->length = len;
    state->address = (uintptr_t)data;
    state->busy = 1u;

    if (dir == DEN_USB_DIR_IN)
    {
        reg_dma = DEN_OTG_DIEPDMA(ep);
        reg_tsiz = DEN_OTG_DIEPTSIZ(ep);
        reg_ctl = DEN_OTG_DIEPCTL(ep);
    }
    else
    {
        reg_dma = DEN_OTG_DOEPDMA(ep);
        reg_tsiz = DEN_OTG_DOEPTSIZ(ep);
        reg_ctl = DEN_OTG_DOEPCTL(ep);
    }

    usb_write(reg_dma, (uint32_t)state->address);
    usb_write(reg_tsiz, USB_TSIZ_PKTCNT(packets) | len);
    usb_write(reg_ctl, usb_read(reg_ctl) | USB_EPCTL_EPENA | USB_EPCTL_CNAK);
    return DEN_OK;
}

den_err den_usb_bulk_tx(den_usb *usb, uint8_t ep, const void *data,
                        uint32_t len)
{
    return usb_bulk_arm(usb, ep, DEN_USB_DIR_IN, data, len);
}

den_err den_usb_bulk_rx(den_usb *usb, uint8_t ep, void *data, uint32_t len)
{
    return usb_bulk_arm(usb, ep, DEN_USB_DIR_OUT, data, len);
}

den_err den_usb_bulk_stall(den_usb *usb, uint8_t ep, uint8_t dir,
                           uint8_t stall)
{
    uint32_t ctl;

    if (usb == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (usb->initialised == 0u)
    {
        return DEN_ERR_STATE;
    }
    if ((ep == 0u) || (ep > DEN_USB_BULK_EPS)
        || ((dir != DEN_USB_DIR_IN) && (dir != DEN_USB_DIR_OUT)))
    {
        return DEN_ERR_ARGUMENT;
    }

    if (dir == DEN_USB_DIR_IN)
    {
        ctl = usb_read(DEN_OTG_DIEPCTL(ep));
        ctl = (stall != 0u) ? (ctl | USB_EPCTL_STALL)
                            : ((ctl & ~USB_EPCTL_STALL) | USB_EPCTL_SETD0PIDEF);
        usb_write(DEN_OTG_DIEPCTL(ep), ctl);
    }
    else
    {
        ctl = usb_read(DEN_OTG_DOEPCTL(ep));
        ctl = (stall != 0u) ? (ctl | USB_EPCTL_STALL)
                            : ((ctl & ~USB_EPCTL_STALL) | USB_EPCTL_SETD0PIDEF);
        usb_write(DEN_OTG_DOEPCTL(ep), ctl);
    }
    return DEN_OK;
}
