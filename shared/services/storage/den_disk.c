/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Byte ranges over an ATA drive. See den_disk.h for why this is the one place
 * in the lane that blocks, and what it blocks on.
 *
 * No <string.h>: this file is compiled with -nostdinc (§13.8), so the two copies
 * are loops.
 */
#include "den_disk.h"

#define DEN_DISK_SECTOR_BYTES ((den_offset_t)DEN_BLOCK_SECTOR_BYTES)
#define DEN_DISK_MEDIA_LENGTH_MAX 0x7fffffffu

static void den_disk_copy(uint8_t *to, const uint8_t *from, uint32_t length)
{
    uint32_t i;

    for (i = 0; i < length; ++i)
        to[i] = from[i];
}

static int den_disk_window_fits(const struct den_ata_ident *ident,
                                den_offset_t base, den_offset_t length)
{
    if (ident == NULL || ident->sectors > DEN_BLOCK_LBA48_LIMIT)
        return 0;
    den_offset_t drive_length = den_block_offset(ident->sectors);
    return base <= drive_length && length <= drive_length - base;
}

static int den_disk_in_window(const struct den_disk *disk, uint64_t offset,
                              size_t length)
{
    if (disk == NULL)
        return 0;
    if ((den_offset_t)offset > disk->length)
        return 0;
    if ((den_offset_t)length > disk->length - (den_offset_t)offset)
        return 0;
    return 1;
}

/*
 * One command, polled to completion. The yield goes here and not in the caller
 * so that every path — the reader's mount, its catalog walk, its file reads,
 * and the state log's writes — gives the loop a turn with the same
 * granularity.
 */
static int den_disk_wait(const struct den_disk *disk,
                         struct den_ata_request *request)
{
    for (;;) {
        den_ata_status status = den_ata_poll(request, disk->ata);
        if (status == DEN_ATA_OK)
            return 0;
        if (status != DEN_ATA_BUSY)
            return -1;
        if (disk->yield != NULL)
            disk->yield(disk->yield_context);
    }
}

static int den_disk_read_sectors(const struct den_disk *disk, den_lba_t sector,
                                 uint32_t count, void *buffer)
{
    struct den_ata_request request;

    if (den_ata_begin(&request, disk->ata, disk->ident, sector, count, buffer)
        != DEN_ATA_OK)
        return -1;
    return den_disk_wait(disk, &request);
}

static int den_disk_write_sectors(const struct den_disk *disk, den_lba_t sector,
                                  uint32_t count, const void *buffer)
{
    struct den_ata_request request;

    if (den_ata_begin_write(&request, disk->ata, disk->ident, sector, count,
                            buffer) != DEN_ATA_OK)
        return -1;
    return den_disk_wait(disk, &request);
}

static int den_disk_flush_sectors(const struct den_disk *disk)
{
    struct den_ata_request request;

    if (den_ata_begin_flush(&request, disk->ata, disk->ident) != DEN_ATA_OK)
        return -1;
    return den_disk_wait(disk, &request);
}

int den_disk_init(struct den_disk *disk, const struct den_ata *ata,
                  const struct den_ata_ident *ident, den_offset_t base,
                  den_offset_t length, void (*yield)(void *context),
                  void *yield_context)
{
    if (disk == NULL || ata == NULL || !den_disk_window_fits(ident, base, length))
        return -1;

    disk->ata = ata;
    disk->ident = ident;
    disk->base = base;
    disk->length = length;
    disk->yield = yield;
    disk->yield_context = yield_context;
    return 0;
}

int den_disk_read(void *context, uint64_t offset, void *buffer, size_t length)
{
    struct den_disk *disk = (struct den_disk *)context;
    uint8_t *out = (uint8_t *)buffer;
    uint8_t bounce[DEN_BLOCK_SECTOR_BYTES];
    den_offset_t absolute;
    den_offset_t remaining = (den_offset_t)length;

    if (length > 0u && buffer == NULL)
        return -1;
    if (!den_disk_in_window(disk, offset, length))
        return -1;

    absolute = disk->base + (den_offset_t)offset;

    while (remaining > 0u) {
        den_lba_t sector = absolute >> DEN_BLOCK_SECTOR_LOG2;
        uint32_t inside =
            (uint32_t)(absolute & (DEN_DISK_SECTOR_BYTES - 1u));
        uint32_t to_edge = DEN_BLOCK_SECTOR_BYTES - inside;

        /* Whole sectors straight into the caller's buffer: the common case,
           because the reader almost always asks block-aligned questions. The
           count is a floor, not den_block_transfer_sectors' ceiling — a ceiling
           read of a 300,000-byte request would fetch 300,032 and write 32 bytes
           past the caller's buffer, which is what the integration test caught. */
        den_offset_t whole = remaining >> DEN_BLOCK_SECTOR_LOG2;

        if (inside == 0u && whole > 0u) {
            uint32_t count = whole > (den_offset_t)DEN_BLOCK_MAX_SECTORS
                                 ? DEN_BLOCK_MAX_SECTORS
                                 : (uint32_t)whole;
            if (den_disk_read_sectors(disk, sector, count, out) != 0)
                return -1;
            out += (size_t)count * DEN_BLOCK_SECTOR_BYTES;
            absolute += (den_offset_t)count * DEN_DISK_SECTOR_BYTES;
            remaining -= (den_offset_t)count * DEN_DISK_SECTOR_BYTES;
        } else {
            /* A partial sector: one bounce sector, the slice of it that was
               asked for. The edge is never written to the drive, so no
               read-modify-write exists here. */
            uint32_t take = remaining < (den_offset_t)to_edge
                                ? (uint32_t)remaining
                                : to_edge;
            if (den_disk_read_sectors(disk, sector, 1u, bounce) != 0)
                return -1;
            den_disk_copy(out, bounce + inside, take);
            out += take;
            absolute += (den_offset_t)take;
            remaining -= (den_offset_t)take;
        }
    }
    return 0;
}

/*
 * The same walk in the other direction. A whole sector is handed to the drive
 * from the caller's buffer; a partial one is patched into a bounce sector that
 * was read first, because a write command moves 512 bytes whether the caller
 * has them or not — and the state log's records and headers are not all
 * sector-aligned.
 */
static int den_disk_write(struct den_disk *disk, uint64_t offset,
                          const void *data, size_t length)
{
    const uint8_t *in = (const uint8_t *)data;
    uint8_t bounce[DEN_BLOCK_SECTOR_BYTES];
    den_offset_t absolute;
    den_offset_t remaining = (den_offset_t)length;

    if (length > 0u && data == NULL)
        return -1;
    if (!den_disk_in_window(disk, offset, length))
        return -1;

    absolute = disk->base + (den_offset_t)offset;

    while (remaining > 0u) {
        den_lba_t sector = absolute >> DEN_BLOCK_SECTOR_LOG2;
        uint32_t inside =
            (uint32_t)(absolute & (DEN_DISK_SECTOR_BYTES - 1u));
        uint32_t to_edge = DEN_BLOCK_SECTOR_BYTES - inside;
        den_offset_t whole = remaining >> DEN_BLOCK_SECTOR_LOG2;

        if (inside == 0u && whole > 0u) {
            uint32_t count = whole > (den_offset_t)DEN_BLOCK_MAX_SECTORS
                                 ? DEN_BLOCK_MAX_SECTORS
                                 : (uint32_t)whole;
            if (den_disk_write_sectors(disk, sector, count, in) != 0)
                return -1;
            in += (size_t)count * DEN_BLOCK_SECTOR_BYTES;
            absolute += (den_offset_t)count * DEN_DISK_SECTOR_BYTES;
            remaining -= (den_offset_t)count * DEN_DISK_SECTOR_BYTES;
        } else {
            uint32_t take = remaining < (den_offset_t)to_edge
                                ? (uint32_t)remaining
                                : to_edge;
            if (den_disk_read_sectors(disk, sector, 1u, bounce) != 0)
                return -1;
            den_disk_copy(bounce + inside, in, take);
            if (den_disk_write_sectors(disk, sector, 1u, bounce) != 0)
                return -1;
            in += take;
            absolute += (den_offset_t)take;
            remaining -= (den_offset_t)take;
        }
    }
    return 0;
}

static int32_t den_disk_state_read(void *context, uint64_t offset,
                                   void *buffer, uint32_t length);
static int32_t den_disk_state_write(void *context, uint64_t offset,
                                    const void *data, uint32_t length);
static int32_t den_disk_state_flush(void *context);

int den_disk_open_state(struct den_disk_state *state, const struct den_ata *ata,
                        const struct den_ata_ident *ident, den_offset_t base,
                        den_offset_t length, void (*yield)(void *context),
                        void *yield_context)
{
    if (state == NULL)
        return -1;
    if (den_disk_init(&state->disk, ata, ident, base, length, yield,
                      yield_context) != 0)
        return -1;

    state->media.context = &state->disk;
    state->media.read = den_disk_state_read;
    state->media.write = den_disk_state_write;
    state->media.flush = den_disk_state_flush;
    return 0;
}

int den_disk_open_state_protected(
    struct den_disk_state *state, const struct den_ata *ata,
    const struct den_ata_ident *ident, den_offset_t base, den_offset_t length,
    den_offset_t music_base, den_offset_t music_length,
    void (*yield)(void *context), void *yield_context)
{
    if (state == NULL)
        return -1;
    *state = (struct den_disk_state){ 0 };
    if (length == 0u || music_length == 0u ||
        !den_disk_window_fits(ident, base, length) ||
        !den_disk_window_fits(ident, music_base, music_length))
        return -1;

    /* The endpoints fit the drive. Compare inclusive sector spans because
     * even a one-byte state update writes the entire containing sector. */
    den_lba_t state_first = base >> DEN_BLOCK_SECTOR_LOG2;
    den_lba_t state_last = (base + length - 1u) >> DEN_BLOCK_SECTOR_LOG2;
    den_lba_t music_first = music_base >> DEN_BLOCK_SECTOR_LOG2;
    den_lba_t music_last =
        (music_base + music_length - 1u) >> DEN_BLOCK_SECTOR_LOG2;
    if (state_first <= music_last && music_first <= state_last)
        return -1;
    return den_disk_open_state(state, ata, ident, base, length, yield,
                               yield_context);
}

static int32_t den_disk_state_read(void *context, uint64_t offset,
                                   void *buffer, uint32_t length)
{
    if (length > DEN_DISK_MEDIA_LENGTH_MAX)
        return -1;
    /* den_state_media.read's contract is 0 on success, negative on error — a
     * positive byte count here is read as a failure by the log (the write
     * callback is the one that returns its count). */
    if (den_disk_read(context, offset, buffer, (size_t)length) != 0)
        return -1;
    return 0;
}

static int32_t den_disk_state_write(void *context, uint64_t offset,
                                    const void *data, uint32_t length)
{
    if (length > DEN_DISK_MEDIA_LENGTH_MAX)
        return -1;
    if (den_disk_write((struct den_disk *)context, offset, data,
                       (size_t)length) != 0)
        return -1;
    return (int32_t)length;
}

static int32_t den_disk_state_flush(void *context)
{
    return den_disk_flush_sectors((const struct den_disk *)context) == 0 ? 0
                                                                         : -1;
}
