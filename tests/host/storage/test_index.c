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
        { "the orders are what the screen would draw",
          test_orders_are_what_the_daemon_would_draw },
        { "the seek region opens on the first seek",
          test_seek_region_opens_on_the_first_seek },
        { "the cache on a sequential pass", test_cache_on_a_sequential_pass },
        { "a malformed header is refused", test_malformed_headers_are_refused },
        { "overlapping regions are refused",
          test_overlapping_regions_are_refused },
        { "overlapping anchors are refused",
          test_overlapping_anchors_are_refused },
        { "an empty index is valid", test_an_empty_index_is_valid },
        { "arguments and bounds", test_arguments_and_bounds },
    };

    int result = storage_run("index",
                             cases, (int)(sizeof(cases) / sizeof(cases[0])));
    if (fixture_ready)
        index_fixture_free(&fixture);
    return result;
}
