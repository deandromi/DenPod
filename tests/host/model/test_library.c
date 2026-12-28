/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_library.c — §12.2's library over §9.9's index: counts, lists, the
 * reference mapping, text and the refusals.
 *
 * The fixture is tests/host/storage/'s index_fixture.c, compiled here rather
 * than copied: one generator for one format (§3.1.2 applies to test scaffolding
 * too), and it shares no code with the reader or with this module, so a wrong
 * offset would have to be the same wrong offset on three sides. The ladder and
 * the Artist screen's album filter are the other library suite,
 * test_library_lists.c; both include library_fixture.h.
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
 *   7. A walk's cursor moves only when it returns an entry, so a read refused
 *      mid-run leaves it on the last entry and the same call can be retried.
 *   8. The run-jumping walks answer exactly what a linear walk did: the
 *      counts, the ladder and every grouped entry are held against an oracle
 *      in this file that reads the orders one record at a time, over
 *      single-track runs, long runs, empty letter buckets, an Unsorted tail
 *      and an album run longer than a page.
 *   9. The jumps are bounded: a 5,000-track index opened through an 8-page
 *      cache costs fewer misses than the record count, where a linear walk
 *      of one random page per record could not.
 *  10. A v1.1 directory row whose run or first record lies outside the
 *      header's records is a named refusal, so a malformed row cannot wrap
 *      a caller's walk onto another track.
 */
#include "den_test.h"

#include "library_fixture.h"

#include <string.h>

static int test_open_counts_the_kinds(void)
{
    struct den_model_library_counts counts;
    uint32_t format;
    uint32_t total = 0;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_counts(&library, &counts), DEN_MODEL_LIBRARY_OK);

    /* The caller's index and cache are the ones the library reads: the struct
     * holds the two pointers it was given, not a copy that could disagree. */
    CHECK(library.index == &index_reader);
    CHECK(library.cache == &cache);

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
                 library.index->header.records_offset +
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

static int test_a_zero_capacity_text_buffer_is_an_argument(void)
{
    den_model_track reference;
    char buffer[8];
    size_t i;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_reference(&library, 0u, &reference),
             DEN_MODEL_LIBRARY_OK);

    /* The header promises ARGUMENT for a zero capacity, and §13.14's rule is
     * that a function documents only what it actually returns: no string fits
     * a buffer of no bytes, so this is a bad argument and not BUFFER. BUFFER
     * is the length of a real string against a real capacity. */
    memset(buffer, 'x', sizeof(buffer));
    CHECK_EQ(den_model_library_path(&library, reference, buffer, 0u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_title(&library, reference, buffer, 0u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_name(&library, reference, buffer, 0u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_album_name(&library, reference, buffer, 0u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    /* A refusal this early wrote nothing. */
    for (i = 0; i < sizeof(buffer); ++i)
    {
        CHECK_EQ(buffer[i], 'x');
    }
    return 0;
}

static int test_a_refused_next_leaves_the_view_where_it_was(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library small;
    struct den_model_library_view view;
    struct den_model_library_entry before;
    struct den_model_library_entry entry;
    struct den_model_library_entry after;
    den_model_track probed;
    uint32_t number = 0;
    uint32_t start;

    /* 200 records: artists A..R have 8 tracks each, S..Z have 7 (200 = 26 * 7
     * + 18), so the next artist's run is long enough for a later read to be
     * the one that fails. */
    CHECK(open_local(&small, &local, &local_file, 200u) == 0);

    CHECK_EQ(den_model_library_begin(&small, DEN_MODEL_LIBRARY_ARTISTS, &view),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_next(&small, &view, &before), 1);
    start = view.position;
    CHECK(start > 1u);

    /* A record inside the next artist's run, past its first: the run is 8
     * records here, and the run jump probes start + 1, + 2, + 4 before it
     * bisects, so the record at start + 4 is a read the walk must make. A
     * failure there lands in the middle of the run, not on its first read. */
    CHECK_EQ(den_model_library_order_track(&small,
                                           DEN_MODEL_LIBRARY_ORDER_ARTIST,
                                           start + 4u, &probed),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_number(&small, probed, &number),
             DEN_MODEL_LIBRARY_OK);

    local_file.fail_offset = small.index->header.records_offset +
                             (uint64_t)number * DEN_INDEX_RECORD_BYTES;
    local_file.fail_after = 1u;
    local_file.fail_seen = 0u;
    den_index_cache_clear(small.cache);

    memset(&entry, 0xaa, sizeof(entry));
    CHECK_EQ(den_model_library_next(&small, &view, &entry),
             DEN_MODEL_LIBRARY_ERR_INDEX_READ);

    /* The refusal moved neither the output nor the cursor. */
    CHECK_EQ(view.position, start);
    CHECK_EQ(entry.id, 0xaaaaaaaau);

    /* With the read working again, the same call returns the entry the failure
     * interrupted, from its first record — not the next artist, and not a run
     * that starts mid-artist. */
    local_file.fail_after = 0u;
    CHECK_EQ(den_model_library_next(&small, &view, &after), 1);
    CHECK_EQ(after.id, 1u);
    CHECK_EQ(after.first, start);
    CHECK_EQ(after.tracks, 8u);
    CHECK_EQ(view.position, start + 8u);

    index_fixture_free(&local);
    return 0;
}

static int test_a_missing_index_is_a_named_refusal(void)
{
    struct den_model_library broken;
    struct den_model_library_counts before;
    struct den_model_library_counts after;
    struct den_index missing;

    /* The library no longer opens storage: den_index_open is the caller's, and
     * a missing file is the index's own IO refusal. The failed index must not
     * be counted as an empty library, so handing it over is INDEX_OPEN; the
     * caller still owns the IO reason its den_index_open return carried. */
    CHECK_EQ(den_index_open(&missing, missing_read, NULL, 4096u),
             DEN_INDEX_ERR_IO);

    memset(&broken, 0, sizeof(broken));
    memset(&broken.counts, 0xaa, sizeof(broken.counts));
    before = broken.counts;

    CHECK_EQ(den_model_library_open(&broken, &missing, &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_OPEN);
    CHECK_EQ(den_model_library_index_error(&broken), DEN_INDEX_ERR_ARGUMENT);
    after = broken.counts;
    CHECK_EQ(memcmp(&before, &after, sizeof(before)), 0);

    /* And an index that was never opened at all — no read seam, no header — is
     * the same refusal, not a table of zeroes. */
    memset(&missing, 0, sizeof(missing));
    CHECK_EQ(den_model_library_open(&broken, &missing, &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_OPEN);
    return 0;
}

static int test_a_truncated_index_is_a_named_refusal(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library broken;
    struct den_model_library_counts before;
    struct den_model_library_counts after;

    CHECK(index_fixture_build(&local, 64u, 0u, 0u) == 0);
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;

    /* The caller opens the index while the whole file is there... */
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);

    /* ...and the file shrinks to its header before the counts walk. The index
     * still believes its old length, so the first record read is a refusal,
     * and the library maps it to INDEX_READ rather than counting zeroes. */
    local_file.size = DEN_INDEX_HEADER_BYTES;
    den_index_cache_clear(&cache);

    memset(&broken, 0, sizeof(broken));
    memset(&broken.counts, 0xaa, sizeof(broken.counts));
    before = broken.counts;

    CHECK_EQ(den_model_library_open(&broken, &probe, &cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_READ);
    CHECK_EQ(den_model_library_index_error(&broken), DEN_INDEX_ERR_IO);
    after = broken.counts;
    CHECK_EQ(memcmp(&before, &after, sizeof(before)), 0);

    /* Shorter than the header itself is the index's own open refusal, and the
     * caller is the one that sees it now. */
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file, 511u),
             DEN_INDEX_ERR_HEADER);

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
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;

    /* Read the region's offset from the format's own header, then put a number
     * past the 64 records where the artist order's first entry was. The index
     * is already open: its header and anchors are intact, and the orders are
     * walked by the library. */
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);
    local.bytes[probe.header.orders_offset + 0u] = 0xffu;
    local.bytes[probe.header.orders_offset + 1u] = 0xffu;
    local.bytes[probe.header.orders_offset + 2u] = 0xffu;
    local.bytes[probe.header.orders_offset + 3u] = 0x7fu;
    den_index_cache_clear(&cache);

    memset(&broken, 0, sizeof(broken));
    memset(&broken.counts, 0xaa, sizeof(broken.counts));
    before = broken.counts;

    CHECK_EQ(den_model_library_open(&broken, &probe, &cache),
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
    CHECK_EQ(den_model_library_open(NULL, &index_reader, &cache),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_open(&spare, NULL, &cache),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_open(&spare, &index_reader, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_open(&spare, &index_reader, &empty),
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

/*
 * The oracle for the counts and the ladder: the linear walk the library used
 * to make, written from the reader's public calls and sharing no code with the
 * module under test. A run jump that skips a run, merges two, or resolves a
 * letter at the wrong entry disagrees here before it can agree with itself.
 */
static int reference_counts(struct den_model_library *lib,
                            struct den_model_library_counts *counts,
                            uint32_t *ladder)
{
    struct den_index_record record;
    struct den_index_anchor anchor;
    uint32_t records = lib->index->header.records;
    uint32_t position;
    uint32_t previous = 0;
    uint32_t groups = 0;
    uint32_t letter;
    unsigned int format;
    int have = 0;
    int rc;

    counts->tracks = records;
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
        counts->formats[format] = 0u;
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
        ladder[letter] = 0u;
    letter = 0;

    for (position = 0; position < records; ++position)
    {
        uint32_t number = 0;

        rc = den_index_order_position(lib->index, lib->cache,
                                      DEN_INDEX_ORDER_ARTIST, position,
                                      &number);
        if (rc != DEN_INDEX_OK)
            return rc;
        rc = den_index_record(lib->index, lib->cache, number, &record);
        if (rc != DEN_INDEX_OK)
            return rc;

        if (!have || record.artist_id != previous)
        {
            while (letter < DEN_MODEL_LIBRARY_LADDER_LETTERS)
            {
                rc = den_index_anchor(lib->index, (unsigned int)letter,
                                      &anchor);
                if (rc != DEN_INDEX_OK)
                    return rc;
                if (anchor.first > position)
                    break;
                ladder[letter] = groups;
                ++letter;
            }
            ++groups;
            previous = record.artist_id;
            have = 1;
        }
        if (record.format < DEN_MODEL_LIBRARY_FORMAT_COUNT)
            ++counts->formats[record.format];
    }
    counts->artists = groups;

    while (letter < DEN_MODEL_LIBRARY_LADDER_LETTERS)
    {
        ladder[letter] = groups == 0u ? 0u : groups - 1u;
        ++letter;
    }

    groups = 0;
    previous = 0;
    have = 0;
    for (position = 0; position < records; ++position)
    {
        uint32_t number = 0;

        rc = den_index_order_position(lib->index, lib->cache,
                                      DEN_INDEX_ORDER_ALBUM, position,
                                      &number);
        if (rc != DEN_INDEX_OK)
            return rc;
        rc = den_index_record(lib->index, lib->cache, number, &record);
        if (rc != DEN_INDEX_OK)
            return rc;

        if (!have || record.album_id != previous)
        {
            ++groups;
            previous = record.album_id;
            have = 1;
        }
    }
    counts->albums = groups;
    return 0;
}

/* The library's counts, stored ladder and public ladder answers against the
 * oracle, entry by entry. */
static int check_counts_parity(struct den_model_library *lib)
{
    struct den_model_library_counts expected;
    struct den_model_library_counts actual;
    uint32_t ladder[DEN_MODEL_LIBRARY_LADDER_LETTERS];
    uint32_t letter;

    CHECK_EQ(reference_counts(lib, &expected, ladder), 0);
    CHECK_EQ(den_model_library_counts(lib, &actual), DEN_MODEL_LIBRARY_OK);

    CHECK_EQ(actual.tracks, expected.tracks);
    CHECK_EQ(actual.artists, expected.artists);
    CHECK_EQ(actual.albums, expected.albums);
    for (letter = 0; letter < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++letter)
        CHECK_EQ(actual.formats[letter], expected.formats[letter]);

    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
    {
        uint32_t answer = 0xabcdefu;

        CHECK_EQ(lib->ladder[letter], ladder[letter]);
        CHECK_EQ(den_model_library_letter_entry(lib, (char)('A' + letter),
                                                &answer),
                 actual.artists == 0u ? DEN_MODEL_LIBRARY_ERR_RANGE
                                      : DEN_MODEL_LIBRARY_OK);
        if (actual.artists == 0u)
            CHECK_EQ(answer, 0xabcdefu);
        else
            CHECK_EQ(answer, ladder[letter]);
    }
    return 0;
}

/* Every entry of one grouped list against a run-by-run read of the same order:
 * id, length, first position and first track. The run scan advances, so the
 * whole list is still O(records) reads. */
static int check_next_parity(struct den_model_library *lib,
                             den_model_library_kind kind)
{
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    struct den_index_record record;
    unsigned int order = kind == DEN_MODEL_LIBRARY_ARTISTS
                             ? DEN_INDEX_ORDER_ARTIST
                             : DEN_INDEX_ORDER_ALBUM;
    uint32_t records = lib->index->header.records;
    uint32_t position = 0;

    CHECK_EQ(den_model_library_begin(lib, kind, &view), DEN_MODEL_LIBRARY_OK);
    while (position < records)
    {
        uint32_t number = 0;
        uint32_t first = 0;
        uint32_t id;
        uint32_t scan = position;
        den_model_track expected;

        CHECK_EQ(den_index_order_position(lib->index, lib->cache, order,
                                          position, &number),
                 DEN_INDEX_OK);
        CHECK_EQ(den_index_record(lib->index, lib->cache, number, &record),
                 DEN_INDEX_OK);
        id = kind == DEN_MODEL_LIBRARY_ARTISTS ? record.artist_id
                                              : record.album_id;

        while (scan < records)
        {
            uint32_t at = 0;

            CHECK_EQ(den_index_order_position(lib->index, lib->cache, order,
                                              scan, &at),
                     DEN_INDEX_OK);
            CHECK_EQ(den_index_record(lib->index, lib->cache, at, &record),
                     DEN_INDEX_OK);
            if ((kind == DEN_MODEL_LIBRARY_ARTISTS ? record.artist_id
                                                   : record.album_id) != id)
                break;
            ++scan;
        }

        CHECK_EQ(den_model_library_next(lib, &view, &entry), 1);
        CHECK_EQ(entry.id, id);
        CHECK_EQ(entry.tracks, scan - position);
        CHECK_EQ(entry.first, position);

        CHECK_EQ(den_index_order_position(lib->index, lib->cache, order,
                                          position, &first),
                 DEN_INDEX_OK);
        CHECK_EQ(den_model_library_reference(lib, first, &expected),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.track, expected);

        position = scan;
    }
    CHECK_EQ(den_model_library_next(lib, &view, &entry), 0);
    return 0;
}

static int test_the_counts_and_ladder_are_the_linear_walk(void)
{
    uint32_t letter;

    CHECK(ensure_library() == 0);
    CHECK_EQ(check_counts_parity(&library), 0);
    CHECK_EQ(check_next_parity(&library, DEN_MODEL_LIBRARY_ARTISTS), 0);
    CHECK_EQ(check_next_parity(&library, DEN_MODEL_LIBRARY_ALBUMS), 0);

    /* One artist per letter in this fixture, so the concrete answer is the
     * letter's own entry index; the oracle above would catch a jump that
     * landed one run off, this catches the whole ladder shifting. */
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
        CHECK_EQ(library.ladder[letter], letter);
    return 0;
}

static int test_an_anchor_inside_a_run_resolves_to_the_next_entry(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library shifted;
    uint8_t *anchors;
    uint32_t letter;
    uint32_t answer = 0;

    /* 260 records, ten per artist. Every A-Z anchor is moved one record into
     * its artist's run: the table is the companion's, and nothing says an
     * anchor is a run start. A letter whose anchor sits inside a run must
     * answer the entry after it, and the last letter, with no run after it,
     * clamps to the last entry. */
    CHECK(index_fixture_build(&local, 260u, 0u, 0u) == 0);
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);

    anchors = local.bytes + probe.header.anchors_offset;
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
    {
        store32(anchors + letter * 8u, letter * 10u + 1u);
        store32(anchors + letter * 8u + 4u, 9u);
    }

    CHECK(reopen_local(&shifted, &local_file) == 0);
    CHECK_EQ(shifted.counts.artists, 26u);
    CHECK_EQ(check_counts_parity(&shifted), 0);

    for (letter = 0; letter + 1u < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
    {
        CHECK_EQ(den_model_library_letter_entry(&shifted,
                                                (char)('A' + letter),
                                                &answer),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(answer, letter + 1u);
    }
    CHECK_EQ(den_model_library_letter_entry(&shifted, 'Z', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 25u);

    index_fixture_free(&local);
    return 0;
}

static int test_short_and_long_runs_agree_with_the_walk(void)
{
    /* 1 is a run of one; 10 is one full album; 25 leaves Z empty; 26 is one
     * track per artist; 27 and 52 are uneven multiples of the 26 artists. */
    static const uint32_t sizes[] = { 1u, 2u, 9u, 10u, 25u, 26u, 27u, 51u,
                                      52u };
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library small;
    size_t i;

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
    {
        CHECK(open_local(&small, &local, &local_file, sizes[i]) == 0);
        CHECK_EQ(small.counts.tracks, sizes[i]);
        CHECK_EQ(check_counts_parity(&small), 0);
        CHECK_EQ(check_next_parity(&small, DEN_MODEL_LIBRARY_ARTISTS), 0);
        CHECK_EQ(check_next_parity(&small, DEN_MODEL_LIBRARY_ALBUMS), 0);
        index_fixture_free(&local);
    }
    return 0;
}

static int test_a_long_run_is_jumped_and_the_cache_stays_bounded(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library large;
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    uint64_t misses;

    /* 5,000 tracks: 26 artist runs of 192 or 193 records, and 500 album runs
     * of 10. The artist runs are past every probe a linear scan would stop at,
     * and the cache has 8 pages for a file of hundreds. */
    CHECK(open_local(&large, &local, &local_file, 5000u) == 0);
    misses = large.cache->misses;

    CHECK_EQ(large.counts.tracks, 5000u);
    CHECK_EQ(large.counts.artists, 26u);
    CHECK_EQ(large.counts.albums, 500u);
    CHECK_EQ(check_counts_parity(&large), 0);
    CHECK_EQ(check_next_parity(&large, DEN_MODEL_LIBRARY_ARTISTS), 0);
    CHECK_EQ(check_next_parity(&large, DEN_MODEL_LIBRARY_ALBUMS), 0);

    CHECK_EQ(den_model_library_begin(&large, DEN_MODEL_LIBRARY_ARTISTS, &view),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_next(&large, &view, &entry), 1);
    CHECK_EQ(entry.id, 0u);
    CHECK_EQ(entry.tracks, 193u); /* 5000 = 26 * 192 + 8 */

    /* The open cost, on the cache it ran through: a miss per page touched at
     * worst, and the walks touch O(runs log run) pages, so it stays well below
     * one miss per track -- a linear random walk is at least that. */
    CHECK(misses < 2500u);

    index_fixture_free(&local);
    return 0;
}

static int test_an_unsorted_tail_agrees_with_the_walk(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library tail;
    struct den_model_library_counts counts;
    uint32_t format;
    uint32_t total = 0;

    /* 37 of 200 records are Unsorted: the artist order writes them last in
     * file order, so their artist ids cycle and the runs are short -- the
     * opposite extreme from the long-run case -- and the album order gets
     * them after the sorted albums. */
    CHECK(index_fixture_build(&local, 200u, 37u, 0u) == 0);
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;

    /* And one record carries a format byte outside the vocabulary: it is
     * counted nowhere, and the walk must not treat it as a bucket. */
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);
    local.bytes[probe.header.records_offset +
                5u * DEN_INDEX_RECORD_BYTES + 38u] = 250u;

    CHECK(reopen_local(&tail, &local_file) == 0);
    CHECK_EQ(tail.counts.tracks, 200u);
    CHECK_EQ(check_counts_parity(&tail), 0);
    CHECK_EQ(check_next_parity(&tail, DEN_MODEL_LIBRARY_ARTISTS), 0);
    CHECK_EQ(check_next_parity(&tail, DEN_MODEL_LIBRARY_ALBUMS), 0);

    CHECK_EQ(den_model_library_counts(&tail, &counts), DEN_MODEL_LIBRARY_OK);
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
        total += counts.formats[format];
    CHECK_EQ(total, 199u);

    index_fixture_free(&local);
    return 0;
}

static int test_one_album_run_longer_than_a_page(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_index probe;
    struct den_model_library long_album;
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    uint8_t *record_bytes;
    uint8_t *album_order;
    uint32_t i;

    CHECK(index_fixture_build(&local, 400u, 0u, 0u) == 0);
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;
    CHECK_EQ(den_index_open(&probe, memory_read, &local_file,
                            (uint64_t)local_file.size),
             DEN_INDEX_OK);

    /* Records 0..149 become album 39 -- 150 tracks, more than two pages of
     * records -- and the album order is rewritten to hold them first; the rest
     * follows in file order, where every remaining album id still forms one
     * contiguous run. The artist order is untouched. */
    record_bytes = local.bytes + probe.header.records_offset;
    album_order = local.bytes + probe.header.orders_offset +
                  (size_t)DEN_INDEX_ORDER_ALBUM * 400u * 4u;
    for (i = 0; i < 150u; ++i)
        store32(record_bytes + (size_t)i * DEN_INDEX_RECORD_BYTES + 44u, 39u);
    for (i = 0; i < 400u; ++i)
        store32(album_order + (size_t)i * 4u, i);

    CHECK(reopen_local(&long_album, &local_file) == 0);
    CHECK_EQ(long_album.counts.tracks, 400u);
    CHECK_EQ(long_album.counts.albums, 26u); /* 39 twice, then 15..38 */
    CHECK_EQ(check_counts_parity(&long_album), 0);
    CHECK_EQ(check_next_parity(&long_album, DEN_MODEL_LIBRARY_ALBUMS), 0);

    CHECK_EQ(den_model_library_begin(&long_album, DEN_MODEL_LIBRARY_ALBUMS,
                                     &view),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_next(&long_album, &view, &entry), 1);
    CHECK_EQ(entry.id, 39u);
    CHECK_EQ(entry.tracks, 150u);
    CHECK_EQ(entry.first, 0u);

    index_fixture_free(&local);
    return 0;
}

static int test_strict_text_validates_before_classifying_buffer(void)
{
    struct den_model_library local_library;
    struct index_fixture fixture;
    struct memory_file source;
    struct den_index_record record;
    den_model_track track;
    char out[129];
    char unchanged[sizeof out];
    CHECK_EQ(open_local(&local_library, &fixture, &source, 26u), 0);
    struct den_index *index = local_library.index;
    struct den_index_cache *local_cache = local_library.cache;
    CHECK_EQ(den_index_record(index, local_cache, 0u, &record), DEN_INDEX_OK);
    CHECK_EQ(den_model_library_reference(&local_library, 0u, &track), DEN_MODEL_LIBRARY_OK);
    char *text = (char *)fixture.bytes + index->header.text_offset + record.title_offset;
    CHECK(index->header.text_bytes - record.title_offset >= sizeof out);
    memset(text, 'a', sizeof out);
    text[127] = '\0';
    den_index_cache_clear(local_cache);
    memset(unchanged, 'x', sizeof unchanged);
    memcpy(out, unchanged, sizeof out);
    CHECK_EQ(den_model_library_title(&local_library, track, out, 127u),
             DEN_MODEL_LIBRARY_ERR_BUFFER);
    CHECK(memcmp(out, unchanged, sizeof out) == 0);
    CHECK_EQ(den_model_library_title(&local_library, track, out, 128u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(strlen(out), 127u);
    CHECK_EQ(out[128], 'x');

    text[127] = 'a';
    index->header.text_bytes = record.title_offset + 128u;
    den_index_cache_clear(local_cache);
    memcpy(out, unchanged, sizeof out);
    CHECK_EQ(den_model_library_title(&local_library, track, out, 127u),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(den_model_library_index_error(&local_library), DEN_INDEX_ERR_HEADER);
    CHECK(memcmp(out, unchanged, sizeof out) == 0);
    index->header.text_bytes = record.title_offset;
    CHECK_EQ(den_model_library_title(&local_library, track, out, sizeof out),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(den_model_library_index_error(&local_library), DEN_INDEX_ERR_RANGE);
    CHECK(memcmp(out, unchanged, sizeof out) == 0);
    index_fixture_free(&fixture);
    return 0;
}

static int test_text_larger_than_cache_leaves_output_untouched(void)
{
    struct den_model_library local_library;
    struct index_fixture fixture;
    struct memory_file source;
    struct den_index_record record;
    den_model_track track;
    static char out[8u * DEN_INDEX_PAGE_BYTES + 2u];
    static char unchanged[sizeof(out)];

    CHECK_EQ(open_local(&local_library, &fixture, &source, RECORDS), 0);
    struct den_index *index = local_library.index;
    struct den_index_cache *local_cache = local_library.cache;
    CHECK_EQ(den_index_record(index, local_cache, 0u, &record), DEN_INDEX_OK);
    CHECK_EQ(den_model_library_reference(&local_library, 0u, &track),
             DEN_MODEL_LIBRARY_OK);

    uint64_t start = index->header.text_offset + record.title_offset;
    size_t resident = local_cache->slots * DEN_INDEX_PAGE_BYTES -
                      (size_t)(start & (DEN_INDEX_PAGE_BYTES - 1u));
    CHECK(resident < sizeof(out));
    CHECK(resident + 1u <= index->header.text_bytes - record.title_offset);
    char *text = (char *)fixture.bytes + start;
    memset(text, 'a', resident);
    text[resident] = '\0'; /* NUL is the only byte on the extra page. */
    memset(unchanged, 'x', sizeof(unchanged));
    memcpy(out, unchanged, sizeof(out));

    den_index_cache_clear(local_cache);
    source.fail_offset = start + DEN_INDEX_PAGE_BYTES;
    source.fail_after = 2u; /* the second visit would be in the old copy */
    CHECK_EQ(den_index_text(index, local_cache, record.title_offset,
                            out, sizeof(out)), DEN_INDEX_ERR_BUFFER);
    CHECK_EQ(source.fail_seen, 1u);
    CHECK_EQ(memcmp(out, unchanged, sizeof(out)), 0);

    den_index_cache_clear(local_cache);
    source.fail_seen = 0u;
    CHECK_EQ(den_model_library_title(&local_library, track, out, sizeof(out)),
             DEN_MODEL_LIBRARY_ERR_BUFFER);
    CHECK_EQ(memcmp(out, unchanged, sizeof(out)), 0);

    /* The largest resident field still fits. The backing I/O failure would
     * now be during the length scan and must still leave the output alone. */
    text[resident - 1u] = '\0';
    den_index_cache_clear(local_cache);
    source.fail_seen = 0u;
    source.fail_after = 1u;
    CHECK_EQ(den_model_library_title(&local_library, track, out, sizeof(out)),
             DEN_MODEL_LIBRARY_ERR_INDEX_READ);
    CHECK_EQ(memcmp(out, unchanged, sizeof(out)), 0);
    source.fail_after = 0u;
    CHECK_EQ(den_model_library_title(&local_library, track, out, sizeof(out)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(memcmp(out, text, resident), 0);
    CHECK_EQ(out[resident], 'x');

    index_fixture_free(&fixture);
    return 0;
}

static int test_display_text_fits_and_truncates_ascii(void)
{
    struct den_index_record record;
    den_model_track reference;
    char buffer[128];
    char strict[128];
    uint32_t length;

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_model_library_reference(&library, 77u, &reference),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_index_record(&index_reader, &cache, 77u, &record),
             DEN_INDEX_OK);
    CHECK_EQ(den_model_library_title(&library, reference, strict,
                                     sizeof(strict)),
             DEN_MODEL_LIBRARY_OK);
    length = (uint32_t)strlen(strict);
    CHECK_EQ(length, 11u); /* "Track 00077" */

    /* A full fit is the strict accessor's answer, byte for byte. */
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, buffer,
                                            (uint32_t)sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, strict);

    /* An exact fit -- capacity is length + 1, terminator included -- is a
     * fit, not a truncation. */
    memset(buffer, 'x', sizeof(buffer));
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, buffer, length + 1u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, strict);
    CHECK_EQ(buffer[length], '\0');

    /* ASCII truncation: capacity - 1 characters and a terminator, OK, and
     * nothing past the terminator is written. The strict accessor refuses
     * this same capacity with BUFFER: a truncated path is a different file,
     * and that refusal is untouched by the display variant existing. */
    memset(buffer, 'x', sizeof(buffer));
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, buffer, 6u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "Track");
    CHECK_EQ(buffer[5], '\0');
    CHECK_EQ(buffer[6], 'x');
    CHECK_EQ(den_model_library_title(&library, reference, buffer, 6u),
             DEN_MODEL_LIBRARY_ERR_BUFFER);

    memset(buffer, 'x', sizeof(buffer));
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, buffer, 2u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "T");

    /* A zero length is a valid empty string at any real capacity. */
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset, 0u,
                                            buffer, 8u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "");
    return 0;
}

static int test_display_text_refuses_bad_arguments(void)
{
    struct den_index_record record;
    char buffer[16];
    char unchanged[16];
    uint32_t length = 11u; /* "Track 00077", as above */

    CHECK(ensure_library() == 0);
    CHECK_EQ(den_index_record(&index_reader, &cache, 77u, &record),
             DEN_INDEX_OK);

    /* Zero capacity is ARGUMENT and writes nothing, like the strict
     * accessors; so are a null library and a null output. */
    memset(buffer, 'x', sizeof(buffer));
    memcpy(unchanged, buffer, sizeof(buffer));
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, buffer, 0u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_text_display(NULL, record.title_offset, length,
                                            buffer, 8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, NULL, 8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(memcmp(buffer, unchanged, sizeof(buffer)), 0);

    /* Capacity one is "" and OK after validation, not a refusal. */
    CHECK_EQ(den_model_library_text_display(&library, record.title_offset,
                                            length, buffer, 1u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "");

    /* Past the text pool, a length that runs past it, and a sum that would
     * wrap a 32-bit offset: all refused before a byte is written. Capacity
     * one does not rescue an out-of-pool range. */
    memset(buffer, 'x', sizeof(buffer));
    memcpy(unchanged, buffer, sizeof(buffer));
    CHECK_EQ(den_model_library_text_display(
                 &library, (uint32_t)library.index->header.text_bytes, 1u,
                 buffer, 8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_text_display(
                 &library, record.title_offset,
                 (uint32_t)library.index->header.text_bytes, buffer, 8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_text_display(&library, 0xffffffffu, 2u, buffer,
                                            8u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_text_display(&library, 0xffffffffu, 1u, buffer,
                                            1u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(memcmp(buffer, unchanged, sizeof(buffer)), 0);
    return 0;
}

static int test_display_text_never_splits_a_codepoint(void)
{
    /* "A" + U+00E9 (2 bytes) + U+20AC (3) + U+1F3B5 (4) + "Z": 11 bytes in
     * the pool where record 0's title ("Track 00000", 11 bytes) already
     * sits, written there the way the album-run case rewrites its fixture.
     * Hex escapes, so the suite's bytes do not depend on its source charset. */
    static const uint8_t bytes[] = { 'A', 0xC3u, 0xA9u, 0xE2u, 0x82u, 0xACu,
                                     0xF0u, 0x9Fu, 0x8Eu, 0xB5u, 'Z' };
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library local_library;
    struct den_index_record record;
    uint8_t *pool;
    char buffer[32];
    uint32_t length = (uint32_t)sizeof(bytes);

    CHECK(open_local(&local_library, &local, &local_file, 64u) == 0);
    CHECK_EQ(den_index_record(local_library.index, local_library.cache, 0u,
                              &record),
             DEN_INDEX_OK);
    pool = local.bytes +
           (size_t)local_library.index->header.text_offset +
           record.title_offset;
    memcpy(pool, bytes, sizeof(bytes));
    pool[sizeof(bytes)] = 0u;
    den_index_cache_clear(local_library.cache);

    /* Full fit, and the exact fit at capacity == length + 1. */
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, (uint32_t)sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5Z");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, length + 1u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5Z");

    /* Kept intact: a codepoint ending exactly at capacity - 1 survives
     * whole -- 2-byte at 3, 3-byte at 6 and 4-byte at 10 bytes shown. */
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 4u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 7u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 11u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5");

    /* Cut inside: 2-byte one short; 3-byte one and two short; 4-byte one,
     * two and three short. Each leaves valid UTF-8 before the cut. */
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 3u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 5u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 6u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 8u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 9u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC");
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 10u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A\xC3\xA9\xE2\x82\xAC");

    /* And the ASCII head alone at the smallest truncating capacity. */
    CHECK_EQ(den_model_library_text_display(&local_library,
                                            record.title_offset, length,
                                            buffer, 2u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, "A");

    index_fixture_free(&local);
    return 0;
}

static int test_display_text_read_failure_empties_the_output(void)
{
    /* X-03: the cache copies page by page into `out`, so a read that fails
     * on a later page can leave a partial prefix behind. The documented
     * answer on a read failure is `""`, not that prefix. The string here
     * straddles a page boundary by construction -- two bytes on the first
     * page, the rest on the second -- and the injected failure is on the
     * second page's fetch, so the first chunk really is in `out` when the
     * failure lands. The buffer starts as non-zero canary, so `buffer[0]`
     * can only read '\0' afterwards if the function emptied it. */
    static const char text[] = "ABCDEFGHIJK";
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library local_library;
    uint8_t *pool;
    uint64_t text_offset;
    uint64_t next_page;
    uint32_t offset;
    char buffer[32];

    CHECK(open_local(&local_library, &local, &local_file, 200u) == 0);
    text_offset = local_library.index->header.text_offset;
    next_page = (text_offset &
                 ~(uint64_t)(DEN_INDEX_PAGE_BYTES - 1u)) +
                (uint64_t)DEN_INDEX_PAGE_BYTES;
    offset = (uint32_t)(next_page - text_offset - 2u);
    CHECK((uint64_t)offset + (uint64_t)(sizeof(text) - 1u) <=
          local_library.index->header.text_bytes);

    pool = local.bytes + (size_t)text_offset + (size_t)offset;
    memcpy(pool, text, sizeof(text) - 1u);
    pool[sizeof(text) - 1u] = 0u;
    den_index_cache_clear(local_library.cache);

    memset(buffer, 'x', sizeof(buffer));
    local_file.fail_offset = next_page;
    local_file.fail_after = 1u;
    local_file.fail_seen = 0u;
    CHECK_EQ(den_model_library_text_display(&local_library, offset,
                                            (uint32_t)(sizeof(text) - 1u),
                                            buffer,
                                            (uint32_t)sizeof(buffer)),
             DEN_MODEL_LIBRARY_ERR_INDEX_READ);
    for (size_t i = 0u; i < sizeof(text); ++i)
        CHECK_EQ(buffer[i], '\0');
    CHECK_EQ(buffer[sizeof(text)], 'x');
    CHECK_STR(buffer, "");

    /* The refusal poisons nothing: with the read working again, the same
     * call returns the whole string. */
    local_file.fail_after = 0u;
    memset(buffer, 'x', sizeof(buffer));
    CHECK_EQ(den_model_library_text_display(&local_library, offset,
                                            (uint32_t)(sizeof(text) - 1u),
                                            buffer,
                                            (uint32_t)sizeof(buffer)),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(buffer, text);

    index_fixture_free(&local);
    return 0;
}

static int test_v11_open_takes_counts_from_the_header(void)
{
    struct library_v11 v11;
    struct memory_file local_file;
    struct den_model_library vlib;
    struct den_model_library_counts counts;
    uint32_t format;
    uint32_t total = 0;
    uint32_t letter;
    uint32_t answer = 0;

    CHECK(library_v11_build(&v11, RECORDS, 0u) == 0);
    CHECK_EQ(v11.artists, 26u);
    CHECK_EQ(v11.albums, 400u);
    CHECK(open_library_v11(&vlib, &v11, &local_file) == 0);
    CHECK(den_index_has_dirs(vlib.index) != 0);

    /* The ladder brings in only the pages that contain artist-directory
     * rows. Counts are header fields and do not read records or orders. */
    uint64_t start = vlib.index->header.artist_dir_offset;
    uint64_t last = start + vlib.index->header.artist_dir_bytes - 1u;
    CHECK_EQ(vlib.cache->misses, (last >> DEN_INDEX_PAGE_SHIFT) -
                                (start >> DEN_INDEX_PAGE_SHIFT) + 1u);
    CHECK_EQ(vlib.index->counters.bypass_reads, 2u);

    CHECK_EQ(den_model_library_counts(&vlib, &counts), DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(counts.tracks, RECORDS);
    CHECK_EQ(counts.artists, 26u);
    CHECK_EQ(counts.albums, 400u);
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
    {
        CHECK_EQ(counts.formats[format], format < 3u ? 572u : 571u);
        total += counts.formats[format];
    }
    CHECK_EQ(total, RECORDS);

    /* The ladder survives the header path: one artist per letter, so each
     * letter answers its own entry index, resolved over the directory. */
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
    {
        CHECK_EQ(den_model_library_letter_entry(&vlib, (char)('A' + letter),
                                                &answer),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(answer, letter);
    }

    library_v11_free(&v11);
    return 0;
}

static int test_v11_artist_and_album_at_use_the_cache(void)
{
    struct library_v11 v11;
    struct memory_file local_file;
    struct den_model_library vlib;
    struct den_model_library_entry entry;
    struct den_model_library_track_info info;
    den_model_track expected;

    /* 400 artists and 400 albums: indices past 128 are ordinary here, which
     * the shared fixture's 26 artists can never show. */
    CHECK(library_v11_build_many_artists(&v11, RECORDS) == 0);
    CHECK_EQ(v11.artists, 400u);
    CHECK_EQ(v11.albums, 400u);
    CHECK(open_library_v11(&vlib, &v11, &local_file) == 0);
    CHECK_EQ(vlib.counts.artists, 400u);
    CHECK_EQ(vlib.counts.albums, 400u);

    CHECK_EQ(den_model_library_artist_at(&vlib, 129u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.id, 129u);
    CHECK_EQ(entry.tracks, 10u);
    CHECK_EQ(entry.first, 1290u);
    CHECK_EQ(den_model_library_reference(&vlib, 1290u, &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.track, expected);
    CHECK_EQ(den_model_library_track(&vlib, entry.track, &info),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(info.artist_id, 129u);

    CHECK_EQ(den_model_library_artist_at(&vlib, 399u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.id, 399u);
    CHECK_EQ(entry.first, 3990u);
    CHECK_EQ(den_model_library_reference(&vlib, 3990u, &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.track, expected);

    CHECK_EQ(den_model_library_artist_at(&vlib, 0u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.id, 0u);
    CHECK_EQ(entry.first, 0u);

    /* Album order is descending album id, as the fixture wrote it. */
    CHECK_EQ(den_model_library_album_at(&vlib, 0u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.id, 399u);
    CHECK_EQ(entry.tracks, 10u);
    CHECK_EQ(entry.first, 0u);
    CHECK_EQ(den_model_library_reference(&vlib, 3990u, &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.track, expected);

    CHECK_EQ(den_model_library_album_at(&vlib, 129u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.id, 270u);
    CHECK_EQ(entry.first, 1290u);
    CHECK_EQ(den_model_library_reference(&vlib, 2700u, &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.track, expected);
    CHECK_EQ(den_model_library_track(&vlib, entry.track, &info),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(info.album_id, 270u);
    CHECK_EQ(info.artist_id, 270u);

    /* Repeat an artist and album row and check that neither reaches disk. */
    CHECK_EQ(den_model_library_album_at(&vlib, 399u, &entry),
             DEN_MODEL_LIBRARY_OK);
    uint64_t reads = vlib.index->counters.reads;
    CHECK_EQ(den_model_library_artist_at(&vlib, 399u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_album_at(&vlib, 399u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(vlib.index->counters.reads, reads);

    /* Past the end is RANGE and writes nothing; nulls are ARGUMENT. */
    entry.id = 0xabcdefu;
    CHECK_EQ(den_model_library_artist_at(&vlib, 400u, &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(entry.id, 0xabcdefu);
    CHECK_EQ(den_model_library_album_at(&vlib, 400u, &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(entry.id, 0xabcdefu);
    CHECK_EQ(den_model_library_artist_at(NULL, 0u, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_at(&vlib, 0u, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_album_at(NULL, 0u, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_album_at(&vlib, 0u, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    library_v11_free(&v11);
    return 0;
}

/* Little-endian field read over the fixture's bytes, for reading a link back
 * after the rows around it were patched. The writer's own layout, not the
 * reader's. */
static uint32_t load32_at(const uint8_t *bytes, uint64_t offset)
{
    const uint8_t *at = bytes + offset;

    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) |
           ((uint32_t)at[3] << 24);
}

static int test_v11_malformed_directory_rows_are_refused(void)
{
    struct library_v11 v11;
    struct memory_file local_file;
    struct den_model_library vlib;
    struct den_model_library_entry entry;
    uint32_t album_index = 0xabcdefu;
    uint32_t linked_album;
    uint64_t artist_dir;
    uint64_t album_dir;
    uint64_t artist_albums;
    uint64_t row;

    CHECK(library_v11_build(&v11, RECORDS, 0u) == 0);
    CHECK(open_library_v11(&vlib, &v11, &local_file) == 0);

    /* Clear the cache after each fixture edit so the reader sees the change. */
    artist_dir = (uint64_t)v11.legacy.size;
    album_dir = artist_dir + (uint64_t)v11.artists * DEN_INDEX_ARTIST_DIR_BYTES;
    artist_albums = album_dir + (uint64_t)v11.albums * DEN_INDEX_ALBUM_DIR_BYTES;

    /* The boundary is accepted: the runs partition the order, so the last
     * row's run ends exactly at the record count, and a check that refused
     * equality would break every well-formed index. */
    CHECK_EQ(den_model_library_album_at(&vlib, v11.albums - 1u, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.first + entry.tracks, RECORDS);

    /* A run reaching past the records is the header's inconsistency, and the
     * entry is untouched. */
    store32(v11.bytes + album_dir, RECORDS - 1u);  /* first */
    store32(v11.bytes + album_dir + 4u, 2u);       /* tracks */
    den_index_cache_clear(vlib.cache);
    entry.id = 0xabcdefu;
    CHECK_EQ(den_model_library_album_at(&vlib, 0u, &entry),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(entry.id, 0xabcdefu);
    CHECK_EQ(den_model_library_index_error(&vlib), DEN_INDEX_ERR_HEADER);

    /* The wrap case: first + tracks wraps uint32 to 16, which a 32-bit sum
     * would accept — and a caller walking first + i wraps onto position 0 at
     * i = 16 and reads another track. The 64-bit sum refuses the row. */
    row = album_dir + (uint64_t)DEN_INDEX_ALBUM_DIR_BYTES;
    store32(v11.bytes + row, 0xfffffff0u);         /* first */
    store32(v11.bytes + row + 4u, 0x20u);          /* tracks */
    den_index_cache_clear(vlib.cache);
    CHECK_EQ(den_model_library_album_at(&vlib, 1u, &entry),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(entry.id, 0xabcdefu);

    /* A first record past the records: the refusal that was already there,
     * locked in beside the new one. */
    row = album_dir + 2u * (uint64_t)DEN_INDEX_ALBUM_DIR_BYTES;
    store32(v11.bytes + row + 16u, RECORDS);       /* first_record */
    den_index_cache_clear(vlib.cache);
    CHECK_EQ(den_model_library_album_at(&vlib, 2u, &entry),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(entry.id, 0xabcdefu);

    /* The artist directory answers through the same check. */
    store32(v11.bytes + artist_dir, RECORDS);      /* first */
    store32(v11.bytes + artist_dir + 4u, 1u);      /* tracks */
    den_index_cache_clear(vlib.cache);
    CHECK_EQ(den_model_library_artist_at(&vlib, 0u, &entry),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(entry.id, 0xabcdefu);

    /* The artist-to-albums path reads a link and then the album row it
     * names; a malformed row is refused there too, both outputs untouched. */
    linked_album = load32_at(v11.bytes, artist_albums + 4u);
    CHECK(linked_album < v11.albums);
    row = album_dir + (uint64_t)linked_album * DEN_INDEX_ALBUM_DIR_BYTES;
    store32(v11.bytes + row, RECORDS);             /* first */
    store32(v11.bytes + row + 4u, 1u);             /* tracks */
    den_index_cache_clear(vlib.cache);
    CHECK_EQ(den_model_library_artist_album_at(&vlib, 0u, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT);
    CHECK_EQ(album_index, 0xabcdefu);
    CHECK_EQ(entry.id, 0xabcdefu);

    library_v11_free(&v11);
    return 0;
}

static int test_find_by_hash_on_v11_and_v1(void)
{
    static const uint32_t hits[] = { 0u, 37u, 3999u };
    struct library_v11 v11;
    struct memory_file local_file;
    struct den_model_library vlib;
    den_model_track track;
    den_model_track expected;
    size_t i;

    CHECK(ensure_library() == 0);
    den_index_cache_clear(&cache);

    /* The v1 fallback: one sequential pass, the same answers. */
    for (i = 0; i < sizeof(hits) / sizeof(hits[0]); ++i)
    {
        CHECK_EQ(den_model_library_find_by_hash(
                     &library, 0x100000000ull + 0x1000ull + hits[i], &track),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(den_model_library_reference(&library, hits[i], &expected),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(track, expected);
    }
    track = (den_model_track)77u;
    CHECK_EQ(den_model_library_find_by_hash(&library, 0xdeadbeefcafebabeull,
                                            &track),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(track, (den_model_track)77u);

    /* The v1.1 path probes the sorted hash index through its attached cache. */
    CHECK(library_v11_build(&v11, RECORDS, 0u) == 0);
    CHECK(open_library_v11(&vlib, &v11, &local_file) == 0);

    for (i = 0; i < sizeof(hits) / sizeof(hits[0]); ++i)
    {
        CHECK_EQ(den_model_library_find_by_hash(
                     &vlib, 0x100000000ull + 0x1000ull + hits[i], &track),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(den_model_library_reference(&vlib, hits[i], &expected),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(track, expected);
    }
    CHECK_EQ(den_model_library_find_by_hash(&vlib, 0x100001000ull, &track),
             DEN_MODEL_LIBRARY_OK);
    uint64_t reads = vlib.index->counters.reads;
    CHECK_EQ(den_model_library_find_by_hash(&vlib, 0x100001000ull, &track),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(vlib.index->counters.reads, reads);

    track = (den_model_track)77u;
    CHECK_EQ(den_model_library_find_by_hash(&vlib, 0xdeadbeefcafebabeull,
                                            &track),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(track, (den_model_track)77u);
    CHECK_EQ(den_model_library_find_by_hash(NULL, 0ull, &track),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_find_by_hash(&vlib, 0ull, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    library_v11_free(&v11);
    return 0;
}

static int test_v1_direct_access_matches_the_walks(void)
{
    struct den_model_library_entry entry;
    den_model_track expected;
    uint32_t id;
    uint32_t position = 0;
    uint32_t album_idx;

    CHECK(ensure_library() == 0);
    /* Earlier cases ran other files through this cache; its tags are page
     * numbers, not file identities, so start from empty pages. */
    den_index_cache_clear(&cache);

    /* Every artist by index against the walk's concrete answers. */
    for (id = 0; id < 26u; ++id)
    {
        uint32_t tracks = id < 22u ? 154u : 153u;

        CHECK_EQ(den_model_library_artist_at(&library, id, &entry),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.id, id);
        CHECK_EQ(entry.tracks, tracks);
        CHECK_EQ(entry.first, position);
        /* The run's first record in file order is record `id` itself: the
         * fixture's artist ids cycle with the record number. */
        CHECK_EQ(den_model_library_reference(&library, id, &expected),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.track, expected);
        position += tracks;
    }

    /* Every album by index, past 128 included: descending ids, ten each,
     * first record (399 - idx) * 10. */
    for (album_idx = 0; album_idx < 400u; ++album_idx)
    {
        uint32_t album_id = 399u - album_idx;

        CHECK_EQ(den_model_library_album_at(&library, album_idx, &entry),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.id, album_id);
        CHECK_EQ(entry.tracks, 10u);
        CHECK_EQ(entry.first, album_idx * 10u);
        CHECK_EQ(den_model_library_reference(&library, album_id * 10u,
                                             &expected),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.track, expected);
    }

    entry.id = 0xabcdefu;
    CHECK_EQ(den_model_library_artist_at(&library, 26u, &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(entry.id, 0xabcdefu);
    CHECK_EQ(den_model_library_album_at(&library, 400u, &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(entry.id, 0xabcdefu);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "strict text preserves malformed and buffer refusals",
          test_strict_text_validates_before_classifying_buffer },
        { "a string larger than the cache leaves the output untouched",
          test_text_larger_than_cache_leaves_output_untouched },
        { "open counts the kinds", test_open_counts_the_kinds },
        { "the artist list is the display-name order",
          test_the_artist_list_is_the_display_name_order },
        { "the album list is one entry per album",
          test_the_album_list_is_one_entry_per_album },
        { "the counts and ladder are the linear walk",
          test_the_counts_and_ladder_are_the_linear_walk },
        { "an anchor inside a run resolves to the next entry",
          test_an_anchor_inside_a_run_resolves_to_the_next_entry },
        { "short and long runs agree with the walk",
          test_short_and_long_runs_agree_with_the_walk },
        { "a long run is jumped and the cache stays bounded",
          test_a_long_run_is_jumped_and_the_cache_stays_bounded },
        { "an unsorted tail agrees with the walk",
          test_an_unsorted_tail_agrees_with_the_walk },
        { "one album run longer than a page",
          test_one_album_run_longer_than_a_page },
        { "an order position resolves to its record",
          test_an_order_position_resolves_to_its_record },
        { "the reference round trips in both directions",
          test_the_reference_round_trips_in_both_directions },
        { "a reference's text is the fixture's text",
          test_a_references_text_is_the_fixtures_text },
        { "zero and out-of-range references are refusals",
          test_zero_and_out_of_range_references_are_refusals },
        { "a zero-capacity text buffer is an argument",
          test_a_zero_capacity_text_buffer_is_an_argument },
        { "a refused next leaves the view where it was",
          test_a_refused_next_leaves_the_view_where_it_was },
        { "a missing index is a named refusal",
          test_a_missing_index_is_a_named_refusal },
        { "a truncated index is a named refusal",
          test_a_truncated_index_is_a_named_refusal },
        { "a malformed order is a named refusal",
          test_a_malformed_order_is_a_named_refusal },
        { "null and bad vocabulary are refusals",
          test_null_and_bad_vocabulary_are_refusals },
        { "display text fits and truncates ASCII",
          test_display_text_fits_and_truncates_ascii },
        { "display text refuses bad arguments",
          test_display_text_refuses_bad_arguments },
        { "display text never splits a codepoint",
          test_display_text_never_splits_a_codepoint },
        { "display text read failure empties the output",
          test_display_text_read_failure_empties_the_output },
        { "v1.1 open takes counts from the header",
          test_v11_open_takes_counts_from_the_header },
        { "v1.1 artist and album at use the cache",
          test_v11_artist_and_album_at_use_the_cache },
        { "v1.1 malformed directory rows are refused",
          test_v11_malformed_directory_rows_are_refused },
        { "find by hash on v1.1 and v1", test_find_by_hash_on_v11_and_v1 },
        { "v1 direct access matches the walks",
          test_v1_direct_access_matches_the_walks },
    };

    return den_test_run("model library", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
