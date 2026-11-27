/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Byte ranges over an ATA drive. See den_disk.h for why this is the one place
 * in the lane that blocks, and what it blocks on.
 *
 * No <string.h>: this file is compiled with -nostdinc (§13.8), so the one copy
 * is a loop.
 */
#include "den_disk.h"

#define DEN_DISK_SECTOR_BYTES ((den_offset_t)DEN_BLOCK_SECTOR_BYTES)

static void den_disk_copy(uint8_t *to, const uint8_t *from, uint32_t length)
{
    uint32_t i;

    for (i = 0; i < length; ++i)
        to[i] = from[i];
}

/*
 * One command, polled to completion. The yield goes here and not in the caller
 * so that every path — the reader's mount, its catalog walk, its file reads —
 * gives the loop a turn with the same granularity.
 */
static int den_disk_read_sectors(const struct den_disk *disk, den_lba_t sector,
                                uint32_t count, void *buffer)
{
    struct den_ata_request request;
    den_ata_status status;

    status = den_ata_begin(&request, disk->ata, disk->ident, sector, count,
                           buffer);
    if (status != DEN_ATA_OK)
        return -1;

    for (;;) {
        status = den_ata_poll(&request, disk->ata);
        if (status == DEN_ATA_OK)
            return 0;
        if (status != DEN_ATA_BUSY)
            return -1;
        if (disk->yield != NULL)
            disk->yield(disk->yield_context);
    }
}

int den_disk_init(struct den_disk *disk, const struct den_ata *ata,
                  const struct den_ata_ident *ident, den_offset_t base,
                  den_offset_t length, void (*yield)(void *context),
                  void *yield_context)
{
    if (disk == NULL || ata == NULL || ident == NULL)
        return -1;
    if (ident->sectors > DEN_BLOCK_LBA48_LIMIT)
        return -1;
    if (base > den_block_offset(ident->sectors))
        return -1;
    if (length > den_block_offset(ident->sectors) - base)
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

    if (disk == NULL)
        return -1;
    if (length > 0u && buffer == NULL)
        return -1;
    if ((den_offset_t)offset > disk->length)
        return -1;
    if (remaining > disk->length - (den_offset_t)offset)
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
