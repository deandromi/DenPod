/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Sector arithmetic. See den_block.h for why every operand is 64-bit.
 *
 * The one rule this file is written against: nothing here may pass through a
 * 32-bit intermediate. Every narrowing is an explicit cast on a value already
 * known to fit, which is what -Wconversion is for (§13.8).
 */
#include "den_block.h"

#include <stddef.h>

den_offset_t den_block_offset(den_lba_t sector)
{
    return sector << DEN_BLOCK_SECTOR_LOG2;
}

bool den_block_offset_of(den_offset_t offset, den_lba_t *sector)
{
    if (sector == NULL)
        return false;
    if ((offset & (den_offset_t)(DEN_BLOCK_SECTOR_BYTES - 1u)) != 0)
        return false;
    *sector = offset >> DEN_BLOCK_SECTOR_LOG2;
    return true;
}

den_lba_t den_block_sectors_for(den_offset_t bytes)
{
    den_lba_t sectors = bytes >> DEN_BLOCK_SECTOR_LOG2;

    if ((bytes & (den_offset_t)(DEN_BLOCK_SECTOR_BYTES - 1u)) != 0)
        ++sectors;
    return sectors;
}

bool den_block_span_end(den_lba_t first, uint32_t count, den_offset_t *end)
{
    den_lba_t total;

    if (end == NULL)
        return false;
    if (first >= DEN_BLOCK_LBA48_LIMIT)
        return false;
    if ((den_lba_t)count > DEN_BLOCK_LBA48_LIMIT - first)
        return false;
    total = first + (den_lba_t)count;
    *end = den_block_offset(total);
    return true;
}

bool den_block_range_within(den_lba_t first, uint32_t count, den_lba_t limit)
{
    if (limit > DEN_BLOCK_LBA48_LIMIT)
        limit = DEN_BLOCK_LBA48_LIMIT;
    if (first > limit)
        return false;
    return (den_lba_t)count <= limit - first;
}

uint32_t den_block_transfer_sectors(den_offset_t remaining, uint32_t most)
{
    den_lba_t sectors;

    if (remaining == 0 || most == 0)
        return 0;
    sectors = den_block_sectors_for(remaining);
    if (sectors > (den_lba_t)most)
        sectors = (den_lba_t)most;
    if (sectors > (den_lba_t)DEN_BLOCK_MAX_SECTORS)
        sectors = (den_lba_t)DEN_BLOCK_MAX_SECTORS;
    /* remaining > 0 and most > 0, so the clamp above cannot reach zero. */
    return (uint32_t)sectors;
}

void den_block_split_lba48(den_lba_t sector, uint8_t out[6])
{
    unsigned int i;

    for (i = 0; i < 6u; ++i)
        out[i] = (uint8_t)(sector >> (8u * i));
}

den_lba_t den_block_join_lba48(const uint8_t in[6])
{
    den_lba_t sector = 0;
    unsigned int i;

    for (i = 0; i < 6u; ++i)
        sector |= (den_lba_t)in[i] << (8u * i);
    return sector;
}
