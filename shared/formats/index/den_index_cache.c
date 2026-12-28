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

#define CACHE_WAYS 4u
/* MRU way 0, then ways 1, 2, and LRU way 3: four 2-bit fields. */
#define CACHE_LRU_INIT 0xe4u

/*
 * `numerator / denominator` for 64-bit values, by shift-subtract. The carrier
 * bits make the loop correct even when `remainder << 1` would overflow; the
 * hit total and the permille numerator stay nowhere near that, but a divide is
 * a divide and this one has to be exact for every input (§13.9).
 */
static uint64_t u64_divide(uint64_t numerator, uint64_t denominator)
{
    uint64_t quotient = 0u;
    uint64_t remainder = 0u;
    unsigned int bit;

    if (denominator == 0u)
        return 0u;
    for (bit = 64u; bit-- > 0u; ) {
        uint64_t carry = remainder >> 63;

        remainder = (remainder << 1) | ((numerator >> bit) & 1u);
        quotient <<= 1;
        if ((carry != 0u) || (remainder >= denominator)) {
            remainder -= denominator;
            quotient |= 1u;
        }
    }
    return quotient;
}

/* A usable geometry: at least one full set, a power of two, within the cap. */
static int cache_geometry_ok(unsigned int slots)
{
    if (slots < CACHE_WAYS)
        return 0;
    if ((slots & (slots - 1u)) != 0u)
        return 0;
    return slots <= DEN_INDEX_CACHE_MAX_SLOTS;
}

static uint32_t cache_set_mask(const struct den_index_cache *cache)
{
    return (uint32_t)((cache->slots >> 2) - 1u);
}

/* Every set back to ways 0,1,2,3 from MRU to LRU. Counters are untouched. */
static void cache_lru_reset(struct den_index_cache *cache)
{
    unsigned int sets = cache->slots >> 2;
    unsigned int set;

    for (set = 0; set < sets; ++set)
        cache->set_lru[set] = (uint8_t)CACHE_LRU_INIT;
}

/* Move `way` to most-recently-used in its set's packed order. */
static void cache_lru_touch(struct den_index_cache *cache, unsigned int set,
                            unsigned int way)
{
    uint8_t order = cache->set_lru[set];
    uint8_t ranked[CACHE_WAYS];
    unsigned int used = 0;
    unsigned int rank;

    ranked[used] = (uint8_t)way;
    ++used;
    for (rank = 0; rank < CACHE_WAYS; ++rank) {
        unsigned int other =
            (unsigned int)(((uint32_t)order >> (rank * 2u)) & 3u);
        if (other != way) {
            ranked[used] = (uint8_t)other;
            ++used;
        }
    }
    cache->set_lru[set] = (uint8_t)((uint32_t)ranked[0] |
                                    ((uint32_t)ranked[1] << 2) |
                                    ((uint32_t)ranked[2] << 4) |
                                    ((uint32_t)ranked[3] << 6));
}

/* An empty way if the set has one, otherwise its least recently used way. */
static unsigned int cache_victim(const struct den_index_cache *cache,
                                 unsigned int set)
{
    unsigned int base = set << 2;
    unsigned int way;

    for (way = 0; way < CACHE_WAYS; ++way) {
        if (cache->tags[base + way] == DEN_INDEX_TAG_EMPTY)
            return way;
    }
    return (unsigned int)(((uint32_t)cache->set_lru[set] >> 6) & 3u);
}

/* Locate a page in its set. Returns 1 and fills the outputs on a hit. */
static int cache_find(const struct den_index_cache *cache, uint32_t page,
                      unsigned int *set_out, unsigned int *way_out,
                      unsigned int *slot_out)
{
    uint32_t set = page & cache_set_mask(cache);
    unsigned int base = (unsigned int)(set << 2);
    unsigned int way;

    for (way = 0; way < CACHE_WAYS; ++way) {
        if (cache->tags[base + way] == page) {
            *set_out = (unsigned int)set;
            *way_out = way;
            *slot_out = base + way;
            return 1;
        }
    }
    return 0;
}

/*
 * One page into the victim way of its set. The page number is bounded by the
 * reader before this is reached, so a tag can never equal DEN_INDEX_TAG_EMPTY
 * by accident.
 */
static int load_page(struct den_index_cache *cache, struct den_index *index,
                     uint32_t page, unsigned int *slot_out)
{
    uint32_t set32 = page & cache_set_mask(cache);
    unsigned int set = (unsigned int)set32;
    unsigned int way = cache_victim(cache, set);
    unsigned int slot = (set << 2) + way;
    uint8_t *destination = cache->pages + (size_t)slot * DEN_INDEX_PAGE_BYTES;
    uint64_t offset = (uint64_t)page << DEN_INDEX_PAGE_SHIFT;
    uint64_t remaining = index->length - offset;
    size_t length = remaining < DEN_INDEX_PAGE_BYTES ? (size_t)remaining
                                                     : DEN_INDEX_PAGE_BYTES;
    /* A failed backing read may already have overwritten the victim's bytes. */
    cache->tags[slot] = DEN_INDEX_TAG_EMPTY;
    int rc = den_index_fetch(index, offset, destination, length);

    if (rc != DEN_INDEX_OK)
        return rc;

    /* The tail of the last page is not in the file; it must not look like data. */
    if (length < DEN_INDEX_PAGE_BYTES)
        clear_bytes(destination + length, DEN_INDEX_PAGE_BYTES - length);

    cache->tags[slot] = page;
    cache_lru_touch(cache, set, way);
    *slot_out = slot;
    return DEN_INDEX_OK;
}

int den_index_cache_init(struct den_index_cache *cache, uint8_t *pages,
                         uint32_t *tags, unsigned int slots)
{
    if (cache == NULL || pages == NULL || tags == NULL ||
        !cache_geometry_ok(slots) ||
        (((uintptr_t)tags & (sizeof(uint32_t) - 1u)) != 0u))
        return DEN_INDEX_ERR_ARGUMENT;

    cache->pages = pages;
    cache->tags = tags;
    cache->slots = slots;
    cache->sets = slots >> 2;
    cache->set_mask = (uint32_t)(cache->sets - 1u);
    cache->hits = 0;
    cache->misses = 0;
    cache->bytes = 0;

    for (unsigned int slot = 0; slot < slots; ++slot)
        cache->tags[slot] = DEN_INDEX_TAG_EMPTY;
    cache_lru_reset(cache);
    return DEN_INDEX_OK;
}

void den_index_cache_clear(struct den_index_cache *cache)
{
    if (cache == NULL || cache->tags == NULL || !cache_geometry_ok(cache->slots))
        return;
    for (unsigned int slot = 0; slot < cache->slots; ++slot)
        cache->tags[slot] = DEN_INDEX_TAG_EMPTY;
    cache_lru_reset(cache);
    /* The counters are the record of what happened, not of what is cached:
     * clearing pages does not un-read them. §14.10's numbers must survive a
     * cache reset or a caller could erase a bad miss rate by clearing. */
}

int den_index_cache_read(struct den_index_cache *cache,
                         struct den_index *index, uint64_t offset,
                         void *buffer, size_t length)
{
    if (cache == NULL || index == NULL || (buffer == NULL && length != 0) ||
        !cache_geometry_ok(cache->slots) || cache->tags == NULL ||
        cache->pages == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (offset > index->length || (uint64_t)length > index->length - offset)
        return DEN_INDEX_ERR_RANGE;

    uint8_t *out = buffer;
    while (length != 0) {
        uint32_t page = (uint32_t)(offset >> DEN_INDEX_PAGE_SHIFT);
        size_t within = (size_t)(offset & (DEN_INDEX_PAGE_BYTES - 1u));
        size_t chunk = DEN_INDEX_PAGE_BYTES - within;
        unsigned int set = 0;
        unsigned int way = 0;
        unsigned int slot = 0;
        if (chunk > length)
            chunk = length;

        if (cache_find(cache, page, &set, &way, &slot) == 0) {
            int rc = load_page(cache, index, page, &slot);
            if (rc != DEN_INDEX_OK)
                return rc;
            ++cache->misses;
        } else {
            cache_lru_touch(cache, set, way);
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
    /* Permille, integer arithmetic, no float in an image (§13.6). The divide
     * is the shift-subtract helper above, so the object imports no
     * __aeabi_uidivmod or __aeabi_uldivmod either (§13.9). */
    return (unsigned int)u64_divide(cache->misses * 1000u, total);
}
