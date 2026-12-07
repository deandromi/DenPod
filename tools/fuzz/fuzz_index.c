/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_index.c — §9.9's index reader and §12.13's page cache behind
 * LLVMFuzzerTestOneInput.
 *
 * The input is the index file: a den_index_read_fn serves data[..size] with
 * exact-range bounds, den_index_open parses the 512-byte header and the
 * anchors, and then a bounded sequence of operations derived from the same
 * bytes asks for records, order positions, text, anchors and seek anchors.
 * Every index is checked against the header the reader itself accepted, so a
 * corrupt count can only make an operation refuse, never index past a region.
 *
 * The cache is four pages of caller-owned memory: the reader owns no heap and
 * neither does this harness.
 */

#include <stddef.h>
#include <stdint.h>

#include "den_fuzz_common.h"
#include "den_index.h"
#include "den_index_cache.h"

#define FUZZ_CACHE_SLOTS 4u
#define FUZZ_TEXT_MAX 256u
#define FUZZ_OPS_MAX 24u
#define FUZZ_RAW_MAX 64u

struct fuzz_file
{
    const uint8_t *data;
    size_t size;
};

static struct den_index s_index;
static struct den_index_cache s_cache;
static uint8_t s_pages[FUZZ_CACHE_SLOTS * DEN_INDEX_PAGE_BYTES];
static uint32_t s_tags[FUZZ_CACHE_SLOTS];
static char s_text[FUZZ_TEXT_MAX];

/* den_index_read_fn over the input: exact ranges only. */
static int file_read(void *context, uint64_t offset, void *buffer, size_t length)
{
    struct fuzz_file *file = (struct fuzz_file *)context;
    uint8_t *out = (uint8_t *)buffer;
    size_t i;

    if (length == 0u)
    {
        return 0;
    }
    if (offset > (uint64_t)file->size)
    {
        return -1;
    }
    if ((uint64_t)length > (uint64_t)file->size - offset)
    {
        return -1;
    }
    for (i = 0u; i < length; ++i)
    {
        out[i] = file->data[(size_t)offset + i];
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct fuzz_file file;
    uint32_t records;
    uint32_t ops;
    uint32_t i;

    if (size < DEN_INDEX_HEADER_BYTES)
    {
        return 0;
    }
    file.data = data;
    file.size = size;
    if (den_index_open(&s_index, file_read, &file, (uint64_t)size) !=
        DEN_INDEX_OK)
    {
        return 0;
    }
    if (den_index_cache_init(&s_cache, s_pages, s_tags, FUZZ_CACHE_SLOTS) !=
        DEN_INDEX_OK)
    {
        return 0;
    }

    records = s_index.header.records;
    ops = 1u + (uint32_t)(data[0] % FUZZ_OPS_MAX);
    for (i = 0u; i < ops; ++i)
    {
        size_t at = 1u + (size_t)i * 8u;
        uint32_t value = 0u;

        if (at + 4u <= size)
        {
            value = den_fuzz_le32(data + at);
        }
        switch ((value >> 28) % 6u)
        {
        case 0u:
        {
            struct den_index_record record;

            (void)den_index_record(&s_index, &s_cache,
                                   (records == 0u) ? 0u : value % records,
                                   &record);
            break;
        }
        case 1u:
        {
            uint32_t number = 0u;

            (void)den_index_order_position(
                &s_index, &s_cache, (value >> 8) % (DEN_INDEX_ORDER_COUNT + 1u),
                (records == 0u) ? 0u : (value >> 16) % records, &number);
            break;
        }
        case 2u:
        {
            uint32_t offset = 0u;

            if (s_index.header.text_bytes != 0u)
            {
                offset = (uint32_t)(value % s_index.header.text_bytes);
            }
            (void)den_index_text(&s_index, &s_cache, offset, s_text,
                                 sizeof s_text);
            /* And one capacity the buffer cannot hold, to see the refusal. */
            if (s_index.header.text_bytes != 0u)
            {
                (void)den_index_text(&s_index, &s_cache, offset, s_text, 1u);
            }
            break;
        }
        case 3u:
        {
            struct den_index_anchor anchor;

            (void)den_index_anchor(&s_index,
                                   (value >> 8) % (DEN_INDEX_ANCHOR_COUNT + 1u),
                                   &anchor);
            break;
        }
        case 4u:
        {
            uint64_t position = 0u;

            (void)den_index_seek_anchor(
                &s_index, &s_cache, (records == 0u) ? 0u : value % records,
                (value >> 8) % (DEN_INDEX_SEEK_ANCHORS + 1u), &position);
            break;
        }
        default:
        {
            uint8_t raw[FUZZ_RAW_MAX];
            uint64_t offset = (uint64_t)value % ((uint64_t)size + 1u);
            size_t length = (size_t)((value >> 8) % FUZZ_RAW_MAX);

            if (offset > (uint64_t)size)
            {
                offset = (uint64_t)size;
            }
            if ((uint64_t)length > (uint64_t)size - offset)
            {
                length = (size_t)((uint64_t)size - offset);
            }
            (void)den_index_fetch(&s_index, offset, raw, length);
            (void)den_index_read_direct(&s_index, offset, raw, length);
            den_index_cache_clear(&s_cache);
            break;
        }
        }
    }

    (void)den_index_counters(&s_index);
    (void)den_index_cache_miss_permille(&s_cache);
    return 0;
}
