/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * library_fixture.c — the one fixture behind both library suites.
 *
 * The fixture index itself is the storage lane's index_fixture.c, compiled
 * rather than copied (§3.1.2): one generator for one format, and it shares no
 * code with the reader or the model. This file adds only what the two suites
 * share around it: the byte-range seam, the caller-owned index and cache, and
 * the open library.
 */
#include "library_fixture.h"

#include <string.h>

#define SLOTS 64u
#define LOCAL_SLOTS 8u

static struct index_fixture fixture;
static uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
static uint32_t tags[SLOTS];
static int fixture_ready;

/* The caller's two borrowed objects, beside each other: the index is layer 4's
 * and the library only points at it. */
struct memory_file file;
struct den_index index_reader;
struct den_index_cache cache;
struct den_model_library library;

static uint8_t local_pages[LOCAL_SLOTS * DEN_INDEX_PAGE_BYTES];
static uint32_t local_tags[LOCAL_SLOTS];
static struct den_index local_index;
static struct den_index_cache local_cache;

int memory_read(void *context, uint64_t offset, void *buffer, size_t length)
{
    struct memory_file *memory = context;

    if (memory == NULL || offset > memory->size ||
        (uint64_t)length > memory->size - offset)
        return -1;
    if (memory->fail_after != 0u && memory->fail_offset >= offset &&
        (memory->fail_offset - offset) < (uint64_t)length)
    {
        ++memory->fail_seen;
        if (memory->fail_seen >= memory->fail_after)
            return -1;
    }
    memcpy(buffer, memory->bytes + offset, length);
    ++memory->reads;
    return 0;
}

int missing_read(void *context, uint64_t offset, void *buffer,
                 size_t length)
{
    (void)context;
    (void)offset;
    (void)buffer;
    (void)length;
    return -1;
}

int ensure_library(void)
{
    if (fixture_ready)
        return 0;
    if (index_fixture_build(&fixture, RECORDS, 0u, 0u) != 0)
        return -1;
    file.bytes = fixture.bytes;
    file.size = fixture.size;
    file.reads = 0;
    file.fail_offset = 0u;
    file.fail_after = 0u;
    file.fail_seen = 0u;
    if (den_index_cache_init(&cache, pages, tags, SLOTS) != DEN_INDEX_OK)
        return -1;
    if (den_index_open(&index_reader, memory_read, &file,
                       (uint64_t)file.size) != DEN_INDEX_OK)
        return -1;
    if (den_model_library_open(&library, &index_reader, &cache) !=
        DEN_MODEL_LIBRARY_OK)
        return -1;
    fixture_ready = 1;
    return 0;
}

void store32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

int reopen_local(struct den_model_library *local_library,
                 struct memory_file *local_file)
{
    if (den_index_cache_init(&local_cache, local_pages, local_tags,
                             LOCAL_SLOTS) != DEN_INDEX_OK)
        return -1;
    if (den_index_open(&local_index, memory_read, local_file,
                       (uint64_t)local_file->size) != DEN_INDEX_OK)
        return -1;
    if (den_model_library_open(local_library, &local_index, &local_cache) !=
        DEN_MODEL_LIBRARY_OK)
        return -1;
    return 0;
}

int open_local(struct den_model_library *local_library,
               struct index_fixture *local,
               struct memory_file *local_file, uint32_t records)
{
    if (index_fixture_build(local, records, 0u, 0u) != 0)
        return -1;
    memset(local_file, 0, sizeof(*local_file));
    local_file->bytes = local->bytes;
    local_file->size = local->size;
    return reopen_local(local_library, local_file);
}
