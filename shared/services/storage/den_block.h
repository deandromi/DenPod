/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Sector arithmetic, and nothing else.
 *
 * §9.8 is the reason this module exists: 4 TB is eight billion 512-byte
 * sectors, which does not fit in 32 bits, so every sector number, offset and
 * length here is 64-bit. The module is deliberately arithmetic-only — it holds
 * no device, no buffer and no state — so that the test that proves it needs no
 * hardware to be wrong about.
 */
#ifndef DEN_BLOCK_H
#define DEN_BLOCK_H

#include <stdbool.h>
#include <stdint.h>

/* A sector number. 48 bits from the drive's point of view, kept in 64 (§9.8). */
typedef uint64_t den_lba_t;
/* A byte offset on the disk, or inside a fork. */
typedef uint64_t den_offset_t;

#define DEN_BLOCK_SECTOR_LOG2 9u
#define DEN_BLOCK_SECTOR_BYTES (1u << DEN_BLOCK_SECTOR_LOG2)

/*
 * One ATA command names at most 256 sectors, and the task file encodes 256 as
 * zero. The arithmetic keeps the zero out of the caller's hands.
 */
#define DEN_BLOCK_MAX_SECTORS 256u

/* The addressable ceiling of LBA48, and the 4 TB the design sizes for (§9.7). */
#define DEN_BLOCK_LBA48_LIMIT (1llu << 48)
#define DEN_BLOCK_4TB_SECTORS 8000000000ull

/* sector to byte offset. Total, and 64-bit, which is the whole point. */
den_offset_t den_block_offset(den_lba_t sector);

/* byte offset to sector. False when the offset is not sector-aligned. */
bool den_block_offset_of(den_offset_t offset, den_lba_t *sector);

/* Sectors needed for a byte count, rounded up. Zero bytes needs zero sectors. */
den_lba_t den_block_sectors_for(den_offset_t bytes);

/*
 * The exclusive end of [first, first + count). False when the arithmetic would
 * pass the disk's last sector, so a caller never has to compare a wrapped value.
 */
bool den_block_span_end(den_lba_t first, uint32_t count, den_offset_t *end);

/* Is [first, first + count) inside [0, limit)? count == 0 asks about `first`. */
bool den_block_range_within(den_lba_t first, uint32_t count, den_lba_t limit);

/*
 * How many sectors to move in one command: never zero, never more than
 * DEN_BLOCK_MAX_SECTORS or `most`, and never more than the bytes left.
 */
uint32_t den_block_transfer_sectors(den_offset_t remaining, uint32_t most);

/* LBA48's six task-file bytes, low to high — the order the port writes them. */
void den_block_split_lba48(den_lba_t sector, uint8_t out[6]);

/* The inverse, for reading back a task file in a test. */
den_lba_t den_block_join_lba48(const uint8_t in[6]);

#endif
