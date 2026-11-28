/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_index_cache.h"

/*
 * This module is in the image, so it cannot include <string.h>: the pinned
 * compiler provides no libc headers (§13.11). Byte loops, not word loops —
 * ARMv5 faults on an unaligned word access and the lengths here are arbitrary.
 */
static void clear_bytes(void *destination, size_t length)
{
    uint8_t *to = destination;
    for (size_t i = 0; i < length; ++i)
        to[i] = 0;
}

static void copy_bytes(void *destination, const void *source, size_t length)
{
    uint8_t *to = destination;
    const uint8_t *from = source;
    for (size_t i = 0; i < length; ++i)
        to[i] = from[i];
}

int den_index_cache_init(struct den_index_cache *cache, uint8_t *pages,
                         uint32_t *tags, unsigned int slots)
{
    if (cache == NULL || pages == NULL || tags == NULL || slots == 0)
        return DEN_INDEX_ERR_ARGUMENT;

    cache->pages = pages;
    cache->tags = tags;
    cache->slots = slots;
    cache->hits = 0;
    cache->misses = 0;
    cache->bytes = 0;

    for (unsigned int slot = 0; slot < slots; ++slot)
        cache->tags[slot] = DEN_INDEX_TAG_EMPTY;
    return DEN_INDEX_OK;
}

void den_index_cache_clear(struct den_index_cache *cache)
{
    if (cache == NULL || cache->tags == NULL)
        return;
    for (unsigned int slot = 0; slot < cache->slots; ++slot)
        cache->tags[slot] = DEN_INDEX_TAG_EMPTY;
    /* The counters are the record of what happened, not of what is cached:
     * clearing pages does not un-read them. §14.10's numbers must survive a
     * cache reset or a caller could erase a bad miss rate by clearing. */
}

/*
 * One page into its slot. The page number is bounded by the reader before this
 * is reached, so a tag can never equal DEN_INDEX_TAG_EMPTY by accident.
 */
static int load_page(struct den_index_cache *cache, struct den_index *index,
                     uint32_t page)
{
    unsigned int slot = (unsigned int)(page % cache->slots);
    uint8_t *destination = cache->pages + (size_t)slot * DEN_INDEX_PAGE_BYTES;

    uint64_t offset = (uint64_t)page << DEN_INDEX_PAGE_SHIFT;
    uint64_t remaining = index->length - offset;
    size_t length = remaining < DEN_INDEX_PAGE_BYTES ? (size_t)remaining
                                                     : DEN_INDEX_PAGE_BYTES;

    int rc = den_index_fetch(index, offset, destination, length);
    if (rc != DEN_INDEX_OK)
        return rc;

    /* The tail of the last page is not in the file; it must not look like data. */
    if (length < DEN_INDEX_PAGE_BYTES)
        clear_bytes(destination + length, DEN_INDEX_PAGE_BYTES - length);

    cache->tags[slot] = page;
    return DEN_INDEX_OK;
}

int den_index_cache_read(struct den_index_cache *cache,
                         struct den_index *index, uint64_t offset,
                         void *buffer, size_t length)
{
    if (cache == NULL || index == NULL || (buffer == NULL && length != 0))
        return DEN_INDEX_ERR_ARGUMENT;
    if (offset > index->length || (uint64_t)length > index->length - offset)
        return DEN_INDEX_ERR_RANGE;

    uint8_t *out = buffer;
    while (length != 0) {
        uint32_t page = (uint32_t)(offset >> DEN_INDEX_PAGE_SHIFT);
        size_t within = (size_t)(offset & (DEN_INDEX_PAGE_BYTES - 1u));
        size_t chunk = DEN_INDEX_PAGE_BYTES - within;
        if (chunk > length)
            chunk = length;

        unsigned int slot = (unsigned int)(page % cache->slots);
        if (cache->tags[slot] != page) {
            int rc = load_page(cache, index, page);
            if (rc != DEN_INDEX_OK)
                return rc;
            ++cache->misses;
        } else {
            ++cache->hits;
        }

        copy_bytes(out,
                   cache->pages + (size_t)slot * DEN_INDEX_PAGE_BYTES + within,
                   chunk);
        out += chunk;
        offset += chunk;
        length -= chunk;
        cache->bytes += chunk;
    }
    return DEN_INDEX_OK;
}

unsigned int den_index_cache_miss_permille(const struct den_index_cache *cache)
{
    if (cache == NULL)
        return 0;
    uint64_t total = cache->hits + cache->misses;
    if (total == 0)
        return 0;
    /* Permille, integer arithmetic, no float in an image (§13.6). */
    return (unsigned int)((cache->misses * 1000u) / total);
}
