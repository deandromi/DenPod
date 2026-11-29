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
 */
#ifndef DEN_BOOT_DISK_H
#define DEN_BOOT_DISK_H

#include <stdint.h>

#include "den_ata.h"
#include "den_err.h"
#include "den_sector_io.h"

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
} den_boot_disk;

/* Bind an ATA port and identify the drive. Used by the image after power-up and
 * by the host suite with a model, so the path under test is the path that runs.
 *
 * Returns DEN_ERR_ARGUMENT for a missing port or clock, DEN_ERR_TIMEOUT when
 * §10.9's ~2 s expired, DEN_ERR_UNSUPPORTED for a 4Kn drive, or DEN_ERR_STATE
 * when no drive answered. */
den_err den_boot_disk_bind(den_boot_disk *disk, struct den_ata_port port,
                           den_ata_clock clock, void *clock_context);

#ifndef DEN_BOOT_HOST
/* Power the ATA block as the donor's ata_power_up() does, then bind the
 * controller's own port and identify the drive. `clock` must return
 * milliseconds (§10.9's limits are in ms). */
den_err den_boot_disk_open(den_boot_disk *disk, den_ata_clock clock,
                           void *clock_context);
#endif

/* The board's CE-ATA strap, 1 when the drive is a CE-ATA part and 0 when it is
 * an ATA drive: PDAT(11) bit 1, as the donor reads it (`storage_ata-6g.c:1207`).
 * The image draws it on the refusal screen; a host build answers 0. */
uint8_t den_boot_disk_ceata_strap(void);

#endif /* DEN_BOOT_DISK_H */
