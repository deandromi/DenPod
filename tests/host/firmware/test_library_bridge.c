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
#include <string.h>

#include "den_library_bridge.h"
#include "den_test.h"
#include "index_fixture.h"

struct fixture_source
{
    const uint8_t *bytes;
    uint64_t size;
    uint32_t reads;
};

static den_app app;
static den_library_bridge bridge;
static struct fixture_source source;

static int fixture_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    struct fixture_source *s = (struct fixture_source *)context;

    if ((offset > s->size) || ((uint64_t)length > s->size - offset))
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
    den_library_bridge_init(&bridge, &app);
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
    /* §12.13's eight slots: 32 KiB of pages, and the count is the header's. */
    CHECK_EQ(sizeof bridge.cache_pages, DEN_LIBRARY_CACHE_BYTES);
    CHECK_EQ(DEN_LIBRARY_CACHE_BYTES, 32768u);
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

int main(void)
{
    static const struct den_test_case cases[] = {
        { "the index fills the album and artist lists",
          case_open_populates_the_lists },
        { "Album Info loads the selected album", case_album_drill_down },
        { "Artist Detail loads and joins the album order",
          case_artist_drill_down_and_album_join },
        { "a refused index leaves the bridge closed",
          case_refusals_leave_the_bridge_closed }
    };

    return den_test_run("library_bridge", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
