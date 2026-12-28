/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The index of §9.9, as a suite: what opening reads, what the records and the
 * precomputed orders say, what the anchors mean, when the seek region is
 * touched, and what the cache does on a sequential pass.
 *
 * The fixture is written by index_fixture.c, which shares no code with the
 * reader — a wrong offset in both would have to be the same wrong offset.
 */
#include "index_fixture.h"

#include "den_index.h"
#include "den_index_cache.h"
#include "storage_test.h"

#include <stdlib.h>
#include <string.h>

#define RECORDS 4000u
#define UNSORTED 3u
#define SEEK_STRIDE 25u
#define SLOTS 64u

struct memory_file {
    const uint8_t *bytes;
    size_t size;
    uint64_t reads;
};

static int memory_read(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    struct memory_file *file = context;
    if (file == NULL || offset > file->size ||
        (uint64_t)length > file->size - offset)
        return -1;
    memcpy(buffer, file->bytes + offset, length);
    ++file->reads;
    return 0;
}

/* The fixture and the reader both store little-endian; these two touch the
 * anchor table a test has deliberately malformed. */
static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void write16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void write64(uint8_t *p, uint64_t value)
{
    write32(p, (uint32_t)value);
    write32(p + 4, (uint32_t)(value >> 32));
}

/* One fixture and one open reader, shared by the cases that only read. */
static struct index_fixture fixture;
static struct memory_file file;
static struct den_index reader;
static int fixture_ready;

static int ensure_fixture(void)
{
    if (fixture_ready)
        return 0;
    if (index_fixture_build(&fixture, RECORDS, UNSORTED, SEEK_STRIDE) != 0)
        return -1;
    file.bytes = fixture.bytes;
    file.size = fixture.size;
    if (den_index_open(&reader, memory_read, &file, (uint64_t)file.size) !=
        DEN_INDEX_OK)
        return -1;
    fixture_ready = 1;
    return 0;
}

static int test_open_reads_two_ranges(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index opened;

    CHECK(index_fixture_build(&local, RECORDS, UNSORTED, SEEK_STRIDE) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;

    memset(&opened, 0, sizeof(opened));
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);
    CHECK_U64(local_file.reads, 2);

    const struct den_index_counters *counters = den_index_counters(&opened);
    CHECK(counters != NULL);
    CHECK_U64(counters->reads, 2);
    CHECK_U64(counters->bypass_reads, 2);
    /* The header and the 27 anchors, and not one byte of the records. */
    CHECK_U64(counters->bypass_bytes, DEN_INDEX_HEADER_BYTES + 27u * 8u);
    CHECK_U64(counters->bytes, counters->bypass_bytes);

    CHECK_U64(opened.header.records, RECORDS);
    CHECK_U64(opened.header.seek_entries, RECORDS / SEEK_STRIDE);
    index_fixture_free(&local);
    return 0;
}

static int test_anchors_cover_the_artist_order(void)
{
    CHECK(ensure_fixture() == 0);

    uint32_t total = 0;
    uint32_t previous_first = 0;
    for (unsigned int letter = 0; letter < DEN_INDEX_ANCHOR_COUNT; ++letter) {
        struct den_index_anchor anchor;
        CHECK(den_index_anchor(&reader, letter, &anchor) == DEN_INDEX_OK);
        CHECK_U64(anchor.first, previous_first);
        previous_first += anchor.count;
        total += anchor.count;
    }
    /* Every sorted record sits under exactly one letter, and the bucket for
     * everything else is empty but present. */
    CHECK_U64(total, RECORDS - UNSORTED);

    struct den_index_anchor first;
    CHECK(den_index_anchor(&reader, 0, &first) == DEN_INDEX_OK);
    CHECK_U64(first.first, 0);
    CHECK(first.count > 0);

    struct den_index_anchor other;
    CHECK(den_index_anchor(&reader, 26, &other) == DEN_INDEX_OK);
    CHECK_U64(other.count, 0);
    CHECK_U64(other.first, RECORDS - UNSORTED);

    struct den_index_anchor bogus;
    CHECK(den_index_anchor(&reader, 27, &bogus) == DEN_INDEX_ERR_RANGE);
    return 0;
}

static int test_record_decodes_every_field(void)
{
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;

    CHECK(ensure_fixture() == 0);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);

    const uint32_t number = 1234u;
    struct den_index_record record;
    CHECK(den_index_record(&reader, &cache, number, &record) == DEN_INDEX_OK);
    CHECK_U64(record.content_hash, 0x100000000ull + 0x1000u + number);
    CHECK_U64(record.length_bytes, 1000u + number);
    CHECK_U64(record.duration_ms, 1000u + number * 3u);
    CHECK_U64(record.track, index_fixture_track(number));
    CHECK_U64(record.disc, 1);
    CHECK_U64(record.year, index_fixture_year(number));
    CHECK_U64(record.format, index_fixture_format(number));
    CHECK_U64(record.bitrate, 40);
    CHECK_U64(record.album_id, index_fixture_album(number));
    CHECK_U64(record.artist_id, index_fixture_artist(number));
    CHECK_U64(record.flags & DEN_INDEX_FLAG_UNSORTED, 0);
    CHECK_U64(record.reserved, 0);

    /*
     * Byte 41 of the record is reserved. The fixture leaves it zero, so write a
     * value the reader must not copy: a reader that filled its struct from the
     * file would return 0xa5 here, and a later field added to the struct would
     * inherit whatever the format had in that position. The reader zeroes what
     * it does not decode.
     */
    fixture.bytes[reader.header.records_offset +
                  (size_t)number * DEN_INDEX_RECORD_BYTES + 41u] = 0xa5u;
    memset(&record, 0xa5, sizeof(record));
    CHECK(den_index_record(&reader, &cache, number, &record) == DEN_INDEX_OK);
    CHECK_U64(record.reserved, 0u);

    /* The last records are the Unsorted bucket, and that is a flag on an
     * ordinary entry — not a record of another shape (§9.9). */
    CHECK(den_index_record(&reader, &cache, RECORDS - 1u, &record) ==
          DEN_INDEX_OK);
    CHECK_U64(record.flags & DEN_INDEX_FLAG_UNSORTED, DEN_INDEX_FLAG_UNSORTED);

    CHECK(den_index_record(&reader, &cache, RECORDS, &record) ==
          DEN_INDEX_ERR_NO_RECORD);
    return 0;
}

static int test_text_is_the_path(void)
{
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;
    char expected[128];
    char actual[128];

    CHECK(ensure_fixture() == 0);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);

    struct den_index_record record;
    CHECK(den_index_record(&reader, &cache, 77u, &record) == DEN_INDEX_OK);
    CHECK(den_index_text(&reader, &cache, record.path_offset, actual,
                         sizeof(actual)) == DEN_INDEX_OK);
    index_fixture_path(77u, expected, sizeof(expected));
    CHECK_STR(actual, expected);

    /* A buffer that cannot hold the name is a refusal, not a truncation. */
    CHECK(den_index_text(&reader, &cache, record.path_offset, actual, 8u) ==
          DEN_INDEX_ERR_BUFFER);
    CHECK(den_index_text(&reader, &cache, record.path_offset, actual, 0) ==
          DEN_INDEX_ERR_BUFFER);
    CHECK(den_index_text(&reader, &cache, 0xffffffffu, actual, sizeof(actual)) ==
          DEN_INDEX_ERR_RANGE);
    return 0;
}

static int test_text_chunk_and_page_boundaries(void)
{
    static uint8_t bytes[2u * DEN_INDEX_PAGE_BYTES];
    uint8_t pages[4u * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[4];
    struct den_index_cache cache;
    struct memory_file source = {bytes, sizeof bytes, 0u};
    const uint32_t start = DEN_INDEX_PAGE_BYTES - 64u;
    struct den_index index = {0};
    char out[513];
    char unchanged[sizeof out];

    index.read = memory_read;
    index.context = &source;
    index.length = sizeof bytes;
    index.header.text_offset = start;
    index.header.text_bytes = 512u;
    memset(bytes + start, 'a', 511u);
    CHECK(den_index_cache_init(&cache, pages, tags, 4u) == DEN_INDEX_OK);
    memset(out, 'x', sizeof out);
    CHECK(den_index_text(&index, &cache, 0u, out, 512u) == DEN_INDEX_OK);
    CHECK_U64(strlen(out), 511u);
    CHECK_U64(out[512], 'x');
    /* Five page-bounded scan chunks and two page copies, down from 512. */
    CHECK_U64(cache.hits + cache.misses, 7u);

    memset(unchanged, 'x', sizeof unchanged);
    memcpy(out, unchanged, sizeof out);
    CHECK(den_index_text(&index, &cache, 0u, out, 511u) == DEN_INDEX_ERR_BUFFER);
    CHECK(den_index_text(&index, &cache, 512u, out, sizeof out) == DEN_INDEX_ERR_RANGE);
    CHECK(memcmp(out, unchanged, sizeof out) == 0);

    bytes[start + 511u] = 'a';
    den_index_cache_clear(&cache);
    CHECK(den_index_text(&index, &cache, 0u, out, 512u) == DEN_INDEX_ERR_BUFFER);
    CHECK(den_index_text(&index, &cache, 0u, out, sizeof out) == DEN_INDEX_ERR_HEADER);
    CHECK(memcmp(out, unchanged, sizeof out) == 0);

    source.size = DEN_INDEX_PAGE_BYTES;
    den_index_cache_clear(&cache);
    CHECK(den_index_text(&index, &cache, 0u, out, sizeof out) == DEN_INDEX_ERR_IO);
    CHECK(memcmp(out, unchanged, sizeof out) == 0);
    return 0;
}

static int test_orders_are_what_the_daemon_would_draw(void)
{
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;

    CHECK(ensure_fixture() == 0);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);

    uint32_t previous_letter = 0;
    int32_t previous_album = -1;
    uint32_t previous_title = RECORDS;

    for (uint32_t position = 0; position < RECORDS; ++position) {
        uint32_t number = 0;
        struct den_index_record record;

        /* Path order is the stored order, so position == record. */
        CHECK(den_index_order_position(&reader, &cache, DEN_INDEX_ORDER_PATH,
                                       position, &number) == DEN_INDEX_OK);
        CHECK_U64(number, position);

        /* Artist order: A-Z by artist, and the Unsorted bucket last. */
        CHECK(den_index_order_position(&reader, &cache, DEN_INDEX_ORDER_ARTIST,
                                       position, &number) == DEN_INDEX_OK);
        CHECK(den_index_record(&reader, &cache, number, &record) == DEN_INDEX_OK);
        if (record.flags & DEN_INDEX_FLAG_UNSORTED) {
            previous_letter = 26u;
        } else {
            uint32_t letter = index_fixture_artist(number) % 26u;
            CHECK(letter >= previous_letter);
            previous_letter = letter;
        }

        /* Album order: descending album id, tracks ascending inside it. */
        if (position < RECORDS - UNSORTED) {
            CHECK(den_index_order_position(&reader, &cache,
                                           DEN_INDEX_ORDER_ALBUM, position,
                                           &number) == DEN_INDEX_OK);
            if (previous_album >= 0)
                CHECK((int32_t)index_fixture_album(number) <= previous_album);
            previous_album = (int32_t)index_fixture_album(number);
        }

        /* Title order is reversed on purpose: a reader that ignored the order
         * array would return the identity and fail here. */
        CHECK(den_index_order_position(&reader, &cache, DEN_INDEX_ORDER_TITLE,
                                       position, &number) == DEN_INDEX_OK);
        CHECK(number < previous_title);
        previous_title = number;
    }

    uint32_t number = 0;
    CHECK(den_index_order_position(&reader, &cache, DEN_INDEX_ORDER_PATH, RECORDS,
                                   &number) == DEN_INDEX_ERR_NO_RECORD);
    CHECK(den_index_order_position(&reader, &cache, DEN_INDEX_ORDER_COUNT, 0,
                                   &number) == DEN_INDEX_ERR_RANGE);
    return 0;
}

static int test_seek_region_opens_on_the_first_seek(void)
{
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index opened;
    uint64_t position = 0;

    CHECK(index_fixture_build(&local, RECORDS, UNSORTED, SEEK_STRIDE) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);

    /* Opening touched two ranges; the seek region was not one of them. */
    const struct den_index_counters *counters = den_index_counters(&opened);
    const uint64_t at_open = counters->reads;
    CHECK_U64(at_open, 2);

    /* Record 0 has a table; anchor 0 is its first position. */
    CHECK(den_index_seek_anchor(&opened, &cache, 0u, 0u, &position) ==
          DEN_INDEX_OK);
    CHECK_U64(position, 0);
    CHECK(counters->reads > at_open);

    /* Anchor 11 of record 25, against the fixture's arithmetic. */
    CHECK(den_index_seek_anchor(&opened, &cache, 25u, 11u, &position) ==
          DEN_INDEX_OK);
    CHECK_U64(position, 25ull * 1000ull + 11ull * 83ull);

    /* A record with no table is an answer, not an error. */
    CHECK(den_index_seek_anchor(&opened, &cache, 1u, 0u, &position) ==
          DEN_INDEX_ERR_NO_SEEK_TABLE);
    CHECK(den_index_seek_anchor(&opened, &cache, 0u, DEN_INDEX_SEEK_ANCHORS,
                                &position) == DEN_INDEX_ERR_RANGE);
    CHECK(den_index_seek_anchor(&opened, &cache, RECORDS, 0u, &position) ==
          DEN_INDEX_ERR_NO_RECORD);

    index_fixture_free(&local);
    return 0;
}

/*
 * One seek on a byte copy, opened fresh so no cached page can hide the
 * mutation. The cache's buffers are static and re-inited per call:
 * den_index_cache_init forgets every tag.
 */
static int seek_on_copy(const uint8_t *bytes, size_t size, uint32_t record,
                        unsigned int anchor, uint64_t *position)
{
    static uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    static uint32_t tags[SLOTS];
    struct memory_file source = { bytes, size, 0u };
    struct den_index opened;
    struct den_index_cache cache;
    int rc = den_index_open(&opened, memory_read, &source, (uint64_t)size);

    if (rc != DEN_INDEX_OK)
        return rc;
    rc = den_index_cache_init(&cache, pages, tags, SLOTS);
    if (rc != DEN_INDEX_OK)
        return rc;
    return den_index_seek_anchor(&opened, &cache, record, anchor, position);
}

/*
 * A seek entry is validated as one slot before any byte of its table is
 * read: the anchor count is §11.9's twelve, the whole table the entry names
 * fits inside the seek-data region, and the record the entry belongs to
 * carries DEN_INDEX_FLAG_SEEK_TABLE. Each mutation leaves the header and
 * the region bounds untouched, so only the entry validation can refuse the
 * read.
 */
static int test_malformed_seek_entries_are_refused(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    uint8_t *copy;
    uint64_t position = 0;
    uint64_t entry0;
    uint64_t flags0;

    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&probe, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);
    CHECK_U64(probe.header.seek_entries, 8u);
    CHECK(probe.header.seek_data_bytes >= DEN_INDEX_SEEK_TABLE_BYTES);

    copy = malloc(local.size);
    CHECK(copy != NULL);
    if (copy == NULL) {
        index_fixture_free(&local);
        return 1;
    }

    /* Entry 0 names record 0, which the fixture flagged as seekable. */
    entry0 = probe.header.seek_index_offset;
    flags0 = probe.header.records_offset + 40u;

    /* Control: the pristine entry answers. */
    memcpy(copy, local.bytes, local.size);
    CHECK(seek_on_copy(copy, local.size, 0u, 0u, &position) == DEN_INDEX_OK);
    CHECK_U64(position, 0u);

    /* A zero anchor count is a malformed entry, not a track without a
     * table. */
    memcpy(copy, local.bytes, local.size);
    write16(copy + entry0 + 8u, 0u);
    CHECK(seek_on_copy(copy, local.size, 0u, 0u, &position) ==
          DEN_INDEX_ERR_HEADER);

    /* …and so is a count past §11.9's twelve. */
    memcpy(copy, local.bytes, local.size);
    write16(copy + entry0 + 8u, (uint16_t)(DEN_INDEX_SEEK_ANCHORS + 1u));
    CHECK(seek_on_copy(copy, local.size, 0u, 0u, &position) ==
          DEN_INDEX_ERR_HEADER);

    /* The whole slot must fit, not just the anchor asked for: eight bytes
     * remain in the region, so anchor 0 alone would fit and anchors 1…11
     * would not — but the entry claims twelve. */
    memcpy(copy, local.bytes, local.size);
    write32(copy + entry0 + 4u,
            (uint32_t)(probe.header.seek_data_bytes - 8u));
    CHECK(seek_on_copy(copy, local.size, 0u, 0u, &position) ==
          DEN_INDEX_ERR_HEADER);

    /* An entry whose record does not carry the flag is the two regions
     * disagreeing. */
    memcpy(copy, local.bytes, local.size);
    copy[flags0] =
        (uint8_t)(copy[flags0] & (uint8_t)~DEN_INDEX_FLAG_SEEK_TABLE);
    CHECK(seek_on_copy(copy, local.size, 0u, 0u, &position) ==
          DEN_INDEX_ERR_HEADER);

    /* A well-formed entry with fewer anchors than asked is still an
     * answer, not a malformation. */
    memcpy(copy, local.bytes, local.size);
    write16(copy + entry0 + 8u, 5u);
    CHECK(seek_on_copy(copy, local.size, 0u, 4u, &position) == DEN_INDEX_OK);
    CHECK_U64(position, 4ull * 83ull);
    CHECK(seek_on_copy(copy, local.size, 0u, 5u, &position) ==
          DEN_INDEX_ERR_NO_SEEK_TABLE);

    free(copy);
    index_fixture_free(&local);
    return 0;
}

static int test_cache_on_a_sequential_pass(void)
{
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index opened;

    CHECK(index_fixture_build(&local, RECORDS, UNSORTED, SEEK_STRIDE) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);

    /* 4,000 records of 64 bytes is 250,000 bytes, which is 62 pages and part of
     * a 63rd; each page is read once and then hit 63 times. */
    const uint64_t bytes = (uint64_t)RECORDS * DEN_INDEX_RECORD_BYTES;
    const uint64_t pages_touched = (bytes + DEN_INDEX_PAGE_BYTES - 1u) /
                                   DEN_INDEX_PAGE_BYTES;
    for (uint32_t number = 0; number < RECORDS; ++number) {
        struct den_index_record record;
        CHECK(den_index_record(&opened, &cache, number, &record) ==
              DEN_INDEX_OK);
    }
    CHECK_U64(cache.misses, pages_touched);
    CHECK_U64(cache.hits, RECORDS - pages_touched);
    CHECK_U64(cache.bytes, (uint64_t)RECORDS * DEN_INDEX_RECORD_BYTES);
    CHECK(den_index_cache_miss_permille(&cache) < 100u);

    /*
     * Clearing forgets the pages but keeps the counters: they are the record of
     * what was read, and §14.10 wants the number that happened (§12.13's
     * module header says so; the old code zeroed them, which made a bad miss
     * rate disappear on the next clear).
     */
    {
        const uint64_t hits_before = cache.hits;
        const uint64_t misses_before = cache.misses;
        const uint64_t bytes_before = cache.bytes;
        struct den_index_record record;

        den_index_cache_clear(&cache);
        CHECK_U64(cache.hits, hits_before);
        CHECK_U64(cache.misses, misses_before);
        CHECK_U64(cache.bytes, bytes_before);

        /* And the pages really were forgotten: record 0 is a miss again. */
        CHECK(den_index_record(&opened, &cache, 0u, &record) == DEN_INDEX_OK);
        CHECK_U64(cache.misses, misses_before + 1u);
        CHECK_U64(cache.hits, hits_before);
    }

    index_fixture_free(&local);
    return 0;
}

/*
 * §9.9's anchor table is the companion's, and den_index_open is where it is
 * believed or refused. §6.2's ladder reads each letter's first value, so a
 * table that goes backwards at any letter is refused by name at open — not
 * accepted into a ladder that points at the wrong album.
 */
static int test_a_decreasing_anchor_pair_is_refused(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_index opened;
    struct den_index_anchor anchor;

    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&probe, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);

    uint8_t *anchors = local.bytes + probe.header.anchors_offset;
    const uint32_t m_first = read32(anchors + 12u * 8u);
    CHECK(m_first > 0u);
    /* N starts one record before M: only the M-to-N pair is out of order. */
    write32(anchors + 13u * 8u, m_first - 1u);

    memset(&opened, 0, sizeof(opened));
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_ERR_HEADER);

    /* Nothing is half-open: M would have been decoded before the pair that
     * failed, and only the zeroed table open starts from is visible. */
    CHECK(den_index_anchor(&opened, 12u, &anchor) == DEN_INDEX_OK);
    CHECK_U64(anchor.first, 0);
    CHECK_U64(anchor.count, 0);

    index_fixture_free(&local);
    return 0;
}

static int test_an_anchor_past_the_bounds_is_refused(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_index opened;

    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&probe, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);

    uint8_t *anchors = local.bytes + probe.header.anchors_offset;
    /* Z's run starts one past the last record; A-Y are still ordered, so only
     * the bounds check can refuse this table. */
    write32(anchors + 25u * 8u, probe.header.records + 1u);
    write32(anchors + 25u * 8u + 4u, 0u);

    memset(&opened, 0, sizeof(opened));
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_ERR_HEADER);

    index_fixture_free(&local);
    return 0;
}

static int test_the_non_letter_bucket_is_not_the_ladder(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_index opened;
    struct den_index_anchor anchor;

    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&probe, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);

    uint8_t *anchors = local.bytes + probe.header.anchors_offset;
    /* The 27th bucket is everything that is not a letter; §6.2 sorts it above
     * the A and the ladder never asks about it, so its first value is not part
     * of the A-Z order. */
    write32(anchors + 26u * 8u, 0u);
    write32(anchors + 26u * 8u + 4u, 1u);

    memset(&opened, 0, sizeof(opened));
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);
    CHECK(den_index_anchor(&opened, 26u, &anchor) == DEN_INDEX_OK);
    CHECK_U64(anchor.first, 0);
    CHECK_U64(anchor.count, 1);

    index_fixture_free(&local);
    return 0;
}

static int test_malformed_headers_are_refused(void)
{
    struct index_fixture local;
    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);

    struct den_index opened;

    /* A byte-level copy to mutate. */
    uint8_t *copy = malloc(local.size);
    CHECK(copy != NULL);
    if (copy == NULL) {
        index_fixture_free(&local);
        return 1;
    }

    const struct {
        const char *name;
        size_t offset;
        uint8_t value;
        int expected;
    } cases[] = {
        { "wrong magic", 0u, (uint8_t)'X', DEN_INDEX_ERR_MAGIC },
        { "wrong version", 4u, 2u, DEN_INDEX_ERR_VERSION },
        { "wrong header size", 7u, 0u, DEN_INDEX_ERR_HEADER },
        { "wrong page size", 9u, 0u, DEN_INDEX_ERR_HEADER },
    };

    for (size_t case_index = 0;
         case_index < sizeof(cases) / sizeof(cases[0]); ++case_index) {
        memcpy(copy, local.bytes, local.size);
        copy[cases[case_index].offset] = cases[case_index].value;
        struct memory_file mutated = { copy, local.size, 0 };
        int rc = den_index_open(&opened, memory_read, &mutated,
                                (uint64_t)mutated.size);
        if (rc != cases[case_index].expected)
            fprintf(stderr, "  case %s: %d\n", cases[case_index].name, rc);
        CHECK(rc == cases[case_index].expected);
    }

    /* A records region that runs past the end of the file. */
    memcpy(copy, local.bytes, local.size);
    copy[31] = 0x7fu;
    struct memory_file mutated = { copy, local.size, 0 };
    CHECK(den_index_open(&opened, memory_read, &mutated,
                         (uint64_t)mutated.size) == DEN_INDEX_ERR_HEADER);

    /* A record count that disagrees with the region's length. */
    memcpy(copy, local.bytes, local.size);
    copy[20] = (uint8_t)(copy[20] + 1u);
    struct memory_file other = { copy, local.size, 0 };
    CHECK(den_index_open(&opened, memory_read, &other,
                         (uint64_t)other.size) == DEN_INDEX_ERR_HEADER);

    free(copy);
    index_fixture_free(&local);
    return 0;
}

/*
 * Two non-empty regions naming the same bytes is a malformed header, even
 * when both stay inside the file: the reader would decode one region's
 * bytes as another's. Each mutation keeps every region in bounds, so only
 * the pairwise overlap check can refuse it.
 */
static int test_overlapping_regions_are_refused(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_index opened;
    uint8_t *copy;

    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&probe, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);

    copy = malloc(local.size);
    CHECK(copy != NULL);
    if (copy == NULL) {
        index_fixture_free(&local);
        return 1;
    }

    /* The text region moved on top of the records region. */
    memcpy(copy, local.bytes, local.size);
    write64(copy + 32, probe.header.records_offset);
    {
        struct memory_file mutated = { copy, local.size, 0 };
        CHECK(den_index_open(&opened, memory_read, &mutated,
                             (uint64_t)mutated.size) == DEN_INDEX_ERR_HEADER);
    }

    /* The records region moved on top of the header itself. */
    memcpy(copy, local.bytes, local.size);
    write64(copy + 24, 0u);
    {
        struct memory_file mutated = { copy, local.size, 0 };
        CHECK(den_index_open(&opened, memory_read, &mutated,
                             (uint64_t)mutated.size) == DEN_INDEX_ERR_HEADER);
    }

    /* The anchors region moved on top of the orders region. */
    memcpy(copy, local.bytes, local.size);
    write64(copy + 48, probe.header.orders_offset);
    {
        struct memory_file mutated = { copy, local.size, 0 };
        CHECK(den_index_open(&opened, memory_read, &mutated,
                             (uint64_t)mutated.size) == DEN_INDEX_ERR_HEADER);
    }

    free(copy);
    index_fixture_free(&local);
    return 0;
}

/*
 * B starting where A starts is still non-decreasing, so the monotonic
 * check passes it; the runs naming the same records is what refuses it.
 */
static int test_overlapping_anchors_are_refused(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_index opened;
    struct den_index_anchor anchor;
    uint8_t *anchors;
    uint32_t a_first;
    uint32_t a_count;

    CHECK(index_fixture_build(&local, 64u, 1u, 8u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK(den_index_open(&probe, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_OK);

    anchors = local.bytes + probe.header.anchors_offset;
    a_first = read32(anchors);
    a_count = read32(anchors + 4u);
    CHECK(a_count > 0u);
    CHECK(read32(anchors + 8u + 4u) > 0u);
    write32(anchors + 8u, a_first);

    memset(&opened, 0, sizeof(opened));
    CHECK(den_index_open(&opened, memory_read, &local_file,
                         (uint64_t)local_file.size) == DEN_INDEX_ERR_HEADER);
    CHECK(den_index_anchor(&opened, 0, &anchor) == DEN_INDEX_OK);
    CHECK_U64(anchor.first, 0);
    CHECK_U64(anchor.count, 0);

    index_fixture_free(&local);
    return 0;
}

/*
 * The empty library is a valid file: header plus anchors, every other
 * region zero bytes parked at the end. Zero-byte regions overlap nothing,
 * so the pairwise check must let it open.
 */
static int test_an_empty_index_is_valid(void)
{
    uint8_t bytes[DEN_INDEX_HEADER_BYTES + DEN_INDEX_ANCHOR_COUNT * 8u];
    struct memory_file empty_file;
    struct den_index opened;
    struct den_index_anchor anchor;

    memset(bytes, 0, sizeof(bytes));
    write32(bytes + 0, DEN_INDEX_MAGIC);
    write16(bytes + 4, (uint16_t)DEN_INDEX_VERSION);
    write16(bytes + 6, (uint16_t)DEN_INDEX_HEADER_BYTES);
    write32(bytes + 8, DEN_INDEX_PAGE_BYTES);
    write32(bytes + 12, DEN_INDEX_PAGE_SHIFT);
    write32(bytes + 16, DEN_INDEX_RECORD_BYTES);
    write32(bytes + 20, 0u);
    write64(bytes + 24, DEN_INDEX_HEADER_BYTES);
    write64(bytes + 32, DEN_INDEX_HEADER_BYTES);
    write64(bytes + 40, DEN_INDEX_HEADER_BYTES);
    write64(bytes + 48, DEN_INDEX_HEADER_BYTES);
    write64(bytes + 56, sizeof(bytes));
    write64(bytes + 64, sizeof(bytes));
    write32(bytes + 72, 0u);
    write32(bytes + 76, 0u);
    write64(bytes + 80, 0u);
    write64(bytes + 88, 0u);
    write64(bytes + 96, 0u);
    write64(bytes + 104, DEN_INDEX_ANCHOR_COUNT * 8u);
    write64(bytes + 112, 0u);
    write64(bytes + 120, 0u);

    empty_file.bytes = bytes;
    empty_file.size = sizeof(bytes);
    empty_file.reads = 0;
    memset(&opened, 0, sizeof(opened));
    CHECK(den_index_open(&opened, memory_read, &empty_file,
                         (uint64_t)empty_file.size) == DEN_INDEX_OK);
    CHECK_U64(opened.header.records, 0);
    CHECK(den_index_anchor(&opened, 26u, &anchor) == DEN_INDEX_OK);
    CHECK_U64(anchor.first, 0);
    CHECK_U64(anchor.count, 0);
    return 0;
}

static int test_arguments_and_bounds(void)
{
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;
    struct den_index_record record;

    CHECK(ensure_fixture() == 0);
    CHECK(den_index_cache_init(&cache, pages, tags, 0) == DEN_INDEX_ERR_ARGUMENT);
    CHECK(den_index_cache_init(&cache, NULL, tags, SLOTS) ==
          DEN_INDEX_ERR_ARGUMENT);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);

    CHECK(den_index_record(NULL, &cache, 0, &record) == DEN_INDEX_ERR_ARGUMENT);
    CHECK(den_index_record(&reader, NULL, 0, &record) == DEN_INDEX_ERR_ARGUMENT);

    uint8_t byte = 0;
    CHECK(den_index_cache_read(&cache, &reader, reader.length, &byte, 1) ==
          DEN_INDEX_ERR_RANGE);
    CHECK(den_index_read_direct(&reader, reader.length, &byte, 1) ==
          DEN_INDEX_ERR_RANGE);

    /* A file shorter than its own header cannot be an index. */
    struct memory_file small = { fixture.bytes, 64u, 0 };
    struct den_index opened;
    CHECK(den_index_open(&opened, memory_read, &small, 64u) ==
          DEN_INDEX_ERR_HEADER);
    return 0;
}

/*
 * A v1.1 copy of the small legacy fixture: the legacy bytes with the flag
 * set, the directory header patched in at bytes 128..231, and the four
 * regions appended after them. Written here, not by the reader, so a wrong
 * offset on either side cannot agree with itself.
 */
struct v11_fixture {
    struct index_fixture legacy;
    uint8_t *bytes;
    size_t size;
    uint64_t artist_dir_offset;
    uint64_t album_dir_offset;
    uint64_t artist_albums_offset;
    uint64_t hash_index_offset;
};

#define V11_RECORDS 64u
#define V11_ARTISTS 3u
#define V11_ALBUMS 4u

static int build_v11(struct v11_fixture *fx)
{
    uint32_t format_counts[7] = { 0 };
    uint64_t at;

    memset(fx, 0, sizeof(*fx));
    if (index_fixture_build(&fx->legacy, V11_RECORDS, 1u, 8u) != 0)
        return -1;
    fx->artist_dir_offset = (uint64_t)fx->legacy.size;
    fx->album_dir_offset =
        fx->artist_dir_offset + (uint64_t)V11_ARTISTS * DEN_INDEX_ARTIST_DIR_BYTES;
    fx->artist_albums_offset =
        fx->album_dir_offset + (uint64_t)V11_ALBUMS * DEN_INDEX_ALBUM_DIR_BYTES;
    fx->hash_index_offset =
        fx->artist_albums_offset +
        (uint64_t)V11_ALBUMS * DEN_INDEX_ARTIST_ALBUM_BYTES;
    fx->size = (size_t)(fx->hash_index_offset +
                        (uint64_t)V11_RECORDS * DEN_INDEX_HASH_ENTRY_BYTES);
    fx->bytes = calloc(1, fx->size);
    if (fx->bytes == NULL) {
        index_fixture_free(&fx->legacy);
        return -1;
    }
    memcpy(fx->bytes, fx->legacy.bytes, fx->legacy.size);

    for (uint32_t i = 0; i < V11_RECORDS; ++i)
        ++format_counts[index_fixture_format(i)];

    write32(fx->bytes + 76, DEN_INDEX_HEADER_FLAG_DIRS);
    write32(fx->bytes + 128, V11_ARTISTS);
    write32(fx->bytes + 132, V11_ALBUMS);
    for (unsigned int format = 0; format < 7u; ++format)
        write32(fx->bytes + 136u + format * 4u, format_counts[format]);
    write64(fx->bytes + 168, fx->artist_dir_offset);
    write64(fx->bytes + 176, (uint64_t)V11_ARTISTS * DEN_INDEX_ARTIST_DIR_BYTES);
    write64(fx->bytes + 184, fx->album_dir_offset);
    write64(fx->bytes + 192, (uint64_t)V11_ALBUMS * DEN_INDEX_ALBUM_DIR_BYTES);
    write64(fx->bytes + 200, fx->artist_albums_offset);
    write64(fx->bytes + 208, (uint64_t)V11_ALBUMS * DEN_INDEX_ARTIST_ALBUM_BYTES);
    write64(fx->bytes + 216, fx->hash_index_offset);
    write64(fx->bytes + 224, (uint64_t)V11_RECORDS * DEN_INDEX_HASH_ENTRY_BYTES);

    /* Artist directory: (first, tracks, artist_id, first_record). */
    {
        static const uint32_t rows[V11_ARTISTS][4] = {
            { 0u, 10u, 100u, 0u },
            { 10u, 20u, 200u, 10u },
            { 30u, 34u, 300u, 30u },
        };
        for (uint32_t row = 0; row < V11_ARTISTS; ++row) {
            at = fx->artist_dir_offset + (uint64_t)row * DEN_INDEX_ARTIST_DIR_BYTES;
            for (unsigned int field = 0; field < 4u; ++field)
                write32(fx->bytes + at + field * 4u, rows[row][field]);
        }
    }
    /* Album directory: (first, tracks, album_id, artist_id, first_record). */
    {
        static const uint32_t rows[V11_ALBUMS][5] = {
            { 0u, 10u, 1000u, 100u, 0u },
            { 10u, 10u, 1001u, 200u, 10u },
            { 20u, 10u, 1002u, 300u, 20u },
            { 30u, 34u, 1003u, 300u, 30u },
        };
        for (uint32_t row = 0; row < V11_ALBUMS; ++row) {
            at = fx->album_dir_offset + (uint64_t)row * DEN_INDEX_ALBUM_DIR_BYTES;
            for (unsigned int field = 0; field < 5u; ++field)
                write32(fx->bytes + at + field * 4u, rows[row][field]);
        }
    }
    /* Artist-to-albums, sorted by (artist_id, album_index). */
    {
        static const uint32_t rows[V11_ALBUMS][2] = {
            { 100u, 0u },
            { 200u, 1u },
            { 300u, 2u },
            { 300u, 3u },
        };
        for (uint32_t row = 0; row < V11_ALBUMS; ++row) {
            at = fx->artist_albums_offset +
                 (uint64_t)row * DEN_INDEX_ARTIST_ALBUM_BYTES;
            write32(fx->bytes + at, rows[row][0]);
            write32(fx->bytes + at + 4u, rows[row][1]);
        }
    }
    /* Hash index, sorted by content hash: the fixture's hashes grow with
     * the record number, so sorted order is record order. */
    for (uint32_t i = 0; i < V11_RECORDS; ++i) {
        at = fx->hash_index_offset + (uint64_t)i * DEN_INDEX_HASH_ENTRY_BYTES;
        write64(fx->bytes + at, 0x100000000ull + 0x1000u + i);
        write32(fx->bytes + at + 8u, i);
    }
    return 0;
}

static void free_v11(struct v11_fixture *fx)
{
    free(fx->bytes);
    index_fixture_free(&fx->legacy);
    memset(fx, 0, sizeof(*fx));
}

static int test_index_v11_dirs_and_finds(void)
{
    struct v11_fixture fx;
    struct memory_file vfile;
    struct den_index opened;
    struct den_index_artist_dir artist;
    struct den_index_album_dir album;
    struct den_index_artist_album link;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t record = 0;
    uint32_t format_total = 0;

    CHECK(build_v11(&fx) == 0);
    vfile.bytes = fx.bytes;
    vfile.size = fx.size;
    vfile.reads = 0;
    CHECK(den_index_open(&opened, memory_read, &vfile, (uint64_t)vfile.size) ==
          DEN_INDEX_OK);
    CHECK(den_index_has_dirs(&opened) == 1);
    CHECK_U64(opened.header.artist_count, V11_ARTISTS);
    CHECK_U64(opened.header.album_count, V11_ALBUMS);
    CHECK_U64(opened.header.artist_dir_bytes,
              (uint64_t)V11_ARTISTS * DEN_INDEX_ARTIST_DIR_BYTES);
    CHECK_U64(opened.header.album_dir_bytes,
              (uint64_t)V11_ALBUMS * DEN_INDEX_ALBUM_DIR_BYTES);
    CHECK_U64(opened.header.artist_albums_bytes,
              (uint64_t)V11_ALBUMS * DEN_INDEX_ARTIST_ALBUM_BYTES);
    CHECK_U64(opened.header.hash_index_bytes,
              (uint64_t)V11_RECORDS * DEN_INDEX_HASH_ENTRY_BYTES);
    for (unsigned int format = 0; format < 7u; ++format)
        format_total += opened.header.format_counts[format];
    CHECK_U64(format_total, V11_RECORDS);

    CHECK(den_index_artist_dir_read(&opened, 1u, &artist) == DEN_INDEX_OK);
    CHECK_U64(artist.first, 10);
    CHECK_U64(artist.tracks, 20);
    CHECK_U64(artist.artist_id, 200);
    CHECK_U64(artist.first_record, 10);
    CHECK(den_index_artist_dir_read(&opened, V11_ARTISTS, &artist) ==
          DEN_INDEX_ERR_RANGE);

    CHECK(den_index_album_dir_read(&opened, 2u, &album) == DEN_INDEX_OK);
    CHECK_U64(album.first, 20);
    CHECK_U64(album.tracks, 10);
    CHECK_U64(album.album_id, 1002);
    CHECK_U64(album.artist_id, 300);
    CHECK_U64(album.first_record, 20);
    CHECK(den_index_album_dir_read(&opened, V11_ALBUMS, &album) ==
          DEN_INDEX_ERR_RANGE);

    CHECK(den_index_artist_album_at(&opened, 3u, &link) == DEN_INDEX_OK);
    CHECK_U64(link.artist_id, 300);
    CHECK_U64(link.album_index, 3);
    CHECK(den_index_artist_album_at(&opened, V11_ALBUMS, &link) ==
          DEN_INDEX_ERR_RANGE);

    CHECK(den_index_artist_albums_find(&opened, 300u, &first, &count) ==
          DEN_INDEX_OK);
    CHECK_U64(first, 2);
    CHECK_U64(count, 2);
    CHECK(den_index_artist_albums_find(&opened, 100u, &first, &count) ==
          DEN_INDEX_OK);
    CHECK_U64(first, 0);
    CHECK_U64(count, 1);
    CHECK(den_index_artist_albums_find(&opened, 999u, &first, &count) ==
          DEN_INDEX_ERR_RANGE);
    CHECK_U64(count, 0);

    CHECK(den_index_hash_find(&opened, 0x100000000ull + 0x1000u + 37u,
                              &record) == DEN_INDEX_OK);
    CHECK_U64(record, 37);
    CHECK(den_index_hash_find(&opened, 0x100000000ull + 0x1000u, &record) ==
          DEN_INDEX_OK);
    CHECK_U64(record, 0);
    CHECK(den_index_hash_find(&opened, 0xdeadbeefull, &record) ==
          DEN_INDEX_ERR_RANGE);

    CHECK(den_index_artist_dir_read(&opened, 0u, NULL) ==
          DEN_INDEX_ERR_ARGUMENT);
    CHECK(den_index_hash_find(NULL, 0ull, &record) == DEN_INDEX_ERR_ARGUMENT);
    free_v11(&fx);
    return 0;
}

static int test_index_legacy_has_no_dirs(void)
{
    struct den_index_artist_dir artist;
    struct den_index_album_dir album;
    struct den_index_artist_album link;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t record = 0;

    CHECK(ensure_fixture() == 0);
    CHECK(den_index_has_dirs(&reader) == 0);
    CHECK_U64(reader.header.artist_count, 0);
    CHECK_U64(reader.header.album_count, 0);
    CHECK_U64(reader.header.hash_index_bytes, 0);
    CHECK(den_index_artist_dir_read(&reader, 0u, &artist) ==
          DEN_INDEX_ERR_UNSUPPORTED);
    CHECK(den_index_album_dir_read(&reader, 0u, &album) ==
          DEN_INDEX_ERR_UNSUPPORTED);
    CHECK(den_index_artist_album_at(&reader, 0u, &link) ==
          DEN_INDEX_ERR_UNSUPPORTED);
    CHECK(den_index_artist_albums_find(&reader, 0u, &first, &count) ==
          DEN_INDEX_ERR_UNSUPPORTED);
    CHECK(den_index_hash_find(&reader, 0ull, &record) ==
          DEN_INDEX_ERR_UNSUPPORTED);
    CHECK(den_index_has_dirs(NULL) == 0);
    return 0;
}

static int test_index_v11_malformed_regions_are_refused(void)
{
    struct v11_fixture fx;
    struct den_index opened;

    /* A directory length that disagrees with its count. */
    CHECK(build_v11(&fx) == 0);
    write64(fx.bytes + 176, (uint64_t)V11_ARTISTS * DEN_INDEX_ARTIST_DIR_BYTES + 16u);
    {
        struct memory_file mutated = { fx.bytes, fx.size, 0 };
        CHECK(den_index_open(&opened, memory_read, &mutated,
                             (uint64_t)mutated.size) == DEN_INDEX_ERR_HEADER);
    }
    free_v11(&fx);

    /* The hash index moved on top of the artist directory. */
    CHECK(build_v11(&fx) == 0);
    write64(fx.bytes + 216, fx.artist_dir_offset);
    {
        struct memory_file mutated = { fx.bytes, fx.size, 0 };
        CHECK(den_index_open(&opened, memory_read, &mutated,
                             (uint64_t)mutated.size) == DEN_INDEX_ERR_HEADER);
    }
    free_v11(&fx);
    return 0;
}

static int test_cache_four_way_collisions_stay_resident(void)
{
    static const uint32_t colliding[4] = { 0u, 16u, 32u, 48u };
    uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[SLOTS];
    struct den_index_cache cache;

    CHECK(ensure_fixture() == 0);
    CHECK(den_index_cache_init(&cache, pages, tags, SLOTS) == DEN_INDEX_OK);
    CHECK_U64(cache.sets, SLOTS / 4u);
    CHECK_U64(cache.set_mask, SLOTS / 4u - 1u);

    /* Pages 0, 16, 32, 48 share set 0 (16 sets): a direct-mapped cache of
     * 64 slots holds one of them; four ways hold all four, so after the
     * first round every alternating access hits. */
    for (unsigned int round = 0; round < 10u; ++round) {
        for (unsigned int i = 0; i < 4u; ++i) {
            uint64_t offset = (uint64_t)colliding[i] * DEN_INDEX_PAGE_BYTES;
            uint8_t byte = 0;
            CHECK(offset < (uint64_t)fixture.size);
            CHECK(den_index_cache_read(&cache, &reader, offset, &byte, 1) ==
                  DEN_INDEX_OK);
            CHECK_U64(byte, fixture.bytes[offset]);
        }
    }
    CHECK_U64(cache.misses, 4);
    CHECK_U64(cache.hits, 36);
    return 0;
}

static int test_cache_lru_evicts_the_least_recent(void)
{
    uint8_t pages[4u * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[4u];
    struct den_index_cache cache;

    CHECK(ensure_fixture() == 0);

    /* Geometries that are not a power-of-two of at least 4 are refused. */
    CHECK(den_index_cache_init(&cache, pages, tags, 3u) ==
          DEN_INDEX_ERR_ARGUMENT);
    CHECK(den_index_cache_init(&cache, pages, tags, 6u) ==
          DEN_INDEX_ERR_ARGUMENT);
    CHECK(den_index_cache_init(&cache, pages, tags,
                               DEN_INDEX_CACHE_MAX_SLOTS + 4u) ==
          DEN_INDEX_ERR_ARGUMENT);

    /* One set, four ways. Fill 0,1,2,3; touch 0; load 4 evicts 1 (the LRU),
     * not 0: that is what tells LRU from FIFO. */
    CHECK(den_index_cache_init(&cache, pages, tags, 4u) == DEN_INDEX_OK);
    for (uint32_t page = 0; page < 5u; ++page) {
        uint8_t byte = 0;
        uint64_t offset = (uint64_t)page * DEN_INDEX_PAGE_BYTES;
        if (page == 4u) {
            uint8_t again = 0;
            CHECK(den_index_cache_read(&cache, &reader, 0u, &again, 1) ==
                  DEN_INDEX_OK);
        }
        if (page == 4u)
            CHECK_U64(cache.hits, 1);
        CHECK(den_index_cache_read(&cache, &reader, offset, &byte, 1) ==
              DEN_INDEX_OK);
        if (page == 4u) {
            uint8_t zero = 0;
            CHECK(den_index_cache_read(&cache, &reader, 0u, &zero, 1) ==
                  DEN_INDEX_OK);
            CHECK_U64(cache.hits, 2); /* page 0 survived the eviction */
            CHECK(den_index_cache_read(&cache, &reader,
                                       DEN_INDEX_PAGE_BYTES, &zero, 1) ==
                  DEN_INDEX_OK);
            CHECK_U64(cache.misses, 6); /* page 1 was the victim */
            CHECK(den_index_cache_read(&cache, &reader,
                                       4ull * DEN_INDEX_PAGE_BYTES, &zero,
                                       1) == DEN_INDEX_OK);
            CHECK_U64(cache.hits, 3); /* page 4 is resident too */
        }
    }
    CHECK_U64(cache.misses, 6);
    return 0;
}

static int partial_page_read(void *context, uint64_t offset, void *buffer,
                             size_t length)
{
    unsigned int *fail = context;
    uint8_t page = (uint8_t)(offset >> DEN_INDEX_PAGE_SHIFT);

    if (*fail != 0u && page == 4u) {
        memset(buffer, 0xee, length >> 1u);
        return -1;
    }
    memset(buffer, page + 1u, length);
    return 0;
}

static int test_failed_page_fill_invalidates_the_victim(void)
{
    static uint8_t pages[4u * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[4];
    struct den_index_cache cache;
    unsigned int fail = 1u;
    struct den_index index = {
        .read = partial_page_read, .context = &fail,
        .length = 5ull * DEN_INDEX_PAGE_BYTES
    };
    uint8_t byte = 0xffu;

    CHECK(den_index_cache_init(&cache, pages, tags, 4u) == DEN_INDEX_OK);
    for (uint32_t page = 0u; page < 4u; ++page)
        CHECK(den_index_cache_read(&cache, &index,
                                   (uint64_t)page * DEN_INDEX_PAGE_BYTES,
                                   &byte, 1u) == DEN_INDEX_OK);

    /* A failed load for page 4 overwrites half of page 0's LRU victim. */
    CHECK(den_index_cache_read(&cache, &index, 4ull * DEN_INDEX_PAGE_BYTES,
                               &byte, 1u) == DEN_INDEX_ERR_IO);
    CHECK_U64(byte, 4u);
    CHECK_U64(cache.misses, 4u);
    CHECK(den_index_cache_read(&cache, &index, 0u, &byte, 1u) == DEN_INDEX_OK);
    CHECK_U64(byte, 1u);
    CHECK_U64(cache.misses, 5u);
    fail = 0u;
    CHECK(den_index_cache_read(&cache, &index, 4ull * DEN_INDEX_PAGE_BYTES,
                               &byte, 1u) == DEN_INDEX_OK);
    CHECK_U64(byte, 5u);
    return 0;
}

int main(void)
{
    const struct storage_case cases[] = {
        { "open reads the header and the anchors", test_open_reads_two_ranges },
        { "anchors cover the artist order", test_anchors_cover_the_artist_order },
        { "a decreasing anchor pair is refused",
          test_a_decreasing_anchor_pair_is_refused },
        { "an anchor past the bounds is refused",
          test_an_anchor_past_the_bounds_is_refused },
        { "the non-letter bucket is not the ladder",
          test_the_non_letter_bucket_is_not_the_ladder },
        { "a record decodes field by field", test_record_decodes_every_field },
        { "the text table is the path", test_text_is_the_path },
        { "chunked text preserves refusal and page-boundary behavior",
          test_text_chunk_and_page_boundaries },
        { "the orders are what the screen would draw",
          test_orders_are_what_the_daemon_would_draw },
        { "the seek region opens on the first seek",
          test_seek_region_opens_on_the_first_seek },
        { "malformed seek entries are refused",
          test_malformed_seek_entries_are_refused },
        { "the cache on a sequential pass", test_cache_on_a_sequential_pass },
        { "a malformed header is refused", test_malformed_headers_are_refused },
        { "overlapping regions are refused",
          test_overlapping_regions_are_refused },
        { "overlapping anchors are refused",
          test_overlapping_anchors_are_refused },
        { "an empty index is valid", test_an_empty_index_is_valid },
        { "arguments and bounds", test_arguments_and_bounds },
        { "v1.1: directories, finds and hash lookup",
          test_index_v11_dirs_and_finds },
        { "v1.1: a legacy file has no directories",
          test_index_legacy_has_no_dirs },
        { "v1.1: malformed directory regions are refused",
          test_index_v11_malformed_regions_are_refused },
        { "cache: four colliding pages stay resident",
          test_cache_four_way_collisions_stay_resident },
        { "cache: LRU evicts the least recent way",
          test_cache_lru_evicts_the_least_recent },
        { "cache: a failed partial fill invalidates the victim",
          test_failed_page_fill_invalidates_the_victim },
    };

    int result = storage_run("index",
                             cases, (int)(sizeof(cases) / sizeof(cases[0])));
    if (fixture_ready)
        index_fixture_free(&fixture);
    return result;
}
