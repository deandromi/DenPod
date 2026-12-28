/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_library_bridge.c — §9.9's index, as the tables §4.3's screens draw.
 *
 * The index is the storage lane's own fixture (tests/host/storage/index_fixture.c),
 * so this suite checks the firmware's composition against a file with known
 * answers and does not invent a second writer. What it cannot say is what HFS+
 * on a 6G does: the device path opens a volume and a real file, and no device has
 * run it (§14.5 — tested, not run).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_library_bridge.h"
#include "den_crc32c.h"
#include "den_model_library.h"
#include "den_prefs.h"
#include "den_test.h"
#include "index_fixture.h"
#include "state_media.h"

struct fixture_source
{
    const uint8_t *bytes;
    uint64_t size;
    uint32_t reads;
    uint64_t fail_at;
};

static den_app app;
static den_library_bridge bridge;
static struct fixture_source source;

/* §9.10's cover reader, injected: the test answers a path by writing one known
 * pixel value, and remembers what it was asked for so the name can be checked.
 * `wrong_length` is the fixture a short file must be refused by. */
struct test_covers
{
    uint64_t last68;
    uint64_t last112;
    uint32_t reads68;
    uint32_t reads112;
    uint8_t wrong_length;
};

static struct test_covers covers;

static uint64_t cover_path_hash(const char *path)
{
    uint64_t hash = 0u;
    uint32_t i;

    if ((path == NULL) || (strncmp(path, "/Covers/", 8u) != 0))
        return 0u;
    for (i = 0u; i < 16u; ++i)
    {
        char c = path[8u + i];
        uint64_t digit;

        if ((c >= '0') && (c <= '9'))
            digit = (uint64_t)(c - '0');
        else if ((c >= 'a') && (c <= 'f'))
            digit = (uint64_t)(c - 'a' + 10);
        else
            return 0u;
        hash = (hash << 4) | digit;
    }
    return hash;
}

static int cover_read(void *context, const char *path, void *buffer,
                      size_t capacity, size_t *out_size)
{
    struct test_covers *state = (struct test_covers *)context;
    uint64_t hash = cover_path_hash(path);
    uint16_t *pixels = (uint16_t *)buffer;
    size_t count;
    size_t i;

    if ((state == NULL) || (buffer == NULL) || (out_size == NULL)
        || (hash == 0u))
        return -1;
    if ((capacity != DEN_LIBRARY_COVER_68_BYTES)
        && (capacity != DEN_LIBRARY_COVER_112_BYTES))
        return -1;

    count = capacity / 2u;
    for (i = 0u; i < count; ++i)
        pixels[i] = (uint16_t)(hash & 0xFFFFu);

    if (capacity == DEN_LIBRARY_COVER_68_BYTES)
    {
        state->last68 = hash;
        state->reads68++;
    }
    else
    {
        state->last112 = hash;
        state->reads112++;
    }
    *out_size = (state->wrong_length != 0u) ? (capacity - 1u) : capacity;
    return 0;
}

static int fixture_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    struct fixture_source *s = (struct fixture_source *)context;

    if ((offset > s->size) || ((uint64_t)length > s->size - offset))
        return -1;
    if (s->fail_at != 0u && offset <= s->fail_at && s->fail_at - offset < length)
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    ++s->reads;
    return 0;
}

static void fresh(void)
{
    memset(&app, 0, sizeof app);
    memset(&bridge, 0, sizeof bridge);
    memset(&source, 0, sizeof source);
    memset(&covers, 0, sizeof covers);
    den_library_bridge_init(&bridge, &app);
    den_library_bridge_set_cover_reader(&bridge, cover_read, &covers);
}

static int open_fixture(struct index_fixture *fixture)
{
    if (index_fixture_build(fixture, 60u, 0u, 0u) != 0)
        return 1;
    source.bytes = fixture->bytes;
    source.size = (uint64_t)fixture->size;
    return den_library_bridge_open_index(&bridge, fixture_read, &source,
                                         source.size) == DEN_OK ? 0 : 1;
}

static int case_open_populates_the_lists(void)
{
    struct index_fixture fixture;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    CHECK_EQ(bridge.open, 1u);
    /* §12.13's 1024 slots: 4 MiB of pages, and the count is the header's. */
    CHECK_EQ(sizeof bridge.cache_pages, DEN_LIBRARY_CACHE_BYTES);
    CHECK_EQ(DEN_LIBRARY_CACHE_BYTES, 4194304u);
    CHECK_EQ(bridge.cache.slots, DEN_LIBRARY_CACHE_SLOTS);
    CHECK_EQ(bridge.library.counts.tracks, 60u);

    /* 60 records, ten tracks per album in the fixture's album order. */
    CHECK_EQ(app.albums.count, bridge.album_count);
    CHECK_EQ(app.albums.count, 6u);
    CHECK_EQ(app.artists.count, bridge.artist_count);
    CHECK(app.artists.count >= 26u);
    CHECK(app.albums.items == bridge.albums);
    CHECK(app.artists.items == bridge.artists);
    CHECK(app.albums.count_text != NULL);
    CHECK(app.artists.count_text != NULL);
    CHECK(app.albums.items[0].title != NULL);
    CHECK(app.albums.items[0].title[0] != '\0');
    CHECK(app.albums.items[0].artist != NULL);
    CHECK(app.artists.items[0].name != NULL);
    CHECK(app.artists.items[0].meta != NULL);

    den_library_bridge_close(&bridge);
    CHECK_EQ(bridge.open, 0u);
    index_fixture_free(&fixture);
    return 0;
}

static int case_album_drill_down(void)
{
    struct index_fixture fixture;
    uint32_t count = 0u;
    const den_model_track *refs;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    app.albums.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.album_info.track_count, 10u);
    CHECK(app.album_info.meta.title != NULL);
    CHECK(app.album_info.meta.title[0] != '\0');
    CHECK(app.album_info.tracks == bridge.album_tracks);
    CHECK(app.album_info.tracks[0].number != NULL);
    CHECK(app.album_info.tracks[0].title[0] != '\0');
    CHECK(app.album_info.tracks[0].duration[0] != '\0');

    refs = den_library_bridge_album_tracks(&bridge, &count);
    CHECK(refs != NULL);
    CHECK_EQ(count, 10u);
    CHECK(refs[0] != DEN_MODEL_TRACK_NONE);

    /* A second service pass with nothing moved is not a rebuild. */
    CHECK_EQ(den_library_bridge_service(&bridge), 0);

    /* A different cover loads a different run. */
    app.albums.selected = 1u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.album_info.track_count, 10u);
    CHECK_EQ(bridge.album_loaded_index, 1u);

    index_fixture_free(&fixture);
    return 0;
}

static int case_artist_drill_down_and_album_join(void)
{
    struct index_fixture fixture;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    app.ui_router.active = DEN_UI_SCREEN_ARTIST_DETAIL;
    app.artists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.artist_detail.album_count >= 1u);
    CHECK(app.artist_detail.meta.name != NULL);
    CHECK(app.artist_detail.albums[0].title[0] != '\0');

    /* Centre on the first album of that artist: the router pushes Album Info,
     * and the service maps the artist's album row back to the album order. */
    app.artist_detail.selected = 0u;
    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.album_info.track_count >= 1u);
    CHECK_EQ(app.album_info.track_count <= 10u, 1u);

    index_fixture_free(&fixture);
    return 0;
}

static int case_refusals_leave_the_bridge_closed(void)
{
    struct index_fixture fixture;

    fresh();
    CHECK_EQ(den_library_bridge_open_index(&bridge, NULL, &source, 0u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(bridge.open, 0u);

    /* A file that is not an index is refused, not counted as empty. */
    if (index_fixture_build(&fixture, 10u, 0u, 0u) != 0)
        return 1;
    fixture.bytes[0] = 0u;
    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_ERR_STATE);
    CHECK_EQ(bridge.open, 0u);
    index_fixture_free(&fixture);
    return 0;
}

/* --- §4.3's playlists, podcasts and audiobooks --------------------------- */

static den_model_track order_track(uint32_t position)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;

    (void)den_model_library_order_track(&bridge.library,
                                        DEN_MODEL_LIBRARY_ORDER_PATH, position,
                                        &track);
    return track;
}

static int case_playlist_m3u_parses_and_opens(void)
{
    struct index_fixture fixture;
    char data[512];
    char path0[128];
    char path1[128];
    char path2[160];
    char third[160];
    uint32_t i;
    uint32_t at = 0u;
    uint32_t count = 0u;
    const den_model_track *refs;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    index_fixture_path(0u, path0, sizeof path0);
    index_fixture_path(1u, path1, sizeof path1);
    index_fixture_path(2u, path2, sizeof path2);
    /* The third line is the same path with backslashes and no leading slash. */
    for (i = 0u; (i + 1u < sizeof third) && (path2[i + 1u] != '\0'); ++i)
        third[i] = (path2[i + 1u] == '/') ? '\\' : path2[i + 1u];
    third[i] = '\0';

    /* A BOM, a CRLF header, an EXTINF, a blank line, an absolute path, a path
     * with no leading slash, and a backslash path. */
    at = (uint32_t)snprintf(data, sizeof data,
                            "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:123,First\r\n%s\r\n"
                            "\r\n%s\r\n%s\r\n",
                            path0, &path1[1], third);
    CHECK(at > 0u);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "Morning", data, at),
             DEN_OK);

    CHECK_EQ(bridge.playlist_count, 1u);
    CHECK_STR(bridge.playlist_titles[0], "Morning");
    CHECK_EQ(bridge.playlist_data[0].count, 3u);
    CHECK_STR(bridge.playlist_metas[0], "3 tracks");
    CHECK_EQ(app.playlists.count, 1u);
    CHECK_STR(app.playlists.items[0].title, "Morning");
    CHECK_EQ(bridge.playlist_data[0].refs[0], order_track(0u));
    CHECK_EQ(bridge.playlist_data[0].refs[1], order_track(1u));
    CHECK_EQ(bridge.playlist_data[0].refs[2], order_track(2u));

    /* Re-adding the same name replaces the list, it does not append a second
     * tile: a companion that rewrites a playlist is one playlist. */
    at = (uint32_t)snprintf(data, sizeof data, "%s\n", path0);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "Morning", data, at),
             DEN_OK);
    CHECK_EQ(bridge.playlist_count, 1u);
    CHECK_EQ(bridge.playlist_data[0].count, 1u);

    /* The drill-down is the screen's selection and the bridge's load. */
    bridge.playlist_loaded = 0u;
    app.ui_router.active = DEN_UI_SCREEN_PLAYLIST_DETAIL;
    app.playlists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.playlist_detail.track_count, 1u);
    CHECK_STR(app.playlist_detail.meta.title, "Morning");
    CHECK_STR(app.playlist_detail.tracks[0].title, "Track 00000");
    CHECK(app.playlist_detail.tracks[0].meta[0] != '\0');
    CHECK_EQ(bridge.playlist_loaded, 1u);

    refs = den_library_bridge_playlist_tracks(&bridge, &count);
    CHECK(refs != NULL);
    CHECK_EQ(count, 1u);
    CHECK_EQ(refs[0], order_track(0u));

    /* A line that names no track is skipped, and mixed ASCII case still hits
     * the case-insensitively sorted ORDER_PATH binary search. */
    {
        char mixed[128];

        for (i = 0u; (i + 1u < sizeof mixed) && (path0[i] != '\0'); ++i)
        {
            char ch = path0[i];

            if ((ch >= 'a') && (ch <= 'z'))
                mixed[i] = (char)(ch - 'a' + 'A');
            else
                mixed[i] = ch;
        }
        mixed[i] = '\0';
        at = (uint32_t)snprintf(data, sizeof data, "%s\n/Music/Nothing.flac\n",
                                mixed);
    }
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "Missing", data, at),
             DEN_OK);
    CHECK_EQ(bridge.playlist_data[1].count, 1u);
    CHECK_EQ(bridge.playlist_data[1].refs[0], order_track(0u));

    index_fixture_free(&fixture);
    return 0;
}

static int case_playlist_cap_and_refusals(void)
{
    struct index_fixture fixture;
    char data[160];
    char name[16];
    char path0[128];
    uint32_t i;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;
    index_fixture_path(0u, path0, sizeof path0);
    (void)snprintf(data, sizeof data, "%s\n", path0);

    CHECK_EQ(den_library_bridge_add_playlist_m3u(NULL, "x", data, 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, NULL, data, 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "x", NULL, 1u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "", data, 1u),
             DEN_ERR_ARGUMENT);

    for (i = 0u; i < DEN_LIBRARY_PLAYLISTS_MAX; ++i)
    {
        (void)snprintf(name, sizeof name, "P%u", i);
        CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, name, data,
                                                     strlen(data)),
                 DEN_OK);
    }
    CHECK_EQ(bridge.playlist_count, DEN_LIBRARY_PLAYLISTS_MAX);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "one too many", data,
                                                 strlen(data)),
             DEN_ERR_FULL);
    CHECK_EQ(bridge.playlist_count, DEN_LIBRARY_PLAYLISTS_MAX);

    index_fixture_free(&fixture);
    return 0;
}

static int case_spoken_grouping_and_details(void)
{
    struct index_fixture fixture;
    den_library_spoken_source row;
    uint32_t count = 0u;
    const den_model_track *refs;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    memset(&row, 0, sizeof row);
    row.track = order_track(0u);
    row.content_hash = 0xAAAAAAAA00000001ull;
    row.path = "Podcasts/Show A/ep1.mp3";
    row.album = "Show A";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);

    row.track = order_track(1u);
    row.content_hash = 0xAAAAAAAA00000002ull;
    row.path = "/Podcasts/Show A/ep2.mp3"; /* the leading slash is optional */
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);

    row.track = order_track(2u);
    row.content_hash = 0xAAAAAAAA00000003ull;
    row.path = "podcasts/Show B/ep1.mp3"; /* the prefix folds case */
    row.album = "Show B";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);

    row.track = order_track(3u);
    row.content_hash = 0xBBBBBBBB00000001ull;
    row.path = "Audiobooks/Book/01.mp3";
    row.album = "Book";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);

    CHECK_EQ(bridge.podcast_count, 2u);
    CHECK_EQ(bridge.audiobook_count, 1u);
    CHECK_EQ(bridge.podcast_groups[0].total, 2u);
    CHECK_EQ(bridge.podcast_groups[1].total, 1u);
    CHECK_EQ(bridge.audiobook_groups[0].total, 1u);

    /* A path that is neither prefix is refused, and a missing album is not a
     * group. */
    row.path = "Music/Album 00000/Track 00000.flac";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row),
             DEN_ERR_UNSUPPORTED);
    row.path = "Podcasts/Show A/ep3.mp3";
    row.album = "";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_library_bridge_add_spoken(NULL, &row), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, NULL), DEN_ERR_ARGUMENT);

    /* The grid: two shows, the first with two episodes and one unplayed dot. */
    app.ui_router.active = DEN_UI_SCREEN_PODCASTS;
    (void)den_library_bridge_service(&bridge);
    CHECK_EQ(app.podcasts.count, 2u);
    CHECK_STR(app.podcasts.items[0].title, "Show A");
    CHECK_STR(app.podcasts.items[0].meta, "2 episodes");
    CHECK_EQ(app.podcasts.items[0].has_unplayed, 1u);
    CHECK(app.podcasts.items[0].cover_68 != NULL);

    /* The show's own screen: newest first is the index order's business, and
     * the rows are the group's references in that order. */
    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.podcast_detail.episode_count, 2u);
    CHECK_STR(app.podcast_detail.meta.title, "Show A");
    CHECK_STR(app.podcast_detail.episodes[0].title, "Track 00000");
    CHECK_EQ(app.podcast_detail.episodes[0].unplayed, 1u);
    CHECK(app.podcast_detail.episodes[0].meta[0] != '\0');
    refs = den_library_bridge_podcast_tracks(&bridge, &count);
    CHECK(refs != NULL);
    CHECK_EQ(count, 2u);
    CHECK_EQ(refs[0], order_track(0u));
    CHECK_EQ(refs[1], order_track(1u));

    /* A book: one chapter, its number and duration, and the detail's title. */
    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOK_DETAIL;
    app.audiobooks.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.audiobook_detail.chapter_count, 1u);
    CHECK_STR(app.audiobook_detail.meta.title, "Book");
    CHECK_STR(app.audiobook_detail.chapters[0].title, "Track 00003");
    CHECK(app.audiobook_detail.chapters[0].number[0] != '\0');
    CHECK_EQ(app.audiobook_detail.meta.progress_255, 0u);
    refs = den_library_bridge_audiobook_tracks(&bridge, &count);
    CHECK(refs != NULL);
    CHECK_EQ(count, 1u);
    CHECK_EQ(refs[0], order_track(3u));

    CHECK_EQ(den_library_bridge_track_count(&bridge), 60u);
    index_fixture_free(&fixture);
    return 0;
}

static int case_spoken_interleaved_groups_keep_their_own_refs(void)
{
    struct index_fixture fixture;
    den_library_spoken_source row;
    const den_model_track *refs;
    uint32_t count = 0u;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;
    memset(&row, 0, sizeof row);

    row.track = order_track(0u);
    row.path = "Podcasts/A/1.mp3";
    row.album = "A";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    row.track = order_track(1u);
    row.path = "Podcasts/B/1.mp3";
    row.album = "B";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    row.track = order_track(2u);
    row.path = "Podcasts/A/2.mp3";
    row.album = "A";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    row.track = order_track(3u);
    row.path = "Podcasts/B/2.mp3";
    row.album = "B";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    row.track = order_track(4u);
    row.path = "Podcasts/A/3.mp3";
    row.album = "A";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);

    CHECK_EQ(bridge.spoken_pool_used, 5u);
    CHECK_EQ(bridge.podcast_groups[0].pool_offset, 0u);
    CHECK_EQ(bridge.podcast_groups[0].count, 3u);
    CHECK_EQ(bridge.podcast_groups[1].pool_offset, 3u);
    CHECK_EQ(bridge.podcast_groups[1].count, 2u);
    CHECK_EQ(bridge.spoken_track_pool[0], order_track(0u));
    CHECK_EQ(bridge.spoken_track_pool[1], order_track(2u));
    CHECK_EQ(bridge.spoken_track_pool[2], order_track(4u));
    CHECK_EQ(bridge.spoken_track_pool[3], order_track(1u));
    CHECK_EQ(bridge.spoken_track_pool[4], order_track(3u));

    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    refs = den_library_bridge_podcast_tracks(&bridge, &count);
    CHECK(refs != NULL);
    CHECK_EQ(count, 3u);
    CHECK_EQ(refs[0], order_track(0u));
    CHECK_EQ(refs[1], order_track(2u));
    CHECK_EQ(refs[2], order_track(4u));

    app.podcasts.selected = 1u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    refs = den_library_bridge_podcast_tracks(&bridge, &count);
    CHECK(refs != NULL);
    CHECK_EQ(count, 2u);
    CHECK_EQ(refs[0], order_track(1u));
    CHECK_EQ(refs[1], order_track(3u));

    index_fixture_free(&fixture);
    return 0;
}

static int profile_read(void *context, const char *path, void *buffer,
                        size_t capacity, size_t *out_size)
{
    uint8_t *data = buffer;
    unsigned mode = *(unsigned *)context;
    uint32_t crc;
    unsigned i;
    if (strcmp(path, "/Covers/0123456789abcdef.dna") || capacity != 128u)
        return -1;
    memset(data, 0, capacity);
    memcpy(data, "DNS1", 4u);
    for (i = 0; i < 8u; i++)
        data[4+i] = (uint8_t)(0x0123456789abcdefULL >> (8*i));
    if (mode == 1u)
        data[4] ^= 1u;
    data[12] = 64u;
    data[85] = 255u;
    crc = den_crc32c(0u, data, 124u);
    for (i = 0; i < 4u; i++)
        data[124+i] = (uint8_t)(crc >> (8*i));
    if (mode == 2u)
        data[12] ^= 1u;
    *out_size = mode == 3u ? 127u : capacity;
    return 0;
}

static int case_profile(void)
{
    den_ui_now_playing *np = &app.ui_router.now_playing;
    unsigned mode;
    fresh();
    den_library_bridge_set_cover_reader(&bridge, profile_read, &mode);
    for (mode = 0u; mode <= 3u; mode++)
    {
        np->waveform[0] = 1u;
        np->waveform_complete = 1u;
        den_library_bridge_waveform(&bridge, 0x0123456789abcdefULL, np);
        CHECK_EQ(np->waveform_complete, mode == 0u);
        CHECK_EQ(np->waveform[0], mode == 0u ? 64u : 0u);
        CHECK_EQ(np->waveform[73], mode == 0u ? 255u : 0u);
    }
    return 0;
}

static int case_covers_are_named_by_the_hash(void)
{
    struct index_fixture fixture;
    const den_rgb565 *cover;
    uint32_t i;
    uint32_t reads;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    /* The grid the album screen draws: every visible tile asks the reader for
     * its own hash, and the pixels are the file's bytes unchanged. */
    app.ui_router.active = DEN_UI_SCREEN_ALBUMS;
    app.albums.first_row = 0u;
    (void)den_library_bridge_service(&bridge);
    for (i = 0u; (i < DEN_UI_ALBUMS_PAGE) && (i < bridge.album_count); ++i)
    {
        CHECK(app.albums.items[i].cover_68 != NULL);
        CHECK_EQ(app.albums.items[i].cover_68[0],
                 (uint16_t)(bridge.album_cover_hash[i] & 0xFFFFu));
    }
    CHECK_EQ(covers.last68,
             bridge.album_cover_hash[(DEN_UI_ALBUMS_PAGE < bridge.album_count)
                                         ? (DEN_UI_ALBUMS_PAGE - 1u)
                                         : (bridge.album_count - 1u)]);

    /* §4.4's 112x112 tile, and the cache answering the second ask with no
     * second read. */
    reads = covers.reads112;
    cover = den_library_bridge_cover_112(&bridge, bridge.album_cover_hash[0]);
    CHECK(cover != NULL);
    CHECK_EQ(covers.reads112, reads + 1u);
    CHECK_EQ(covers.last112, bridge.album_cover_hash[0]);
    CHECK_EQ(cover[0], (uint16_t)(bridge.album_cover_hash[0] & 0xFFFFu));
    cover = den_library_bridge_cover_112(&bridge, bridge.album_cover_hash[0]);
    CHECK(cover != NULL);
    CHECK_EQ(covers.reads112, reads + 1u);

    /* A file of the wrong length is not a cover of that size, and the refusal
     * is cached: a missing file costs one failed open, not one per pass. */
    covers.wrong_length = 1u;
    CHECK(den_library_bridge_cover_112(&bridge, 0x0123456789ABCDEFull) == NULL);
    covers.wrong_length = 0u;
    CHECK(den_library_bridge_cover_112(&bridge, 0x0123456789ABCDEFull) == NULL);
    CHECK(den_library_bridge_cover_112(NULL, 1u) == NULL);

    /* Changing the cover reader clears prior cached misses so a valid reader
     * succeeds immediately. */
    den_library_bridge_set_cover_reader(&bridge, cover_read, &covers);
    cover = den_library_bridge_cover_112(&bridge, 0x0123456789ABCDEFull);
    CHECK(cover != NULL);
    CHECK_EQ(cover[0], 0xCDEFu);

    index_fixture_free(&fixture);
    return 0;
}

/* Regression suite: empty detail guard, >6 cover LRU pointer invalidation,
 * changed==1 on cover fill, and 10-hour audiobook progress without 32-bit
 * multiply overflow. */
static int case_regressions_empty_lru_and_long_book(void)
{
    struct index_fixture fixture;
    uint32_t i;

    fresh();
    /* 120 tracks -> 12 albums (> DEN_LIBRARY_COVERS_MAX = 6). */
    if (index_fixture_build(&fixture, 120u, 0u, 0u) != 0)
        return 1;
    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(bridge.album_count, 12u);

    /* Drilling into empty playlist / spoken collections must stay safe and 0. */
    app.ui_router.active = DEN_UI_SCREEN_PLAYLIST_DETAIL;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.playlist_detail.track_count, 0u);
    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.podcast_detail.episode_count, 0u);
    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOK_DETAIL;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.audiobook_detail.chapter_count, 0u);

    /* Page 0 of Albums loads 6 covers and returns changed = 1; scrolling to
     * page 1 (rows 6..11) evicts page 0's cache slots and detaches their
     * pointers so off-page rows never alias the new tiles' pixel buffer. */
    app.ui_router.active = DEN_UI_SCREEN_ALBUMS;
    app.albums.first_row = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    for (i = 0u; i < 6u; ++i)
        CHECK(app.albums.items[i].cover_68 != NULL);

    app.albums.first_row = 2u; /* row index = first_row * 3 = 6 */
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    for (i = 0u; i < 6u; ++i)
        CHECK(app.albums.items[i].cover_68 == NULL);
    for (i = 6u; i < 12u; ++i)
    {
        CHECK(app.albums.items[i].cover_68 != NULL);
        CHECK_EQ(app.albums.items[i].cover_68[0],
                 (uint16_t)(bridge.album_cover_hash[i] & 0xFFFFu));
    }

    index_fixture_free(&fixture);
    return 0;
}

/* Scale guard, fast: 5,000 tracks is past every uint16_t that used to be a
 * count on this path, and small enough that firmware-test stays quick. The
 * 200,000-track measurement is `firmware-measure` (measure_library_scale.c). */
static int case_five_thousand_tracks_stay_whole(void)
{
    struct index_fixture fixture;
    den_model_track last;

    fresh();
    if (index_fixture_build(&fixture, 5000u, 0u, 0u) != 0)
        return 1;
    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(den_library_bridge_track_count(&bridge), 5000u);
    CHECK_EQ(bridge.library.counts.tracks, 5000u);
    CHECK_EQ(bridge.library.counts.albums, 500u);
    CHECK_EQ(bridge.library.counts.artists, 26u);
    /* The counts are the header's whole truth; only the window is bounded. */
    CHECK_EQ(bridge.album_count, 500u);
    CHECK_EQ(bridge.artist_count, 26u);
    CHECK_EQ(app.albums.count, 500u);
    CHECK_EQ(app.albums.items_window, DEN_LIBRARY_WINDOW);
    CHECK_STR(bridge.album_count_text, "500");
    CHECK_STR(bridge.artist_count_text, "26");
    /* The last record is reachable by its identity: a count that wrapped at
     * 16 bits would never find it. */
    last = den_library_bridge_find_by_hash(&bridge, 0x100001000ULL + 4999u);
    CHECK(last != DEN_MODEL_TRACK_NONE);
    index_fixture_free(&fixture);
    return 0;
}

static void patch_fixture_path(uint8_t *file, uint32_t rec, const char *new_path)
{
    uint64_t records_off = 4096u;
    uint64_t text_off = 0u;
    uint32_t path_off = 0u;
    uint8_t *r;
    uint8_t *t;
    uint32_t i;

    for (i = 0u; i < 8u; ++i)
        text_off |= (uint64_t)file[32u + i] << (i * 8u);
    r = file + records_off + (size_t)rec * DEN_INDEX_RECORD_BYTES;
    path_off = (uint32_t)r[8] | ((uint32_t)r[9] << 8) | ((uint32_t)r[10] << 16)
               | ((uint32_t)r[11] << 24);
    t = file + text_off + path_off;
    (void)snprintf((char *)t, 36u, "%s", new_path);
}

static void swap_order_path_pair(uint8_t *file, uint32_t records, uint32_t pos_a,
                                 uint32_t pos_b)
{
    uint64_t orders_off = 0u;
    uint8_t *base;
    uint32_t i;
    uint8_t tmp[4];

    for (i = 0u; i < 8u; ++i)
        orders_off |= (uint64_t)file[40u + i] << (i * 8u);
    base = file + orders_off + (size_t)DEN_INDEX_ORDER_PATH * records * 4u;
    memcpy(tmp, base + pos_a * 4u, 4u);
    memcpy(base + pos_a * 4u, base + pos_b * 4u, 4u);
    memcpy(base + pos_b * 4u, tmp, 4u);
}

/* >64 sorted + unsorted spoken discovery via ORDER_PATH binary search, and
 * bounded page reads (well below an O(N) scan of every record). */
static int case_large_library_spoken_and_bounded_reads(void)
{
    struct index_fixture fixture;

    fresh();
    CHECK_EQ(sizeof bridge.cache_pages, 1024u * DEN_INDEX_PAGE_BYTES);
    /* 260 records: [0, 240) sorted, [240, 260) unsorted. */
    if (index_fixture_build(&fixture, 260u, 20u, 0u) != 0)
        return 1;
    /* Sorted half: "/Audiobooks/" < "/Music/..." < "/Podcasts/" < "audiobooks/" < "podcasts/". */
    patch_fixture_path(fixture.bytes, 0u, "/Audiobooks/Book A/01.m4b");
    patch_fixture_path(fixture.bytes, 229u, "/Podcasts/Show A/ep01.mp3");
    swap_order_path_pair(fixture.bytes, 260u, 229u, 237u);
    patch_fixture_path(fixture.bytes, 238u, "audiobooks/Book B/01.m4b");
    patch_fixture_path(fixture.bytes, 239u, "podcasts/Show B/ep01.mp3");
    /* Unsorted tail [240, 260): placed at end so unsorted segment stays sorted. */
    patch_fixture_path(fixture.bytes, 259u, "/Podcasts/Unsorted/ep1.mp3");

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(bridge.podcast_count, 3u);
    CHECK_EQ(bridge.audiobook_count, 2u);
    /* 260 records use far fewer reads than scanning all tracks via random probes. */
    CHECK(source.reads < 180u);
    index_fixture_free(&fixture);
    return 0;
}

/* Two-segment ORDER_PATH search finds a sorted track even when the unsorted
 * tail starts with a lexicographically earlier path, and resolve_hashes works
 * in one sequential scan with duplicates and misses. */
static int case_two_segment_m3u_and_resolve_hashes(void)
{
    struct index_fixture fixture;
    uint64_t hashes[5];
    den_model_track resolved[5];
    const char *m3u = "Music/c.flac\nMusic/b.flac\n";

    fresh();
    /* Records 0..9 sorted ("Music/c.flac" last in sorted half), records
     * 10..11 unsorted ("Music/b.flac" < "Music/z.flac"). */
    if (index_fixture_build(&fixture, 12u, 2u, 0u) != 0)
        return 1;
    patch_fixture_path(fixture.bytes, 9u, "Music/c.flac");
    patch_fixture_path(fixture.bytes, 10u, "Music/b.flac");
    patch_fixture_path(fixture.bytes, 11u, "Music/z.flac");

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    source.reads = 0u;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);

    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "TwoSeg", m3u,
                                                 strlen(m3u)),
             DEN_OK);
    CHECK_EQ(bridge.playlist_count, 1u);
    CHECK_EQ(bridge.playlist_data[0].count, 2u);

    /* Single-pass multi-hash resolution (with duplicate & missing). */
    hashes[0] = 0x100001000ULL + 11u;
    hashes[1] = 0x999999999ULL; /* missing */
    hashes[2] = 0x100001000ULL + 1u;
    hashes[3] = 0x100001000ULL + 11u; /* duplicate */
    hashes[4] = 0x100001000ULL + 7u;
    den_library_bridge_resolve_hashes(&bridge, hashes, 5u, resolved);
    CHECK(resolved[0] != DEN_MODEL_TRACK_NONE);
    CHECK_EQ(resolved[1], DEN_MODEL_TRACK_NONE);
    CHECK(resolved[2] != DEN_MODEL_TRACK_NONE);
    CHECK_EQ(resolved[3], resolved[0]);
    CHECK(resolved[4] != DEN_MODEL_TRACK_NONE);

    index_fixture_free(&fixture);
    return 0;
}

/* Display text truncates where the strict accessor refuses: a screen
 * label shows its prefix, while the path stays strict (BUFFER). */
static int case_display_text_truncates(void)
{
    struct index_fixture fixture;
    den_model_track track = DEN_MODEL_TRACK_NONE;
    char tiny[8];
    char one[1];

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;
    CHECK_EQ(den_model_library_order_track(&bridge.library,
                                           DEN_MODEL_LIBRARY_ORDER_PATH, 0u,
                                           &track),
             DEN_MODEL_LIBRARY_OK);
    CHECK(track != DEN_MODEL_TRACK_NONE);

    /* Strict: "Track 00000" does not fit in 8 bytes. */
    memset(tiny, 'x', sizeof tiny);
    CHECK_EQ(den_model_library_title(&bridge.library, track, tiny,
                                     sizeof tiny),
             DEN_MODEL_LIBRARY_ERR_BUFFER);
    /* Display: the same buffer gets the fitting prefix. */
    CHECK_EQ(den_library_bridge_display_title(&bridge, track, tiny,
                                              (uint32_t)sizeof tiny),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(tiny, "Track 0");
    CHECK_EQ(den_library_bridge_display_artist_name(&bridge, track, tiny,
                                                    (uint32_t)sizeof tiny),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(tiny, "Artist ");
    CHECK_EQ(den_library_bridge_display_album_name(&bridge, track, tiny,
                                                   (uint32_t)sizeof tiny),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(tiny, "Album 0");
    /* Capacity 1 is the empty string; capacity 0 is an argument error. */
    CHECK_EQ(den_library_bridge_display_title(&bridge, track, one, 1u),
             DEN_MODEL_LIBRARY_OK);
    CHECK_STR(one, "");
    CHECK_EQ(den_library_bridge_display_title(&bridge, track, tiny, 0u),
             DEN_MODEL_LIBRARY_ERR_ARGUMENT);
    index_fixture_free(&fixture);
    return 0;
}

/* --- a dirty journal, on a synthetic volume through a fake ATA drive ------
 *
 * The smallest volume den_hfs_filesystem_mount accepts: a primary header
 * (block 0 +1024), an empty catalog fork (block 2) and an empty extents
 * fork (block 3), each one 512-byte header node. The clean control
 * (UNMOUNTED set) mounts and then fails for the missing index (E-09);
 * the dirty twin (attributes 0) must be refused at the journal check
 * (E-08) before the index is even looked for. */
#define LB_HFS_BLOCKS 32u
#define LB_HFS_BYTES (LB_HFS_BLOCKS * 4096u)

static uint8_t s_hfs_image[LB_HFS_BYTES];

struct lb_fake_drive
{
    uint8_t regs[DEN_ATA_REG_LAST];
    uint64_t lba;
    uint32_t count;
    uint32_t done;
    uint32_t offset;
    uint32_t reads;
    uint8_t phase; /* 0 idle, 2 read */
    uint8_t status;
};

static struct lb_fake_drive s_hfs_drive;
static den_storage s_hfs_storage;
static uint32_t s_hfs_clock_ms;

static void lb_put16be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void lb_put32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static void lb_put64be(uint8_t *p, uint64_t v)
{
    lb_put32be(p, (uint32_t)(v >> 32));
    lb_put32be(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

static void lb_hfs_fork(uint8_t *header, uint32_t fork_off, uint32_t start,
                        uint32_t blocks)
{
    lb_put64be(header + fork_off, (uint64_t)blocks * 4096u);
    lb_put32be(header + fork_off + 12u, blocks);
    lb_put32be(header + fork_off + 16u, start);
    lb_put32be(header + fork_off + 20u, blocks);
}

static void lb_hfs_btree_header_node(uint8_t *node)
{
    node[8] = 1u; /* BTHeaderNode */
    node[9] = 0u; /* height */
    lb_put16be(node + 10, 3u); /* numRecords */
    lb_put16be(node + 14, 0u); /* treeDepth */
    lb_put32be(node + 14 + 22, 8u); /* totalNodes */
    lb_put16be(node + 14 + 18, 512u); /* nodeSize */
}

static void lb_hfs_build(uint32_t dirty)
{
    uint8_t *header = s_hfs_image + 1024u;

    memset(s_hfs_image, 0, sizeof s_hfs_image);
    lb_put16be(header + 0, 0x482Bu); /* 'H+' */
    lb_put16be(header + 2, 4u);
    lb_put32be(header + 4, dirty != 0u ? 0u : (1u << 8)); /* UNMOUNTED */
    lb_put32be(header + 40, 4096u);
    lb_put32be(header + 44, LB_HFS_BLOCKS);
    lb_put32be(header + 48, 8u);
    lb_hfs_fork(header, 192u, 3u, 1u); /* extents fork, block 3 */
    lb_hfs_fork(header, 272u, 2u, 1u); /* catalog fork, block 2 */
    lb_hfs_btree_header_node(s_hfs_image + 2u * 4096u);
    lb_hfs_btree_header_node(s_hfs_image + 3u * 4096u);
}

static uint8_t lb_hfs_in8(void *context, enum den_ata_reg reg)
{
    struct lb_fake_drive *d = (struct lb_fake_drive *)context;

    if (reg == DEN_ATA_REG_DATA)
    {
        uint8_t byte = 0u;

        if (d->phase == 2u)
        {
            byte = s_hfs_image[(d->lba + d->done) * 512u + d->offset];
            d->offset++;
            if (d->offset == 512u)
            {
                d->offset = 0u;
                d->done++;
                if (d->done == d->count)
                {
                    d->phase = 0u;
                    d->status = 0x40u;
                }
            }
        }
        return byte;
    }
    if ((reg == DEN_ATA_REG_STATUS) || (reg == DEN_ATA_REG_ALT_STATUS))
        return d->status;
    if (reg < DEN_ATA_REG_LAST)
        return d->regs[reg];
    return 0xFFu;
}

static void lb_hfs_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    struct lb_fake_drive *d = (struct lb_fake_drive *)context;

    if (reg == DEN_ATA_REG_STATUS)
    {
        if ((value == 0x20u) || (value == 0x24u))
        {
            ++d->reads;
            d->lba = (uint64_t)d->regs[DEN_ATA_REG_LBA0]
                     | ((uint64_t)d->regs[DEN_ATA_REG_LBA1] << 8)
                     | ((uint64_t)d->regs[DEN_ATA_REG_LBA2] << 16)
                     | ((uint64_t)(d->regs[DEN_ATA_REG_LBA3] & 0x0Fu) << 24);
            /* The fixture drive is far below the LBA48 line, so the
             * protocol chooses READ SECTORS (0x20) with LBA0..3. */
            d->count = (d->regs[DEN_ATA_REG_COUNT] == 0u)
                           ? 256u
                           : (uint32_t)d->regs[DEN_ATA_REG_COUNT];
            d->done = 0u;
            d->offset = 0u;
            d->phase = 2u;
            d->status = 0x48u; /* DRDY|DRQ */
        }
        else
        {
            d->phase = 0u;
            d->status = 0x40u;
        }
        return;
    }
    if (reg < DEN_ATA_REG_LAST)
        d->regs[reg] = value;
}

static uint32_t lb_hfs_clock(void *context)
{
    (void)context;
    return ++s_hfs_clock_ms;
}

static void lb_hfs_connect(void)
{
    memset(&s_hfs_drive, 0, sizeof s_hfs_drive);
    memset(&s_hfs_storage, 0, sizeof s_hfs_storage);
    s_hfs_clock_ms = 0u;
    s_hfs_drive.status = 0x40u;
    s_hfs_storage.ata.port.context = &s_hfs_drive;
    s_hfs_storage.ata.port.in8 = lb_hfs_in8;
    s_hfs_storage.ata.port.out8 = lb_hfs_out8;
    s_hfs_storage.ata.port.settle = NULL;
    s_hfs_storage.ata.clock = lb_hfs_clock;
    s_hfs_storage.ata.clock_context = NULL;
    s_hfs_storage.ata.limit_ms = DEN_ATA_ANSWER_MS;
    s_hfs_storage.ident.sectors = LB_HFS_BYTES / 512u;
    s_hfs_storage.ident.sector_bytes = 512u;
    s_hfs_storage.have_music = 1u;
    s_hfs_storage.music_base = 0u;
    s_hfs_storage.music_length = LB_HFS_BYTES;
}

static int case_dirty_journal_is_refused_e08(void)
{
    lb_hfs_connect();
    /* Dirty: refused at the journal check, mount torn down. */
    lb_hfs_build(1u);
    fresh();
    CHECK_EQ(den_library_bridge_open_hfs(&bridge, &s_hfs_storage),
             DEN_ERR_STATE);
    CHECK_EQ(bridge.open, 0u);
    CHECK_EQ(bridge.has_filesystem, 0u);
    CHECK_EQ(bridge.degraded, 1u);
    CHECK_STR(bridge.error_code, "E-08");
    CHECK(strstr(bridge.error_detail, "Journal replay needed") != NULL);
    CHECK(strstr(bridge.error_detail, "reconnect to a computer") != NULL);
    CHECK_EQ(bridge.filesystem.catalog.tree.fork.size, 0u);

    /* Clean control: mounts, then fails only for the missing index. */
    lb_hfs_build(0u);
    fresh();
    CHECK_EQ(den_library_bridge_open_hfs(&bridge, &s_hfs_storage),
             DEN_ERR_STATE);
    CHECK_EQ(bridge.open, 0u);
    CHECK_STR(bridge.error_code, "E-09");
    return 0;
}

static uint16_t lb_hfs_catalog_row(uint8_t *leaf, uint16_t row, uint16_t at,
                                   uint32_t parent, const char *name, uint32_t id,
                                   uint32_t block, uint32_t bytes)
{
    uint16_t units = (uint16_t)strlen(name);
    lb_put16be(leaf + 4096u - (row + 1u) * 2u, at);
    uint8_t *key = leaf + at;
    lb_put16be(key, (uint16_t)(6u + units * 2u));
    lb_put32be(key + 2u, parent);
    lb_put16be(key + 6u, units);
    for (uint16_t i = 0u; i < units; ++i)
        lb_put16be(key + 8u + i * 2u, (uint8_t)name[i]);
    uint8_t *data = key + 8u + units * 2u;
    lb_put32be(data + 8u, id);
    if (block == 0u)
    {
        lb_put16be(data, DEN_HFS_RECORD_FOLDER);
        return (uint16_t)(data + 88u - leaf);
    }
    lb_put16be(data, DEN_HFS_RECORD_FILE);
    lb_hfs_fork(data, 88u, block, (bytes + 4095u) / 4096u);
    lb_put64be(data + 88u, bytes);
    return (uint16_t)(data + 248u - leaf);
}

static int case_disk_playlist_window_reuses_resolved_rows(void)
{
    enum { ROWS = 500, A_BLOCK = 12, Z_BLOCK = 25 };
    struct index_fixture fixture;
    CHECK_EQ(index_fixture_build(&fixture, 60u, 0u, 0u), 0);
    CHECK(fixture.size <= (A_BLOCK - 5u) * 4096u);
    fresh();
    lb_hfs_connect();
    lb_hfs_build(0u);
    uint8_t *volume = s_hfs_image + 1024u;
    lb_hfs_fork(volume, 192u, 4u, 1u);
    lb_hfs_fork(volume, 272u, 2u, 2u);
    lb_hfs_btree_header_node(s_hfs_image + 4u * 4096u);
    uint8_t *catalog = s_hfs_image + 2u * 4096u + 14u;
    lb_put16be(catalog, 1u);
    lb_put32be(catalog + 2u, 1u);
    lb_put32be(catalog + 6u, 4u);
    lb_put32be(catalog + 10u, 1u);
    lb_put32be(catalog + 14u, 1u);
    lb_put16be(catalog + 18u, 4096u);
    lb_put16be(catalog + 20u, 516u); /* maxKeyLength */
    lb_put32be(catalog + 22u, 2u);
    uint8_t *leaf = s_hfs_image + 3u * 4096u;
    memset(leaf, 0, 4096u);
    leaf[8] = 0xFFu;
    leaf[9] = 1u;
    lb_put16be(leaf + 10u, 4u);
    memcpy(s_hfs_image + 5u * 4096u, fixture.bytes, fixture.size);
    char *playlist = (char *)s_hfs_image + A_BLOCK * 4096u;
    size_t space = (Z_BLOCK - A_BLOCK) * 4096u;
    memcpy(playlist, "\xef\xbb\xbf", 3u);
    size_t bytes = 3u;
    for (uint32_t i = 0u; i < ROWS; ++i)
    {
        char path[128];
        index_fixture_path(i % 60u, path, sizeof path);
        int added = snprintf(playlist + bytes, space - bytes, "#note\r\n/no-track\n%s%s",
                             path, i + 1u == ROWS ? "" : "\r\n");
        CHECK(added > 0 && (size_t)added < space - bytes);
        bytes += (size_t)added;
    }
    char *other = (char *)s_hfs_image + Z_BLOCK * 4096u;
    index_fixture_path(59u, other, 128u);
    uint16_t at = lb_hfs_catalog_row(leaf, 0u, 14u, 2u, "denpod-index", 16u,
                                      5u, (uint32_t)fixture.size);
    at = lb_hfs_catalog_row(leaf, 1u, at, 2u, "Playlists", 17u, 0u, 0u);
    at = lb_hfs_catalog_row(leaf, 2u, at, 17u, "A.m3u", 18u, A_BLOCK, (uint32_t)bytes);
    at = lb_hfs_catalog_row(leaf, 3u, at, 17u, "Z.m3u", 19u, Z_BLOCK, (uint32_t)strlen(other));
    lb_put16be(leaf + 4096u - 10u, at);

    den_err opened = den_library_bridge_open_hfs(&bridge, &s_hfs_storage);
    if (opened != DEN_OK)
        fprintf(stderr, "%s\n", bridge.error_detail);
    CHECK_EQ(opened, DEN_OK);
    CHECK_EQ(bridge.playlist_count, 2u);
    CHECK_EQ(bridge.playlist_data[0].track_count, ROWS);
    CHECK_EQ(bridge.playlist_data[1].track_count, 1u);
    app.ui_router.active = DEN_UI_SCREEN_PLAYLIST_DETAIL;
    app.playlists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    den_model_track tracks[DEN_LIBRARY_WINDOW];
    uint32_t reads = s_hfs_drive.reads;
    uint64_t probes = bridge.cache.hits + bridge.cache.misses;
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, 0u, tracks, DEN_LIBRARY_WINDOW),
             DEN_LIBRARY_WINDOW);
    CHECK_EQ(s_hfs_drive.reads, reads);
    CHECK_EQ(bridge.cache.hits + bridge.cache.misses, probes);
    for (uint32_t i = 0u; i < DEN_LIBRARY_WINDOW; ++i)
        CHECK_EQ(tracks[i], order_track(i));

    /* Return the end of the resident window and continue the same scan. */
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, DEN_LIBRARY_WINDOW - 4u,
                                                    tracks, 8u), 8u);
    for (uint32_t i = 0u; i < 8u; ++i)
        CHECK_EQ(tracks[i], order_track(DEN_LIBRARY_WINDOW - 4u + i));

    den_ui_playlist_detail_select(&app.playlist_detail, ROWS - 10u);
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    reads = s_hfs_drive.reads;
    probes = bridge.cache.hits + bridge.cache.misses;
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, ROWS - 3u, tracks, 8u), 3u);
    CHECK_EQ(s_hfs_drive.reads, reads);
    CHECK_EQ(bridge.cache.hits + bridge.cache.misses, probes);
    CHECK_EQ(tracks[2], order_track((ROWS - 1u) % 60u));
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, ROWS - 100u, tracks, 5u), 5u);
    CHECK_EQ(tracks[0], order_track((ROWS - 100u) % 60u));
    CHECK_EQ(tracks[4], order_track((ROWS - 96u) % 60u));

    app.playlists.selected = 1u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, 0u, tracks, 1u), 1u);
    CHECK_EQ(tracks[0], order_track(59u));
    app.playlists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, 0u, tracks, 1u), 1u);
    CHECK_EQ(tracks[0], order_track(0u));
    index_fixture_free(&fixture);
    return 0;
}

/* FW-03: a stale track ref fails its info lookup, leaving hash 0.
 * A resume planted under hash 0 must not mark that episode played —
 * both the bulk-resume loop and lb_spoken_progress require have_info. */
static den_prefs s_resume_prefs;

static int case_stale_podcast_episode_stays_unplayed(void)
{
    struct index_fixture fixture;
    struct den_state_media handle;
    den_library_spoken_source row;
    uint32_t elapsed = 0u;

    fresh();
    if (open_fixture(&fixture) != 0)
        return 1;

    if (tsm_format() != 0)
        return 1;
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&s_resume_prefs, &handle), DEN_OK);
    app.prefs = &s_resume_prefs;
    CHECK_EQ(den_prefs_save_resume(&s_resume_prefs, 0u, 5000u), DEN_OK);
    CHECK_EQ(den_prefs_load_resume(&s_resume_prefs, 0u, &elapsed), DEN_OK);
    CHECK_EQ(elapsed, 5000u);

    memset(&row, 0, sizeof row);
    row.track = (den_model_track)9999u; /* stale: no such record */
    row.content_hash = 0xAAAAAAAA00000001ull;
    row.path = "Podcasts/Show A/ep1.mp3";
    row.album = "Show A";
    CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    CHECK_EQ(bridge.podcast_count, 1u);

    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(bridge.podcast_episode_count, 1u);
    CHECK_EQ(bridge.podcast_episodes[0].unplayed, 1u);
    CHECK_EQ(bridge.podcast_groups[0].unplayed, 1u);
    CHECK_EQ(app.podcasts.items[0].has_unplayed, 1u);

    index_fixture_free(&fixture);
    return 0;
}


/* --- Wave 3A: unbounded counts behind 32-entry windows -------------------- */

static uint8_t *fx_record(uint8_t *file, uint32_t i)
{
    return file + 4096u + (size_t)i * DEN_INDEX_RECORD_BYTES;
}

static uint64_t fx_header64(const uint8_t *file, uint32_t at)
{
    uint64_t v = 0u;
    uint32_t i;

    for (i = 0u; i < 8u; ++i)
        v |= (uint64_t)file[at + i] << (i * 8u);
    return v;
}

static void fx_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void fx_put64(uint8_t *p, uint64_t v)
{
    fx_put32(p, (uint32_t)v);
    fx_put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t *fx_order(uint8_t *file, uint32_t order, uint32_t records)
{
    uint64_t at = fx_header64(file, 40u);

    return (uint32_t *)(file + at + (size_t)order * records * 4u);
}

static int open_records(struct index_fixture *fixture, uint32_t records)
{
    fresh();
    if (index_fixture_build(fixture, records, 0u, 0u) != 0)
        return 1;
    source.bytes = fixture->bytes;
    source.size = (uint64_t)fixture->size;
    source.reads = 0u;
    return den_library_bridge_open_index(&bridge, fixture_read, &source,
                                         source.size) == DEN_OK
               ? 0
               : 1;
}

/* Replace one record's path with a string of any test-needed length. The new
 * text region is appended to the fixture, so a long path does not overwrite
 * its neighbours or get silently truncated by the patching helper. */
static int append_fixture_path(struct index_fixture *fixture, uint32_t record,
                               const char *path)
{
    uint64_t old_offset = fx_header64(fixture->bytes, 32u);
    uint64_t old_bytes = fx_header64(fixture->bytes, 88u);
    size_t path_bytes = strlen(path) + 1u;
    size_t new_offset = (fixture->size + 4095u) & ~(size_t)4095u;
    size_t new_size;
    uint8_t *bytes;

    if ((old_bytes > (uint64_t)UINT32_MAX)
        || (path_bytes > (size_t)UINT32_MAX - (size_t)old_bytes))
        return -1;
    new_size = new_offset + (size_t)old_bytes + path_bytes;
    bytes = (uint8_t *)realloc(fixture->bytes, new_size);
    if (bytes == NULL)
        return -1;
    fixture->bytes = bytes;
    memset(bytes + fixture->size, 0, new_size - fixture->size);
    memcpy(bytes + new_offset, bytes + (size_t)old_offset, (size_t)old_bytes);
    memcpy(bytes + new_offset + (size_t)old_bytes, path, path_bytes);
    fx_put32(fx_record(bytes, record) + 8, (uint32_t)old_bytes);
    fx_put64(bytes + 32, (uint64_t)new_offset);
    fx_put64(bytes + 88, old_bytes + (uint64_t)path_bytes);
    fixture->size = new_size;
    return 0;
}

static int case_duration_samples_the_library_tail(void)
{
    const uint32_t records = 2048u;
    struct index_fixture fixture;
    char path[700];
    den_model_track tracks[4];
    uint32_t count;
    uint32_t duration;
    uint32_t number;

    fresh();
    CHECK_EQ(index_fixture_build(&fixture, records, 0u, 0u), 0);
    for (uint32_t i = 0u; i < records; ++i)
        fx_record(fixture.bytes, i)[40] |= DEN_INDEX_FLAG_UNPLAYABLE;
    memset(path, 'a', sizeof path - 1u);
    path[sizeof path - 1u] = '\0';
    memcpy(path, "/Audiobooks/", sizeof "/Audiobooks/" - 1u);
    CHECK_EQ(append_fixture_path(&fixture, records - 5u, path), 0);
    memset(path, 'a', sizeof "/Audiobooks/" - 1u);
    memcpy(path, "/Music/", sizeof "/Music/" - 1u);
    CHECK_EQ(append_fixture_path(&fixture, records - 1u, path), 0);
    for (uint32_t i = records - 5u; i < records; i += 4u)
    {
        uint8_t *record = fx_record(fixture.bytes, i);
        fx_put32(record + 28u, 300000u);
        record[38] = DEN_INDEX_FORMAT_FLAC;
        record[40] = 0u;
    }
    source.bytes = fixture.bytes;
    source.size = fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source, source.size), DEN_OK);
    CHECK_EQ(den_library_bridge_build_duration(&bridge, 60u, tracks, 4u,
                                               &duration, &count), DEN_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(duration, 300000u);
    CHECK_EQ(den_model_library_number(&bridge.library, tracks[0], &number), DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(number, records - 1u);
    index_fixture_free(&fixture);
    return 0;
}

/* An over-long path has no comparison direction. It sits at the first binary
 * search midpoint, after a valid podcast in path order; treating its refusal
 * as cmp=-1 walks past that podcast. The documented skip policy must instead
 * fall back to a walk and still discover the valid row exactly once. */
static int case_overlong_path_does_not_invent_search_direction(void)
{
    struct index_fixture fixture;
    den_model_track track = DEN_MODEL_TRACK_NONE;
    uint32_t *order;
    uint32_t pos = 0u;
    uint32_t i;
    char long_path[600];
    char path[512];
    char short_path[36];

    fresh();
    if (index_fixture_build(&fixture, 65u, 0u, 0u) != 0)
        return 1;
    patch_fixture_path(fixture.bytes, 0u, "/Podcasts/Show/ep.mp3");
    for (i = 33u; i < 65u; ++i)
    {
        (void)snprintf(short_path, sizeof short_path, "/zz/%05u", i);
        patch_fixture_path(fixture.bytes, i, short_path);
    }
    memcpy(long_path, "/Zebra/", 7u);
    memset(long_path + 7, 'x', sizeof long_path - 8u);
    long_path[sizeof long_path - 1u] = '\0';
    /* Lowercase folding makes /zebra sort between /Podcasts and /zz. */
    CHECK_EQ(append_fixture_path(&fixture, 1u, long_path), 0);

    order = fx_order(fixture.bytes, DEN_INDEX_ORDER_PATH, 65u);
    for (i = 2u; i < 33u; ++i)
        order[pos++] = i;                 /* /Music, before /Podcasts */
    order[pos++] = 0u;                   /* valid /Podcasts row */
    order[pos++] = 1u;                   /* over-long /Zebra row at mid 32 */
    for (i = 33u; i < 65u; ++i)
        order[pos++] = i;                /* /zz, after /Zebra */
    CHECK_EQ(pos, 65u);

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    source.reads = 0u;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(den_model_library_order_track(&bridge.library,
                                           DEN_MODEL_LIBRARY_ORDER_PATH, 32u,
                                           &track),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_path(&bridge.library, track, path, sizeof path),
             DEN_MODEL_LIBRARY_ERR_BUFFER);
    CHECK_EQ(bridge.podcast_count, 1u);
    CHECK_EQ(bridge.podcast_groups[0].total, 1u);
    CHECK_EQ(bridge.podcast_groups[0].count, 1u);
    CHECK_EQ(bridge.spoken_pool_used, 1u);
    CHECK_EQ(bridge.podcast_groups[0].refs[0], order_track(31u));

    index_fixture_free(&fixture);
    return 0;
}

/* Exact 2^32 and above-2^32 sums must not wrap either progress or remaining
 * time. The latter's remaining value is one millisecond above the established
 * uint32_t text-formatter boundary and therefore saturates there explicitly. */
static int case_spoken_totals_do_not_wrap_at_32_bits(void)
{
    struct index_fixture fixture;
    struct den_model_library_track_info info;
    struct den_state_media handle;
    den_library_spoken_source row;
    uint32_t i;

    fresh();
    if (index_fixture_build(&fixture, 60u, 0u, 0u) != 0)
        return 1;
    fx_put32(fx_record(fixture.bytes, 0u) + 28, UINT32_MAX);
    fx_put32(fx_record(fixture.bytes, 1u) + 28, UINT32_MAX);
    fx_put32(fx_record(fixture.bytes, 2u) + 28, 2u); /* duration = 2^33 */
    fx_put32(fx_record(fixture.bytes, 3u) + 28, UINT32_MAX);
    fx_put32(fx_record(fixture.bytes, 4u) + 28, 1u); /* duration = 2^32 */
    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);

    CHECK_EQ(tsm_format(), 0);
    handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&s_resume_prefs, &handle), DEN_OK);
    app.prefs = &s_resume_prefs;
    memset(&row, 0, sizeof row);
    row.path = "Audiobooks/Book/ch.mp3";
    for (i = 0u; i < 5u; ++i)
    {
        row.track = order_track(i);
        row.content_hash = 0xABC0000000000000ull + i;
        row.album = (i < 3u) ? "Above" : "Exact";
        CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    }
    CHECK_EQ(den_library_bridge_track_info(&bridge, order_track(0u), &info), 0);
    CHECK_EQ(den_prefs_save_resume(&s_resume_prefs, info.content_hash,
                                   UINT32_MAX),
             DEN_OK);
    CHECK_EQ(den_library_bridge_track_info(&bridge, order_track(1u), &info), 0);
    CHECK_EQ(den_prefs_save_resume(&s_resume_prefs, info.content_hash, 1u),
             DEN_OK); /* elapsed = 2^32 */
    CHECK_EQ(den_library_bridge_track_info(&bridge, order_track(3u), &info), 0);
    CHECK_EQ(den_prefs_save_resume(&s_resume_prefs, info.content_hash,
                                   UINT32_MAX),
             DEN_OK);

    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOK_DETAIL;
    app.audiobooks.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.audiobook_detail.meta.progress_255, 127u);
    CHECK_STR(app.audiobook_detail.meta.remaining, "71582:47");

    app.audiobooks.selected = 1u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.audiobook_detail.meta.progress_255, 254u);
    CHECK_STR(app.audiobook_detail.meta.remaining, "0:00"); /* one ms */

    index_fixture_free(&fixture);
    return 0;
}

/* >128 albums behind the window: album #199 opens and drills down exactly. */
static int case_many_albums_window_and_drill(void)
{
    struct index_fixture fixture;

    if (open_records(&fixture, 2000u) != 0)
        return 1;
    CHECK_EQ(bridge.album_count, 200u);
    CHECK_EQ(app.albums.count, 200u);
    CHECK_EQ(app.albums.items_window, DEN_LIBRARY_WINDOW);

    den_ui_albums_select(&app.albums, 199u);
    app.ui_router.active = DEN_UI_SCREEN_ALBUMS;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.albums.items_base <= 199u);
    CHECK(199u < app.albums.items_base + app.albums.items_window);
    CHECK_STR(app.albums.items[199u - app.albums.items_base].title,
              "Album 00000");

    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(bridge.album_loaded_index, 199u);
    CHECK_EQ(app.album_info.track_count, 10u);
    CHECK_EQ(den_library_bridge_album_track_count(&bridge), 10u);

    index_fixture_free(&fixture);
    return 0;
}

/* A 500-track album: the count says 500, the window scrolls to track #499,
 * and the copy accessor reaches it without any window at all. */
static int case_big_album_500_tracks(void)
{
    struct index_fixture fixture;
    uint32_t *order;
    uint32_t *keep;
    uint32_t pos = 500u;
    uint32_t i;
    den_model_track expected = DEN_MODEL_TRACK_NONE;
    den_model_track out[4];

    fresh();
    if (index_fixture_build(&fixture, 2000u, 0u, 0u) != 0)
        return 1;
    for (i = 0u; i < 500u; ++i)
        fx_put32(fx_record(fixture.bytes, i) + 44, 9999u);
    keep = (uint32_t *)malloc(2000u * sizeof(uint32_t));
    CHECK(keep != NULL);
    order = fx_order(fixture.bytes, DEN_INDEX_ORDER_ALBUM, 2000u);
    memcpy(keep, order, 2000u * sizeof(uint32_t));
    for (i = 0u; i < 500u; ++i)
        order[i] = i;
    for (i = 0u; i < 2000u; ++i)
    {
        if (keep[i] >= 500u)
            order[pos++] = keep[i];
    }
    free(keep);
    CHECK_EQ(pos, 2000u);

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    /* One 500-run plus the remaining 150 albums of ten. */
    CHECK_EQ(bridge.album_count, 151u);

    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    app.albums.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.album_info.track_count, 500u);
    CHECK_EQ(den_library_bridge_album_track_count(&bridge), 500u);
    CHECK_STR(bridge.album_meta_line1, "500 tracks");

    CHECK_EQ(den_model_library_order_track(
                 &bridge.library, DEN_MODEL_LIBRARY_ORDER_ALBUM, 499u,
                 &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_library_bridge_copy_album_tracks(&bridge, 499u, out, 4u),
             1u);
    CHECK_EQ(out[0], expected);
    CHECK_EQ(den_library_bridge_copy_album_tracks(&bridge, 0u, out, 4u), 4u);

    den_ui_album_info_select(&app.album_info, 499u);
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.album_info.tracks_base <= 499u);
    CHECK(499u < app.album_info.tracks_base + app.album_info.tracks_window);
    CHECK_EQ(bridge.album_refs[499u - app.album_info.tracks_base], expected);
    CHECK_STR(app.album_info.tracks[499u - app.album_info.tracks_base].title,
              "Track 00499");

    index_fixture_free(&fixture);
    return 0;
}

/* Every tile of the visible 3x2 page resident in the loaded window: the
 * page is first_row*COLS .. +PAGE, the last page partial at the count. */
static int albums_page_resident(void)
{
    uint32_t first = app.albums.first_row * DEN_UI_ALBUMS_COLS;
    uint32_t last = first + DEN_UI_ALBUMS_PAGE - 1u;

    if (last >= app.albums.count)
        last = app.albums.count - 1u;
    return (first >= app.albums.items_base)
           && (last < app.albums.items_base + app.albums.items_window)
           && (app.albums.selected >= app.albums.items_base)
           && (app.albums.selected
               < app.albums.items_base + app.albums.items_window);
}

static int artists_page_resident(void)
{
    uint32_t first = app.artists.first_row * DEN_UI_ARTISTS_COLS;
    uint32_t page = DEN_UI_ARTISTS_COLS * DEN_UI_ARTISTS_ROWS;
    uint32_t last = first + page - 1u;

    if (last >= app.artists.count)
        last = app.artists.count - 1u;
    return (first >= app.artists.items_base)
           && (last < app.artists.items_base + app.artists.items_window)
           && (app.artists.selected >= app.artists.items_base)
           && (app.artists.selected
               < app.artists.items_base + app.artists.items_window);
}

/* Ordinary one-row steps in both directions keep the whole visible page
 * loaded: at selected 30 the page is 27..32, and a window check that
 * looked only at the selection and first row left tile 32 outside the
 * first 32-row window. The ladder letter resolves once loaded. */
static int case_albums_visible_page_stays_in_window(void)
{
    struct index_fixture fixture;
    uint32_t step;

    if (open_records(&fixture, 2000u) != 0)
        return 1;
    CHECK_EQ(bridge.album_count, 200u);
    app.ui_router.active = DEN_UI_SCREEN_ALBUMS;
    (void)den_library_bridge_service(&bridge);
    CHECK(albums_page_resident());

    for (step = 0u; step < 30u; ++step)
    {
        den_ui_albums_move(&app.albums, 1);
        (void)den_library_bridge_service(&bridge);
        CHECK(albums_page_resident());
    }
    CHECK_EQ(app.albums.selected, 30u);
    CHECK_EQ(den_library_bridge_active_ladder_letter(&bridge),
             (uint8_t)'A');

    for (step = 0u; step < 30u; ++step)
    {
        den_ui_albums_move(&app.albums, -1);
        (void)den_library_bridge_service(&bridge);
        CHECK(albums_page_resident());
    }
    CHECK_EQ(app.albums.selected, 0u);
    CHECK_EQ(den_library_bridge_active_ladder_letter(&bridge),
             (uint8_t)'A');

    /* The last page is partial: 195..199, clamped at the count. */
    den_ui_albums_select(&app.albums, 199u);
    (void)den_library_bridge_service(&bridge);
    CHECK(albums_page_resident());
    CHECK_EQ(den_library_bridge_active_ladder_letter(&bridge),
             (uint8_t)'A');

    index_fixture_free(&fixture);
    return 0;
}

/* The same page guarantee on Artists, over 250 artists behind the
 * window (the many-artists fixture shape), forward and back. */
static int case_artists_visible_page_stays_in_window(void)
{
    struct index_fixture fixture;
    uint32_t *order;
    uint32_t step;
    uint32_t i;

    fresh();
    if (index_fixture_build(&fixture, 2000u, 0u, 0u) != 0)
        return 1;
    for (i = 0u; i < 2000u; ++i)
        fx_put32(fx_record(fixture.bytes, i) + 48, i / 8u);
    order = fx_order(fixture.bytes, DEN_INDEX_ORDER_ARTIST, 2000u);
    for (i = 0u; i < 2000u; ++i)
        order[i] = i;

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(bridge.artist_count, 250u);
    app.ui_router.active = DEN_UI_SCREEN_ARTISTS;
    (void)den_library_bridge_service(&bridge);
    CHECK(artists_page_resident());

    for (step = 0u; step < 30u; ++step)
    {
        den_ui_artists_move(&app.artists, 1);
        (void)den_library_bridge_service(&bridge);
        CHECK(artists_page_resident());
    }
    CHECK_EQ(app.artists.selected, 30u);
    CHECK(den_library_bridge_active_ladder_letter(&bridge) != 0u);

    for (step = 0u; step < 30u; ++step)
    {
        den_ui_artists_move(&app.artists, -1);
        (void)den_library_bridge_service(&bridge);
        CHECK(artists_page_resident());
    }
    CHECK_EQ(app.artists.selected, 0u);
    CHECK(den_library_bridge_active_ladder_letter(&bridge) != 0u);

    /* The last page is partial: 246..249, clamped at the count. */
    den_ui_artists_select(&app.artists, 249u);
    (void)den_library_bridge_service(&bridge);
    CHECK(artists_page_resident());

    index_fixture_free(&fixture);
    return 0;
}

/* >128 artists behind the window, and the artist's own album joins exactly. */
static int case_many_artists_window_and_join(void)
{
    struct index_fixture fixture;
    uint32_t *order;
    uint32_t first = 0u;
    uint32_t count = 0u;
    uint32_t global = 0xFFFFFFFFu;
    struct den_model_library_entry entry;
    uint32_t i;

    fresh();
    if (index_fixture_build(&fixture, 2000u, 0u, 0u) != 0)
        return 1;
    for (i = 0u; i < 2000u; ++i)
        fx_put32(fx_record(fixture.bytes, i) + 48, i / 8u);
    order = fx_order(fixture.bytes, DEN_INDEX_ORDER_ARTIST, 2000u);
    for (i = 0u; i < 2000u; ++i)
        order[i] = i;

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(bridge.artist_count, 250u);
    CHECK_EQ(app.artists.count, 250u);

    den_ui_artists_select(&app.artists, 249u);
    app.ui_router.active = DEN_UI_SCREEN_ARTISTS;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.artists.items_base <= 249u);
    CHECK(249u < app.artists.items_base + app.artists.items_window);

    /* Artist 248 owns album 199 (its first record is that album's first). */
    app.artists.selected = 248u;
    app.ui_router.active = DEN_UI_SCREEN_ARTIST_DETAIL;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(bridge.artist_loaded_index, 248u);
    CHECK_EQ(den_model_library_artist_album_count(&bridge.library, 248u,
                                                  &first, &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(app.artist_detail.album_count, count);
    CHECK(count >= 1u);
    CHECK_EQ(den_model_library_artist_album_at(&bridge.library, first,
                                               &global, &entry),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(bridge.artist_album_global[0], global);

    app.artist_detail.selected = 0u;
    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(bridge.album_loaded_index, global);

    index_fixture_free(&fixture);
    return 0;
}

/* One artist with 150 albums: the detail window scrolls to album row #149
 * and opens that exact global album, with no 128-row scan anywhere. */
static int case_artist_with_150_albums(void)
{
    struct index_fixture fixture;
    uint32_t *order;
    uint32_t first = 0u;
    uint32_t count = 0u;
    uint32_t global = 0u;
    struct den_model_library_entry entry;
    uint32_t i;
    uint32_t id;
    uint32_t pos = 0u;

    fresh();
    if (index_fixture_build(&fixture, 2000u, 0u, 0u) != 0)
        return 1;
    for (i = 0u; i < 2000u; ++i)
    {
        uint32_t artist = ((i % 10u == 0u) && (i < 1500u)) ? 7u : (i % 26u);

        fx_put32(fx_record(fixture.bytes, i) + 48, artist);
    }
    order = fx_order(fixture.bytes, DEN_INDEX_ORDER_ARTIST, 2000u);
    for (id = 0u; id < 26u; ++id)
    {
        for (i = 0u; i < 2000u; ++i)
        {
            uint32_t artist = ((i % 10u == 0u) && (i < 1500u)) ? 7u : (i % 26u);

            if (artist == id)
                order[pos++] = i;
        }
    }
    CHECK_EQ(pos, 2000u);

    source.bytes = fixture.bytes;
    source.size = (uint64_t)fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);

    app.artists.selected = 7u;
    app.ui_router.active = DEN_UI_SCREEN_ARTIST_DETAIL;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(den_model_library_artist_album_count(&bridge.library, 7u, &first,
                                                  &count),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(count, 150u);
    CHECK_EQ(app.artist_detail.album_count, 150u);

    CHECK_EQ(den_model_library_artist_album_at(&bridge.library, first + 149u,
                                               &global, &entry),
             DEN_MODEL_LIBRARY_OK);
    den_ui_artist_detail_select(&app.artist_detail, 149u);
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.artist_detail.albums_base <= 149u);
    CHECK(149u
          < app.artist_detail.albums_base + app.artist_detail.albums_window);
    CHECK_EQ(bridge.artist_album_global[149u - app.artist_detail.albums_base],
             global);
    CHECK(global != 0u);

    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(bridge.album_loaded_index, global);

    index_fixture_free(&fixture);
    return 0;
}

/* A >96-track, >16 KiB in-memory playlist, plus playlists past the old 32. */
static int case_big_playlist_and_many_playlists(void)
{
    static char data[40000];
    struct index_fixture fixture;
    uint32_t at = 0u;
    uint32_t i;
    den_model_track out[2];

    if (open_fixture(&fixture) != 0)
        return 1;
    for (i = 0u; i < 500u; ++i)
    {
        char path[128];

        index_fixture_path(i % 60u, path, sizeof path);
        at += (uint32_t)snprintf(&data[at], sizeof data - at, "%s\n", path);
    }
    CHECK(at > DEN_LIBRARY_PLAYLIST_BYTES);
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, "Big", data, at),
             DEN_OK);
    CHECK_EQ(bridge.playlist_data[0].track_count, 500u);
    CHECK_EQ(bridge.playlist_data[0].count, 500u);
    CHECK_STR(bridge.playlist_metas[0], "500 tracks");

    app.ui_router.active = DEN_UI_SCREEN_PLAYLIST_DETAIL;
    app.playlists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(den_library_bridge_copy_playlist_tracks(&bridge, 499u, out, 2u),
             1u);
    CHECK_EQ(out[0], order_track(499u % 60u));
    CHECK_EQ(app.playlist_detail.track_count, 500u);
    CHECK_EQ(den_library_bridge_playlist_track_count(&bridge), 500u);
    den_ui_playlist_detail_select(&app.playlist_detail, 499u);
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.playlist_detail.tracks_base <= 499u);
    CHECK(499u
          < app.playlist_detail.tracks_base + app.playlist_detail.tracks_window);
    CHECK_STR(app.playlist_detail
                  .tracks[499u - app.playlist_detail.tracks_base]
                  .title,
              "Track 00019");

    for (i = 0u; i < 40u; ++i)
    {
        char name[24];
        char path[128];
        uint32_t len;

        (void)snprintf(name, sizeof name, "Extra %u", i);
        index_fixture_path(0u, path, sizeof path);
        len = (uint32_t)snprintf(data, sizeof data, "%s\n", path);
        CHECK_EQ(den_library_bridge_add_playlist_m3u(&bridge, name, data, len),
                 DEN_OK);
    }
    CHECK_EQ(bridge.playlist_count, 41u);

    index_fixture_free(&fixture);
    return 0;
}

/* >32 shows and books, and one show with 200 episodes behind the window. */
static int case_many_spoken_groups_and_episodes(void)
{
    struct index_fixture fixture;
    den_library_spoken_source row;
    den_model_track out[2];
    uint32_t i;
    uint32_t e;

    if (open_fixture(&fixture) != 0)
        return 1;
    memset(&row, 0, sizeof row);
    for (i = 0u; i < 40u; ++i)
    {
        char album[48];

        (void)snprintf(album, sizeof album, "Show %02u", i);
        row.album = album;
        row.path = "Podcasts/S/ep.mp3";
        for (e = 0u; e < 3u; ++e)
        {
            row.track = order_track((i * 3u + e) % 60u);
            row.content_hash = 0xE000000000000000ull + i * 3u + e;
            CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
        }
    }
    for (i = 0u; i < 40u; ++i)
    {
        char album[48];

        (void)snprintf(album, sizeof album, "Book %02u", i);
        row.album = album;
        row.path = "Audiobooks/B/ch.mp3";
        for (e = 0u; e < 3u; ++e)
        {
            row.track = order_track((i * 3u + e) % 60u);
            row.content_hash = 0xF000000000000000ull + i * 3u + e;
            CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
        }
    }
    CHECK_EQ(bridge.podcast_count, 40u);
    CHECK_EQ(bridge.audiobook_count, 40u);

    row.album = "Big Show";
    row.path = "Podcasts/Big/ep.mp3";
    for (e = 0u; e < 200u; ++e)
    {
        row.track = order_track(e % 60u);
        row.content_hash = 0xB160000000000000ull + e;
        CHECK_EQ(den_library_bridge_add_spoken(&bridge, &row), DEN_OK);
    }
    CHECK_EQ(bridge.podcast_count, 41u);
    CHECK_EQ(bridge.podcast_groups[40].total, 200u);
    CHECK_EQ(bridge.podcast_groups[40].count, 200u);

    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 40u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.podcast_detail.episode_count, 200u);
    CHECK_EQ(den_library_bridge_podcast_track_count(&bridge), 200u);
    CHECK_EQ(den_library_bridge_copy_podcast_tracks(&bridge, 199u, out, 2u),
             1u);
    CHECK_EQ(out[0], order_track(199u % 60u));

    den_ui_podcast_detail_select(&app.podcast_detail, 199u);
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK(app.podcast_detail.episodes_base <= 199u);
    CHECK(199u < app.podcast_detail.episodes_base
                     + app.podcast_detail.episodes_window);
    CHECK_STR(app.podcast_detail
                  .episodes[199u - app.podcast_detail.episodes_base]
                  .title,
              "Track 00019");

    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOK_DETAIL;
    app.audiobooks.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&bridge), 1);
    CHECK_EQ(app.audiobook_detail.chapter_count, 3u);
    CHECK_EQ(den_library_bridge_audiobook_track_count(&bridge), 3u);
    CHECK_EQ(den_library_bridge_copy_audiobook_tracks(&bridge, 2u, out, 2u),
             1u);
    CHECK_EQ(out[0], order_track(2u));

    index_fixture_free(&fixture);
    return 0;
}

/* A v1.1 copy of the 60-record fixture: header dirs appended, hashes sorted.
 * Written here, not by the reader, so a wrong offset cannot agree with itself. */
struct v11_bridge_fixture
{
    struct index_fixture legacy;
    uint8_t *bytes;
    size_t size;
};

static int build_v11_bridge(struct v11_bridge_fixture *fx)
{
    uint32_t format_counts[7] = { 0 };
    uint64_t artist_dir_off;
    uint64_t album_dir_off;
    uint64_t artist_albums_off;
    uint64_t hash_off;
    uint64_t at;
    uint32_t i;
    uint32_t k;

    memset(fx, 0, sizeof(*fx));
    if (index_fixture_build(&fx->legacy, 60u, 0u, 0u) != 0)
        return -1;
    artist_dir_off = (uint64_t)fx->legacy.size;
    album_dir_off = artist_dir_off + 26u * DEN_INDEX_ARTIST_DIR_BYTES;
    artist_albums_off = album_dir_off + 6u * DEN_INDEX_ALBUM_DIR_BYTES;
    hash_off = artist_albums_off + 6u * DEN_INDEX_ARTIST_ALBUM_BYTES;
    fx->size = (size_t)(hash_off + 60u * DEN_INDEX_HASH_ENTRY_BYTES);
    fx->bytes = (uint8_t *)calloc(1, fx->size);
    if (fx->bytes == NULL)
    {
        index_fixture_free(&fx->legacy);
        return -1;
    }
    memcpy(fx->bytes, fx->legacy.bytes, fx->legacy.size);
    for (i = 0u; i < 60u; ++i)
        ++format_counts[index_fixture_format(i)];
    fx_put32(fx->bytes + 76, DEN_INDEX_HEADER_FLAG_DIRS);
    fx_put32(fx->bytes + 128, 26u);
    fx_put32(fx->bytes + 132, 6u);
    for (k = 0u; k < 7u; ++k)
        fx_put32(fx->bytes + 136u + k * 4u, format_counts[k]);
    fx_put64(fx->bytes + 168, artist_dir_off);
    fx_put64(fx->bytes + 176, 26u * DEN_INDEX_ARTIST_DIR_BYTES);
    fx_put64(fx->bytes + 184, album_dir_off);
    fx_put64(fx->bytes + 192, 6u * DEN_INDEX_ALBUM_DIR_BYTES);
    fx_put64(fx->bytes + 200, artist_albums_off);
    fx_put64(fx->bytes + 208, 6u * DEN_INDEX_ARTIST_ALBUM_BYTES);
    fx_put64(fx->bytes + 216, hash_off);
    fx_put64(fx->bytes + 224, 60u * DEN_INDEX_HASH_ENTRY_BYTES);

    {
        uint32_t first = 0u;

        for (k = 0u; k < 26u; ++k)
        {
            uint32_t tracks = 0u;
            uint32_t first_record = k;

            for (i = k; i < 60u; i += 26u)
                ++tracks;
            at = artist_dir_off + (uint64_t)k * DEN_INDEX_ARTIST_DIR_BYTES;
            fx_put32(fx->bytes + at, first);
            fx_put32(fx->bytes + at + 4, tracks);
            fx_put32(fx->bytes + at + 8, k);
            fx_put32(fx->bytes + at + 12, first_record);
            first += tracks;
        }
    }
    for (k = 0u; k < 6u; ++k)
    {
        uint32_t album_id = 5u - k;

        at = album_dir_off + (uint64_t)k * DEN_INDEX_ALBUM_DIR_BYTES;
        fx_put32(fx->bytes + at, k * 10u);
        fx_put32(fx->bytes + at + 4, 10u);
        fx_put32(fx->bytes + at + 8, album_id);
        fx_put32(fx->bytes + at + 12, (album_id * 10u) % 26u);
        fx_put32(fx->bytes + at + 16, album_id * 10u);
    }
    {
        /* (artist_id, album_index) sorted by artist then album index. */
        uint32_t rows[6][2];
        uint32_t r = 0u;

        for (k = 0u; k < 6u; ++k)
        {
            uint32_t album_id = 5u - k;

            rows[r][0] = (album_id * 10u) % 26u;
            rows[r][1] = k;
            ++r;
        }
        for (i = 0u; i < 6u; ++i)
        {
            for (k = i + 1u; k < 6u; ++k)
            {
                if ((rows[k][0] < rows[i][0])
                    || ((rows[k][0] == rows[i][0]) && (rows[k][1] < rows[i][1])))
                {
                    uint32_t a0 = rows[i][0];
                    uint32_t a1 = rows[i][1];

                    rows[i][0] = rows[k][0];
                    rows[i][1] = rows[k][1];
                    rows[k][0] = a0;
                    rows[k][1] = a1;
                }
            }
        }
        for (k = 0u; k < 6u; ++k)
        {
            at = artist_albums_off + (uint64_t)k * DEN_INDEX_ARTIST_ALBUM_BYTES;
            fx_put32(fx->bytes + at, rows[k][0]);
            fx_put32(fx->bytes + at + 4, rows[k][1]);
        }
    }
    for (i = 0u; i < 60u; ++i)
    {
        at = hash_off + (uint64_t)i * DEN_INDEX_HASH_ENTRY_BYTES;
        fx_put64(fx->bytes + at, 0x100000000ull + 0x1000u + i);
        fx_put32(fx->bytes + at + 8, i);
    }
    return 0;
}

static int case_v11_hash_resolution(void)
{
    struct v11_bridge_fixture fx;
    uint64_t hashes[5];
    den_model_track resolved[5];
    den_model_track expected = DEN_MODEL_TRACK_NONE;
    uint32_t reads_before;

    fresh();
    CHECK_EQ(build_v11_bridge(&fx), 0);
    source.bytes = fx.bytes;
    source.size = (uint64_t)fx.size;
    source.reads = 0u;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source,
                                           source.size),
             DEN_OK);
    CHECK_EQ(bridge.library.counts.artists, 26u);
    CHECK_EQ(bridge.library.counts.albums, 6u);
    CHECK_EQ(app.albums.count, 6u);

    hashes[0] = 0x100000000ull + 0x1000u + 59u;
    hashes[1] = 0xDEADBEEFull;
    hashes[2] = 0x100000000ull + 0x1000u;
    hashes[3] = 0x100000000ull + 0x1000u + 30u;
    hashes[4] = hashes[0];
    reads_before = source.reads;
    den_library_bridge_resolve_hashes(&bridge, hashes, 5u, resolved);
    CHECK_EQ(den_model_library_reference(&bridge.library, 59u, &expected),
             DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(resolved[0], expected);
    CHECK_EQ(resolved[1], DEN_MODEL_TRACK_NONE);
    CHECK_EQ(resolved[3] != DEN_MODEL_TRACK_NONE, 1);
    CHECK_EQ(resolved[4], expected);
    /* Five hash-index probes cost a handful of reads, not a 60-record walk
     * of page fills per hash. */
    CHECK(source.reads - reads_before < 60u);
    CHECK_EQ(den_library_bridge_find_by_hash(&bridge, hashes[3]),
             resolved[3]);

    free(fx.bytes);
    index_fixture_free(&fx.legacy);
    return 0;
}

static int case_batch_hashes_match_single_lookups(void)
{
    enum { RECORDS = 4096, REQUESTS = 1024 };
    const uint64_t first_hash = 0x100001000ull;
    struct index_fixture fixture;
    uint64_t hashes[REQUESTS];
    den_model_track expected[REQUESTS];
    den_model_track out[REQUESTS];

    fresh();
    CHECK_EQ(index_fixture_build(&fixture, RECORDS, 0u, 0u), 0);
    uint32_t legacy_size = (uint32_t)fixture.size;
    source.bytes = fixture.bytes;
    source.size = fixture.size;
    for (uint32_t i = 0u; i < REQUESTS; ++i)
        hashes[i] = first_hash + ((i * 13u) & (RECORDS - 1u));
    hashes[0] = 0u;
    hashes[1] = first_hash - 1u;
    hashes[2] = first_hash + RECORDS;
    hashes[3] = first_hash + 255u;
    hashes[4] = first_hash + 256u;
    hashes[5] = hashes[3];
    hashes[6] = first_hash + RECORDS - 1u;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source, source.size), DEN_OK);
    CHECK_EQ(den_library_bridge_resolve_hashes(&bridge, hashes, REQUESTS, out), DEN_OK);
    for (uint32_t i = 0u; i < REQUESTS; ++i)
        CHECK_EQ(out[i], den_library_bridge_find_by_hash(&bridge, hashes[i]));

    /* Add the sorted hash region to the same records. The duplicate at the
     * block boundary must give the same answer as the binary single lookup. */
    fixture.size += RECORDS * DEN_INDEX_HASH_ENTRY_BYTES;
    uint8_t *bytes = realloc(fixture.bytes, fixture.size);
    CHECK(bytes != NULL);
    fixture.bytes = bytes;
    memset(bytes + legacy_size, 0, fixture.size - legacy_size);
    fx_put32(bytes + 76u, DEN_INDEX_HEADER_FLAG_DIRS);
    fx_put64(bytes + 216u, legacy_size);
    fx_put64(bytes + 224u, RECORDS * DEN_INDEX_HASH_ENTRY_BYTES);
    for (uint32_t i = 0u; i < RECORDS; ++i)
    {
        uint8_t *entry = bytes + legacy_size + i * DEN_INDEX_HASH_ENTRY_BYTES;
        fx_put64(entry, first_hash + (i == 256u ? 255u : i));
        fx_put32(entry + 8u, i);
    }
    source.bytes = bytes;
    source.size = fixture.size;
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source, source.size), DEN_OK);
    uint32_t before = source.reads;
    for (uint32_t i = 0u; i < REQUESTS; ++i)
        expected[i] = den_library_bridge_find_by_hash(&bridge, hashes[i]);
    uint32_t singles = source.reads - before;
    before = source.reads;
    CHECK_EQ(den_library_bridge_resolve_hashes(&bridge, hashes, REQUESTS, out), DEN_OK);
    uint32_t warm_batch = source.reads - before;
    CHECK(memcmp(out, expected, sizeof out) == 0);
    CHECK_EQ(expected[4], DEN_MODEL_TRACK_NONE);

    /* Directory reads can share the page cache with single lookups. Test
     * warm and cold bounds, then invalidate before injecting a media fault. */
    den_index_cache_clear(&bridge.cache);
    before = source.reads;
    CHECK_EQ(den_library_bridge_resolve_hashes(&bridge, hashes, REQUESTS, out), DEN_OK);
    uint32_t cold_batch = source.reads - before;
    CHECK(memcmp(out, expected, sizeof out) == 0);
    CHECK(warm_batch <= cold_batch);
    CHECK(cold_batch <= RECORDS / DEN_INDEX_HASH_BATCH + 4u);
    printf("hash resolution: %u single-lookup reads, %u warm and %u cold batch reads\n",
           singles, warm_batch, cold_batch);
    den_index_cache_clear(&bridge.cache);
    source.fail_at = (uint64_t)legacy_size + DEN_INDEX_PAGE_BYTES;
    CHECK_EQ(den_library_bridge_resolve_hashes(&bridge, hashes, REQUESTS, out), DEN_ERR_STATE);
    index_fixture_free(&fixture);
    return 0;
}

/* --- §4.4's .lrc caps: a long song stays whole --------------------------- */

struct lb_lrc_fixture
{
    const char *text;
    size_t size;
    size_t capacity_seen;
    uint8_t truncate_to_capacity;
    char path[516];
};

static struct lb_lrc_fixture lb_lrc;
static char lb_lrc_text[16384];
static char lb_lrc_line[160];

static int lb_test_lrc_read(void *context, const char *path, void *buffer,
                            size_t capacity, size_t *out_size)
{
    struct lb_lrc_fixture *state = (struct lb_lrc_fixture *)context;
    size_t path_len;
    size_t got;

    if ((state == NULL) || (path == NULL) || (buffer == NULL)
        || (out_size == NULL))
        return -1;
    state->capacity_seen = capacity;
    if ((state->size == 0u) || (state->size >= capacity))
    {
        if ((state->truncate_to_capacity == 0u) || (state->size == 0u))
            return -1;
    }
    got = (state->size > capacity) ? capacity : state->size;
    if (got == 0u)
        return -1;
    memcpy(buffer, state->text, got);
    *out_size = got;
    path_len = strlen(path);
    if (path_len >= sizeof state->path)
        return -1;
    memcpy(state->path, path, path_len + 1u);
    return 0;
}

static size_t lb_lrc_append(char *out, size_t capacity, size_t at,
                            uint32_t index, const char *line)
{
    int written = snprintf(out + at, capacity - at, "[%02u:%02u.000]%s\n",
                           (unsigned)(index / 60u),
                           (unsigned)(index % 60u), line);

    if ((written < 0) || ((size_t)written >= capacity - at))
        return capacity;
    return at + (size_t)written;
}

static size_t lb_build_long_song(void)
{
    size_t used = 0u;
    uint32_t i;

    for (i = 0u; i < 80u; ++i)
    {
        (void)snprintf(lb_lrc_line, sizeof lb_lrc_line,
                       "Verse %02u keeps the whole line through the device",
                       (unsigned)i);
        used = lb_lrc_append(lb_lrc_text, sizeof lb_lrc_text, used, i,
                             lb_lrc_line);
    }
    return used;
}

static int case_lyrics_long_song_and_caps(void)
{
    struct index_fixture fixture;
    den_model_track track = DEN_MODEL_TRACK_NONE;
    size_t used;
    uint32_t i;

    CHECK_EQ(DEN_LIBRARY_LYRIC_LINES_MAX, 96u);
    CHECK_EQ(DEN_LIBRARY_LYRIC_LINE_BYTES, 96u);
    CHECK_EQ(DEN_LIBRARY_LRC_SCRATCH_BYTES, 8192u);
    CHECK_EQ(sizeof bridge.lrc_scratch, DEN_LIBRARY_LRC_SCRATCH_BYTES);

    fresh();
    used = lb_build_long_song();
    CHECK(used < sizeof lb_lrc_text);
    CHECK(used > 2048u);
    CHECK_EQ(den_library_bridge_parse_lrc(&bridge, lb_lrc_text, used),
             DEN_OK);
    CHECK_EQ(bridge.lyric_count, 80u);
    CHECK_EQ(bridge.lyric_times_ms[0], 0u);
    CHECK_EQ(bridge.lyric_times_ms[79], 79000u);
    CHECK_STR(bridge.lyric_lines[0],
              "Verse 00 keeps the whole line through the device");
    CHECK_STR(bridge.lyric_lines[79],
              "Verse 79 keeps the whole line through the device");
    CHECK(bridge.lyric_ptrs[79] == bridge.lyric_lines[79]);

    /* A 90-byte line survives the new 96-byte cap; a 120-byte line is cut to
     * the 95 usable bytes the buffer holds. */
    memset(lb_lrc_line, 'b', 120u);
    lb_lrc_line[120u] = '\0';
    used = lb_lrc_append(lb_lrc_text, sizeof lb_lrc_text, 0u, 1u,
                         lb_lrc_line);
    memset(lb_lrc_line, 'a', 90u);
    lb_lrc_line[90u] = '\0';
    used = lb_lrc_append(lb_lrc_text, sizeof lb_lrc_text, used, 2u,
                         lb_lrc_line);
    CHECK_EQ(den_library_bridge_parse_lrc(&bridge, lb_lrc_text, used),
             DEN_OK);
    CHECK_EQ(bridge.lyric_count, 2u);
    CHECK_EQ((uint32_t)strlen(bridge.lyric_lines[0]),
             DEN_LIBRARY_LYRIC_LINE_BYTES - 1u);
    CHECK_EQ((uint32_t)strlen(bridge.lyric_lines[1]), 90u);

    /* The 97th line past the cap is dropped, not overwritten. */
    used = 0u;
    for (i = 0u; i < DEN_LIBRARY_LYRIC_LINES_MAX + 8u; ++i)
    {
        (void)snprintf(lb_lrc_line, sizeof lb_lrc_line, "Line %u",
                       (unsigned)i);
        used = lb_lrc_append(lb_lrc_text, sizeof lb_lrc_text, used, i,
                             lb_lrc_line);
    }
    CHECK_EQ(den_library_bridge_parse_lrc(&bridge, lb_lrc_text, used),
             DEN_OK);
    CHECK_EQ(bridge.lyric_count, DEN_LIBRARY_LYRIC_LINES_MAX);
    CHECK_EQ(bridge.lyric_times_ms[DEN_LIBRARY_LYRIC_LINES_MAX - 1u],
             95000u);
    CHECK_STR(bridge.lyric_lines[DEN_LIBRARY_LYRIC_LINES_MAX - 1u],
              "Line 95");

    /* The reader path hands the parser the whole 8192-byte scratch, so a
     * >2 KiB sidecar arrives intact and opens every line. */
    used = lb_build_long_song();
    if (open_fixture(&fixture) != 0)
        return 1;
    memset(&lb_lrc, 0, sizeof lb_lrc);
    lb_lrc.text = lb_lrc_text;
    lb_lrc.size = used;
    den_library_bridge_set_lrc_reader(&bridge, lb_test_lrc_read, &lb_lrc);
    track = order_track(0u);
    CHECK(track != DEN_MODEL_TRACK_NONE);
    CHECK_EQ(den_library_bridge_load_lrc(&bridge, track), DEN_OK);
    CHECK_EQ(lb_lrc.capacity_seen, DEN_LIBRARY_LRC_SCRATCH_BYTES);
    CHECK_EQ(bridge.lyric_count, 80u);
    CHECK_STR(bridge.lyric_lines[79],
              "Verse 79 keeps the whole line through the device");
    CHECK(strlen(lb_lrc.path) >= 4u);
    CHECK(strcmp(lb_lrc.path + strlen(lb_lrc.path) - 4u, ".lrc") == 0);

    /* A sidecar larger than the 8192-byte scratch is truncated at the
     * boundary (the HFS reader path caps its read to sizeof lrc_scratch).
     * Ninety 90-byte lines are 9,180 bytes: exactly 80 full lines and 32
     * bytes of line 81 fit, so the partial last line is parsed and every
     * line past the boundary is absent without overrunning the scratch. */
    used = 0u;
    for (i = 0u; i < 90u; ++i)
    {
        int w = snprintf(lb_lrc_line, sizeof lb_lrc_line, "Line %03u ",
                         (unsigned)i);
        size_t k;

        CHECK(w > 0);
        for (k = (size_t)w; k < 90u; ++k)
            lb_lrc_line[k] = 'x';
        lb_lrc_line[90] = '\0';
        used = lb_lrc_append(lb_lrc_text, sizeof lb_lrc_text, used, i,
                             lb_lrc_line);
    }
    CHECK_EQ(used, 90u * 102u);
    CHECK(used > DEN_LIBRARY_LRC_SCRATCH_BYTES);
    CHECK(used < sizeof lb_lrc_text);
    memset(&lb_lrc, 0, sizeof lb_lrc);
    lb_lrc.text = lb_lrc_text;
    lb_lrc.size = used;
    lb_lrc.truncate_to_capacity = 1u;
    den_library_bridge_set_lrc_reader(&bridge, lb_test_lrc_read, &lb_lrc);
    CHECK_EQ(den_library_bridge_load_lrc(&bridge, track), DEN_OK);
    CHECK_EQ(lb_lrc.capacity_seen, DEN_LIBRARY_LRC_SCRATCH_BYTES);
    CHECK_EQ(bridge.lyric_count, 81u);
    CHECK_EQ((uint32_t)strlen(bridge.lyric_lines[0]), 90u);
    CHECK_EQ((uint32_t)strlen(bridge.lyric_lines[79]), 90u);
    CHECK_EQ((uint32_t)strlen(bridge.lyric_lines[80]), 21u);
    CHECK(strncmp(bridge.lyric_lines[79], "Line 079 ", 9u) == 0);
    CHECK_EQ(bridge.lyric_lines[79][89], 'x');
    CHECK(strncmp(bridge.lyric_lines[80], "Line 080 ", 9u) == 0);
    CHECK_EQ(bridge.lyric_lines[80][20], 'x');

    /* An exact boundary-sized file (8192 bytes) parses the same prefix. */
    lb_lrc.size = DEN_LIBRARY_LRC_SCRATCH_BYTES;
    CHECK_EQ(den_library_bridge_load_lrc(&bridge, track), DEN_OK);
    CHECK_EQ(lb_lrc.capacity_seen, DEN_LIBRARY_LRC_SCRATCH_BYTES);
    CHECK_EQ(bridge.lyric_count, 81u);
    CHECK_EQ((uint32_t)strlen(bridge.lyric_lines[80]), 21u);

    index_fixture_free(&fixture);
    return 0;
}

static int case_lyrics_sidecar_uses_whole_indexed_path(void)
{
    struct index_fixture fixture;
    struct den_index index;
    den_model_track hidden;
    den_model_track long_name;
    char path[512];

    fresh();
    CHECK_EQ(index_fixture_build(&fixture, 2u, 0u, 0u), 0);
    source.bytes = fixture.bytes;
    source.size = fixture.size;
    CHECK_EQ(den_index_open(&index, fixture_read, &source, source.size), DEN_INDEX_OK);
    uint8_t *text_end = fixture.bytes + index.header.text_offset + index.header.text_bytes;
    uint8_t *records = fixture.bytes + index.header.records_offset;
    static const char hidden_path[] = "/Music/.song";
    memset(path, 'x', sizeof path - 1u);
    memcpy(path, "/Music/", 7u);
    path[sizeof path - 1u] = '\0';
    fx_put32(records + 8u, (uint32_t)index.header.text_bytes);
    fx_put32(records + DEN_INDEX_RECORD_BYTES + 8u,
             (uint32_t)index.header.text_bytes + (uint32_t)sizeof hidden_path);
    memcpy(text_end, hidden_path, sizeof hidden_path);
    memcpy(text_end + sizeof hidden_path, path, sizeof path);
    fx_put64(fixture.bytes + 88u, index.header.text_bytes + sizeof hidden_path + sizeof path);
    CHECK_EQ(den_library_bridge_open_index(&bridge, fixture_read, &source, source.size), DEN_OK);
    CHECK_EQ(den_model_library_reference(&bridge.library, 0u, &hidden), DEN_MODEL_LIBRARY_OK);
    CHECK_EQ(den_model_library_reference(&bridge.library, 1u, &long_name), DEN_MODEL_LIBRARY_OK);
    lb_lrc.text = "[00:00.01]Line";
    lb_lrc.size = strlen(lb_lrc.text);
    den_library_bridge_set_lrc_reader(&bridge, lb_test_lrc_read, &lb_lrc);
    CHECK_EQ(den_library_bridge_load_lrc(&bridge, hidden), DEN_OK);
    CHECK_STR(lb_lrc.path, "/Music/.song.lrc");
    CHECK_EQ(den_library_bridge_load_lrc(&bridge, long_name), DEN_OK);
    CHECK_EQ(strlen(lb_lrc.path), sizeof path - 1u + 4u);
    CHECK_EQ(memcmp(lb_lrc.path, path, sizeof path - 1u), 0);
    CHECK_STR(lb_lrc.path + sizeof path - 1u, ".lrc");

    index_fixture_free(&fixture);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "lyric paths preserve the complete name and leading dots",
          case_lyrics_sidecar_uses_whole_indexed_path },
        { "the index fills the album and artist lists",
          case_open_populates_the_lists },
        { "Album Info loads the selected album", case_album_drill_down },
        { "Artist Detail loads and joins the album order",
          case_artist_drill_down_and_album_join },
        { "a refused index leaves the bridge closed",
          case_refusals_leave_the_bridge_closed },
        { "an m3u is a playlist and its rows are tracks",
          case_playlist_m3u_parses_and_opens },
        { "the playlist cap refuses, it does not overwrite",
          case_playlist_cap_and_refusals },
        { "podcasts and audiobooks group by album",
          case_spoken_grouping_and_details },
        { "interleaved spoken groups keep their own refs",
          case_spoken_interleaved_groups_keep_their_own_refs },
        { "Sonic DNA validates hash, CRC and size", case_profile },
        { "covers are named by the content hash",
          case_covers_are_named_by_the_hash },
        { "empty details and cover LRU eviction stay safe",
          case_regressions_empty_lru_and_long_book },
        { "5,000 tracks stay whole past a 16-bit count",
          case_five_thousand_tracks_stay_whole },
        { "large library discovers spoken prefixes with bounded reads",
          case_large_library_spoken_and_bounded_reads },
        { "an over-long path does not invent a search direction",
          case_overlong_path_does_not_invent_search_direction },
        { "spoken totals do not wrap at 32 bits",
          case_spoken_totals_do_not_wrap_at_32_bits },
        { "two-segment ORDER_PATH M3U lookup and batch hash resolution",
          case_two_segment_m3u_and_resolve_hashes },
        { "display text truncates where the strict path refuses",
          case_display_text_truncates },
        { "a dirty journal is refused with E-08", case_dirty_journal_is_refused_e08 },
        { "disk playlist windows reuse resolved rows and skip missing files",
          case_disk_playlist_window_reuses_resolved_rows },
        { "a stale episode stays unplayed despite a hash-0 resume",
          case_stale_podcast_episode_stays_unplayed },
        { "album 199 of 200 opens behind the window",
          case_many_albums_window_and_drill },
        { "albums visible page stays in the window",
          case_albums_visible_page_stays_in_window },
        { "artists visible page stays in the window",
          case_artists_visible_page_stays_in_window },
        { "a 500-track album scrolls and copies to track 499",
          case_big_album_500_tracks },
        { "artist 249 of 250 joins its album exactly",
          case_many_artists_window_and_join },
        { "an artist with 150 albums opens row 149 exactly",
          case_artist_with_150_albums },
        { "a 500-track playlist past 16 KiB, and 41 playlists",
          case_big_playlist_and_many_playlists },
        { "40 shows and books, one with 200 episodes",
          case_many_spoken_groups_and_episodes },
        { "duration sampling reaches long-path tracks at the library tail",
          case_duration_samples_the_library_tail },
        { "1,024 batch hashes match single lookup in both formats",
          case_batch_hashes_match_single_lookups },
        { "v1.1 hash resolution through the hash index",
          case_v11_hash_resolution },
        { "a long song keeps every lyric line within the device caps",
          case_lyrics_long_song_and_caps }
    };

    if (tsm_init() != 0)
        return 1;
    return den_test_run("library_bridge", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
