/* den_boot_disk.h — the one disk the boot chain reads, and the sectors it hands up.
 *
 * §12.2 forbids a layer skipping a layer: `den_boot_flow` and the record layer
 * ask for sectors and must not know what answered. `den_sector_io` is that seam,
 * and this module is its body — the ATA protocol stays in
 * `shared/services/storage/den_ata.c`, and this file only binds the protocol to
 * the 6G's controller and to the boot chain's blocking read.
 *
 * The device half is guarded by DEN_BOOT_HOST: `den_boot_disk_open()` powers the
 * ATA block and names its registers, which a host suite cannot and must not do.
 * The host suite calls `den_boot_disk_bind()` with a port it can answer, which
 * is the same code path the image runs after power-up — the difference is one
 * function that only a device can execute.
 *
 * The controller's 16-bit PIO port is *not* behind that guard. It is the same
 * machine on a device and in a suite because the registers are behind
 * `den_boot_mmio`, two functions the image points at `den_hw_read32` and
 * `den_hw_write32` and a suite points at a model of the `ATA_PIO_*` file. That
 * is the READY handshake, the ARM/DATA latch and the byte-splitting of a word:
 * exactly the half of this module §14.5 calls `tested`, with the power sequence
 * and the addresses left as the half only a device can `run`.
 */
#ifndef DEN_BOOT_DISK_H
#define DEN_BOOT_DISK_H

#include <stdint.h>

#include "den_ata.h"
#include "den_err.h"
#include "den_sector_io.h"

/* The controller's register file as two functions and a context. `read32` is one
 * load, `write32` one store, and every `ATA_PIO_*` access in this module goes
 * through them — including the CBR "delay" reads, which on this controller are
 * bus accesses the handshake must arm. */
typedef struct den_boot_mmio
{
    uint32_t (*read32)(void *context, uint32_t address);
    void (*write32)(void *context, uint32_t address, uint32_t value);
    void *context;
} den_boot_mmio;

typedef struct den_boot_disk
{
    den_sector_io io;           /* first member: see den_sector_io.h */
    struct den_ata ata;
    struct den_ata_ident ident;
    uint8_t ready;

    /* The controller's PIO port is 16 bits wide and the record layer reads
     * bytes, so one word is held across two calls (§13.7's one downcast is the
     * `self` above; this is its state). */
    uint16_t word;
    uint8_t half;

    /* Set by the device port when either READY handshake reached
     * DEN_ATA_PORT_SPIN_LIMIT. The protocol above cannot see the controller's
     * READY register, so the adapter checks this after each call and refuses
     * with a timeout instead of handing up a word the controller never armed. */
    uint8_t port_timeout;

    /* Physical 512-byte sector where the boot-record partition begins. Zero on
     * an unshrouded disk; set by den_boot_disk_locate_records() when Apple's
     * Disk Mode hid a leading shrouded firmware partition so the records landed
     * after it. Every sector read and write through `io` is translated by this
     * base so den_records, den_verify and the loader stay partition-relative. */
    uint64_t base_sector;

    /* Where the controller's registers are. `den_boot_disk_open()` binds it to
     * den_hw_read32/den_hw_write32 before the first access; a host suite binds
     * its own model and drives the same port functions. `bind()` leaves it
     * alone, because the image's port is bound before the bind. */
    den_boot_mmio mmio;
} den_boot_disk;

/* Bind an ATA port and identify the drive. Used by the image after power-up and
 * by the host suite with a model, so the path under test is the path that runs.
 *
 * Returns DEN_ERR_ARGUMENT for a missing port or clock, DEN_ERR_TIMEOUT when
 * §10.9's ~2 s expired, DEN_ERR_UNSUPPORTED for a 4Kn drive, or DEN_ERR_STATE
 * when no drive answered. */
den_err den_boot_disk_bind(den_boot_disk *disk, struct den_ata_port port,
                           den_ata_clock clock, void *clock_context);

/* Locate a valid DENPBOOT header (magic, version, capacity and CRC-32C) and
 * record the partition's physical base in `disk->base_sector`. Checks base 0
 * first, then partition starts/ends from the physical MBR at LBA 0 (in both
 * 512-byte and 4 KiB units, ±1 4 KiB block), then the 6G/7G shrouded firmware
 * partition offsets. Returns 1 when found; restores base_sector to 0 and
 * returns 0 when no candidate holds a valid header. */
uint8_t den_boot_disk_locate_records(den_boot_disk *disk);

/* Raw physical 512-byte disk access bypassing base_sector (for whole-disk
 * Service Mode and MBR inspection). */
den_refusal den_boot_disk_raw_read(den_boot_disk *disk, uint64_t lba,
                                   uint32_t count, uint8_t *into);
/* void*-context adapter for diagnostic callbacks; still bypasses base_sector. */
den_refusal den_boot_disk_raw_read_context(void *context, uint64_t lba,
                                           uint32_t count, uint8_t *into);
den_refusal den_boot_disk_raw_write(den_boot_disk *disk, uint64_t lba,
                                    uint32_t count, const uint8_t *from);
den_refusal den_boot_disk_flush(den_boot_disk *disk);

#ifndef DEN_BOOT_HOST
/* Power the ATA block as the donor's ata_power_up() does, then bind the
 * controller's own port and identify the drive. `clock` must return
 * milliseconds (§10.9's limits are in ms). */
den_err den_boot_disk_open(den_boot_disk *disk, den_ata_clock clock,
                           void *clock_context);
#endif

/* The controller's PIO port, as `struct den_ata_port`: one 16-bit data register
 * the protocol reads and writes a byte at a time, and the task file behind the
 * same handshake. A caller supplies `den_boot_disk` as the port context.
 *
 * These are public because they are the code the host suite drives over its own
 * register file (§14.5): the byte split, the handshake and the timeout flag are
 * the same instructions on both sides of the mmio seam. */
uint8_t den_boot_disk_in8(void *context, enum den_ata_reg reg);
void den_boot_disk_out8(void *context, enum den_ata_reg reg, uint8_t value);

/* The donor's 400 ns "settle": a CBR read of the device-control register, which
 * is a bus access on this controller rather than a delay loop. */
void den_boot_disk_settle(void *context);

/* The board's CE-ATA strap, 1 when the drive is a CE-ATA part and 0 when it is
 * an ATA drive: PDAT(11) bit 1, as the donor reads it (`storage_ata-6g.c:1207`).
 * The image draws it on the refusal screen; a host build answers 0. */
uint8_t den_boot_disk_ceata_strap(void);

#endif /* DEN_BOOT_DISK_H */
