/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The page cache of §12.13: 4 KiB pages over the index file, and a second path
 * that bypasses it.
 *
 * Four-way set-associative, with no divide and no modulo anywhere: the slot
 * count is a power of two, the set is `page & set_mask`
 * (`sets = slots >> 2`), and the way inside a set is chosen by a true LRU
 * order kept packed in one byte per set (four 2-bit way numbers, MRU first).
 * Four pages that collide in one set stay resident together — the alternating
 * access that defeated a direct-mapped slot — and the fifth evicts the least
 * recently used way. The slot count is capped at DEN_INDEX_CACHE_MAX_SLOTS so
 * that packed order always has somewhere to live; the suite measures the miss
 * rate rather than asserting it is low (§14.10).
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

/* 512 sets * 4 ways: the largest cache whose per-set LRU bytes fit here. */
#define DEN_INDEX_CACHE_MAX_SETS 512u
#define DEN_INDEX_CACHE_MAX_SLOTS (DEN_INDEX_CACHE_MAX_SETS * 4u)

struct den_index_cache {
    uint8_t *pages;   /* slots * DEN_INDEX_PAGE_BYTES */
    uint32_t *tags;   /* slots, each a page number or DEN_INDEX_TAG_EMPTY */
    unsigned int slots;

    /* §14.10: every performance number has a counter behind it. */
    uint64_t hits;
    uint64_t misses;
    uint64_t bytes;

    /* Set geometry and replacement state, appended. set_lru[s] packs a set's
     * way order MRU-to-LRU as four 2-bit fields (MRU in bits 1:0). */
    unsigned int sets;
    uint32_t set_mask;
    uint8_t set_lru[DEN_INDEX_CACHE_MAX_SETS];
};

/*
 * `pages` holds slots * 4096 bytes and `tags` holds slots uint32_t, each
 * 4-byte aligned. Both are borrowed for the life of the cache. Returns
 * DEN_INDEX_ERR_ARGUMENT when either is missing, when `slots` is below 4 or
 * not a power of two, or when it exceeds DEN_INDEX_CACHE_MAX_SLOTS.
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
