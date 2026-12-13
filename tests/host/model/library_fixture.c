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

#include <stdlib.h>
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

/* Little-endian field access over the legacy fixture's bytes. The builder
 * reads the file the way the reader's parse_header lays it out; these are
 * the test's own, not the reader's. */
static uint32_t load32(const uint8_t *bytes, uint64_t offset)
{
    const uint8_t *at = bytes + offset;

    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) |
           ((uint32_t)at[3] << 24);
}

static uint64_t load64(const uint8_t *bytes, uint64_t offset)
{
    return (uint64_t)load32(bytes, offset) |
           ((uint64_t)load32(bytes, offset + 4u) << 32);
}

static void store64_at(uint8_t *bytes, uint64_t offset, uint64_t value)
{
    store32(bytes + offset, (uint32_t)value);
    store32(bytes + offset + 4u, (uint32_t)(value >> 32));
}

struct builder_artist {
    uint32_t first;
    uint32_t tracks;
    uint32_t artist_id;
    uint32_t first_record;
};

struct builder_album {
    uint32_t first;
    uint32_t tracks;
    uint32_t album_id;
    uint32_t artist_id;
    uint32_t first_record;
};

struct builder_link {
    uint32_t artist_id;
    uint32_t album_index;
};

struct builder_hash {
    uint64_t hash;
    uint32_t record;
};

static int link_order(const void *left, const void *right)
{
    const struct builder_link *a = left;
    const struct builder_link *b = right;

    if (a->artist_id != b->artist_id)
        return a->artist_id < b->artist_id ? -1 : 1;
    if (a->album_index != b->album_index)
        return a->album_index < b->album_index ? -1 : 1;
    return 0;
}

static int hash_order(const void *left, const void *right)
{
    const struct builder_hash *a = left;
    const struct builder_hash *b = right;

    if (a->hash != b->hash)
        return a->hash < b->hash ? -1 : 1;
    if (a->record != b->record)
        return a->record < b->record ? -1 : 1;
    return 0;
}

static int library_v11_build_impl(struct library_v11 *v11, uint32_t records,
                                  uint32_t unsorted, int many_artists)
{
    struct builder_artist *artists = NULL;
    struct builder_album *albums = NULL;
    struct builder_link *links = NULL;
    struct builder_hash *hashes = NULL;
    uint8_t *records_at;
    uint8_t *orders_at;
    uint64_t records_offset;
    uint64_t orders_offset;
    uint64_t artist_dir_offset;
    uint64_t album_dir_offset;
    uint64_t artist_albums_offset;
    uint64_t hash_index_offset;
    uint64_t total;
    uint32_t artist_count = 0;
    uint32_t album_count = 0;
    uint32_t format_counts[7] = { 0 };
    uint32_t position;
    uint32_t i;
    unsigned int format;

    memset(v11, 0, sizeof(*v11));
    if (records == 0u || (many_artists && unsorted != 0u))
        return -1;
    if (index_fixture_build(&v11->legacy, records, unsorted, 0u) != 0)
        return -1;

    records_offset = load64(v11->legacy.bytes, 24u);
    orders_offset = load64(v11->legacy.bytes, 40u);
    records_at = v11->legacy.bytes + records_offset;
    orders_at = v11->legacy.bytes + orders_offset;

    if (many_artists)
    {
        uint8_t *anchors_at = v11->legacy.bytes + load64(v11->legacy.bytes, 48u);
        uint32_t firsts[26];
        uint32_t counts[26] = { 0 };

        for (i = 0; i < 26u; ++i)
            firsts[i] = records;
        for (i = 0; i < records; ++i)
        {
            uint32_t artist = i / 10u;
            uint32_t bucket = artist % 26u;

            store32(records_at + (uint64_t)i * DEN_INDEX_RECORD_BYTES + 48u,
                    artist);
            store32(orders_at + (uint64_t)i * 4u, i);
            if (i < firsts[bucket])
                firsts[bucket] = i;
            /* One interval per bucket: only the bucket's own first artist
             * (ids 0..25, ten records each) is anchored, so the 26 intervals
             * stay disjoint as den_index_open requires. Later artists with
             * the same residue are not contiguous in this order. */
            if (artist < 26u)
                ++counts[bucket];
        }
        memset(anchors_at, 0, DEN_INDEX_ANCHOR_COUNT * 8u);
        for (i = 0; i < 26u; ++i)
        {
            store32(anchors_at + (uint64_t)i * 8u, firsts[i]);
            store32(anchors_at + (uint64_t)i * 8u + 4u, counts[i]);
        }
        store32(anchors_at + (uint64_t)26u * 8u, records);
    }

    artists = malloc((size_t)records * sizeof(*artists));
    albums = malloc((size_t)records * sizeof(*albums));
    links = malloc((size_t)records * sizeof(*links));
    hashes = malloc((size_t)records * sizeof(*hashes));
    if (artists == NULL || albums == NULL || links == NULL || hashes == NULL)
        goto fail;

    position = 0;
    while (position < records)
    {
        uint32_t first_record = load32(orders_at, (uint64_t)position * 4u);
        uint32_t artist_id = load32(
            records_at, (uint64_t)first_record * DEN_INDEX_RECORD_BYTES + 48u);
        uint32_t start = position;

        ++position;
        while (position < records)
        {
            uint32_t at = load32(orders_at, (uint64_t)position * 4u);

            if (load32(records_at,
                       (uint64_t)at * DEN_INDEX_RECORD_BYTES + 48u) != artist_id)
                break;
            ++position;
        }
        artists[artist_count].first = start;
        artists[artist_count].tracks = position - start;
        artists[artist_count].artist_id = artist_id;
        artists[artist_count].first_record = first_record;
        ++artist_count;
    }

    position = 0;
    while (position < records)
    {
        uint32_t at = load32(orders_at,
                             (uint64_t)records * 4u + (uint64_t)position * 4u);
        uint32_t album_id = load32(
            records_at, (uint64_t)at * DEN_INDEX_RECORD_BYTES + 44u);
        uint32_t artist_id = load32(
            records_at, (uint64_t)at * DEN_INDEX_RECORD_BYTES + 48u);
        uint32_t start = position;

        ++position;
        while (position < records)
        {
            uint32_t next_at = load32(
                orders_at, (uint64_t)records * 4u + (uint64_t)position * 4u);

            if (load32(records_at,
                       (uint64_t)next_at * DEN_INDEX_RECORD_BYTES + 44u) !=
                album_id)
                break;
            ++position;
        }
        albums[album_count].first = start;
        albums[album_count].tracks = position - start;
        albums[album_count].album_id = album_id;
        albums[album_count].artist_id = artist_id;
        albums[album_count].first_record = at;
        ++album_count;
    }

    for (i = 0; i < album_count; ++i)
    {
        links[i].artist_id = albums[i].artist_id;
        links[i].album_index = i;
    }
    qsort(links, (size_t)album_count, sizeof(*links), link_order);

    for (i = 0; i < records; ++i)
    {
        uint8_t format_byte =
            records_at[(uint64_t)i * DEN_INDEX_RECORD_BYTES + 38u];

        if (format_byte < 7u)
            ++format_counts[format_byte];
        hashes[i].hash =
            load64(records_at, (uint64_t)i * DEN_INDEX_RECORD_BYTES);
        hashes[i].record = i;
    }
    qsort(hashes, (size_t)records, sizeof(*hashes), hash_order);

    artist_dir_offset = (uint64_t)v11->legacy.size;
    album_dir_offset =
        artist_dir_offset + (uint64_t)artist_count * DEN_INDEX_ARTIST_DIR_BYTES;
    artist_albums_offset =
        album_dir_offset + (uint64_t)album_count * DEN_INDEX_ALBUM_DIR_BYTES;
    hash_index_offset = artist_albums_offset +
                        (uint64_t)album_count * DEN_INDEX_ARTIST_ALBUM_BYTES;
    total = hash_index_offset + (uint64_t)records * DEN_INDEX_HASH_ENTRY_BYTES;

    v11->bytes = calloc(1, (size_t)total);
    if (v11->bytes == NULL)
        goto fail;
    memcpy(v11->bytes, v11->legacy.bytes, v11->legacy.size);

    store32(v11->bytes + 76,
            load32(v11->bytes, 76u) | DEN_INDEX_HEADER_FLAG_DIRS);
    store32(v11->bytes + 128, artist_count);
    store32(v11->bytes + 132, album_count);
    for (format = 0; format < 7u; ++format)
        store32(v11->bytes + 136u + (uint64_t)format * 4u,
                format_counts[format]);
    store64_at(v11->bytes, 168u, artist_dir_offset);
    store64_at(v11->bytes, 176u,
               (uint64_t)artist_count * DEN_INDEX_ARTIST_DIR_BYTES);
    store64_at(v11->bytes, 184u, album_dir_offset);
    store64_at(v11->bytes, 192u,
               (uint64_t)album_count * DEN_INDEX_ALBUM_DIR_BYTES);
    store64_at(v11->bytes, 200u, artist_albums_offset);
    store64_at(v11->bytes, 208u,
               (uint64_t)album_count * DEN_INDEX_ARTIST_ALBUM_BYTES);
    store64_at(v11->bytes, 216u, hash_index_offset);
    store64_at(v11->bytes, 224u, (uint64_t)records * DEN_INDEX_HASH_ENTRY_BYTES);

    for (i = 0; i < artist_count; ++i)
    {
        uint64_t at = artist_dir_offset + (uint64_t)i * DEN_INDEX_ARTIST_DIR_BYTES;

        store32(v11->bytes + at, artists[i].first);
        store32(v11->bytes + at + 4u, artists[i].tracks);
        store32(v11->bytes + at + 8u, artists[i].artist_id);
        store32(v11->bytes + at + 12u, artists[i].first_record);
    }
    for (i = 0; i < album_count; ++i)
    {
        uint64_t at = album_dir_offset + (uint64_t)i * DEN_INDEX_ALBUM_DIR_BYTES;

        store32(v11->bytes + at, albums[i].first);
        store32(v11->bytes + at + 4u, albums[i].tracks);
        store32(v11->bytes + at + 8u, albums[i].album_id);
        store32(v11->bytes + at + 12u, albums[i].artist_id);
        store32(v11->bytes + at + 16u, albums[i].first_record);
    }
    for (i = 0; i < album_count; ++i)
    {
        uint64_t at =
            artist_albums_offset + (uint64_t)i * DEN_INDEX_ARTIST_ALBUM_BYTES;

        store32(v11->bytes + at, links[i].artist_id);
        store32(v11->bytes + at + 4u, links[i].album_index);
    }
    for (i = 0; i < records; ++i)
    {
        uint64_t at = hash_index_offset + (uint64_t)i * DEN_INDEX_HASH_ENTRY_BYTES;

        store64_at(v11->bytes, at, hashes[i].hash);
        store32(v11->bytes + at + 8u, hashes[i].record);
    }

    v11->size = (size_t)total;
    v11->records = records;
    v11->artists = artist_count;
    v11->albums = album_count;

    free(artists);
    free(albums);
    free(links);
    free(hashes);
    return 0;

fail:
    free(artists);
    free(albums);
    free(links);
    free(hashes);
    free(v11->bytes);
    v11->bytes = NULL;
    index_fixture_free(&v11->legacy);
    return -1;
}

int library_v11_build(struct library_v11 *v11, uint32_t records,
                      uint32_t unsorted)
{
    return library_v11_build_impl(v11, records, unsorted, 0);
}

int library_v11_build_many_artists(struct library_v11 *v11, uint32_t records)
{
    return library_v11_build_impl(v11, records, 0u, 1);
}

void library_v11_free(struct library_v11 *v11)
{
    if (v11 == NULL)
        return;
    free(v11->bytes);
    index_fixture_free(&v11->legacy);
    memset(v11, 0, sizeof(*v11));
}

int open_library_v11(struct den_model_library *local_library,
                     struct library_v11 *v11, struct memory_file *local_file)
{
    memset(local_file, 0, sizeof(*local_file));
    local_file->bytes = v11->bytes;
    local_file->size = v11->size;
    return reopen_local(local_library, local_file);
}
