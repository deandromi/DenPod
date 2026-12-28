/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_library_lists.c — §12.2's library, the two walks a screen scrolls:
 * §6.2's A-Z ladder and the Artist screen's filtered album list (§4.3).
 *
 * The fixture is the other library suite's, through library_fixture.h: same
 * index, same cache, same read seam, and the cases are the ones the single
 * thousand-line file had, in their order. The properties:
 *
 *   1. The ladder answers each letter with the entry index the companion's
 *      anchor table names, not "letter minus A" — the A anchor is not
 *      necessarily entry 0, because §6.2 sorts the digit bucket above it.
 *   2. A letter with no artist answers with the next one, a letter past the
 *      last artist with the last entry, and an empty list with RANGE; no
 *      answer is ever a position past the list.
 *   3. An artist's albums are the documented filter over the album walk: the
 *      album's artist is its first record's, the §4.9 order is unchanged, and
 *      the entry is read once — the grouping's own read supplies the filter.
 *   4. Refusals leave the cursor and the entry untouched.
 */
#include "den_test.h"

#include "library_fixture.h"

#include <string.h>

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
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;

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
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;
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
    memset(&local_file, 0, sizeof(local_file));
    local_file.bytes = local.bytes;
    local_file.size = local.size;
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

static int test_v11_ladder_walks_anchors_and_propagates_io(void)
{
    struct library_v11 fixture;
    struct memory_file source = {0};
    struct den_index index;
    struct den_model_library vlib;
    static uint8_t pages[4u * DEN_INDEX_PAGE_BYTES];
    uint32_t tags[4];
    struct den_index_cache page_cache;
    uint32_t answer;

    CHECK(library_v11_build_many_artists(&fixture, RECORDS) == 0);
    source.bytes = fixture.bytes;
    source.size = fixture.size;
    CHECK_EQ(den_index_open(&index, memory_read, &source, source.size),
             DEN_INDEX_OK);

    /* A falls inside the first run, B and C both resolve to entry two,
     * and all later letters clamp. The non-letter bucket sorts before A. */
    uint8_t *anchors = fixture.bytes + index.header.anchors_offset;
    memset(anchors, 0, DEN_INDEX_ANCHOR_COUNT * 8u);
    store32(anchors, 9u);
    store32(anchors + 4u, 1u);
    store32(anchors + 8u, 11u);
    store32(anchors + 16u, 20u);
    store32(anchors + 20u, 1u);
    for (uint32_t letter = 3u; letter < 26u; ++letter)
        store32(anchors + letter * 8u, RECORDS);
    store32(anchors + 26u * 8u + 4u, 9u);

    CHECK_EQ(den_index_open(&index, memory_read, &source, source.size),
             DEN_INDEX_OK);
    CHECK_EQ(den_index_cache_init(&page_cache, pages, tags, 4u), DEN_INDEX_OK);
    CHECK_EQ(den_model_library_open(&vlib, &index, &page_cache),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(vlib.counts.artists, 400u);
    CHECK_EQ(den_model_library_letter_entry(&vlib, 'A', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 1u);
    CHECK_EQ(den_model_library_letter_entry(&vlib, 'B', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 2u);
    CHECK_EQ(den_model_library_letter_entry(&vlib, 'C', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 2u);
    CHECK_EQ(den_model_library_letter_entry(&vlib, 'Z', &answer),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(answer, 399u);

    den_index_cache_clear(&page_cache);
    source.fail_offset = index.header.artist_dir_offset + DEN_INDEX_PAGE_BYTES;
    source.fail_after = 1u;
    vlib.counts.artists = 123u;
    vlib.ladder[0] = 123u;
    CHECK_EQ(den_model_library_open(&vlib, &index, &page_cache),
             DEN_MODEL_LIBRARY_ERR_INDEX_READ);
    CHECK_EQ(den_model_library_index_error(&vlib), DEN_INDEX_ERR_IO);
    CHECK_EQ(vlib.counts.artists, 123u);
    CHECK_EQ(vlib.ladder[0], 123u);

    library_v11_free(&fixture);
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

static int test_an_album_entry_is_read_once(void)
{
    struct index_fixture local;
    struct memory_file local_file;
    struct den_model_library small;
    struct den_model_library_view view;
    struct den_model_library_artist_albums cursor;
    struct den_model_library_entry album;
    struct den_model_library_entry plain;
    uint64_t base;
    uint64_t walk;
    uint64_t filter;

    CHECK(open_local(&small, &local, &local_file, 200u) == 0);

    /* The same first album, once through the ordinary album walk and once
     * through the artist filter. Both walk the same run of records; the
     * filter's artist check comes from the first record the grouping already
     * read, so the filter may not cost a second read of that record. The cache
     * counters are deltas around a clear, because clear keeps the totals. */
    den_index_cache_clear(small.cache);
    base = small.cache->hits + small.cache->misses;
    CHECK_EQ(den_model_library_begin(&small, DEN_MODEL_LIBRARY_ALBUMS, &view),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_next(&small, &view, &plain), 1);
    walk = small.cache->hits + small.cache->misses - base;

    CHECK_EQ(den_model_library_artist_albums_begin(&small, plain.track,
                                                   &cursor),
             DEN_MODEL_LIBRARY_OK);
    den_index_cache_clear(small.cache);
    base = small.cache->hits + small.cache->misses;
    CHECK_EQ(den_model_library_artist_albums_next(&small, &cursor, &album), 1);
    filter = small.cache->hits + small.cache->misses - base;

    CHECK_EQ(album.id, plain.id);
    CHECK_EQ(album.first, plain.first);
    CHECK_EQ(filter, walk);

    index_fixture_free(&local);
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

static int test_v11_artist_album_count_and_at_past_128(void)
{
    struct library_v11 v11;
    struct memory_file local_file;
    struct den_model_library vlib;
    struct den_model_library_entry entry;
    den_model_track expected;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t album_index = 0;

    /* One album per artist, 400 of each: the artist-to-albums array is the
     * identity over artists, with album indices descending (the album order
     * runs 399 down to 0), so position 200 is artist 200's only album. */
    CHECK(library_v11_build_many_artists(&v11, RECORDS) == 0);
    CHECK(open_library_v11(&vlib, &v11, &local_file) == 0);

    CHECK_EQ(den_model_library_artist_album_count(&vlib, 200u, &first, &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(first, 200u);
    CHECK_EQ(count, 1u);
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 0u, &first, &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(first, 0u);
    CHECK_EQ(count, 1u);
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 399u, &first, &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(first, 399u);
    CHECK_EQ(count, 1u);

    CHECK_EQ(den_model_library_artist_album_at(&vlib, 200u, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(album_index, 199u);
    CHECK_EQ(entry.id, 200u);
    CHECK_EQ(entry.tracks, 10u);
    CHECK_EQ(entry.first, 1990u);
    CHECK_EQ(den_model_library_reference(&vlib, 2000u, &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(entry.track, expected);

    CHECK_EQ(den_model_library_artist_album_at(&vlib, 399u, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(album_index, 0u);
    CHECK_EQ(entry.id, 399u);

    uint64_t reads = vlib.index->counters.reads;
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 200u, &first, &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_artist_album_at(&vlib, first, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(vlib.index->counters.reads, reads);

    /* A miss writes the empty result at the insertion point: artist 400
     * sorts past every artist in the array. */
    first = 0xabcdefu;
    count = 0xabcdefu;
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 400u, &first, &count),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(first, 400u);
    CHECK_EQ(count, 0u);

    album_index = 0xabcdefu;
    entry.id = 0xabcdefu;
    CHECK_EQ(den_model_library_artist_album_at(&vlib, 400u, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(album_index, 0xabcdefu);
    CHECK_EQ(entry.id, 0xabcdefu);

    CHECK_EQ(den_model_library_artist_album_count(NULL, 0u, &first, &count),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 0u, NULL, &count),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 0u, &first, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_album_at(NULL, 0u, &album_index, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_album_at(&vlib, 0u, NULL, &entry),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    CHECK_EQ(den_model_library_artist_album_at(&vlib, 0u, &album_index, NULL),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);

    library_v11_free(&v11);
    return 0;
}

static int test_v11_artist_albums_match_the_filter(void)
{
    struct library_v11 v11;
    struct memory_file local_file;
    struct den_model_library vlib;
    struct den_model_library_entry entry;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t album_index = 0;
    uint32_t step;

    CHECK(library_v11_build(&v11, RECORDS, 0u) == 0);
    CHECK(open_library_v11(&vlib, &v11, &local_file) == 0);

    /* Artist 12 owns the same 31 albums the filter test walks (399, 386,
     * ..., 9). Its run starts at 185 in the sorted array: the six artists
     * below it that own albums (0, 2, 4, 6, 8, 10) hold 31+31+31+30+31+31.
     * Both numbers are past 128, through the binary-searched directory. */
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 12u, &first, &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(first, 185u);
    CHECK_EQ(count, 31u);

    for (step = 0; step < 31u; ++step)
    {
        CHECK_EQ(den_model_library_artist_album_at(&vlib, first + step,
                                                   &album_index, &entry),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.id, 399u - step * 13u);
        CHECK_EQ(album_index, step * 13u);
        CHECK_EQ(entry.tracks, 10u);
        CHECK_EQ(entry.first, step * 13u * 10u);
    }

    /* Artist 1 starts no album: RANGE, with the insertion point (artist 0's
     * 31 albums come first) and a zero count. */
    CHECK_EQ(den_model_library_artist_album_count(&vlib, 1u, &first, &count),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(first, 31u);
    CHECK_EQ(count, 0u);

    library_v11_free(&v11);
    return 0;
}

static int test_v1_artist_album_count_and_at_fallback(void)
{
    struct den_model_library_entry entry;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t album_index = 0;
    uint32_t step;

    CHECK(ensure_library() == 0);
    den_index_cache_clear(&cache);

    /* Identical answers to the v1.1 directory, by scanning the album walk:
     * artist 12's run still starts at 185 and holds the same 31 albums. */
    CHECK_EQ(den_model_library_artist_album_count(&library, 12u, &first,
                                                  &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(first, 185u);
    CHECK_EQ(count, 31u);

    for (step = 0; step < 31u; ++step)
    {
        CHECK_EQ(den_model_library_artist_album_at(&library, first + step,
                                                   &album_index, &entry),
                 DEN_MODEL_LIBRARY_OK);
        CHECK_EQ(entry.id, 399u - step * 13u);
        CHECK_EQ(album_index, step * 13u);
    }

    CHECK_EQ(den_model_library_artist_album_count(&library, 1u, &first, &count),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(first, 31u);
    CHECK_EQ(count, 0u);

    /* Position 0 of the array is artist 0's first album in album order:
     * album 390 (10 * 390 is divisible by 26), at album index 9. */
    CHECK_EQ(den_model_library_artist_album_at(&library, 0u, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(album_index, 9u);
    CHECK_EQ(entry.id, 390u);

    album_index = 0xabcdefu;
    entry.id = 0xabcdefu;
    CHECK_EQ(den_model_library_artist_album_at(&library, 400u, &album_index,
                                               &entry),
             DEN_MODEL_LIBRARY_ERR_RANGE);
    CHECK_EQ(album_index, 0xabcdefu);
    CHECK_EQ(entry.id, 0xabcdefu);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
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
        { "v1.1 ladder walks anchors and propagates I/O failure",
          test_v11_ladder_walks_anchors_and_propagates_io },
        { "an artist's albums are the filtered album walk",
          test_an_artists_albums_are_the_filtered_album_walk },
        { "an album entry is read once", test_an_album_entry_is_read_once },
        { "artist album refusals leave outputs untouched",
          test_artist_album_refusals_leave_outputs_untouched },
        { "v1.1 artist album count and at past 128",
          test_v11_artist_album_count_and_at_past_128 },
        { "v1.1 artist albums match the filter",
          test_v11_artist_albums_match_the_filter },
        { "v1 artist album count and at fallback",
          test_v1_artist_album_count_and_at_fallback },
    };

    return den_test_run("model library lists", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
