/* den_usb.h — the S5L8702's Synopsys DWC-OTG USB device, polled.
 *
 * §12.11 and §12.12: one thread of control, and no spin-wait on hardware inside
 * the loop that draws. So this driver has no interrupt handler and no state
 * machine of its own: the caller owns a `den_usb`, calls den_usb_poll() from the
 * same main-loop pass that polls the wheel, and gets callbacks when the
 * controller has something to say. IRQ 19 (the 6G's USB function interrupt)
 * stays masked; nothing here enables it.
 *
 * The controller is a DesignWare DWC-OTG core with the internal DMA engine and
 * dedicated transmit FIFOs, reached through `den_hw.h` and no register pointer
 * (§12.3). The bring-up is the donor's (§16.6):
 *
 *   firmware/target/arm/s5l8702/usb-s5l8702.c   PHY power/reset and the two
 *                                                clock gates
 *   firmware/drivers/usb-designware.c            core reset, FIFO split, DMA
 *                                                enable, endpoint programming
 *   firmware/export/usb-designware.h             offsets and bit meanings
 *
 * The arrival path is already in the donor and is kept: DMA writes a receive
 * buffer, and on the device the CPU reads it through the +0x40000000 uncached
 * alias so no invalidate is needed (the S5L8702 maps the aliased DRAM uncached;
 * §12.4). Transmit buffers are the caller's cached memory and are cleaned before
 * the DMA is armed. Device receive callbacks hand out that alias. Host builds
 * hand out the direct address instead, because the alias is not mapped on a
 * Mac; a caller dereferences the supplied pointer directly in both builds.
 *
 * The endpoint map is fixed and small: EP0 control, and bulk IN/OUT on EP1 and
 * EP2, 64-byte maximum packets. That is the whole of what a mass-storage
 * bridge needs and it keeps every loop in this file bounded. EP0 is one packet
 * per call by construction: DIEPTSIZ0's transfer-size field is seven bits and
 * the donor's driver says the same ("EP0 can only transfer one packet at a
 * time"), so den_usb_ep0_send() refuses more than 64 bytes rather than
 * pretending the core will chain them.
 *
 * No mutable global, no heap, no floating point, no divide: the only state is
 * in the caller's struct, every wait is counted, and every count is a shift or
 * a compare.
 */
#ifndef DEN_USB_H_INCLUDED
#define DEN_USB_H_INCLUDED

#include <stdint.h>

#include "den_err.h"

/* The endpoints this driver configures. EP0 is control; EP1 and EP2 carry bulk
 * in both directions. */
#define DEN_USB_BULK_EPS 2u

/* The bulk packet size follows the negotiated speed: 64 bytes at full speed
 * and 512 at high speed. DEN_USB_BULK_MAX_PACKET stays as the legacy
 * full-speed name so callers that only know the 6G's cold path keep working.
 * The transfer cap is the largest a caller can hand one DMA descriptor in this
 * driver; it is well below DIEPTSIZ's 19-bit size field and the 10-bit packet
 * count at either speed. */
#define DEN_USB_EP0_MAX_PACKET 64u
#define DEN_USB_BULK_MAX_PACKET_FS 64u
#define DEN_USB_BULK_MAX_PACKET_HS 512u
#define DEN_USB_BULK_MAX_PACKET DEN_USB_BULK_MAX_PACKET_FS
#define DEN_USB_BULK_MAX_XFER 4096u

/* Every hardware handshake in init and stop. Reaching it is DEN_ERR_TIMEOUT,
 * never a hang (§10.9). */
#define DEN_USB_POLL_LIMIT 100000u

/* Direction argument of the endpoint calls. The values are the endpoint
 * register blocks' order in the core: IN at 0x900, OUT at 0xB00. */
#define DEN_USB_DIR_IN 1u
#define DEN_USB_DIR_OUT 0u

/* The EP0 state the poll machine is in. Public because a test can then ask
 * what the driver thinks rather than infer it from four registers. */
#define DEN_USB_EP0_IDLE 0u
#define DEN_USB_EP0_SETUP 1u
#define DEN_USB_EP0_DATA_IN 2u
#define DEN_USB_EP0_STATUS_IN 3u
#define DEN_USB_EP0_DATA_OUT 4u
#define DEN_USB_EP0_STATUS_OUT 5u
#define DEN_USB_EP0_WAIT_REPLY 6u
#define DEN_USB_EP0_STALLED 7u

/* One USB control request, in the order the eight bytes arrive. */
typedef struct den_usb_setup
{
    uint8_t bmRequestType;
    uint8_t bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} den_usb_setup;

/* The caller's five notifications. None of them may call den_usb_poll(); they
 * run inside it, on the same stack (§12.11). `data` is the uncached alias of a
 * DMA receive buffer on the device and the direct buffer address in a host
 * build, valid only for the duration of the call.
 *
 *   setup_request      a control request that is not SET_ADDRESS or
 *                      SET_CONFIGURATION, with the OUT data stage if it had one.
 *                      The callee answers with den_usb_ep0_send/ack/stall.
 *   bulk_out_complete  a bulk OUT transfer completed.
 *   bulk_in_complete   a bulk IN transfer completed.
 *   bus_reset          the host reset the bus; address 0, no configuration.
 *   configured         SET_CONFIGURATION arrived; `configuration` is its value
 *                      (0 means unconfigured). Enable the bulk endpoints here.
 */
typedef struct den_usb_callbacks
{
    void (*setup_request)(void *ctx, const den_usb_setup *setup,
                          const void *data, uint32_t len);
    void (*bulk_out_complete)(void *ctx, uint8_t ep, const void *data,
                              uint32_t len);
    void (*bulk_in_complete)(void *ctx, uint8_t ep, uint32_t len);
    void (*bus_reset)(void *ctx);
    void (*configured)(void *ctx, uint8_t configuration);
} den_usb_callbacks;

/* One bulk endpoint, one direction. `address` is what the DMA was pointed at,
 * kept so the completion can report the pointer for the current build. */
typedef struct den_usb_ep
{
    uint32_t length;
    uintptr_t address;
    uint8_t enabled;
    uint8_t busy;
    uint8_t _pad[2];
} den_usb_ep;

typedef struct den_usb
{
    const den_usb_callbacks *cb;
    void *cb_ctx;

    /* DMA buffers, inside the caller-owned struct so there is no global and no
     * allocation. 32-byte alignment is the cache line and the core's DMA
     * requirement; EP0 OUT and SETUP both land here. */
    uint32_t ep0_setup[2] __attribute__((aligned(32)));
    uint32_t ep0_data[16] __attribute__((aligned(32)));
    den_usb_setup setup;

    den_usb_ep bulk[DEN_USB_BULK_EPS + 1u][2u];

    uint32_t ep0_length;
    uint32_t address;
    uint32_t pending_address;
    uint32_t configuration;

    /* Counters, for the suite and for §14.7's bench list. */
    uint32_t polls;
    uint32_t setups;
    uint32_t resets;
    uint32_t timeouts;
    uint32_t cache_cleans;
    uint32_t cache_bytes;

    uint8_t initialised;
    uint8_t powered;         /* PHY and both gates are on */
    uint8_t high_speed;      /* the last ENUMDNE said high speed */
    uint8_t configured;
    uint8_t ep0_state;
    uint8_t address_pending;
    uint8_t _reserved[2];
} den_usb;

/* Power the PHY and the core, reset the core, split the FIFOs and soft-connect.
 *
 * The donor's order (usb-s5l8702.c, then usb-designware.c): both clock gates,
 * the PHY power-up/reset/clock sequence and PCGCCTL, then a bounded poll of
 * GHWCFG2. Refuses with DEN_ERR_UNSUPPORTED when GHWCFG2 stays zero through
 * that poll — the QEMU S5L8702 model and any board without the core answer
 * that — or when the core reports no internal DMA, no dedicated FIFOs, or
 * less FIFO memory than the split below needs. A refusal powers the PHY back
 * down and leaves both clock gates off.
 */
den_err den_usb_init(den_usb *usb, const den_usb_callbacks *cb, void *cb_ctx);

/* Soft-disconnect, stop the PHY clock, power the PHY down and close both
 * gates. Refuses with DEN_ERR_STATE if the module was never initialised or is
 * already stopped. */
den_err den_usb_stop(den_usb *usb);

/* One pass of the controller's event flags. Call from the main loop. It never
 * waits on the host; the only loops inside are over this driver's own three
 * endpoints. */
void den_usb_poll(den_usb *usb);

/* Answer the SETUP that setup_request() just delivered.
 *
 *   ep0_send   up to DEN_USB_EP0_MAX_PACKET bytes, device-to-host. The driver
 *              arms the OUT status stage when the IN packet completes. `data`
 *              must be word-aligned: the core's DMA reads it in words.
 *   ep0_ack    no data stage: arm the status stage in the direction the
 *              request implies (IN for an OUT request, OUT for an IN request).
 *   ep0_stall  STALL both directions until the next SETUP.
 */
den_err den_usb_ep0_send(den_usb *usb, const void *data, uint32_t len);
den_err den_usb_ep0_stall(den_usb *usb);
den_err den_usb_ep0_ack(den_usb *usb);

/* Write the device address into DCFG. The driver handles SET_ADDRESS by saving
 * the requested address at SETUP and calling this only after the status stage
 * completes. This function is exposed for a caller that re-addresses
 * deliberately and for the suite. Addresses above 127 are DEN_ERR_ARGUMENT. */
den_err den_usb_set_address(den_usb *usb, uint8_t address);

/* The bulk maximum packet size for the speed the core negotiated: 512 bytes
 * after a high-speed ENUMDNE, 64 otherwise. NULL and a never-enumerated device
 * both answer the safe full-speed value. */
uint32_t den_usb_bulk_max_packet(const den_usb *usb);

/* Configure EP1 or EP2 as bulk, at the negotiated packet size. IN endpoints get
 * dedicated transmit FIFO `ep`; OUT endpoints need no FIFO of their own. The
 * data toggle is reset to DATA0 so a fresh configuration starts clean. */
den_err den_usb_ep_enable_bulk(den_usb *usb, uint8_t ep, uint8_t dir);

/* Arm one bulk transfer. TX is cached and cleaned here; RX is DMA'd into
 * `data` and reported through the callback pointer for the current build. Len
 * is 1..DEN_USB_BULK_MAX_XFER, the buffer is word-aligned, and one transfer per
 * endpoint may be in flight. */
den_err den_usb_bulk_tx(den_usb *usb, uint8_t ep, const void *data,
                        uint32_t len);
den_err den_usb_bulk_rx(den_usb *usb, uint8_t ep, void *data, uint32_t len);

/* Set or clear the STALL handshake on one bulk endpoint. Clearing also resets
 * the data toggle, which is what a recovered endpoint needs. */
den_err den_usb_bulk_stall(den_usb *usb, uint8_t ep, uint8_t dir,
                           uint8_t stall);

#endif /* DEN_USB_H_INCLUDED */
