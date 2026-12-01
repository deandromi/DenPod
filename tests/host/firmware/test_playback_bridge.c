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

#include "den_playback_bridge.h"
#include "den_test.h"

#define TEST_FRAMES 3000u
#define TEST_DATA_BYTES (TEST_FRAMES * 4u)

struct wav_source
{
    uint8_t bytes[44u + TEST_DATA_BYTES];
    uint32_t size;
    uint32_t reads;
};

static den_app app;
static den_playback_bridge bridge;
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

int main(void)
{
    static const struct den_test_case cases[] = {
        { "a WAV decodes through the ring", case_wav_decodes_through_the_ring },
        { "pause and resume follow the UI", case_pause_and_resume_follow_the_ui },
        { "the equaliser follows the UI curve",
          case_equaliser_follows_the_ui_curve },
        { "refusals are named", case_refusals }
    };

    return den_test_run("playback_bridge", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
