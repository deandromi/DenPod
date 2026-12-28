/* den_storage.h — the drive, its rail, and the two windows the firmware reads.
 *
 * §9.2 makes the disk a set of volumes, not a device: the music volume is an
 * HFS+ partition, §9.5's state partition is a second one, and neither is at an
 * address this image may guess. So the drive is identified once, the MBR at
 * LBA 0 is read once, and the two windows this program needs are taken from the
 * partition table it finds:
 *
 *   music   the HFS+ partition (type 0xAF) whose volume header (primary at
 *           +1024, or the alternate den_hfs_volume accepts) carries the HFS+
 *           signature. When the table carries no validating HFS+ entry the
 *           shroud boundary den_msc recognises is the fallback.
 *   state   an explicit non-music partition (type 0xDF) whose two bank headers
 *           §9.5's log accepts. A 0xDF entry that does not validate is not a
 *           state partition, and an absent entry is not a partition at all —
 *           this module never formats and never opens a window inside the music
 *           volume (§9.4).
 *
 * The MBR's start/count words are written in one unit per table, and two units
 * exist in the field: 512-byte sectors (what diskutil writes, README Step 2)
 * and 4 KiB blocks (what Apple's own 6G/7G tables and the QEMU runner's
 * fixture use). Neither is trusted on its face: den_storage_probe_mbr reads
 * the table both ways and exposes windows only from the reading that
 * validates — the state log opens, or the HFS+ signature answers — and from
 * neither when both readings validate differently, or neither validates.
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
 * (+12) LBA words. The unit of those words is not assumed: a table may be in
 * 512-byte sectors or in 4 KiB blocks, and den_storage_probe_mbr chooses by
 * validation (see its contract below). */
#define DEN_STORAGE_MBR_SECTOR 0u
#define DEN_STORAGE_MBR_ENTRIES 4u
#define DEN_STORAGE_MBR_BASE 446u
#define DEN_STORAGE_MBR_STRIDE 16u

/* The two partition types this image knows. 0xAF is HFS+; 0xDF is the
 * non-music partition the companion writes §9.5's log into. */
#define DEN_STORAGE_TYPE_HFS 0xAFu
#define DEN_STORAGE_TYPE_STATE 0xDFu

/* The yield the disk waits through: the same shape den_disk.h spells inline
 * for its windows (`void (*)(void *)`), named here because storage owns the
 * callback the caller (the audio DMA pump) hands in once, and every wait this
 * module makes — a read, a write, a flush, and the wake settle below — calls
 * it between polls so playback never stutters through a disk wait. */
typedef void (*den_disk_yield_fn)(void *context);

/* The rail settle on a wake that re-powers the ATA rail: ten slices of 1 ms
 * (about one audio DMA period each), the yield called between slices. The
 * slice count is the bound, so a frozen clock cannot hang the wake; the clock
 * is only asked to pace each slice when it is ticking. */
#define DEN_STORAGE_RAIL_SETTLE_CHUNKS 10u
#define DEN_STORAGE_RAIL_SETTLE_CHUNK_MS 1u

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
    /* Discovered state extent, reserved during updates even when the
     * final layout prevents binding a writable state window. */
    uint64_t state_base;
    uint64_t state_length;

    uint8_t have_music;
    uint8_t have_state;
    uint8_t open;    /* the drive is powered and the windows are valid */
    uint8_t powered; /* the ATA rail is this module's to remove */
    uint8_t ready;   /* IDENTIFY has answered; a flush is meaningful */

    /* Sleep state (den_storage_sleep/wake). Zeroed on open and on release;
     * the yield is (re)installed by den_storage_set_yield after open. */
    uint8_t disk_sleeping; /* STANDBY sent and the controller clock gated */
    uint8_t rail_cut;      /* the ATA rail was also removed by the PMU */
    uint32_t sleep_count;  /* completed sleeps since open */
    uint32_t wake_count;   /* completed wakes since open */
    den_disk_yield_fn yield_fn; /* called between polls and in the settle */
    void *yield_ctx;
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

/* Install the yield called between every disk poll this module makes and
 * through the rail settle in den_storage_wake. The caller passes its audio
 * DMA pump (Wave 4's den_playback_bridge_service_dma_only); NULL fn clears
 * it. Call after den_storage_open: open and release zero the pair. */
void den_storage_set_yield(den_storage *storage, den_disk_yield_fn fn,
                           void *ctx);

/* Flush the write cache, send STANDBY IMMEDIATE, gate the ATA controller
 * clock, and — when cut_rail is non-zero — remove the ATA rail through the
 * PMU. Idempotent while asleep. The partition windows stay recorded, so a
 * later wake needs no MBR re-read.
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL storage), DEN_ERR_STATE (not open, or
 * the standby/flush was refused), DEN_ERR_TIMEOUT (the ATA limit expired).
 * A rail cut the PMU refuses is returned as its error with the drive left
 * in the clock-gated standby state (rail_cut recorded as 0), from which
 * den_storage_wake still recovers. */
den_err den_storage_sleep(den_storage *storage, uint8_t cut_rail);

/* Undo den_storage_sleep: when the rail was cut, power it and let it settle
 * in small slices with the yield called between them, re-arm the controller
 * (den_ata_6g_power_up — the same bring-up den_storage_open uses, and the
 * only way back through the gated clock) and, only for a cut rail,
 * re-identify. The recorded windows are preserved. A no-op when awake.
 *
 * Errors: DEN_ERR_ARGUMENT, DEN_ERR_STATE (not open, or IDENTIFY refused),
 * DEN_ERR_TIMEOUT. A failed wake leaves the drive asleep so it can retry. */
den_err den_storage_wake(den_storage *storage);

/* Read or write whole 512-byte sectors at an absolute drive sector, waking
 * the drive transparently first and yielding between ATA polls. Errors:
 * DEN_ERR_ARGUMENT (a NULL, a zero count, or a range past the drive),
 * DEN_ERR_STATE (not open/ready, or an ATA refusal), DEN_ERR_TIMEOUT. */
den_err den_storage_read(den_storage *storage, uint64_t sector,
                         uint32_t count, void *buffer);
den_err den_storage_write(den_storage *storage, uint64_t sector,
                          uint32_t count, const void *buffer);

/* The validators den_storage_probe_mbr decides with. Each answers 1 when the
 * candidate window, in bytes, is what it claims to be: the state validator
 * when §9.5's log opens there, the music validator when an HFS+ volume header
 * (signature and version, primary or alternate) answers there. A NULL
 * validator never validates — fail-closed for that kind, never blind trust. */
typedef struct den_storage_probe_io
{
    void *context;
    int (*state_valid)(void *context, uint64_t base_bytes,
                       uint64_t length_bytes);
    int (*music_valid)(void *context, uint64_t base_bytes,
                       uint64_t length_bytes);
} den_storage_probe_io;

/* Read the music and state windows out of an MBR sector, choosing the unit by
 * validation. The rule, stated once so a reader need not re-derive it:
 *
 *   - Two readings are tried: the words as 512-byte sectors, and the words as
 *     4 KiB blocks (<< DEN_MSC_BLOCK_SHIFT sectors).
 *   - An entry whose span passes the drive disqualifies that reading of the
 *     whole table (§9.2), including windows already validated above it.
 *   - A reading validates when at least one of its windows passes its
 *     validator: the first 0xAF entry whose HFS+ header answers, or the first
 *     0xDF entry whose state log opens. Unvalidated kinds are not exposed.
 *   - Exactly one reading validates: its windows are exposed. Both validate
 *     with identical windows (the readings coincide): they are exposed. Both
 *     validate differently, or neither validates: no windows are exposed.
 *     An ambiguous table stays fail-closed, as an absent one is.
 *
 * The drive's logical sector count and unit are the caller's ident.sectors
 * and ident.sector_bytes, already set; 512 and 4096 are converted explicitly
 * to the probe's 512-byte callback units and other units fail closed. Any
 * windows recorded by a previous probe are cleared first, so the result is a
 * function of this table alone. Returns 1 when at least one validated window
 * was exposed, 0 otherwise. The validators are the seam that makes this host
 * testable: production passes the ATA-backed checks, a suite passes fakes
 * over a sparse disk image. */
int den_storage_probe_mbr(den_storage *storage, const uint8_t *mbr,
                          const den_storage_probe_io *probe);

/* Read one 512-byte sector through a caller's seam (the production seam is
 * the ATA-backed storage_read_512; a suite's is its sparse disk). Returns 1
 * when `out512` was filled, 0 when the sector could not be read. */
typedef int (*den_storage_read_sector_fn)(void *context, uint64_t sector,
                                           uint8_t *out512);

/* Nested MBR: a protective-style outer table whose 0xAF entry points at a
 * sector that is itself an MBR (55 AA) rather than an HFS+ header. The
 * nested entries' words are relative to the outer entry's start, in the
 * same unit as each reading being tried. Past-the-drive outer or inner spans
 * disqualify that whole reading; differently validating readings expose no
 * window, exactly as in den_storage_probe_mbr. Returns 1 when a window was
 * exposed. */
int den_storage_probe_nested_mbr(den_storage *storage, const uint8_t *outer_mbr,
                                 const den_storage_probe_io *probe,
                                 den_storage_read_sector_fn read_sector,
                                 void *read_context);

/* GPT: when `outer_mbr` is present it must carry a protective 0xEE entry.
 * The header is at logical LBA 1 and MyLBA must name 1. IDENTIFY's
 * sector_bytes supplies the logical unit: 512 maps directly to the callback's
 * sectors; 4096 is converted explicitly (header sector 8, eight callback
 * sectors per logical LBA). Any other or unknown unit is refused rather than
 * guessed. Entry arrays and inclusive first/last partition LBAs are
 * overflow-checked in logical units before conversion. The production ATA
 * transport still refuses non-512 transfers; this conversion does not claim
 * native-4Kn device support. Returns 1 when a validated window was exposed. */
int den_storage_probe_gpt(den_storage *storage, const uint8_t *outer_mbr,
                          const den_storage_probe_io *probe,
                          den_storage_read_sector_fn read_sector,
                          void *read_context);

/* Raw HFS+ superfloppy: the volume header answers at sector 0 itself, so
 * the whole drive is the music window. Returns 1 when exposed. */
int den_storage_probe_raw_hfs(den_storage *storage,
                              const den_storage_probe_io *probe);

/* The two windows, in bytes, for a caller that wants one. False when the MBR
 * carried no partition of that kind. */
/* Check the final discovery result before publishing writable state. */
void den_storage_validate_windows(den_storage *storage);

int den_storage_music_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length);
int den_storage_state_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length);

typedef enum {
    DEN_PROMOTION_NONE,
    DEN_PROMOTION_BOOT,
    DEN_PROMOTION_UPDATE
} den_promotion;

/* §10.5's promotion, on a caller's sector seam: read the boot state, mark
 * `slot` good if it is trying (a no-op when it is already good), and write the
 * new state back. Optional promotion classifies a successful write.
 * This is the record layer's own contract reached through
 * den_bootstate_promote; nothing here re-implements it (§3.1.2).
 *
 * The refusals are mapped to §12.15's one vocabulary: DEN_REFUSE_NONE is
 * DEN_OK, ARGUMENT is DEN_ERR_ARGUMENT, TIMEOUT is DEN_ERR_TIMEOUT, and every
 * other refusal — a record that does not validate, a slot with no image — is
 * DEN_ERR_STATE. Errors: DEN_ERR_ARGUMENT, DEN_ERR_TIMEOUT, DEN_ERR_STATE. */
den_err den_storage_promote_io(const den_sector_io *io, uint32_t slot,
                               den_promotion *promotion);

/* §10.5's promotion for a boot whose handoff page names no slot: the state
 * itself says which slot is running, so read it and promote `active_slot`.
 *
 * The state's own guards stay the authority (den_bootstate_promote: a state
 * that never loaded is refused, and the slot must be the active one). The one
 * rule added here is what a promotion may move: TRYING becomes GOOD, GOOD is a
 * no-op, and FAILED or EMPTY is refused. The bootloader never launches either
 * of those, so a firmware that claims to be running from one is not describing
 * reality, and a failed image is not resurrected by the program it failed.
 *
 * Errors are the ones above; a state that did not load and a slot that may not
 * be promoted are both DEN_ERR_STATE. */
den_err den_storage_promote_active_io(const den_sector_io *io);

/* The record layer's sector seam on an open drive: the seam itself first
 * (the one downcast den_sector_io.h allows), then the drive under it and the
 * absolute sector the records were found at. The base is what turns the
 * record layer's partition-relative sector numbers into the drive's. */
typedef struct den_storage_record_io
{
    den_sector_io io;
    den_storage *storage;
    uint64_t base_sector;
} den_storage_record_io;

/* Locate §9.6's boot records on an open drive the way the bootloader does
 * (base 0, the MBR's partition starts and ends, the known Apple 6G/7G
 * shrouded boundaries, each with its ±8-sector 4 KiB neighbours) and fill
 * `out` with the sector seam over them, reporting the base in
 * `records_base_out` when it is not NULL. One locate, one implementation:
 * promotion and the on-device updater share it (§3.1.2).
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL storage or out), DEN_ERR_STATE (the
 * drive is not open/ready, or the records are not found). */
den_err den_storage_open_records(den_storage *storage,
                                 den_storage_record_io *out,
                                 uint64_t *records_base_out);

/* Flush the drive's cache to the medium and poll to completion. Errors:
 * DEN_ERR_ARGUMENT (a NULL storage), DEN_ERR_TIMEOUT (the ATA command or
 * the port timed out), DEN_ERR_STATE (the drive is closed/not ready, or
 * another ATA failure). */
den_err den_storage_flush_media(den_storage *storage);

/* The same on an open drive: locate §9.6's boot records the way the bootloader
 * does (base 0, the MBR's partition starts and ends, the known Apple 6G/7G
 * shrouded boundaries, each with its ±8-sector 4 KiB neighbours), promote the
 * slot, and flush the drive's cache so the promotion is on the medium.
 * Optional confirmed reports only a new update after a successful flush.
 *
 * This is the firmware's half of §10.5: the image being tested says it works,
 * and only then is the slot it came from marked good. Errors: DEN_ERR_STATE
 * when the drive is not open or the records are not found, and the mapping
 * above for the promotion itself. */
den_err den_storage_promote_slot(den_storage *storage, uint32_t slot,
                                 uint8_t *confirmed);

/* The fallback above, on an open drive: locate the records, promote the active
 * slot, and flush on success. The same errors as den_storage_promote_slot. */
den_err den_storage_promote_active(den_storage *storage);

#endif /* DEN_STORAGE_H_INCLUDED */
