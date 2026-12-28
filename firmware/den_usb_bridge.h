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
 * `should_reset` is the program's answer and latches, but it is narrow:
 * only a cable leaving after a write whose flush itself failed sets it.
 * An eject does not (the medium is flushed and withdrawn, then the bridge
 * waits latched for a VBUS cycle — resetting on eject was an infinite
 * eject→reboot→remount loop), and neither does a clean unplug after
 * writes. den_main resets when it is set and this module never clears it.
 *
 * PHY first, ATA later (§7.8's cable): a VBUS rising edge soft-connects the
 * PHY with a zero-sector, media-absent LUN before the drive is touched, so
 * a host (or a wall charger) sees a USB device within a pass, not after a
 * spin-up. Only host activity (a bus reset, a SETUP, or configuration) —
 * never VBUS alone — powers the ATA rail, after fw_release_for_usb has
 * given the drive up: 300 ms of settle, one controller power-up, then
 * IDENTIFY retries that do not re-reset the controller between tries.
 * A wall charger that never speaks leaves the PHY connected but the rail
 * off (CHARGER_IDLE) after 3 s, still watching for a late host.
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

/* A refused PHY init (other than DEN_ERR_UNSUPPORTED, which latches for the
 * attach — see den_usb_bridge_poll) is retried this soon after the failed
 * attempt, measured from a fresh clock read taken after it, so a slow
 * attempt cannot make the retry spin back-to-back. */
#define DEN_USB_BRIDGE_PHY_RETRY_MS 500u

/* After the ATA rail is switched on at the start of enumeration, the drive
 * gets this long across passes before the controller is powered up: the
 * rail-change glitch right after the storage window was released must be
 * history, not a race the IDENTIFY pays for. */
#define DEN_USB_BRIDGE_RAIL_SETTLE_MS 300u

/* VBUS with no host data activity for this long is a wall charger, not a
 * host: the PHY stays connected for a late host, the ATA rail stays off,
 * and `active` drops so the Charging screen may show. */
#define DEN_USB_BRIDGE_CHARGER_TIMEOUT_MS 3000u

/* The bridge's states. DETACHED is no cable (or an unsupported core, whose
 * latch is cleared when VBUS falls); PHY_UP_NO_HOST is soft-connected and
 * waiting to learn whether a host is there; ENUMERATING is the sliced ATA
 * bring-up; READY is the exposed LUN; CHARGER_IDLE is PHY-up, rail-off,
 * still listening; EJECTED_LATCHED is post-eject until a VBUS 0→1 cycle. */
#define DEN_USB_BRIDGE_DETACHED 0u
#define DEN_USB_BRIDGE_PHY_UP_NO_HOST 1u
#define DEN_USB_BRIDGE_ENUMERATING 2u
#define DEN_USB_BRIDGE_READY 3u
#define DEN_USB_BRIDGE_CHARGER_IDLE 4u
#define DEN_USB_BRIDGE_EJECTED_LATCHED 5u

/* The sliced ATA bring-up inside ENUMERATING, one step per stretch of
 * passes: rail settle, one controller power-up, IDENTIFY (with window
 * selection on success). */
#define DEN_USB_BRIDGE_ATA_NONE 0u
#define DEN_USB_BRIDGE_ATA_RAIL_SETTLE 1u
#define DEN_USB_BRIDGE_ATA_POWER_UP 2u
#define DEN_USB_BRIDGE_ATA_IDENTIFY 3u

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

    /* The buffer the armed bulk OUT was given: `rx_dst` is what the
     * uncached-alias completion is copied into; NULL when no transfer is in
     * flight. */
    uint8_t *rx_dst;
    uint32_t rx_len;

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

    uint8_t charge_hold;  /* negotiate USB power with media withdrawn */
    uint8_t vbus;         /* the last sample the PMU answered */
    uint8_t vbus_seen;    /* one sample has been taken */
    uint8_t rail_on;      /* the ATA rail is powered and must be removed */
    uint8_t active;       /* a host is active (bus reset / SETUP / configured):
                           * the loop drives the MSC and shows Sync. A bare
                           * PHY-up wall charger keeps this 0. */
    uint8_t usb_ready;    /* den_usb_init succeeded and stop is owed */
    uint8_t unsupported;  /* the OTG core is not there: no retry, ever */
    uint8_t ejected;      /* the host asked for the medium */
    uint8_t wrote;        /* a WRITE reached the drive since the connect */
    uint8_t should_reset; /* den_main reads this and never clears it */
    uint8_t configuring;  /* applying SET_CONFIGURATION to den_msc */

    /* The Wave-2B state machine (see the header's top note). `state` is one
     * of the DEN_USB_BRIDGE_* names above; `ata_step` slices ENUMERATING. */
    uint8_t state;
    uint8_t ata_step;
    uint8_t host_seen;           /* bus reset / SETUP / configured observed */
    uint8_t msc_ready;           /* den_msc_init has bound this session */
    uint8_t ata_powered_up;      /* den_ata_6g_power_up ran this session */
    uint8_t ident_ready;         /* a validated IDENTIFY is in hand */
    uint8_t last_high_speed;     /* speed last synced into den_msc */
    uint8_t identify_tries;      /* IDENTIFY attempts since power-up */
    uint8_t have_music_window;   /* a pre-captured window awaits ATA */
    uint32_t snap_resets;        /* usb.resets when the PHY connected */
    uint32_t snap_setups;        /* usb.setups when the PHY connected */
    uint32_t phy_started_ms;     /* when the PHY soft-connected */
    uint32_t rail_on_ms;         /* when the ATA rail was switched on */
    uint64_t music_base_sec;     /* pre-captured window, 512-byte sectors */
    uint64_t music_count_sec;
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
 * Capture the music window (in 512-byte sectors) the program found while
 * the storage window was still open, for the next enumeration to expose
 * verbatim when it still fits the identified drive. A zero count clears a
 * stale capture. The program calls this as it releases the drive for USB.
 */
void den_usb_bridge_set_music_window(den_usb_bridge *bridge,
                                     uint64_t base_sector_512,
                                     uint64_t sector_count_512);

/*
 * One pass of §12.11's loop.
 *
 * On a VBUS rising edge — from any screen, including with the storage
 * window closed — the PHY soft-connects first (`active` stays 0) with a
 * media-absent LUN. Host activity then starts the sliced ATA bring-up
 * and raises `active`
 * (rail settle, controller power-up, IDENTIFY, window selection) while
 * ops.poll and den_msc_poll keep answering the host every pass; a failed
 * ATA bring-up leaves the enumerated USB device present with
 * media_present false (02/3A/00) and a throttled retry. No host activity
 * for DEN_USB_BRIDGE_CHARGER_TIMEOUT_MS drops to CHARGER_IDLE (rail off,
 * PHY kept, `active` cleared) and a late bus reset or SETUP resumes
 * enumeration seamlessly. An eject flushes, withdraws the medium, stops
 * the PHY and latches until a VBUS cycle, without setting should_reset.
 * A cable leaving flushes only what was written and sets should_reset
 * only when that flush failed. In every connected state the controller
 * is polled before the mass-storage machine, so a completion delivered
 * inside the controller's poll is answered in the same pass.
 *
 * It never waits on the host and never calls den_usb_poll from a callback.
 * A missing core (QEMU's S5L8702 model reads GHWCFG2 as zero) latches
 * `unsupported` for the current attach only: it is cleared when VBUS
 * falls (and on the next rising edge), so a replug retries a transient
 * refusal while a permanently absent core is not asked on every pass.
 * Other PHY refusals retry at DEN_USB_BRIDGE_PHY_RETRY_MS from a fresh
 * clock read. The last outcome is in `last_err`.
 */
void den_usb_bridge_poll(den_usb_bridge *bridge);

void den_usb_bridge_set_charge_hold(den_usb_bridge *bridge, uint8_t held);

/* Cable power alone does not require the data path's CPU budget. */
uint8_t den_usb_bridge_needs_boost(const den_usb_bridge *bridge);

/*
 * Take the LUN down without asking the next boot to distrust the volume: the
 * cache is flushed, the controller stopped and the ATA rail removed, exactly as
 * a cable leaving does. The program calls this before it powers the device off
 * (§4.1's sleep timer) so no transfer is in flight when the supply goes.
 *
 * A flush refusal returns DEN_ERR_STATE with the session intact for retry.
 * An inactive bridge or one never bound to a clock returns DEN_OK.
 */
den_err den_usb_bridge_shutdown(den_usb_bridge *bridge);

#endif /* DEN_USB_BRIDGE_H_INCLUDED */
