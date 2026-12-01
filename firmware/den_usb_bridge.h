/* den_usb_bridge.h — the cable, the drive, and the one file that binds them.
 *
 * §7.8 and §8.6: while a host is on the cable this program exposes the music
 * volume as a USB mass-storage LUN, so the companion can install an image and
 * sync without a second mode on the device. The pieces already exist and do not
 * know each other: `den_usb` (layer 2) is the controller, `den_msc` (layer 3) is
 * the Bulk-Only Transport and the SCSI subset macOS sends, `den_ata` and
 * `den_ata_6g` are the drive, and the board answers VBUS and the ATA rail. This
 * is the firmware's adapter: the only place that knows all five, and the only
 * place that decides when the cable appears, what the host sees, and when the
 * device starts again.
 *
 * §12.2's arrow points one way. This is a program file, not a service; nothing
 * under shared/ includes it.
 *
 * Four measured or fixed facts shape the state machine:
 *
 *  - `den_usb` negotiates the speed: 64-byte bulk packets at full speed and 512
 *    at high speed. den_msc_set_speed() is called from every path that can
 *    observe a new negotiation — the setup handler, SET_CONFIGURATION and a bus
 *    reset — so the descriptor the host reads and the packet size the DMA uses
 *    are the same number.
 *  - The controller's DMA requires 32-byte alignment, so every bulk transfer
 *    runs through this struct's own aligned bounce buffers instead of the
 *    caller's staging memory: `bulk_rx_buf` receives, `bulk_tx_buf` sends. A
 *    read is rounded up to the negotiated maximum packet size because the core
 *    may write a whole packet.
 *  - `den_usb` hands a bulk OUT completion the uncached alias (+0x40000000) of
 *    the DMA buffer (§12.4). `den_msc` reads its staging buffer through the
 *    cached pointer, so the completion is copied from the alias into the buffer
 *    the transfer was armed with, and only then reported.
 *  - VBUS is a PMU register behind I2C (`den_board_6g_usb_vbus`), so it is
 *    sampled every DEN_USB_BRIDGE_VBUS_MS and not on every pass of §12.11's
 *    loop.
 *  - `den_msc`'s disk callbacks are synchronous per 4 KiB block and the
 *    connect path runs power-up and IDENTIFY once; the steady-state callbacks
 *    are bounded by DEN_ATA_ANSWER_MS (§10.9) and the one-time connect by
 *    DEN_USB_BRIDGE_CONNECT_MS, because a spun-down 6G takes longer than two
 *    seconds to answer IDENTIFY. The loop yields between blocks (§12.12) and
 *    this file never waits on the host.
 *
 * `should_reset` is the program's answer and latches: after an eject, or after
 * a cable left with bytes written, the volume is not in a state the next boot
 * may reuse without reading the medium again. den_main resets when it is set
 * and this module never clears it.
 */
#ifndef DEN_USB_BRIDGE_H_INCLUDED
#define DEN_USB_BRIDGE_H_INCLUDED

#include <stdint.h>

#include "den_ata.h"
#include "den_ata_6g.h"
#include "den_err.h"
#include "den_msc.h"
#include "den_pmu.h"
#include "den_usb.h"

/* The LUN's packet size is the controller's, not a second choice: a descriptor
 * that promised another size would stall on the first bulk transfer, and the
 * error would appear on the host rather than here. */
#define DEN_USB_BRIDGE_PACKET_BYTES DEN_USB_BULK_MAX_PACKET

/* Short enough that a cable is noticed inside a frame, long enough that a
 * 60 Hz loop performs one I2C read instead of sixty. */
#define DEN_USB_BRIDGE_VBUS_MS 20u

/* A refused connect (no drive, a PHY that will not reset) is retried at human
 * speed, not at loop speed. */
#define DEN_USB_BRIDGE_RETRY_MS 1000u

/* How long the drive gets to answer the connect path, and why it is not
 * DEN_ATA_ANSWER_MS (§10.9's 2 s): a 6G HDD that has been idle spins down, and
 * spin-up plus IDENTIFY takes longer than two seconds — Rockbox gives the same
 * operation ten. The steady-state loop keeps §10.9's limit, so a read or a
 * write is still refused at two seconds; only the one-time connect gets the
 * longer budget. Without it the bridge power-cycled AUTOLDO every retry and
 * never reached den_usb_init after the device had been idle. */
#define DEN_USB_BRIDGE_CONNECT_MS 10000u

/*
 * Every call this file makes to the controller. The device build binds
 * `den_usb`'s own functions; a host suite replaces the table with a cable that
 * does not exist, exactly as den_ata.h's port model and den_ata_6g.h's mmio
 * model do (§12.17). The shape is den_usb's, not a second controller API: each
 * member has the signature of the function it names.
 */
typedef struct den_usb_bridge_ops
{
    den_err (*init)(den_usb *usb, const den_usb_callbacks *callbacks,
                    void *context);
    den_err (*stop)(den_usb *usb);
    void (*poll)(den_usb *usb);
    den_err (*ep0_send)(den_usb *usb, const void *data, uint32_t length);
    den_err (*ep0_ack)(den_usb *usb);
    den_err (*ep0_stall)(den_usb *usb);
    den_err (*set_address)(den_usb *usb, uint8_t address);
    den_err (*ep_enable_bulk)(den_usb *usb, uint8_t ep, uint8_t direction);
    den_err (*bulk_tx)(den_usb *usb, uint8_t ep, const void *data,
                       uint32_t length);
    den_err (*bulk_rx)(den_usb *usb, uint8_t ep, void *data, uint32_t length);
    den_err (*bulk_stall)(den_usb *usb, uint8_t ep, uint8_t direction,
                          uint8_t stalled);
} den_usb_bridge_ops;

/*
 * The caller allocates the bridge (there is no heap, §12.10) and otherwise only
 * hands it back. The fields are public because main reads `should_reset` and a
 * suite drives the same state; everything else is this module's.
 */
typedef struct den_usb_bridge
{
    den_pmu *pmu;
    uint32_t (*clock_ms)(void *);
    void *clock_ctx;

    /* Bound to den_usb by init; replaceable by a suite (§12.17). */
    den_usb_bridge_ops ops;

    den_usb usb;
    struct den_msc msc;
    struct den_ata ata;
    den_ata_6g ata_dev;
    struct den_ata_ident ident;

    /* The buffer the armed bulk OUT was given and the source the last bulk IN
     * was handed. `rx_dst` is what the uncached-alias completion is copied
     * into; both are NULL when no transfer is in flight. */
    uint8_t *rx_dst;
    uint32_t rx_len;
    const uint8_t *tx_src;

    /* The DMA's bounce buffers. The core wants 32-byte-aligned memory, and the
     * storage service's staging buffers are only word-aligned, so every bulk
     * transfer passes through these two. One USB logical block is the largest
     * transfer den_msc arms, so one block each is the whole arena. */
    uint8_t bulk_rx_buf[DEN_MSC_BLOCK_BYTES] __attribute__((aligned(32)));
    uint8_t bulk_tx_buf[DEN_MSC_BLOCK_BYTES] __attribute__((aligned(32)));

    /* EP0 replies are at most one packet and their sources are locals inside
     * den_msc, which are only byte-aligned. The core's DMA reads words, so
     * every reply passes through this aligned copy. */
    uint8_t ep0_bounce[DEN_USB_EP0_MAX_PACKET] __attribute__((aligned(32)));

    uint32_t last_vbus_ms;
    uint32_t next_try_ms;
    den_err last_err;     /* the last connect outcome; DEN_OK after a connect */

    uint8_t vbus;         /* the last sample the PMU answered */
    uint8_t vbus_seen;    /* one sample has been taken */
    uint8_t rail_on;      /* the ATA rail is powered and must be removed */
    uint8_t active;       /* the LUN is up and the loop drives the MSC */
    uint8_t usb_ready;    /* den_usb_init succeeded and stop is owed */
    uint8_t unsupported;  /* the OTG core is not there: no retry, ever */
    uint8_t ejected;      /* the host asked for the medium */
    uint8_t wrote;        /* a WRITE reached the drive since the connect */
    uint8_t should_reset; /* den_main reads this and never clears it */
    uint8_t configuring;  /* applying SET_CONFIGURATION to den_msc */
} den_usb_bridge;

/*
 * Bind the board, the clock and the ATA port. Does not touch the PHY, the PMU
 * or the drive: those wait for VBUS, which is the one thing this call cannot
 * know. DEN_ERR_ARGUMENT for a missing bridge, PMU or clock.
 *
 * The clock is the caller's (§12.11): this file never installs or starts one.
 */
den_err den_usb_bridge_init(den_usb_bridge *bridge, den_pmu *pmu,
                            uint32_t (*clock_ms)(void *), void *clock_ctx);

/*
 * One pass of §12.11's loop.
 *
 * When VBUS appears and the LUN is down, this powers the ATA rail, brings the
 * controller up, identifies the drive and connects the OTG core. When the host
 * ejests or the cable leaves, it flushes the drive's cache, stops the
 * controller and removes the rail. While the LUN is up it polls the controller
 * and then the mass-storage state machine, in that order, so a completion
 * delivered inside the controller's poll is answered in the same pass.
 *
 * It never waits on the host and never calls den_usb_poll from a callback. A
 * missing core (QEMU's S5L8702 model reads GHWCFG2 as zero) is remembered:
 * such a board is not asked again on every pass.
 *
 * A refused connect while the cable is attached keeps the ATA rail powered and
 * retries at DEN_USB_BRIDGE_RETRY_MS; only a cable that has left (or a core
 * that is not there) removes the rail. Cutting AUTOLDO between retries restarts
 * the drive's spin-up and was the livelock that kept the bridge from ever
 * reaching den_usb_init. The last outcome is in `last_err`.
 */
void den_usb_bridge_poll(den_usb_bridge *bridge);

/*
 * Take the LUN down without asking the next boot to distrust the volume: the
 * cache is flushed, the controller stopped and the ATA rail removed, exactly as
 * a cable leaving does. The program calls this before it powers the device off
 * (§4.1's sleep timer) so no transfer is in flight when the supply goes.
 *
 * A bridge that is not active, or one never bound to a clock, is a no-op.
 */
void den_usb_bridge_shutdown(den_usb_bridge *bridge);

#endif /* DEN_USB_BRIDGE_H_INCLUDED */
