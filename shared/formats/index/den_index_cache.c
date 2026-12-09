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

/*
 * `page % slots`, without a divide helper. A power-of-two slot count — the
 * shape the reader's callers use — is a mask; any other count is a
 * shift-subtract remainder, because the divisor is chosen at run time and 96
 * has a factor of three. `slots` is never zero: den_index_cache_init refuses it.
 */
static unsigned int cache_slot(uint32_t page, unsigned int slots)
{
    if (slots == 0u)
        return 0u;
    if ((slots & (slots - 1u)) == 0u)
        return (unsigned int)(page & (uint32_t)(slots - 1u));

    {
        uint32_t remainder = 0u;
        for (unsigned int bit = 32u; bit-- > 0u; ) {
            uint64_t shifted = ((uint64_t)remainder << 1) |
                               ((uint64_t)(page >> bit) & 1ull);
            if (shifted >= (uint64_t)slots)
                shifted -= (uint64_t)slots;
            remainder = (uint32_t)shifted;
        }
        return (unsigned int)remainder;
    }
}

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

int den_index_cache_init(struct den_index_cache *cache, uint8_t *pages,
                         uint32_t *tags, unsigned int slots)
{
    if (cache == NULL || pages == NULL || tags == NULL || slots == 0 ||
        (((uintptr_t)tags & (sizeof(uint32_t) - 1u)) != 0u))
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
    unsigned int slot = cache_slot(page, cache->slots);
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
    if (cache == NULL || index == NULL || (buffer == NULL && length != 0) ||
        cache->slots == 0u || cache->tags == NULL || cache->pages == NULL)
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

        unsigned int slot = cache_slot(page, cache->slots);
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
    /* Permille, integer arithmetic, no float in an image (§13.6). The divide
     * is the shift-subtract helper above, so the object imports no
     * __aeabi_uidivmod or __aeabi_uldivmod either (§13.9). */
    return (unsigned int)u64_divide(cache->misses * 1000u, total);
}
