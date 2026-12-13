/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_spoken.c — §4.3's four "play from here" paths.
 *
 * The library is the index fixture; the queue is the model's; the playback
 * bridge is the device's. What is proved is that the row a person chose becomes
 * row 0 whatever screen they chose it on, that the rest of that screen's list
 * is the queue, and that a podcast or audiobook run is marked as spoken audio
 * so §6.8's resume record is written for it and an album is not. The file
 * behind the track is absent on the host, so the decoder stops where a device
 * would start — that boundary is §11.2's, tested in test_audio_output.c.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "den_library_bridge.h"
#include "den_model_library.h"
#include "den_model_queue.h"
#include "den_playback_bridge.h"
#include "den_prefs.h"
#include "den_test.h"
#include "index_fixture.h"
#include "state_media.h"

static den_app app;
static den_library_bridge library;
static den_playback_bridge playback;
static den_prefs store;

struct fixture_source
{
    const uint8_t *bytes;
    uint64_t size;
};

static struct fixture_source source;

static int fixture_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    struct fixture_source *s = (struct fixture_source *)context;

    if ((offset > s->size) || ((uint64_t)length > s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    return 0;
}

static den_model_track order_track(uint32_t position)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;

    (void)den_model_library_order_track(&library.library,
                                        DEN_MODEL_LIBRARY_ORDER_PATH, position,
                                        &track);
    return track;
}

static int open_fixture(struct index_fixture *fixture)
{
    struct den_state_media handle = tsm_handle();

    memset(&app, 0, sizeof app);
    memset(&library, 0, sizeof library);
    memset(&playback, 0, sizeof playback);
    memset(&source, 0, sizeof source);

    if (tsm_init() != 0)
        return 1;
    if (tsm_format() != 0)
        return 1;
    CHECK_EQ(den_prefs_open_media(&store, &handle), DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store), DEN_OK);

    den_library_bridge_init(&library, &app);
    den_playback_bridge_init(&playback, &app);
    den_playback_bridge_bind_library(&playback, &library);

    if (index_fixture_build(fixture, 60u, 0u, 0u) != 0)
        return 1;
    source.bytes = fixture->bytes;
    source.size = (uint64_t)fixture->size;
    return den_library_bridge_open_index(&library, fixture_read, &source,
                                         source.size) == DEN_OK ? 0 : 1;
}

static int add_spoken(den_model_track track, uint64_t hash, const char *path,
                      const char *album)
{
    den_library_spoken_source row;

    row.track = track;
    row.content_hash = hash;
    row.path = path;
    row.album = album;
    return (den_library_bridge_add_spoken(&library, &row) == DEN_OK) ? 0 : 1;
}

static int case_an_album_stays_music(void)
{
    struct index_fixture fixture;
    den_model_track playing = DEN_MODEL_TRACK_NONE;

    if (open_fixture(&fixture) != 0)
        return 1;
    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    app.albums.selected = 1u;
    CHECK_EQ(den_library_bridge_service(&library), 1);
    den_playback_bridge_select(&playback, 2u);
    CHECK_EQ(playback.current_spoken, 0u);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, library.album_refs[2]);

    index_fixture_free(&fixture);
    return 0;
}

static int case_a_playlist_plays_from_the_chosen_row(void)
{
    struct index_fixture fixture;
    den_model_track playing = DEN_MODEL_TRACK_NONE;
    char data[512];
    char path[128];
    uint32_t at = 0u;
    uint32_t i;

    if (open_fixture(&fixture) != 0)
        return 1;

    for (i = 0u; i < 4u; ++i)
    {
        index_fixture_path(i, path, sizeof path);
        at += (uint32_t)snprintf(&data[at], sizeof data - at, "%s\n", path);
    }
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&library, "Run", data, at),
             DEN_OK);
    app.ui_router.active = DEN_UI_SCREEN_PLAYLIST_DETAIL;
    app.playlists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&library), 1);

    den_playback_bridge_select_playlist(&playback, 2u);
    CHECK_EQ(playback.current_spoken, 0u);
    CHECK_EQ(playback.playing_number, 3u);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, order_track(2u));
    /* The rows above the chosen one are skipped, and what follows is the
     * queue: three rows remain (the chosen one and the two after it). */
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);

    /* A row past the list is a no-op, not a partial run. */
    den_playback_bridge_select_playlist(&playback, 99u);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, order_track(2u));

    index_fixture_free(&fixture);
    return 0;
}

static int case_a_podcast_is_spoken_and_carries_its_run(void)
{
    struct index_fixture fixture;
    den_model_track playing = DEN_MODEL_TRACK_NONE;
    uint32_t i;

    if (open_fixture(&fixture) != 0)
        return 1;

    for (i = 0u; i < 3u; ++i)
    {
        if (add_spoken(order_track(i), 0xA000000000000000ull + i,
                       "Podcasts/Show/run.mp3", "Show") != 0)
            return 1;
    }
    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK_EQ(app.podcast_detail.episode_count, 3u);

    den_playback_bridge_select_podcast(&playback, 1u);
    CHECK_EQ(playback.current_spoken, 1u);
    CHECK_EQ(playback.playing_number, 2u);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, order_track(1u));
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);

    index_fixture_free(&fixture);
    return 0;
}

static int case_an_audiobook_is_spoken_and_remembers_progress(void)
{
    struct index_fixture fixture;
    struct den_model_library_track_info info;
    uint32_t elapsed = 0u;
    uint32_t i;

    if (open_fixture(&fixture) != 0)
        return 1;

    for (i = 0u; i < 2u; ++i)
    {
        if (add_spoken(order_track(i), 0xB000000000000000ull + i,
                       "Audiobooks/Book/ch.mp3", "Book") != 0)
            return 1;
    }
    CHECK_EQ(den_library_bridge_track_info(&library, order_track(0u), &info),
             0);
    /* Halfway through the first chapter: the tile's progress is a bar and the
     * chapter is no longer unplayed. */
    CHECK_EQ(den_prefs_save_resume(&store, info.content_hash,
                                   info.duration_ms / 2u),
             DEN_OK);

    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOKS;
    app.audiobooks.first_row = 0u;
    (void)den_library_bridge_service(&library);
    CHECK_EQ(app.audiobooks.count, 1u);
    CHECK(app.audiobooks.items[0].progress_255 > 0u);

    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOK_DETAIL;
    app.audiobooks.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK_EQ(app.audiobook_detail.chapter_count, 2u);
    CHECK(app.audiobook_detail.meta.progress_255 > 0u);

    den_playback_bridge_select_audiobook(&playback, 0u);
    CHECK_EQ(playback.current_spoken, 1u);
    CHECK(den_playback_bridge_elapsed(&playback) == 0u); /* stopped: no file */

    /* The record is still there for the next start, and the second chapter was
     * never written: an absent record is an unplayed chapter, not a refusal. */
    CHECK_EQ(den_prefs_load_resume(&store, info.content_hash, &elapsed), DEN_OK);
    CHECK_EQ(elapsed, info.duration_ms / 2u);

    index_fixture_free(&fixture);
    return 0;
}

static int case_a_podcast_marks_unplayed(void)
{
    struct index_fixture fixture;
    struct den_model_library_track_info info;

    if (open_fixture(&fixture) != 0)
        return 1;
    if (add_spoken(order_track(0u), 0xC000000000000000ull,
                   "Podcasts/Show/a.mp3", "Show") != 0)
        return 1;
    if (add_spoken(order_track(1u), 0xC000000000000001ull,
                   "Podcasts/Show/b.mp3", "Show") != 0)
        return 1;

    CHECK_EQ(den_library_bridge_track_info(&library, order_track(1u), &info),
             0);
    CHECK_EQ(den_prefs_save_resume(&store, info.content_hash, 1000u), DEN_OK);

    app.ui_router.active = DEN_UI_SCREEN_PODCASTS;
    app.podcasts.first_row = 0u;
    (void)den_library_bridge_service(&library);
    /* One of two episodes has a position, so the show keeps its dot. */
    CHECK_EQ(app.podcasts.items[0].has_unplayed, 1u);
    CHECK_STR(app.podcasts.items[0].meta, "2 episodes");

    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK_EQ(app.podcast_detail.episodes[0].unplayed, 1u);
    CHECK_EQ(app.podcast_detail.episodes[1].unplayed, 0u);

    index_fixture_free(&fixture);
    return 0;
}

static int case_no_library_is_a_no_op(void)
{
    memset(&app, 0, sizeof app);
    memset(&library, 0, sizeof library);
    memset(&playback, 0, sizeof playback);
    den_library_bridge_init(&library, &app);
    den_playback_bridge_init(&playback, &app);

    den_playback_bridge_select_playlist(&playback, 0u);
    den_playback_bridge_select_podcast(&playback, 0u);
    den_playback_bridge_select_audiobook(&playback, 0u);
    den_playback_bridge_select(&playback, 0u);
    CHECK_EQ(playback.started, 0u);
    CHECK_EQ(den_model_queue_count(&playback.queue), 0u);
    return 0;
}

static int case_long_spoken_titles_group_together(void)
{
    static const char show_a[] =
        "The Extremely Long Spoken Podcast Show Title Exceeding Forty-Eight Bytes Part A";
    static const char show_b[] =
        "The Extremely Long Spoken Podcast Show Title Exceeding Forty-Eight Bytes Part B";
    static const char book_a[] =
        "An Unabridged Classic Audiobook Title That Runs Well Past Forty-Eight Bytes In Length";
    struct index_fixture fixture;

    if (open_fixture(&fixture) != 0)
        return 1;

    /* Reset fixture albums/tracks and group directly through add_spoken(). */
    library.podcast_count = 0u;
    library.audiobook_count = 0u;

    if (add_spoken(order_track(0u), 0xD000000000000000ull,
                   "Podcasts/LongA/e1.mp3", show_a)
        != 0)
        return 1;
    if (add_spoken(order_track(1u), 0xD000000000000001ull,
                   "Podcasts/LongA/e2.mp3", show_a)
        != 0)
        return 1;
    if (add_spoken(order_track(2u), 0xD000000000000002ull,
                   "Podcasts/LongB/e1.mp3", show_b)
        != 0)
        return 1;

    CHECK_EQ(library.podcast_count, 2u);
    CHECK_EQ(library.podcast_groups[0].total, 2u);
    CHECK_EQ(library.podcast_groups[0].count, 2u);
    CHECK_EQ(library.podcast_groups[1].total, 1u);
    CHECK_EQ(library.podcast_groups[1].count, 1u);

    if (add_spoken(order_track(3u), 0xD000000000000003ull,
                   "Audiobooks/LongBook/ch01.m4b", book_a)
        != 0)
        return 1;
    if (add_spoken(order_track(4u), 0xD000000000000004ull,
                   "Audiobooks/LongBook/ch02.m4b", book_a)
        != 0)
        return 1;

    CHECK_EQ(library.audiobook_count, 1u);
    CHECK_EQ(library.audiobook_groups[0].total, 2u);
    CHECK_EQ(library.audiobook_groups[0].count, 2u);

    index_fixture_free(&fixture);
    return 0;
}

/* Wave 3A: runs far past the old 64-episode wall stay spoken, windowed, and
 * playable from their last row. */
static int case_a_long_spoken_run_stays_spoken(void)
{
    struct index_fixture fixture;
    den_model_track playing = DEN_MODEL_TRACK_NONE;
    uint32_t k;

    if (open_fixture(&fixture) != 0)
        return 1;

    for (k = 0u; k < 200u; ++k)
    {
        if (add_spoken(order_track(k % 60u), 0xA100000000000000ull + k,
                       "Podcasts/Long/e.mp3", "Long Show")
            != 0)
            return 1;
    }
    for (k = 0u; k < 100u; ++k)
    {
        if (add_spoken(order_track(k % 60u), 0xB100000000000000ull + k,
                       "Audiobooks/LongBook/c.m4b", "Long Book")
            != 0)
            return 1;
    }
    CHECK_EQ(library.podcast_groups[0].total, 200u);
    CHECK_EQ(library.podcast_groups[0].count, 200u);
    CHECK_EQ(library.audiobook_groups[0].total, 100u);
    CHECK_EQ(library.audiobook_groups[0].count, 100u);

    app.ui_router.active = DEN_UI_SCREEN_PODCAST_DETAIL;
    app.podcasts.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK_EQ(app.podcast_detail.episode_count, 200u);
    CHECK_EQ(den_library_bridge_podcast_track_count(&library), 200u);

    den_ui_podcast_detail_select(&app.podcast_detail, 199u);
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK(app.podcast_detail.episodes_base <= 199u);
    CHECK(199u < app.podcast_detail.episodes_base
                     + app.podcast_detail.episodes_window);
    CHECK_STR(app.podcast_detail
                  .episodes[199u - app.podcast_detail.episodes_base]
                  .title,
              "Track 00019");

    den_playback_bridge_select_podcast(&playback, 199u);
    CHECK_EQ(playback.current_spoken, 1u);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, order_track(19u));

    app.ui_router.active = DEN_UI_SCREEN_AUDIOBOOK_DETAIL;
    app.audiobooks.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK_EQ(app.audiobook_detail.chapter_count, 100u);
    CHECK_EQ(den_library_bridge_audiobook_track_count(&library), 100u);

    den_ui_audiobook_detail_select(&app.audiobook_detail, 99u);
    CHECK_EQ(den_library_bridge_service(&library), 1);
    CHECK(app.audiobook_detail.chapters_base <= 99u);
    CHECK(99u < app.audiobook_detail.chapters_base
                  + app.audiobook_detail.chapters_window);
    CHECK_STR(app.audiobook_detail
                  .chapters[99u - app.audiobook_detail.chapters_base]
                  .title,
              "Track 00039");

    den_playback_bridge_select_audiobook(&playback, 99u);
    CHECK_EQ(playback.current_spoken, 1u);
    CHECK_EQ(den_model_queue_playing(&playback.queue, &playing), 1);
    CHECK_EQ(playing, order_track(39u));

    index_fixture_free(&fixture);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "an album is music, not spoken audio", case_an_album_stays_music },
        { "a playlist plays from the chosen row",
          case_a_playlist_plays_from_the_chosen_row },
        { "a podcast is spoken and carries its run",
          case_a_podcast_is_spoken_and_carries_its_run },
        { "an audiobook is spoken and its progress is a bar",
          case_an_audiobook_is_spoken_and_remembers_progress },
        { "an episode with no record is unplayed",
          case_a_podcast_marks_unplayed },
        { "no library is a no-op", case_no_library_is_a_no_op },
        { "long spoken titles group by full album key",
          case_long_spoken_titles_group_together },
        { "a 200-episode run stays spoken to its last row",
          case_a_long_spoken_run_stays_spoken }
    };

    return den_test_run("spoken", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
