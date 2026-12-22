/* SPDX-License-Identifier: GPL-2.0-or-later */
/* den_host_sim.c — the firmware, the fake board and a demo collection behind
 * one C dynamic library.
 *
 * The Swift simulator (companion side) has a display timer and a real-time
 * audio callback. This file is the only place those two threads meet the
 * firmware's single-threaded loop, so every exported entry point takes one
 * mutex; inside it, the code is exactly the composition the host suites drive:
 *  - den_app over the fake panel, wheel, PMU, codec and I2S,
 *  - den_library_bridge over a DNIX index (the built-in demo, or a real
 *    volume's `/denpod-index`),
 *  - den_playback_bridge over the six real decoders, the equaliser and the
 *    I2S ring.
 *
 * What the library adds on top is not a second implementation of anything:
 *  - a 64 MiB 0xDF state partition in host memory, formatted through
 *    den_state_log_format and opened through den_prefs_open_media,
 *  - a WAV stream generator for the demo tracks, so Play produces real PCM
 *    through the real WAV decoder with no files on disk,
 *  - a capture ring fed from the I2S halves the DMA has just retired,
 *  - a file reader for a real volume's index and tracks.
 *
 * §14.5: what a green host run proves is `tested`, never `run`.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif

#include "den_host_sim.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_app.h"
#include "den_backlight.h"
#include "den_board_6g.h"
#include "den_codec.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_i2s.h"
#include "den_index.h"
#include "den_lcd.h"
#include "den_library_bridge.h"
#include "den_model_library.h"
#include "den_playback_bridge.h"
#include "den_pmu.h"
#include "den_prefs.h"
#include "den_state_log.h"
#include "den_time.h"
#include "den_ui_router.h"
#include "den_watchdog.h"
#include "den_wheel.h"

/* 64,000 stereo frames is about 1.45 s at 44.1 kHz: enough for the audio
 * engine to start with room to spare, small enough to stay out of the way. */
#define SIM_PCM_CAPACITY 65536u

/* The firmware suite's flush bound, and the demo WAV's shape. 45 s at 44.1 kHz
 * is a track long enough to scroll through; the reader synthesises it, so the
 * 7.6 MiB never exists as a file. */
#define SIM_FLUSH_PASSES 512u
#define SIM_RING_DECODE_THRESHOLD 8192u
#define SIM_DEMO_FRAMES 1984500u
#define SIM_DEMO_DATA_BYTES (SIM_DEMO_FRAMES * 4u)
#define SIM_DEMO_WAV_BYTES (44u + SIM_DEMO_DATA_BYTES)
#define SIM_DEMO_TRACKS 8u
#define SIM_DEMO_TEXT_MAX 4096u
#define SIM_DEMO_INDEX_BYTES 32768u

#define SIM_PATH_BYTES 1024u
#define SIM_LONG_PATH_BYTES 512u

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

static den_app s_app;
static den_pmu s_pmu;
static den_backlight s_light;
static den_codec s_codec;
static den_i2s s_i2s;
static den_library_bridge s_library;
static den_playback_bridge s_playback;
static den_prefs s_prefs;

static uint8_t *s_state;
static struct den_state_media s_state_media;

static int16_t s_pcm_ring[SIM_PCM_CAPACITY * 2u];
static uint32_t s_pcm_read;
static uint32_t s_pcm_count;

static uint8_t s_started;
static uint8_t s_audio_pacing = 0u;
static uint8_t s_battery_percent = 100u;
static uint8_t s_battery_usb_present;

static uint8_t *s_demo_index;
static uint32_t s_demo_index_len;
static den_model_track s_demo_refs[SIM_DEMO_TRACKS];

/* --- the state partition, in host memory --------------------------------- */

static int32_t sim_state_read(void *context, uint64_t offset, void *buffer,
                              uint32_t length)
{
    (void)context;

    if (s_state == NULL)
        return -1;
    if (offset > (uint64_t)DEN_STATE_PARTITION_BYTES)
        return -1;
    if ((uint64_t)length > (uint64_t)DEN_STATE_PARTITION_BYTES - offset)
        return -1;
    memcpy(buffer, s_state + (size_t)offset, (size_t)length);
    return 0;
}

static int32_t sim_state_write(void *context, uint64_t offset,
                               const void *data, uint32_t length)
{
    (void)context;

    if (s_state == NULL)
        return -1;
    if (offset > (uint64_t)DEN_STATE_PARTITION_BYTES)
        return -1;
    if ((uint64_t)length > (uint64_t)DEN_STATE_PARTITION_BYTES - offset)
        return -1;
    memcpy(s_state + (size_t)offset, data, (size_t)length);
    return (int32_t)length;
}

static int32_t sim_state_flush(void *context)
{
    (void)context;
    return 0;
}

/* --- little-endian helpers for the demo index ---------------------------- */

static void sim_put16(uint8_t *at, uint16_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)(value >> 8);
}

static void sim_put32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
    at[2] = (uint8_t)((value >> 16) & 0xFFu);
    at[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void sim_put64(uint8_t *at, uint64_t value)
{
    sim_put32(at, (uint32_t)value);
    sim_put32(at + 4, (uint32_t)(value >> 32));
}

/* --- the demo collection ------------------------------------------------ */

struct sim_demo_track
{
    const char *path;
    const char *artist;
    const char *album;
    const char *title;
    uint16_t number;
    uint16_t year;
    uint32_t album_id;
    uint32_t artist_id;
};

/* The three music albums §4.3's first screen shows, plus one episode and one
 * chapter so the spoken screens have a row without a real file. Every record
 * is WAV and 45 s: the same synthesised stream, so Play is always audible. */
static const struct sim_demo_track s_demo_tracks[SIM_DEMO_TRACKS] = {
    { "/Music/Kind of Blue/01 So What.wav", "Miles Davis", "Kind of Blue",
      "So What", 1u, 1959u, 0u, 0u },
    { "/Music/Kind of Blue/02 Blue in Green.wav", "Miles Davis",
      "Kind of Blue", "Blue in Green", 2u, 1959u, 0u, 0u },
    { "/Music/Time Out/01 Take Five.wav", "Dave Brubeck", "Time Out",
      "Take Five", 1u, 1959u, 1u, 1u },
    { "/Music/Time Out/02 Blue Rondo a la Turk.wav", "Dave Brubeck",
      "Time Out", "Blue Rondo a la Turk", 2u, 1959u, 1u, 1u },
    { "/Music/Blue Train/01 Blue Train.wav", "John Coltrane", "Blue Train",
      "Blue Train", 1u, 1958u, 2u, 2u },
    { "/Music/Blue Train/02 Moment's Notice.wav", "John Coltrane",
      "Blue Train", "Moment's Notice", 2u, 1958u, 2u, 2u },
    { "podcasts/99-percent-invisible/ep01.wav", "Roman Mars",
      "99% Invisible", "The Sound of the City", 1u, 2024u, 3u, 3u },
    { "audiobooks/the-hobbit/ch01.wav", "J. R. R. Tolkien", "The Hobbit",
      "An Unexpected Party", 1u, 1937u, 4u, 4u }
};

struct sim_demo_stream
{
    uint32_t track;
};

static struct sim_demo_stream s_demo_streams[SIM_DEMO_TRACKS];

/* The precomputed orders of §9.9. The artist and album walks must keep each
 * group's records contiguous; the album order is also §4.9's artist-then-year
 * rule, which is why the two happen to agree for this small collection. */
static const uint32_t s_demo_artist_order[SIM_DEMO_TRACKS] = {
    2u, 3u, 7u, 4u, 5u, 0u, 1u, 6u
};
static const uint32_t s_demo_album_order[SIM_DEMO_TRACKS] = {
    2u, 3u, 7u, 4u, 5u, 0u, 1u, 6u
};
static const uint32_t s_demo_title_order[SIM_DEMO_TRACKS] = {
    7u, 1u, 3u, 4u, 5u, 0u, 2u, 6u
};
static const uint32_t s_demo_path_order[SIM_DEMO_TRACKS] = {
    4u, 5u, 0u, 1u, 2u, 3u, 7u, 6u
};

/* A..Z then the non-letter bucket. `first` is the artist-entry index where a
 * letter's run begins; the library checks that the A-Z values never go
 * backwards and resolves its ladder from these, exactly as it does for the
 * companion's real index. */
struct sim_demo_anchor
{
    uint32_t first;
    uint32_t count;
};

static const struct sim_demo_anchor s_demo_anchors[DEN_INDEX_ANCHOR_COUNT] = {
    { 0u, 0u }, { 0u, 0u }, { 0u, 0u }, { 0u, 1u }, { 1u, 0u },
    { 1u, 0u }, { 1u, 0u }, { 1u, 0u }, { 1u, 0u }, { 1u, 2u },
    { 3u, 0u }, { 3u, 0u }, { 3u, 1u }, { 4u, 0u }, { 4u, 0u },
    { 4u, 0u }, { 4u, 0u }, { 4u, 1u }, { 5u, 0u }, { 5u, 0u },
    { 5u, 0u }, { 5u, 0u }, { 5u, 0u }, { 5u, 0u }, { 5u, 0u },
    { 5u, 0u }, { 5u, 0u }
};

static int sim_text_add(uint8_t *file, uint64_t text_offset, uint32_t *used,
                        const char *text, uint32_t *offset)
{
    size_t length = strlen(text) + 1u;

    if ((uint64_t)*used + (uint64_t)length > (uint64_t)SIM_DEMO_TEXT_MAX)
        return -1;
    *offset = *used;
    memcpy(file + (size_t)text_offset + (size_t)*used, text, length);
    *used += (uint32_t)length;
    return 0;
}

static int sim_build_demo_index(void)
{
    const uint64_t records_offset = (uint64_t)DEN_INDEX_PAGE_BYTES;
    const uint64_t text_offset = records_offset + 4096u;
    uint64_t orders_offset;
    uint64_t anchors_offset;
    uint64_t seek_index_offset;
    uint64_t file_bytes;
    uint32_t text_used = 0u;
    uint32_t text_offsets[SIM_DEMO_TRACKS][4];
    uint32_t i;
    uint32_t order;
    uint8_t *file;

    free(s_demo_index);
    s_demo_index = NULL;
    s_demo_index_len = 0u;

    file = (uint8_t *)calloc(1u, (size_t)SIM_DEMO_INDEX_BYTES);
    if (file == NULL)
        return -1;

    for (i = 0u; i < SIM_DEMO_TRACKS; ++i) {
        const struct sim_demo_track *track = &s_demo_tracks[i];

        if (sim_text_add(file, text_offset, &text_used, track->path,
                         &text_offsets[i][0])
                != 0
            || sim_text_add(file, text_offset, &text_used, track->artist,
                            &text_offsets[i][1])
                   != 0
            || sim_text_add(file, text_offset, &text_used, track->album,
                            &text_offsets[i][2])
                   != 0
            || sim_text_add(file, text_offset, &text_used, track->title,
                            &text_offsets[i][3])
                   != 0) {
            free(file);
            return -1;
        }
    }

    orders_offset = text_offset + (uint64_t)text_used;
    orders_offset = (orders_offset + 3u) & ~(uint64_t)3u;
    anchors_offset =
        orders_offset + (uint64_t)DEN_INDEX_ORDER_COUNT * SIM_DEMO_TRACKS * 4u;
    seek_index_offset =
        anchors_offset + (uint64_t)DEN_INDEX_ANCHOR_COUNT * 8u;
    file_bytes = seek_index_offset;

    if (file_bytes > (uint64_t)SIM_DEMO_INDEX_BYTES) {
        free(file);
        return -1;
    }

    /* The header, in den_index.c's on-disk order. */
    sim_put32(file + 0, DEN_INDEX_MAGIC);
    sim_put16(file + 4, (uint16_t)DEN_INDEX_VERSION);
    sim_put16(file + 6, (uint16_t)DEN_INDEX_HEADER_BYTES);
    sim_put32(file + 8, DEN_INDEX_PAGE_BYTES);
    sim_put32(file + 12, DEN_INDEX_PAGE_SHIFT);
    sim_put32(file + 16, DEN_INDEX_RECORD_BYTES);
    sim_put32(file + 20, SIM_DEMO_TRACKS);
    sim_put64(file + 24, records_offset);
    sim_put64(file + 32, text_offset);
    sim_put64(file + 40, orders_offset);
    sim_put64(file + 48, anchors_offset);
    sim_put64(file + 56, seek_index_offset);
    sim_put64(file + 64, seek_index_offset);
    sim_put32(file + 72, 0u);
    sim_put32(file + 76, 0u);
    sim_put64(file + 80,
              (uint64_t)SIM_DEMO_TRACKS * DEN_INDEX_RECORD_BYTES);
    sim_put64(file + 88, (uint64_t)text_used);
    sim_put64(file + 96,
              (uint64_t)DEN_INDEX_ORDER_COUNT * SIM_DEMO_TRACKS * 4u);
    sim_put64(file + 104, (uint64_t)DEN_INDEX_ANCHOR_COUNT * 8u);
    sim_put64(file + 112, 0u);
    sim_put64(file + 120, 0u);

    for (i = 0u; i < SIM_DEMO_TRACKS; ++i) {
        const struct sim_demo_track *track = &s_demo_tracks[i];
        uint8_t *record =
            file + (size_t)records_offset + (size_t)i * DEN_INDEX_RECORD_BYTES;

        sim_put64(record, 0x1000000000000000ull + (uint64_t)i + 1u);
        sim_put32(record + 8, text_offsets[i][0]);
        sim_put32(record + 12, text_offsets[i][1]);
        sim_put32(record + 16, text_offsets[i][2]);
        sim_put32(record + 20, text_offsets[i][3]);
        sim_put32(record + 24, SIM_DEMO_WAV_BYTES);
        sim_put32(record + 28, 45000u);
        sim_put16(record + 32, track->number);
        sim_put16(record + 34, 1u);
        sim_put16(record + 36, track->year);
        record[38] = (uint8_t)DEN_INDEX_FORMAT_WAV;
        record[39] = 176u; /* 1,411 kbit/s in 8 kbit/s units */
        record[40] = 0u;
        record[41] = 0u;
        record[42] = 0u;
        record[43] = 0u;
        sim_put32(record + 44, track->album_id);
        sim_put32(record + 48, track->artist_id);
    }

    for (order = 0u; order < DEN_INDEX_ORDER_COUNT; ++order) {
        const uint32_t *source = NULL;

        if (order == DEN_INDEX_ORDER_ARTIST)
            source = s_demo_artist_order;
        else if (order == DEN_INDEX_ORDER_ALBUM)
            source = s_demo_album_order;
        else if (order == DEN_INDEX_ORDER_TITLE)
            source = s_demo_title_order;
        else
            source = s_demo_path_order;

        for (i = 0u; i < SIM_DEMO_TRACKS; ++i)
            sim_put32(file + (size_t)orders_offset
                          + (size_t)order * SIM_DEMO_TRACKS * 4u
                          + (size_t)i * 4u,
                      source[i]);
    }

    for (i = 0u; i < DEN_INDEX_ANCHOR_COUNT; ++i) {
        sim_put32(file + (size_t)anchors_offset + (size_t)i * 8u,
                  s_demo_anchors[i].first);
        sim_put32(file + (size_t)anchors_offset + (size_t)i * 8u + 4u,
                  s_demo_anchors[i].count);
    }

    for (i = 0u; i < SIM_DEMO_TRACKS; ++i) {
        s_demo_refs[i] = (den_model_track)(records_offset
                                           + (uint64_t)i
                                                 * DEN_INDEX_RECORD_BYTES
                                           + 1u);
        s_demo_streams[i].track = i;
    }

    s_demo_index = file;
    s_demo_index_len = (uint32_t)file_bytes;
    return 0;
}

static int sim_demo_index_read(void *context, uint64_t offset, void *buffer,
                               size_t length)
{
    (void)context;

    if ((s_demo_index == NULL) || (s_demo_index_len == 0u))
        return -1;
    if (offset > (uint64_t)s_demo_index_len)
        return -1;
    if ((uint64_t)length > (uint64_t)s_demo_index_len - offset)
        return -1;
    memcpy(buffer, s_demo_index + (size_t)offset, length);
    return 0;
}

/* --- the demo WAV: a clean integer chord, generated on demand ------------- */

#define SIM_TONE_POINTS 1024u
#define SIM_TONE_ATTACK 8192u

static int16_t s_sine_table[SIM_TONE_POINTS];
static int16_t s_triangle_table[SIM_TONE_POINTS];
static uint32_t s_demo_increment[SIM_DEMO_TRACKS][4];
static uint8_t s_tone_tables_ready;

static int16_t sim_sine_quarter(uint32_t step)
{
    const uint64_t pi = 100000u;
    uint64_t x = ((uint64_t)step * (pi / 2u)) / 256u;
    uint64_t product = x * (pi - x);
    uint64_t numerator = 16u * product;
    uint64_t denominator = 5u * pi * pi - 4u * product;

    return (int16_t)((numerator * 32767u) / denominator);
}

static void sim_tones_init(void)
{
    static const uint32_t roots[SIM_DEMO_TRACKS] = {
        196u, 220u, 247u, 262u, 294u, 330u, 349u, 392u
    };
    uint32_t i;
    uint32_t track;

    if (s_tone_tables_ready != 0u)
        return;

    for (i = 0u; i < 256u; ++i) {
        int16_t quarter = sim_sine_quarter(i);
        int16_t mirrored = sim_sine_quarter(256u - i);
        uint32_t level = i * 128u;

        s_sine_table[i] = quarter;
        s_sine_table[256u + i] = mirrored;
        s_sine_table[512u + i] = (int16_t)(-quarter);
        s_sine_table[768u + i] = (int16_t)(-mirrored);

        s_triangle_table[i] = (int16_t)level;
        s_triangle_table[256u + i] = (int16_t)((255u - i) * 128u);
        s_triangle_table[512u + i] = (int16_t)(-(int32_t)level);
        s_triangle_table[768u + i] = (int16_t)(-(int32_t)((255u - i) * 128u));
    }

    for (track = 0u; track < SIM_DEMO_TRACKS; ++track) {
        uint32_t root = roots[track];
        uint32_t frequencies[4];

        frequencies[0] = root;
        frequencies[1] = (root * 5u) / 4u;
        frequencies[2] = (root * 3u) / 2u;
        frequencies[3] = root / 2u;
        for (i = 0u; i < 4u; ++i) {
            /* A full 32-bit phase accumulator: the table is 1,024 entries, so
             * the top ten bits are the waveform index and 44,100 frames turn
             * the phase exactly once per second times the note's frequency. */
            s_demo_increment[track][i] =
                (uint32_t)((((uint64_t)frequencies[i]) << 32) / 44100u);
        }
    }

    s_tone_tables_ready = 1u;
}

static int32_t sim_oscillator(uint32_t increment, uint64_t frame,
                              uint8_t use_sine)
{
    uint32_t phase = (uint32_t)(frame * (uint64_t)increment);
    uint32_t index = (phase >> 22) & (SIM_TONE_POINTS - 1u);

    return (use_sine != 0u) ? (int32_t)s_sine_table[index]
                            : (int32_t)s_triangle_table[index];
}

static void sim_render_frame(uint32_t track, uint64_t frame, int16_t pair[2])
{
    uint8_t use_sine = ((track & 1u) != 0u) ? 1u : 0u;
    uint32_t envelope = SIM_TONE_ATTACK;
    int32_t mix;

    mix = sim_oscillator(s_demo_increment[track][0], frame, use_sine);
    mix += sim_oscillator(s_demo_increment[track][1], frame, use_sine);
    mix += sim_oscillator(s_demo_increment[track][2], frame, use_sine);
    mix += sim_oscillator(s_demo_increment[track][3], frame, use_sine) / 2;
    mix /= 4;

    if (frame < (uint64_t)SIM_TONE_ATTACK)
        envelope = (uint32_t)frame;
    else if (frame >= ((uint64_t)SIM_DEMO_FRAMES - SIM_TONE_ATTACK))
        envelope = (uint32_t)((uint64_t)SIM_DEMO_FRAMES - 1u - frame);

    mix = (mix * (int32_t)envelope) >> 13;

    pair[0] = (int16_t)mix;
    pair[1] = (int16_t)((mix * 7) / 8);
}

static uint8_t s_demo_wav_header[44];

static void sim_build_wav_header(void)
{
    memcpy(s_demo_wav_header, "RIFF", 4u);
    sim_put32(s_demo_wav_header + 4, 36u + SIM_DEMO_DATA_BYTES);
    memcpy(s_demo_wav_header + 8, "WAVE", 4u);
    memcpy(s_demo_wav_header + 12, "fmt ", 4u);
    sim_put32(s_demo_wav_header + 16, 16u);
    sim_put16(s_demo_wav_header + 20, 1u);      /* PCM */
    sim_put16(s_demo_wav_header + 22, 2u);      /* stereo */
    sim_put32(s_demo_wav_header + 24, 44100u);  /* rate */
    sim_put32(s_demo_wav_header + 28, 176400u); /* byte rate */
    sim_put16(s_demo_wav_header + 32, 4u);      /* block align */
    sim_put16(s_demo_wav_header + 34, 16u);     /* bits per sample */
    memcpy(s_demo_wav_header + 36, "data", 4u);
    sim_put32(s_demo_wav_header + 40, SIM_DEMO_DATA_BYTES);
}

static int sim_demo_read(void *context, uint64_t offset, void *buffer,
                         size_t length)
{
    struct sim_demo_stream *stream = (struct sim_demo_stream *)context;
    uint8_t *out = (uint8_t *)buffer;
    size_t pos = 0u;

    if ((stream == NULL) || (out == NULL))
        return -1;
    if (offset > (uint64_t)SIM_DEMO_WAV_BYTES)
        return -1;
    if ((uint64_t)length > (uint64_t)SIM_DEMO_WAV_BYTES - offset)
        return -1;

    while (pos < length) {
        uint64_t at = offset + (uint64_t)pos;

        if (at < 44u) {
            size_t chunk = (size_t)(44u - at);

            if (chunk > length - pos)
                chunk = length - pos;
            memcpy(out + pos, s_demo_wav_header + (size_t)at, chunk);
            pos += chunk;
        } else {
            uint64_t data_at = at - 44u;
            uint64_t frame = data_at / 4u;
            uint32_t within = (uint32_t)(data_at % 4u);
            uint8_t bytes[4];
            int16_t pair[2];
            size_t chunk = 4u - (size_t)within;

            if (frame >= (uint64_t)SIM_DEMO_FRAMES)
                return -1;
            if (chunk > length - pos)
                chunk = length - pos;

            sim_render_frame(stream->track, frame, pair);
            bytes[0] = (uint8_t)((uint16_t)pair[0] & 0xFFu);
            bytes[1] = (uint8_t)(((uint16_t)pair[0] >> 8) & 0xFFu);
            bytes[2] = (uint8_t)((uint16_t)pair[1] & 0xFFu);
            bytes[3] = (uint8_t)(((uint16_t)pair[1] >> 8) & 0xFFu);
            memcpy(out + pos, bytes + within, chunk);
            pos += chunk;
        }
    }
    return 0;
}

static int sim_demo_track_source(void *context, den_model_track track,
                                 den_playback_read_fn *out_read,
                                 void **out_context, uint64_t *out_length)
{
    uint32_t i;

    (void)context;

    if ((out_read == NULL) || (out_context == NULL) || (out_length == NULL))
        return -1;

    for (i = 0u; i < SIM_DEMO_TRACKS; ++i) {
        if (s_demo_refs[i] == track) {
            *out_read = sim_demo_read;
            *out_context = &s_demo_streams[i];
            *out_length = (uint64_t)SIM_DEMO_WAV_BYTES;
            return 0;
        }
    }
    return -1;
}

/* --- the capture ring ---------------------------------------------------- */

static void sim_pcm_push(const int16_t pair[2])
{
    uint32_t at;

    if (s_pcm_count >= SIM_PCM_CAPACITY) {
        s_pcm_read = (s_pcm_read + 1u) % SIM_PCM_CAPACITY;
        --s_pcm_count;
    }
    at = (s_pcm_read + s_pcm_count) % SIM_PCM_CAPACITY;
    s_pcm_ring[(size_t)at * 2u] = pair[0];
    s_pcm_ring[(size_t)at * 2u + 1u] = pair[1];
    ++s_pcm_count;
}

/* The simulator has no USB bridge poll: its battery entry supplies VBUS.
 * Like main.c, assign the interlock only after the app/battery update. */
static void sim_sync_standby_interlock(void)
{
    s_app.charging_active =
        ((s_battery_usb_present != 0u)
         || (s_app.ui_router.active == DEN_UI_SCREEN_CHARGING)) ? 1u : 0u;
}

/* One firmware pass, and the half the DMA has just been handed is copied out
 * before the next write can recycle it. The host model retires the channel on
 * every read, so `active` names the half that holds `added` fresh frames. */
static void sim_poll_once(void)
{
    uint32_t previous = s_i2s.frames_submitted;

    (void)den_app_poll_paced(&s_app, !s_audio_pacing || !s_playback.running ||
                             s_pcm_count < SIM_RING_DECODE_THRESHOLD);

    if ((s_i2s.frames_submitted > previous) && (s_i2s.active < 2u)) {
        uint32_t added = s_i2s.frames_submitted - previous;
        uint32_t half = (uint32_t)s_i2s.active;
        const int16_t *source = s_i2s.buf[half];
        uint32_t i;

        if (added > DEN_I2S_BUFFER_FRAMES)
            added = DEN_I2S_BUFFER_FRAMES;
        for (i = 0u; i < added; ++i)
            sim_pcm_push(&source[(size_t)i * 2u]);
    }
    sim_sync_standby_interlock();
}

static void sim_flush_display(void)
{
    uint32_t passes = 0u;

    while (((den_fb_dirty_rows(&s_app.bringup.fb) != 0u)
            || (s_app.bringup.fb.flushing != 0u))
           && (passes < SIM_FLUSH_PASSES)) {
        sim_poll_once();
        ++passes;
    }
}

/* --- the real volume: file readers --------------------------------------- */

struct sim_host_volume
{
    char root[SIM_PATH_BYTES];
    uint8_t *index;
    uint32_t index_length;
};

struct sim_file_context
{
    FILE *file;
    uint64_t length;
};

static struct sim_host_volume s_host;
static struct sim_file_context s_track_file;
static uint8_t s_host_active;

static void sim_close_track_file(void)
{
    if (s_track_file.file != NULL) {
        (void)fclose(s_track_file.file);
        s_track_file.file = NULL;
    }
    s_track_file.length = 0u;
}

static int sim_join_path(char *out, size_t capacity, const char *root,
                         const char *relative)
{
    int written;

    if ((out == NULL) || (root == NULL) || (relative == NULL)
        || (capacity == 0u))
        return -1;
    if (relative[0] == '/')
        written = snprintf(out, capacity, "%s%s", root, relative);
    else
        written = snprintf(out, capacity, "%s/%s", root, relative);
    if (written < 0)
        return -1;
    if ((size_t)written >= capacity)
        return -1;
    return 0;
}

static int sim_read_file(const char *path, uint8_t **out_bytes,
                         uint32_t *out_length, uint32_t max_bytes)
{
    FILE *file;
    off_t size;
    uint8_t *bytes;

    if ((path == NULL) || (out_bytes == NULL) || (out_length == NULL))
        return -1;
    *out_bytes = NULL;
    *out_length = 0u;

    file = fopen(path, "rb");
    if (file == NULL)
        return -1;
    if (fseeko(file, 0, SEEK_END) != 0) {
        (void)fclose(file);
        return -1;
    }
    size = ftello(file);
    if ((size <= 0) || ((uint64_t)size > (uint64_t)max_bytes)) {
        (void)fclose(file);
        return -1;
    }
    if (fseeko(file, 0, SEEK_SET) != 0) {
        (void)fclose(file);
        return -1;
    }

    bytes = (uint8_t *)malloc((size_t)size);
    if (bytes == NULL) {
        (void)fclose(file);
        return -1;
    }
    if (fread(bytes, 1u, (size_t)size, file) != (size_t)size) {
        free(bytes);
        (void)fclose(file);
        return -1;
    }
    (void)fclose(file);

    *out_bytes = bytes;
    *out_length = (uint32_t)size;
    return 0;
}

static int sim_read_relative(const char *relative, void *buffer,
                             size_t capacity, size_t *out_size)
{
    char path[SIM_PATH_BYTES];
    uint8_t *bytes = NULL;
    uint32_t length = 0u;

    if ((relative == NULL) || (buffer == NULL) || (out_size == NULL)
        || (s_host_active == 0u) || (capacity == 0u)
        || (capacity > 0xFFFFFFFFu))
        return -1;
    if (sim_join_path(path, sizeof path, s_host.root, relative) != 0)
        return -1;
    if (sim_read_file(path, &bytes, &length, (uint32_t)capacity) != 0)
        return -1;
    if ((size_t)length != capacity) {
        free(bytes);
        return -1;
    }
    memcpy(buffer, bytes, capacity);
    free(bytes);
    *out_size = capacity;
    return 0;
}

static int sim_host_index_read(void *context, uint64_t offset, void *buffer,
                               size_t length)
{
    struct sim_host_volume *volume = (struct sim_host_volume *)context;

    if ((volume == NULL) || (volume->index == NULL) || (volume->index_length == 0u))
        return -1;
    if (offset > (uint64_t)volume->index_length)
        return -1;
    if ((uint64_t)length > (uint64_t)volume->index_length - offset)
        return -1;
    memcpy(buffer, volume->index + (size_t)offset, length);
    return 0;
}

static int sim_host_cover_read(void *context, const char *path, void *buffer,
                               size_t capacity, size_t *out_size)
{
    (void)context;
    return sim_read_relative(path, buffer, capacity, out_size);
}

static int sim_host_lrc_read(void *context, const char *path, void *buffer,
                             size_t capacity, size_t *out_size)
{
    char full[SIM_PATH_BYTES];
    uint8_t *bytes = NULL;
    uint32_t length = 0u;

    (void)context;

    if ((path == NULL) || (buffer == NULL) || (out_size == NULL)
        || (s_host_active == 0u) || (capacity == 0u)
        || (capacity > 0xFFFFFFFFu))
        return -1;
    if (sim_join_path(full, sizeof full, s_host.root, path) != 0)
        return -1;
    if (sim_read_file(full, &bytes, &length, (uint32_t)capacity) != 0)
        return -1;
    memcpy(buffer, bytes, (size_t)length);
    free(bytes);
    *out_size = (size_t)length;
    return 0;
}

static int sim_host_settings_read(void *context, uint8_t *buffer,
                                  size_t capacity, size_t *out_size)
{
    char full[SIM_PATH_BYTES];
    uint8_t *bytes = NULL;
    uint32_t length = 0u;

    (void)context;

    if ((buffer == NULL) || (out_size == NULL) || (s_host_active == 0u)
        || (capacity == 0u) || (capacity > 0xFFFFFFFFu))
        return -1;
    if (sim_join_path(full, sizeof full, s_host.root, ".denpod/settings.bin")
        != 0)
        return -1;
    if (sim_read_file(full, &bytes, &length, (uint32_t)capacity) != 0)
        return -1;
    memcpy(buffer, bytes, (size_t)length);
    free(bytes);
    *out_size = (size_t)length;
    return 0;
}

static int sim_file_read(void *context, uint64_t offset, void *buffer,
                         size_t length)
{
    struct sim_file_context *file = (struct sim_file_context *)context;

    if ((file == NULL) || (file->file == NULL))
        return -1;
    if (offset > file->length)
        return -1;
    if ((uint64_t)length > file->length - offset)
        return -1;
    if (fseeko(file->file, (off_t)offset, SEEK_SET) != 0)
        return -1;
    if (fread(buffer, 1u, length, file->file) != length)
        return -1;
    return 0;
}

static int sim_host_track_source(void *context, den_model_track track,
                                 den_playback_read_fn *out_read,
                                 void **out_context, uint64_t *out_length)
{
    char relative[SIM_LONG_PATH_BYTES];
    char full[SIM_PATH_BYTES];
    FILE *file;
    off_t size;

    (void)context;
    sim_close_track_file();

    if ((s_host_active == 0u) || (out_read == NULL) || (out_context == NULL)
        || (out_length == NULL))
        return -1;
    if (den_model_library_path(&s_library.library, track, relative,
                               sizeof relative)
        != DEN_MODEL_LIBRARY_OK)
        return -1;
    if (sim_join_path(full, sizeof full, s_host.root, relative) != 0)
        return -1;

    file = fopen(full, "rb");
    if (file == NULL)
        return -1;
    if (fseeko(file, 0, SEEK_END) != 0) {
        (void)fclose(file);
        return -1;
    }
    size = ftello(file);
    if (size <= 0) {
        (void)fclose(file);
        return -1;
    }
    if (fseeko(file, 0, SEEK_SET) != 0) {
        (void)fclose(file);
        return -1;
    }

    s_track_file.file = file;
    s_track_file.length = (uint64_t)size;
    *out_read = sim_file_read;
    *out_context = &s_track_file;
    *out_length = (uint64_t)size;
    return 0;
}

static int sim_has_suffix(const char *text, const char *suffix)
{
    size_t text_length = strlen(text);
    size_t suffix_length = strlen(suffix);

    if (text_length < suffix_length)
        return 0;
    return (strcmp(text + (text_length - suffix_length), suffix) == 0) ? 1 : 0;
}

static void sim_strip_extension(char *out, size_t capacity, const char *name)
{
    const char *dot = strrchr(name, '.');
    size_t length = (dot != NULL) ? (size_t)(dot - name) : strlen(name);

    if (length >= capacity)
        length = capacity - 1u;
    memcpy(out, name, length);
    out[length] = '\0';
}

static void sim_scan_playlists(void)
{
    char directory[SIM_PATH_BYTES];
    DIR *dir;
    struct dirent *entry;

    if (sim_join_path(directory, sizeof directory, s_host.root, "Playlists")
        != 0)
        return;
    dir = opendir(directory);
    if (dir == NULL)
        return;

    while ((entry = readdir(dir)) != NULL) {
        char full[SIM_PATH_BYTES];
        char name[DEN_LIBRARY_ALBUM_TITLE_BYTES];
        uint8_t *bytes = NULL;
        uint32_t length = 0u;

        if ((entry->d_name[0] == '.')
            || ((sim_has_suffix(entry->d_name, ".m3u") == 0)
                && (sim_has_suffix(entry->d_name, ".m3u8") == 0)))
            continue;
        if (sim_join_path(full, sizeof full, directory, entry->d_name) != 0)
            continue;
        if (sim_read_file(full, &bytes, &length, DEN_LIBRARY_PLAYLIST_BYTES)
            != 0)
            continue;
        sim_strip_extension(name, sizeof name, entry->d_name);
        (void)den_library_bridge_add_playlist_m3u(
            &s_library, name, (const char *)bytes, (size_t)length);
        free(bytes);
    }
    (void)closedir(dir);
}

static void sim_import_settings(void)
{
    char full[SIM_PATH_BYTES];
    uint8_t *bytes = NULL;
    uint32_t length = 0u;

    if (sim_join_path(full, sizeof full, s_host.root, ".denpod/settings.bin")
        != 0)
        return;
    if (sim_read_file(full, &bytes, &length,
                      (uint32_t)DEN_PREFS_SETTINGS_BIN_BYTES)
        != 0)
        return;
    (void)den_app_import_settings_bin(&s_app, bytes, (size_t)length);
    free(bytes);
}

/* --- the library's two modes -------------------------------------------- */

static void sim_reset_playback_state(void)
{
    den_ui_now_playing *np = &s_app.ui_router.now_playing;

    den_playback_bridge_stop(&s_playback);
    den_playback_bridge_bind_library(&s_playback, NULL);
    (void)den_app_set_library(&s_app, NULL);
    den_playback_bridge_init(&s_playback, &s_app);
    den_playback_bridge_bind_audio(&s_playback, &s_codec, &s_i2s);

    np->view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    np->playing = 0u;
    np->progress_255 = 0u;
    np->volume_visible = 0u;
    np->vinyl_phase = 0u;
    np->cover_kind = 0u;
    np->queue_carrying = 0u;
    np->scrub_active = 0u;
    np->title = NULL;
    np->artist = NULL;
    np->album = NULL;
    np->track_of = NULL;
    np->elapsed = NULL;
    np->duration = NULL;
    np->remaining = NULL;
    np->format = NULL;
    np->cover_112 = NULL;
    den_library_bridge_waveform(NULL, 0u, np);
    np->lyrics = NULL;
    np->lyric_count = 0u;
    np->lyric_first = 0u;
    np->lyric_active = 0u;
    np->queue = NULL;
    np->queue_count = 0u;
    np->queue_selected = 0u;
    np->queue_first = 0u;
    np->queue_count_text = NULL;

    s_pcm_read = 0u;
    s_pcm_count = 0u;
}

static int sim_open_demo_library(void)
{
    sim_close_track_file();
    s_host_active = 0u;

    sim_reset_playback_state();
    den_library_bridge_close(&s_library);
    den_library_bridge_init(&s_library, &s_app);
    den_playback_bridge_set_track_source(&s_playback, sim_demo_track_source,
                                         NULL);

    if ((s_demo_index == NULL) || (s_demo_index_len == 0u))
        return -1;
    if (den_library_bridge_open_index(
            &s_library, sim_demo_index_read, NULL,
            (uint64_t)s_demo_index_len)
        != DEN_OK)
        return -1;

    (void)den_app_set_library(&s_app, &s_library);
    den_playback_bridge_bind_library(&s_playback, &s_library);
    return 0;
}

/* --- the exported API --------------------------------------------------- */

uint32_t den_sim_status_size(void)
{
    return (uint32_t)sizeof(den_sim_status);
}

static void sim_release(void)
{
    sim_close_track_file();
    free(s_host.index);
    s_host.index = NULL;
    s_host.index_length = 0u;
    s_host.root[0] = '\0';
    s_host_active = 0u;

    free(s_demo_index);
    s_demo_index = NULL;
    s_demo_index_len = 0u;

    free(s_state);
    s_state = NULL;

    s_pcm_read = 0u;
    s_pcm_count = 0u;
    s_started = 0u;
}

int den_sim_start(void)
{
    uint32_t i;
    int result = -1;

    (void)pthread_mutex_lock(&s_lock);
    if (s_started != 0u) {
        (void)pthread_mutex_unlock(&s_lock);
        return 0;
    }

    memset(&s_app, 0, sizeof s_app);
    memset(&s_pmu, 0, sizeof s_pmu);
    memset(&s_light, 0, sizeof s_light);
    memset(&s_codec, 0, sizeof s_codec);
    memset(&s_i2s, 0, sizeof s_i2s);
    memset(&s_library, 0, sizeof s_library);
    memset(&s_playback, 0, sizeof s_playback);
    memset(&s_prefs, 0, sizeof s_prefs);
    memset(&s_host, 0, sizeof s_host);
    memset(&s_track_file, 0, sizeof s_track_file);
    s_pcm_read = 0u;
    s_pcm_count = 0u;
    s_battery_percent = 100u;
    s_battery_usb_present = 0u;
    s_audio_pacing = 0u;

    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H,
                 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
    (void)den_time_init(den_fake_time_read);

    fp_register_region(s_app.bringup.pixels,
                       (uint32_t)sizeof s_app.bringup.pixels);
    fp_register_region(s_app.bringup.lli, (uint32_t)sizeof s_app.bringup.lli);

    if (den_pmu_init(&s_pmu) != DEN_OK)
        goto fail;
    if (den_backlight_init(&s_light, &s_pmu, 0x20u) != DEN_OK)
        goto fail;

    s_codec.pmu = &s_pmu;
    s_codec.sample_rate_hz = 44100u;
    s_codec.initialised = 1u;
    s_codec.muted = 1u;
    s_codec.volume = 0u;

    if (den_i2s_init(&s_i2s, 44100u) != DEN_OK)
        goto fail;

    s_state = (uint8_t *)calloc(1u, (size_t)DEN_STATE_PARTITION_BYTES);
    if (s_state == NULL)
        goto fail;
    s_state_media.context = NULL;
    s_state_media.read = sim_state_read;
    s_state_media.write = sim_state_write;
    s_state_media.flush = sim_state_flush;
    {
        struct den_state_log formatter;

        memset(&formatter, 0, sizeof formatter);
        if (den_state_log_format(&formatter, &s_state_media) != DEN_STATE_OK)
            goto fail;
    }
    if (den_prefs_open_media(&s_prefs, &s_state_media) != DEN_OK)
        goto fail;

    if (den_app_init(&s_app, den_board_6g_panel(), &s_light,
                     den_fake_wheel_read)
        != DEN_OK)
        goto fail;
    (void)den_app_set_prefs(&s_app, &s_prefs);

    for (i = 0u; i < 64u; ++i) {
        den_err status = den_app_poll(&s_app);

        if (status == DEN_OK)
            break;
        if (status == DEN_ERR_TIMEOUT)
            goto fail;
    }
    if (s_app.booted == 0u)
        goto fail;

    den_library_bridge_init(&s_library, &s_app);
    den_playback_bridge_init(&s_playback, &s_app);
    den_playback_bridge_bind_audio(&s_playback, &s_codec, &s_i2s);
    (void)den_app_set_playback(&s_app, &s_playback);

    sim_tones_init();
    sim_build_wav_header();
    if (sim_build_demo_index() != 0)
        goto fail;
    if (sim_open_demo_library() != 0)
        goto fail;

    sim_flush_display();
    s_started = 1u;
    result = 0;

fail:
    if (result != 0)
        sim_release();
    (void)pthread_mutex_unlock(&s_lock);
    return result;
}

void den_sim_stop(void)
{
    (void)pthread_mutex_lock(&s_lock);
    if (s_started != 0u) {
        den_playback_bridge_stop(&s_playback);
        den_library_bridge_close(&s_library);
        if (s_app.playback == &s_playback)
            s_app.playback = NULL;
        if (s_app.library == &s_library)
            s_app.library = NULL;
        s_prefs.log.open = 0u;
        s_prefs.open = 0u;
        sim_release();
    }
    (void)pthread_mutex_unlock(&s_lock);
}

int den_sim_load_volume(const char *root_dir)
{
    char path[SIM_PATH_BYTES];
    uint8_t *index_bytes = NULL;
    uint32_t index_length = 0u;
    size_t root_length;

    (void)pthread_mutex_lock(&s_lock);
    if ((s_started == 0u) || (root_dir == NULL)) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }

    root_length = strlen(root_dir);
    if (root_length + 1u > sizeof s_host.root) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }
    if (sim_join_path(path, sizeof path, root_dir, "denpod-index") != 0) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }
    if (sim_read_file(path, &index_bytes, &index_length,
                      64u * 1024u * 1024u)
        != 0) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }

    memcpy(s_host.root, root_dir, root_length + 1u);
    free(s_host.index);
    s_host.index = index_bytes;
    s_host.index_length = index_length;
    s_host_active = 1u;

    sim_close_track_file();
    sim_reset_playback_state();
    den_library_bridge_close(&s_library);
    den_library_bridge_init(&s_library, &s_app);

    if (den_library_bridge_open_index(&s_library, sim_host_index_read, &s_host,
                                      (uint64_t)index_length)
        != DEN_OK) {
        free(s_host.index);
        s_host.index = NULL;
        s_host.index_length = 0u;
        s_host.root[0] = '\0';
        s_host_active = 0u;
        (void)sim_open_demo_library();
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }

    den_library_bridge_set_cover_reader(&s_library, sim_host_cover_read, NULL);
    den_library_bridge_set_lrc_reader(&s_library, sim_host_lrc_read, NULL);
    den_library_bridge_set_settings_reader(&s_library, sim_host_settings_read,
                                           NULL);
    sim_import_settings();
    sim_scan_playlists();

    den_playback_bridge_set_track_source(&s_playback, sim_host_track_source,
                                         NULL);
    (void)den_app_set_library(&s_app, &s_library);
    den_playback_bridge_bind_library(&s_playback, &s_library);

    (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
    sim_flush_display();

    (void)pthread_mutex_unlock(&s_lock);
    return 0;
}

int den_sim_save_state_image(const char *path)
{
    FILE *file;
    size_t written;

    if (path == NULL)
        return -1;

    (void)pthread_mutex_lock(&s_lock);
    if ((s_state == NULL) || (s_started == 0u)) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }

    file = fopen(path, "wb");
    if (file == NULL) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }
    written = fwrite(s_state, 1u, (size_t)DEN_STATE_PARTITION_BYTES, file);
    if (written != (size_t)DEN_STATE_PARTITION_BYTES) {
        (void)fclose(file);
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }
    if (fclose(file) != 0) {
        (void)pthread_mutex_unlock(&s_lock);
        return -1;
    }
    (void)pthread_mutex_unlock(&s_lock);
    return 0;
}

void den_sim_set_audio_pacing(int enabled)
{
    (void)pthread_mutex_lock(&s_lock);
    s_audio_pacing = (enabled != 0) ? 1u : 0u;
    (void)pthread_mutex_unlock(&s_lock);
}

void den_sim_advance_us(uint64_t delta_us)
{
    uint64_t remaining;

    (void)pthread_mutex_lock(&s_lock);
    if (s_started == 0u) {
        (void)pthread_mutex_unlock(&s_lock);
        return;
    }

    remaining = delta_us;
    while (remaining > 0u) {
        uint32_t step =
            (remaining > 4000u) ? 4000u : (uint32_t)remaining;

        den_fake_time_advance(step);
        sim_poll_once();
        remaining -= step;
    }

    if ((s_audio_pacing == 0u)
        || (den_fb_dirty_rows(&s_app.bringup.fb) != 0u)
        || (s_app.bringup.fb.flushing != 0u))
        sim_flush_display();

    (void)pthread_mutex_unlock(&s_lock);
}

void den_sim_wheel_turn(int32_t detents)
{
    uint32_t count;
    uint32_t i;
    int direction;

    (void)pthread_mutex_lock(&s_lock);
    if ((s_started == 0u) || (detents == 0)) {
        (void)pthread_mutex_unlock(&s_lock);
        return;
    }

    direction = (detents > 0) ? 1 : -1;
    count = (uint32_t)((detents < 0) ? -(int64_t)detents : (int64_t)detents);

    for (i = 0u; i < count; ++i) {
        uint32_t quarter;

        for (quarter = 0u; quarter < 4u; ++quarter) {
            den_fake_wheel_quarter(direction);
            den_fake_time_advance(1000u);
            sim_poll_once();
        }
        sim_flush_display();
    }
    (void)pthread_mutex_unlock(&s_lock);
}

void den_sim_button(uint32_t mask, int32_t down)
{
    uint32_t i;

    (void)pthread_mutex_lock(&s_lock);
    if (s_started == 0u) {
        (void)pthread_mutex_unlock(&s_lock);
        return;
    }

    den_fake_wheel_press(mask, (down != 0) ? 1 : 0);
    for (i = 0u; i < 4u; ++i) {
        den_fake_time_advance(4000u);
        sim_poll_once();
    }
    sim_flush_display();
    (void)pthread_mutex_unlock(&s_lock);
}

void den_sim_set_battery(uint8_t percent, uint8_t usb_present,
                         uint8_t charging)
{
    den_battery_status battery;

    (void)pthread_mutex_lock(&s_lock);
    if (s_started == 0u) {
        (void)pthread_mutex_unlock(&s_lock);
        return;
    }

    memset(&battery, 0, sizeof battery);
    battery.millivolts = (uint16_t)(3300u + (uint32_t)percent * 9u);
    battery.percent = percent;
    battery.charging = (charging != 0u) ? 1u : 0u;
    battery.full = ((percent >= 100u) && (charging != 0u)) ? 1u : 0u;
    battery.usb_present = (usb_present != 0u) ? 1u : 0u;

    s_battery_percent = percent;
    s_battery_usb_present = (usb_present != 0u) ? 1u : 0u;
    (void)den_app_update_battery(&s_app, &battery, 0u);
    sim_sync_standby_interlock();
    sim_flush_display();
    (void)pthread_mutex_unlock(&s_lock);
}

void den_sim_show_screen(uint32_t screen_id)
{
    (void)pthread_mutex_lock(&s_lock);
    if ((s_started == 0u)
        || (screen_id >= (uint32_t)DEN_UI_SCREEN_COUNT)) {
        (void)pthread_mutex_unlock(&s_lock);
        return;
    }

    /* An explicit jump is not a button: it starts from the Root so a screen
     * the caller names is reachable even when the product's stack is already
     * four deep (§4.2). ROOT itself is the hold. */
    if (screen_id != (uint32_t)DEN_UI_SCREEN_ROOT)
        (void)den_app_show_screen(&s_app, DEN_UI_SCREEN_ROOT);
    (void)den_app_show_screen(&s_app, (den_ui_screen)screen_id);
    sim_sync_standby_interlock();
    sim_flush_display();
    (void)pthread_mutex_unlock(&s_lock);
}

uint32_t den_sim_copy_rgba(uint8_t *rgba_out, uint32_t capacity_bytes)
{
    const fp_state *panel;
    uint32_t hash;
    uint32_t x;
    uint32_t y;

    (void)pthread_mutex_lock(&s_lock);
    if ((rgba_out == NULL) || (capacity_bytes < DEN_SIM_RGBA_BYTES)
        || (s_started == 0u)) {
        (void)pthread_mutex_unlock(&s_lock);
        return 0u;
    }

    panel = fp_get();
    for (y = 0u; y < DEN_SIM_HEIGHT; ++y) {
        for (x = 0u; x < DEN_SIM_WIDTH; ++x) {
            uint8_t *pixel =
                rgba_out + ((size_t)y * DEN_SIM_WIDTH + (size_t)x) * 4u;

            if ((panel->display_on == 0u) || (panel->light_on == 0u)) {
                pixel[0] = 12u;
                pixel[1] = 12u;
                pixel[2] = 12u;
                pixel[3] = 255u;
            } else {
                uint16_t colour = fp_pixel((uint16_t)x, (uint16_t)y);
                uint32_t red = ((uint32_t)(colour >> 11) & 0x1Fu) * 255u;
                uint32_t green = ((uint32_t)(colour >> 5) & 0x3Fu) * 255u;
                uint32_t blue = ((uint32_t)colour & 0x1Fu) * 255u;

                pixel[0] = (uint8_t)(red / 31u);
                pixel[1] = (uint8_t)(green / 63u);
                pixel[2] = (uint8_t)(blue / 31u);
                pixel[3] = 255u;
            }
        }
    }

    hash = fp_hash();
    hash ^= (uint32_t)panel->light_on << 31;
    hash ^= (uint32_t)panel->display_on << 30;
    (void)pthread_mutex_unlock(&s_lock);
    return hash;
}

uint32_t den_sim_pull_pcm(int16_t *interleaved_out, uint32_t max_frames,
                          uint32_t *out_sample_rate, uint8_t *out_volume_255,
                          uint8_t *out_muted)
{
    uint32_t frames;

    (void)pthread_mutex_lock(&s_lock);
    if (out_sample_rate != NULL)
        *out_sample_rate = s_i2s.sample_rate_hz;
    if (out_volume_255 != NULL)
        *out_volume_255 = s_app.ui_router.now_playing.volume_255;
    if (out_muted != NULL)
        *out_muted = s_codec.muted;

    if ((s_started == 0u) || (interleaved_out == NULL) || (max_frames == 0u)) {
        (void)pthread_mutex_unlock(&s_lock);
        return 0u;
    }

    frames = (max_frames < s_pcm_count) ? max_frames : s_pcm_count;
    if (frames > 0u) {
        uint32_t i;

        for (i = 0u; i < frames; ++i) {
            uint32_t from = (s_pcm_read + i) % SIM_PCM_CAPACITY;

            interleaved_out[(size_t)i * 2u] = s_pcm_ring[(size_t)from * 2u];
            interleaved_out[(size_t)i * 2u + 1u] =
                s_pcm_ring[(size_t)from * 2u + 1u];
        }
        s_pcm_read = (s_pcm_read + frames) % SIM_PCM_CAPACITY;
        s_pcm_count -= frames;
    }
    (void)pthread_mutex_unlock(&s_lock);
    return frames;
}

static void sim_copy_text(char *out, size_t capacity, const char *text)
{
    size_t i = 0u;

    if (capacity == 0u)
        return;
    if (text != NULL) {
        while ((i + 1u < capacity) && (text[i] != '\0')) {
            out[i] = text[i];
            ++i;
        }
    }
    out[i] = '\0';
}

void den_sim_get_state(den_sim_status *out)
{
    if (out == NULL)
        return;

    (void)pthread_mutex_lock(&s_lock);
    memset(out, 0, sizeof *out);
    if (s_started == 0u) {
        (void)pthread_mutex_unlock(&s_lock);
        return;
    }

    out->screen = (uint32_t)s_app.ui_router.active;
    out->sample_rate_hz = s_i2s.sample_rate_hz;
    out->elapsed_ms = den_playback_bridge_elapsed(&s_playback);
    out->duration_ms = s_playback.duration_ms;
    out->watchdog_slips = den_watchdog_total(&s_app.watchdog);
    out->pcm_buffered_frames = s_pcm_count;
    out->booted = s_app.booted;
    out->backlight_on = fp_get()->light_on;
    out->display_on = fp_get()->display_on;
    out->playing = s_playback.running;
    out->muted = s_codec.muted;
    out->volume_255 = s_app.ui_router.now_playing.volume_255;
    out->battery_percent = s_battery_percent;
    out->safe_mode = den_ui_router_safe_mode(&s_app.ui_router);

    sim_copy_text(out->title, sizeof out->title,
                  s_app.ui_router.now_playing.title);
    sim_copy_text(out->artist, sizeof out->artist,
                  s_app.ui_router.now_playing.artist);
    sim_copy_text(out->album, sizeof out->album,
                  s_app.ui_router.now_playing.album);
    sim_copy_text(out->format, sizeof out->format,
                  s_app.ui_router.now_playing.format);

    if (s_prefs.open != 0u) {
        den_prefs_scrobble_record scrobbles[DEN_PREFS_SCROBBLE_RING_SLOTS];
        uint32_t count = 0u;

        if (den_prefs_load_scrobbles(&s_prefs, scrobbles,
                                     DEN_PREFS_SCROBBLE_RING_SLOTS, &count)
            == DEN_OK)
            out->scrobble_count = count;
    }
    (void)pthread_mutex_unlock(&s_lock);
}
