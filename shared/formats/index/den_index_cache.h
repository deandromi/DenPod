/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The page cache of §12.13: 4 KiB pages over the index file, and a second path
 * that bypasses it.
 *
 * Direct-mapped, not LRU. A slot is chosen by `page % slots`, so a hit costs
 * one modulo and no list surgery, and the worst case is stated instead of
 * hoped for: two pages that share a slot evict each other on every alternating
 * access. The page orders the companion writes are sequential (§9.11), which is
 * the pattern this is for; the suite measures the miss rate rather than
 * asserting it is low (§14.10).
 *
 * The cache owns no memory. The slot bytes and the tags are two buffers the
 * caller passes in at init, which is §12.10's no-heap rule arriving here as an
 * argument list.
 *
 * Both are typed: `pages` is bytes because a page is copied byte by byte, and
 * `tags` is uint32_t because a tag is compared and stored as a word. The old
 * void* arguments let a caller hand over a byte array that the cache then read
 * as a uint32_t, which is an unaligned word access on ARM926 — the fault
 * §12.15's typed boundaries exist to prevent.
 */
#ifndef DEN_INDEX_CACHE_H
#define DEN_INDEX_CACHE_H

#include "den_index.h"

#include <stddef.h>
#include <stdint.h>

/* An empty tag. No page of a real file has this number: it needs 2^32 pages,
 * which at 4 KiB is 16 TiB — past §9.8's ceiling. */
#define DEN_INDEX_TAG_EMPTY 0xffffffffu

struct den_index_cache {
    uint8_t *pages;   /* slots * DEN_INDEX_PAGE_BYTES */
    uint32_t *tags;   /* slots, each a page number or DEN_INDEX_TAG_EMPTY */
    unsigned int slots;

    /* §14.10: every performance number has a counter behind it. */
    uint64_t hits;
    uint64_t misses;
    uint64_t bytes;
};

/*
 * `pages` holds slots * 4096 bytes and `tags` holds slots uint32_t, each
 * 4-byte aligned. Both are borrowed for the life of the cache. Returns
 * DEN_INDEX_ERR_ARGUMENT when either is missing or `slots` is zero.
 */
int den_index_cache_init(struct den_index_cache *cache, uint8_t *pages,
                         uint32_t *tags, unsigned int slots);

/* Forget every page, keeping the counters. */
void den_index_cache_clear(struct den_index_cache *cache);

/*
 * Read `length` bytes at `offset` through the cache. The range must be inside
 * the file; the index reader checks that before calling. A range that crosses a
 * page boundary is two reads, which is why the caller's records are 64 bytes
 * and page-aligned regions are not assumed.
 */
int den_index_cache_read(struct den_index_cache *cache,
                         struct den_index *index, uint64_t offset,
                         void *buffer, size_t length);

/* The miss rate in permille, so it is an integer and not a float (§13.6). */
unsigned int den_index_cache_miss_permille(const struct den_index_cache *cache);

#endif
