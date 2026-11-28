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
    den_model_track fourth;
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

    /* The fourth record of the next artist's run is on a page the walk has not
     * read: it is four artist cycles (4 * 26 records) from the run's first. A
     * failure there lands in the middle of the run, after the old code had
     * already moved its cursor. */
    CHECK_EQ(den_model_library_order_track(&small,
                                           DEN_MODEL_LIBRARY_ORDER_ARTIST,
                                           start + 3u, &fourth),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_number(&small, fourth, &number),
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
    };

    return den_test_run("model library", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
