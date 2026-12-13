/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * USB Mass Storage: Bulk-Only Transport and the SCSI subset macOS sends.
 *
 * This is a service (§12.2 layer 3), so it owns the protocol and not the
 * hardware. Every USB transfer goes through `struct den_msc_usb`, every sector
 * through `struct den_msc_disk`, and the module never names a register or an
 * ATA task-file byte. The firmware binds both structs
 * to `den_usb` and `den_ata`; a host suite binds them to a fake, which is how
 * the CBW/CSW state machine and the SCSI grammar are tested without a cable.
 *
 * The unit the host sees is not the 512-byte ATA sector. macOS formats and
 * mounts a 4096-byte logical block (§9.7), so one USB block is eight ATA
 * sectors by default; a bridge may select a 512-byte logical block with
 * `den_msc_set_block_bytes`. Both directions are shifts by the runtime
 * `block_shift`/`block_log2` stored in `struct den_msc`; this module has no
 * divide. The staging buffer `block` stays `DEN_MSC_BLOCK_BYTES` (4096)
 * either way: it holds eight 512-byte blocks or one 4096-byte block.
 *
 * §16.8 fixes the LUN: the music volume while connected, the whole disk in
 * service mode (§8.6). That difference is a base and a length in
 * `struct den_msc_disk`, not a second transport.
 */
#ifndef DEN_MSC_H
#define DEN_MSC_H

#include <stdbool.h>
#include <stdint.h>

#include "den_err.h"

/* The default host logical block (§9.7), and the ATA sectors inside it
 * (§9.8). `DEN_MSC_BLOCK_BYTES` is also the size of the staging buffer in
 * `struct den_msc`, which does not change when a 512-byte logical block is
 * selected at runtime. */
#define DEN_MSC_BLOCK_LOG2 12u
#define DEN_MSC_BLOCK_BYTES (1u << DEN_MSC_BLOCK_LOG2)
#define DEN_MSC_SECTOR_LOG2 9u
#define DEN_MSC_SECTOR_BYTES (1u << DEN_MSC_SECTOR_LOG2)
#define DEN_MSC_BLOCK_SHIFT 3u /* one 4 KiB block is eight 512-byte sectors */
#define DEN_MSC_SECTORS_PER_BLOCK (1u << DEN_MSC_BLOCK_SHIFT)
/* The other logical block size a bridge may select (one ATA sector). */
#define DEN_MSC_SMALL_BLOCK_LOG2 9u
#define DEN_MSC_SMALL_BLOCK_SHIFT 0u

/* The two bulk endpoints of the one interface this module describes. */
#define DEN_MSC_EP_IN 0x81u
#define DEN_MSC_EP_OUT 0x02u

/* 16 characters plus the terminator, which is the serial Apple prints. */
#define DEN_MSC_SERIAL_MAX 17u
#define DEN_MSC_SERIAL_DEFAULT "0000000000000001"
#define DEN_MSC_PRODUCT_MAX 31u

/* Vendor SCSI command for §8.6 / §8.10 service mode control & status. */
#define DEN_MSC_SCSI_VENDOR_DENPOD 0xE0u
#define DEN_MSC_VENDOR_UNLOCK 0x01u
#define DEN_MSC_VENDOR_RELOCK 0x02u
#define DEN_MSC_VENDOR_STATUS 0x03u
#define DEN_MSC_VENDOR_STATUS_BYTES 16u

#define DEN_MSC_STATUS_FLAG_READ_ONLY 0x01u
#define DEN_MSC_STATUS_FLAG_CAN_UNLOCK 0x02u
#define DEN_MSC_STATUS_FLAG_UNLOCKED_ONCE 0x04u

/* UNIT ATTENTION raised when a vendor unlock/relock changes the medium's
 * write-protect state: sense key 06, ASC 28, ASCQ 00 (medium changed). */
#define DEN_MSC_SENSE_UNIT_ATTENTION 0x06u
#define DEN_MSC_ASC_MEDIUM_CHANGED 0x28u

/*
 * The USB side, as the eight things the transport must do. The callback
 * signatures are deliberately the smallest ones a USB device controller needs:
 *
 *  - `ep0_tx` queues the data stage of a control-IN transfer. Every descriptor
 *    and string here is at most 34 bytes, so one call is one packet.
 *  - `ep0_stall` stalls the control pipe for a request this module refuses.
 *  - `ep0_ack` completes a no-data control transfer (the status stage).
 *  - `set_address` applies SET_ADDRESS; `config_eps` enables or disables both
 *    bulk endpoints for SET_CONFIGURATION. Either may be NULL when the
 *    transport does it without being told.
 *  - `bulk_tx` and `bulk_rx` start one transfer and return false when the pipe
 *    is busy. They do not block. The transport owns the completion and calls
 *    `den_msc_tx_done` / `den_msc_rx_done` with the same `struct den_msc`.
 *  - `bulk_stall` halts or clears one bulk endpoint (CLEAR_FEATURE and the
 *    malformed-CBW recovery of the Bulk-Only Transport).
 *
 * One rule the transport owes this module: a transfer it has cancelled, or one
 * ended by a bus reset, must not be reported through the done callbacks. The
 * service resets its own phase on `den_msc_reset`, and a late completion would
 * be a second answer to a question nobody asked.
 */
struct den_msc_usb {
    void *context;
    bool (*ep0_tx)(void *context, const uint8_t *data, uint16_t length);
    void (*ep0_stall)(void *context);
    void (*ep0_ack)(void *context);
    void (*set_address)(void *context, uint8_t address);
    void (*config_eps)(void *context, bool configured);
    bool (*bulk_tx)(void *context, const uint8_t *data, uint32_t length);
    bool (*bulk_rx)(void *context, uint8_t *data, uint32_t length);
    void (*bulk_stall)(void *context, uint8_t endpoint, bool stalled);
};

/*
 * The disk side, in 512-byte ATA sectors because that is what `den_ata` moves
 * (§9.8). `base_sector_512` is the physical sector where the exposed window
 * starts; every host LBA is translated by it. `sector_count_512` is the number
 * of sectors in the window, not on the whole drive.
 *
 * `read_only` is not a hint: a WRITE against it receives every byte the host
 * sends and then answers CHECK CONDITION / DATA PROTECT (07/27/00). The drain
 * is what keeps the pipe in phase; answering early would leave the host
 * sending the next command into the middle of the previous write.
 *
 * `write_512` may be NULL when `read_only` is true. `flush` and `on_eject`
 * are optional. The callbacks are blocking — the ATA state machine is polled
 * below this module — and return true on success.
 */
struct den_msc_disk {
    uint64_t sector_count_512;
    uint64_t base_sector_512;
    bool read_only;
    bool (*read_512)(void *context, uint64_t sector, uint32_t count,
                     void *buffer);
    bool (*write_512)(void *context, uint64_t sector, uint32_t count,
                      const void *buffer);
    bool (*flush)(void *context);
    void (*on_eject)(void *context);
    void *context;
};

/*
 * The service's state. The fields are private to den_msc.c; a caller allocates
 * the struct (there is no heap, §12.10) and otherwise only hands it back.
 *
 * `block` is one USB logical block. It is the staging buffer for every
 * descriptor-sized reply and for one block of a READ or WRITE, so a transfer
 * needs no second allocation and no buffer whose size is a caller's choice.
 */
struct den_msc {
    struct den_msc_usb usb;
    struct den_msc_disk disk;

    /* The CBW and CSW are DMA buffers for `den_usb`; `block` is a bulk buffer.
     * Word alignment is the transport's contract, so the three are aligned
     * once here instead of copied in the firmware adapter. */
    uint8_t cbw[31u] __attribute__((aligned(4)));
    uint8_t csw[13u] __attribute__((aligned(4)));
    uint8_t block[DEN_MSC_BLOCK_BYTES] __attribute__((aligned(4)));
    uint8_t sense[18u];
    char serial[DEN_MSC_SERIAL_MAX];

    uint32_t tag;
    uint32_t data_expected;
    uint32_t data_remaining;
    uint32_t data_residue;
    uint32_t chunk;
    uint64_t lba;

    uint8_t phase;
    uint8_t status;
    uint8_t cdb_length;
    uint8_t direction_in;
    uint8_t streaming;
    uint8_t block_ready;
    uint8_t busy;
    uint8_t high_speed;
    uint8_t configured;
    uint8_t config_value;
    uint8_t address;
    uint8_t ejected;
    /* The host-visible logical block size, as `den_msc_init` defaults it and
     * `den_msc_set_block_bytes` may change it: the block is
     * `1u << block_log2` bytes and contains `1u << block_shift` 512-byte
     * sectors. Runtime state in `den_msc`, not in `den_msc_disk`, because
     * existing callers build `den_msc_disk` field-by-field on the stack
     * without zeroing it. */
    uint8_t block_log2;
    uint8_t block_shift;
    /* 0 while no medium is presented (`den_msc_set_media_present`): the
     * inquiry/sense/mode commands still answer, and the media commands
     * fail NOT READY / MEDIUM NOT PRESENT. */
    uint8_t media_present;
    uint8_t prevent;
    uint8_t halted_in;
    uint8_t halted_out;
    uint8_t allow_write_unlock;
    uint8_t unlocked_once;
    /* Set when a vendor unlock/relock transitions `disk.read_only`; the next
     * non-exempt SCSI command fails UNIT ATTENTION / MEDIUM CHANGED and this
     * clears. INQUIRY, REQUEST SENSE, REPORT LUNS and the vendor command
     * itself pass without consuming it. */
    uint8_t unit_attention_pending;
    uint8_t has_product_override;
    uint16_t service_refusal_code;
    char product_override[DEN_MSC_PRODUCT_MAX];
    bool (*on_write_unlock)(void *context, bool unlock);
    void *unlock_context;
};

/*
 * Bind the transport and the disk. Does not touch either: the USB stack has
 * already reset the device, and `config_eps` is a consequence of the host's
 * SET_CONFIGURATION, not of this call.
 *
 * DEN_ERR_ARGUMENT for a missing struct or the callbacks every command needs,
 * for a writable disk with no writer (which is legal only when `read_only`),
 * or for a window that passes LBA48's ceiling. A zero `sector_count_512` is
 * accepted (with `den_msc_set_media_present` withdrawn, the state a bridge
 * wants before ATA comes up). Defaults set here regardless of how the
 * caller zeroed the struct: 4096-byte logical blocks, medium present.
 */
den_err den_msc_init(struct den_msc *msc, const struct den_msc_usb *usb,
                     const struct den_msc_disk *disk);

/*
 * Which configuration descriptor GET_DESCRIPTOR returns: 512-byte bulk packets
 * in high speed, 64 in full speed. Call it with the transport's negotiated
 * speed before the host reads the configuration.
 */
void den_msc_set_speed(struct den_msc *msc, bool high_speed);

/*
 * Select the host-visible logical block size: 512 bytes (`block_log2` 9,
 * `block_shift` 0) or 4096 bytes (`block_log2` 12, `block_shift` 3, the
 * `den_msc_init` default). DEN_ERR_ARGUMENT for a missing struct or any
 * other size; a refusal leaves the current size unchanged. The staging
 * buffer stays `DEN_MSC_BLOCK_BYTES` either way.
 */
den_err den_msc_set_block_bytes(struct den_msc *msc, uint32_t block_bytes);

/*
 * Present or withdraw the medium, independently of the disk window. While
 * absent, INQUIRY (standard and EVPD), REQUEST SENSE and MODE SENSE(6)/(10)
 * still answer cleanly, while TEST UNIT READY, READ CAPACITY(10)/(16),
 * READ(10)/(16), WRITE(10)/(16), SYNCHRONIZE CACHE and VERIFY(10) return
 * CHECK CONDITION with NOT READY / MEDIUM NOT PRESENT (02/3A/00) — IN data
 * stages stall EP_IN (BOT Case 4) and OUT data stages are drained before
 * the CSW, so the pipe stays in phase. A NULL `msc` is ignored.
 */
void den_msc_set_media_present(struct den_msc *msc, bool present);

/*
 * Replace the exposed window: `base_sector_512` and `sector_count_512` in
 * 512-byte ATA sectors, exactly as `den_msc_init` validates them against
 * the LBA48 ceiling (`DEN_BLOCK_LBA48_LIMIT`, no overflow, end within the
 * ceiling). A zero count is accepted, so a bridge can bind the window
 * before the ATA side is up; while the effective logical block count is
 * zero, READ CAPACITY refuses NOT READY rather than wrapping. A refusal
 * leaves the current window unchanged.
 */
den_err den_msc_set_disk_window(struct den_msc *msc,
                                uint64_t base_sector_512,
                                uint64_t sector_count_512);

/* The serial string descriptor's text, up to 16 ASCII characters. */
den_err den_msc_set_serial(struct den_msc *msc, const char *serial);

/* Override the SCSI INQUIRY product field and USB product string descriptor
 * (for §8.6 Service Mode identity, e.g. "DenPod Service"). Pass NULL or "" to
 * restore the default ("Classic" / "DenPod Classic"). */
den_err den_msc_set_product(struct den_msc *msc, const char *product);

/* Enable or disable runtime write-unlock over vendor SCSI command 0xE0.
 * When `allow` is true, `msc->disk.write_512` must be non-NULL. `callback` is
 * optional; when non-NULL, returning false refuses the unlock. */
den_err den_msc_set_write_unlock(struct den_msc *msc, bool allow,
                                 bool (*on_write_unlock)(void *context,
                                                         bool unlock),
                                 void *context);

/* Update runtime read-only state directly (reflected immediately in
 * MODE SENSE write-protect bit, WRITE(10)/(16), and vendor status). */
void den_msc_set_read_only(struct den_msc *msc, bool read_only);

/* Record the refusal code reported by vendor SCSI status query 0x03. */
void den_msc_set_service_info(struct den_msc *msc, uint16_t refusal_code);

/* Current effective read-only state of the mounted LUN. */
bool den_msc_is_read_only(const struct den_msc *msc);

/*
 * One eight-byte SETUP packet from endpoint zero. Handles the standard device,
 * configuration, interface and endpoint requests, and the two Bulk-Only
 * Transport class requests (GET_MAX_LUN 0xFE, BULK_ONLY_RESET 0xFF).
 *
 * Returns DEN_OK when it answered or accepted the request, DEN_ERR_ARGUMENT
 * for a missing struct or packet, and DEN_ERR_UNSUPPORTED when it stalled the
 * pipe. The caller's control-transfer state machine still owns the status
 * stage for a request with a data stage; for a no-data request this function
 * calls `ep0_ack` itself.
 */
den_err den_msc_handle_setup(struct den_msc *msc, const uint8_t setup[8]);

/*
 * Move the Bulk-Only Transport forward. Call it from the yield loop (§12.12),
 * and again after every `den_msc_tx_done` / `den_msc_rx_done`.
 *
 * DEN_OK means a transfer was started, or the machine is waiting for a host
 * command. DEN_ERR_BUSY means a transfer is already in flight (or neither bulk
 * pipe would take the next one); call again later. DEN_ERR_STATE means a
 * malformed CBW stalled both pipes and only BULK_ONLY_RESET can recover, which
 * is the transport's own rule and not this module's invention.
 */
den_err den_msc_poll(struct den_msc *msc);

/* A bulk OUT transfer finished; `length` bytes were written into its buffer. */
void den_msc_rx_done(struct den_msc *msc, uint32_t length);

/* A bulk IN transfer finished; `length` bytes left the buffer. */
void den_msc_tx_done(struct den_msc *msc, uint32_t length);

/* True when no command is in flight and no bulk transfer is armed. */
bool den_msc_idle(const struct den_msc *msc);

/*
 * Abandon the command in flight and wait for a CBW again, preserving the
 * endpoint halt state: `halted_in`/`halted_out` are kept and
 * `bulk_stall(..., false)` is not called, so the endpoint data toggles are
 * preserved (USB MSC BOT §3.1) — the host clears a halt with
 * CLEAR_FEATURE(ENDPOINT_HALT) when its recovery procedure calls for it.
 * `ejected`, media presence, the logical block size and `read_only` are
 * likewise preserved. This is the BULK_ONLY_RESET (0xFF) path.
 */
void den_msc_bot_reset(struct den_msc *msc);

/*
 * Abandon the command in flight, clear both halts (calling
 * `bulk_stall(..., false)` on each endpoint) and wait for a CBW again.
 * This is the USB bus-reset / SET_CONFIGURATION path. It does not eject or
 * load the medium and does not change the configuration, but when write
 * unlock was enabled (`allow_write_unlock`) it restores `read_only`, so a
 * Service Mode unlock never leaks across a bus reset or re-enumeration.
 */
void den_msc_reset(struct den_msc *msc);

/*
 * Apple's Disk Mode does not show the raw disk: on a 6G/7G the MBR's first
 * partition is the shrouded firmware area, and the host sees the music volume
 * from the partition's end. This reads the MBR at LBA 0 and returns that
 * boundary in 512-byte sectors, or 0 when the disk is unshrouded, the MBR is
 * absent, or its end is not one of the known firmware sizes.
 *
 * The MBR's partition fields are in 4 KiB units on these devices, so the
 * returned value is `(start + count) << 3` and the same number `0x601F8` the
 * boot chain uses. A boundary this function does not recognise is refused
 * rather than guessed: the wrong base hides the music volume, and 0 at least
 * reads it.
 */
uint64_t den_msc_detect_shrouded_base(const struct den_msc_disk *disk);

#endif /* DEN_MSC_H */
