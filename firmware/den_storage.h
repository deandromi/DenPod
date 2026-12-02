/* den_storage.h — the drive, its rail, and the two windows the firmware reads.
 *
 * §9.2 makes the disk a set of volumes, not a device: the music volume is an
 * HFS+ partition, §9.5's state partition is a second one, and neither is at an
 * address this image may guess. So the drive is identified once, the MBR at
 * LBA 0 is read once, and the two windows this program needs are taken from the
 * partition table it finds:
 *
 *   music   the HFS+ partition (type 0xAF), start and count in the MBR's
 *           4 KiB units shifted to 512-byte sectors. When the table carries no
 *           HFS+ entry the shroud boundary den_msc recognises is the fallback.
 *   state   an explicit non-music partition (type 0xDF) whose two bank headers
 *           §9.5's log accepts. A 0xDF entry that does not validate is not a
 *           state partition, and an absent entry is not a partition at all —
 *           this module never formats and never opens a window inside the music
 *           volume (§9.4).
 *
 * The ATA rail has one owner at a time. The USB bridge powers the same drive
 * when a cable appears, so the program releases this window before it lets the
 * bridge connect and reopens it when the cable leaves. That is the whole reason
 * release/reopen exist as a pair rather than as a close.
 *
 * No heap, no second thread: the struct is the caller's (main.c's .bss) and the
 * MBR/identify buffers are locals on the stack. Every wait is the drive's own
 * budget — ten seconds for the one-time connect (§10.9's two seconds would
 * refuse a spun-down 6G; den_usb_bridge.h states the same trade) and §10.9's
 * two seconds for an ordinary read once it is up.
 */
#ifndef DEN_STORAGE_H_INCLUDED
#define DEN_STORAGE_H_INCLUDED

#include <stdint.h>

#include "den_ata.h"
#include "den_ata_6g.h"
#include "den_err.h"
#include "den_pmu.h"
#include "den_sector_io.h"

/* The one-time connect's budget, shared with the USB bridge's reason: a 6G that
 * has been idle spins down and IDENTIFY takes longer than §10.9's answer time. */
#define DEN_STORAGE_CONNECT_MS 10000u

/* The MBR's partition entries: four, sixteen bytes each, at offset 446. The
 * fields this module reads are the type byte (+4) and the start (+8) and count
 * (+12) LBA words. On these devices the words are in 4 KiB units, which is why
 * every sector number here is shifted by three. */
#define DEN_STORAGE_MBR_SECTOR 0u
#define DEN_STORAGE_MBR_ENTRIES 4u
#define DEN_STORAGE_MBR_BASE 446u
#define DEN_STORAGE_MBR_STRIDE 16u

/* The two partition types this image knows. 0xAF is HFS+; 0xDF is the
 * non-music partition the companion writes §9.5's log into. */
#define DEN_STORAGE_TYPE_HFS 0xAFu
#define DEN_STORAGE_TYPE_STATE 0xDFu

typedef struct den_storage
{
    den_pmu *pmu;
    uint32_t (*clock_ms)(void *);
    void *clock_ctx;

    den_ata_6g ata_dev;
    struct den_ata ata;
    struct den_ata_ident ident;

    uint64_t music_base;   /* first byte of the music volume */
    uint64_t music_length; /* bytes in the music volume */
    uint64_t state_base;   /* first byte of §9.5's partition */
    uint64_t state_length; /* bytes in the state partition */

    uint8_t have_music;
    uint8_t have_state;
    uint8_t open;    /* the drive is powered and the windows are valid */
    uint8_t powered; /* the ATA rail is this module's to remove */
    uint8_t ready;   /* IDENTIFY has answered; a flush is meaningful */
} den_storage;

/* Power the rail, bring the controller up, identify the drive and read the MBR.
 * A refusal leaves the rail off and the struct closed. A drive with no MBR is
 * still open with no windows: the caller boots on and §9's volumes are simply
 * not there.
 *
 * Errors: DEN_ERR_ARGUMENT, whatever the rail or the controller returned, and
 * DEN_ERR_TIMEOUT when the connect budget expired (§10.9: reaching a limit is a
 * refusal, not a longer wait). */
den_err den_storage_open(den_storage *storage, den_pmu *pmu,
                         uint32_t (*clock_ms)(void *), void *clock_ctx);

/* Flush what can be flushed and remove the ATA rail. Idempotent. The windows
 * stay recorded — release is about the hardware, not about forgetting where the
 * partitions are. */
void den_storage_release(den_storage *storage);

/* Power the rail and identify again. The MBR is re-read because a companion may
 * have changed the table while the cable was attached. An already-open storage
 * is left alone. */
den_err den_storage_reopen(den_storage *storage);

/* The two windows, in bytes, for a caller that wants one. False when the MBR
 * carried no partition of that kind. */
int den_storage_music_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length);
int den_storage_state_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length);

/* §10.5's promotion, on a caller's sector seam: read the boot state, mark
 * `slot` good if it is trying (a no-op when it is already good), and write the
 * new state back. This is the record layer's own contract reached through
 * den_bootstate_promote; nothing here re-implements it (§3.1.2).
 *
 * The refusals are mapped to §12.15's one vocabulary: DEN_REFUSE_NONE is
 * DEN_OK, ARGUMENT is DEN_ERR_ARGUMENT, TIMEOUT is DEN_ERR_TIMEOUT, and every
 * other refusal — a record that does not validate, a slot with no image — is
 * DEN_ERR_STATE. Errors: DEN_ERR_ARGUMENT, DEN_ERR_TIMEOUT, DEN_ERR_STATE. */
den_err den_storage_promote_io(const den_sector_io *io, uint32_t slot);

/* The same on an open drive: locate §9.6's boot records the way the bootloader
 * does (base 0, the MBR's partition starts and ends, the known Apple 6G/7G
 * shrouded boundaries, each with its ±8-sector 4 KiB neighbours), promote the
 * slot, and flush the drive's cache so the promotion is on the medium.
 *
 * This is the firmware's half of §10.5: the image being tested says it works,
 * and only then is the slot it came from marked good. Errors: DEN_ERR_STATE
 * when the drive is not open or the records are not found, and the mapping
 * above for the promotion itself. */
den_err den_storage_promote_slot(den_storage *storage, uint32_t slot);

#endif /* DEN_STORAGE_H_INCLUDED */
