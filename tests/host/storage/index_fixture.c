/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "index_fixture.h"

#include "den_index.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void put64(uint8_t *p, uint64_t value)
{
    put32(p, (uint32_t)value);
    put32(p + 4, (uint32_t)(value >> 32));
}

uint32_t index_fixture_hash_low(uint32_t i) { return 0x1000u + i; }
uint32_t index_fixture_track(uint32_t i) { return (i % 10u) + 1u; }
uint16_t index_fixture_year(uint32_t i) { return (uint16_t)(1990u + (i % 30u)); }
uint8_t index_fixture_format(uint32_t i) { return (uint8_t)(i % 7u); }
uint32_t index_fixture_album(uint32_t i) { return i / 10u; }
uint32_t index_fixture_artist(uint32_t i) { return i % 26u; }
unsigned char index_fixture_letter(uint32_t i)
{
    return (unsigned char)('A' + (i % 26u));
}

void index_fixture_path(uint32_t i, char *buffer, size_t capacity)
{
    snprintf(buffer, capacity, "/Music/Album %05u/Track %05u.flac",
             index_fixture_album(i), i);
}

/* A growable byte buffer, so the text table does not need a size guessed first. */
struct buffer {
    uint8_t *bytes;
    size_t used;
    size_t capacity;
};

static int reserve(struct buffer *buffer, size_t extra)
{
    if (buffer->used + extra <= buffer->capacity)
        return 0;
    size_t capacity = buffer->capacity == 0 ? 4096u : buffer->capacity;
    while (capacity < buffer->used + extra)
        capacity *= 2u;
    uint8_t *bytes = realloc(buffer->bytes, capacity);
    if (bytes == NULL)
        return -1;
    buffer->bytes = bytes;
    buffer->capacity = capacity;
    return 0;
}

static int append(struct buffer *buffer, const void *data, size_t length)
{
    if (reserve(buffer, length) != 0)
        return -1;
    memcpy(buffer->bytes + buffer->used, data, length);
    buffer->used += length;
    return 0;
}

static int append_text(struct buffer *buffer, const char *text, uint32_t *offset)
{
    *offset = (uint32_t)buffer->used;
    return append(buffer, text, strlen(text) + 1u);
}

/*
 * Counting sort by letter, because the fixture's artist names cycle A-Z and a
 * comparator would only re-derive arithmetic. Unsorted records go last (§9.9).
 */
static void build_artist_order(uint32_t *order, uint32_t records,
                               uint32_t sorted_records)
{
    uint32_t buckets[27] = { 0 };
    for (uint32_t i = 0; i < sorted_records; ++i)
        ++buckets[index_fixture_artist(i) % 26u];

    uint32_t start[27] = { 0 };
    for (unsigned int bucket = 1; bucket < 27u; ++bucket)
        start[bucket] = start[bucket - 1u] + buckets[bucket - 1u];

    uint32_t filled[27] = { 0 };
    for (uint32_t i = 0; i < sorted_records; ++i) {
        unsigned int bucket = index_fixture_artist(i) % 26u;
        order[start[bucket] + filled[bucket]] = i;
        ++filled[bucket];
    }

    for (uint32_t i = sorted_records; i < records; ++i)
        order[i] = i;
}

int index_fixture_build(struct index_fixture *fixture, uint32_t records,
                        uint32_t unsorted, uint32_t seek_stride)
{
    if (fixture == NULL || records == 0 || unsorted > records)
        return -1;
    memset(fixture, 0, sizeof(*fixture));

    const uint32_t sorted_records = records - unsorted;
    struct buffer text = { NULL, 0, 0 };
    uint8_t *record_bytes = malloc((size_t)records * DEN_INDEX_RECORD_BYTES);
    uint32_t *orders = malloc((size_t)DEN_INDEX_ORDER_COUNT * records * 4u);
    if (record_bytes == NULL || orders == NULL) {
        free(record_bytes);
        free(orders);
        return -1;
    }
    /* A fixture with padding bytes from malloc would make every byte of the
     * file depend on the run, so a malformed-header case could be "found" on
     * one machine and not another. Every byte is written or zero. */
    memset(record_bytes, 0, (size_t)records * DEN_INDEX_RECORD_BYTES);

    /* Records and their strings. */
    for (uint32_t i = 0; i < records; ++i) {
        char path[128];
        char artist[64];
        char album[64];
        char title[64];
        index_fixture_path(i, path, sizeof(path));
        snprintf(artist, sizeof(artist), "%crtist %05u", index_fixture_letter(i),
                 index_fixture_artist(i));
        snprintf(album, sizeof(album), "Album %05u", index_fixture_album(i));
        snprintf(title, sizeof(title), "Track %05u", i);

        uint32_t path_offset = 0, artist_offset = 0, album_offset = 0,
                 title_offset = 0;
        if (append_text(&text, path, &path_offset) != 0 ||
            append_text(&text, artist, &artist_offset) != 0 ||
            append_text(&text, album, &album_offset) != 0 ||
            append_text(&text, title, &title_offset) != 0) {
            free(record_bytes);
            free(orders);
            free(text.bytes);
            return -1;
        }

        uint8_t *at = record_bytes + (size_t)i * DEN_INDEX_RECORD_BYTES;
        uint8_t flags = 0;
        if (i >= sorted_records)
            flags |= DEN_INDEX_FLAG_UNSORTED;
        if (seek_stride != 0 && i % seek_stride == 0)
            flags |= DEN_INDEX_FLAG_SEEK_TABLE;

        put64(at, 0x100000000ull + index_fixture_hash_low(i));
        put32(at + 8, path_offset);
        put32(at + 12, artist_offset);
        put32(at + 16, album_offset);
        put32(at + 20, title_offset);
        put32(at + 24, 1000u + i);
        put32(at + 28, 1000u + i * 3u);
        put16(at + 32, (uint16_t)index_fixture_track(i));
        put16(at + 34, 1u);
        put16(at + 36, index_fixture_year(i));
        at[38] = index_fixture_format(i);
        at[39] = 40u;
        at[40] = flags;
        put32(at + 44, index_fixture_album(i));
        put32(at + 48, index_fixture_artist(i));
    }

    /* Orders: artist sorted, album by descending album id, title reversed, path
     * as stored. The last two are deliberately not the identity, so a reader
     * that ignores the order fails instead of passing by accident. */
    build_artist_order(orders + 0u * records, records, sorted_records);
    {
        /* Descending album, tracks ascending inside each one. The album count
         * is rounded up, because the last album is a short one. */
        uint32_t position = 0;
        const uint32_t albums = (sorted_records + 9u) / 10u;
        for (uint32_t album = albums; album-- > 0;) {
            for (uint32_t step = 0; step < 10u; ++step) {
                uint32_t i = album * 10u + step;
                if (i < sorted_records)
                    orders[1u * records + position++] = i;
            }
        }
        for (uint32_t i = sorted_records; i < records; ++i)
            orders[1u * records + position++] = i;
        if (position != records) {
            free(record_bytes);
            free(orders);
            free(text.bytes);
            return -1;
        }
    }
    for (uint32_t i = 0; i < records; ++i)
        orders[2u * records + i] = records - 1u - i;
    for (uint32_t i = 0; i < records; ++i)
        orders[3u * records + i] = i;

    /* Anchors over the artist order. */
    uint8_t anchors[DEN_INDEX_ANCHOR_COUNT * 8u];
    memset(anchors, 0, sizeof(anchors));
    {
        uint32_t counts[DEN_INDEX_ANCHOR_COUNT] = { 0 };
        for (uint32_t i = 0; i < sorted_records; ++i)
            ++counts[index_fixture_artist(i) % 26u];
        uint32_t first = 0;
        for (unsigned int bucket = 0; bucket < 26u; ++bucket) {
            put32(anchors + bucket * 8u, first);
            put32(anchors + bucket * 8u + 4u, counts[bucket]);
            first += counts[bucket];
        }
        /* The last bucket is everything that is not a letter; this fixture has
         * none, and an empty bucket must still be a bucket. */
        put32(anchors + 26u * 8u, first);
        put32(anchors + 26u * 8u + 4u, 0);
    }

    /* Seek tables: one per record that carries the flag. */
    uint32_t seek_entries = 0;
    for (uint32_t i = 0; i < records; ++i)
        if (seek_stride != 0 && i % seek_stride == 0)
            ++seek_entries;
    const uint64_t seek_data_bytes =
        (uint64_t)seek_entries * DEN_INDEX_SEEK_TABLE_BYTES;
    uint8_t *seek_index = malloc((size_t)seek_entries * 12u + 1u);
    uint8_t *seek_data = malloc((size_t)seek_data_bytes + 1u);
    if (seek_index == NULL || seek_data == NULL) {
        free(record_bytes);
        free(orders);
        free(text.bytes);
        free(seek_index);
        free(seek_data);
        return -1;
    }
    {
        uint32_t entry = 0;
        for (uint32_t i = 0; i < records; ++i) {
            if (seek_stride == 0 || i % seek_stride != 0)
                continue;
            uint8_t *at = seek_index + (size_t)entry * 12u;
            put32(at, i);
            put32(at + 4, entry * DEN_INDEX_SEEK_TABLE_BYTES);
            put16(at + 8, DEN_INDEX_SEEK_ANCHORS);
            put16(at + 10, 0);
            for (unsigned int anchor = 0; anchor < DEN_INDEX_SEEK_ANCHORS;
                 ++anchor)
                put64(seek_data + (size_t)entry * DEN_INDEX_SEEK_TABLE_BYTES +
                          anchor * 8u,
                      (uint64_t)i * 1000u + anchor * 83u);
            ++entry;
        }
    }

    /* The file: header page, then the four regions, each on its own page
     * boundary so a record never straddles two pages. */
    const uint64_t records_offset = DEN_INDEX_PAGE_BYTES;
    const uint64_t text_offset =
        records_offset +
        ((uint64_t)records * DEN_INDEX_RECORD_BYTES + 4095u) / 4096u * 4096u;
    const uint64_t orders_offset =
        text_offset + ((uint64_t)text.used + 4095u) / 4096u * 4096u;
    const uint64_t anchors_offset =
        orders_offset +
        ((uint64_t)DEN_INDEX_ORDER_COUNT * records * 4u + 4095u) / 4096u * 4096u;
    const uint64_t seek_index_offset = anchors_offset + 4096u;
    const uint64_t seek_data_offset =
        seek_index_offset +
        ((uint64_t)seek_entries * 12u + 4095u) / 4096u * 4096u;
    const uint64_t total = seek_data_offset + seek_data_bytes;

    uint8_t *file = calloc(1, (size_t)total);
    if (file == NULL) {
        free(record_bytes);
        free(orders);
        free(text.bytes);
        free(seek_index);
        free(seek_data);
        return -1;
    }

    put32(file + 0, DEN_INDEX_MAGIC);
    put16(file + 4, DEN_INDEX_VERSION);
    put16(file + 6, DEN_INDEX_HEADER_BYTES);
    put32(file + 8, DEN_INDEX_PAGE_BYTES);
    put32(file + 12, DEN_INDEX_PAGE_SHIFT);
    put32(file + 16, DEN_INDEX_RECORD_BYTES);
    put32(file + 20, records);
    put64(file + 24, records_offset);
    put64(file + 32, text_offset);
    put64(file + 40, orders_offset);
    put64(file + 48, anchors_offset);
    put64(file + 56, seek_index_offset);
    put64(file + 64, seek_data_offset);
    put32(file + 72, seek_entries);
    put32(file + 76, 0);
    put64(file + 80, (uint64_t)records * DEN_INDEX_RECORD_BYTES);
    put64(file + 88, text.used);
    put64(file + 96, (uint64_t)DEN_INDEX_ORDER_COUNT * records * 4u);
    put64(file + 104, DEN_INDEX_ANCHOR_COUNT * 8u);
    put64(file + 112, (uint64_t)seek_entries * 12u);
    put64(file + 120, seek_data_bytes);

    memcpy(file + records_offset, record_bytes,
           (size_t)records * DEN_INDEX_RECORD_BYTES);
    memcpy(file + text_offset, text.bytes, text.used);
    memcpy(file + orders_offset, orders,
           (size_t)DEN_INDEX_ORDER_COUNT * records * 4u);
    memcpy(file + anchors_offset, anchors, sizeof(anchors));
    memcpy(file + seek_index_offset, seek_index, (size_t)seek_entries * 12u);
    memcpy(file + seek_data_offset, seek_data, (size_t)seek_data_bytes);

    free(record_bytes);
    free(orders);
    free(text.bytes);
    free(seek_index);
    free(seek_data);

    fixture->bytes = file;
    fixture->size = (size_t)total;
    fixture->records = records;
    fixture->unsorted = unsorted;
    fixture->seekable = seek_entries;
    return 0;
}

void index_fixture_free(struct index_fixture *fixture)
{
    if (fixture == NULL)
        return;
    free(fixture->bytes);
    memset(fixture, 0, sizeof(*fixture));
}
