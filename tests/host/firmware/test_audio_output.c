/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_audio_output.c — §11.2's last jump: the ring, the I2S and the CS42L55.
 *
 * The models are the ones the HAL lane already owns: den_fake_i2c.c answers the
 * codec at 0x94 and the PMU at 0xE6, den_fake_clock.c answers the gate, and the
 * I2S and DMAC0 channel-2 registers are outside every model and read as zero —
 * which is the controller saying "the half retired", so `den_i2s_write` moves
 * one half per call and the bridge's drain is exercised without a second model.
 *
 * What a green run says is that the bridge starts the output in den_codec.h's
 * order, mutes on pause, rejoins the ring only when a chunk is fully accepted,
 * mirrors the wheel to the analog stage, applies a preset to the curve, and
 * remembers a spoken track's position. It does not say a speaker makes a sound
 * (§14.5 — tested, not run; §14.7 owns the output measurement).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_audio_eq.h"
#include "den_codec.h"
#include "den_fake_i2c.h"
#include "den_fake_time.h"
#include "den_i2s.h"
#include "den_playback_bridge.h"
#include "den_pmu.h"
#include "den_prefs.h"
#include "den_test.h"
#include "state_media.h"

#define TEST_FRAMES 6000u
#define TEST_DATA_BYTES (TEST_FRAMES * 4u)

struct wav_source
{
    uint8_t bytes[44u + TEST_DATA_BYTES];
    uint32_t size;
    uint32_t reads;
};

static den_app app;
static den_pmu pmu;
static den_codec codec;
static den_i2s i2s;
static den_playback_bridge bridge;
static den_prefs store;
static struct wav_source source;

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

static void source_build_rate(uint32_t rate)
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
    put32(&source.bytes[24], rate);    /* rate */
    put32(&source.bytes[28], rate * 4u); /* byte rate */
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

static void source_build(void)
{
    source_build_rate(44100u);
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

/* A board with the chips up, a state partition formatted, and the bridge bound
 * to both halves of the output. The PMU is initialised the way main.c does it,
 * so the codec's supply and the bus are the device's own sequence. */
static int fresh(void)
{
    struct den_state_media handle = tsm_handle();

    fp_i2c_reset();
    den_fake_time_reset();
    (void)den_time_init(den_fake_time_read);
    memset(&app, 0, sizeof app);
    memset(&pmu, 0, sizeof pmu);
    memset(&codec, 0, sizeof codec);
    memset(&i2s, 0, sizeof i2s);
    memset(&bridge, 0, sizeof bridge);
    source_build();

    CHECK_EQ(den_pmu_init(&pmu), DEN_OK);

    /* The codec is handed to the bridge in the state den_codec_init leaves it:
     * initialised, at 44.1 kHz, master mute engaged. Its own bring-up writes
     * CLKCON3 and PDAT3, which the panel model does not answer (the HAL lane's
     * codec suite owns that sequence against its own model), and this case is
     * the bridge's composition — every later codec call is a bus write the
     * shared I2C model answers at 0x94. */
    codec.pmu = &pmu;
    codec.sample_rate_hz = 44100u;
    codec.initialised = 1u;
    codec.muted = 1u;

    CHECK_EQ(den_i2s_init(&i2s, 44100u), DEN_OK);
    CHECK_EQ(codec.initialised, 1u);
    CHECK_EQ(i2s.initialised, 1u);
    /* The master mute is engaged: silence until a start. */
    CHECK_EQ(codec.muted, 1u);

    den_playback_bridge_init(&bridge, &app);
    den_playback_bridge_bind_audio(&bridge, &codec, &i2s);
    /* §4.4's knob at the firmware's own default, and the flag the bridge
     * mirrors: a new bridge starts believing nothing is playing. */
    den_ui_router_set_volume(&app.ui_router, 160u, 0u);
    app.ui_router.now_playing.playing = 1u;
    /* The select path names the row that plays; a direct play from a suite
     * names it here so the pause/resume branch has a track to talk about. */
    bridge.current = (den_model_track)0x40u;

    if (tsm_init() != 0)
        return 1;
    if (tsm_format() != 0)
        return 1;
    CHECK_EQ(den_prefs_open_media(&store, &handle), DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &store), DEN_OK);
    return 0;
}

static int case_start_is_muted_then_unmuted(void)
{
    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    /* The order of den_codec.h: the codec was muted for the rate change and is
     * unmuted only after the volume is written. The transmitter is running. */
    CHECK_EQ(codec.sample_rate_hz, 44100u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(i2s.sample_rate_hz, 44100u);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(bridge.audio_unmuted, 1u);
    CHECK_EQ(codec.volume, app.ui_router.now_playing.volume_255);
    CHECK_EQ(codec.volume, 160u); /* the boot default, restored from a store */
    return 0;
}

static int case_the_ring_is_drained_by_the_dma(void)
{
    uint32_t passes = 0u;
    uint32_t peak = 0u;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    while ((bridge.running != 0u) && (passes < 20000u))
    {
        uint32_t elapsed;

        den_playback_bridge_service(&bridge);
        elapsed = den_playback_bridge_elapsed(&bridge);
        if (elapsed > peak) {
            peak = elapsed;
        }
        ++passes;
    }

    CHECK(passes < 20000u);
    CHECK_EQ(bridge.refused, 0u);
    /* Every frame crossed den_i2s_write, and the bridge's own counter of pairs
     * handed over is the codec path's. The model accepts one half per call, so
     * a bridge that popped a chunk on a single consume would lose frames and
     * this count would be a fraction of 3,000. */
    CHECK(i2s.frames_submitted >= TEST_FRAMES);
    /* The model's clock advanced while the chunks drained; the stop that ends
     * the run zeroes it, so the peak is the evidence. */
    CHECK(peak > 0u);
    return 0;
}

static int case_pause_mutes_and_resume_unmutes(void)
{
    uint32_t paused_elapsed = 0u;
    uint32_t i;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    /* Bounded latency check: the first chunk reaches I2S immediately without
     * waiting to fill the 256-chunk PCM ring, and advances elapsed. */
    for (i = 0u; (i < 16u) && (den_playback_bridge_elapsed(&bridge) == 0u);
         ++i) {
        den_playback_bridge_service(&bridge);
    }
    paused_elapsed = den_playback_bridge_elapsed(&bridge);
    CHECK(paused_elapsed > 0u);
    CHECK(i2s.dma_starts > 0u);

    /* Pausing a music track mutes + stops I2S, preserving elapsed_ms rather
     * than resetting the song clock back to 0:00. */
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(i2s.running, 0u);
    CHECK_EQ(bridge.audio_unmuted, 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), paused_elapsed);

    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(bridge.audio_unmuted, 1u);
    CHECK(den_playback_bridge_elapsed(&bridge) >= paused_elapsed);

    /* Progress calculation must stay overflow-free even for 10-hour files
     * where elapsed * 255 exceeds 32 bits (18,000,000 * 255 = 4.59e9). */
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    bridge.duration_ms = 36000000u;
    CHECK_EQ(den_model_playback_seek(&bridge.playback, 18000000u), 1);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(app.ui_router.now_playing.progress_255, 127u);

    den_playback_bridge_stop(&bridge);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(i2s.running, 0u);
    CHECK_EQ(bridge.audio_unmuted, 0u);
    return 0;
}

static int case_the_wheel_reaches_the_analog_stage(void)
{
    uint8_t volume = 0u;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    /* The Now Playing wheel writes both fields; the bridge mirrors them on the
     * next pass to the codec at once, but the state-log append is
     * debounced: the detent marks the knob dirty and a quiet second (or
     * pause/stop) writes it once, updating volume_saved so app
     * persistence does not append a duplicate. */
    {
        uint32_t writes_before = store.writes;

        app.ui_router.now_playing.volume_255 = 200u;
        app.ui_router.now_playing.volume_visible = 1u;
        den_playback_bridge_service(&bridge);
        CHECK_EQ(codec.volume, 200u);
        CHECK_EQ(bridge.last_vol_255, 200u);
        CHECK_EQ(bridge.volume_dirty, 1u);
        CHECK_EQ(app.volume_saved, 0u);
        CHECK_EQ(store.writes, writes_before);
        den_fake_time_advance(1000001u);
        den_playback_bridge_service(&bridge);
        CHECK_EQ(bridge.volume_dirty, 0u);
        CHECK_EQ(app.volume_saved, 200u);
        CHECK_EQ(store.writes, writes_before + 1u);
        CHECK_EQ(den_prefs_load_volume(&store, &volume), DEN_OK);
        CHECK_EQ(volume, 200u);
    }

    /* §4.4's two seconds: the bar clears itself and the picture is marked. */
    CHECK_EQ(app.ui_router.now_playing.volume_visible, 1u);
    den_fake_time_advance(2000001u);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(app.ui_router.now_playing.volume_visible, 0u);
    CHECK_EQ(bridge.vol_overlay_until_us, 0u);

    /* Each ceiling caps the requested knob before the analog ladder and
     * pulls the knob down with it: the bar never claims a volume above
     * the cap the codec actually plays at. */
    static const uint8_t caps[] = { 255u, 204u, 153u, 178u, 216u, 229u };
    app.ui_router.now_playing.volume_visible = 1u;
    for (uint8_t level = 0u; level < sizeof caps; ++level)
    {
        app.ui_router.now_playing.volume_255 = 255u;
        CHECK_EQ(den_ui_router_set_volume_limit_level(&app.ui_router, level), DEN_OK);
        den_playback_bridge_service(&bridge);
        CHECK_EQ(codec.limit_enabled, 0u);
        CHECK_EQ(codec.volume, caps[level]);
        CHECK_EQ(app.ui_router.now_playing.volume_255, caps[level]);
    }
    return 0;
}

static int case_a_preset_is_the_screen_and_the_stage(void)
{
    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    /* Preset 3 is Rock. The bridge copies its five gains into the screen's
     * mirror and the stage, so the faders a person sees are the curve that
     * runs. */
    CHECK_EQ(den_ui_router_set_eq_preset(&app.ui_router, 3u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.eq_preset_seen, 3u);
    CHECK_EQ(app.ui_router.equalizer.levels_db[0], 4);
    CHECK_EQ(app.ui_router.equalizer.levels_db[2], -1);
    CHECK_EQ(den_audio_eq_is_bypassed(&bridge.eq), 0);

    /* Off is a flat curve and a bypassed stage (§11.11: no multiply). */
    CHECK_EQ(den_ui_router_set_eq_preset(&app.ui_router, 0u), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.eq_preset_seen, 0u);
    CHECK_EQ(app.ui_router.equalizer.levels_db[0], 0);
    CHECK_EQ(den_audio_eq_is_bypassed(&bridge.eq), 1);
    return 0;
}

static int case_a_spoken_track_remembers_its_position(void)
{
    uint32_t saved = 0xFFFFFFFFu;
    uint32_t elapsed;
    const uint64_t hash = 0x1234567890ABCDEFull;

    if (fresh() != 0)
        return 1;
    /* The select path sets these three fields before play; the case writes
     * them so the pause/stop/resume logic can be driven without a filesystem
     * behind the library (the suite's door to the same state). */
    bridge.current = (den_model_track)0x40u;
    bridge.current_hash = hash;
    bridge.current_spoken = 1u;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    bridge.current_hash = hash;
    bridge.current_spoken = 1u;
    {
        uint32_t i;

        /* Until a chunk has actually been consumed, the model's clock is zero
         * and there is no position to remember; the bound keeps the case from
         * hanging on a stalled ring. */
        for (i = 0u; (i < 200u)
                    && (den_playback_bridge_elapsed(&bridge) == 0u)
                    && (bridge.running != 0u);
             ++i) {
            den_playback_bridge_service(&bridge);
        }
    }

    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_prefs_load_resume(&store, hash, &saved), DEN_OK);
    CHECK(saved > 0u);

    /* Resume seeks the clock to the record the pause wrote: the model's stop
     * zeroes elapsed, and a spoken track's position is not the session's to
     * forget. */
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    elapsed = den_playback_bridge_elapsed(&bridge);
    CHECK(elapsed >= saved);

    /* A stop writes the position too, and a track with no spoken flag leaves
     * the store alone. */
    den_playback_bridge_stop(&bridge);
    {
        uint32_t again = 0u;

        CHECK_EQ(den_prefs_load_resume(&store, hash, &again), DEN_OK);
        CHECK(again >= saved);
    }
    bridge.current_hash = 0u;
    bridge.current_spoken = 0u;
    den_playback_bridge_stop(&bridge);
    CHECK_EQ(store.faults, 0u);
    return 0;
}

static int case_a_missing_output_is_not_a_refusal(void)
{
    if (fresh() != 0)
        return 1;
    den_playback_bridge_bind_audio(&bridge, NULL, NULL);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);

    /* Both NULL is the host path that stops at the ring: the decoder still
     * runs, the model still advances, and no register is touched. */
    {
        uint32_t passes = 0u;

        while ((bridge.running != 0u) && (passes < 20000u))
        {
            den_playback_bridge_service(&bridge);
            ++passes;
        }
        CHECK(passes < 20000u);
        CHECK_EQ(bridge.refused, 0u);
    }

    /* An uninitialised half is skipped the same way as a NULL one. */
    memset(&codec, 0, sizeof codec);
    memset(&i2s, 0, sizeof i2s);
    den_playback_bridge_bind_audio(&bridge, &codec, &i2s);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    CHECK_EQ(bridge.audio_unmuted, 0u);
    return 0;
}

/* A seek while sounding flushes the transmitter's stale DMA halves
 * (stop/start) and lands the clock on the target, still unmuted. */
static int case_seek_restarts_the_transmitter(void)
{
    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(codec.muted, 0u);

    /* Let the decoder parse its header and publish chunks first. */
    {
        uint32_t i;

        for (i = 0u; i < 12u; ++i)
            den_playback_bridge_service(&bridge);
    }
    CHECK_EQ(bridge.sample_rate, 44100u);
    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 30u), DEN_OK);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 30u);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(bridge.audio_unmuted, 1u);
    CHECK_EQ(bridge.ms_rem_acc, 0u);
    return 0;
}

/* Wave 3B: the DMA-only pump hands already-decoded PCM to the I2S and
 * starts no storage read; paused, it hands over nothing at all. */
static int case_service_dma_only_pumps_without_reads(void)
{
    uint32_t reads_before;
    uint32_t frames_before;
    uint32_t i;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    for (i = 0u; (i < 200u) && (i2s.frames_submitted == 0u); ++i)
        den_playback_bridge_service(&bridge);
    CHECK(i2s.frames_submitted > 0u);

    reads_before = source.reads;
    frames_before = i2s.frames_submitted;
    for (i = 0u; i < 16u; ++i)
        den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(source.reads, reads_before);
    CHECK(i2s.frames_submitted >= frames_before);

    /* Paused: is_playing is false and the pump is a no-op. */
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_playback_bridge_is_playing(&bridge), 0u);
    frames_before = i2s.frames_submitted;
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(i2s.frames_submitted, frames_before);
    CHECK_EQ(source.reads, reads_before);

    den_playback_bridge_service_dma_only(NULL);
    return 0;
}

/* Wave 3B: with the 1 MiB PCM ring holding decoded chunks, one DMA-only
 * pump hands a full 4,096-frame I2S half (four 1,024-pair chunks) in a
 * single den_i2s_write. Decoded with no I2S bound so the ring accumulates
 * instead of draining per pass. */
static int case_dma_batch_is_a_full_i2s_half(void)
{
    uint32_t passes = 0u;
    uint32_t frames_before;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    den_playback_bridge_bind_audio(&bridge, &codec, NULL);
    while ((den_audio_ring_filled(&bridge.ring) < 6u) && (passes < 4000u))
    {
        den_playback_bridge_service(&bridge);
        ++passes;
    }
    CHECK(den_audio_ring_filled(&bridge.ring) >= 4u);

    /* Rebind (stopped) and assemble the batch; the stopped transmitter
     * refuses it, so the batch is held intact in the bridge. */
    den_playback_bridge_bind_audio(&bridge, &codec, &i2s);
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(den_i2s_start(&i2s), DEN_OK);

    frames_before = i2s.frames_submitted;
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(i2s.frames_submitted - frames_before, DEN_I2S_HALF_FRAMES);
    return 0;
}

static struct
{
    uint32_t limits[8];
    uint32_t requests[8];
    int16_t first[8];
    int16_t last_left[8];
    int16_t last_right[8];
    uint32_t limit_count;
    uint32_t calls;
    uint32_t overflow;
} s_partial_write;

static uint32_t partial_i2s_write(den_i2s *output, const int16_t *stereo_frames,
                                  uint32_t frame_pairs)
{
    uint32_t call = s_partial_write.calls;
    uint32_t accepted;

    if ((output == NULL) || (stereo_frames == NULL) || (frame_pairs == 0u)
        || (call >= s_partial_write.limit_count)
        || (call >= (sizeof s_partial_write.requests
                     / sizeof s_partial_write.requests[0])))
    {
        s_partial_write.overflow = 1u;
        return 0u;
    }
    accepted = s_partial_write.limits[call];
    if (accepted > frame_pairs)
    {
        s_partial_write.overflow = 1u;
        return 0u;
    }
    s_partial_write.requests[call] = frame_pairs;
    s_partial_write.first[call] = stereo_frames[0];
    if (accepted != 0u)
    {
        s_partial_write.last_left[call] = stereo_frames[(accepted - 1u) * 2u];
        s_partial_write.last_right[call] = stereo_frames[accepted * 2u - 1u];
    }
    s_partial_write.calls++;
    output->frames_submitted += accepted;
    return accepted;
}

static void partial_fake_set(const uint32_t *limits, uint32_t count)
{
    memset(&s_partial_write, 0, sizeof s_partial_write);
    if (count > (sizeof s_partial_write.limits / sizeof s_partial_write.limits[0]))
    {
        s_partial_write.overflow = 1u;
        return;
    }
    memcpy(s_partial_write.limits, limits, count * sizeof limits[0]);
    s_partial_write.limit_count = count;
}

static int16_t partial_sample(uint32_t frame)
{
    if (frame == 1u) return 2000;
    if (frame == 2u) return 3000;
    if (frame == 1024u) return 5000;
    if (frame == 2047u) return 6000;
    return (int16_t)(1000u + frame);
}

static int stage_partial_chunks(uint32_t count)
{
    uint32_t chunk;

    for (chunk = 0u; chunk < count; ++chunk)
    {
        uint32_t index = 0u;
        uint32_t i;

        if (den_audio_ring_next_write(&bridge.ring, &index) != 1)
            return 1;
        for (i = 0u; i < DEN_PLAYBACK_CHUNK_PAIRS; ++i)
        {
            int16_t sample = partial_sample(chunk * DEN_PLAYBACK_CHUNK_PAIRS + i);
            bridge.chunks[index][i * 2u] = sample;
            bridge.chunks[index][i * 2u + 1u] = (int16_t)-sample;
        }
        bridge.chunk_pairs[index] = DEN_PLAYBACK_CHUNK_PAIRS;
        if (den_audio_ring_publish(&bridge.ring) != 1)
            return 1;
    }
    return 0;
}

static int case_dma_partial_write_accounts_every_frame(void)
{
    static const uint32_t limits[] = { 1u, 1u, 1u, 1024u, 1021u };

    if (fresh() != 0)
        return 1;
    den_playback_bridge_bind_audio(&bridge, NULL, &i2s);
    bridge.i2s_write_fn = partial_i2s_write;
    partial_fake_set(limits, (uint32_t)(sizeof limits / sizeof limits[0]));
    bridge.started = 1u;
    bridge.running = 1u;
    bridge.refused = 0u;
    bridge.sample_rate = 32000u;
    i2s.sample_rate_hz = 32000u;
    bridge.duration_ms = 60000u;
    bridge.current_hash = 0u;
    bridge.current_spoken = 0u;
    bridge.scrobble_played_ms = 0u;
    bridge.scrobble_logged = 0u;
    CHECK_EQ(den_model_playback_start(&bridge.playback), 1);
    app.ui_router.now_playing.progress_style = DEN_UI_NP_WAVEFORM;
    app.ui_router.now_playing.waveform_complete = 0u;
    memset(app.ui_router.now_playing.waveform, 0,
           sizeof app.ui_router.now_playing.waveform);
    CHECK_EQ(stage_partial_chunks(2u), 0);

    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[0], 2048u);
    CHECK_EQ(s_partial_write.first[0], 1000);
    CHECK_EQ(bridge.i2s_batch_len, 2047u);
    CHECK_EQ(bridge.i2s_batch_accepted, 1u);
    CHECK_EQ(bridge.i2s_batch_pairs[0], 1024u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 2u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 2u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 0u);
    CHECK_EQ(bridge.ms_rem_acc, 1000u);
    CHECK_EQ(bridge.scrobble_played_ms, 0u);
    CHECK_EQ(app.ui_router.now_playing.waveform[0], 7u);

    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[1], 2047u);
    CHECK_EQ(s_partial_write.first[1], 2000);
    CHECK_EQ(bridge.i2s_batch_len, 2046u);
    CHECK_EQ(bridge.i2s_batch_accepted, 2u);
    CHECK_EQ(bridge.ms_rem_acc, 2000u);
    CHECK_EQ(app.ui_router.now_playing.waveform[0], 15u);

    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[2], 2046u);
    CHECK_EQ(s_partial_write.first[2], 3000);
    CHECK_EQ(bridge.i2s_batch_len, 2045u);
    CHECK_EQ(bridge.i2s_batch_accepted, 3u);
    CHECK_EQ(bridge.ms_rem_acc, 3000u);
    CHECK_EQ(app.ui_router.now_playing.waveform[0], 23u);

    /* This write finishes chunk zero and accepts three frames of chunk one.
     * The original second extent stays 1024 while only 1021 frames remain. */
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[3], 2045u);
    CHECK_EQ(s_partial_write.first[3], 1003);
    CHECK_EQ(bridge.i2s_batch_len, 1021u);
    CHECK_EQ(bridge.i2s_batch_accepted, 3u);
    CHECK_EQ(bridge.i2s_batch_pairs[0], 1024u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 1u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 1u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 32u);
    CHECK_EQ(bridge.ms_rem_acc, 3000u);
    CHECK_EQ(bridge.scrobble_played_ms, 32u);
    CHECK_EQ(app.ui_router.now_playing.waveform[0], 39u);

    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[4], 1021u);
    CHECK_EQ(s_partial_write.first[4], 2027);
    CHECK_EQ(bridge.i2s_batch_len, 0u);
    CHECK_EQ(bridge.i2s_batch_accepted, 0u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 0u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 0u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 64u);
    CHECK_EQ(bridge.ms_rem_acc, 0u);
    CHECK_EQ(bridge.scrobble_played_ms, 64u);
    CHECK_EQ(app.ui_router.now_playing.waveform[0], 46u);
    CHECK_EQ(i2s.frames_submitted, 2048u);
    CHECK_EQ(s_partial_write.calls, 5u);
    CHECK_EQ(s_partial_write.overflow, 0u);
    return 0;
}

static int case_dma_pause_resume_keeps_partial_suffix(void)
{
    static const uint32_t limits[] = { 1u, 1023u, 1024u };

    if (fresh() != 0)
        return 1;
    den_playback_bridge_bind_audio(&bridge, NULL, &i2s);
    bridge.i2s_write_fn = partial_i2s_write;
    partial_fake_set(limits, (uint32_t)(sizeof limits / sizeof limits[0]));
    bridge.started = 1u;
    bridge.running = 1u;
    bridge.ui_playing = 1u;
    bridge.refused = 0u;
    bridge.sample_rate = 32000u;
    i2s.sample_rate_hz = 32000u;
    bridge.duration_ms = 60000u;
    bridge.current_hash = 0u;
    bridge.current_spoken = 0u;
    bridge.scrobble_played_ms = 0u;
    bridge.scrobble_logged = 0u;
    app.ui_router.now_playing.playing = 1u;
    CHECK_EQ(den_model_playback_start(&bridge.playback), 1);
    CHECK_EQ(stage_partial_chunks(2u), 0);

    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.calls, 1u);
    CHECK_EQ(bridge.i2s_batch_len, 2047u);
    CHECK_EQ(bridge.i2s_batch_accepted, 1u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 2u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 0u);
    CHECK_EQ(bridge.ms_rem_acc, 1000u);

    /* Pause stops the transmitter but does not discard or re-account the
     * retained suffix. Resume's first write starts at original frame one. */
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(i2s.running, 0u);
    CHECK_EQ(s_partial_write.calls, 1u);
    CHECK_EQ(bridge.i2s_batch_len, 2047u);
    CHECK_EQ(bridge.i2s_batch_accepted, 1u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 2u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 0u);
    CHECK_EQ(bridge.ms_rem_acc, 1000u);

    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(s_partial_write.calls, 2u);
    CHECK_EQ(s_partial_write.requests[1], DEN_PLAYBACK_FADE_FRAMES);
    CHECK_EQ(s_partial_write.first[1], 0);
    CHECK_EQ(bridge.i2s_batch_len, 1024u);
    CHECK_EQ(bridge.i2s_batch_accepted, 0u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 1u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 1u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 32u);
    CHECK_EQ(bridge.ms_rem_acc, 0u);
    CHECK_EQ(bridge.scrobble_played_ms, 32u);

    /* The next request is the complete second original chunk, not the old
     * batch head. All 2,048 frames are now accounted exactly once. */
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.calls, 3u);
    CHECK_EQ(s_partial_write.requests[2], 1024u);
    CHECK_EQ(s_partial_write.first[2], 4995);
    CHECK_EQ(bridge.i2s_batch_len, 0u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 0u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 0u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 64u);
    CHECK_EQ(bridge.scrobble_played_ms, 64u);
    CHECK_EQ(i2s.frames_submitted, 2048u);
    CHECK_EQ(s_partial_write.overflow, 0u);
    return 0;
}

static int case_dma_output_unbind_stops_a_partial_batch(void)
{
    static const uint32_t limits[] = { 1u };

    if (fresh() != 0)
        return 1;
    den_playback_bridge_bind_audio(&bridge, NULL, &i2s);
    bridge.i2s_write_fn = partial_i2s_write;
    partial_fake_set(limits, (uint32_t)(sizeof limits / sizeof limits[0]));
    bridge.started = 1u;
    bridge.running = 1u;
    bridge.refused = 0u;
    bridge.sample_rate = 32000u;
    i2s.sample_rate_hz = 32000u;
    bridge.duration_ms = 60000u;
    bridge.current_hash = 0u;
    bridge.current_spoken = 0u;
    CHECK_EQ(den_model_playback_start(&bridge.playback), 1);
    CHECK_EQ(stage_partial_chunks(2u), 0);
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(bridge.i2s_batch_len, 2047u);
    CHECK_EQ(bridge.i2s_batch_accepted, 1u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 2u);

    /* The output-lifetime contract is silence until the next start. In
     * particular, the no-output consumer must not consume the published head
     * whose first frame was already accepted and accounted. */
    den_playback_bridge_bind_audio(&bridge, NULL, NULL);
    CHECK_EQ(bridge.started, 0u);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(bridge.i2s_batch_len, 0u);
    CHECK_EQ(bridge.i2s_batch_accepted, 0u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 0u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 2u);
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 0u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 2u);
    CHECK_EQ(s_partial_write.calls, 1u);

    /* An explicit next start, not an ambient service pass, clears the old
     * ring and begins with empty batch/accounting state. */
    den_playback_bridge_bind_audio(&bridge, &codec, &i2s);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    CHECK_EQ(bridge.started, 1u);
    CHECK_EQ(bridge.running, 1u);
    CHECK_EQ(bridge.i2s_batch_len, 0u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 0u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 0u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 0u);
    CHECK_EQ(bridge.ms_rem_acc, 0u);
    return 0;
}

static int case_dma_gapless_reclock_waits_for_batch_accounting(void)
{
    static const uint32_t limits[] = { 1024u, 1024u };
    den_prefs_scrobble_record records[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint32_t count = 0u;

    if (fresh() != 0)
        return 1;
    den_playback_bridge_bind_audio(&bridge, NULL, &i2s);
    bridge.i2s_write_fn = partial_i2s_write;
    partial_fake_set(limits, (uint32_t)(sizeof limits / sizeof limits[0]));
    bridge.started = 1u;
    bridge.running = 1u;
    bridge.refused = 0u;
    bridge.sample_rate = 44100u;
    bridge.ms_rem_acc = 1000u;
    i2s.sample_rate_hz = 44100u;
    bridge.format = DEN_INDEX_FORMAT_WAV;
    bridge.decoder.wav.sample_rate = 48000u;
    bridge.current = DEN_MODEL_TRACK_NONE;
    bridge.gapless_tail_chunks = 2u;
    bridge.gapless_pending = 1u;
    bridge.current_hash = 0x1234ULL;
    bridge.current_spoken = 0u;
    bridge.duration_ms = 60000u;
    bridge.scrobble_played_ms = 29970u;
    bridge.scrobble_logged = 0u;
    CHECK_EQ(den_model_playback_start(&bridge.playback), 1);
    CHECK_EQ(stage_partial_chunks(2u), 0);

    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[0], 2048u);
    CHECK_EQ(s_partial_write.first[0], 1000);
    CHECK_EQ(bridge.i2s_batch_len, 1024u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 1u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 1u);
    CHECK_EQ(bridge.gapless_tail_chunks, 1u);
    CHECK_EQ(bridge.gapless_pending, 1u);
    CHECK_EQ(bridge.sample_rate, 44100u);
    CHECK_EQ(i2s.sample_rate_hz, 44100u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 23u);
    CHECK_EQ(bridge.ms_rem_acc, 10700u);
    CHECK_EQ(bridge.scrobble_played_ms, 29993u);
    CHECK_EQ(den_prefs_load_scrobbles(&store, records,
                                     DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, 0u);

    /* The second request starts at the unaccepted second chunk, not the old
     * batch head. Its old-rate accounting crosses the scrobble threshold
     * before the transition commits and starts the 48 kHz output. */
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.requests[1], 1024u);
    CHECK_EQ(s_partial_write.first[1], 5000);
    CHECK_EQ(bridge.gapless_tail_chunks, 0u);
    CHECK_EQ(bridge.gapless_pending, 0u);
    CHECK_EQ(bridge.sample_rate, 48000u);
    CHECK_EQ(i2s.sample_rate_hz, 48000u);
    CHECK_EQ(bridge.eq.rate, DEN_AUDIO_EQ_RATE_48000);
    CHECK_EQ(bridge.i2s_batch_len, 0u);
    CHECK_EQ(bridge.i2s_batch_chunk_count, 0u);
    CHECK_EQ(den_audio_ring_filled(&bridge.ring), 0u);
    CHECK_EQ(den_model_playback_elapsed(&bridge.playback), 0u);
    CHECK_EQ(bridge.ms_rem_acc, 0u);
    count = 0u;
    CHECK_EQ(den_prefs_load_scrobbles(&store, records,
                                     DEN_PREFS_SCROBBLE_RING_SLOTS, &count),
             DEN_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(records[0].content_hash, 0x1234ULL);
    CHECK_EQ(records[0].played_ms, 30016u);
    CHECK_EQ(records[0].duration_ms, 60000u);
    CHECK_EQ(i2s.frames_submitted, 2048u);
    CHECK_EQ(s_partial_write.calls, 2u);
    CHECK_EQ(s_partial_write.overflow, 0u);
    return 0;
}

/* Wave 3B: lazy codec power-off gate. Bound to the PMU, a pause stamps
 * the transition and nothing powers down before 5 s; the gate also needs
 * the PMU bound at the crossing. The den_codec_power_off/den_codec_init
 * calls themselves touch CLKCON3, which this suite's fake clock model
 * aborts on (see fresh()'s comment on the hand-built codec state — the
 * HAL codec suite proves those sequences against its own hw model), so
 * the powered-down state is staged exactly as power_off leaves it and
 * the resume half proves pb_audio_begin clears it in its ordered start. */
static int case_codec_powers_off_after_five_seconds_paused(void)
{
    if (fresh() != 0)
        return 1;
    den_playback_bridge_bind_pmu(&bridge, &pmu);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    CHECK_EQ(codec.initialised, 1u);
    CHECK_EQ(codec.muted, 0u);

    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.running, 0u);
    CHECK_EQ(bridge.codec_powered_down, 0u);
    CHECK_EQ(bridge.pause_since_valid, 1u);
    CHECK_EQ(codec.initialised, 1u);

    den_fake_time_advance(4999000u);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.codec_powered_down, 0u);
    CHECK_EQ(codec.initialised, 1u);

    /* Past 5 s with no PMU bound the gate cannot fire (and must not call
     * into the codec at all). */
    den_playback_bridge_bind_pmu(&bridge, NULL);
    den_fake_time_advance(100000u);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.codec_powered_down, 0u);

    /* Stage the state den_codec_power_off leaves behind, then resume:
     * pb_audio_begin clears the powered-down flag (its muted-first
     * den_codec_init runs only with a PMU bound — unbound here, per the
     * comment above) and runs the ordered start. */
    codec.initialised = 0u;
    codec.muted = 1u;
    bridge.codec_powered_down = 1u;
    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.codec_powered_down, 0u);
    CHECK_EQ(codec.initialised, 0u);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(bridge.running, 1u);
    return 0;
}

/* A 32 kHz WAV with both the codec and I2S bound: the header's rate drives
 * den_codec_set_rate(32000) and den_i2s_set_rate(32000), leaving the codec
 * in its 48 kHz mode (CLKCTL2 0x09) with the 32 kHz MCLK flag and the I2S
 * divider at 32 kHz. The CLKCON3 MCLK switch itself is owned by the HAL
 * codec suite's hardware model, so this composition test stages mclk_8mhz
 * to keep the shared I2C model as the only register model touched here. */
static int case_32k_drives_codec_and_i2s_rate(void)
{
    uint32_t i;

    if (fresh() != 0)
        return 1;
    source_build_rate(32000u);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size),
             DEN_OK);
    CHECK_EQ(codec.sample_rate_hz, 44100u);
    codec.mclk_8mhz = 1u;
    for (i = 0u; (i < 20u) && (bridge.sample_rate != 32000u); ++i)
        den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.sample_rate, 32000u);
    CHECK_EQ(codec.sample_rate_hz, 32000u);
    CHECK_EQ(fp_i2c_codec_register(0x05u), 0x09u); /* CLKCTL2 48 kHz mode */
    CHECK_EQ(i2s.sample_rate_hz, 32000u);
    CHECK_EQ(i2s.running, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(bridge.audio_unmuted, 1u);
    CHECK_EQ(bridge.eq.rate, DEN_AUDIO_EQ_RATE_32000);
    return 0;
}

static uint8_t dma_busy;

static uint8_t simulate_dma_active(const den_i2s *output)
{
    return output->running ? dma_busy : 0u;
}

static int case_dma_clock_counts_retirement(void)
{
    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV,
                                      wav_read, &source, source.size), DEN_OK);
    bridge.i2s_active_fn = simulate_dma_active;
    dma_busy = 1u;
    for (uint32_t pass = 0u; pass < 30u && bridge.i2s_inflight == 0u; ++pass)
        den_playback_bridge_service(&bridge);
    uint32_t pairs = bridge.i2s_inflight;
    CHECK(pairs > 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 0u);
    CHECK_EQ(bridge.scrobble_played_ms, 0u);
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.i2s_inflight, pairs);
    CHECK_EQ(bridge.i2s_batch_len, pairs);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 0u);

    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.i2s_inflight, pairs);
    dma_busy = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), pairs * 1000u / 44100u);
    CHECK_EQ(bridge.audio_unmuted, 1u);
    CHECK_EQ(bridge.fade_out, 0u);
    return 0;
}

static int case_partial_fade_and_stop(void)
{
    static const uint32_t limits[] = { 1024u, 400u, 1162u, 1024u, 1562u };
    uint32_t elapsed;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size), DEN_OK);
    bridge.i2s_write_fn = partial_i2s_write;
    partial_fake_set(limits, (uint32_t)(sizeof limits / sizeof limits[0]));
    CHECK_EQ(stage_partial_chunks(2u), 0);
    den_playback_bridge_service_dma_only(&bridge);
    CHECK_EQ(s_partial_write.first[0], 0);
    elapsed = den_playback_bridge_elapsed(&bridge);

    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.fade_out, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(s_partial_write.first[1], s_partial_write.last_left[0]);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(s_partial_write.last_left[2], 0);
    CHECK_EQ(s_partial_write.last_right[2], 0);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), elapsed);
    CHECK_EQ(bridge.i2s_batch_len, 1024u);

    app.ui_router.now_playing.playing = 1u;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(s_partial_write.first[3], 0);
    CHECK_EQ(bridge.i2s_batch_len, 0u);
    den_playback_bridge_stop(&bridge);
    CHECK_EQ(s_partial_write.first[4], s_partial_write.last_left[3]);
    CHECK_EQ(s_partial_write.last_left[4], 0);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(s_partial_write.overflow, 0u);
    return 0;
}

static int case_speed_advances_media_clock_and_survives_seek(void)
{
    uint32_t frames;
    uint32_t elapsed;
    uint32_t delta;

    if (fresh() != 0)
        return 1;
    CHECK_EQ(den_ui_router_set_playback_speed(&app.ui_router, 4u), DEN_OK);
    CHECK_EQ(den_playback_bridge_play(&bridge, DEN_INDEX_FORMAT_WAV, wav_read,
                                      &source, source.size), DEN_OK);
    for (uint32_t pass = 0u; pass < 30u && i2s.frames_submitted == 0u; ++pass)
        den_playback_bridge_service(&bridge);
    frames = i2s.frames_submitted;
    CHECK(frames > 0u);
    elapsed = ((frames * 3u) >> 1u) * 1000u / 44100u;
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), elapsed);
    CHECK_EQ(bridge.scrobble_played_ms, elapsed);

    CHECK_EQ(den_playback_bridge_seek_ms(&bridge, 50u), DEN_OK);
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 50u);
    frames = i2s.frames_submitted;
    for (uint32_t pass = 0u; pass < 30u && i2s.frames_submitted == frames; ++pass)
        den_playback_bridge_service(&bridge);
    CHECK(i2s.frames_submitted > frames);
    delta = (((i2s.frames_submitted - frames) * 3u) >> 1u) * 1000u / 44100u;
    CHECK_EQ(den_playback_bridge_elapsed(&bridge), 50u + delta);
    CHECK_EQ(bridge.scrobble_played_ms, elapsed + delta);
    return 0;
}

static int case_eq_and_replaygain_refusal_is_atomic(void)
{
    if (fresh() != 0)
        return 1;
    den_audio_eq before = bridge.eq;
    const int8_t excessive[DEN_AUDIO_EQ_BANDS] = { 12, 12, 12, 12, 12 };

    CHECK_EQ(den_ui_router_set_eq_custom(&app.ui_router, excessive), DEN_OK);
    CHECK_EQ(den_ui_router_set_replaygain(&app.ui_router, DEN_UI_RG_TRACK), DEN_OK);
    bridge.track_rg.has_track = 1u;
    bridge.track_rg.track_q29 = DEN_AUDIO_RG_UNITY_Q29;
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.eq.headroom_q16, before.headroom_q16);
    CHECK_EQ(bridge.eq.replaygain_on, 0u);
    CHECK_EQ(bridge.rg_mode_seen, DEN_UI_RG_OFF);
    for (uint32_t band = 0u; band < DEN_AUDIO_EQ_BANDS; ++band)
        CHECK_EQ(bridge.eq.band[band].gain_q29, before.band[band].gain_q29);

    const int8_t safe[DEN_AUDIO_EQ_BANDS] = { 2, 0, 0, 0, 0 };
    CHECK_EQ(den_ui_router_set_eq_custom(&app.ui_router, safe), DEN_OK);
    den_playback_bridge_service(&bridge);
    CHECK_EQ(bridge.rg_mode_seen, DEN_UI_RG_TRACK);
    CHECK_EQ(bridge.eq.replaygain_on, 1u);
    CHECK_EQ(bridge.eq_levels[0], 2);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "DMA advances time only for a retired transfer", case_dma_clock_counts_retirement },
        { "partial fade reaches stereo zero before pause and stop",
          case_partial_fade_and_stop },
        { "speed advances media and scrobble clocks before and after seek",
          case_speed_advances_media_clock_and_survives_seek },
        { "a refused EQ and gain combination is atomic", case_eq_and_replaygain_refusal_is_atomic },
        { "a start mutes the codec, sets the rate and unmutes it",
          case_start_is_muted_then_unmuted },
        { "the ring is drained by the DMA, not dropped",
          case_the_ring_is_drained_by_the_dma },
        { "pause mutes and stops; resume starts and unmutes",
          case_pause_mutes_and_resume_unmutes },
        { "the wheel reaches the analog stage and the store",
          case_the_wheel_reaches_the_analog_stage },
        { "a preset is the screen's curve and the stage's",
          case_a_preset_is_the_screen_and_the_stage },
        { "a spoken track remembers its position",
          case_a_spoken_track_remembers_its_position },
        { "no output is a quiet device, not a refusal",
          case_a_missing_output_is_not_a_refusal },
        { "a seek restarts the transmitter and lands on target",
          case_seek_restarts_the_transmitter },
        { "service_dma_only pumps PCM with no storage reads",
          case_service_dma_only_pumps_without_reads },
        { "one DMA pump hands a full 4096-frame I2S half",
          case_dma_batch_is_a_full_i2s_half },
        { "partial DMA writes account every frame exactly once",
          case_dma_partial_write_accounts_every_frame },
        { "pause and resume keep the partial DMA suffix",
          case_dma_pause_resume_keeps_partial_suffix },
        { "output unbind stops a retained partial DMA batch",
          case_dma_output_unbind_stops_a_partial_batch },
        { "gapless reclock waits for batch accounting",
          case_dma_gapless_reclock_waits_for_batch_accounting },
        { "codec lazy power-off gate waits 5 s and needs the PMU",
          case_codec_powers_off_after_five_seconds_paused },
        { "a 32 kHz WAV drives the codec and I2S set_rate(32000)",
          case_32k_drives_codec_and_i2s_rate }
    };

    if (tsm_init() != 0)
        return 1;
    return den_test_run("audio_output", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
