/* den_storage.c — see den_storage.h.
 *
 * One order, and it is the connector's again: rail, controller, identity, MBR.
 * The teardown is the rail last, after a flush, so a powered-down drive is not
 * left holding a write it never wrote.
 *
 * The MBR parser is deliberately the smallest thing that can be right: type,
 * start, count, and a check that the span fits the drive. It never invents a
 * window that the table does not contain, and no partition is believed on its
 * type byte alone — the state partition only after §9.5's own log accepts its
 * headers, the music partition only after an HFS+ volume header answers at
 * its base. That validation is also what settles the unit of the table's
 * words (512-byte sectors on a diskutil-made disk, 4 KiB blocks on Apple's):
 * den_storage_probe_mbr's contract in the header states the rule.
 */
#include "den_storage.h"

#include <stddef.h>

#include "den_block.h"
#include "den_board_6g.h"
#include "den_bootstate.h"
#include "den_disk.h"
#include "den_hfs_volume.h"
#include "den_msc.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_state_log.h"

/* The task file as bytes; the 6G HAL owns the 16-bit latch and the READY
 * handshake, exactly as den_usb_bridge's adapter does. */
static uint8_t storage_port_in8(void *context, enum den_ata_reg reg)
{
    return den_ata_6g_in8(context, (uint8_t)reg);
}

static void storage_port_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    den_ata_6g_out8(context, (uint8_t)reg, value);
}

static void storage_port_settle(void *context)
{
    den_ata_6g_settle(context);
}

/* --- sleep, wake and the yield --------------------------------------------
 *
 * One order on the way down: flush (so the medium holds everything the cache
 * did), STANDBY IMMEDIATE (the drive parks itself), the controller clock
 * gate (den_ata_6g_shutdown), then optionally the rail. The way back up is
 * the rail first with a yielded settle, then the controller bring-up
 * den_storage_open itself uses — den_ata_6g_power_up, which is also what
 * re-opens the clock gate — and, only when the rail was cut, an IDENTIFY.
 * The windows recorded at open are the partition map's facts and survive
 * both directions; nothing here re-reads the MBR.
 */

static void storage_yield(den_storage *s)
{
    if ((s != NULL) && (s->yield_fn != NULL))
        s->yield_fn(s->yield_ctx);
}

void den_storage_set_yield(den_storage *s, den_disk_yield_fn fn, void *ctx)
{
    if (s == NULL)
        return;
    s->yield_fn = fn;
    s->yield_ctx = ctx;
}

/* The ATA power calls take microseconds; this module's clock is the
 * millisecond one den_storage_open was handed. The conversion is one
 * multiply, and a missing clock records zero rather than inventing a time. */
static uint64_t storage_now_us(const den_storage *s)
{
    if ((s == NULL) || (s->clock_ms == NULL))
        return 0u;
    return (uint64_t)s->clock_ms(s->clock_ctx) * 1000u;
}

/* The rail settle, in slices: yield first (audio gets its slice), then pace
 * the slice out on the millisecond clock when one is ticking. The spin bound
 * is the count form of the settle — a clock that never advances ends the
 * slice by bound, never by hanging the wake. No divide: the slice length is
 * the constant DEN_STORAGE_RAIL_SETTLE_CHUNK_MS, waited out by subtraction. */
static void storage_rail_settle(den_storage *s)
{
    uint32_t chunk;

    for (chunk = 0u; chunk < DEN_STORAGE_RAIL_SETTLE_CHUNKS; ++chunk)
    {
        uint32_t spins;

        storage_yield(s);
        if (s->clock_ms == NULL)
            continue;
        {
            uint32_t start = s->clock_ms(s->clock_ctx);

            for (spins = 0u; spins < 1000000u; ++spins)
            {
                if ((uint32_t)(s->clock_ms(s->clock_ctx) - start)
                    >= DEN_STORAGE_RAIL_SETTLE_CHUNK_MS)
                    break;
            }
        }
    }
}

/* Poll one ATA request to completion, yielding between BUSY slices — the
 * same wait den_ata_read performs without a yield, with one here instead. */
static den_ata_status storage_poll_wait(den_storage *s,
                                        struct den_ata_request *request)
{
    den_ata_status status;

    for (;;)
    {
        status = den_ata_poll(request, &s->ata);
        if (status != DEN_ATA_BUSY)
            return status;
        storage_yield(s);
    }
}

static den_err storage_ata_error(den_ata_status status)
{
    if (status == DEN_ATA_OK)
        return DEN_OK;
    if (status == DEN_ATA_TIMEOUT)
        return DEN_ERR_TIMEOUT;
    if (status == DEN_ATA_PARAM)
        return DEN_ERR_ARGUMENT;
    return DEN_ERR_STATE;
}

den_err den_storage_sleep(den_storage *s, uint8_t cut_rail)
{
    den_err err;

    if (s == NULL)
        return DEN_ERR_ARGUMENT;
    if (s->open == 0u)
        return DEN_ERR_STATE;
    if (s->disk_sleeping != 0u)
        return DEN_OK;

    /* A flush is only meaningful once IDENTIFY has answered; an unready
     * drive has no cache worth the medium's time. A flush that refuses
     * aborts the sleep: parking over an unflushed cache is the write the
     * teardown order exists to keep off the medium. */
    if (s->ready != 0u)
    {
        err = den_storage_flush_media(s);
        if (err != DEN_OK)
            return err;
    }

    err = den_ata_begin_standby(&s->ata, storage_now_us(s));
    if (err != DEN_OK)
        return err;

    den_ata_6g_shutdown();
    s->disk_sleeping = 1u;
    s->rail_cut = 0u;
    ++s->sleep_count;

    if (cut_rail != 0u)
    {
        err = den_board_6g_ata_power(s->pmu, 0u);
        if (err != DEN_OK)
            /* Standby and the gated clock are already in place, and a wake
             * through those alone is well-defined, so the recorded state
             * stays truthful and the PMU's refusal reaches the caller. */
            return err;
        s->rail_cut = 1u;
    }
    return DEN_OK;
}

den_err den_storage_wake(den_storage *s)
{
    den_err err;
    den_ata_status status;
    uint8_t was_rail_cut;

    if (s == NULL)
        return DEN_ERR_ARGUMENT;
    if (s->open == 0u)
        return DEN_ERR_STATE;
    if (s->disk_sleeping == 0u)
        return DEN_OK;

    was_rail_cut = s->rail_cut;
    if (was_rail_cut != 0u)
    {
        err = den_board_6g_ata_power(s->pmu, 1u);
        if (err != DEN_OK)
            return err; /* still asleep, rail still recorded as cut */
        s->powered = 1u;
        storage_rail_settle(s);
    }

    /* The controller bring-up den_storage_open uses: pin mux, clock gate
     * re-opened, resets, PIO timing, ARM wait. It runs for every wake
     * because sleep gated the clock whether or not the rail went with it. */
    err = den_ata_6g_power_up(&s->ata_dev, s->clock_ms, s->clock_ctx);
    if (err != DEN_OK)
        return err; /* still asleep; a retry re-powers the rail, idempotently */

    if (was_rail_cut != 0u)
    {
        /* A drive that lost its rail is a drive that does not remember
         * being identified; a merely stood-by drive does. The windows in
         * this struct are deliberately not re-probed: they are facts of
         * the partition table, and IDENTIFY does not change them. */
        den_ata_6g_latch_clear(&s->ata_dev);
        status = den_ata_identify(&s->ata, &s->ident);
        if (s->ata_dev.port_timeout != 0u)
            return DEN_ERR_TIMEOUT;
        if (status != DEN_ATA_OK)
            return storage_ata_error(status);
    }

    s->ata.sleeping = 0u;
    s->ready = 1u;
    s->disk_sleeping = 0u;
    s->rail_cut = 0u;
    ++s->wake_count;
    return DEN_OK;
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p)
{
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

/* IDENTIFY counts logical sectors and names their size. Every probe callback
 * below reads 512-byte sectors, so make the only two conversions explicit
 * rather than treating a logical LBA as a physical one. Unknown sizes fail
 * closed; the production ATA transport separately refuses non-512 transfers. */
static int storage_drive_sectors_512(const den_storage *s, uint64_t *out)
{
    uint64_t factor;

    if ((s == NULL) || (out == NULL))
        return 0;
    if (s->ident.sector_bytes == DEN_BLOCK_SECTOR_BYTES)
        factor = 1u;
    else if (s->ident.sector_bytes
             == (DEN_BLOCK_SECTOR_BYTES << DEN_MSC_BLOCK_SHIFT))
        factor = 1u << DEN_MSC_BLOCK_SHIFT;
    else
        return 0;
    if ((uint64_t)s->ident.sectors > (UINT64_MAX / factor))
        return 0;
    *out = (uint64_t)s->ident.sectors * factor;
    return 1;
}

static bool storage_read_512(void *context, uint64_t sector, uint32_t count,
                             void *buffer)
{
    den_storage *s = (den_storage *)context;
    struct den_ata_request request;
    den_ata_status status;

    if ((s == NULL) || (buffer == NULL) || (count == 0u))
        return false;
    /* The probe seam is also a sector I/O path over this drive: a sleeping
     * drive wakes transparently here, exactly as it does on the record seam
     * and the public read/write below. During open this is never asleep. */
    if ((s->disk_sleeping != 0u) && (den_storage_wake(s) != DEN_OK))
        return false;
    den_ata_6g_latch_clear(&s->ata_dev);
    status = den_ata_begin(&request, &s->ata, &s->ident, (den_lba_t)sector,
                           count, buffer);
    if (status != DEN_ATA_OK)
        return false;
    status = storage_poll_wait(s, &request);
    if (status != DEN_ATA_OK)
        return false;
    return (s->ata_dev.port_timeout == 0u) ? true : false;
}

den_err den_storage_read(den_storage *s, uint64_t sector, uint32_t count,
                         void *buffer)
{
    struct den_ata_request request;
    den_ata_status status;
    den_err err;

    if ((s == NULL) || (buffer == NULL) || (count == 0u))
        return DEN_ERR_ARGUMENT;
    if ((s->open == 0u) || (s->ready == 0u))
        return DEN_ERR_STATE;
    if (!den_block_range_within((den_lba_t)sector, count, s->ident.sectors))
        return DEN_ERR_ARGUMENT;
    err = den_storage_wake(s);
    if (err != DEN_OK)
        return err;
    den_ata_6g_latch_clear(&s->ata_dev);
    status = den_ata_begin(&request, &s->ata, &s->ident, (den_lba_t)sector,
                           count, buffer);
    if (status != DEN_ATA_OK)
        return (status == DEN_ATA_TIMEOUT) || (s->ata_dev.port_timeout != 0u)
                   ? DEN_ERR_TIMEOUT
                   : storage_ata_error(status);
    status = storage_poll_wait(s, &request);
    if ((status != DEN_ATA_OK) || (s->ata_dev.port_timeout != 0u))
        return (status == DEN_ATA_TIMEOUT)
                   ? DEN_ERR_TIMEOUT
                   : storage_ata_error(status);
    return DEN_OK;
}

den_err den_storage_write(den_storage *s, uint64_t sector, uint32_t count,
                          const void *buffer)
{
    struct den_ata_request request;
    den_ata_status status;
    den_err err;

    if ((s == NULL) || (buffer == NULL) || (count == 0u))
        return DEN_ERR_ARGUMENT;
    if ((s->open == 0u) || (s->ready == 0u))
        return DEN_ERR_STATE;
    if (!den_block_range_within((den_lba_t)sector, count, s->ident.sectors))
        return DEN_ERR_ARGUMENT;
    err = den_storage_wake(s);
    if (err != DEN_OK)
        return err;
    den_ata_6g_latch_clear(&s->ata_dev);
    status = den_ata_begin_write(&request, &s->ata, &s->ident,
                                 (den_lba_t)sector, count, buffer);
    if (status != DEN_ATA_OK)
        return (status == DEN_ATA_TIMEOUT) || (s->ata_dev.port_timeout != 0u)
                   ? DEN_ERR_TIMEOUT
                   : storage_ata_error(status);
    status = storage_poll_wait(s, &request);
    if ((status != DEN_ATA_OK) || (s->ata_dev.port_timeout != 0u))
        return (status == DEN_ATA_TIMEOUT)
                   ? DEN_ERR_TIMEOUT
                   : storage_ata_error(status);
    return DEN_OK;
}

/* One reading of an entry's words: `shift` is DEN_MSC_BLOCK_SHIFT for the
 * 4 KiB-block reading and 0 for the 512-byte-sector reading. The shift is the
 * caller's choice to test, never this reader's assumption. */
static uint64_t storage_partition_start(const uint8_t *entry, uint32_t shift)
{
    return ((uint64_t)get_le32(&entry[8]) << shift);
}

static uint64_t storage_partition_count(const uint8_t *entry, uint32_t shift)
{
    return ((uint64_t)get_le32(&entry[12]) << shift);
}

/* §9.5's partition is the 64 MB window the log promises, not whatever the
 * partition table happens to be larger than. A shorter partition cannot hold
 * the two banks and is not accepted. */
static int storage_state_valid(den_storage *s, uint64_t base, uint64_t length)
{
    struct den_disk_state window;
    struct den_state_log log;
    union den_state_index_slot slots[16];

    if (length < (uint64_t)DEN_STATE_PARTITION_BYTES)
        return 0;
    if ((s->disk_sleeping != 0u) && (den_storage_wake(s) != DEN_OK))
        return 0;
    /* The window's yield is this storage's: the one place a den_disk window
     * is opened over the drive, so the pump the caller installed is the pump
     * den_disk_read/den_disk_write wait through. */
    if (den_disk_open_state(&window, &s->ata, &s->ident, base,
                            (den_offset_t)DEN_STATE_PARTITION_BYTES,
                            s->yield_fn, s->yield_ctx)
        != 0)
        return 0;
    /* Open, never format: a partition whose headers do not validate is not a
     * state partition this image may write (§9.4). */
    return den_state_log_open(&log, &window.media, slots, 16u) == DEN_STATE_OK;
}

/* The HFS+ volume header's signature and version, big-endian at the header's
 * first four bytes: 'H+' (0x482B) and version 4, the pair den_hfs_volume's
 * parse_header requires of the primary and of the alternate. The constants
 * live in that module's .c; these are the format's bytes, written as the
 * reader writes them. */
#define DEN_STORAGE_HFS_SIG_0 0x48u /* 'H' */
#define DEN_STORAGE_HFS_SIG_1 0x2Bu /* '+' */
#define DEN_STORAGE_HFS_VERSION 4u

static int storage_hfs_header_answers(den_storage *s, uint64_t sector)
{
    uint8_t header[DEN_BLOCK_SECTOR_BYTES];

    if (storage_read_512(s, sector, 1u, header) == 0)
        return 0;
    return (header[0] == DEN_STORAGE_HFS_SIG_0)
        && (header[1] == DEN_STORAGE_HFS_SIG_1) && (header[2] == 0u)
        && (header[3] == DEN_STORAGE_HFS_VERSION);
}

/* A music candidate validates when an HFS+ header answers where
 * den_hfs_volume would look for one: the primary at +1024
 * (DEN_HFS_VOLUME_HEADER_OFFSET), or the alternate 1024 bytes from the
 * candidate's end. A sector that does not answer is a refusal, not a guess:
 * the wrong reading of a table lands on plain file data or on zeros, and
 * neither carries the signature. */
static int storage_music_valid(den_storage *s, uint64_t base_bytes,
                               uint64_t length_bytes)
{
    uint64_t base_sector;

    if (length_bytes
        < (uint64_t)DEN_HFS_VOLUME_HEADER_OFFSET + DEN_BLOCK_SECTOR_BYTES)
        return 0;
    base_sector = base_bytes >> DEN_BLOCK_SECTOR_LOG2;
    if (storage_hfs_header_answers(
            s, base_sector
                    + (DEN_HFS_VOLUME_HEADER_OFFSET
                       >> DEN_BLOCK_SECTOR_LOG2))
        != 0)
        return 1;
    return storage_hfs_header_answers(
        s, base_sector
               + ((length_bytes - DEN_HFS_VOLUME_HEADER_OFFSET)
                  >> DEN_BLOCK_SECTOR_LOG2));
}

static int storage_state_valid_ctx(void *context, uint64_t base_bytes,
                                   uint64_t length_bytes)
{
    return storage_state_valid((den_storage *)context, base_bytes,
                               length_bytes);
}

static int storage_music_valid_ctx(void *context, uint64_t base_bytes,
                                   uint64_t length_bytes)
{
    return storage_music_valid((den_storage *)context, base_bytes,
                               length_bytes);
}

/* One reading of the table, evaluated without touching the storage struct:
 * the windows it would expose, and whether it validates at all. */
typedef struct storage_mbr_candidate
{
    uint64_t music_base;   /* bytes */
    uint64_t music_length; /* bytes */
    uint64_t state_base;   /* bytes */
    uint64_t state_length; /* bytes */
    uint8_t have_music;
    uint8_t have_state;
} storage_mbr_candidate;

static int storage_candidate_windows_equal(
    const storage_mbr_candidate *a, const storage_mbr_candidate *b)
{
    if (a->have_music != b->have_music)
        return 0;
    if ((a->have_music != 0u)
        && ((a->music_base != b->music_base)
            || (a->music_length != b->music_length)))
        return 0;
    if (a->have_state != b->have_state)
        return 0;
    if ((a->have_state != 0u)
        && ((a->state_base != b->state_base)
            || (a->state_length != b->state_length)))
        return 0;
    return 1;
}

static void storage_candidate_clear(storage_mbr_candidate *out)
{
    out->music_base = 0u;
    out->music_length = 0u;
    out->state_base = 0u;
    out->state_length = 0u;
    out->have_music = 0u;
    out->have_state = 0u;
}

/* Evaluate one reading (`shift` sectors per word) of the table. Returns 1
 * when the reading is admissible and validates — the contract in
 * den_storage.h states both halves. The first entry of each kind that fits
 * and validates wins its window, in table order, as the blind parser's first
 * fitting entry did; a kind whose entries all fail validation exposes
 * nothing. Any span past the drive disqualifies the whole reading (§9.2). */
static int storage_evaluate_candidate(den_storage *s, const uint8_t *mbr,
                                      uint32_t shift,
                                      const den_storage_probe_io *probe,
                                      storage_mbr_candidate *out)
{
    uint64_t drive_sectors;
    uint32_t i;

    storage_candidate_clear(out);
    if (storage_drive_sectors_512(s, &drive_sectors) == 0)
        return 0;

    for (i = 0u; i < DEN_STORAGE_MBR_ENTRIES; ++i)
    {
        const uint8_t *entry = &mbr[DEN_STORAGE_MBR_BASE
                                    + (i * DEN_STORAGE_MBR_STRIDE)];
        uint8_t type = entry[4];
        uint64_t start = storage_partition_start(entry, shift);
        uint64_t count = storage_partition_count(entry, shift);
        uint64_t end = start + count;

        if (count == 0u)
            continue;
        /* §9.2: one past-the-drive entry disqualifies this reading of the
         * whole table, including windows already validated above. */
        if ((end < start) || (end > drive_sectors))
        {
            storage_candidate_clear(out);
            return 0;
        }

        if ((type == DEN_STORAGE_TYPE_HFS) && (out->have_music == 0u)
            && (probe->music_valid != NULL))
        {
            uint64_t base = start << DEN_BLOCK_SECTOR_LOG2;
            uint64_t length = count << DEN_BLOCK_SECTOR_LOG2;

            if (probe->music_valid(probe->context, base, length) != 0)
            {
                out->music_base = base;
                out->music_length = length;
                out->have_music = 1u;
            }
        }
        else if ((type == DEN_STORAGE_TYPE_STATE) && (out->have_state == 0u)
                 && (probe->state_valid != NULL))
        {
            uint64_t base = start << DEN_BLOCK_SECTOR_LOG2;
            uint64_t length = count << DEN_BLOCK_SECTOR_LOG2;

            if (probe->state_valid(probe->context, base, length) != 0)
            {
                out->state_base = base;
                out->state_length = (uint64_t)DEN_STATE_PARTITION_BYTES;
                out->have_state = 1u;
            }
        }
    }

    return ((out->have_music != 0u) || (out->have_state != 0u));
}

int den_storage_probe_mbr(den_storage *storage, const uint8_t *mbr,
                          const den_storage_probe_io *probe)
{
    storage_mbr_candidate block_reading;
    storage_mbr_candidate sector_reading;
    const storage_mbr_candidate *chosen;
    int block_valid;
    int sector_valid;

    if ((storage == NULL) || (mbr == NULL) || (probe == NULL))
        return 0;

    storage->music_base = 0u;
    storage->music_length = 0u;
    storage->state_base = 0u;
    storage->state_length = 0u;
    storage->have_music = 0u;
    storage->have_state = 0u;

    /* Both readings are always evaluated: choosing the legacy one first
     * without asking the other would silently accept a table that validates
     * under both, which is the ambiguous case the contract refuses. The
     * validators only read, so asking both costs seeks, never writes. */
    block_valid = storage_evaluate_candidate(storage, mbr,
                                             DEN_MSC_BLOCK_SHIFT, probe,
                                             &block_reading);
    sector_valid = storage_evaluate_candidate(storage, mbr, 0u, probe,
                                              &sector_reading);

    if ((block_valid != 0) && (sector_valid == 0))
        chosen = &block_reading;
    else if ((sector_valid != 0) && (block_valid == 0))
        chosen = &sector_reading;
    else if ((block_valid != 0) && (sector_valid != 0)
             && (storage_candidate_windows_equal(&block_reading,
                                                 &sector_reading)
                 != 0))
        chosen = &block_reading;
    else
        return 0; /* neither validates, or both validate differently */

    storage->music_base = chosen->music_base;
    storage->music_length = chosen->music_length;
    storage->have_music = chosen->have_music;
    storage->state_base = chosen->state_base;
    storage->state_length = chosen->state_length;
    storage->have_state = chosen->have_state;
    return 1;
}

/* Byte equality without memcmp: this image is -nostdlib, and a libcall
 * would surface as an undefined symbol at link time rather than a check. */
static int storage_bytes_equal(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    uint32_t i;

    for (i = 0u; i < n; ++i)
    {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

/* The production sector seam for the helpers below: one ATA read through
 * storage_read_512, in the helpers' 1/0 vocabulary. */
static int storage_read_sector_ctx(void *context, uint64_t sector,
                                   uint8_t *out512)
{
    return (storage_read_512(context, sector, 1u, out512) != 0) ? 1 : 0;
}

/* Validate a music window from absolute 512-byte sector numbers without
 * publishing it. The inclusive GPT bounds and both MBR readings come here so
 * they all use the same identity conversion, overflow checks and validator. */
static int storage_music_candidate(den_storage *storage,
                                   const den_storage_probe_io *probe,
                                   uint64_t base_sector, uint64_t count_sector,
                                   uint64_t *base_out, uint64_t *length_out)
{
    uint64_t drive_sectors;
    uint64_t base;
    uint64_t length;

    if ((probe->music_valid == NULL) || (count_sector == 0u)
        || (storage_drive_sectors_512(storage, &drive_sectors) == 0)
        || (base_sector > drive_sectors)
        || (count_sector > (drive_sectors - base_sector))
        || (base_sector > (UINT64_MAX >> DEN_BLOCK_SECTOR_LOG2))
        || (count_sector > (UINT64_MAX >> DEN_BLOCK_SECTOR_LOG2)))
        return 0;
    base = base_sector << DEN_BLOCK_SECTOR_LOG2;
    length = count_sector << DEN_BLOCK_SECTOR_LOG2;
    if (probe->music_valid(probe->context, base, length) == 0)
        return 0;
    *base_out = base;
    *length_out = length;
    return 1;
}

/* Expose a music window from absolute sector numbers, in the storage
 * struct's bytes. Returns 1 when the validator accepted it. */
static int storage_expose_music(den_storage *storage,
                                const den_storage_probe_io *probe,
                                uint64_t base_sector, uint64_t count_sector)
{
    uint64_t base;
    uint64_t length;

    if (storage_music_candidate(storage, probe, base_sector, count_sector,
                                &base, &length) == 0)
        return 0;
    storage->music_base = base;
    storage->music_length = length;
    storage->have_music = 1u;
    return 1;
}

static int storage_evaluate_nested_candidate(
    den_storage *storage, const uint8_t *outer_mbr, uint32_t shift,
    const den_storage_probe_io *probe,
    den_storage_read_sector_fn read_sector, void *read_context,
    storage_mbr_candidate *out)
{
    uint64_t drive_sectors;
    uint32_t i;

    storage_candidate_clear(out);
    if (storage_drive_sectors_512(storage, &drive_sectors) == 0)
        return 0;

    for (i = 0u; i < DEN_STORAGE_MBR_ENTRIES; ++i)
    {
        const uint8_t *entry = &outer_mbr[DEN_STORAGE_MBR_BASE
                                          + (i * DEN_STORAGE_MBR_STRIDE)];
        uint64_t start;
        uint64_t count;
        uint64_t base;
        uint64_t length;
        uint8_t nested[DEN_BLOCK_SECTOR_BYTES];
        uint32_t j;

        start = storage_partition_start(entry, shift);
        count = storage_partition_count(entry, shift);
        if (count == 0u)
            continue;
        if ((start > drive_sectors) || (count > (drive_sectors - start)))
            goto disqualified;
        if (entry[4] != DEN_STORAGE_TYPE_HFS)
            continue;

        /* A direct outer volume wins over interpreting its first sector as a
         * nested table. Every later entry is still bounds-checked below. */
        if (storage_music_candidate(storage, probe, start, count,
                                    &base, &length) != 0)
        {
            if (out->have_music == 0u)
            {
                out->music_base = base;
                out->music_length = length;
                out->have_music = 1u;
            }
            continue;
        }
        if (read_sector(read_context, start, nested) == 0)
            continue;
        if ((nested[510] != 0x55u) || (nested[511] != 0xAAu))
            continue;
        for (j = 0u; j < DEN_STORAGE_MBR_ENTRIES; ++j)
        {
            const uint8_t *inner = &nested[DEN_STORAGE_MBR_BASE
                                           + (j * DEN_STORAGE_MBR_STRIDE)];
            uint64_t relative;
            uint64_t inner_start;
            uint64_t inner_count;

            relative = storage_partition_start(inner, shift);
            inner_count = storage_partition_count(inner, shift);
            if (inner_count == 0u)
                continue;
            if (relative > (UINT64_MAX - start))
                goto disqualified;
            inner_start = start + relative;
            if ((inner_start > drive_sectors)
                || (inner_count > (drive_sectors - inner_start)))
                goto disqualified;
            if ((inner[4] == DEN_STORAGE_TYPE_HFS) && (out->have_music == 0u)
                && (storage_music_candidate(storage, probe, inner_start,
                                            inner_count, &base, &length) != 0))
            {
                out->music_base = base;
                out->music_length = length;
                out->have_music = 1u;
            }
        }
    }
    return out->have_music;

disqualified:
    storage_candidate_clear(out);
    return 0;
}

int den_storage_probe_nested_mbr(den_storage *storage, const uint8_t *outer_mbr,
                                 const den_storage_probe_io *probe,
                                 den_storage_read_sector_fn read_sector,
                                 void *read_context)
{
    storage_mbr_candidate block_reading;
    storage_mbr_candidate sector_reading;
    const storage_mbr_candidate *chosen;
    int block_valid;
    int sector_valid;

    if ((storage == NULL) || (outer_mbr == NULL) || (probe == NULL)
        || (probe->music_valid == NULL) || (read_sector == NULL))
        return 0;

    storage->music_base = 0u;
    storage->music_length = 0u;
    storage->have_music = 0u;
    block_valid = storage_evaluate_nested_candidate(
        storage, outer_mbr, DEN_MSC_BLOCK_SHIFT, probe, read_sector,
        read_context, &block_reading);
    sector_valid = storage_evaluate_nested_candidate(
        storage, outer_mbr, 0u, probe, read_sector, read_context,
        &sector_reading);

    if ((block_valid != 0) && (sector_valid == 0))
        chosen = &block_reading;
    else if ((sector_valid != 0) && (block_valid == 0))
        chosen = &sector_reading;
    else if ((block_valid != 0) && (sector_valid != 0)
             && (storage_candidate_windows_equal(&block_reading,
                                                 &sector_reading) != 0))
        chosen = &block_reading;
    else
        return 0;

    storage->music_base = chosen->music_base;
    storage->music_length = chosen->music_length;
    storage->have_music = chosen->have_music;
    return 1;
}

/* Apple's HFS+ partition GUID {0x48465300-0000-11AA-AA11-00306543ECAC} as
 * the mixed-endian bytes GPT stores it in. */
static const uint8_t storage_gpt_hfs_guid[16] = {
    0x00u, 0x53u, 0x46u, 0x48u, 0x00u, 0x00u, 0xAAu, 0x11u,
    0xAAu, 0x11u, 0x00u, 0x30u, 0x65u, 0x43u, 0xECu, 0xACu
};

#define DEN_STORAGE_GPT_HEADER_BYTES 92u
#define DEN_STORAGE_GPT_MAX_ENTRIES 1024u
#define DEN_STORAGE_GPT_ENTRY_PREFIX_BYTES 48u

/* Read an entry's fixed prefix through the 512-byte callback, including when
 * the prefix crosses a callback-sector boundary. GPT entry sizes are logical
 * bytes, not a power-of-two straitjacket invented by this probe. */
static int storage_gpt_read_prefix(den_storage_read_sector_fn read_sector,
                                   void *read_context, uint64_t byte_pos,
                                   uint8_t *out, uint32_t length)
{
    uint8_t sector[DEN_BLOCK_SECTOR_BYTES];

    while (length > 0u)
    {
        uint64_t sector_no = byte_pos >> DEN_BLOCK_SECTOR_LOG2;
        uint32_t offset = (uint32_t)(byte_pos
                                     & (DEN_BLOCK_SECTOR_BYTES - 1u));
        uint32_t chunk = DEN_BLOCK_SECTOR_BYTES - offset;
        uint32_t i;

        if (chunk > length)
            chunk = length;
        if (read_sector(read_context, sector_no, sector) == 0)
            return 0;
        for (i = 0u; i < chunk; ++i)
            out[i] = sector[offset + i];
        if ((uint64_t)chunk > (UINT64_MAX - byte_pos))
            return 0;
        byte_pos += chunk;
        out += chunk;
        length -= chunk;
    }
    return 1;
}

int den_storage_probe_gpt(den_storage *storage, const uint8_t *outer_mbr,
                          const den_storage_probe_io *probe,
                          den_storage_read_sector_fn read_sector,
                          void *read_context)
{
    uint8_t header[DEN_BLOCK_SECTOR_BYTES];
    uint64_t drive_sectors;
    uint64_t drive_bytes;
    uint64_t logical_unit;
    uint64_t sector_factor;
    uint64_t entries_lba;
    uint64_t entries_start;
    uint64_t entries_bytes;
    uint32_t entry_count;
    uint32_t entry_size;
    uint32_t i;

    if ((storage == NULL) || (probe == NULL) || (probe->music_valid == NULL)
        || (read_sector == NULL))
        return 0;
    storage->music_base = 0u;
    storage->music_length = 0u;
    storage->have_music = 0u;
    if ((storage_drive_sectors_512(storage, &drive_sectors) == 0)
        || (drive_sectors > (UINT64_MAX >> DEN_BLOCK_SECTOR_LOG2)))
        return 0;

    if (outer_mbr != NULL)
    {
        uint32_t j;
        uint8_t protective = 0u;

        for (j = 0u; j < DEN_STORAGE_MBR_ENTRIES; ++j)
        {
            if (outer_mbr[DEN_STORAGE_MBR_BASE
                          + (j * DEN_STORAGE_MBR_STRIDE) + 4u] == 0xEEu)
                protective = 1u;
        }
        if (protective == 0u)
            return 0; /* no protective entry: this is not a GPT disk */
    }

    logical_unit = storage->ident.sector_bytes;
    sector_factor = logical_unit >> DEN_BLOCK_SECTOR_LOG2;
    drive_bytes = drive_sectors << DEN_BLOCK_SECTOR_LOG2;

    /* UEFI places the header at logical LBA 1. On a native-4Kn disk that is
     * byte 4096, hence callback sector 8; MyLBA still names logical LBA 1. */
    if ((read_sector(read_context, sector_factor, header) == 0)
        || (storage_bytes_equal(header, (const uint8_t *)"EFI PART", 8u) == 0)
        || (get_le32(&header[12]) < DEN_STORAGE_GPT_HEADER_BYTES)
        || (get_le64(&header[24]) != 1u))
        return 0;

    entries_lba = get_le64(&header[72]);
    entry_count = get_le32(&header[80]);
    entry_size = get_le32(&header[84]);
    if ((entry_count == 0u) || (entry_count > DEN_STORAGE_GPT_MAX_ENTRIES)
        || (entry_size < 128u) || ((entry_size & 7u) != 0u)
        || (entries_lba > (UINT64_MAX / logical_unit)))
        return 0;
    entries_start = entries_lba * logical_unit;
    entries_bytes = (uint64_t)entry_count * (uint64_t)entry_size;
    if ((entries_start > drive_bytes)
        || (entries_bytes > (drive_bytes - entries_start)))
        return 0;

    for (i = 0u; i < entry_count; ++i)
    {
        uint8_t entry[DEN_STORAGE_GPT_ENTRY_PREFIX_BYTES];
        uint64_t byte_pos = (uint64_t)i * (uint64_t)entry_size;
        uint64_t first;
        uint64_t last;
        uint64_t span;
        uint32_t k;
        int zero_guid = 1;

        if ((byte_pos > (UINT64_MAX - entries_start))
            || (storage_gpt_read_prefix(read_sector, read_context,
                                        entries_start + byte_pos, entry,
                                        (uint32_t)sizeof entry) == 0))
            return 0;
        for (k = 0u; k < 16u; ++k)
        {
            if (entry[k] != 0u)
                zero_guid = 0;
        }
        if (zero_guid != 0)
            continue; /* an unused slot, not a deleted partition */
        if (storage_bytes_equal(entry, storage_gpt_hfs_guid, 16u) == 0)
            continue;
        first = get_le64(&entry[32]);
        last = get_le64(&entry[40]);
        if ((first == 0u) || (last < first)
            || (first >= (uint64_t)storage->ident.sectors)
            || (last >= (uint64_t)storage->ident.sectors))
            continue;
        span = last - first;
        if ((span == UINT64_MAX) || (span > (UINT64_MAX / sector_factor)))
            return 0;
        ++span;
        if ((first > (UINT64_MAX / sector_factor))
            || (span > (UINT64_MAX / sector_factor)))
            return 0;
        if (storage_expose_music(storage, probe, first * sector_factor,
                                 span * sector_factor) != 0)
            return 1;
    }
    return 0;
}

int den_storage_probe_raw_hfs(den_storage *storage,
                              const den_storage_probe_io *probe)
{
    uint64_t drive_sectors;

    if (storage == NULL)
        return 0;
    storage->have_music = 0u;
    storage->music_base = 0u;
    storage->music_length = 0u;
    if ((probe == NULL) || (probe->music_valid == NULL)
        || (storage_drive_sectors_512(storage, &drive_sectors) == 0)
        || (drive_sectors == 0u))
        return 0;
    return storage_expose_music(storage, probe, 0u, drive_sectors);
}

void den_storage_validate_windows(den_storage *storage)
{
    struct den_disk music;
    struct den_disk_state state;

    if (storage == NULL)
        return;
    if ((storage->have_music == 0u) || (storage->music_length == 0u)
        || (den_disk_init(&music, &storage->ata, &storage->ident,
                          storage->music_base, storage->music_length,
                          NULL, NULL) != 0))
    {
        storage->have_music = 0u;
        storage->music_base = 0u;
        storage->music_length = 0u;
    }
    if ((storage->have_state == 0u) || (storage->have_music == 0u)
        || (den_disk_open_state_protected(
                &state, &storage->ata, &storage->ident,
                storage->state_base, storage->state_length,
                storage->music_base, storage->music_length, NULL, NULL) != 0))
        storage->have_state = 0u;
}

den_err den_storage_open(den_storage *storage, den_pmu *pmu,
                         uint32_t (*clock_ms)(void *), void *clock_ctx)
{
    uint8_t mbr[DEN_BLOCK_SECTOR_BYTES];
    den_ata_status status;
    den_err err;

    if ((storage == NULL) || (pmu == NULL) || (clock_ms == NULL))
        return DEN_ERR_ARGUMENT;
    if (storage->open != 0u)
        return DEN_OK;

    storage->pmu = pmu;
    storage->clock_ms = clock_ms;
    storage->clock_ctx = clock_ctx;
    storage->have_music = 0u;
    storage->have_state = 0u;
    storage->state_base = 0u;
    storage->state_length = 0u;
    storage->ready = 0u;
    /* A fresh open starts awake with no yield installed; the caller installs
     * its pump with den_storage_set_yield once the drive is up. */
    storage->disk_sleeping = 0u;
    storage->rail_cut = 0u;
    storage->sleep_count = 0u;
    storage->wake_count = 0u;
    storage->yield_fn = NULL;
    storage->yield_ctx = NULL;

    err = den_board_6g_ata_power(pmu, 1u);
    if (err != DEN_OK)
        return err;
    storage->powered = 1u;

    storage->ata_dev.mmio.read32 = NULL;
    storage->ata_dev.mmio.write32 = NULL;
    storage->ata_dev.mmio.context = NULL;

    /* The port is bound before the controller is brought up so every later
     * path — including the one-time connect's failure path — has a valid task
     * file to talk to. `ready` is what says IDENTIFY answered, and a flush is
     * only attempted after that. */
    storage->ata.port.context = &storage->ata_dev;
    storage->ata.port.in8 = storage_port_in8;
    storage->ata.port.out8 = storage_port_out8;
    storage->ata.port.settle = storage_port_settle;
    storage->ata.clock = clock_ms;
    storage->ata.clock_context = clock_ctx;

    /* The one-time connect gets the drive's spin-up budget; the steady state
     * below puts §10.9's two seconds back before anything reads a partition. */
    storage->ata.limit_ms = DEN_STORAGE_CONNECT_MS;

    err = den_ata_6g_power_up(&storage->ata_dev, clock_ms, clock_ctx);
    if (err != DEN_OK)
    {
        den_storage_release(storage);
        return err;
    }

    status = den_ata_identify(&storage->ata, &storage->ident);
    if (storage->ata_dev.port_timeout != 0u)
    {
        den_storage_release(storage);
        return DEN_ERR_TIMEOUT;
    }
    if (status != DEN_ATA_OK)
    {
        den_storage_release(storage);
        return DEN_ERR_STATE;
    }
    storage->ready = 1u;

    storage->ata.limit_ms = DEN_ATA_ANSWER_MS;

    /* The MBR is the one read that is part of opening, so it uses the answer
     * budget now that the drive is awake. */
    status = den_ata_read(&storage->ata, &storage->ident,
                          (den_lba_t)DEN_STORAGE_MBR_SECTOR, 1u, mbr);
    {
        /* One probe io for every discovery below: the production
         * validators read through this storage's ATA path. */
        den_storage_probe_io probe;
        uint8_t mbr_present = 0u;

        probe.context = storage;
        probe.state_valid = storage_state_valid_ctx;
        probe.music_valid = storage_music_valid_ctx;

        if ((status == DEN_ATA_OK) && (storage->ata_dev.port_timeout == 0u)
            && (mbr[510] == 0x55u) && (mbr[511] == 0xAAu))
        {
            /* The probe reads both unit conventions and lets the validators
             * choose, so a diskutil-made (512-byte) table and an Apple (4 KiB)
             * table both reach their windows; see den_storage_probe_mbr. */
            mbr_present = 1u;
            (void)den_storage_probe_mbr(storage, mbr, &probe);
        }

        /* Still no music: a nested MBR behind an outer 0xAF entry, then a
         * GPT behind a protective 0xEE entry. Both validate through the
         * same music check before exposing anything. */
        if ((storage->have_music == 0u) && (mbr_present != 0u))
        {
            (void)den_storage_probe_nested_mbr(storage, mbr, &probe,
                                               storage_read_sector_ctx,
                                               storage);
        }
        if (storage->have_music == 0u)
        {
            (void)den_storage_probe_gpt(storage,
                                        (mbr_present != 0u) ? mbr : NULL,
                                        &probe, storage_read_sector_ctx,
                                        storage);
        }

        /* No validated entry: the shroud boundary den_msc recognises is
         * the next best offer, but only when an HFS+ header answers at it —
         * a boundary the disk merely resembles is not a music volume. */
        if (storage->have_music == 0u)
        {
            struct den_msc_disk shroud_probe;
            uint64_t base;

            shroud_probe.sector_count_512 = 0u;
            shroud_probe.base_sector_512 = 0u;
            shroud_probe.read_only = 1u;
            shroud_probe.read_512 = storage_read_512;
            shroud_probe.write_512 = NULL;
            shroud_probe.flush = NULL;
            shroud_probe.on_eject = NULL;
            shroud_probe.context = storage;
            base = den_msc_detect_shrouded_base(&shroud_probe);
            if ((base != 0u) && (base < storage->ident.sectors)
                && (storage_music_valid(
                        storage, base << DEN_BLOCK_SECTOR_LOG2,
                        (storage->ident.sectors - base)
                            << DEN_BLOCK_SECTOR_LOG2)
                    != 0))
            {
                storage->music_base = base << DEN_BLOCK_SECTOR_LOG2;
                storage->music_length =
                    (storage->ident.sectors - base) << DEN_BLOCK_SECTOR_LOG2;
                storage->have_music = 1u;
            }
        }

        /* Last: a raw HFS+ superfloppy at sector 0 is the whole drive. */
        if (storage->have_music == 0u)
        {
            (void)den_storage_probe_raw_hfs(storage, &probe);
        }
    }

    den_storage_validate_windows(storage);
    storage->open = 1u;
    return DEN_OK;
}

void den_storage_release(den_storage *storage)
{
    if (storage == NULL)
        return;
    storage->open = 0u;
    if (storage->powered != 0u)
    {
        /* A flush is best effort and only meaningful after IDENTIFY answered: the
         * one-time connect's own failure path arrives here with no task file that
         * has ever been talked to, and flushing then would drive a register the
         * controller did not arm. A sleeping drive was flushed before it slept,
         * and waking it only to release it would spin the disk for nothing. */
        if ((storage->ready != 0u) && (storage->clock_ms != NULL)
            && (storage->disk_sleeping == 0u))
        {
            struct den_ata_request request;

            if (den_ata_begin_flush(&request, &storage->ata, &storage->ident)
                == DEN_ATA_OK)
            {
                while (den_ata_poll(&request, &storage->ata) == DEN_ATA_BUSY)
                {
                    storage_yield(storage);
                }
            }
        }
        (void)den_board_6g_ata_power(storage->pmu, 0u);
        storage->powered = 0u;
    }
    storage->ready = 0u;
    /* Release forgets the sleep state with the hardware state: the next open
     * starts awake, and its pump is installed afresh by the caller. */
    storage->disk_sleeping = 0u;
    storage->rail_cut = 0u;
    storage->sleep_count = 0u;
    storage->wake_count = 0u;
    storage->yield_fn = NULL;
    storage->yield_ctx = NULL;
}

den_err den_storage_reopen(den_storage *storage)
{
    if (storage == NULL)
        return DEN_ERR_ARGUMENT;
    if (storage->open != 0u)
        /* Already open is left alone — except asleep, where reopen's caller
         * plainly wants a usable drive, which is the wake. */
        return den_storage_wake(storage);
    return den_storage_open(storage, storage->pmu, storage->clock_ms,
                            storage->clock_ctx);
}

int den_storage_music_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length)
{
    if ((storage == NULL) || (base == NULL) || (length == NULL)
        || (storage->have_music == 0u))
        return 0;
    *base = storage->music_base;
    *length = storage->music_length;
    return 1;
}

int den_storage_state_window(const den_storage *storage, uint64_t *base,
                             uint64_t *length)
{
    if ((storage == NULL) || (base == NULL) || (length == NULL)
        || (storage->have_state == 0u))
        return 0;
    *base = storage->state_base;
    *length = storage->state_length;
    return 1;
}

/* --- §10.5's promotion ----------------------------------------------------
 *
 * The record layer asks for whole 512-byte sectors and nothing else
 * (den_sector_io.h), so this is the firmware's implementation of that seam:
 * a base sector that moves while the search runs, and the drive underneath.
 * The base is what turns the record layer's partition-relative sector numbers
 * into the drive's absolute ones.
 */
/* The seam's concrete type is den_storage_record_io (den_storage.h): the
 * record layer holds its first member and the drive and base are below. */
static den_refusal storage_record_read(den_sector_io *self, uint64_t sector,
                                       uint32_t count, uint8_t *into)
{
    den_storage_record_io *records = (den_storage_record_io *)self;
    den_storage *s;
    den_ata_status status;
    uint64_t lba;

    if ((records == NULL) || (records->storage == NULL) || (into == NULL)
        || (count == 0u))
        return DEN_REFUSE_ARGUMENT;
    s = records->storage;
    if (s->open == 0u)
        return DEN_REFUSE_STATE;

    lba = records->base_sector + sector;
    if (lba < records->base_sector)
        return DEN_REFUSE_RANGE;
    if (!den_block_range_within((den_lba_t)lba, count, s->ident.sectors))
        return DEN_REFUSE_RANGE;

    if (s->disk_sleeping != 0u)
    {
        den_err err = den_storage_wake(s);

        if (err != DEN_OK)
            return (err == DEN_ERR_TIMEOUT) ? DEN_REFUSE_TIMEOUT
                                            : DEN_REFUSE_IO;
    }
    den_ata_6g_latch_clear(&s->ata_dev);
    {
        struct den_ata_request request;

        status = den_ata_begin(&request, &s->ata, &s->ident, (den_lba_t)lba,
                               count, into);
        if (status == DEN_ATA_OK)
            status = storage_poll_wait(s, &request);
    }
    if ((status == DEN_ATA_TIMEOUT) || (s->ata_dev.port_timeout != 0u))
        return DEN_REFUSE_TIMEOUT;
    if (status != DEN_ATA_OK)
        return DEN_REFUSE_IO;
    return DEN_REFUSE_NONE;
}

/* A record write is one command polled to completion: the record layer writes
 * a 512-byte sector and waits for it, exactly as den_state_write's contract
 * says. The installed yield still runs between polls, so a promotion write
 * gives the loop its slice like any other wait in this module. */
static den_refusal storage_record_write(den_sector_io *self, uint64_t sector,
                                        uint32_t count, const uint8_t *from)
{
    den_storage_record_io *records = (den_storage_record_io *)self;
    den_storage *s;
    struct den_ata_request request;
    den_ata_status status;
    uint64_t lba;

    if ((records == NULL) || (records->storage == NULL) || (from == NULL)
        || (count == 0u))
        return DEN_REFUSE_ARGUMENT;
    s = records->storage;
    if (s->open == 0u)
        return DEN_REFUSE_STATE;

    lba = records->base_sector + sector;
    if (lba < records->base_sector)
        return DEN_REFUSE_RANGE;
    if (!den_block_range_within((den_lba_t)lba, count, s->ident.sectors))
        return DEN_REFUSE_RANGE;

    if (s->disk_sleeping != 0u)
    {
        den_err err = den_storage_wake(s);

        if (err != DEN_OK)
            return (err == DEN_ERR_TIMEOUT) ? DEN_REFUSE_TIMEOUT
                                            : DEN_REFUSE_IO;
    }
    den_ata_6g_latch_clear(&s->ata_dev);
    status = den_ata_begin_write(&request, &s->ata, &s->ident,
                                 (den_lba_t)lba, count, from);
    if ((status == DEN_ATA_TIMEOUT) || (s->ata_dev.port_timeout != 0u))
        return DEN_REFUSE_TIMEOUT;
    if (status != DEN_ATA_OK)
        return DEN_REFUSE_IO;
    for (;;)
    {
        status = den_ata_poll(&request, &s->ata);
        if ((status == DEN_ATA_TIMEOUT) || (s->ata_dev.port_timeout != 0u))
            return DEN_REFUSE_TIMEOUT;
        if (status == DEN_ATA_OK)
            break;
        if (status != DEN_ATA_BUSY)
            return DEN_REFUSE_IO;
        storage_yield(s);
    }
    return DEN_REFUSE_NONE;
}

/* The state record's refusals in §12.15's vocabulary: one table, used by every
 * promotion entry point so the mapping cannot drift between them. */
static den_err storage_promote_error(den_refusal refusal)
{
    switch (refusal)
    {
    case DEN_REFUSE_NONE:
        return DEN_OK;
    case DEN_REFUSE_ARGUMENT:
        return DEN_ERR_ARGUMENT;
    case DEN_REFUSE_TIMEOUT:
        return DEN_ERR_TIMEOUT;
    default:
        /* A record that does not validate, a coherent state that cannot be
         * written, a slot with no image: the state partition's answer, not a
         * bus answer. */
        return DEN_ERR_STATE;
    }
}

den_err den_storage_promote_io(const den_sector_io *io, uint32_t slot,
                               den_promotion *promotion)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_refusal refusal;

    if (promotion != NULL)
        *promotion = DEN_PROMOTION_NONE;
    if ((io == NULL) || (io->read == NULL) || (io->write == NULL)
        || (io->sector_bytes != DEN_BLOCK_SECTOR_BYTES) || (slot > 1u))
        return DEN_ERR_ARGUMENT;

    refusal = den_state_read(io, &state, &cache);
    if (refusal == DEN_REFUSE_NONE)
    {
        /* §10.5: staging an update leaves the previous slot good. A
         * factory image has no spare, and a demotion records a refusal. */
        int update = (state.slot_state[slot] == (uint16_t)DEN_SLOT_TRYING)
                     && (state.slot_state[1u - slot] == (uint16_t)DEN_SLOT_GOOD)
                     && (state.last_reason == 0u);
        int write = state.slot_state[slot] != (uint16_t)DEN_SLOT_GOOD;
        refusal = den_bootstate_promote(io, &state, &cache, slot);
        if ((refusal == DEN_REFUSE_NONE) && write && (promotion != NULL))
            *promotion = update ? DEN_PROMOTION_UPDATE : DEN_PROMOTION_BOOT;
    }
    return storage_promote_error(refusal);
}

den_err den_storage_promote_active_io(const den_sector_io *io)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_refusal refusal;

    if ((io == NULL) || (io->read == NULL) || (io->write == NULL)
        || (io->sector_bytes != DEN_BLOCK_SECTOR_BYTES))
        return DEN_ERR_ARGUMENT;

    refusal = den_state_read(io, &state, &cache);
    if (refusal != DEN_REFUSE_NONE)
        return storage_promote_error(refusal);
    if (cache.loaded == 0u)
        return DEN_ERR_STATE;   /* nothing was ever written: nothing to promote */

    switch ((den_slot_state)state.slot_state[state.active_slot])
    {
    case DEN_SLOT_TRYING:
        /* den_bootstate_promote re-checks the loaded state and that the slot
         * is the active one; this call is the same seam as any promotion. */
        return den_storage_promote_io(io, state.active_slot, NULL);
    case DEN_SLOT_GOOD:
        return DEN_OK;          /* already proven: no write */
    case DEN_SLOT_FAILED:
    case DEN_SLOT_EMPTY:
        /* The bootloader launches neither, so a firmware running from one is
         * not describing reality. A promotion marks a tried image good; it
         * never resurrects a failed one or fills an empty slot. */
        return DEN_ERR_STATE;
    }
    return DEN_ERR_STATE;
}

/* One candidate base, accepted when its header validates. The bound is the
 * bootloader's: the records have to fit between `base` and the drive's end. */
static uint8_t storage_try_record_base(den_storage_record_io *records, uint64_t base)
{
    den_boot_header header;

    if (base > records->storage->ident.sectors)
        return 0u;
    if ((records->storage->ident.sectors - base)
        <= (uint64_t)(DEN_RECORDS_SECTOR + DEN_SEC_STATE1))
        return 0u;
    records->base_sector = base;
    return (den_header_read(&records->io, &header) == DEN_REFUSE_NONE) ? 1u
                                                                       : 0u;
}

/* A candidate and its ±1 4 KiB block neighbours (±8 512-byte sectors): Apple
 * Disk Mode may map USB block 0 to the partition boundary or synthesize a
 * virtual MBR in front of it (bootloader/den_boot_disk.c's own comment). */
static uint8_t storage_try_record_near(den_storage_record_io *records,
                                       uint64_t candidate)
{
    if (storage_try_record_base(records, candidate) != 0u)
        return 1u;
    if ((candidate >= 8u)
        && (storage_try_record_base(records, candidate - 8u) != 0u))
        return 1u;
    if ((records->storage->ident.sectors >= 8u)
        && (candidate <= (records->storage->ident.sectors - 8u))
        && (storage_try_record_base(records, candidate + 8u) != 0u))
        return 1u;
    return 0u;
}

/* §9.6's records, found the way §10.3's bootloader finds them: base 0, then
 * each MBR entry's start and end in 512-byte and 4 KiB units, then the known
 * Apple 6G/7G shrouded boundaries. The two lists are the bootloader's numbers
 * because they are facts about Apple's partition layouts, not a second policy
 * (§3.1.2: the bootloader owns the layout and this is the same list). */
static uint8_t storage_locate_records(den_storage_record_io *records)
{
    static const uint64_t shrouded_bases[] = {
        0x000601f8u, 0x00060000u, 0x000603f0u,
        0x000201f8u, 0x00020000u, 0x000203f0u,
        0x000401f8u, 0x00040000u, 0x000403f0u,
        0x000801f8u, 0x00080000u,
        0x000101f8u, 0x00010000u,
        0x000301f8u, 0x00030000u,
        0x000501f8u, 0x00050000u,
        0x000701f8u, 0x00070000u,
        0x000013f0u, 0x0001f000u, 0x000001f8u
    };
    uint8_t mbr[DEN_BLOCK_SECTOR_BYTES];
    uint32_t i;

    records->base_sector = 0u;
    if (storage_try_record_base(records, 0u) != 0u)
        return 1u;

    records->base_sector = 0u;
    if ((records->io.read(&records->io, 0u, 1u, mbr) == DEN_REFUSE_NONE)
        && (mbr[DEN_BLOCK_SECTOR_BYTES - 2u] == 0x55u)
        && (mbr[DEN_BLOCK_SECTOR_BYTES - 1u] == 0xAAu))
    {
        for (i = 0u; i < DEN_STORAGE_MBR_ENTRIES; ++i)
        {
            const uint8_t *entry = &mbr[DEN_STORAGE_MBR_BASE
                                        + (i * DEN_STORAGE_MBR_STRIDE)];
            uint64_t start = (uint64_t)get_le32(&entry[8]);
            uint64_t count = (uint64_t)get_le32(&entry[12]);
            uint64_t end;

            if ((start == 0u) && (count == 0u))
                continue;
            end = start + count;
            if ((storage_try_record_near(records, start) != 0u)
                || (storage_try_record_near(records, start << 3) != 0u)
                || (storage_try_record_near(records, end) != 0u)
                || (storage_try_record_near(records, end << 3) != 0u))
                return 1u;
        }
    }

    for (i = 0u;
         i < (uint32_t)(sizeof shrouded_bases / sizeof shrouded_bases[0]);
         ++i)
    {
        if (storage_try_record_near(records, shrouded_bases[i]) != 0u)
            return 1u;
    }

    records->base_sector = 0u;
    return 0u;
}

den_err den_storage_open_records(den_storage *storage,
                                 den_storage_record_io *out,
                                 uint64_t *records_base_out)
{
    if ((storage == NULL) || (out == NULL))
        return DEN_ERR_ARGUMENT;
    if (storage->open == 0u)
        return DEN_ERR_STATE;
    {
        den_err err = den_storage_wake(storage);

        if (err != DEN_OK)
            return (err == DEN_ERR_TIMEOUT) ? DEN_ERR_TIMEOUT
                                            : DEN_ERR_STATE;
    }
    if (storage->ready == 0u)
        return DEN_ERR_STATE;

    out->io.read = storage_record_read;
    out->io.write = storage_record_write;
    out->io.sector_bytes = DEN_BLOCK_SECTOR_BYTES;
    out->storage = storage;
    out->base_sector = 0u;

    if (storage_locate_records(out) == 0u)
        return DEN_ERR_STATE;
    if (records_base_out != NULL)
        *records_base_out = out->base_sector;
    return DEN_OK;
}

den_err den_storage_flush_media(den_storage *storage)
{
    struct den_ata_request request;
    den_ata_status status;
    den_err err;

    if (storage == NULL)
        return DEN_ERR_ARGUMENT;
    if (storage->open == 0u)
        return DEN_ERR_STATE;
    /* A flush is disk I/O like any other: asleep, it wakes first. (Sleep
     * itself flushes before it sets the asleep flag, so this is a no-op on
     * that path.) */
    err = den_storage_wake(storage);
    if (err != DEN_OK)
        return err;
    if (storage->ready == 0u)
        return DEN_ERR_STATE;

    den_ata_6g_latch_clear(&storage->ata_dev);
    status = den_ata_begin_flush(&request, &storage->ata, &storage->ident);
    if ((status == DEN_ATA_TIMEOUT) || (storage->ata_dev.port_timeout != 0u))
        return DEN_ERR_TIMEOUT;
    if (status != DEN_ATA_OK)
        return DEN_ERR_STATE;

    status = storage_poll_wait(storage, &request);
    if ((status == DEN_ATA_TIMEOUT) || (storage->ata_dev.port_timeout != 0u))
        return DEN_ERR_TIMEOUT;
    if (status != DEN_ATA_OK)
        return DEN_ERR_STATE;
    return DEN_OK;
}

den_err den_storage_promote_slot(den_storage *storage, uint32_t slot,
                                 uint8_t *confirmed)
{
    den_storage_record_io records;
    den_err err;

    den_promotion promotion = DEN_PROMOTION_NONE;

    if (confirmed != NULL)
        *confirmed = 0u;
    err = den_storage_open_records(storage, &records, NULL);
    if (err != DEN_OK)
        return err;

    err = den_storage_promote_io(&records.io, slot, &promotion);
    if ((err == DEN_OK) && (promotion != DEN_PROMOTION_NONE))
    {
        err = den_storage_flush_media(storage);
        if ((err == DEN_OK) && (promotion == DEN_PROMOTION_UPDATE) && (confirmed != NULL))
            *confirmed = 1u;
    }
    return err;
}

den_err den_storage_promote_active(den_storage *storage)
{
    den_storage_record_io records;
    den_err err;

    err = den_storage_open_records(storage, &records, NULL);
    if (err != DEN_OK)
        return err;

    err = den_storage_promote_active_io(&records.io);
    if (err == DEN_OK)
        err = den_storage_flush_media(storage);
    return err;
}
