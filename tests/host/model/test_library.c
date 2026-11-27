/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_library.c — §12.2's library over §9.9's index.
 *
 * The fixture is tests/host/storage/'s index_fixture.c, compiled here rather
 * than copied: one generator for one format (§3.1.2 applies to test scaffolding
 * too), and it shares no code with the reader or with this module, so a wrong
 * offset would have to be the same wrong offset on three sides.
 *
 * The properties, in the order a bug would hurt:
 *
 *   1. Open answers the kinds it holds: 4,000 tracks, 26 artists, 400 albums,
 *      and 572/571 per format byte, all against the fixture's arithmetic.
 *   2. The artist list is the §4.9 display-name order as the companion wrote
 *      it, collapsed into one entry per artist, with the run's first track and
 *      count — not a re-sort here, because §9.9 says the device never sorts.
 *   3. The album list is the artist-then-release-year order likewise, with one
 *      entry per album id — which is §4.9's "multi-disc albums are one album"
 *      arriving as one id.
 *   4. A position in any precomputed order resolves to a reference that maps
 *      back to the same record number, in both directions.
 *   5. 0 and references outside this index are named refusals, and every
 *      refusal leaves its output untouched.
 *   6. A truncated index and a malformed order are named refusals, not reads
 *      off the end and not a crash.
 */
#include "den_test.h"

#include "den_index_cache.h"
#include "den_model_library.h"
#include "index_fixture.h"

#include <stdlib.h>
#include <string.h>

#define RECORDS 4000u
#define SLOTS 64u

struct memory_file
{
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

/* A device that answers nothing: the "missing index" side of the refusal. */
static int missing_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    (void)context;
    (void)offset;
    (void)buffer;
    (void)length;
    return -1;
}

/* One fixture, one open library, shared by the cases that only read. */
static struct index_fixture fixture;
static struct memory_file file;
static uint8_t pages[SLOTS * DEN_INDEX_PAGE_BYTES];
static uint32_t tags[SLOTS];
static struct den_index_cache cache;
static struct den_model_library library;
static int fixture_ready;

static int ensure_library(void)
{
    if (fixture_ready)
        return 0;
    if (index_fixture_build(&fixture, RECORDS, 0u, 0u) != 0)
        return -1;
    file.bytes = fixture.bytes;
    file.size = fixture.size;
    file.reads = 0;
    if (den_index_cache_init(&cache, pages, tags, SLOTS) != DEN_INDEX_OK)
        return -1;
    if (den_model_library_open(&library, memory_read, &file,
                               (uint64_t)file.size, &cache) !=
        DEN_MODEL_LIBRARY_OK)
        return -1;
    fixture_ready = 1;
    return 0;
}

/*
 * A second, smaller index for the edge cases. It has its own cache storage so
 * a page cached from the shared fixture can never answer for this file: the
 * cache's tag is a page number, not a file identity (den_index_cache.h).
 */
#define LOCAL_SLOTS 8u

static uint8_t local_pages[LOCAL_SLOTS * DEN_INDEX_PAGE_BYTES];
static uint32_t local_tags[LOCAL_SLOTS];
static struct den_index_cache local_cache;

static void store32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static int reopen_local(struct den_model_library *local_library,
                        struct memory_file *local_file)
{
    if (den_index_cache_init(&local_cache, local_pages, local_tags,
                             LOCAL_SLOTS) != DEN_INDEX_OK)
        return -1;
    if (den_model_library_open(local_library, memory_read, local_file,
                               (uint64_t)local_file->size,
                               &local_cache) != DEN_MODEL_LIBRARY_OK)
        return -1;
    return 0;
}

static int open_local(struct den_model_library *local_library,
                      struct index_fixture *local,
                      struct memory_file *local_file, uint32_t records)
{
    if (index_fixture_build(local, records, 0u, 0u) != 0)
        return -1;
    local_file->bytes = local->bytes;
    local_file->size = local->size;
    local_file->reads = 0;
    return reopen_local(local_library, local_file);
}

static int test_open_counts_the_kinds(void)
{
    struct den_model_library_counts counts;
    uint32_t format;
    uint32_t total = 0;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_counts(&library, &counts), DEN_MODEL_LIBRARY_OK);

    CHECK_EQ(counts.tracks, RECORDS);
    CHECK_EQ(counts.artists, 26u);
    CHECK_EQ(counts.albums, 400u);

    /* 4,000 records cycling format 0..6: the first three get 572, the last
     * four 571. The bucket sum is the whole file. */
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
    {
        CHECK_EQ(counts.formats[format], format < 3u ? 572u : 571u);
        total += counts.formats[format];
    }
    CHECK_EQ(total, RECORDS);
    return 0;
}

static int test_the_artist_list_is_the_display_name_order(void)
{
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    struct den_model_library_track_info info;
    den_model_track reference;
    uint32_t number = 0;
    uint32_t id;
    uint32_t position = 0;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS,
                                     &view),
             DEN_MODEL_LIBRARY_OK);

    /* §4.9's artists rule, as the companion encoded it: A-Z by display name,
     * which this fixture builds as artist ids 0..25 in order. 4,000 = 26 * 153
     * + 22, so the first 22 artists have 154 tracks and the last four 153. */
    for (id = 0; id < 26u; ++id)
    {
        uint32_t expected = id < 22u ? 154u : 153u;

        CHECK_EQ(den_model_library_next(&library, &view, &entry), 1);
        CHECK_EQ(entry.id, id);
        CHECK_EQ(entry.tracks, expected);
        CHECK_EQ(entry.first, position);

        CHECK_EQ(den_model_library_number(&library, entry.track, &number),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(den_model_library_track(&library, entry.track, &info),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(info.artist_id, id);
        CHECK_EQ(info.album_id, number / 10u);

        CHECK_EQ(den_model_library_order_track(&library,
                                               DEN_MODEL_LIBRARY_ORDER_ARTIST,
                                               entry.first, &reference),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(reference, entry.track);
        position += expected;
    }
    CHECK_EQ(position, RECORDS);

    /* The end is an answer, not an error, and it does not write the entry. */
    CHECK_EQ(den_model_library_next(&library, &view, &entry), 0);
    CHECK_EQ(den_model_library_next(&library, &view, &entry), 0);
    return 0;
}

static int test_the_album_list_is_one_entry_per_album(void)
{
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    struct den_model_library_track_info info;
    uint32_t remaining = 400u;
    uint32_t position = 0;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ALBUMS,
                                     &view),
             DEN_MODEL_LIBRARY_OK);

    /* The fixture writes album ids descending, 10 tracks each; the library
     * groups runs and does not care which way the writer sorted them. One
     * entry per album id is §4.9's multi-disc rule: a disc is not an id. */
    while (remaining-- > 0u)
    {
        CHECK_EQ(den_model_library_next(&library, &view, &entry), 1);
        CHECK_EQ(entry.id, remaining);
        CHECK_EQ(entry.tracks, 10u);
        CHECK_EQ(entry.first, position);

        CHECK_EQ(den_model_library_track(&library, entry.track, &info),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(info.album_id, remaining);
        position += 10u;
    }
    CHECK_EQ(position, RECORDS);
    CHECK_EQ(den_model_library_next(&library, &view, &entry), 0);
    return 0;
}

static int test_an_order_position_resolves_to_its_record(void)
{
    den_model_track reference;
    uint32_t number = 0;
    uint32_t position;

    CHECK(ensure_library() == 0);

    /* Path order is the stored order and title order is reversed by the
     * fixture, so a library that ignored the order argument would fail both
     * halves of this. */
    for (position = 0; position < RECORDS; ++position)
    {
        CHECK_EQ(den_model_library_order_track(&library,
                                               DEN_MODEL_LIBRARY_ORDER_PATH,
                                               position, &reference),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(den_model_library_number(&library, reference, &number),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(number, position);

        CHECK_EQ(den_model_library_order_track(&library,
                                               DEN_MODEL_LIBRARY_ORDER_TITLE,
                                               position, &reference),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(den_model_library_number(&library, reference, &number),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(number, RECORDS - 1u - position);
    }

    /* A position past the end and an order outside the vocabulary are named
     * refusals, and the reference keeps its old value. */
    reference = (den_model_track)77u;
    CHECK_EQ(den_model_library_order_track(&library,
                                           DEN_MODEL_LIBRARY_ORDER_PATH,
                                           RECORDS, &reference),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(reference, (den_model_track)77u);
    CHECK_EQ(den_model_library_order_track(&library,
                                           (den_model_library_order)99u, 0u,
                                           &reference),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(reference, (den_model_track)77u);
    return 0;
}

static int test_the_reference_round_trips_in_both_directions(void)
{
    struct den_model_library_track_info info;
    den_model_track reference;
    uint32_t number;
    uint32_t back = 0;

    CHECK(ensure_library() == 0);

    for (number = 0; number < RECORDS; ++number)
    {
        CHECK_EQ(den_model_library_reference(&library, number, &reference),
                 DEN_MODEL_LIBRARY_OK);
        CHECK(reference != DEN_MODEL_TRACK_NONE);
        CHECK_EQ(reference,
                 library.index.header.records_offset +
                     (uint64_t)number * DEN_INDEX_RECORD_BYTES + 1u);

        CHECK_EQ(den_model_library_number(&library, reference, &back),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(back, number);

        CHECK_EQ(den_model_library_track(&library, reference, &info),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(info.content_hash, 0x100000000ull + 0x1000u + number);
        CHECK_EQ(info.length_bytes, 1000u + number);
        CHECK_EQ(info.duration_ms, 1000u + number * 3u);
        CHECK_EQ(info.number, index_fixture_track(number));
        CHECK_EQ(info.disc, 1u);
        CHECK_EQ(info.year, index_fixture_year(number));
        CHECK_EQ(info.format, index_fixture_format(number));
        CHECK_EQ(info.bitrate, 40u);
        CHECK_EQ(info.flags, 0u);
        CHECK_EQ(info.album_id, index_fixture_album(number));
        CHECK_EQ(info.artist_id, index_fixture_artist(number));
    }
    return 0;
}

static int test_a_references_text_is_the_fixtures_text(void)
{
    struct den_model_library_track_info info;
    den_model_track reference;
    char buffer[128];
    char expected[128];

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_reference(&library, 77u, &reference),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_track(&library, reference, &info),
             DEN_MODEL_LIBRARY_OK);

    index_fixture_path(77u, expected, sizeof(expected));
    CHECK_EQ(den_model_library_path(&library, reference, buffer,
                                    sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, expected);

    CHECK_EQ(den_model_library_artist_name(&library, reference, buffer,
                                           sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "Zrtist 00025");
    CHECK_EQ(den_model_library_album_name(&library, reference, buffer,
                                          sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "Album 00007");
    CHECK_EQ(den_model_library_title(&library, reference, buffer,
                                     sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "Track 00077");
    return 0;
}

static int test_zero_and_out_of_range_references_are_refusals(void)
{
    struct den_model_library_track_info info;
    struct den_model_library_track_info before;
    den_model_track first;
    den_model_track last;
    den_model_track reference;
    uint32_t number;
    char buffer[32];
    char unchanged[32];

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_reference(&library, 0u, &first),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_reference(&library, RECORDS - 1u, &last),
             DEN_MODEL_LIBRARY_OK);

    memset(&info, 0xaa, sizeof(info));
    before = info;

    /* 0 is never a real reference (den_model_track.h). */
    CHECK_EQ(den_model_library_track(&library, DEN_MODEL_TRACK_NONE, &info),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_number(&library, DEN_MODEL_TRACK_NONE, &number),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);

    /* Before the records, misaligned inside them, past their end, and the top
     * of the type: four ways a stale or invented reference must not read. */
    CHECK_EQ(den_model_library_track(&library, (den_model_track)1u, &info),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_track(&library, first + 1u, &info),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_track(&library,
                                     last + DEN_INDEX_RECORD_BYTES, &info),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_track(&library, (den_model_track)~0ull, &info),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_number(&library, first + 1u, &number),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_number(&library,
                                      last + DEN_INDEX_RECORD_BYTES, &number),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);

    /* A number that is not a record is out of range, not "no track". */
    reference = (den_model_track)77u;
    CHECK_EQ(den_model_library_reference(&library, RECORDS, &reference),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(reference, (den_model_track)77u);

    /* The text path refuses before it writes: the buffer is the same bytes
     * after a NO_TRACK and after a too-small capacity. */
    memset(buffer, 'x', sizeof(buffer));
    memcpy(unchanged, buffer, sizeof(buffer));
    CHECK_EQ(den_model_library_path(&library, DEN_MODEL_TRACK_NONE, buffer,
                                    sizeof(buffer)),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(memcmp(buffer, unchanged, sizeof(buffer)), 0);
    CHECK_EQ(den_model_library_path(&library, first, buffer, 8u),
             DEN_MODEL_LIBRARY_ERR_BUFFER);
    CHECK_EQ(memcmp(buffer, unchanged, sizeof(buffer)), 0);

    /* Every refusal above left the info as the caller had it, and the library
     * still answers afterwards. */
    CHECK_EQ(memcmp(&info, &before, sizeof(info)), 0);
    CHECK_EQ(den_model_library_track(&library, first, &info),
             DEN_MODEL_LIBRARY_OK);
    return 0;
}

static int test_a_missing_index_is_a_named_refusal(void)
{
    struct den_model_library broken;
    struct den_model_library_counts before;
    struct den_model_library_counts after;

    memset(&broken, 0, sizeof(broken));
    memset(&broken.counts, 0xaa, sizeof(broken.counts));
    before = broken.counts;

    CHECK_EQ(den_model_library_open(&broken, missing_read, NULL, 4096u, &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_OPEN);
    CHECK_EQ(den_model_library_index_error(&broken), DEN_INDEX_ERR_IO);
    after = broken.counts;
    CHECK_EQ(memcmp(&before, &after, sizeof(before)), 0);
    return 0;
}

static int test_a_truncated_index_is_a_named_refusal(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library broken;
    struct den_model_library_counts before;
    struct den_model_library_counts after;

    CHECK(index_fixture_build(&local, 64u, 0u, 0u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size - 4096u;
    local_file.reads = 0;

    memset(&broken, 0, sizeof(broken));
    memset(&broken.counts, 0xaa, sizeof(broken.counts));
    before = broken.counts;

    CHECK_EQ(den_model_library_open(&broken, memory_read, &local_file,
                                    (uint64_t)local_file.size, &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_OPEN);
    CHECK_EQ(den_model_library_index_error(&broken), DEN_INDEX_ERR_HEADER);
    after = broken.counts;
    CHECK_EQ(memcmp(&before, &after, sizeof(before)), 0);

    /* Shorter than the header itself: the other end of the same refusal. */
    CHECK_EQ(den_model_library_open(&broken, memory_read, &local_file, 511u,
                                    &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_OPEN);
    CHECK_EQ(den_model_library_index_error(&broken), DEN_INDEX_ERR_HEADER);

    index_fixture_free(&local);
    return 0;
}

static int test_a_malformed_order_is_a_named_refusal(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library broken;
    struct den_model_library_counts before;
    struct den_model_library_counts after;

    CHECK(index_fixture_build(&local, 64u, 0u, 0u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;

    /* Read the region's offset from the format's own header, then put a number
     * past the 64 records where the artist order's first entry was. */
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);
    local.bytes[probe.header.orders_offset + 0u] = 0xffu;
    local.bytes[probe.header.orders_offset + 1u] = 0xffu;
    local.bytes[probe.header.orders_offset + 2u] = 0xffu;
    local.bytes[probe.header.orders_offset + 3u] = 0x7fu;

    memset(&broken, 0, sizeof(broken));
    memset(&broken.counts, 0xaa, sizeof(broken.counts));
    before = broken.counts;

    CHECK_EQ(den_model_library_open(&broken, memory_read, &local_file,
                                    (uint64_t)local_file.size, &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(den_model_library_index_error(&broken), DEN_INDEX_ERR_HEADER);
    after = broken.counts;
    CHECK_EQ(memcmp(&before, &after, sizeof(before)), 0);

    index_fixture_free(&local);
    return 0;
}

static int test_null_and_bad_vocabulary_are_refusals(void)
{
    struct den_model_library spare;
    struct den_model_library_counts counts;
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    struct den_index_cache empty;
    den_model_track reference;
    uint32_t number;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_reference(&library, 0u, &reference),
             DEN_MODEL_LIBRARY_OK);

    memset(&empty, 0, sizeof(empty));
    CHECK_EQ(den_model_library_open(NULL, memory_read, &file,
                                    (uint64_t)file.size, &cache),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_open(&spare, NULL, &file,
                                    (uint64_t)file.size, &cache),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_open(&spare, memory_read, &file,
                                    (uint64_t)file.size, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_open(&spare, memory_read, &file,
                                    (uint64_t)file.size, &empty),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    CHECK_EQ(den_model_library_counts(NULL, &counts),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_counts(&library, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_track(NULL, reference, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_track(&library, reference, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_number(&library, reference, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_number(NULL, reference, &number),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_reference(&library, 0u, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_reference(NULL, 0u, &reference),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_path(&library, reference, NULL, 8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_path(NULL, reference, NULL, 8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_order_track(&library,
                                           DEN_MODEL_LIBRARY_ORDER_PATH, 0u,
                                           NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_TRACKS,
                                     &view),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_begin(&library, (den_model_library_kind)99u,
                                     &view),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS,
                                     NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_next(&library, NULL, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_next(NULL, &view, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_next(&library, &view, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    /* A view taken from one list and edited into another is a refusal, not a
     * walk of the wrong order. */
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ALBUMS,
                                     &view),
             DEN_MODEL_LIBRARY_OK);
    view.kind = DEN_MODEL_LIBRARY_ARTISTS;
    CHECK_EQ(den_model_library_next(&library, &view, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    view.kind = (den_model_library_kind)99u;
    CHECK_EQ(den_model_library_next(&library, &view, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    return 0;
}

static int test_the_ladder_answers_each_letter(void)
{
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    uint32_t answer = 0;
    uint32_t letter;
    uint32_t skipped;

    CHECK(ensure_library() == 0);

    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
    {
        CHECK_EQ(den_model_library_letter_entry(&library,
                                                (char)('A' + letter), &answer),
                 DEN_MODEL_LIBRARY_OK);

        /* The fixture is one artist per letter, A..Z, in the order the
         * companion wrote; the answer is that artist's entry index. */
        CHECK_EQ(answer, letter);

        /* And it is an entry index, not a record position: walking from begin
         * to entry `answer` lands on the artist the letter names. */
        CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS,
                                         &view),
                 DEN_MODEL_LIBRARY_OK);
        for (skipped = 0; skipped <= answer; ++skipped)
            CHECK_EQ(den_model_library_next(&library, &view, &entry), 1);
        CHECK_EQ(entry.id, letter);
    }
    return 0;
}

static int test_the_ladder_refuses_what_is_not_a_letter(void)
{
    static const char refused[] = { '0', '9', '#', 'a', 'z', '@', '[', '{',
                                    ' ' };
    uint32_t answer;
    size_t i;

    CHECK(ensure_library() == 0);

    /* §6.2: "Only A-Z get anchors." Lower case is outside the vocabulary too;
     * the ladder generates its own letters and never needs a case fold. */
    for (i = 0; i < sizeof(refused); ++i)
    {
        answer = 0xabcdefu;
        CHECK_EQ(den_model_library_letter_entry(&library, refused[i], &answer),
                 DEN_MODEL_LIBRARY_ERR_ARGUMENT);
        CHECK_EQ(answer, 0xabcdefu);
    }

    CHECK_EQ(den_model_library_letter_entry(NULL, 'A', &answer),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(answer, 0xabcdefu);
    CHECK_EQ(den_model_library_letter_entry(&library, 'A', NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    return 0;
}

static int test_the_ladder_clamps_at_the_end_of_the_list(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library small;
    uint32_t answer = 0;

    /* 25 records: artists A..Y, one track each; nothing starts with Z. */
    CHECK(open_local(&small, &local, &local_file, 25u) == 0);
    CHECK_EQ(small.counts.artists, 25u);

    CHECK_EQ(den_model_library_letter_entry(&small, 'A', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 0u);
    CHECK_EQ(den_model_library_letter_entry(&small, 'Y', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 24u);

    /* No artist is at or after Z, so the ladder answers with the last entry;
     * an indicator never points past the list (§6.2). */
    CHECK_EQ(den_model_library_letter_entry(&small, 'Z', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 24u);

    index_fixture_free(&local);
    return 0;
}

static int test_the_ladder_refuses_an_empty_artist_list(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library empty;
    uint32_t answer = 0xabcdefu;

    CHECK(index_fixture_build(&local, 25u, 0u, 0u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;

    /* An empty index is still a valid file: no records, no order region, and
     * 27 empty anchors. Everything else stays where the fixture put it. */
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);
    store32(local.bytes + 20, 0u);  /* records */
    store32(local.bytes + 80, 0u);  /* records_bytes */
    store32(local.bytes + 96, 0u);  /* orders_bytes */
    memset(local.bytes + probe.header.anchors_offset, 0,
           DEN_INDEX_ANCHOR_COUNT * 8u);

    CHECK(reopen_local(&empty, &local_file) == 0);
    CHECK_EQ(empty.counts.tracks, 0u);
    CHECK_EQ(empty.counts.artists, 0u);

    /* There is no entry to scroll to, and the answer keeps its old value. */
    CHECK_EQ(den_model_library_letter_entry(&empty, 'A', &answer),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(answer, 0xabcdefu);
    CHECK_EQ(den_model_library_letter_entry(&empty, 'Z', &answer),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(answer, 0xabcdefu);

    index_fixture_free(&local);
    return 0;
}

static int test_the_ladder_starts_where_the_a_anchor_starts(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library shifted;
    uint8_t *anchors;
    uint32_t answer = 0;
    uint32_t letter;

    /* 26 records, one artist per letter. The companion's table is the
     * authority, not the names: this one declares two non-letter artists above
     * the A (§6.2's digit rule), so A starts at record 2 and Y/Z have nothing.
     * A ladder that answered "letter minus A" would pass the shared fixture and
     * fail here. */
    CHECK(index_fixture_build(&local, 26u, 0u, 0u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);

    anchors = local.bytes + probe.header.anchors_offset;
    memset(anchors, 0, DEN_INDEX_ANCHOR_COUNT * 8u);
    store32(anchors + 26u * 8u, 0u);      /* non-letter bucket: 0-1 */
    store32(anchors + 26u * 8u + 4u, 2u);
    for (letter = 0; letter < 24u; ++letter) /* A..X at records 2..25 */
    {
        store32(anchors + letter * 8u, 2u + letter);
        store32(anchors + letter * 8u + 4u, 1u);
    }
    store32(anchors + 24u * 8u, 26u);     /* Y: empty, past the last record */
    store32(anchors + 25u * 8u, 26u);     /* Z: empty */

    CHECK(reopen_local(&shifted, &local_file) == 0);
    CHECK_EQ(shifted.counts.artists, 26u);

    CHECK_EQ(den_model_library_letter_entry(&shifted, 'A', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 2u);
    CHECK_EQ(den_model_library_letter_entry(&shifted, 'B', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 3u);
    CHECK_EQ(den_model_library_letter_entry(&shifted, 'X', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 25u);
    CHECK_EQ(den_model_library_letter_entry(&shifted, 'Y', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 25u);
    CHECK_EQ(den_model_library_letter_entry(&shifted, 'Z', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 25u);

    index_fixture_free(&local);
    return 0;
}

static int test_the_ladder_clamps_letters_before_the_first_artist(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library leading;
    uint8_t *anchors;
    uint32_t answer = 0xabcdefu;
    uint32_t letter;

    /* The fixture cannot name a first artist other than A, so this case
     * rewrites only the companion's anchor table: A..L are empty and the M run
     * starts at record 0 — a library whose first artist is M. §9.9 makes the
     * device read the table, not the names; §6.2 makes a letter before the
     * first artist answer entry 0, and N..Z past the last answer entry 1. */
    CHECK(index_fixture_build(&local, 2u, 0u, 0u) == 0);
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    local_file.reads = 0;
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);

    anchors = local.bytes + probe.header.anchors_offset;
    memset(anchors, 0, DEN_INDEX_ANCHOR_COUNT * 8u);
    store32(anchors + 12u * 8u, 0u);      /* M: the two records */
    store32(anchors + 12u * 8u + 4u, 2u);
    for (letter = 13u; letter < 26u; ++letter)
        store32(anchors + letter * 8u, 2u); /* N..Z: empty, past the last */

    CHECK(reopen_local(&leading, &local_file) == 0);
    CHECK_EQ(leading.counts.artists, 2u);

    CHECK_EQ(den_model_library_letter_entry(&leading, 'A', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 0u);
    CHECK_EQ(den_model_library_letter_entry(&leading, 'L', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 0u);
    CHECK_EQ(den_model_library_letter_entry(&leading, 'M', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 0u);
    CHECK_EQ(den_model_library_letter_entry(&leading, 'N', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 1u);
    CHECK_EQ(den_model_library_letter_entry(&leading, 'Z', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 1u);

    index_fixture_free(&local);
    return 0;
}

static int test_an_artists_albums_are_the_filtered_album_walk(void)
{
    struct den_model_library_view artists;
    struct den_model_library_entry artist;
    struct den_model_library_artist_albums cursor;
    struct den_model_library_entry album;
    struct den_model_library_track_info info;
    den_model_track any;
    uint32_t step;
    uint32_t expected;
    uint32_t seen = 0;

    CHECK(ensure_library() == 0);

    /* Artist 12 is the 13th entry of the artist walk: the fixture is one artist
     * per letter, A..Z. */
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS,
                                     &artists),
             DEN_MODEL_LIBRARY_OK);
    for (step = 0; step <= 12u; ++step)
        CHECK_EQ(den_model_library_next(&library, &artists, &artist), 1);
    CHECK_EQ(artist.id, 12u);

    CHECK_EQ(den_model_library_artist_albums_begin(&library, artist.track,
                                                   &cursor),
             DEN_MODEL_LIBRARY_OK);

    /* Album k's first record is 10k, whose artist is 10k mod 26. For artist 12
     * that is k = 9 (mod 13), and the album order runs 399 down to 0, so the
     * filter yields 399, 386, ..., 9: 31 albums of ten tracks each. */
    for (step = 0; step < 31u; ++step)
    {
        expected = 399u - step * 13u;
        CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor,
                                                      &album),
                 1);
        CHECK_EQ(album.id, expected);
        CHECK_EQ(album.tracks, 10u);
        CHECK_EQ(den_model_library_track(&library, album.track, &info),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(info.artist_id, 12u);
        ++seen;
    }
    CHECK_EQ(seen, 31u);

    /* The end is an answer, not an error, and it writes nothing. */
    album.id = 0xabcdefu;
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor,
                                                  &album),
             0);
    CHECK_EQ(album.id, 0xabcdefu);

    /* Any reference of the artist filters the same list; record 12 also carries
     * artist_id 12, and the first album is the same one. */
    CHECK_EQ(den_model_library_reference(&library, 12u, &any),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_artist_albums_begin(&library, any, &cursor),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor, &album),
             1);
    CHECK_EQ(album.id, 399u);

    /* Artist 1 never starts an album (10k is even), so its list is empty — even
     * though album 13 does contain a track by artist 1. The filter reads the
     * album's first record and not every track; that is what keeps it O(albums)
     * and why the header names the first record as the album's artist. */
    CHECK_EQ(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS,
                                     &artists),
             DEN_MODEL_LIBRARY_OK);
    for (step = 0; step <= 1u; ++step)
        CHECK_EQ(den_model_library_next(&library, &artists, &artist), 1);
    CHECK_EQ(artist.id, 1u);
    CHECK_EQ(den_model_library_artist_albums_begin(&library, artist.track,
                                                   &cursor),
             DEN_MODEL_LIBRARY_OK);
    memset(&album, 0xaa, sizeof(album));
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor,
                                                  &album),
             0);
    CHECK_EQ(album.id, 0xaaaaaaaau);

    CHECK_EQ(den_model_library_reference(&library, 131u, &any),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_track(&library, any, &info),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(info.artist_id, 1u);
    return 0;
}

static int test_artist_album_refusals_leave_outputs_untouched(void)
{
    struct den_model_library_artist_albums cursor;
    struct den_model_library_artist_albums before;
    struct den_model_library_entry entry;
    den_model_track first;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_reference(&library, 0u, &first),
             DEN_MODEL_LIBRARY_OK);

    memset(&cursor, 0xaa, sizeof(cursor));
    before = cursor;

    /* 0, before the records, misaligned inside them, past their end, and the
     * top of the type: the same stale-reference shapes the track reads refuse,
     * and the cursor keeps every byte. */
    CHECK_EQ(den_model_library_artist_albums_begin(&library,
                                                   DEN_MODEL_TRACK_NONE,
                                                   &cursor),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_artist_albums_begin(&library,
                                                   (den_model_track)1u,
                                                   &cursor),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_artist_albums_begin(&library, first + 1u,
                                                   &cursor),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_artist_albums_begin(
                 &library, first + (uint64_t)RECORDS * DEN_INDEX_RECORD_BYTES,
                 &cursor),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(den_model_library_artist_albums_begin(
                 &library, (den_model_track)~0ull, &cursor),
             DEN_MODEL_LIBRARY_ERR_NO_TRACK);
    CHECK_EQ(memcmp(&cursor, &before, sizeof(cursor)), 0);

    CHECK_EQ(den_model_library_artist_albums_begin(NULL, first, &cursor),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_albums_begin(&library, first, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    /* A cursor that did not come from begin is refused, not walked. */
    CHECK_EQ(den_model_library_artist_albums_begin(&library, first, &cursor),
             DEN_MODEL_LIBRARY_OK);
    memset(&entry, 0xaa, sizeof(entry));
    cursor.order = DEN_INDEX_ORDER_ARTIST;
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(entry.id, 0xaaaaaaaau);

    /* A position past the records is a range refusal. */
    CHECK_EQ(den_model_library_artist_albums_begin(&library, first, &cursor),
             DEN_MODEL_LIBRARY_OK);
    cursor.position = RECORDS + 1u;
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor, &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);

    /* The end of the walk is an answer, not an error, and writes nothing. */
    CHECK_EQ(den_model_library_artist_albums_begin(&library, first, &cursor),
             DEN_MODEL_LIBRARY_OK);
    cursor.position = RECORDS;
    memset(&entry, 0xaa, sizeof(entry));
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor,
                                                  &entry),
             0);
    CHECK_EQ(entry.id, 0xaaaaaaaau);

    CHECK_EQ(den_model_library_artist_albums_next(NULL, &cursor, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_albums_next(&library, NULL, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_albums_next(&library, &cursor, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "open counts the kinds", test_open_counts_the_kinds },
        { "the artist list is the display-name order",
          test_the_artist_list_is_the_display_name_order },
        { "the album list is one entry per album",
          test_the_album_list_is_one_entry_per_album },
        { "an order position resolves to its record",
          test_an_order_position_resolves_to_its_record },
        { "the reference round trips in both directions",
          test_the_reference_round_trips_in_both_directions },
        { "a reference's text is the fixture's text",
          test_a_references_text_is_the_fixtures_text },
        { "zero and out-of-range references are refusals",
          test_zero_and_out_of_range_references_are_refusals },
        { "a missing index is a named refusal",
          test_a_missing_index_is_a_named_refusal },
        { "a truncated index is a named refusal",
          test_a_truncated_index_is_a_named_refusal },
        { "a malformed order is a named refusal",
          test_a_malformed_order_is_a_named_refusal },
        { "null and bad vocabulary are refusals",
          test_null_and_bad_vocabulary_are_refusals },
        { "the ladder answers each letter",
          test_the_ladder_answers_each_letter },
        { "the ladder refuses what is not a letter",
          test_the_ladder_refuses_what_is_not_a_letter },
        { "the ladder clamps at the end of the list",
          test_the_ladder_clamps_at_the_end_of_the_list },
        { "the ladder refuses an empty artist list",
          test_the_ladder_refuses_an_empty_artist_list },
        { "the ladder starts where the A anchor starts",
          test_the_ladder_starts_where_the_a_anchor_starts },
        { "the ladder clamps letters before the first artist",
          test_the_ladder_clamps_letters_before_the_first_artist },
        { "an artist's albums are the filtered album walk",
          test_an_artists_albums_are_the_filtered_album_walk },
        { "artist album refusals leave outputs untouched",
          test_artist_album_refusals_leave_outputs_untouched },
    };

    return den_test_run("model library", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
