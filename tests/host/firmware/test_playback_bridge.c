/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_playback_bridge.c — the composed audio path, from a file to the ring.
 *
 * The file is a WAV this suite writes byte by byte, because WAV's PCM is its own
 * oracle: the samples the decoder produces are the samples the header declared.
 * The equaliser is driven through the UI's curve, and the model's clock is read
 * back, so the case covers the three joins the bridge owns. There is no DAC in
 * this image yet, so what is proved is the path to the ring, not a sound (§14.5
 * — tested, not run; den_gaps.c names hardware output).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fake_time.h"
#include "den_library_bridge.h"
#include "den_playback_bridge.h"
#include "den_prefs.h"
#include "den_test.h"
#include "index_fixture.h"
#include "state_media.h"

#define TEST_FRAMES 3000u
#define TEST_DATA_BYTES (TEST_FRAMES * 4u)

struct wav_source
{
    uint8_t bytes[44u + TEST_DATA_BYTES];
    uint32_t size;
    uint32_t reads;
};

struct index_source
{
    const uint8_t *bytes;
    uint64_t size;
};

static den_app app;
static den_playback_bridge bridge;
static den_library_bridge lib;
static struct wav_source source;
static struct wav_source corrupt[3];
static struct index_source idx_source;
static den_prefs prefs;
static int s_toggle_source_fail;

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void source_build(void)
{
    uint32_t i;

    memset(&source, 0, sizeof source);
    memcpy(source.bytes, "RIFF", 4u);
    put32(&source.bytes[4], 36u + TEST_DATA_BYTES);
    memcpy(&source.bytes[8], "WAVE", 4u);
    memcpy(&source.bytes[12], "fmt ", 4u);
    put32(&source.bytes[16], 16u);
    put16(&source.bytes[20], 1u);      /* PCM */
    put16(&source.bytes[22], 2u);      /* stereo */
    put32(&source.bytes[24], 44100u);  /* rate */
    put32(&source.bytes[28], 176400u); /* byte rate */
    put16(&source.bytes[32], 4u);      /* block align */
    put16(&source.bytes[34], 16u);     /* bits per sample */
    memcpy(&source.bytes[36], "data", 4u);
    put32(&source.bytes[40], TEST_DATA_BYTES);

    for (i = 0u; i < TEST_FRAMES; ++i)
    {
        put16(&source.bytes[44u + i * 4u], (uint16_t)(i & 0x7FFFu));
        put16(&source.bytes[46u + i * 4u], (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    source.size = (uint32_t)sizeof source.bytes;
}

static int wav_read(void *context, uint64_t offset, void *buffer, size_t length)
{
    struct wav_source *s = (struct wav_source *)context;

    if ((offset > (uint64_t)s->size)
        || ((uint64_t)length > (uint64_t)s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    ++s->reads;
    return 0;
}

static void fresh(void)
{
    memset(&app, 0, sizeof app);
    memset(&bridge, 0, sizeof bridge);
    source_build();
    den_playback_bridge_init(&bridge, &app);
}

/* A formatted state partition and the bridge bound to it, which is what a
 * device with a partition and a library has. */
static int open_store(void)
{
    struct den_state_media handle = tsm_handle();

    if (tsm_format() != 0)
        return 1;
    if (den_prefs_open_media(&prefs, &handle) != DEN_OK)
        return 1;
    app.prefs = &prefs;
    return 0;
}

static uint32_t scrobble_count(void)
{
    den_prefs_scrobble_record out[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint32_t count = 0u;

    if (den_prefs_load_scrobbles(&prefs, out,
                                 DEN_PREFS_SCROBBLE_RING_SLOTS, &count)
        != DEN_OK)
        return 0xFFFFFFFFu;
    return count;
}

static int case_wav_decodes_through_the_ring(void)
{
    uint32_t passes = 0u;
    uint32_t peak_elapsed = 0u;

    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.running, 1u);

    while ((bridge.running != 0u) && (passes < 20000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }

    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK(bridge.sample_rate == 44100u);
    CHECK(strcmp(bridge.now_format, "WAV  16-bit  44.1 kHz") == 0);
    /* Every 3,000 frames crossed the ring: 12,000 bytes and 0.068 s of model
     * time, so a zero clock or a stalled ring is a failure here. The model's
     * clock is stopped when the run empties, so the peak is the evidence. */
    CHECK(peak_elapsed > 0u);
    CHECK(source.reads != 0u);
    CHECK_EQ(bridge.running, 0u);
    return 0;
}

static int case_pause_and_resume_follow_the_ui(void)
{
    uint32_t i;

    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    /* The UI's play/pause bit is the only owner of "is it playing"; the bridge
     * mirrors it. */
    app.ui_router.now_playing.playing = 1u;
    for (i = 0u; i < 3u; ++i)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);

    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(bridge.ui_playing, 0u);

    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(bridge.ui_playing, 1u);
    return 0;
}

static int case_equaliser_follows_the_ui_curve(void)
{
    uint32_t i;
    uint32_t multiplies;

    fresh();
    app.ui_router.now_playing.playing = 1u;
    app.ui_router.equalizer.levels_db[2] = 6; /* +6 dB on the middle band */
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    for (i = 0u; i < 40u; ++i)
        den_playback_bridge_service(&bridge);

    multiplies = den_audio_eq_multiplies(&bridge.eq);
    CHECK(multiplies > 0u);
    CHECK_EQ(den_audio_eq_is_bypassed(&bridge.eq), 0);

    /* Back to a flat curve: the stage is bypassed and stops multiplying. */
    app.ui_router.equalizer.levels_db[2] = 0;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_audio_eq_is_bypassed(&bridge.eq), 1);
    return 0;
}

static int case_refusals(void)
{
    fresh();
    CHECK_EQ(den_playback_bridge_play(NULL, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_UNKNOWN,
                                      wav_read, &source, source.size),
             DEN_ERR_UNSUPPORTED);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, NULL,
                                      &source, source.size),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, 0u),
             DEN_ERR_ARGUMENT);

    /* A select with no library is a no-op, not a crash or a partial run. */
    den_playback_bridge_select(&bridge, 0u);
    CHECK_EQ(bridge.started, 0u);
    den_playback_bridge_next(&bridge);
    den_playback_bridge_prev(&bridge);
    return 0;
}

/* §9.5's scrobble: a music track of at least 30 s appends one record when half
 * of it has reached the ring, and never a second one, whatever pause and resume
 * do afterwards. */
static int case_live_waveform(void)
{
    den_ui_now_playing *np = &app.ui_router.now_playing;
    unsigned complete, pass;
    for (complete = 0u; complete <= 1u; complete++)
    {
        fresh();
        CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                          &source, source.size), DEN_OK);
        bridge.duration_ms = 240000u;
        np->progress_style = DEN_UI_NP_WAVEFORM;
        np->waveform_complete = (uint8_t)complete;
        np->waveform[0] = 1u;
        for (pass = 0; pass < 100u; pass++)
            den_playback_bridge_service(&bridge);
        if (complete)
            CHECK_EQ(np->waveform[0], 1u);
        else
            CHECK(np->waveform[0] > 1u);
        CHECK_EQ(np->waveform[73], 0u);
    }
    return 0;
}

static int case_scrobble_logs_once_past_half(void)
{
    den_prefs_scrobble_record out[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint32_t count = 0u;
    uint32_t logged_ms;
    uint32_t passes;

    fresh();
    if (open_store() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    /* Four minutes long, 119.99 s heard: the first chunk that reaches the ring
     * crosses half. Without a library this suite sets the hash and duration
     * that pb_set_metadata would have set. */
    bridge.current_hash = 0x123456789ABCDEF0ull;
    bridge.duration_ms = 240000u;
    bridge.scrobble_played_ms = 119990u;

    for (passes = 0u; (passes < 2000u) && (bridge.scrobble_logged == 0u);
         ++passes)
    {
        den_playback_bridge_service(&bridge);
    }
    CHECK_EQ(bridge.scrobble_logged, 1u);
    CHECK(bridge.scrobble_played_ms >= 120000u);
    CHECK(bridge.scrobble_played_ms < 240000u);
    logged_ms = bridge.scrobble_played_ms;

    /* Pause and resume do not append a second record, and neither does the
     * rest of the track. */
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.scrobble_logged, 1u);

    for (passes = 0u; (passes < 20000u) && (bridge.running != 0u); ++passes)
    {
        den_playback_bridge_service(&bridge);
    }
    CHECK(passes < 20000u);

    CHECK_EQ(den_prefs_load_scrobbles(&prefs, out,
                                      DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(out[0].content_hash, 0x123456789ABCDEF0ull);
    CHECK_EQ(out[0].played_ms, logged_ms);
    CHECK_EQ(out[0].duration_ms, 240000u);
    CHECK_EQ(out[0].sequence, 1u);
    CHECK_EQ(out[0].flags, 0u);
    return 0;
}

static int case_spoken_tracks_are_not_scrobbled(void)
{
    uint32_t peak = 0u;
    uint32_t passes;

    fresh();
    if (open_store() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    bridge.current_hash = 0x2222333344445555ull;
    bridge.duration_ms = 240000u;
    bridge.current_spoken = 1u;
    bridge.scrobble_played_ms = 239000u;

    for (passes = 0u; (passes < 20000u) && (bridge.running != 0u); ++passes)
    {
        den_playback_bridge_service(&bridge);
        if (bridge.scrobble_played_ms > peak)
            peak = bridge.scrobble_played_ms;
    }
    CHECK(passes < 20000u);
    /* The counter moved, so the hook ran; a podcast resumes instead (§6.8). */
    CHECK(peak > 239000u);
    CHECK_EQ(bridge.scrobble_logged, 0u);
    CHECK_EQ(scrobble_count(), 0u);
    return 0;
}

static int case_short_tracks_are_not_scrobbled(void)
{
    uint32_t passes;

    fresh();
    if (open_store() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    bridge.current_hash = 0x3333444455556666ull;
    bridge.duration_ms = 29000u;
    /* Past the 30 s floor the zero-duration branch uses: a track shorter than
     * 30 s is not scrobbled at all, whatever reached the ring. */
    bridge.scrobble_played_ms = 60000u;

    for (passes = 0u; (passes < 20000u) && (bridge.running != 0u); ++passes)
    {
        den_playback_bridge_service(&bridge);
        if (bridge.scrobble_played_ms != 60000u)
            break;
    }
    CHECK(bridge.scrobble_played_ms > 60000u);
    CHECK_EQ(bridge.scrobble_logged, 0u);
    CHECK_EQ(scrobble_count(), 0u);
    return 0;
}

static int case_repeat_mapping_matches_ui_router(void)
{
    fresh();
    den_ui_router_init(&app.ui_router);

    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_OFF),
             DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_model_playback_repeat(&bridge.playback), DEN_MODEL_REPEAT_OFF);

    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_model_playback_repeat(&bridge.playback), DEN_MODEL_REPEAT_ALL);

    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ONE),
             DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_model_playback_repeat(&bridge.playback), DEN_MODEL_REPEAT_ONE);
    return 0;
}

static int idx_read_cb(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    struct index_source *s = (struct index_source *)context;

    if ((offset > s->size) || ((uint64_t)length > s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    return 0;
}

static int toggle_track_source(void *context, den_model_track track,
                               den_playback_read_fn *out_read, void **out_ctx,
                               uint64_t *out_len)
{
    (void)context;
    (void)track;
    if (s_toggle_source_fail != 0)
        return -1;
    *out_read = wav_read;
    *out_ctx = &source;
    *out_len = (uint64_t)source.size;
    return 0;
}

static int case_stopped_stream_restarts_from_ui(void)
{
    struct index_fixture fx;
    den_model_track trk;

    fresh();
    memset(&lib, 0, sizeof lib);
    memset(&idx_source, 0, sizeof idx_source);
    den_ui_router_init(&app.ui_router);
    den_library_bridge_init(&lib, &app);

    if (index_fixture_build(&fx, 30u, 0u, 0u) != 0)
        return 1;
    idx_source.bytes = fx.bytes;
    idx_source.size = (uint64_t)fx.size;
    CHECK_EQ(den_library_bridge_open_index(&lib, idx_read_cb, &idx_source,
                                           idx_source.size),
             DEN_OK);
    trk = den_library_bridge_find_by_hash(&lib, 0x100001003ULL);
    CHECK(trk != DEN_MODEL_TRACK_NONE);

    den_playback_bridge_bind_library(&bridge, &lib);
    den_playback_bridge_set_track_source(&bridge, toggle_track_source, NULL);
    s_toggle_source_fail = 1;

    /* Initial selection fails to open the source: started == 0, UI stays paused. */
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, trk, 0u),
             1);
    CHECK_EQ(bridge.current, trk);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);

    /* Pressing Play while the source still fails must revert UI to paused. */
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(bridge.ui_playing, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);

    /* Once the source recovers, toggling UI Play opens and pumps the stream. */
    s_toggle_source_fail = 0;
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(bridge.ui_playing, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    CHECK(source.reads > 0u);

    /* Explicit den_playback_bridge_stop() clears UI play and stays stopped
     * until UI Play is toggled back on. */
    den_playback_bridge_stop(&bridge);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(bridge.ui_playing, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);

    index_fixture_free(&fx);
    return 0;
}

static den_model_track s_partial_ok_track = DEN_MODEL_TRACK_NONE;

static int partial_track_source(void *context, den_model_track track,
                                den_playback_read_fn *out_read, void **out_ctx,
                                uint64_t *out_len)
{
    (void)context;
    if (track != s_partial_ok_track)
        return -1;
    *out_read = wav_read;
    *out_ctx = &source;
    *out_len = (uint64_t)source.size;
    return 0;
}

static int case_failing_queue_advances_iteratively(void)
{
    struct index_fixture fx;
    den_model_track queue[5];
    uint32_t i;

    fresh();
    memset(&lib, 0, sizeof lib);
    memset(&idx_source, 0, sizeof idx_source);
    den_ui_router_init(&app.ui_router);
    den_library_bridge_init(&lib, &app);

    if (index_fixture_build(&fx, 30u, 0u, 0u) != 0)
        return 1;
    idx_source.bytes = fx.bytes;
    idx_source.size = (uint64_t)fx.size;
    CHECK_EQ(den_library_bridge_open_index(&lib, idx_read_cb, &idx_source,
                                           idx_source.size),
             DEN_OK);

    {
        static const uint32_t ids[5] = { 3u, 4u, 5u, 10u, 6u };
        for (i = 0u; i < 5u; ++i)
        {
            queue[i] = den_library_bridge_find_by_hash(
                &lib, 0x100001000ULL + (uint64_t)ids[i]);
            CHECK(queue[i] != DEN_MODEL_TRACK_NONE);
        }
    }

    den_playback_bridge_bind_library(&bridge, &lib);
    den_playback_bridge_set_track_source(&bridge, partial_track_source, NULL);

    /* Case 1: start on track 0, append tracks 1..4, then skip failing 1 & 2. */
    s_partial_ok_track = queue[0];
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, queue[0],
                                                          0u),
             1);
    for (i = 1u; i < 5u; ++i)
    {
        CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, queue[i],
                                                              0u),
                 1);
    }
    s_partial_ok_track = queue[3];
    den_playback_bridge_next(&bridge);
    CHECK_EQ(bridge.current, queue[3]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);

    /* Case 2: fail remaining track 4; bridge stops cleanly and sets refused. */
    s_partial_ok_track = DEN_MODEL_TRACK_NONE;
    den_playback_bridge_next(&bridge);
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);

    index_fixture_free(&fx);
    return 0;
}

/* --- the failing-run budget ----------------------------------------------
 *
 * One run of tracks, some of which refuse. The last case is the regression the
 * budget exists for: `consecutive_bad_tracks` was compared against the queue's
 * shrinking count, so N bad tracks stopped playback after about N/2 tries.
 */

/* One track and the source it resolves to. A track absent from the table is a
 * track whose source refuses, which is the first failure the bridge sees. */
static den_model_track s_map_tracks[8];
static struct wav_source *s_map_sources[8];
static uint32_t s_map_count;
static uint32_t s_attempts;

static int mapped_track_source(void *context, den_model_track track,
                               den_playback_read_fn *out_read, void **out_ctx,
                               uint64_t *out_len)
{
    uint32_t i;

    (void)context;
    s_attempts++;
    for (i = 0u; i < s_map_count; ++i)
    {
        if (s_map_tracks[i] == track)
        {
            *out_read = wav_read;
            *out_ctx = s_map_sources[i];
            *out_len = (uint64_t)s_map_sources[i]->size;
            return 0;
        }
    }
    return -1;
}

static void map_source(den_model_track track, struct wav_source *src)
{
    if (s_map_count < (uint32_t)(sizeof s_map_tracks / sizeof s_map_tracks[0]))
    {
        s_map_tracks[s_map_count] = track;
        s_map_sources[s_map_count] = src;
        s_map_count++;
    }
}

static int open_run_index_shape(struct index_fixture *fx, uint32_t records,
                                uint32_t spoken_record)
{
    fresh();
    memset(&lib, 0, sizeof lib);
    memset(&idx_source, 0, sizeof idx_source);
    den_ui_router_init(&app.ui_router);
    den_library_bridge_init(&lib, &app);
    s_map_count = 0u;
    s_attempts = 0u;

    if (index_fixture_build(fx, records, 0u, 0u) != 0)
        return 1;
    if (spoken_record < records)
    {
        uint64_t text_offset = 0u;
        uint32_t path_offset;
        uint8_t *record = fx->bytes + 4096u
                          + (size_t)spoken_record * DEN_INDEX_RECORD_BYTES;
        uint32_t i;

        for (i = 0u; i < 8u; ++i)
            text_offset |= (uint64_t)fx->bytes[32u + i] << (i * 8u);
        path_offset = (uint32_t)record[8] | ((uint32_t)record[9] << 8)
                      | ((uint32_t)record[10] << 16)
                      | ((uint32_t)record[11] << 24);
        (void)snprintf((char *)fx->bytes + (size_t)text_offset + path_offset,
                       36u, "/Audiobooks/Book/ch.mp3");
    }
    idx_source.bytes = fx->bytes;
    idx_source.size = (uint64_t)fx->size;
    CHECK_EQ(den_library_bridge_open_index(&lib, idx_read_cb, &idx_source,
                                           idx_source.size),
             DEN_OK);
    den_playback_bridge_bind_library(&bridge, &lib);
    den_playback_bridge_set_track_source(&bridge, mapped_track_source, NULL);
    return 0;
}

static int open_run_index(struct index_fixture *fx, uint32_t records)
{
    return open_run_index_shape(fx, records, UINT32_MAX);
}

/* Put `run` in the queue with `at` playing, through the model's own set and
 * play_from, then let the program's service start it. Reaching into the bridge
 * is deliberate: the suite is driving a queue position a screen would have
 * produced, and the public entry points all start at row 0. */
static int start_run(const den_model_track *run, uint32_t count, uint32_t at)
{
    uint32_t i;

    bridge.orig_count = count;
    for (i = 0u; i < count; ++i)
        bridge.orig_slots[i] = run[i];
    bridge.history_count = 0u;
    bridge.consecutive_bad_tracks = 0u;
    CHECK_EQ(den_model_queue_set(&bridge.queue, run, count), 1);
    CHECK_EQ(den_model_queue_play_from(&bridge.queue, at), 1);
    bridge.current = run[at];
    bridge.playing_number = at + 1u;
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    return 0;
}

static int fill_run(den_model_track *run, uint32_t count, uint32_t first)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
    {
        run[i] = den_library_bridge_find_by_hash(
            &lib, 0x100001000ULL + (uint64_t)(first + i));
        CHECK(run[i] != DEN_MODEL_TRACK_NONE);
    }
    return 0;
}

static int case_repeat_off_skips_every_bad_track(void)
{
    struct index_fixture fx;
    den_model_track run[4];

    if (open_run_index(&fx, 4u) != 0)
        return 1;
    if (fill_run(run, 4u, 0u) != 0)
        return 1;
    map_source(run[3], &source); /* record 3 is the WAV */

    CHECK_EQ(start_run(run, 4u, 0u), 0);
    /* All four were tried: three refusals and the one that played. */
    CHECK_EQ(s_attempts, 4u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.current, run[3]);

    index_fixture_free(&fx);
    return 0;
}

static int case_repeat_off_all_bad_stops_cleanly(void)
{
    struct index_fixture fx;
    den_model_track run[4];

    if (open_run_index(&fx, 4u) != 0)
        return 1;
    if (fill_run(run, 4u, 0u) != 0)
        return 1;
    /* Nothing maps: every track's source refuses. */

    CHECK_EQ(start_run(run, 4u, 0u), 0);
    CHECK_EQ(s_attempts, 4u); /* the whole run, not half of it */
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);

    index_fixture_free(&fx);
    return 0;
}

static int case_repeat_all_all_bad_stops_cleanly(void)
{
    struct index_fixture fx;
    den_model_track run[4];

    if (open_run_index(&fx, 4u) != 0)
        return 1;
    if (fill_run(run, 4u, 0u) != 0)
        return 1;
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    CHECK_EQ(start_run(run, 4u, 0u), 0);
    /* One full turn of the run: the wrap does not make a bad run immortal. */
    CHECK_EQ(s_attempts, 4u);
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);

    index_fixture_free(&fx);
    return 0;
}

static int case_repeat_all_wraps_to_a_good_track(void)
{
    struct index_fixture fx;
    den_model_track run[4];

    if (open_run_index(&fx, 10u) != 0)
        return 1;
    /* Records 3..6: 3 is WAV (good), 4..6 refuse. Start on record 5. */
    if (fill_run(run, 4u, 3u) != 0)
        return 1;
    map_source(run[0], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    CHECK_EQ(start_run(run, 4u, 2u), 0);
    /* bad2, bad3, then the wrap plays good0 — plus one lookahead probe:
     * the burst resolves the wrapped run's next track (bad1) into a
     * segment, finds it unopenable, and stops there. */
    CHECK_EQ(s_attempts, 4u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.current, run[0]);

    index_fixture_free(&fx);
    return 0;
}

/* A WAV whose data chunk is not a whole number of frames: the decoder refuses
 * it while feeding, after the RIFF and fmt walk. The three refusals come from
 * three different tracks and the fourth WAV is whole, so the queue has to be
 * walked to its end rather than stop at the second refusal. */
static void corrupt_wav_build(struct wav_source *s)
{
    memset(s, 0, sizeof *s);
    memcpy(s->bytes, "RIFF", 4u);
    put32(&s->bytes[4], 36u + TEST_DATA_BYTES);
    memcpy(&s->bytes[8], "WAVE", 4u);
    memcpy(&s->bytes[12], "fmt ", 4u);
    put32(&s->bytes[16], 16u);
    put16(&s->bytes[20], 1u);
    put16(&s->bytes[22], 2u);
    put32(&s->bytes[24], 44100u);
    put32(&s->bytes[28], 176400u);
    put16(&s->bytes[32], 4u);
    put16(&s->bytes[34], 16u);
    memcpy(&s->bytes[36], "data", 4u);
    put32(&s->bytes[40], TEST_DATA_BYTES - 1u); /* half a sample short */
    s->size = 44u + TEST_DATA_BYTES;
}

static int case_mid_decode_refusals_skip_the_queue(void)
{
    struct index_fixture fx;
    den_model_track run[4];
    uint32_t i;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    /* Records 3, 10, 17 and 24 all carry the WAV format byte (i % 7 == 3). */
    for (i = 0u; i < 4u; ++i)
    {
        run[i] = den_library_bridge_find_by_hash(
            &lib, 0x100001000ULL + (uint64_t)(3u + i * 7u));
        CHECK(run[i] != DEN_MODEL_TRACK_NONE);
    }
    corrupt_wav_build(&corrupt[0]);
    corrupt_wav_build(&corrupt[1]);
    corrupt_wav_build(&corrupt[2]);
    map_source(run[0], &corrupt[0]);
    map_source(run[1], &corrupt[1]);
    map_source(run[2], &corrupt[2]);
    map_source(run[3], &source);

    CHECK_EQ(start_run(run, 4u, 0u), 0);
    for (i = 0u; (i < 400u) && (bridge.current != run[3]); ++i)
        den_playback_bridge_service(&bridge);

    CHECK_EQ(bridge.current, run[3]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(s_attempts, 4u);

    index_fixture_free(&fx);
    return 0;
}

struct mp3_large_source
{
    uint8_t bytes[77u * 1044u + 5u]; /* >64 KiB straddle + 5B EOF tail */
    uint32_t size;
    uint32_t reads;
};

static struct mp3_large_source s_mp3_large;

static int mp3_large_read(void *context, uint64_t offset, void *buffer,
                          size_t length)
{
    struct mp3_large_source *s = (struct mp3_large_source *)context;

    if ((offset > (uint64_t)s->size)
        || ((uint64_t)length > (uint64_t)s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    s->reads++;
    return 0;
}

/* A >64 KiB MP3 whose frames straddle DEN_PLAYBACK_WINDOW_BYTES must compact
 * and refill rather than spin forever, and a truncated final unit at EOF must
 * still complete cleanly. */
static int case_window_straddle_and_unplayable_flag(void)
{
    uint32_t i;
    struct index_fixture fx;
    den_model_track run[2];

    fresh();
    memset(&s_mp3_large, 0, sizeof s_mp3_large);
    for (i = 0u; i < 77u; ++i)
    {
        uint32_t off = i * 1044u;
        s_mp3_large.bytes[off] = 0xFFu;
        s_mp3_large.bytes[off + 1u] = 0xFBu;
        s_mp3_large.bytes[off + 2u] = 0xE0u;
        s_mp3_large.bytes[off + 3u] = 0x00u;
    }
    /* Truncated 5-byte frame header at EOF to exercise the EOF tail finish. */
    s_mp3_large.bytes[77u * 1044u] = 0xFFu;
    s_mp3_large.bytes[77u * 1044u + 1u] = 0xFBu;
    s_mp3_large.bytes[77u * 1044u + 2u] = 0xE0u;
    s_mp3_large.bytes[77u * 1044u + 3u] = 0x00u;
    s_mp3_large.size = (uint32_t)sizeof s_mp3_large.bytes;

    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_MP3,
                                      mp3_large_read, &s_mp3_large,
                                      s_mp3_large.size),
             DEN_OK);
    for (i = 0u; (i < 20000u) && (bridge.finished == 0u)
                  && (bridge.refused == 0u);
         ++i)
    {
        den_playback_bridge_service(&bridge);
    }
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.finished, 1u);
    CHECK(s_mp3_large.reads >= 2u);
    CHECK_EQ(bridge.file_offset, (uint64_t)s_mp3_large.size);

    /* DEN_INDEX_FLAG_UNPLAYABLE is skipped before calling track_source. */
    if (open_run_index(&fx, 4u) != 0)
        return 1;
    /* Patch record 0 flags byte at header(4096) + 40 with UNPLAYABLE. */
    fx.bytes[4096u + 40u] |= (uint8_t)DEN_INDEX_FLAG_UNPLAYABLE;
    idx_source.bytes = fx.bytes;
    idx_source.size = fx.size;
    den_library_bridge_close(&lib);
    CHECK_EQ(den_library_bridge_open_index(&lib, idx_read_cb, &idx_source,
                                           idx_source.size),
             DEN_OK);
    run[0] = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 0u);
    run[1] = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 3u);
    CHECK(run[0] != DEN_MODEL_TRACK_NONE);
    CHECK(run[1] != DEN_MODEL_TRACK_NONE);
    map_source(run[0], &source);
    map_source(run[1], &source);
    CHECK_EQ(start_run(run, 2u, 0u), 0);
    CHECK_EQ(s_attempts, 1u); /* track 0 never resolved its source */
    CHECK_EQ(bridge.current, run[1]);

    index_fixture_free(&fx);
    return 0;
}

/* The device root now owns the single sleep timer. A sleep_timer record in
 * prefs is no longer scanned or armed by the bridge: the stream does not
 * fade, does not stop at the old deadline, and the setter is a harmless
 * no-op kept for source compatibility. */
static int case_sleep_timer_is_not_bridge_owned(void)
{
    struct index_fixture fx;
    den_model_track run[1];

    if (open_run_index(&fx, 10u) != 0)
        return 1;
    run[0] = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 3u);
    CHECK(run[0] != DEN_MODEL_TRACK_NONE);
    map_source(run[0], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    if (open_store() != 0)
    {
        index_fixture_free(&fx);
        return 1;
    }
    CHECK_EQ(den_prefs_save_sleep_timer(&prefs, 15u), DEN_OK);
    den_fake_time_reset();
    den_fake_time_set(4000000000u);
    CHECK_EQ(den_time_init(den_fake_time_read), DEN_OK);
    app.ui_router.now_playing.volume_255 = 200u;

    CHECK_EQ(start_run(run, 1u, 0u), 0);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(bridge.last_vol_255, 200u);

    den_playback_bridge_set_sleep_timer_minutes(&bridge, 30u);
    den_playback_bridge_set_sleep_timer_minutes(&bridge, 0u);
    den_playback_bridge_set_sleep_timer_minutes(NULL, 15u);

    /* Past the old 15-minute deadline: no fade, no stop, no resume write. */
    den_fake_time_advance(960000000u);
    den_playback_bridge_service(&bridge);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 200u);
    CHECK_EQ(bridge.last_vol_255, 200u);

    index_fixture_free(&fx);
    return 0;
}

/* §4.7 smart shuffling through the bridge: turning the toggle on mid-run
 * orders the tail de-clumped against the playing track, the just-played
 * history track is not placed next, and turning it off again restores the
 * run's own order. The fixture's albums are record/10 and its artists
 * record%26, so records {0,1,10,11,20,21} are albums {0,0,1,1,2,2} under
 * six distinct artists: a spread exists, and the policy must find one
 * whatever the bridge's rng draws. */
static int case_smart_shuffle_de_clumps_the_tail(void)
{
    static const uint32_t wanted[6] = { 0u, 1u, 10u, 11u, 20u, 21u };
    struct index_fixture fx;
    den_model_track run[6];
    uint32_t i;
    uint32_t j;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    for (i = 0u; i < 6u; ++i)
    {
        run[i] = den_library_bridge_find_by_hash(
            &lib, 0x100001000ULL + (uint64_t)wanted[i]);
        CHECK(run[i] != DEN_MODEL_TRACK_NONE);
    }
    map_source(run[0], &source);

    /* The queue is set with run[0] at row 0 but deliberately not started
     * through start_run: its service call plays the whole 12 KiB WAV into
     * the ring and advances past it (then past every unmapped refusal),
     * which would move row 0 before the toggle is read. Paused is the
     * state the toggle sync actually sees — it runs at the head of
     * service, before the play edge — so the order over it is exact. */
    bridge.orig_count = 6u;
    for (i = 0u; i < 6u; ++i)
        bridge.orig_slots[i] = run[i];
    bridge.history_count = 0u;
    CHECK_EQ(den_model_queue_set(&bridge.queue, run, 6u), 1);
    CHECK_EQ(den_model_queue_play_from(&bridge.queue, 0u), 1);
    bridge.current = run[0];
    bridge.playing_number = 1u;
    CHECK_EQ(bridge.slots[0], run[0]);

    /* Record 10 (run[2], album 1) is the just-played track. */
    bridge.history[0] = run[2];
    bridge.history_count = 1u;

    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.shuffle_seen, 1u);
    CHECK_EQ(bridge.slots[0], run[0]);

    /* The same six tracks, permuted. */
    for (i = 0u; i < 6u; ++i)
    {
        int found = 0;

        for (j = 0u; j < 6u; ++j)
        {
            if (bridge.slots[j] == run[i])
                found = 1;
        }
        CHECK(found);
    }

    /* No two neighbours share an album, and the just-played track is not
     * the one placed behind the playing track. */
    {
        uint32_t albums[6];

        for (i = 0u; i < 6u; ++i)
        {
            struct den_model_library_track_info info;

            CHECK_EQ(den_library_bridge_track_info(&lib, bridge.slots[i],
                                                   &info),
                     0);
            albums[i] = info.album_id;
        }
        for (i = 1u; i < 6u; ++i)
            CHECK(albums[i] != albums[i - 1u]);
    }
    CHECK(bridge.slots[1] != run[2]);

    /* Off again: the tail returns to the run's own order. */
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 0u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.shuffle_seen, 0u);
    for (i = 0u; i < 6u; ++i)
        CHECK_EQ(bridge.slots[i], run[i]);

    index_fixture_free(&fx);
    return 0;
}

/* A restore that cannot run (no prefs store here — the reclaim-after-USB
 * shape) must still leave an empty queue: stale track ids from the
 * previous index must never point into the newly synced one. */
static int case_restore_clears_stale_queue_first(void)
{
    den_model_track stale[3];
    uint32_t i;

    fresh();
    stale[0] = (den_model_track)41u;
    stale[1] = (den_model_track)42u;
    stale[2] = (den_model_track)43u;
    CHECK_EQ(den_model_queue_set(&bridge.queue, stale, 3u), 1);
    for (i = 0u; i < 3u; ++i)
        bridge.orig_slots[i] = stale[i];
    bridge.orig_count = 3u;
    bridge.current = stale[0];
    bridge.history[0] = stale[2];
    bridge.history_count = 1u;
    bridge.playing_number = 2u;

    /* app.prefs is NULL after fresh(): restore refuses immediately. */
    den_playback_bridge_restore_queue(&bridge);

    CHECK_EQ(den_model_queue_count(&bridge.queue), 0u);
    CHECK_EQ(bridge.orig_count, 0u);
    CHECK_EQ(bridge.current, DEN_MODEL_TRACK_NONE);
    CHECK_EQ(bridge.history_count, 0u);
    CHECK_EQ(bridge.playing_number, 0u);
    for (i = 0u; i < DEN_PLAYBACK_QUEUE_ROWS; ++i)
    {
        CHECK_EQ(bridge.slots[i], DEN_MODEL_TRACK_NONE);
        CHECK_EQ(bridge.orig_slots[i], DEN_MODEL_TRACK_NONE);
    }

    /* A NULL bridge is still just a no-op. */
    den_playback_bridge_restore_queue(NULL);
    return 0;
}

/* Logical row `row` of the bridge queue, through the model's own
 * reader — the only spelling of queue order a ring-head-moved run
 * has. */
static den_model_track queue_row_at(uint32_t row)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;

    (void)den_model_queue_row(&bridge.queue, row, &track);
    return track;
}

/* The queue ring after a jump: play_from moves the model's head, so
 * logical row 0 is no longer physical slot 0. Shuffling the tail and
 * restoring it must permute the logical upcoming rows — run[2]
 * playing, run[3..5] upcoming — never the consumed rows the jump
 * skipped (run[0], run[1]), which physical slot arithmetic shuffled
 * back into the run while stranding the tail outside its range. */
static int case_queue_ring_shuffle_unshuffle_after_play_from(void)
{
    static const uint32_t wanted[6] = { 0u, 1u, 10u, 11u, 20u, 21u };
    struct index_fixture fx;
    den_model_track run[6];
    uint32_t i;
    uint32_t j;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    for (i = 0u; i < 6u; ++i)
    {
        run[i] = den_library_bridge_find_by_hash(
            &lib, 0x100001000ULL + (uint64_t)wanted[i]);
        CHECK(run[i] != DEN_MODEL_TRACK_NONE);
    }
    bridge.orig_count = 6u;
    for (i = 0u; i < 6u; ++i)
        bridge.orig_slots[i] = run[i];
    bridge.history_count = 0u;
    CHECK_EQ(den_model_queue_set(&bridge.queue, run, 6u), 1);
    CHECK_EQ(den_model_queue_play_from(&bridge.queue, 2u), 1);
    bridge.current = run[2];
    bridge.playing_number = 3u;
    CHECK_EQ(bridge.queue.head, 2u);
    CHECK_EQ(queue_row_at(0u), run[2]);

    /* A fixed seed keeps the run reproducible; the assertions hold
     * for every draw. Paused, as in the smart-shuffle case above, so
     * the toggle sync sees the queue exactly as set up. */
    bridge.rng_state = 0x13572468u;
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.shuffle_seen, 1u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 4u);
    CHECK_EQ(queue_row_at(0u), run[2]);

    /* The upcoming multiset is exactly run[3..5]: nothing skipped
     * returns, nothing upcoming vanishes or duplicates. */
    for (i = 3u; i < 6u; ++i)
    {
        uint32_t hits = 0u;

        for (j = 1u; j < 4u; ++j)
        {
            if (queue_row_at(j) == run[i])
                ++hits;
        }
        CHECK_EQ(hits, 1u);
    }
    for (j = 0u; j < 4u; ++j)
    {
        CHECK(queue_row_at(j) != run[0]);
        CHECK(queue_row_at(j) != run[1]);
    }

    /* Off again: the tail returns to the run's own order behind the
     * playing row. */
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 0u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.shuffle_seen, 0u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 4u);
    for (i = 0u; i < 4u; ++i)
        CHECK_EQ(queue_row_at(i), run[2u + i]);

    index_fixture_free(&fx);
    return 0;
}

/* Prev after a play-from jump, with real history: the jump consumed
 * run[1] and run[2] (the head moved) and pushed the playing run[0]
 * onto history. Prev inside three seconds must return to run[0] —
 * the track actually playing before the jump — with the jumped-to
 * track and its tail behind it, in order. Shifting the physical
 * slots read back a skipped row here. The skipped rows stay
 * skipped: the model consumed them, and history holds run[0], not
 * them. Records 3 and 10 carry the fixture's WAV format byte, so
 * both tracks that play are mapped to the WAV source. */
static int case_queue_ring_prev_after_play_from_jump(void)
{
    static const uint32_t wanted[6] = { 3u, 0u, 1u, 10u, 20u, 21u };
    struct index_fixture fx;
    den_model_track run[6];
    uint32_t i;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    for (i = 0u; i < 6u; ++i)
    {
        run[i] = den_library_bridge_find_by_hash(
            &lib, 0x100001000ULL + (uint64_t)wanted[i]);
        CHECK(run[i] != DEN_MODEL_TRACK_NONE);
    }
    map_source(run[0], &source);
    map_source(run[3], &source);
    bridge.orig_count = 6u;
    for (i = 0u; i < 6u; ++i)
        bridge.orig_slots[i] = run[i];
    bridge.history_count = 0u;
    CHECK_EQ(den_model_queue_set(&bridge.queue, run, 6u), 1);
    bridge.current = run[0];
    bridge.playing_number = 1u;

    app.ui_router.now_playing.queue_selected = 2u; /* model row 3 */
    CHECK_EQ(den_playback_bridge_queue_play_from(&bridge), 1);
    CHECK_EQ(bridge.current, run[3]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.queue.head, 3u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 3u);
    CHECK_EQ(bridge.history_count, 1u);
    CHECK_EQ(bridge.history[0], run[0]);
    CHECK_EQ(bridge.playing_number, 4u);
    (void)den_model_playback_seek(&bridge.playback, 0u);

    den_playback_bridge_prev(&bridge);
    CHECK_EQ(bridge.current, run[0]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.history_count, 0u);
    CHECK_EQ(bridge.playing_number, 1u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 4u);
    CHECK_EQ(queue_row_at(0u), run[0]);
    CHECK_EQ(queue_row_at(1u), run[3]);
    CHECK_EQ(queue_row_at(2u), run[4]);
    CHECK_EQ(queue_row_at(3u), run[5]);

    index_fixture_free(&fx);
    return 0;
}

/* The queue screen's scroll top under a shrinking run: scrolled to
 * the last upcoming row (first 5, selected 8 of 9 upcoming, four
 * rows a screen), removals at the selection shrink the run beneath
 * queue_first. Each sync must clamp top and selection to the rows
 * that exist, before materialising, or the screen draws from a
 * first past queue_count and shows a blank list. */
static int case_queue_ui_first_clamps_when_removals_shrink(void)
{
    struct index_fixture fx;
    den_model_track run[10];
    uint32_t i;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (fill_run(run, 10u, 0u) != 0)
        return 1;
    bridge.orig_count = 10u;
    for (i = 0u; i < 10u; ++i)
        bridge.orig_slots[i] = run[i];
    CHECK_EQ(den_model_queue_set(&bridge.queue, run, 10u), 1);
    bridge.current = run[0];
    bridge.playing_number = 1u;
    app.ui_router.now_playing.queue_first = 5u;
    app.ui_router.now_playing.queue_selected = 8u;

    CHECK_EQ(den_playback_bridge_queue_remove(&bridge), 1);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 9u);
    CHECK_EQ(app.ui_router.now_playing.queue_count, 8u);
    CHECK_EQ(app.ui_router.now_playing.queue_selected, 7u);
    CHECK_EQ(app.ui_router.now_playing.queue_first, 4u);
    CHECK_EQ(app.ui_router.now_playing.queue_base, 0u);
    CHECK_EQ(app.ui_router.now_playing.queue_window, 8u);
    CHECK(strcmp(bridge.ui_queue_nums[4], "06") == 0);

    for (i = 0u; i < 6u; ++i)
        CHECK_EQ(den_playback_bridge_queue_remove(&bridge), 1);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 3u);
    CHECK_EQ(app.ui_router.now_playing.queue_count, 2u);
    CHECK_EQ(app.ui_router.now_playing.queue_selected, 1u);
    CHECK_EQ(app.ui_router.now_playing.queue_first, 0u);
    CHECK_EQ(app.ui_router.now_playing.queue_base, 0u);
    CHECK_EQ(app.ui_router.now_playing.queue_window, 2u);
    CHECK(strcmp(bridge.ui_queue_nums[0], "02") == 0);
    CHECK(strcmp(bridge.ui_queue_nums[1], "03") == 0);
    CHECK(app.ui_router.now_playing.queue_first
          < app.ui_router.now_playing.queue_count);
    CHECK(app.ui_router.now_playing.queue_selected
          < app.ui_router.now_playing.queue_count);

    index_fixture_free(&fx);
    return 0;
}

/* The chunk clock keeps its fractional remainder: 3,000 frames at
 * 44.1 kHz is 68.03 ms, and per-chunk truncation would report 67. */
static int case_fractional_chunk_clock(void)
{
    uint32_t passes = 0u;
    uint32_t peak_elapsed = 0u;

    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    while ((bridge.running != 0u) && (passes < 20000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(peak_elapsed, 68u);
    return 0;
}

static void wav_build_rate(struct wav_source *s, uint32_t rate)
{
    uint32_t i;

    memset(s, 0, sizeof *s);
    memcpy(s->bytes, "RIFF", 4u);
    put32(&s->bytes[4], 36u + TEST_DATA_BYTES);
    memcpy(&s->bytes[8], "WAVE", 4u);
    memcpy(&s->bytes[12], "fmt ", 4u);
    put32(&s->bytes[16], 16u);
    put16(&s->bytes[20], 1u);
    put16(&s->bytes[22], 2u);
    put32(&s->bytes[24], rate);
    put32(&s->bytes[28], rate * 4u);
    put16(&s->bytes[32], 4u);
    put16(&s->bytes[34], 16u);
    memcpy(&s->bytes[36], "data", 4u);
    put32(&s->bytes[40], TEST_DATA_BYTES);
    for (i = 0u; i < TEST_FRAMES; ++i)
    {
        put16(&s->bytes[44u + i * 4u], (uint16_t)(i & 0x7FFFu));
        put16(&s->bytes[46u + i * 4u], (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    s->size = (uint32_t)sizeof s->bytes;
}

/* A rate the codec cannot run (22050, 96000) refuses the track through
 * the bad-track path instead of playing it at 44.1 kHz speed. */
static int case_unsupported_rate_is_refused(void)
{
    static struct wav_source rate_source;
    uint32_t passes;
    uint32_t peak_elapsed;

    wav_build_rate(&rate_source, 22050u);
    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &rate_source, rate_source.size),
             DEN_OK);
    passes = 0u;
    peak_elapsed = 0u;
    while ((bridge.started != 0u) && (passes < 2000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(peak_elapsed, 0u);

    wav_build_rate(&rate_source, 96000u);
    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &rate_source, rate_source.size),
             DEN_OK);
    passes = 0u;
    peak_elapsed = 0u;
    while ((bridge.started != 0u) && (passes < 2000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(peak_elapsed, 0u);
    return 0;
}

/* --- bridge rate gate, exercised where the decoder accepts the rate -------
 *
 * WAV accepts 32,000 Hz and FLAC accepts 22,050 Hz, so these two refusals
 * can only come from the bridge's own rate check (detail 6): the decoder
 * fmt parse never refuses them. */

struct flac_source
{
    uint8_t bytes[4096];
    uint32_t size;
    uint32_t reads;
};

static int flac_read(void *context, uint64_t offset, void *buffer,
                     size_t length)
{
    struct flac_source *s = (struct flac_source *)context;

    if ((offset > (uint64_t)s->size)
        || ((uint64_t)length > (uint64_t)s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    ++s->reads;
    return 0;
}

/* A minimal FLAC stream at 22,050 Hz: STREAMINFO (256-sample blocks,
 * 2 channels, 16 bps) and `frames` frames of two constant subframes. The
 * CRC-16 footer is unchecked by the decoder; the CRC-8 header byte is
 * computed over the five header bytes before it (poly 0x07). */
static void flac_build_22050_frames(struct flac_source *s, uint32_t frames)
{
    const uint32_t frame_at = 8u + 34u;
    uint32_t total = frames * 256u;
    uint32_t f;

    memset(s, 0, sizeof *s);
    memcpy(s->bytes, "fLaC", 4u);
    s->bytes[4] = 0x80u; /* last metadata block, STREAMINFO */
    s->bytes[7] = 0x22u; /* 34 bytes */
    s->bytes[8] = 0x01u; /* min blocksize 256 */
    s->bytes[10] = 0x01u; /* max blocksize 256 */
    /* 22050 Hz, 2 channels, 16 bps, total samples. */
    s->bytes[8 + 10] = 0x05u;
    s->bytes[8 + 11] = 0x62u;
    s->bytes[8 + 12] = 0x22u;
    s->bytes[8 + 13] = 0xF0u;
    s->bytes[8 + 14] = (uint8_t)(total >> 24);
    s->bytes[8 + 15] = (uint8_t)((total >> 16) & 0xFFu);
    s->bytes[8 + 16] = (uint8_t)((total >> 8) & 0xFFu);
    s->bytes[8 + 17] = (uint8_t)(total & 0xFFu);

    for (f = 0u; f < frames; ++f)
    {
        uint32_t at = frame_at + (f * 14u);
        uint32_t i;
        uint8_t crc = 0u;

        s->bytes[at + 0u] = 0xFFu;
        s->bytes[at + 1u] = 0xF8u; /* sync, fixed blocksize */
        s->bytes[at + 2u] = 0x80u; /* blocksize 256, STREAMINFO rate */
        s->bytes[at + 3u] = 0x10u; /* 2 independent channels, STREAMINFO bps */
        s->bytes[at + 4u] = (uint8_t)f; /* frame number */
        for (i = 0u; i < 5u; ++i)
        {
            uint32_t bit;
            uint32_t shifted;

            crc ^= s->bytes[at + i];
            for (bit = 0u; bit < 8u; ++bit)
            {
                shifted = (uint32_t)crc << 1;
                if ((crc & 0x80u) != 0u)
                    shifted ^= 0x07u;
                crc = (uint8_t)(shifted & 0xFFu);
            }
        }
        s->bytes[at + 5u] = crc;
        /* Constant subframes: header 0x00, then the 16-bit sample 1000. */
        s->bytes[at + 6u] = 0u;
        s->bytes[at + 7u] = 0x03u;
        s->bytes[at + 8u] = 0xE8u;
        s->bytes[at + 9u] = 0u;
        s->bytes[at + 10u] = 0x03u;
        s->bytes[at + 11u] = 0xE8u;
        s->bytes[at + 12u] = 0u; /* CRC-16 footer (unchecked) */
        s->bytes[at + 13u] = 0u;
    }
    s->size = frame_at + frames * 14u;
}

static void flac_build_22050(struct flac_source *s)
{
    flac_build_22050_frames(s, 1u);
}

static uint32_t run_until_stopped(uint32_t limit)
{
    uint32_t passes = 0u;

    while ((bridge.started != 0u) && (passes < limit))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    return passes;
}

/* §11.5: WAV at 32,000 Hz is played natively through the 32 kHz path, with
 * the equaliser rebuilt for 32 kHz and the chunk clock measured at 32 kHz
 * (3,000 frames is ~93 ms, not the 68 ms 44.1 kHz would give). FLAC at
 * 22,050 Hz is still refused by the bridge rate gate (failure detail 6). */
static int case_32k_plays_and_22050_is_refused(void)
{
    static struct wav_source rate32_source;
    static struct flac_source flac_source;
    den_prefs_failure_record failure;
    uint32_t passes = 0u;
    uint32_t peak_elapsed = 0u;

    wav_build_rate(&rate32_source, 32000u);
    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &rate32_source, rate32_source.size),
             DEN_OK);
    while ((bridge.started != 0u) && (passes < 20000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.sample_rate, 32000u);
    CHECK_EQ(bridge.eq.rate, DEN_AUDIO_EQ_RATE_32000);
    CHECK_EQ(bridge.eq.rate_index, 2u);
    CHECK(peak_elapsed >= 93u);
    CHECK(peak_elapsed <= 94u);

    flac_build_22050(&flac_source);
    fresh();
    if (open_store() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_FLAC,
                                      flac_read, &flac_source,
                                      flac_source.size),
             DEN_OK);
    CHECK(run_until_stopped(2000u) < 2000u);
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(den_prefs_load_last_failure(&prefs, &failure), DEN_OK);
    CHECK_EQ(failure.detail, 6u);
    CHECK_EQ(failure.code, (uint16_t)DEN_INDEX_FORMAT_FLAC);
    return 0;
}

/* A 32 kHz stream can be sought after its header names the rate: the target
 * sample uses the 32 kHz clock and the equaliser stays on its 32 kHz table. */
static int case_32k_seek_keeps_rate_and_eq(void)
{
    static struct wav_source rate32_source;
    uint32_t i;

    wav_build_rate(&rate32_source, 32000u);
    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &rate32_source, rate32_source.size),
             DEN_OK);
    for (i = 0u; (i < 20u) && (bridge.sample_rate != 32000u); ++i)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.sample_rate, 32000u);
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 20u), DEN_OK);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 20u);
    CHECK_EQ(bridge.sample_rate, 32000u);
    CHECK_EQ(bridge.eq.rate, DEN_AUDIO_EQ_RATE_32000);
    CHECK_EQ(bridge.refused, 0u);
    return 0;
}

/* --- gapless into a new rate ---------------------------------------------- */

#define GAP_TEST_FRAMES 20000u

struct big_wav_source
{
    uint8_t bytes[44u + GAP_TEST_FRAMES * 4u];
    uint32_t size;
    uint32_t reads;
};

static struct big_wav_source s_gap_first;
static struct big_wav_source s_gap_second;
static struct flac_source s_gap_flac;
static den_i2s s_gap_i2s;
static uint8_t s_gap_big_first;
static uint8_t s_gap_second_format;
static den_model_track s_gap_tracks[2];

static int big_wav_read(void *context, uint64_t offset, void *buffer,
                        size_t length)
{
    struct big_wav_source *s = (struct big_wav_source *)context;

    if ((offset > (uint64_t)s->size)
        || ((uint64_t)length > (uint64_t)s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    ++s->reads;
    return 0;
}

static void big_wav_build_rate(struct big_wav_source *s, uint32_t rate)
{
    uint32_t i;

    memset(s, 0, sizeof *s);
    memcpy(s->bytes, "RIFF", 4u);
    put32(&s->bytes[4], 36u + GAP_TEST_FRAMES * 4u);
    memcpy(&s->bytes[8], "WAVE", 4u);
    memcpy(&s->bytes[12], "fmt ", 4u);
    put32(&s->bytes[16], 16u);
    put16(&s->bytes[20], 1u);
    put16(&s->bytes[22], 2u);
    put32(&s->bytes[24], rate);
    put32(&s->bytes[28], rate * 4u);
    put16(&s->bytes[32], 4u);
    put16(&s->bytes[34], 16u);
    memcpy(&s->bytes[36], "data", 4u);
    put32(&s->bytes[40], GAP_TEST_FRAMES * 4u);
    for (i = 0u; i < GAP_TEST_FRAMES; ++i)
    {
        put16(&s->bytes[44u + i * 4u], (uint16_t)(i & 0x7FFFu));
        put16(&s->bytes[46u + i * 4u], (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    s->size = (uint32_t)sizeof s->bytes;
}

static int gap_track_source(void *context, den_model_track track,
                            den_playback_read_fn *out_read, void **out_ctx,
                            uint64_t *out_length)
{
    (void)context;
    if (track == s_gap_tracks[0])
    {
        if (s_gap_big_first != 0u)
        {
            *out_read = big_wav_read;
            *out_ctx = &s_gap_first;
            *out_length = (uint64_t)s_gap_first.size;
        }
        else
        {
            *out_read = wav_read;
            *out_ctx = &source;
            *out_length = (uint64_t)source.size;
        }
        return 0;
    }
    if (track == s_gap_tracks[1])
    {
        if (s_gap_second_format == DEN_INDEX_FORMAT_FLAC)
        {
            *out_read = flac_read;
            *out_ctx = &s_gap_flac;
            *out_length = (uint64_t)s_gap_flac.size;
            return 0;
        }
        *out_read = big_wav_read;
        *out_ctx = &s_gap_second;
        *out_length = (uint64_t)s_gap_second.size;
        return 0;
    }
    return -1;
}

/* Records 3 and 10 are the first track (WAV 44.1 kHz from `source`) and the
 * second track at `second_format`; its record's format byte is patched before
 * the index is reopened. The second source is long enough that the chunks
 * discarded while the tail drains cannot exhaust it. */
static int open_gapless_run(struct index_fixture *fx, den_model_track *run,
                            uint8_t second_format)
{
    if (open_run_index(fx, 30u) != 0)
        return 1;
    if (second_format != index_fixture_format(10u))
    {
        fx->bytes[4096u + 10u * DEN_INDEX_RECORD_BYTES + 38u] = second_format;
        den_library_bridge_close(&lib);
        idx_source.bytes = fx->bytes;
        idx_source.size = (uint64_t)fx->size;
        if (den_library_bridge_open_index(&lib, idx_read_cb, &idx_source,
                                          idx_source.size)
            != DEN_OK)
        {
            index_fixture_free(fx);
            return 1;
        }
    }
    run[0] = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 3u);
    run[1] = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 10u);
    CHECK(run[0] != DEN_MODEL_TRACK_NONE);
    CHECK(run[1] != DEN_MODEL_TRACK_NONE);
    s_gap_tracks[0] = run[0];
    s_gap_tracks[1] = run[1];
    s_gap_big_first = 0u;
    s_gap_second_format = second_format;
    den_playback_bridge_set_track_source(&bridge, gap_track_source, NULL);
    return 0;
}

/* No I2S bound: the gapless tail can only drain through the deferral's
 * own pop. Into an unsupported rate (FLAC 22,050 Hz, which the decoder
 * accepts) the run must terminate refused (detail 6), never livelock. */
static int case_gapless_into_unsupported_rate_no_i2s(void)
{
    struct index_fixture fx;
    den_model_track run[2];
    den_prefs_failure_record failure;
    uint32_t passes = 0u;
    uint8_t saw_gapless = 0u;

    if (open_gapless_run(&fx, run, DEN_INDEX_FORMAT_FLAC) != 0)
        return 1;
    flac_build_22050_frames(&s_gap_flac, 64u);
    if (open_store() != 0)
    {
        index_fixture_free(&fx);
        return 1;
    }
    CHECK(bridge.i2s == NULL);

    CHECK_EQ(start_run(run, 2u, 0u), 0);
    while ((bridge.started != 0u) && (passes < 20000u))
    {
        den_playback_bridge_service(&bridge);
        if ((bridge.current == run[1]) && (bridge.gapless_pending != 0u))
            saw_gapless = 1u;
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(saw_gapless, 1u);
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(den_prefs_load_last_failure(&prefs, &failure), DEN_OK);
    CHECK_EQ(failure.detail, 6u);

    index_fixture_free(&fx);
    return 0;
}

/* Gapless 44.1 kHz into 32 kHz with no I2S bound: the tail drains through
 * pb_consume, then the new rate is accepted and the equaliser moves to its
 * 32 kHz table instead of refusing or keeping the old coefficients. */
static int case_gapless_into_32k_updates_rate_and_eq(void)
{
    struct index_fixture fx;
    den_model_track run[2];
    uint32_t passes = 0u;
    den_prefs_failure_record failure;

    if (open_gapless_run(&fx, run, DEN_INDEX_FORMAT_WAV) != 0)
        return 1;
    big_wav_build_rate(&s_gap_second, 32000u);
    if (open_store() != 0)
    {
        index_fixture_free(&fx);
        return 1;
    }
    CHECK_EQ(start_run(run, 2u, 0u), 0);
    while ((bridge.started != 0u) && (passes < 20000u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.current, run[1]);
    CHECK_EQ(bridge.sample_rate, 32000u);
    CHECK_EQ(bridge.eq.rate, DEN_AUDIO_EQ_RATE_32000);
    CHECK_EQ(den_prefs_load_last_failure(&prefs, &failure), DEN_ERR_STATE);

    index_fixture_free(&fx);
    return 0;
}

/* Gapless 44.1 kHz into 48 kHz with a non-flat curve: the rate is judged
 * before pulling, the old tail pops through pb_consume without consuming
 * the new track, and the first chunk published after the tail starts at
 * source sample zero. It is the 48 kHz equaliser's output — equal to a
 * 48 kHz oracle, and different from the raw samples. */
static int case_gapless_rate_change_uses_new_rate_eq(void)
{
    static den_audio_eq oracle;
    static int16_t expected[DEN_PLAYBACK_CHUNK_PAIRS * 2u];
    static int16_t raw[DEN_PLAYBACK_CHUNK_PAIRS * 2u];
    static int16_t captured[DEN_PLAYBACK_CHUNK_PAIRS * 2u];
    struct index_fixture fx;
    den_model_track run[2];
    uint32_t passes = 0u;
    uint32_t tail_chunks = 0u;
    uint32_t captured_pairs = 0u;
    uint32_t mismatches = 0u;
    uint32_t raw_diffs = 0u;
    uint32_t i;

    if (open_gapless_run(&fx, run, DEN_INDEX_FORMAT_WAV) != 0)
        return 1;
    big_wav_build_rate(&s_gap_second, 48000u);
    app.ui_router.equalizer.levels_db[2] = 6;

    CHECK_EQ(start_run(run, 2u, 0u), 0);
    while ((passes < 20000u) && (captured_pairs == 0u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
        if ((bridge.current == run[1]) && (bridge.gapless_pending != 0u)
            && (tail_chunks == 0u))
        {
            tail_chunks = bridge.gapless_tail_chunks;
        }
        if ((bridge.current == run[1])
            && (bridge.sample_rate == DEN_AUDIO_EQ_RATE_48000)
            && (bridge.gapless_tail_chunks == 0u)
            && (den_audio_ring_filled(&bridge.ring) > 0u))
        {
            uint32_t index = 0u;

            CHECK_EQ(den_audio_ring_next_read(&bridge.ring, &index), 1);
            captured_pairs = bridge.chunk_pairs[index];
            CHECK(captured_pairs > 0u);
            CHECK(captured_pairs <= DEN_PLAYBACK_CHUNK_PAIRS);
            memcpy(captured, bridge.chunks[index],
                   (size_t)captured_pairs * 2u * sizeof captured[0]);
        }
    }
    CHECK(passes < 20000u);
    CHECK(tail_chunks > 0u);
    CHECK(captured_pairs > 0u);
    CHECK_EQ(bridge.sample_rate, DEN_AUDIO_EQ_RATE_48000);

    /* No new-track pull occurs while the old tail drains: the first
     * published chunk starts at source frame zero, not tail_chunks later. */
    for (i = 0u; i < captured_pairs; ++i)
    {
        uint32_t frame = i;

        raw[i * 2u] = (int16_t)(frame & 0x7FFFu);
        raw[i * 2u + 1u] = (int16_t)(0x7FFFu - (frame & 0x7FFFu));
        expected[i * 2u] = raw[i * 2u];
        expected[i * 2u + 1u] = raw[i * 2u + 1u];
    }
    CHECK_EQ(den_audio_eq_init(&oracle, DEN_AUDIO_EQ_RATE_48000), 1);
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; ++i)
    {
        (void)den_audio_eq_set_band(&oracle, i,
                                    (int8_t)((i == 2u) ? 6 : 0));
    }
    CHECK_EQ(den_audio_eq_set_enabled(&oracle, 1u), 1);
    (void)den_audio_eq_apply(&oracle, expected, captured_pairs * 2u);

    for (i = 0u; i < captured_pairs * 2u; ++i)
    {
        if (captured[i] != expected[i])
            ++mismatches;
        if (captured[i] != raw[i])
            ++raw_diffs;
    }
    CHECK_EQ(mismatches, 0u);
    CHECK(raw_diffs > 0u);

    index_fixture_free(&fx);
    return 0;
}

/* A bound transmitter must be pumped during a rate deferral. Busy halves
 * suppress pb_step's idle-DMA fast path, so only the deferral itself can
 * retire the old tail; returning without pb_drain_pcm livelocks here. */
static int case_gapless_rate_change_drains_bound_i2s(void)
{
    struct index_fixture fx;
    den_model_track run[2];
    uint32_t passes = 0u;
    uint32_t submitted_before;
    uint32_t last_tail = 0u;
    uint32_t stationary = 0u;

    if (open_gapless_run(&fx, run, DEN_INDEX_FORMAT_WAV) != 0)
        return 1;
    big_wav_build_rate(&s_gap_first, 44100u);
    s_gap_big_first = 1u; /* more old-track chunks than one 4096-frame batch */
    big_wav_build_rate(&s_gap_second, 48000u);

    /* Build the old-track tail without an output bound first. */
    CHECK_EQ(start_run(run, 2u, 0u), 0);
    while ((passes < 20000u) && (bridge.gapless_pending == 0u)
           && (bridge.started != 0u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.gapless_pending, 1u);
    CHECK(bridge.gapless_tail_chunks > 0u);

    memset(&s_gap_i2s, 0, sizeof s_gap_i2s);
    CHECK_EQ(den_i2s_init(&s_gap_i2s, 44100u), DEN_OK);
    den_playback_bridge_bind_audio(&bridge, NULL, &s_gap_i2s);
    CHECK_EQ(den_i2s_start(&s_gap_i2s), DEN_OK);

    /* One active half and one queued half: no idle-DMA branch can drain
     * the ring behind the deferral's back. Host registers read as retired,
     * so each real den_i2s_write recycles and accepts the next batch. */
    s_gap_i2s.active = 0u;
    s_gap_i2s.ready[0] = 1u;
    s_gap_i2s.ready[1] = 0u;
    submitted_before = s_gap_i2s.frames_submitted;
    last_tail = bridge.gapless_tail_chunks;
    while ((passes < 20000u) && (bridge.gapless_pending != 0u)
           && (stationary <= 16u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
        if (bridge.gapless_tail_chunks == last_tail)
        {
            ++stationary;
        }
        else
        {
            last_tail = bridge.gapless_tail_chunks;
            stationary = 0u;
        }
    }
    CHECK(passes < 20000u);
    CHECK(stationary <= 16u); /* no stalled deferral, even for one batch */
    CHECK_EQ(bridge.gapless_pending, 0u);
    CHECK_EQ(bridge.gapless_tail_chunks, 0u);

    /* The tail can retire while the next decoder still reports rate zero.
     * The commit intentionally allows that state; the following passes parse
     * the new header and perform the reclock. Do not mistake the exact pass
     * that emptied the tail for the pass that parsed the new rate. */
    while ((passes < 20000u) && (bridge.started != 0u)
           && (bridge.sample_rate != DEN_AUDIO_EQ_RATE_48000))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.sample_rate, DEN_AUDIO_EQ_RATE_48000);
    CHECK(s_gap_i2s.frames_submitted > submitted_before);

    index_fixture_free(&fx);
    return 0;
}

/* Wheel volume is debounced: the detent marks it dirty with no log
 * write, and the pause flush writes it once. */
static int case_volume_write_flushes_on_pause(void)
{
    uint32_t writes_before;
    uint8_t volume = 0u;

    fresh();
    if (open_store() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);

    writes_before = prefs.writes;
    app.ui_router.now_playing.volume_255 = 200u;
    app.ui_router.now_playing.volume_visible = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.volume_dirty, 1u);
    CHECK_EQ(prefs.writes, writes_before);

    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.volume_dirty, 0u);
    CHECK_EQ(prefs.writes, writes_before + 1u);
    CHECK_EQ(den_prefs_load_volume(&prefs, &volume), DEN_OK);
    CHECK_EQ(volume, 200u);
    return 0;
}

static int case_volume_write_failure_remains_dirty_for_retry(void)
{
    uint8_t old_saved;
    uint8_t volume = 0u;
    uint32_t faults;

    den_fake_time_reset();
    CHECK_EQ(den_time_init(den_fake_time_read), DEN_OK);
    fresh();
    if (open_store() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);

    old_saved = app.volume_saved;
    app.ui_router.now_playing.volume_255 = 200u;
    app.ui_router.now_playing.volume_visible = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.volume_dirty, 1u);

    tsm.fail_writes = UINT32_MAX;
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.volume_dirty, 1u);
    CHECK_EQ(app.volume_saved, old_saved);
    faults = app.prefs_faults;
    CHECK(faults != 0u);

    tsm.fail_writes = 0u;
    den_fake_time_advance(1000001u);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.volume_dirty, 0u);
    CHECK_EQ(app.volume_saved, 200u);
    CHECK_EQ(app.prefs_faults, faults);
    CHECK_EQ(den_prefs_load_volume(&prefs, &volume), DEN_OK);
    CHECK_EQ(volume, 200u);
    return 0;
}

struct flaky_source
{
    struct wav_source *inner;
    int fails_left;
    uint32_t attempts;
};

static int flaky_read(void *context, uint64_t offset, void *buffer,
                      size_t length)
{
    struct flaky_source *s = (struct flaky_source *)context;

    s->attempts++;
    if (s->fails_left > 0)
    {
        s->fails_left--;
        return -1;
    }
    return wav_read(s->inner, offset, buffer, length);
}

/* A transient read error retries twice before EOF is declared; a
 * persistent one still finishes cleanly after three attempts. */
static int case_refill_retries_transient_read_errors(void)
{
    static struct flaky_source flaky;
    uint32_t passes;
    uint32_t peak_elapsed;

    fresh();
    flaky.inner = &source;
    flaky.fails_left = 2;
    flaky.attempts = 0u;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                      flaky_read, &flaky, source.size),
             DEN_OK);
    passes = 0u;
    peak_elapsed = 0u;
    while ((bridge.running != 0u) && (passes < 20000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }
    CHECK_EQ(bridge.refused, 0u);
    CHECK(peak_elapsed > 0u);
    CHECK(flaky.attempts >= 3u);

    fresh();
    flaky.inner = &source;
    flaky.fails_left = 100;
    flaky.attempts = 0u;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                      flaky_read, &flaky, source.size),
             DEN_OK);
    passes = 0u;
    while ((bridge.started != 0u) && (passes < 2000u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(flaky.attempts, 3u);
    return 0;
}

/* Repeat All wraps from the original run, so a queue removal must take
 * the track out of that list as well. */
static int case_queue_remove_updates_repeat_all_list(void)
{
    struct index_fixture fx;
    den_model_track run[4];
    uint32_t i;
    int found_removed = 0;

    if (open_run_index(&fx, 10u) != 0)
        return 1;
    /* Records 3..6: run[0] carries the WAV format byte and is the good
     * track, as in the Repeat All wrap case above. */
    if (fill_run(run, 4u, 3u) != 0)
        return 1;
    map_source(run[0], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);
    CHECK_EQ(start_run(run, 4u, 0u), 0);
    CHECK_EQ(bridge.current, run[0]);

    app.ui_router.now_playing.queue_selected = 0u; /* model row 1 = run[1] */
    CHECK_EQ(den_playback_bridge_queue_remove(&bridge), 1);
    CHECK_EQ(bridge.orig_count, 3u);
    for (i = 0u; i < (uint32_t)bridge.orig_count; ++i)
    {
        if (bridge.orig_slots[i] == run[1])
            found_removed = 1;
    }
    CHECK_EQ(found_removed, 0);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 3u);

    /* Next walks the bad tail and wraps to run[0], never resurrecting
     * the removed run[1]. */
    den_playback_bridge_next(&bridge);
    CHECK_EQ(bridge.current, run[0]);
    CHECK_EQ(bridge.started, 1u);
    index_fixture_free(&fx);
    return 0;
}

/* Load the first album (records 20..29 in the 30-record fixture, tracks
 * ascending) through the library bridge's own service, and copy its rows
 * out in album order. The fixture's WAV rows are records 3 mod 7, so the
 * album's one good row is record 24. */
static int load_album_rows(den_model_track *rows, uint32_t max_rows,
                           uint32_t *out_count)
{
    uint32_t count;

    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    if (den_library_bridge_service(&lib) != 1)
        return 1;
    count = den_library_bridge_album_track_count(&lib);
    if ((count == 0u) || (count > max_rows))
        return 1;
    if (den_library_bridge_copy_album_tracks(&lib, 0u, rows, count) != count)
        return 1;
    *out_count = count;
    return 0;
}

static uint32_t first_wav_row(const den_model_track *rows, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
    {
        struct den_model_library_track_info info;

        if ((den_library_bridge_track_info(&lib, rows[i], &info) == 0)
            && (info.format == DEN_INDEX_FORMAT_WAV))
            return i;
    }
    return count;
}

/* Repeat All after a mid-list public selection wraps to the album's first
 * track, not to the chosen one: orig_slots is the whole album, so the
 * failure walk from the chosen (bad) track reaches the one good row
 * before it. A suffix orig would stop refused after the tail instead. */
static int case_repeat_all_wraps_to_album_start_from_mid_list_select(void)
{
    struct index_fixture fx;
    den_model_track rows[16];
    uint32_t count = 0u;
    uint32_t good;
    uint32_t at;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (load_album_rows(rows, 16u, &count) != 0)
        return 1;
    CHECK_EQ(count, 10u);
    good = first_wav_row(rows, count);
    CHECK(good < count);
    at = good + 1u;
    CHECK(at < count);
    map_source(rows[good], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    den_playback_bridge_select(&bridge, at);
    CHECK_EQ(bridge.orig_count, count);
    CHECK_EQ(bridge.current, rows[good]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.playing_number, good + 1u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), count - good);
    CHECK(s_attempts >= count);
    index_fixture_free(&fx);
    return 0;
}

/* Selecting the album's last track with Repeat All still wraps to the
 * list start: with a one-track suffix orig this stopped refused (the
 * Repeat One shape); with the full list it walks the wrap to the good
 * row. */
static int case_repeat_all_wraps_to_album_start_from_last_select(void)
{
    struct index_fixture fx;
    den_model_track rows[16];
    uint32_t count = 0u;
    uint32_t good;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (load_album_rows(rows, 16u, &count) != 0)
        return 1;
    CHECK_EQ(count, 10u);
    good = first_wav_row(rows, count);
    CHECK(good < count);
    CHECK(good + 1u < count);
    map_source(rows[good], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    den_playback_bridge_select(&bridge, count - 1u);
    CHECK_EQ(bridge.orig_count, count);
    CHECK_EQ(bridge.current, rows[good]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.playing_number, good + 1u);
    index_fixture_free(&fx);
    return 0;
}

/* Repeat Off from a mid-list selection tries the tail only: the good row
 * before the selection is never reached, and the run stops refused at
 * the list's end with the last row still queued. Orig still holds the
 * whole album. */
static int case_repeat_off_mid_list_select_stops_at_list_end(void)
{
    struct index_fixture fx;
    den_model_track rows[16];
    uint32_t count = 0u;
    uint32_t good;
    uint32_t at;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (load_album_rows(rows, 16u, &count) != 0)
        return 1;
    CHECK_EQ(count, 10u);
    good = first_wav_row(rows, count);
    CHECK(good < count);
    at = good + 1u;
    CHECK(at < count);
    map_source(rows[good], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_OFF),
             DEN_OK);

    den_playback_bridge_select(&bridge, at);
    CHECK_EQ(bridge.orig_count, count);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 1u);
    CHECK_EQ(s_attempts, count - at);
    index_fixture_free(&fx);
    return 0;
}

/* Repeat All after a mid-list playlist selection wraps to the playlist's
 * first track, exactly as for an album. */
static int case_repeat_all_wraps_to_playlist_start_from_mid_list_select(void)
{
    struct index_fixture fx;
    char data[2048];
    char path[128];
    den_model_track good_track;
    uint32_t len;
    uint32_t i;

    if (open_run_index(&fx, 30u) != 0)
        return 1;

    /* Records 20..29 in file order; record 24 (index 4) is the WAV. */
    len = (uint32_t)snprintf(data, sizeof data, "#EXTM3U\n");
    for (i = 20u; i < 30u; ++i)
    {
        uint32_t wrote;

        index_fixture_path(i, path, sizeof path);
        wrote = (uint32_t)snprintf(data + len, sizeof data - len, "%s\n",
                                   path);
        CHECK((wrote > 0u) && ((len + wrote) < sizeof data));
        len += wrote;
    }
    CHECK_EQ(den_library_bridge_add_playlist_m3u(&lib, "RepeatWrap", data,
                                                 len),
             DEN_OK);
    lib.playlist_loaded = 0u;
    app.ui_router.active = DEN_UI_SCREEN_PLAYLIST_DETAIL;
    app.playlists.selected = 0u;
    CHECK_EQ(den_library_bridge_service(&lib), 1);
    CHECK_EQ(den_library_bridge_playlist_track_count(&lib), 10u);

    good_track = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 24u);
    CHECK(good_track != DEN_MODEL_TRACK_NONE);
    map_source(good_track, &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    den_playback_bridge_select_playlist(&bridge, 5u);
    CHECK_EQ(bridge.orig_count, 10u);
    CHECK_EQ(bridge.current, good_track);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.playing_number, 5u);
    index_fixture_free(&fx);
    return 0;
}

/* With the full list in orig_slots the Repeat All bad-track budget is the
 * whole album even when the selection starts mid-list: every row is
 * tried exactly once (tail, wrap, head) before the run stops refused. */
static int case_repeat_all_mid_list_select_tries_whole_list_once(void)
{
    struct index_fixture fx;
    den_model_track rows[16];
    uint32_t count = 0u;
    uint32_t good;
    uint32_t at;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (load_album_rows(rows, 16u, &count) != 0)
        return 1;
    CHECK_EQ(count, 10u);
    good = first_wav_row(rows, count);
    CHECK(good < count);
    at = good + 1u;
    CHECK(at < count);
    /* Nothing is mapped: every source refuses. */
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    den_playback_bridge_select(&bridge, at);
    CHECK_EQ(bridge.orig_count, count);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.refused, 1u);
    CHECK_EQ(s_attempts, count);
    index_fixture_free(&fx);
    return 0;
}

/* A queue removal from a full-list selection takes the track out of the
 * whole list, and a shuffle toggle on/off around it restores the
 * remaining order exactly; the next wrap never resurrects the removed
 * track. */
static int case_repeat_all_list_survives_removal_and_shuffle_toggle(void)
{
    struct index_fixture fx;
    den_model_track rows[16];
    den_model_track got;
    uint32_t count = 0u;
    uint32_t good;
    uint32_t at;
    uint32_t i;
    int found_removed = 0;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (load_album_rows(rows, 16u, &count) != 0)
        return 1;
    CHECK_EQ(count, 10u);
    good = first_wav_row(rows, count);
    CHECK(good < count);
    at = good + 1u;
    CHECK(at < count);
    map_source(rows[good], &source);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL),
             DEN_OK);

    /* Mid-list selection wraps past the bad tail and plays the good row,
     * with the queue holding good..end of the album. */
    den_playback_bridge_select(&bridge, at);
    CHECK_EQ(bridge.current, rows[good]);
    CHECK_EQ(bridge.orig_count, count);
    CHECK_EQ(den_model_queue_count(&bridge.queue), count - good);

    /* Remove the upcoming row three below the playing one. */
    app.ui_router.now_playing.queue_selected = 2u;
    CHECK_EQ(den_playback_bridge_queue_remove(&bridge), 1);
    CHECK_EQ(bridge.orig_count, count - 1u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), count - good - 1u);
    for (i = 0u; i < bridge.orig_count; ++i)
    {
        if (bridge.orig_slots[i] == rows[good + 3u])
            found_removed = 1;
    }
    CHECK_EQ(found_removed, 0);

    /* Shuffle on permutes only the tail; the playing row stays. */
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.shuffle_seen, 1u);
    CHECK_EQ(den_model_queue_playing(&bridge.queue, &got), 1);
    CHECK_EQ(got, rows[good]);
    CHECK_EQ(den_model_queue_count(&bridge.queue), count - good - 1u);

    /* Shuffle off restores the remaining order exactly: good, good+1,
     * good+2, then good+4 on (good+3 was removed). */
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 0u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.shuffle_seen, 0u);
    for (i = 0u; i + good < count - 1u; ++i)
    {
        uint32_t want_row = good + i + ((i >= 3u) ? 1u : 0u);

        CHECK_EQ(den_model_queue_row(&bridge.queue, i, &got), 1);
        CHECK_EQ(got, rows[want_row]);
    }

    /* Next walks the shortened list and wraps to the good row again; the
     * removed track is not resurrected by the wrap. */
    den_playback_bridge_next(&bridge);
    CHECK_EQ(bridge.current, rows[good]);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.orig_count, count - 1u);
    index_fixture_free(&fx);
    return 0;
}

/* The final MP3 frame straddling the EOF refill tail is fed: 77 frames
 * at 1152 samples is 2011 ms at 44.1 kHz, over the 1985 ms a lost final
 * frame would report. */
static int case_mp3_final_frame_from_eof_tail(void)
{
    uint32_t i;
    uint32_t passes;
    uint32_t peak_elapsed;

    fresh();
    memset(&s_mp3_large, 0, sizeof s_mp3_large);
    for (i = 0u; i < 77u; ++i)
    {
        uint32_t off = i * 1044u;

        s_mp3_large.bytes[off] = 0xFFu;
        s_mp3_large.bytes[off + 1u] = 0xFBu;
        s_mp3_large.bytes[off + 2u] = 0xE0u;
        s_mp3_large.bytes[off + 3u] = 0x00u;
    }
    s_mp3_large.size = 77u * 1044u;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_MP3,
                                      mp3_large_read, &s_mp3_large,
                                      s_mp3_large.size),
             DEN_OK);
    passes = 0u;
    peak_elapsed = 0u;
    while ((bridge.started != 0u) && (passes < 40000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak_elapsed)
            peak_elapsed = elapsed;
        ++passes;
    }
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.started, 0u);
    CHECK(peak_elapsed >= 2000u);
    return 0;
}

/* Wave 3B: a burst reads the file into the 32 MiB ring and completes
 * (bursts increments, disk may sleep); the watermark boundaries are the
 * 4 MiB low / 28 MiB high marks, driven directly on the bridge fields. */
static int case_prefetch_burst_fills_and_disk_sleeps(void)
{
    uint32_t passes = 0u;

    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    while ((bridge.prefetch_bursts == 0u) && (passes < 2000u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(bridge.prefetch_bursts >= 1u);
    CHECK(bridge.prefetch_reads >= 1u);
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 1u);
    CHECK_EQ(den_playback_bridge_is_playing(&bridge),
             (bridge.running != 0u) ? 1u : 0u);

    /* Watermark boundaries, field-driven: sleeper at/above LOW once the
     * burst has stopped, awake below LOW, awake while filling. */
    fresh();
    bridge.started = 1u;
    bridge.running = 1u;
    bridge.prefetch_segment_count = 1u;
    bridge.prefetch_segments[0].valid = 1u;
    bridge.prefetch_segments[0].eof = 0u;
    bridge.prefetch_filling = 0u;
    bridge.prefetch_buffered_bytes = DEN_PLAYBACK_PREFETCH_HIGH;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 1u);
    bridge.prefetch_buffered_bytes = DEN_PLAYBACK_PREFETCH_LOW;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 1u);
    bridge.prefetch_buffered_bytes = DEN_PLAYBACK_PREFETCH_LOW - 1u;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 0u);
    bridge.prefetch_filling = 1u;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 0u);
    CHECK_EQ(den_playback_bridge_needs_cpu_boost(&bridge), 1u);
    /* Pausing partway through a burst must not keep the drive awake. */
    bridge.running = 0u;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 1u);
    CHECK_EQ(den_playback_bridge_needs_cpu_boost(&bridge), 0u);
    bridge.running = 1u;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 0u);
    /* All queued EOF: the disk sleeps even with nothing buffered. */
    bridge.prefetch_filling = 0u;
    bridge.prefetch_segments[0].eof = 1u;
    bridge.prefetch_no_next = 1u;
    bridge.prefetch_buffered_bytes = 0u;
    CHECK_EQ(den_playback_bridge_disk_can_sleep(&bridge), 1u);
    /* Boost falls away when stopped with a full decode ring. */
    bridge.running = 0u;
    bridge.prefetch_segments[0].eof = 0u;
    bridge.prefetch_no_next = 0u;
    CHECK_EQ(den_playback_bridge_needs_cpu_boost(&bridge), 0u);
    CHECK_EQ(den_playback_bridge_is_playing(NULL), 0u);
    CHECK_EQ(den_playback_bridge_disk_can_sleep(NULL), 0u);
    return 0;
}

/* Wave 3B: multi-track lookahead reads track 2 into the same burst, so
 * the track 1 -> 2 transition itself reads zero further bytes. */
static int case_gapless_lookahead_reads_ahead_in_the_burst(void)
{
    struct index_fixture fx;
    den_model_track run[2];
    uint32_t passes = 0u;
    uint32_t transition_second_reads = 0u;
    uint32_t transition_total_reads = 0u;
    uint32_t after_total_reads;
    uint32_t i;

    if (open_gapless_run(&fx, run, DEN_INDEX_FORMAT_WAV) != 0)
        return 1;
    big_wav_build_rate(&s_gap_second, 44100u);

    CHECK_EQ(start_run(run, 2u, 0u), 0);
    /* Let the burst read track 2 (80,044 bytes: one 64 KiB chunk plus the
     * remainder) while track 1 is still the playing row. */
    while ((passes < 2000u) && (s_gap_second.reads < 2u)
           && (bridge.current == run[0]))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(s_gap_second.reads >= 2u);
    CHECK_EQ(bridge.current, run[0]);

    while ((passes < 20000u) && (bridge.current != run[1]))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK_EQ(bridge.current, run[1]);
    transition_second_reads = s_gap_second.reads;
    transition_total_reads = source.reads + s_gap_second.reads;
    CHECK_EQ(transition_second_reads, 2u);

    /* Track 2 now plays out of the RAM ring. Its first window refill runs
     * the bounded ReplayGain metadata scan once (the data chunk extends
     * past the first window, so header_needs_more asks for it); once that
     * scan is done, further passes and window refills read no more from
     * storage. */
    for (i = 0u; (i < 30u) && (bridge.rg_scanned == 0u); ++i)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.rg_scanned, 1u);
    after_total_reads = source.reads + s_gap_second.reads;
    CHECK(after_total_reads >= transition_total_reads);
    for (i = 0u; i < 30u; ++i)
        den_playback_bridge_service(&bridge);
    {
        uint32_t settled_reads = source.reads + s_gap_second.reads;

        CHECK_EQ(settled_reads, after_total_reads);
    }

    index_fixture_free(&fx);
    return 0;
}

/* Wave 3B: selecting from a loaded album copies the window starting at
 * the chosen track (Contract C count/copy), row 0 at the selection. */
static int case_select_copies_window_from_chosen_track(void)
{
    struct index_fixture fx;
    den_model_track chosen;

    if (open_run_index(&fx, 30u) != 0)
        return 1;

    app.ui_router.active = DEN_UI_SCREEN_ALBUM_INFO;
    CHECK_EQ(den_library_bridge_service(&lib), 1);

    /* Find the loaded album's WAV-format row through Contract C itself:
     * copy each row out and ask the library for its format. (The
     * fixture's WAV rows are the records whose index is 3 mod 7.) */
    chosen = DEN_MODEL_TRACK_NONE;
    {
        uint32_t at = 0u;
        uint32_t album_count =
            den_library_bridge_album_track_count(&lib);

        CHECK(album_count > 0u);
        for (; at < album_count; ++at)
        {
            struct den_model_library_track_info info;
            den_model_track row_track = DEN_MODEL_TRACK_NONE;

            CHECK_EQ(den_library_bridge_copy_album_tracks(&lib, at,
                                                          &row_track, 1u),
                     1u);
            CHECK_EQ(den_library_bridge_track_info(&lib, row_track, &info),
                     0);
            if (info.format == DEN_INDEX_FORMAT_WAV)
            {
                chosen = row_track;
                break;
            }
        }
        CHECK(chosen != DEN_MODEL_TRACK_NONE);
        map_source(chosen, &source);

        den_playback_bridge_select(&bridge, at);
        CHECK_EQ(bridge.current, chosen);
        CHECK_EQ(bridge.started, 1u);
        CHECK_EQ(bridge.playing_number, at + 1u);
        /* Orig keeps the whole album (Repeat All wraps to its first
         * track); the queue is the window from the chosen track on. */
        CHECK_EQ(bridge.orig_count, album_count);
        CHECK_EQ(den_model_queue_count(&bridge.queue), album_count - at);
    }

    /* Past the loaded album is a no-op, not a clamp to the last row. */
    den_playback_bridge_select(&bridge, 99u);
    CHECK_EQ(bridge.current, chosen);

    index_fixture_free(&fx);
    return 0;
}

/* Wave 3B: the queue UI materialises only a 32-row window around
 * `queue_first` (queue_base/queue_window), and rows past 128 — up to
 * row 499 here — are reachable without clamping. */
static int case_long_queue_ui_window_and_row_499(void)
{
    struct index_fixture fx;
    den_model_track run[30];
    den_model_track w0;
    uint32_t i;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (fill_run(run, 30u, 0u) != 0)
        return 1;
    w0 = run[3]; /* the WAV-format record: the mapped, playable one */
    map_source(w0, &source);

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, w0, 0u),
             1);
    for (i = 0u; i < 30u; ++i)
    {
        if (run[i] != w0)
        {
            CHECK_EQ(den_playback_bridge_queue_play_or_append_track(
                         &bridge, run[i], 0u),
                     1);
        }
    }
    CHECK_EQ(den_model_queue_count(&bridge.queue), 30u);

    /* 29 upcoming rows fit one window whole: base 0, window = upcoming. */
    app.ui_router.now_playing.queue_first = 10u;
    app.ui_router.now_playing.queue_selected = 12u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&bridge), 1);
    CHECK_EQ(den_playback_bridge_queue_drop(&bridge), 1);
    CHECK_EQ(app.ui_router.now_playing.queue_count, 29u);
    CHECK_EQ(app.ui_router.now_playing.queue_base, 0u);
    CHECK_EQ(app.ui_router.now_playing.queue_window, 29u);
    CHECK(strcmp(bridge.ui_queue_nums[0], "02") == 0);

    /* Grow past 32 upcoming rows with the playable track, then window
     * around first=40: exactly 32 rows materialise. */
    for (i = 30u; i < 70u; ++i)
    {
        CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, w0,
                                                                0u),
                 1);
    }
    CHECK_EQ(den_model_queue_count(&bridge.queue), 70u);
    app.ui_router.now_playing.queue_first = 40u;
    app.ui_router.now_playing.queue_selected = 45u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&bridge), 1);
    CHECK_EQ(den_playback_bridge_queue_drop(&bridge), 1);
    CHECK_EQ(app.ui_router.now_playing.queue_count, 69u);
    /* The sync normalises the top to the selection's screen (first=42
     * for selected=45), and base = min(first, 69-32) = 37: the window
     * backfills to [37, 69) so it always holds 32 rows to the run's end. */
    CHECK_EQ(app.ui_router.now_playing.queue_first, 42u);
    CHECK_EQ(app.ui_router.now_playing.queue_base, 37u);
    CHECK_EQ(app.ui_router.now_playing.queue_window,
             DEN_PLAYBACK_UI_QUEUE_WINDOW);
    CHECK(strcmp(bridge.ui_queue_nums[0], "39") == 0);

    /* Row 499 (0-based model row 499, UI selected 498 of upcoming) plays:
     * no 128-row clamp anywhere in the path. */
    for (i = 70u; i < 600u; ++i)
    {
        CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, w0,
                                                                0u),
                 1);
    }
    CHECK_EQ(den_model_queue_count(&bridge.queue), 600u);
    app.ui_router.now_playing.queue_selected = 498u;
    app.ui_router.now_playing.queue_first = 480u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&bridge), 1);
    CHECK_EQ(den_playback_bridge_queue_drop(&bridge), 1);
    /* Selected 498 sits 18 rows below the stale top 480 — more than
     * one 4-row screen — so the sync normalises first to 495 and
     * base = min(495, 599-32) = 495. */
    CHECK_EQ(app.ui_router.now_playing.queue_first, 495u);
    CHECK_EQ(app.ui_router.now_playing.queue_base, 495u);
    CHECK_EQ(app.ui_router.now_playing.queue_window,
             DEN_PLAYBACK_UI_QUEUE_WINDOW);
    CHECK(strcmp(bridge.ui_queue_nums[0], "497") == 0);
    CHECK_EQ(den_playback_bridge_queue_play_from(&bridge), 1);
    CHECK_EQ(bridge.playing_number, 500u);
    CHECK_EQ(den_model_queue_count(&bridge.queue), 101u);
    CHECK_EQ(bridge.current, w0);

    index_fixture_free(&fx);
    return 0;
}

/* The Queue view's wheel walks queue_selected/queue_first across the whole
 * run, past the materialised 32-row window, and the draw reads rows through
 * queue_base/queue_window — a row outside the window draws blank. Scrolling
 * to row 45 of a 60-track queue must re-base the window around the selection
 * so the rows around row 45 are materialised, not NULL. */
static int case_queue_scroll_rebases_window_past_row_32(void)
{
    struct index_fixture fx;
    den_model_track run[60];
    den_model_track w0;
    den_ui_now_playing *np = &app.ui_router.now_playing;
    uint32_t i;

    if (open_run_index(&fx, 60u) != 0)
        return 1;
    if (fill_run(run, 60u, 0u) != 0)
        return 1;
    w0 = run[3]; /* the WAV-format record: the mapped, playable one */
    map_source(w0, &source);

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&bridge, w0, 0u),
             1);
    for (i = 0u; i < 60u; ++i)
    {
        if (run[i] != w0)
        {
            CHECK_EQ(den_playback_bridge_queue_play_or_append_track(
                         &bridge, run[i], 0u),
                     1);
        }
    }
    CHECK_EQ(den_model_queue_count(&bridge.queue), 60u);
    CHECK_EQ(np->queue_count, 59u);
    CHECK_EQ(np->queue_base, 0u);
    CHECK_EQ(np->queue_window, DEN_PLAYBACK_UI_QUEUE_WINDOW);

    /* The Queue view is in front and the wheel has walked the selection to
     * row 45, outside the materialised [0, 32) window. */
    app.ui_router.active = DEN_UI_SCREEN_NOW_PLAYING;
    np->view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    np->queue_selected = 45u;
    np->queue_first = 42u;

    /* One service pass re-bases the window around the selection. */
    den_playback_bridge_service(&bridge);

    /* Row 45 and its screen neighbours now lie inside the window, so
     * now_playing_queue_at's own rule (idx within [base, base + window))
     * answers a materialised row instead of NULL. */
    CHECK(np->queue_base <= 45u);
    CHECK(45u < np->queue_base + np->queue_window);
    CHECK(np->queue != NULL);
    for (i = 42u; i <= 48u; ++i)
    {
        uint32_t local = i - np->queue_base;

        CHECK(local < np->queue_window);
        CHECK(np->queue[local].title != NULL);
    }
    /* The window really re-materialised: row 45's label is its run number,
     * 47 (base + local + 2). */
    CHECK(strcmp(bridge.ui_queue_nums[45u - np->queue_base], "47") == 0);

    /* Parked inside the window, further passes leave it alone. */
    {
        uint32_t base = np->queue_base;
        uint32_t window = np->queue_window;

        den_playback_bridge_service(&bridge);
        CHECK_EQ(np->queue_base, base);
        CHECK_EQ(np->queue_window, window);
    }

    index_fixture_free(&fx);
    return 0;
}

/* A paused FLAC seek still returns DEN_ERR_BUSY — the landing frame only
 * arrives once playback resumes — but the clock must not freeze: the target
 * is mirrored into the model and the Now Playing clock at once, so repeated
 * Next/Prev scrubs advance the elapsed time and the progress bar while
 * paused. */
static int case_paused_flac_scrub_advances_the_clock(void)
{
    struct flac_source stream;

    fresh();
    flac_build_22050_frames(&stream, 64u);
    stream.bytes[18] = 0x0Bu;
    stream.bytes[19] = 0xB8u;
    stream.bytes[20] = 0x02u; /* STREAMINFO rate 48,000 */
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_FLAC,
                                      flac_read, &stream, stream.size),
             DEN_OK);
    for (uint32_t pass = 0u; pass < 20u && bridge.sample_rate == 0u; ++pass)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.sample_rate, 48000u);

    /* Pause through the UI's play bit, as the device does. */
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(bridge.started, 1u);

    /* A current track and a long duration, so the clock and the progress
     * bar have something to publish across repeated 2 s scrubs. */
    bridge.current = 1u;
    bridge.duration_ms = 341000u;

    /* The seek still waits for the landing frame, but the paused clock
     * moves to the target now. */
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 150000u), DEN_ERR_BUSY);
    CHECK_EQ(bridge.seek_waiting_for_frame, 1u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 150000u);
    CHECK_EQ(app.ui_router.now_playing.progress_255, 112u);

    /* Consecutive scrubs keep advancing the paused clock and the bar. */
    den_playback_bridge_scrub_step(&bridge, 1, 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 152000u);
    CHECK_EQ(app.ui_router.now_playing.progress_255, 113u);
    den_playback_bridge_scrub_step(&bridge, 1, 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 154000u);
    den_playback_bridge_scrub_step(&bridge, -1, 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 152000u);
    CHECK_EQ(app.ui_router.now_playing.progress_255, 113u);
    return 0;
}

static int case_room_saves_coalesce(void)
{
    struct index_fixture fixture;
    den_prefs_room_record saved;
    den_model_track tracks[DEN_PREFS_ROOM_MAX_TRACKS];
    CHECK_EQ(open_run_index(&fixture, 150u), 0);
    CHECK_EQ(open_store(), 0);
    den_fake_time_reset();
    CHECK_EQ(den_time_init(den_fake_time_read), DEN_OK);
    CHECK_EQ(den_playback_bridge_switch_room(&bridge, 1u), DEN_OK);
    CHECK_EQ(fill_run(tracks, DEN_PREFS_ROOM_MAX_TRACKS, 0u), 0);
    CHECK_EQ(den_model_queue_set(&bridge.queue, tracks, DEN_PREFS_ROOM_MAX_TRACKS), 1);
    uint32_t before = prefs.writes;
    den_playback_bridge_save_queue(&bridge);
    CHECK_EQ(prefs.writes, before + 1u);

    uint64_t index_probes = lib.cache.hits + lib.cache.misses;
    for (uint32_t i = 0u; i < 100u; ++i)
        den_playback_bridge_save_queue(&bridge);
    CHECK_EQ(prefs.writes, before + 1u);
    CHECK_EQ(lib.cache.hits + lib.cache.misses, index_probes);

    for (uint8_t vol = 100u; vol < 110u; ++vol)
    {
        den_ui_router_set_volume(&app.ui_router, vol, 1u);
        den_playback_bridge_service_room(&bridge);
        den_fake_time_advance(100000u);
    }
    CHECK_EQ(prefs.writes, before + 1u);
    den_fake_time_advance(900000u);
    den_playback_bridge_service_room(&bridge);
    CHECK_EQ(prefs.writes, before + 2u);
    CHECK_EQ(lib.cache.hits + lib.cache.misses, index_probes);
    CHECK_EQ(den_prefs_load_room(&prefs, 1u, &saved), DEN_OK);
    CHECK_EQ(saved.volume, 109u);
    CHECK_EQ(saved.count, DEN_PREFS_ROOM_MAX_TRACKS);

    /* Explicit saves flush a pending adjustment before its debounce deadline. */
    den_ui_router_set_volume(&app.ui_router, 111u, 1u);
    den_playback_bridge_service_room(&bridge);
    den_playback_bridge_save_queue(&bridge);
    CHECK_EQ(prefs.writes, before + 3u);
    CHECK_EQ(den_prefs_load_room(&prefs, 1u, &saved), DEN_OK);
    CHECK_EQ(saved.volume, 111u);
    /* The room switch also flushes pending settings. */
    den_ui_router_set_volume(&app.ui_router, 112u, 1u);
    den_playback_bridge_service_room(&bridge);
    CHECK_EQ(den_playback_bridge_switch_room(&bridge, 2u), DEN_OK);
    CHECK_EQ(prefs.writes, before + 5u);
    CHECK_EQ(den_prefs_load_room(&prefs, 1u, &saved), DEN_OK);
    CHECK_EQ(saved.volume, 112u);
    index_fixture_free(&fixture);
    return 0;
}

/* Wave 3B: the saved queue round-trips at the 1,024-track prefs ceiling. */
static int case_queue_prefs_roundtrip_at_1024_tracks(void)
{
    struct index_fixture fx;
    static den_model_track many[DEN_PREFS_QUEUE_MAX_TRACKS];
    static den_prefs_queue_record rec_out;
    den_model_track w0;
    uint32_t i;

    if (open_run_index(&fx, 30u) != 0)
        return 1;
    if (open_store() != 0)
    {
        index_fixture_free(&fx);
        return 1;
    }
    w0 = den_library_bridge_find_by_hash(&lib, 0x100001003ULL);
    CHECK(w0 != DEN_MODEL_TRACK_NONE);
    map_source(w0, &source);

    for (i = 0u; i < DEN_PREFS_QUEUE_MAX_TRACKS; ++i)
    {
        many[i] = w0;
        bridge.orig_slots[i] = w0;
    }
    bridge.orig_count = DEN_PREFS_QUEUE_MAX_TRACKS;
    CHECK_EQ(den_model_queue_set(&bridge.queue, many,
                                 DEN_PREFS_QUEUE_MAX_TRACKS),
             1);
    bridge.current = w0;
    bridge.playing_number = 1u;

    den_playback_bridge_save_queue(&bridge);
    CHECK_EQ(den_prefs_load_queue(&prefs, &rec_out), DEN_OK);
    CHECK_EQ(rec_out.count, (uint16_t)DEN_PREFS_QUEUE_MAX_TRACKS);
    CHECK_EQ(rec_out.hashes[DEN_PREFS_QUEUE_MAX_TRACKS - 1u],
             0x100001003ULL);

    /* Clear the in-memory run, then restore it whole from the store. */
    den_playback_bridge_stop(&bridge);
    (void)den_model_queue_clear(&bridge.queue);
    for (i = 0u; i < DEN_PLAYBACK_QUEUE_ROWS; ++i)
    {
        bridge.slots[i] = DEN_MODEL_TRACK_NONE;
        bridge.orig_slots[i] = DEN_MODEL_TRACK_NONE;
    }
    bridge.orig_count = 0u;
    bridge.current = DEN_MODEL_TRACK_NONE;

    den_playback_bridge_restore_queue(&bridge);
    CHECK_EQ(den_model_queue_count(&bridge.queue),
             DEN_PREFS_QUEUE_MAX_TRACKS);
    CHECK_EQ(bridge.orig_count, DEN_PREFS_QUEUE_MAX_TRACKS);
    CHECK_EQ(bridge.slots[0], w0);
    CHECK_EQ(bridge.slots[DEN_PREFS_QUEUE_MAX_TRACKS - 1u], w0);
    CHECK_EQ(bridge.running, 0u); /* restored paused, as before */

    index_fixture_free(&fx);
    return 0;
}

/* USB saves the queue before stop appends a newer spoken resume. Restore must
 * treat the queue elapsed as a fallback, not overwrite that newer record —
 * including a newer zero, which also has to clear the pending queue seek. */
static int case_restore_spoken_resume_is_newer_than_queue_elapsed(void)
{
    struct index_fixture fx;
    struct den_model_library_track_info info;
    den_model_track track;
    den_model_track row[1];
    den_prefs_queue_record saved;

    if (open_run_index_shape(&fx, 30u, 3u) != 0)
        return 1;
    if (open_store() != 0)
    {
        index_fixture_free(&fx);
        return 1;
    }
    track = den_library_bridge_find_by_hash(&lib, 0x100001003ULL);
    CHECK(track != DEN_MODEL_TRACK_NONE);
    map_source(track, &source);
    CHECK_EQ(den_library_bridge_track_info(&lib, track, &info), 0);
    row[0] = track;
    CHECK_EQ(den_model_queue_set(&bridge.queue, row, 1u), 1);
    bridge.current = track;
    bridge.current_spoken = 1u;
    bridge.current_hash = info.content_hash;
    bridge.duration_ms = info.duration_ms;

    (void)den_model_playback_seek(&bridge.playback, 100u);
    den_playback_bridge_save_queue(&bridge);
    CHECK_EQ(den_prefs_load_queue(&prefs, &saved), DEN_OK);
    CHECK_EQ(saved.elapsed_ms, 100u);
    (void)den_model_playback_seek(&bridge.playback, 500u);
    den_playback_bridge_stop(&bridge); /* appends the newer 500 ms resume */

    den_playback_bridge_restore_queue(&bridge);
    CHECK_EQ(bridge.current_spoken, 1u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 500u);
    CHECK_EQ(bridge.pending_seek_ms, 500u);

    /* A zero resume is a real newer position, not an absent record. */
    (void)den_model_playback_seek(&bridge.playback, 700u);
    den_playback_bridge_save_queue(&bridge);
    CHECK_EQ(den_prefs_load_queue(&prefs, &saved), DEN_OK);
    CHECK_EQ(saved.elapsed_ms, 700u);
    (void)den_model_playback_seek(&bridge.playback, 0u);
    den_playback_bridge_stop(&bridge); /* appends the newer zero resume */
    den_playback_bridge_restore_queue(&bridge);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 0u);
    CHECK_EQ(bridge.pending_seek_ms, 0u);

    index_fixture_free(&fx);
    return 0;
}

/* A WAV whose id3 chunk carries a 70 KB APIC frame before the
 * REPLAYGAIN_TRACK_GAIN TXXX: the tag sits beyond the first 64 KiB window, so
 * the bounded extra metadata scan must find it and apply it to the equaliser. */
struct big_rg_wav_source
{
    uint8_t bytes[90000];
    uint32_t size;
};

static struct big_rg_wav_source s_big_rg;

static void put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)((value >> 16) & 0xFFu);
    p[2] = (uint8_t)((value >> 8) & 0xFFu);
    p[3] = (uint8_t)(value & 0xFFu);
}

/* ID3v2 tag size: synchsafe (7 bits per byte), unlike v2.3 frame lengths. */
static void put_synchsafe32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)((value >> 21) & 0x7Fu);
    p[1] = (uint8_t)((value >> 14) & 0x7Fu);
    p[2] = (uint8_t)((value >> 7) & 0x7Fu);
    p[3] = (uint8_t)(value & 0x7Fu);
}

static int big_rg_wav_read(void *context, uint64_t offset, void *buffer,
                           size_t length)
{
    struct big_rg_wav_source *s = (struct big_rg_wav_source *)context;

    if ((offset > (uint64_t)s->size)
        || ((uint64_t)length > (uint64_t)s->size - offset))
        return -1;
    memcpy(buffer, s->bytes + (size_t)offset, length);
    return 0;
}

static int case_rg_tag_beyond_64k_still_applies(void)
{
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-6.00 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t apic_body = 70000u;
    uint32_t tag_size = 10u + apic_body + 10u + tlen;
    uint32_t id3_total = 10u + tag_size;
    uint32_t id3_padded = (id3_total + 1u) & ~1u;
    uint32_t pos = 36u;
    uint32_t frame;
    uint32_t txxx_at;
    uint32_t passes = 0u;
    uint32_t i;

    memset(&s_big_rg, 0, sizeof s_big_rg);
    memcpy(s_big_rg.bytes, "RIFF", 4u);
    memcpy(s_big_rg.bytes + 8, "WAVE", 4u);
    memcpy(s_big_rg.bytes + 12, "fmt ", 4u);
    put32(s_big_rg.bytes + 16, 16u);
    put16(s_big_rg.bytes + 20, 1u);
    put16(s_big_rg.bytes + 22, 2u);
    put32(s_big_rg.bytes + 24, 44100u);
    put32(s_big_rg.bytes + 28, 176400u);
    put16(s_big_rg.bytes + 32, 4u);
    put16(s_big_rg.bytes + 34, 16u);

    memcpy(s_big_rg.bytes + pos, "id3 ", 4u);
    put32(s_big_rg.bytes + pos + 4u, id3_total);
    pos += 8u;
    memcpy(s_big_rg.bytes + pos, "ID3\x03\x00\x00", 6u);
    put_synchsafe32(s_big_rg.bytes + pos + 6u, tag_size); /* synchsafe; frames stay BE32 */
    frame = pos + 10u;
    memcpy(s_big_rg.bytes + frame, "APIC", 4u);
    put_be32(s_big_rg.bytes + frame + 4u, apic_body);
    txxx_at = frame + 10u + apic_body;
    memcpy(s_big_rg.bytes + txxx_at, "TXXX", 4u);
    put_be32(s_big_rg.bytes + txxx_at + 4u, tlen);
    memcpy(s_big_rg.bytes + txxx_at + 10u, txxx, tlen);
    pos += id3_padded;

    memcpy(s_big_rg.bytes + pos, "data", 4u);
    put32(s_big_rg.bytes + pos + 4u, TEST_DATA_BYTES);
    pos += 8u;
    for (i = 0u; i < TEST_FRAMES; ++i)
    {
        put16(s_big_rg.bytes + pos + i * 4u, (uint16_t)(i & 0x7FFFu));
        put16(s_big_rg.bytes + pos + i * 4u + 2u,
              (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    s_big_rg.size = pos + TEST_DATA_BYTES;
    put32(s_big_rg.bytes + 4u, s_big_rg.size - 8u);

    fresh();
    CHECK_EQ(den_ui_router_set_replaygain(&app.ui_router, DEN_UI_RG_TRACK),
             DEN_OK);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                      big_rg_wav_read, &s_big_rg,
                                      s_big_rg.size),
             DEN_OK);
    while ((passes < 20000u) && (bridge.running != 0u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.track_rg.has_track, 1u);
    CHECK_EQ(bridge.track_rg.track_db_x100, -600);
    CHECK_EQ(bridge.eq.replaygain_on, 1u);
    return 0;
}

/* A WAV whose data chunk comes before its id3 chunk, with the data nearly 70
 * KiB so the tag header starts beyond the first 64 KiB window. The bridge
 * must ask for the bounded stream scan, skip the data by chunk size, and
 * apply the REPLAYGAIN_TRACK_GAIN TXXX. */
static int case_rg_wav_after_data_beyond_64k(void)
{
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-6.00 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t tag_body = 10u + tlen;
    uint32_t data_len = 70000u;
    uint32_t pos = 36u;
    uint32_t tag_at;
    uint32_t frame;
    uint32_t passes = 0u;
    uint32_t i;

    memset(&s_big_rg, 0, sizeof s_big_rg);
    memcpy(s_big_rg.bytes, "RIFF", 4u);
    memcpy(s_big_rg.bytes + 8, "WAVE", 4u);
    memcpy(s_big_rg.bytes + 12, "fmt ", 4u);
    put32(s_big_rg.bytes + 16, 16u);
    put16(s_big_rg.bytes + 20, 1u);
    put16(s_big_rg.bytes + 22, 2u);
    put32(s_big_rg.bytes + 24, 44100u);
    put32(s_big_rg.bytes + 28, 176400u);
    put16(s_big_rg.bytes + 32, 4u);
    put16(s_big_rg.bytes + 34, 16u);

    memcpy(s_big_rg.bytes + pos, "data", 4u);
    put32(s_big_rg.bytes + pos + 4u, data_len);
    pos += 8u;
    for (i = 0u; i < (data_len / 4u); ++i)
    {
        put16(s_big_rg.bytes + pos + i * 4u, (uint16_t)(i & 0x7FFFu));
        put16(s_big_rg.bytes + pos + i * 4u + 2u,
              (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    pos += data_len;

    memcpy(s_big_rg.bytes + pos, "id3 ", 4u);
    put32(s_big_rg.bytes + pos + 4u, 10u + tag_body);
    pos += 8u;
    tag_at = pos;
    memcpy(s_big_rg.bytes + tag_at, "ID3\x03\x00\x00", 6u);
    put_be32(s_big_rg.bytes + tag_at + 6u, tag_body);
    frame = tag_at + 10u;
    memcpy(s_big_rg.bytes + frame, "TXXX", 4u);
    put_be32(s_big_rg.bytes + frame + 4u, tlen);
    memcpy(s_big_rg.bytes + frame + 10u, txxx, tlen);
    pos = tag_at + 10u + tag_body + ((10u + tag_body) & 1u);
    s_big_rg.size = pos;
    put32(s_big_rg.bytes + 4u, s_big_rg.size - 8u);

    fresh();
    CHECK_EQ(den_ui_router_set_replaygain(&app.ui_router, DEN_UI_RG_TRACK),
             DEN_OK);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                      big_rg_wav_read, &s_big_rg,
                                      s_big_rg.size),
             DEN_OK);
    while ((passes < 20000u) && (bridge.running != 0u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.rg_scanned, 1u);
    CHECK_EQ(bridge.track_rg.has_track, 1u);
    CHECK_EQ(bridge.track_rg.track_db_x100, -600);
    CHECK_EQ(bridge.eq.replaygain_on, 1u);
    return 0;
}

/* A WAV whose data chunk ends exactly at the 64 KiB window boundary, with the
 * id3 chunk carrying REPLAYGAIN_TRACK_GAIN starting immediately after it. The
 * first window ends on a chunk boundary, but the declared RIFF size says more
 * chunks follow, so the bounded stream scan must still run and apply the tag. */
static int case_rg_wav_data_ends_at_window_boundary(void)
{
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-6.00 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t tag_body = 10u + tlen;
    uint32_t data_len = 65536u - 44u; /* data body spans [44, 65536) */
    uint32_t pos = 36u;
    uint32_t tag_at;
    uint32_t frame;
    uint32_t passes = 0u;
    uint32_t i;

    memset(&s_big_rg, 0, sizeof s_big_rg);
    memcpy(s_big_rg.bytes, "RIFF", 4u);
    memcpy(s_big_rg.bytes + 8, "WAVE", 4u);
    memcpy(s_big_rg.bytes + 12, "fmt ", 4u);
    put32(s_big_rg.bytes + 16, 16u);
    put16(s_big_rg.bytes + 20, 1u);
    put16(s_big_rg.bytes + 22, 2u);
    put32(s_big_rg.bytes + 24, 44100u);
    put32(s_big_rg.bytes + 28, 176400u);
    put16(s_big_rg.bytes + 32, 4u);
    put16(s_big_rg.bytes + 34, 16u);

    memcpy(s_big_rg.bytes + pos, "data", 4u);
    put32(s_big_rg.bytes + pos + 4u, data_len);
    pos += 8u;
    for (i = 0u; i < (data_len / 4u); ++i)
    {
        put16(s_big_rg.bytes + pos + i * 4u, (uint16_t)(i & 0x7FFFu));
        put16(s_big_rg.bytes + pos + i * 4u + 2u,
              (uint16_t)(0x7FFFu - (i & 0x7FFFu)));
    }
    pos += data_len;
    CHECK_EQ(pos, 65536u);

    memcpy(s_big_rg.bytes + pos, "id3 ", 4u);
    put32(s_big_rg.bytes + pos + 4u, 10u + tag_body);
    pos += 8u;
    tag_at = pos;
    memcpy(s_big_rg.bytes + tag_at, "ID3\x03\x00\x00", 6u);
    put_be32(s_big_rg.bytes + tag_at + 6u, tag_body);
    frame = tag_at + 10u;
    memcpy(s_big_rg.bytes + frame, "TXXX", 4u);
    put_be32(s_big_rg.bytes + frame + 4u, tlen);
    memcpy(s_big_rg.bytes + frame + 10u, txxx, tlen);
    pos = tag_at + 10u + tag_body + ((10u + tag_body) & 1u);
    s_big_rg.size = pos;
    put32(s_big_rg.bytes + 4u, s_big_rg.size - 8u);

    fresh();
    CHECK_EQ(den_ui_router_set_replaygain(&app.ui_router, DEN_UI_RG_TRACK),
             DEN_OK);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                      big_rg_wav_read, &s_big_rg,
                                      s_big_rg.size),
             DEN_OK);
    while ((passes < 20000u) && (bridge.running != 0u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.rg_scanned, 1u);
    CHECK_EQ(bridge.track_rg.has_track, 1u);
    CHECK_EQ(bridge.track_rg.track_db_x100, -600);
    CHECK_EQ(bridge.eq.replaygain_on, 1u);
    return 0;
}

/* --- MP3 seek anchors are DEN_INDEX_SEEK_ANCHORS - 1 intervals ----------
 *
 * The writer's table is endpoint-inclusive: anchor k is the frame at
 * fraction k/11 of the file, anchor 11 the last frame (the companion's
 * MP3SeekTableBuilder picks slot * lastIndex / (anchorCount - 1)). The
 * bridge must therefore divide the track into eleven intervals, not
 * twelve. The fixture's own seek values (record * 1000 + anchor * 83)
 * are replaced in memory with a known CBR-shaped table a_k = k * 7000
 * inside a 80388-byte synthetic MP3 (the s_mp3_large shape above), and
 * record 7's duration is set to 180000 ms. Record 8 has no seek table
 * (stride 7) and keeps the proportional fallback.
 *
 * Halfway between anchors 5 and 6 is 90000 ms: seg 5/11..6/11 starts at
 * 81818, seg_len is 16363, into is 8182, so the landing is
 * 35000 + 7000 * 8182 / 16363 = 38500 — not a6 (42000), which is where
 * twelfths land. At 179000 ms the interval is the last one (anchor 10),
 * landing at 76572, inside (a10, a11), not on the last frame. */

static uint32_t seek_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t seek_rd64(const uint8_t *p)
{
    return (uint64_t)seek_rd32(p) | ((uint64_t)seek_rd32(p + 4) << 32);
}

static void seek_wr64(uint8_t *p, uint64_t value)
{
    put32(p, (uint32_t)value);
    put32(p + 4, (uint32_t)(value >> 32));
}

static int case_mp3_seek_anchor_intervals(void)
{
    struct index_fixture fx;
    den_model_track seekable;
    den_model_track plain;
    uint64_t anchor_value = 0u;
    uint64_t seek_index_off;
    uint64_t seek_data_off;
    uint32_t seek_entries;
    uint32_t entry;
    uint32_t data_off = 0u;
    int found = 0;
    uint32_t i;

    fresh();
    memset(&lib, 0, sizeof lib);
    memset(&idx_source, 0, sizeof idx_source);
    den_ui_router_init(&app.ui_router);
    den_library_bridge_init(&lib, &app);
    s_map_count = 0u;
    s_attempts = 0u;
    CHECK_EQ(index_fixture_build(&fx, 30u, 0u, 7u), 0);

    /* Records 7 (seekable, 7 % 7 == 0) and 8 (plain) claim 180 s. */
    put32(fx.bytes + 4096u + 7u * DEN_INDEX_RECORD_BYTES + 28u, 180000u);
    put32(fx.bytes + 4096u + 8u * DEN_INDEX_RECORD_BYTES + 28u, 180000u);

    seek_index_off = seek_rd64(fx.bytes + 56);
    seek_data_off = seek_rd64(fx.bytes + 64);
    seek_entries = seek_rd32(fx.bytes + 72);
    for (entry = 0u; entry < seek_entries; ++entry)
    {
        const uint8_t *at = fx.bytes + (size_t)seek_index_off + entry * 12u;

        if (seek_rd32(at) == 7u)
        {
            data_off = seek_rd32(at + 4);
            found = 1;
            break;
        }
    }
    CHECK(found != 0);
    for (i = 0u; i < DEN_INDEX_SEEK_ANCHORS; ++i)
    {
        seek_wr64(fx.bytes + (size_t)seek_data_off + data_off + i * 8u,
                  (uint64_t)i * 7000u);
    }

    idx_source.bytes = fx.bytes;
    idx_source.size = (uint64_t)fx.size;
    CHECK_EQ(den_library_bridge_open_index(&lib, idx_read_cb, &idx_source,
                                           idx_source.size),
             DEN_OK);
    den_playback_bridge_bind_library(&bridge, &lib);

    memset(&s_mp3_large, 0, sizeof s_mp3_large);
    for (i = 0u; i < 77u; ++i)
    {
        uint32_t off = i * 1044u;

        s_mp3_large.bytes[off] = 0xFFu;
        s_mp3_large.bytes[off + 1u] = 0xFBu;
        s_mp3_large.bytes[off + 2u] = 0xE0u;
        s_mp3_large.bytes[off + 3u] = 0x00u;
    }
    s_mp3_large.size = 77u * 1044u;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_MP3,
                                      mp3_large_read, &s_mp3_large,
                                      s_mp3_large.size),
             DEN_OK);
    for (i = 0u; (i < 100u) && (bridge.decoder.mp3.sample_rate == 0u) &&
                  (bridge.started != 0u);
         ++i)
    {
        den_playback_bridge_service(&bridge);
    }
    CHECK(bridge.decoder.mp3.sample_rate != 0u);
    CHECK_EQ(bridge.started, 1u);

    seekable = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 7u);
    plain = den_library_bridge_find_by_hash(&lib, 0x100001000ULL + 8u);
    CHECK(seekable != DEN_MODEL_TRACK_NONE);
    CHECK(plain != DEN_MODEL_TRACK_NONE);
    CHECK_EQ(den_library_bridge_seek_anchor(&lib, seekable, 5u,
                                            &anchor_value),
             DEN_INDEX_OK);
    CHECK_EQ(anchor_value, 35000u);
    CHECK_EQ(den_library_bridge_seek_anchor(&lib, seekable, 11u,
                                            &anchor_value),
             DEN_INDEX_OK);
    CHECK_EQ(anchor_value, 77000u);
    CHECK(den_library_bridge_seek_anchor(&lib, plain, 0u, &anchor_value) !=
          DEN_INDEX_OK);

    bridge.current = seekable;
    bridge.duration_ms = 180000u;

    /* Start: anchor 0. */
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 0u), DEN_OK);
    CHECK_EQ(bridge.file_offset, 0u);

    /* Halfway between anchors 5 and 6 lands between them, at 38500. */
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 90000u), DEN_OK);
    CHECK_EQ(bridge.file_offset, 38500u);

    /* The final interval interpolates toward the last frame without
     * landing on it. */
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 179000u), DEN_OK);
    CHECK_EQ(bridge.file_offset, 76572u);

    /* No seek table: the proportional fallback is unchanged. */
    bridge.current = plain;
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 90000u), DEN_OK);
    CHECK_EQ(bridge.file_offset, 40194u);

    index_fixture_free(&fx);
    return 0;
}

static int case_truncated_wav_fails_at_empty_eof(void)
{
    fresh();
    /* The disk ends exactly on a PCM boundary, with declared data left. */
    source.size = 44u + 4u * DEN_PLAYBACK_CHUNK_PAIRS;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size), DEN_OK);
    for (uint32_t pass = 0u; pass < 100u && bridge.started; ++pass)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.refused, 1u);
    return 0;
}

static int case_finished_wav_keeps_unconsumed_tail(void)
{
    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size), DEN_OK);
    uint32_t header_bytes = 0u;
    while (header_bytes < 44u)
    {
        uint32_t consumed = 0u;
        CHECK(den_wav_feed(&bridge.decoder.wav, source.bytes + header_bytes,
                           44u - header_bytes, &consumed) >= 0);
        CHECK(consumed > 0u);
        header_bytes += consumed;
    }

    memcpy(bridge.window, source.bytes + header_bytes, TEST_DATA_BYTES);
    bridge.window_len = TEST_DATA_BYTES;
    den_wav_finish(&bridge.decoder.wav);
    bridge.finished = 1u;
    uint32_t peak = 0u;
    for (uint32_t pass = 0u; pass < 100u && bridge.started; ++pass)
    {
        den_playback_bridge_service(&bridge);
        uint32_t elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak)
            peak = elapsed;
    }
    CHECK_EQ(bridge.refused, 0u);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(peak, TEST_FRAMES * 1000u / 44100u);
    return 0;
}

static int case_alac_seek_reports_packet_landing(void)
{
    fresh();
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_ALAC, wav_read,
                                      &source, source.size), DEN_OK);
    bridge.sample_rate = 44100u;
    bridge.duration_ms = 1000u;
    den_alac *alac = &bridge.decoder.alac;
    alac->have_cookie = 1u;
    alac->frame_length = 4096u;
    alac->total_samples = 8192u;
    alac->m4a.audio_started = 1u;
    alac->m4a.have_stco = 1u;
    alac->m4a.have_stsc = 1u;
    alac->m4a.have_stsz = 1u;
    alac->m4a.packet_count = 2u;
    alac->m4a.chunk_count = 1u;
    alac->m4a.fixed_size = 100u;
    alac->m4a.mdat_end = 200u;
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 500u), DEN_OK);
    CHECK_EQ(bridge.file_offset, 200u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 185u);
    return 0;
}

static int case_flac_seek_waits_for_landing_frame(void)
{
    struct flac_source stream;

    fresh();
    flac_build_22050_frames(&stream, 64u);
    stream.bytes[18] = 0x0Bu;
    stream.bytes[19] = 0xB8u;
    stream.bytes[20] = 0x02u; /* STREAMINFO rate 48,000 */
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_FLAC,
                                      flac_read, &stream, stream.size), DEN_OK);
    for (uint32_t pass = 0u; pass < 20u && bridge.sample_rate == 0u; ++pass)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.sample_rate, 48000u);
    bridge.duration_ms = 341u;
    uint32_t before = den_playback_bridge_elapsed(&bridge);
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 150u), DEN_ERR_BUSY);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), before);
    for (uint32_t pass = 0u; pass < 30u && bridge.seek_waiting_for_frame; ++pass)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.seek_waiting_for_frame, 0u);
    CHECK(bridge.decoder.flac.frame_first_sample > 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge),
             bridge.decoder.flac.frame_first_sample / 48u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "a truncated WAV refuses an empty post-finish feed",
          case_truncated_wav_fails_at_empty_eof },
        { "post-finish WAV feed retains the rest of the window",
          case_finished_wav_keeps_unconsumed_tail },
        { "ALAC seek publishes the decoder packet landing",
          case_alac_seek_reports_packet_landing },
        { "FLAC seek waits for its decoded landing frame",
          case_flac_seek_waits_for_landing_frame },
        { "a paused FLAC scrub advances the clock across seeks",
          case_paused_flac_scrub_advances_the_clock },
        { "a WAV decodes through the ring", case_wav_decodes_through_the_ring },
        { "pause and resume follow the UI", case_pause_and_resume_follow_the_ui },
        { "the equaliser follows the UI curve",
          case_equaliser_follows_the_ui_curve },
        { "refusals are named", case_refusals },
        { "live waveform only fills missing profiles", case_live_waveform },
        { "a scrobble is logged once past half",
          case_scrobble_logs_once_past_half },
        { "a spoken track is not scrobbled",
          case_spoken_tracks_are_not_scrobbled },
        { "a short track is not scrobbled",
          case_short_tracks_are_not_scrobbled },
        { "repeat mapping matches UI router",
          case_repeat_mapping_matches_ui_router },
        { "stopped stream restarts from UI",
          case_stopped_stream_restarts_from_ui },
        { "failing queue advances iteratively",
          case_failing_queue_advances_iteratively },
        { "Repeat Off tries every bad track before the good one",
          case_repeat_off_skips_every_bad_track },
        { "Repeat Off tries a whole all-bad run and stops",
          case_repeat_off_all_bad_stops_cleanly },
        { "Repeat All tries a whole all-bad run once",
          case_repeat_all_all_bad_stops_cleanly },
        { "Repeat All wraps past bad tracks to the first good one",
          case_repeat_all_wraps_to_a_good_track },
        { "a mid-decode refusal skips the stream, not the queue",
          case_mid_decode_refusals_skip_the_queue },
        { "straddling feed window refills cleanly and unplayable tracks skip",
          case_window_straddle_and_unplayable_flag },
        { "the bridge no longer owns the sleep timer",
          case_sleep_timer_is_not_bridge_owned },
        { "smart shuffle de-clumps the tail",
          case_smart_shuffle_de_clumps_the_tail },
        { "restore clears a stale queue before refusing",
          case_restore_clears_stale_queue_first },
        { "ring shuffle/unshuffle after a play-from jump",
          case_queue_ring_shuffle_unshuffle_after_play_from },
        { "Prev after a play-from jump returns to the prior track",
          case_queue_ring_prev_after_play_from_jump },
        { "queue scroll top clamps when removals shrink the run",
          case_queue_ui_first_clamps_when_removals_shrink },
        { "the chunk clock keeps its fractional remainder",
          case_fractional_chunk_clock },
        { "a ReplayGain tag beyond 64 KiB still applies",
          case_rg_tag_beyond_64k_still_applies },
        { "a ReplayGain tag after WAV data beyond 64 KiB still applies",
          case_rg_wav_after_data_beyond_64k },
        { "a ReplayGain tag after WAV data ending at the 64 KiB boundary applies",
          case_rg_wav_data_ends_at_window_boundary },
        { "an unsupported sample rate refuses the track",
          case_unsupported_rate_is_refused },
        { "WAV 32k plays and the bridge rate gate refuses FLAC 22.05k",
          case_32k_plays_and_22050_is_refused },
        { "a 32k stream seeks and keeps its 32k equaliser",
          case_32k_seek_keeps_rate_and_eq },
        { "gapless into 32k updates the rate and equaliser",
          case_gapless_into_32k_updates_rate_and_eq },
        { "gapless into an unsupported rate terminates with no I2S",
          case_gapless_into_unsupported_rate_no_i2s },
        { "gapless 44.1k to 48k uses the new rate's equaliser",
          case_gapless_rate_change_uses_new_rate_eq },
        { "gapless rate deferral drains a bound I2S",
          case_gapless_rate_change_drains_bound_i2s },
        { "a debounced volume write flushes on pause",
          case_volume_write_flushes_on_pause },
        { "a failed volume write remains dirty for retry",
          case_volume_write_failure_remains_dirty_for_retry },
        { "refill retries transient read errors twice",
          case_refill_retries_transient_read_errors },
        { "queue removal updates the Repeat All list",
          case_queue_remove_updates_repeat_all_list },
        { "Repeat All wraps to album start from a mid-list select",
          case_repeat_all_wraps_to_album_start_from_mid_list_select },
        { "Repeat All wraps to album start from the last select",
          case_repeat_all_wraps_to_album_start_from_last_select },
        { "Repeat Off mid-list select stops at the list end",
          case_repeat_off_mid_list_select_stops_at_list_end },
        { "Repeat All wraps to playlist start from a mid-list select",
          case_repeat_all_wraps_to_playlist_start_from_mid_list_select },
        { "Repeat All mid-list select tries the whole list once",
          case_repeat_all_mid_list_select_tries_whole_list_once },
        { "Repeat All list survives removal and shuffle toggle",
          case_repeat_all_list_survives_removal_and_shuffle_toggle },
        { "the final MP3 frame is fed from the EOF tail",
          case_mp3_final_frame_from_eof_tail },
        { "prefetch burst completes and the disk may sleep at watermarks",
          case_prefetch_burst_fills_and_disk_sleeps },
        { "gapless lookahead buffers track 2 in the same burst",
          case_gapless_lookahead_reads_ahead_in_the_burst },
        { "select keeps the full list, queue from the chosen track",
          case_select_copies_window_from_chosen_track },
        { "32-row queue UI window and row 499 without clamping",
          case_long_queue_ui_window_and_row_499 },
        { "queue scroll past row 32 re-bases the 32-row window",
          case_queue_scroll_rebases_window_past_row_32 },
        { "room saves coalesce and still flush explicitly", case_room_saves_coalesce },
        { "queue prefs round-trip at 1024 tracks",
          case_queue_prefs_roundtrip_at_1024_tracks },
        { "a newer spoken resume beats the queue elapsed",
          case_restore_spoken_resume_is_newer_than_queue_elapsed },
        { "MP3 seek anchors span eleven intervals",
          case_mp3_seek_anchor_intervals }
    };

    if (tsm_init() != 0)
        return 1;
    return den_test_run("playback_bridge", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
