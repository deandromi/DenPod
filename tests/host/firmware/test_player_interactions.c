/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_player_interactions.c — Wave 4 firmware player-interactions verification.
 *
 * Covers, on the host against fake HAL models (§14.5 tested, not run):
 *   - den_prefs extra settings, Queue (type 3), Failure (type 4), settings.bin
 *   - den_library_bridge hash lookup, seek anchors, ladder letter, .lrc, degraded
 *   - den_playback_bridge shuffle/repeat/sleep-album/prev-3s/history/seek/scrub/
 *     queue carry & persistence/true gapless/custom EQ/ReplayGain/lyrics/bad track,
 *     paused Next/Prev staging silently, explicit play-from-here sounding, and a
 *     carry dropped in place (never a manual Next) at a natural track end
 *   - den_app hold timers (PLAY, CENTRE, PREV/NEXT scrub, MENU cancel, ladder)
 *     and Error screen -> 3 s hold -> 10 s Safe Mode countdown.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_app.h"
#include "den_audio_eq.h"
#include "den_audio_rg.h"
#include "den_board_6g.h"
#include "den_crc32c.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
#include "den_library_bridge.h"
#include "den_model_library.h"
#include "den_model_playback.h"
#include "den_model_queue.h"
#include "den_playback_bridge.h"
#include "den_prefs.h"
#include "den_prefs_otg.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "den_wheel.h"
#include "index_fixture.h"
#include "state_media.h"

#define TEST_LEVEL 0x20u
#define WAV_SMALL_FRAMES 4410u
#define WAV_ID3_PAD 128u
#define WAV_SMALL_BYTES (44u + WAV_SMALL_FRAMES * 4u)
#define WAV_RG_BYTES (44u + WAV_ID3_PAD + WAV_SMALL_FRAMES * 4u)

struct wav_buf
{
    uint8_t bytes[WAV_RG_BYTES];
    uint32_t size;
};

static den_app app;
static den_pmu pmu;
static den_backlight light;
static den_prefs prefs;
static den_prefs prefs_again;
static den_library_bridge library;
static den_playback_bridge playback;
static den_codec codec;
static den_i2s i2s;
static struct index_fixture fx;
static struct wav_buf wav_a;
static struct wav_buf wav_b;
static struct wav_buf wav_rg;
static uint8_t mp3_dummy[24576];

struct test_source_map
{
    den_model_track bad_track;
    den_model_track unopenable_track;
    den_model_track rg_track;
    den_model_track mp3_track;
    den_model_track wav_a_track;
    den_model_track wav_b_track;
    uint32_t fail_calls;
};

static struct test_source_map src_map;
static uint32_t s_wave_reads;

struct test_lrc_ctx
{
    const char *text;
};

static struct test_lrc_ctx lrc_ctx;

struct test_settings_ctx
{
    uint8_t bytes[DEN_PREFS_SETTINGS_BIN_BYTES];
    size_t size;
};

static struct test_settings_ctx settings_ctx;

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4u, (uint32_t)(v >> 32));
}

static void build_wav(struct wav_buf *w, uint32_t frames, int16_t amp)
{
    uint32_t data_bytes = frames * 4u;
    uint32_t i;

    memset(w, 0, sizeof *w);
    memcpy(w->bytes, "RIFF", 4u);
    put_le32(&w->bytes[4], 36u + data_bytes);
    memcpy(&w->bytes[8], "WAVE", 4u);
    memcpy(&w->bytes[12], "fmt ", 4u);
    put_le32(&w->bytes[16], 16u);
    put_le16(&w->bytes[20], 1u);
    put_le16(&w->bytes[22], 2u);
    put_le32(&w->bytes[24], 44100u);
    put_le32(&w->bytes[28], 176400u);
    put_le16(&w->bytes[32], 4u);
    put_le16(&w->bytes[34], 16u);
    memcpy(&w->bytes[36], "data", 4u);
    put_le32(&w->bytes[40], data_bytes);
    for (i = 0u; i < frames; ++i)
    {
        int16_t s = (int16_t)(amp + (int16_t)(i & 0xFFu));

        put_le16(&w->bytes[44u + i * 4u], (uint16_t)s);
        put_le16(&w->bytes[46u + i * 4u], (uint16_t)s);
    }
    w->size = 44u + data_bytes;
}

static void build_wav_with_rg(struct wav_buf *w, uint32_t frames)
{
    static const char txxx[] = "\x00REPLAYGAIN_TRACK_GAIN\0-6.00 dB";
    uint32_t tlen = (uint32_t)(sizeof(txxx) - 1u);
    uint32_t id3_len = 20u + tlen;
    uint32_t id3_padded = (id3_len + 1u) & ~1u;
    uint32_t data_bytes = frames * 4u;
    uint32_t pos = 0u;
    uint32_t i;

    memset(w, 0, sizeof *w);
    memcpy(w->bytes, "RIFF", 4u);
    memcpy(&w->bytes[8], "WAVE", 4u);
    memcpy(&w->bytes[12], "fmt ", 4u);
    put_le32(&w->bytes[16], 16u);
    put_le16(&w->bytes[20], 1u);
    put_le16(&w->bytes[22], 2u);
    put_le32(&w->bytes[24], 44100u);
    put_le32(&w->bytes[28], 176400u);
    put_le16(&w->bytes[32], 4u);
    put_le16(&w->bytes[34], 16u);
    pos = 36u;

    memcpy(&w->bytes[pos], "id3 ", 4u);
    put_le32(&w->bytes[pos + 4u], id3_len);
    memcpy(&w->bytes[pos + 8u], "ID3\x03\x00\x00", 6u);
    w->bytes[pos + 8u + 9u] = (uint8_t)(10u + tlen);
    memcpy(&w->bytes[pos + 8u + 10u], "TXXX", 4u);
    w->bytes[pos + 8u + 17u] = (uint8_t)tlen;
    memcpy(&w->bytes[pos + 8u + 20u], txxx, tlen);
    pos += 8u + id3_padded;

    memcpy(&w->bytes[pos], "data", 4u);
    put_le32(&w->bytes[pos + 4u], data_bytes);
    pos += 8u;
    for (i = 0u; i < frames; ++i)
    {
        put_le16(&w->bytes[pos + i * 4u], (uint16_t)(1000u + (i & 0x7Fu)));
        put_le16(&w->bytes[pos + i * 4u + 2u],
                 (uint16_t)(1000u + (i & 0x7Fu)));
    }
    w->size = pos + data_bytes;
    put_le32(&w->bytes[4], w->size - 8u);
}

static int wav_read_cb(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    const struct wav_buf *w = (const struct wav_buf *)context;

    if ((w == NULL) || (offset > (uint64_t)w->size)
        || ((uint64_t)length > (uint64_t)w->size - offset))
        return -1;
    memcpy(buffer, w->bytes + (size_t)offset, length);
    s_wave_reads++;
    return 0;
}

static int mp3_read_cb(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    (void)context;
    if ((offset > (uint64_t)sizeof mp3_dummy)
        || ((uint64_t)length > (uint64_t)sizeof mp3_dummy - offset))
        return -1;
    memcpy(buffer, mp3_dummy + (size_t)offset, length);
    return 0;
}

static int bad_read_cb(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    static const uint8_t bad_hdr[64] = {
        'B', 'A', 'D', '!', 0, 0, 0, 0
    };

    (void)context;
    if ((offset > 64u) || (length > 64u - (size_t)offset))
        return -1;
    memcpy(buffer, bad_hdr + (size_t)offset, length);
    return 0;
}

static void build_mp3_dummy(void)
{
    uint32_t pos = 0u;

    memset(mp3_dummy, 0, sizeof mp3_dummy);
    while (pos + 417u <= (uint32_t)sizeof mp3_dummy)
    {
        mp3_dummy[pos] = 0xFFu;
        mp3_dummy[pos + 1u] = 0xFBu;
        mp3_dummy[pos + 2u] = 0x90u;
        mp3_dummy[pos + 3u] = 0x00u;
        pos += 417u;
    }
}

static int fixture_read_cb(void *context, uint64_t offset, void *buffer,
                           size_t length)
{
    const struct index_fixture *f = (const struct index_fixture *)context;

    if ((f == NULL) || (offset > (uint64_t)f->size)
        || ((uint64_t)length > (uint64_t)f->size - offset))
        return -1;
    memcpy(buffer, f->bytes + (size_t)offset, length);
    return 0;
}

static int map_track_source(void *context, den_model_track track,
                            den_playback_read_fn *out_read, void **out_ctx,
                            uint64_t *out_len)
{
    struct test_source_map *m = (struct test_source_map *)context;

    if ((m->bad_track != DEN_MODEL_TRACK_NONE) && (track == m->bad_track))
    {
        ++m->fail_calls;
        *out_read = bad_read_cb;
        *out_ctx = NULL;
        *out_len = 64u;
        return 0;
    }
    if ((m->unopenable_track != DEN_MODEL_TRACK_NONE)
        && (track == m->unopenable_track))
    {
        ++m->fail_calls;
        return -1;
    }
    if ((m->rg_track != DEN_MODEL_TRACK_NONE) && (track == m->rg_track))
    {
        *out_read = wav_read_cb;
        *out_ctx = &wav_rg;
        *out_len = wav_rg.size;
        return 0;
    }
    if ((m->mp3_track != DEN_MODEL_TRACK_NONE) && (track == m->mp3_track))
    {
        *out_read = mp3_read_cb;
        *out_ctx = mp3_dummy;
        *out_len = (uint64_t)sizeof mp3_dummy;
        return 0;
    }
    if ((m->wav_b_track != DEN_MODEL_TRACK_NONE) && (track == m->wav_b_track))
    {
        *out_read = wav_read_cb;
        *out_ctx = &wav_b;
        *out_len = wav_b.size;
        return 0;
    }
    *out_read = wav_read_cb;
    *out_ctx = &wav_a;
    *out_len = wav_a.size;
    return 0;
}

static int test_lrc_read(void *context, const char *path, void *buffer,
                         size_t capacity, size_t *out_size)
{
    struct test_lrc_ctx *ctx = (struct test_lrc_ctx *)context;
    size_t len;

    (void)path;
    if ((ctx == NULL) || (ctx->text == NULL))
        return -1;
    len = strlen(ctx->text);
    if (len >= capacity)
        return -1;
    memcpy(buffer, ctx->text, len + 1u);
    *out_size = len;
    return 0;
}

static int test_settings_read(void *context, uint8_t *buffer, size_t capacity,
                              size_t *out_size)
{
    struct test_settings_ctx *ctx = (struct test_settings_ctx *)context;

    if ((ctx == NULL) || (ctx->size == 0u) || (ctx->size > capacity))
        return -1;
    memcpy(buffer, ctx->bytes, ctx->size);
    *out_size = ctx->size;
    return 0;
}

static void build_settings_bin(uint8_t out[DEN_PREFS_SETTINGS_BIN_BYTES],
                               uint8_t accent, uint8_t backlight,
                               uint8_t shuffle, uint8_t repeat,
                               uint8_t vol_limit, uint8_t eq_preset,
                               uint8_t volume_255, uint8_t album_list,
                               uint8_t show_format, uint8_t rg_mode,
                               uint8_t eq_custom_active,
                               const int8_t bands[5], uint64_t ts)
{
    uint32_t crc;
    uint32_t i;

    memset(out, 0, DEN_PREFS_SETTINGS_BIN_BYTES);
    put_le32(&out[0], DEN_PREFS_SETTINGS_BIN_MAGIC);
    put_le16(&out[4], DEN_PREFS_SETTINGS_BIN_VERSION);
    put_le16(&out[6],
             (eq_custom_active != 0u) ? DEN_PREFS_SETTINGS_FLAG_EQ_CUSTOM : 0u);
    out[8] = accent;
    out[9] = backlight;
    out[10] = shuffle;
    out[11] = repeat;
    out[12] = vol_limit;
    out[13] = eq_preset;
    out[14] = volume_255;
    out[15] = album_list;
    out[16] = show_format;
    out[17] = rg_mode;
    for (i = 0u; i < 5u; ++i)
        out[18u + i] = (uint8_t)bands[i];
    out[23] = 0u;
    put_le64(&out[24], ts);
    crc = den_crc32c(0u, out, 60u);
    put_le32(&out[60], crc);
}

static int boot_full_env(uint8_t with_prefs)
{
    uint32_t i;
    den_err status = DEN_ERR_BUSY;

    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H, 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
    (void)den_time_init(den_fake_time_read);

    memset(&app, 0, sizeof app);
    memset(&pmu, 0, sizeof pmu);
    memset(&light, 0, sizeof light);
    memset(&prefs, 0, sizeof prefs);
    memset(&prefs_again, 0, sizeof prefs_again);
    memset(&library, 0, sizeof library);
    memset(&playback, 0, sizeof playback);
    memset(&src_map, 0, sizeof src_map);
    src_map.unopenable_track = DEN_MODEL_TRACK_NONE;

    fp_register_region(app.bringup.pixels, (uint32_t)sizeof app.bringup.pixels);
    fp_register_region(app.bringup.lli, (uint32_t)sizeof app.bringup.lli);

    CHECK_EQ(den_pmu_init(&pmu), DEN_OK);
    CHECK_EQ(den_backlight_init(&light, &pmu, (uint8_t)TEST_LEVEL), DEN_OK);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), &light,
                          den_fake_wheel_read),
             DEN_OK);
    if (with_prefs != 0u)
    {
        struct den_state_media handle;

        if (tsm_init() != 0)
            return 1;
        if (tsm_format() != 0)
            return 1;
        handle = tsm_handle();
        CHECK_EQ(den_prefs_open_media(&prefs, &handle), DEN_OK);
        CHECK_EQ(den_app_set_prefs(&app, &prefs), DEN_OK);
    }
    for (i = 0u; i < 16u; ++i)
    {
        status = den_app_poll(&app);
        if (status != DEN_ERR_BUSY)
            break;
    }
    CHECK_EQ(status, DEN_OK);

    den_library_bridge_init(&library, &app);
    den_playback_bridge_init(&playback, &app);
    CHECK_EQ(den_app_set_library(&app, &library), DEN_OK);
    CHECK_EQ(den_app_set_playback(&app, &playback), DEN_OK);
    return 0;
}

/* Bind the fake output the way test_audio_output.c does: the codec model in
 * the state den_codec_init leaves it (initialised, master mute engaged; the
 * fake I2C answers its bus writes) and a real I2S object whose halves retire
 * one per write. Only the transport cases bind it; the rest drive the ring. */
static int bind_fake_audio(void)
{
    memset(&codec, 0, sizeof codec);
    memset(&i2s, 0, sizeof i2s);
    codec.pmu = &pmu;
    codec.sample_rate_hz = 44100u;
    codec.initialised = 1u;
    codec.muted = 1u;
    if (den_i2s_init(&i2s, 44100u) != DEN_OK)
        return 1;
    den_playback_bridge_bind_audio(&playback, &codec, &i2s);
    return 0;
}

static int open_fixture_library(uint32_t records)
{
    index_fixture_free(&fx);
    CHECK_EQ(index_fixture_build(&fx, records, 0u, 1u), 0);
    CHECK_EQ(den_library_bridge_open_index(&library, fixture_read_cb, &fx,
                                           (uint64_t)fx.size),
             DEN_OK);
    CHECK_EQ(den_app_update_about(&app), DEN_OK);
    den_playback_bridge_bind_library(&playback, &library);
    den_playback_bridge_set_track_source(&playback, map_track_source, &src_map);
    return 0;
}

static void pump_app(uint32_t passes, uint32_t step_us)
{
    uint32_t i;

    for (i = 0u; i < passes; ++i)
    {
        den_fake_time_advance(step_us);
        (void)den_app_poll(&app);
    }
}

static void wheel_down(uint32_t raw_mask)
{
    den_fake_wheel_press(raw_mask, 1);
    pump_app(1u, 1000u);
    pump_app(1u, DEN_WHEEL_DEBOUNCE_US);
}

static void wheel_up(uint32_t raw_mask)
{
    den_fake_wheel_press(raw_mask, 0);
    pump_app(1u, 1000u);
    pump_app(1u, DEN_WHEEL_DEBOUNCE_US);
}

/* --- Case 1: den_prefs extensions & den_app_import_settings_bin ---------- */
static int case_prefs_extra_and_import_settings(void)
{
    struct den_state_media handle;
    uint8_t av = 0u;
    uint8_t sf = 0u;
    uint8_t rg = 0u;
    den_prefs_eq_custom eqc_in;
    den_prefs_eq_custom eqc_out;
    uint64_t ts = 0u;
    den_prefs_queue_record q_in;
    den_prefs_queue_record q_out;
    den_prefs_failure_record f_out;
    uint8_t bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    static const int8_t custom_bands[5] = { 5, 2, 0, -3, 4 };
    int8_t read_bands[5];
    uint32_t writes_before;

    if (boot_full_env(1u) != 0)
        return 1;
    handle = tsm_handle();

    CHECK_EQ(den_prefs_save_album_view(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_prefs_save_show_format(&prefs, 1u), DEN_OK);
    CHECK_EQ(den_prefs_save_replaygain(&prefs, (uint8_t)DEN_UI_RG_ALBUM),
             DEN_OK);
    eqc_in.active = 1u;
    eqc_in.bands[0] = 4;
    eqc_in.bands[1] = 2;
    eqc_in.bands[2] = 0;
    eqc_in.bands[3] = -2;
    eqc_in.bands[4] = -4;
    CHECK_EQ(den_prefs_save_eq_custom(&prefs, &eqc_in), DEN_OK);
    CHECK_EQ(den_prefs_save_settings_ts(&prefs, 0x1122334455667788ULL), DEN_OK);

    memset(&q_in, 0, sizeof q_in);
    q_in.count = 3u;
    q_in.cursor = 1u;
    q_in.elapsed_ms = 4200u;
    q_in.hashes[0] = 0x11ULL;
    q_in.hashes[1] = 0x22ULL;
    q_in.hashes[2] = 0x33ULL;
    CHECK_EQ(den_prefs_save_queue(&prefs, &q_in), DEN_OK);
    CHECK_EQ(den_prefs_log_failure(&prefs, DEN_PREFS_FAIL_SRC_FIRMWARE, 42u,
                                   99u, 0xCAFEBABEULL),
             DEN_OK);

    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_prefs_load_album_view(&prefs_again, &av), DEN_OK);
    CHECK_EQ(av, 1u);
    CHECK_EQ(den_prefs_load_show_format(&prefs_again, &sf), DEN_OK);
    CHECK_EQ(sf, 1u);
    CHECK_EQ(den_prefs_load_replaygain(&prefs_again, &rg), DEN_OK);
    CHECK_EQ(rg, (uint8_t)DEN_UI_RG_ALBUM);
    memset(&eqc_out, 0, sizeof eqc_out);
    CHECK_EQ(den_prefs_load_eq_custom(&prefs_again, &eqc_out), DEN_OK);
    CHECK_EQ(eqc_out.active, 1u);
    CHECK_EQ(eqc_out.bands[0], 4);
    CHECK_EQ(eqc_out.bands[4], -4);
    CHECK_EQ(den_prefs_load_settings_ts(&prefs_again, &ts), DEN_OK);
    CHECK_EQ(ts, 0x1122334455667788ULL);

    memset(&q_out, 0, sizeof q_out);
    CHECK_EQ(den_prefs_load_queue(&prefs_again, &q_out), DEN_OK);
    CHECK_EQ(q_out.count, 3u);
    CHECK_EQ(q_out.cursor, 1u);
    CHECK_EQ(q_out.elapsed_ms, 4200u);
    CHECK_EQ(q_out.hashes[2], 0x33ULL);

    memset(&f_out, 0, sizeof f_out);
    CHECK_EQ(den_prefs_load_last_failure(&prefs_again, &f_out), DEN_OK);
    CHECK_EQ(f_out.source, DEN_PREFS_FAIL_SRC_FIRMWARE);
    CHECK_EQ(f_out.code, 42u);
    CHECK_EQ(f_out.detail, 99u);
    CHECK_EQ(f_out.context, 0xCAFEBABEULL);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER), DEN_OK);
    for (uint32_t i = 0u; i < 5u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER), DEN_OK);
    CHECK_EQ(den_ui_router_playback_speed(&app.ui_router), 1u);
    CHECK_STR(app.ui_router.setting_rows[DEN_UI_ROUTER_ROW_PLAYBACK_SPEED].value, "0.85x");

    /* Companion settings.bin import with CRC-32C verification and timestamp dedupe. */
    build_settings_bin(bin, (uint8_t)DEN_UI_ACCENT_BLUE, 2u, 1u,
                       (uint8_t)DEN_UI_NP_REPEAT_ALL, 1u, 0u, 180u, 1u, 1u,
                       (uint8_t)DEN_UI_RG_TRACK, 1u, custom_bands,
                       1700000100ULL);
    bin[36] = 3u;
    put_le32(&bin[60], den_crc32c(0u, bin, 60u));
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(den_ui_router_accent(&app.ui_router), DEN_UI_ACCENT_BLUE);
    CHECK_EQ(den_ui_router_backlight_index(&app.ui_router), 2u);
    CHECK_EQ(den_ui_router_shuffle(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_repeat(&app.ui_router), DEN_UI_NP_REPEAT_ALL);
    CHECK_EQ(den_ui_router_volume_limit(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_playback_speed(&app.ui_router), 3u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 180u);
    CHECK_EQ(den_ui_router_album_view_list(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_show_format(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_replaygain(&app.ui_router), DEN_UI_RG_TRACK);
    CHECK_EQ(den_ui_router_is_eq_custom(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_eq_bands(&app.ui_router, read_bands), DEN_OK);
    CHECK_EQ(read_bands[0], 5);
    CHECK_EQ(read_bands[3], -3);

    writes_before = tsm.writes;
    CHECK_EQ(den_app_import_settings_bin(&app, bin, sizeof bin), DEN_OK);
    CHECK_EQ(tsm.writes, writes_before);
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_ui_router_set_playback_speed(&app.ui_router, 0u), DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &prefs_again), DEN_OK);
    CHECK_EQ(den_ui_router_playback_speed(&app.ui_router), 3u);

    /* Corrupt CRC is refused. */
    bin[60] ^= 0x01u;
    CHECK(den_app_import_settings_bin(&app, bin, sizeof bin) != DEN_OK);
    CHECK(den_app_import_settings_bin(&app, bin, 32u) != DEN_OK);
    return 0;
}

/* --- Case 2: den_library_bridge extensions ------------------------------- */
static int case_library_bridge_extensions(void)
{
    den_model_track trk5;
    uint64_t anchor_off = 0u;
    uint8_t letter = 0u;
    uint8_t out_bin[DEN_PREFS_SETTINGS_BIN_BYTES];
    size_t out_len = 0u;
    static const int8_t flat[5] = { 0, 0, 0, 0, 0 };

    if (boot_full_env(0u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    trk5 = den_library_bridge_find_by_hash(&library, 0x100001005ULL);
    CHECK(trk5 != DEN_MODEL_TRACK_NONE);
    CHECK_EQ(den_library_bridge_find_by_hash(&library, 0xDEADBEEFULL),
             DEN_MODEL_TRACK_NONE);

    /* Fixture seeks entries are 0-based track * 1000 + anchor * 83 for seek_stride = 1. */
    CHECK_EQ(den_library_bridge_seek_anchor(&library, trk5, 0u, &anchor_off),
             DEN_INDEX_OK);
    CHECK_EQ(anchor_off, 5000u);
    CHECK_EQ(den_library_bridge_seek_anchor(&library, trk5, 11u, &anchor_off),
             DEN_INDEX_OK);
    CHECK_EQ(anchor_off, 5000u + 11u * 83u);

    /* Active ladder letter on Artists screen reflects highlighted entry. */
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_ARTISTS), DEN_OK);
    (void)den_library_bridge_service(&library);
    letter = den_library_bridge_active_ladder_letter(&library);
    CHECK((letter >= (uint8_t)'A') && (letter <= (uint8_t)'Z'));

    /* .lrc parser & reader sorts unsorted timestamps into chronological lyrics. */
    lrc_ctx.text = "[01:00.00]Minute line\n[00:05.50]Second line\n[00:01.20]First line\n";
    den_library_bridge_set_lrc_reader(&library, test_lrc_read, &lrc_ctx);
    CHECK_EQ(den_library_bridge_load_lrc(&library, trk5), 0);
    CHECK_EQ(library.lyric_count, 3u);
    CHECK_EQ(library.lyric_times_ms[0], 1200u);
    CHECK_EQ(library.lyric_times_ms[1], 5500u);
    CHECK_EQ(library.lyric_times_ms[2], 60000u);
    CHECK_STR(library.lyric_lines[0], "First line");

    /* Settings.bin reader bridge. */
    build_settings_bin(settings_ctx.bytes, 1u, 1u, 0u, 0u, 0u, 0u, 128u, 0u,
                       0u, 0u, 0u, flat, 999ULL);
    settings_ctx.size = DEN_PREFS_SETTINGS_BIN_BYTES;
    den_library_bridge_set_settings_reader(&library, test_settings_read,
                                           &settings_ctx);
    CHECK_EQ(den_library_bridge_read_settings_bin(&library, out_bin, &out_len),
             0);
    CHECK_EQ(out_len, DEN_PREFS_SETTINGS_BIN_BYTES);

    index_fixture_free(&fx);
    return 0;
}

/* §6.5's ladder through the real input pass: a sustained fast scroll
 * (quarters 2 ms apart, so the acceleration curve and the 400 ms
 * ladder window both stay engaged) carries the Albums selection
 * across resident-window refills in both directions. Once the ladder
 * engages it must stay lit and name the selection on every following
 * poll — resolving it before that poll's refill went dark on the
 * crossing passes. 200 albums behind DEN_LIBRARY_WINDOW. */
static int case_ladder_after_window_refill(void)
{
    uint32_t q;
    uint8_t engaged;

    if (boot_full_env(0u) != 0)
        return 1;
    if (open_fixture_library(2000u) != 0)
        return 1;
    CHECK_EQ(app.albums.count, 200u);

    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    pump_app(2u, 20000u);
    CHECK_EQ(app.albums.items_base, 0u);
    CHECK_EQ(app.albums.items_window, DEN_LIBRARY_WINDOW);

    /* engaged means the ladder lit for a detent completed in this
     * direction: ahead of the first such detent a stale lit ladder
     * from before the scroll (or across the reversal, whose burst
     * reset legitimately darkens it for a few polls) is not asserted. */
    engaged = 0u;
    for (q = 0u; q < 800u; ++q)
    {
        uint32_t before = app.albums.selected;

        den_fake_wheel_quarter(1);
        pump_app(1u, 2000u);
        if ((app.albums.selected > before) && (app.ladder_active != 0u))
        {
            engaged = 1u;
        }
        if (engaged != 0u)
        {
            CHECK_EQ(app.ladder_active, 1u);
            CHECK_EQ(app.albums.ladder_letter, (uint8_t)'A');
        }
        if (app.albums.selected >= 90u)
        {
            break;
        }
    }
    CHECK(app.albums.selected >= 90u);
    CHECK(engaged != 0u);

    /* Reverse the sustained scroll back down the library: the burst
     * reset lets the ladder re-engage from zero, then every crossing
     * of a refilled window's base keeps it lit. */
    engaged = 0u;
    for (q = 0u; q < 800u; ++q)
    {
        uint32_t before = app.albums.selected;

        den_fake_wheel_quarter(-1);
        pump_app(1u, 2000u);
        if ((app.albums.selected < before) && (app.ladder_active != 0u))
        {
            engaged = 1u;
        }
        if (engaged != 0u)
        {
            CHECK_EQ(app.ladder_active, 1u);
            CHECK_EQ(app.albums.ladder_letter, (uint8_t)'A');
        }
        if (app.albums.selected <= 10u)
        {
            break;
        }
    }
    CHECK(app.albums.selected <= 10u);
    CHECK(engaged != 0u);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 3: Shuffle, Repeat, Prev 3s/History, End-of-Album sleep -------- */
static int case_playback_shuffle_repeat_prev_and_sleep(void)
{
    den_model_track w0;
    den_model_track w1;
    den_model_track w2;
    den_model_track w3;
    den_model_track order_before[4];
    uint32_t passes;
    uint32_t i;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    build_wav(&wav_b, WAV_SMALL_FRAMES, 500);

    w0 = den_library_bridge_find_by_hash(&library, 0x100001003ULL); /* Album 0 */
    w1 = den_library_bridge_find_by_hash(&library, 0x10000100aULL); /* Album 1 */
    w2 = den_library_bridge_find_by_hash(&library, 0x100001011ULL); /* Album 1 */
    w3 = den_library_bridge_find_by_hash(&library, 0x100001018ULL); /* Album 2 */
    CHECK(w0 != DEN_MODEL_TRACK_NONE);
    CHECK(w1 != DEN_MODEL_TRACK_NONE);
    CHECK(w2 != DEN_MODEL_TRACK_NONE);
    CHECK(w3 != DEN_MODEL_TRACK_NONE);
    src_map.wav_a_track = w0;
    src_map.wav_b_track = w1;

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w0, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w1, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w2, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w3, 0u),
             1);
    CHECK_EQ(den_model_queue_count(&playback.queue), 4u);
    for (i = 0u; i < 4u; ++i)
        order_before[i] = playback.orig_slots[i];

    /* Shuffle ON, then OFF restores original order. */
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    den_playback_bridge_service(&playback);
    CHECK_EQ(playback.shuffle_seen, 1u);
    CHECK_EQ(playback.slots[0], order_before[0]);

    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 0u), DEN_OK);
    den_playback_bridge_service(&playback);
    CHECK_EQ(playback.shuffle_seen, 0u);
    for (i = 0u; i < 4u; ++i)
        CHECK_EQ(playback.slots[i], order_before[i]);

    /* Prev 3-second rule + history stack: advance w0 -> w1, then Prev pops to w0. */
    den_playback_bridge_next(&playback);
    CHECK_EQ(playback.current, w1);
    CHECK(playback.history_count >= 1u);
    den_playback_bridge_prev(&playback);
    CHECK_EQ(playback.current, w0);

    /* Past 3000 ms, Prev restarts current track instead of popping. */
    for (passes = 0u; passes < 8u; ++passes)
        den_playback_bridge_service(&playback);
    playback.duration_ms = 10000u;
    CHECK_EQ(den_playback_bridge_seek_ms(&playback, 3500u), DEN_OK);
    CHECK(den_playback_bridge_elapsed(&playback) >= 3000u);
    den_playback_bridge_prev(&playback);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);

    /* Repeat ONE keeps track w0 on completion. */
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ONE),
             DEN_OK);
    app.ui_router.now_playing.playing = 1u;
    for (passes = 0u; passes < 600u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.gapless_pending != 0u)
            break;
    }
    while ((playback.gapless_pending != 0u) && (passes < 1000u))
    {
        den_playback_bridge_service(&playback);
        ++passes;
    }
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(playback.running, 1u);

    /* End of album sleep clears when crossing from Album 1 (w1) to Album 2 (w3). */
    den_playback_bridge_next(&playback); /* -> w1 */
    CHECK_EQ(playback.current, w1);
    den_playback_bridge_next(&playback); /* -> w2 (still Album 1) */
    CHECK_EQ(playback.current, w2);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_OFF),
             DEN_OK);
    app.ui_router.root.sleep_active = (uint8_t)DEN_UI_SLEEP_ALBUM;
    for (passes = 0u; passes < 2000u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.album_sleep_expired != 0u)
            break;
    }
    CHECK_EQ(playback.album_sleep_expired, 1u);
    (void)den_app_poll(&app);
    CHECK_EQ(app.sleep_expired, 1u);
    CHECK_EQ(den_ui_router_sleep_mode(&app.ui_router), DEN_UI_SLEEP_OFF);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 4: Seek, accelerating scrub & MP3 VBR seek anchors ------------- */
static int case_playback_seek_scrub_and_mp3_anchors(void)
{
    den_model_track mp3_5;
    uint32_t offset_before;

    if (boot_full_env(0u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 200);
    CHECK_EQ(den_playback_bridge_play(&playback, DEN_INDEX_FORMAT_WAV,
                                      wav_read_cb, &wav_a, wav_a.size),
             DEN_OK);
    playback.duration_ms = 100u;
    app.ui_router.now_playing.playing = 1u;
    {
        uint32_t warm;
        for (warm = 0u; warm < 8u; ++warm)
            den_playback_bridge_service(&playback);
    }
    offset_before = (uint32_t)playback.file_offset;
    (void)offset_before;

    CHECK_EQ(den_playback_bridge_seek_ms(&playback, 50u), DEN_OK);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 50u);
    CHECK(playback.file_offset > 44u);

    /* Accelerating scrub flags UI scrub indicator and seeks incrementally. */
    den_playback_bridge_scrub_step(&playback, 1, 200u);
    CHECK_EQ(app.ui_router.now_playing.scrub_active, 1u);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 100u);
    den_playback_bridge_scrub_step(&playback, -1, 4000u);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);
    den_playback_bridge_scrub_end(&playback);
    CHECK_EQ(app.ui_router.now_playing.scrub_active, 0u);

    /* MP3 VBR seek anchors interpolation: track 5 anchors: 5000, 5083, ... */
    mp3_5 = den_library_bridge_find_by_hash(&library, 0x100001005ULL);
    CHECK(mp3_5 != DEN_MODEL_TRACK_NONE);
    build_mp3_dummy();
    CHECK_EQ(den_playback_bridge_play(&playback, DEN_INDEX_FORMAT_MP3,
                                      mp3_read_cb, mp3_dummy,
                                      (uint64_t)sizeof mp3_dummy),
             DEN_OK);
    playback.current = mp3_5;
    playback.duration_ms = 12000u;
    app.ui_router.now_playing.playing = 1u;
    {
        uint32_t warm;
        for (warm = 0u; warm < 16u; ++warm)
        {
            den_playback_bridge_service(&playback);
            if (playback.decoder.mp3.sample_rate != 0u)
                break;
        }
    }
    CHECK_EQ(den_playback_bridge_seek_ms(&playback, 500u), DEN_OK);
    /* Twelve anchors span eleven intervals. The first ends at 12000/11
     * = 1090 ms, so the offset is 5000 + 83*500/1090 = 5038. */
    CHECK_EQ(playback.file_offset, 5038u);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 5: Queue carry/drop/cancel/remove/restore & true gapless ------- */
static int case_playback_queue_persistence_and_gapless(void)
{
    den_model_track w0;
    den_model_track w1;
    den_model_track w2;
    den_model_track next_t;
    uint8_t saw_gapless_pending = 0u;
    uint32_t passes;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 300);
    build_wav(&wav_b, WAV_SMALL_FRAMES, 600);

    w0 = den_library_bridge_find_by_hash(&library, 0x100001003ULL);
    w1 = den_library_bridge_find_by_hash(&library, 0x10000100aULL);
    w2 = den_library_bridge_find_by_hash(&library, 0x100001011ULL);
    src_map.wav_a_track = w0;
    src_map.wav_b_track = w1;

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w0, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w1, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w2, 0u),
             1);
    CHECK_EQ(app.ui_router.now_playing.queue_count, 2u);

    /* Pick up row 0 in Up Next (`queue[1] == w1`), move down to row 1 (`w2`), drop. */
    app.ui_router.now_playing.queue_selected = 0u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 1u);
    CHECK_EQ(den_playback_bridge_queue_move_carry(&playback, 1), 1);
    CHECK_EQ(den_playback_bridge_queue_drop(&playback), 1);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 0u);
    CHECK_EQ(playback.slots[1], w2);
    CHECK_EQ(playback.slots[2], w1);

    /* Pick up and cancel reverts move. */
    app.ui_router.now_playing.queue_selected = 0u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);
    CHECK_EQ(den_playback_bridge_queue_move_carry(&playback, 1), 1);
    app.ui_frame.motion.pending_order = 0u;
    CHECK_EQ(den_playback_bridge_queue_cancel(&playback), 1);
    CHECK_EQ(app.ui_frame.motion.pending_order, 1u);
    CHECK_EQ(app.ui_frame.motion.delta[0], 1);
    CHECK_EQ(app.ui_frame.motion.delta[1], -1);
    CHECK_EQ(playback.slots[1], w2);

    /* Persist queue, reset bridge in memory, restore from 0xDF. */
    den_playback_bridge_save_queue(&playback);
    den_playback_bridge_stop(&playback);
    memset(playback.slots, 0, sizeof playback.slots);
    den_model_queue_init(&playback.queue, playback.slots, DEN_PLAYBACK_QUEUE_ROWS);
    den_playback_bridge_restore_queue(&playback);
    CHECK_EQ(den_model_queue_count(&playback.queue), 3u);
    CHECK_EQ(playback.slots[0], w0);
    CHECK_EQ(playback.slots[1], w2);
    CHECK_EQ(playback.running, 0u); /* Restored paused */

    /* Remove row 0 (`w2`), leaving [w0, w1]. */
    app.ui_router.now_playing.queue_selected = 0u;
    CHECK_EQ(den_playback_bridge_queue_remove(&playback), 1);
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);
    CHECK_EQ(den_model_queue_next(&playback.queue, &next_t), 1);
    CHECK_EQ(next_t, w1);

    /* True gapless transition from w0 -> w1 without stopping the ring. */
    app.ui_router.now_playing.playing = 1u;
    for (passes = 0u; passes < 1500u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.gapless_pending != 0u)
            saw_gapless_pending = 1u;
        if ((playback.current == w1) && (playback.gapless_pending == 0u))
            break;
    }
    CHECK_EQ(saw_gapless_pending, 1u);
    CHECK_EQ(playback.current, w1);
    CHECK_EQ(playback.started, 1u);
    CHECK_EQ(playback.running, 1u);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 6: Custom EQ, ReplayGain scan, Lyrics lock & bad-track skip ---- */
static int case_playback_eq_replaygain_lyrics_and_bad_track(void)
{
    static const int8_t custom_db[5] = { 6, 3, 0, -2, -4 };
    den_model_track trk_rg;
    den_model_track trk_bad;
    den_model_track trk_ok;
    den_prefs_failure_record fail_rec;
    uint32_t passes;
    uint32_t saved_first;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav_with_rg(&wav_rg, WAV_SMALL_FRAMES);
    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);

    trk_rg = den_library_bridge_find_by_hash(&library, 0x100001003ULL); /* WAV */
    trk_bad = den_library_bridge_find_by_hash(&library, 0x10000100aULL); /* WAV */
    trk_ok = den_library_bridge_find_by_hash(&library, 0x100001011ULL);  /* WAV */
    src_map.rg_track = trk_rg;
    src_map.bad_track = trk_bad;
    src_map.wav_a_track = trk_ok;

    /* Custom 5-band EQ stays intact across service() without reverting to preset 0. */
    CHECK_EQ(den_ui_router_set_eq_custom(&app.ui_router, custom_db), DEN_OK);
    CHECK_EQ(den_ui_router_set_replaygain(&app.ui_router, DEN_UI_RG_TRACK),
             DEN_OK);

    lrc_ctx.text =
        "[00:00.01]Line zero\n[00:00.04]Line one\n[00:05.00]Line two\n"
        "[00:10.00]Line three\n[00:15.00]Line four\n[00:20.00]Line five\n";
    den_library_bridge_set_lrc_reader(&library, test_lrc_read, &lrc_ctx);

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, trk_rg,
                                                            0u),
             1);
    app.ui_router.now_playing.playing = 1u;
    for (passes = 0u; passes < 120u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if ((playback.track_rg.has_track != 0u)
            && (app.ui_router.now_playing.lyric_active >= 1u))
            break;
    }

    CHECK_EQ(app.ui_router.equalizer.levels_db[0], 6);
    CHECK_EQ(app.ui_router.equalizer.levels_db[4], -4);
    CHECK_EQ(playback.track_rg.has_track, 1u);
    CHECK_EQ(playback.track_rg.track_db_x100, -600);
    CHECK_EQ(playback.eq.replaygain_on, 1u);
    CHECK(app.ui_router.now_playing.lyric_count == 6u);
    CHECK(app.ui_router.now_playing.lyric_active >= 1u);

    /* Switching ReplayGain Off turns eq.replaygain_on to 0. */
    CHECK_EQ(den_ui_router_set_replaygain(&app.ui_router, DEN_UI_RG_OFF),
             DEN_OK);
    den_playback_bridge_service(&playback);
    CHECK_EQ(playback.eq.replaygain_on, 0u);

    /* Manual lyric scroll locks auto-scroll from resetting lyric_first. */
    app.ui_router.now_playing.lyric_first = 3u;
    saved_first = app.ui_router.now_playing.lyric_first;
    den_playback_bridge_note_lyric_scroll(&playback);
    den_playback_bridge_service(&playback);
    CHECK_EQ(app.ui_router.now_playing.lyric_first, saved_first);

    /* Unreadable bad track logs DEN_PREFS_TYPE_FAILURE and skips to trk_ok. */
    den_playback_bridge_stop(&playback);
    memset(playback.slots, 0, sizeof playback.slots);
    den_model_queue_init(&playback.queue, playback.slots, DEN_PLAYBACK_QUEUE_ROWS);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, trk_ok,
                                                            0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, trk_bad,
                                                            0u),
             1);
    /* Start playing trk_bad directly via queue swap by stopping and pushing bad first: */
    den_playback_bridge_stop(&playback);
    playback.slots[0] = trk_bad;
    playback.slots[1] = trk_ok;
    CHECK_EQ(den_model_queue_set(&playback.queue, playback.slots, 2u), 1);
    playback.orig_slots[0] = trk_bad;
    playback.orig_slots[1] = trk_ok;
    playback.orig_count = 2u;
    den_playback_bridge_play(&playback, DEN_INDEX_FORMAT_WAV, wav_read_cb,
                             &wav_a, wav_a.size);
    /* Trigger play_from via queue row 0 fails -> logs failure and advances to trk_ok. */
    app.ui_router.now_playing.queue_selected = 0u;
    /* Wait: play_from plays slots[1] (`trk_ok`); test failure on trk_bad by next() from a pre-bad slot: */
    playback.slots[0] = trk_ok;
    playback.slots[1] = trk_bad;
    playback.slots[2] = trk_ok;
    CHECK_EQ(den_model_queue_set(&playback.queue, playback.slots, 3u), 1);
    playback.orig_slots[0] = trk_ok;
    playback.orig_slots[1] = trk_bad;
    playback.orig_slots[2] = trk_ok;
    playback.orig_count = 3u;
    den_playback_bridge_next(&playback);
    app.ui_router.now_playing.playing = 1u;
    for (passes = 0u; passes < 16u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.current == trk_ok)
            break;
    }
    CHECK(src_map.fail_calls >= 1u);
    CHECK_EQ(playback.current, trk_ok);
    memset(&fail_rec, 0, sizeof fail_rec);
    CHECK_EQ(den_prefs_load_last_failure(&prefs, &fail_rec), DEN_OK);
    CHECK_EQ(fail_rec.source, DEN_PREFS_FAIL_SRC_FIRMWARE);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 7: Hold timers (PLAY/CENTRE/NEXT/MENU) & Safe Mode countdown --- */
static int case_app_hold_timers_and_safe_mode(void)
{
    uint32_t s;
    den_model_track w0;
    den_model_track w1;
    den_model_track w2;

    if (boot_full_env(0u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    w0 = den_library_bridge_find_by_hash(&library, 0x100001003ULL);
    w1 = den_library_bridge_find_by_hash(&library, 0x10000100aULL);
    w2 = den_library_bridge_find_by_hash(&library, 0x100001011ULL);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w0, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w1, 0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w2, 0u),
             1);

    /* Open Now Playing -> Queue view; PLAY hold 750 ms picks up carried row; MENU cancels carry. */
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_NOW_PLAYING),
             DEN_OK);
    app.ui_router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    app.ui_router.now_playing.queue_selected = 0u;

    wheel_down(DEN_WHEEL_RAW_PLAY);
    pump_app(1u, DEN_APP_PLAY_HOLD_US + 50000u);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 1u);
    wheel_up(DEN_WHEEL_RAW_PLAY);

    wheel_down(DEN_WHEEL_RAW_MENU);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 0u);
    wheel_up(DEN_WHEEL_RAW_MENU);

    /* NEXT hold 500 ms triggers scrub_active, release ends scrub. */
    wheel_down(DEN_WHEEL_RAW_NEXT);
    pump_app(1u, DEN_APP_SCRUB_HOLD_US + 50000u);
    CHECK_EQ(app.ui_router.now_playing.scrub_active, 1u);
    wheel_up(DEN_WHEEL_RAW_NEXT);
    CHECK_EQ(app.ui_router.now_playing.scrub_active, 0u);

    /* Error screen -> 3 s CENTRE hold starts the countdown; real release
     * cancels it immediately rather than letting it complete in the background. */
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_ERROR), DEN_OK);
    app.ui_router.error.safe_mode_available = 1u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    pump_app(1u, DEN_APP_SAFE_MODE_HOLD_US + 50000u);
    CHECK_EQ(app.safe_mode_counting, 1u);
    CHECK_EQ(app.ui_router.error.safe_mode_countdown, 10u);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.safe_mode_counting, 0u);
    CHECK_EQ(app.ui_router.error.safe_mode_countdown, 0u);
    CHECK_EQ(den_ui_router_safe_mode(&app.ui_router), 0u);

    /* Menu remains a second cancellation path while Centre is still held. */
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    pump_app(1u, DEN_APP_SAFE_MODE_HOLD_US + 50000u);
    CHECK_EQ(app.safe_mode_counting, 1u);
    wheel_down(DEN_WHEEL_RAW_MENU);
    CHECK_EQ(app.safe_mode_counting, 0u);
    CHECK_EQ(app.ui_router.error.safe_mode_countdown, 0u);
    wheel_up(DEN_WHEEL_RAW_MENU);
    wheel_up(DEN_WHEEL_RAW_CENTRE);

    /* Activation requires the same continuous press through all ten seconds. */
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    pump_app(1u, DEN_APP_SAFE_MODE_HOLD_US + 50000u);
    CHECK_EQ(app.safe_mode_counting, 1u);
    for (s = 0u; s < 10u; ++s)
        pump_app(1u, 1000000u);

    CHECK_EQ(app.safe_mode_counting, 0u);
    CHECK_EQ(den_ui_router_safe_mode(&app.ui_router), 1u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ALBUMS);
    wheel_up(DEN_WHEEL_RAW_CENTRE);

    /* Firmware-originated screen requests obey the same limited interface:
     * Settings is refused and a Root reset lands on Albums, not Root's other rows. */
    CHECK(den_app_show_screen(&app, DEN_UI_SCREEN_SETTINGS) != DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ALBUMS);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ALBUMS);

    /* Now Playing cannot cycle or be left in Lyrics/Queue, and a carried row
     * is cancelled at the firmware seam before queue editing can occur. */
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    app.ui_router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    app.ui_router.now_playing.queue_carrying = 1u;
    pump_app(1u, 1000u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(app.ui_router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_FULL);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 0u);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_FULL);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.view, (uint8_t)DEN_UI_NP_VIEW_FULL);

    /* Leaving Error also invalidates a pending countdown on the actual show.
     * Disable the already-active mode first so this independent hold can start. */
    den_ui_router_set_safe_mode(&app.ui_router, 0u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ERROR), DEN_OK);
    app.ui_router.error.safe_mode_available = 1u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    pump_app(1u, DEN_APP_SAFE_MODE_HOLD_US + 50000u);
    CHECK_EQ(app.safe_mode_counting, 1u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    CHECK_EQ(app.safe_mode_counting, 0u);
    CHECK_EQ(app.ui_router.error.safe_mode_countdown, 0u);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    wheel_up(DEN_WHEEL_RAW_CENTRE);

    /* Centre on the Error screen requests a retry, taken exactly once:
     * this is the flag main.c polls to reopen the drive and library. */
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_ERROR), DEN_OK);
    app.ui_router.error.safe_mode_available = 0u;
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_CENTER),
             DEN_OK);
    CHECK_EQ(den_ui_router_take_error_retry(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_take_error_retry(&app.ui_router), 0u);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 8: Gapless validates next track before mutating queue/history -- */
static int case_gapless_skips_unopenable_track_without_corruption(void)
{
    den_model_track trk_a;
    den_model_track trk_b;
    den_model_track trk_c;
    uint32_t passes;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 300);
    build_wav(&wav_b, WAV_SMALL_FRAMES, 600);

    trk_a = den_library_bridge_find_by_hash(&library, 0x100001003ULL);
    trk_b = den_library_bridge_find_by_hash(&library, 0x10000100aULL);
    trk_c = den_library_bridge_find_by_hash(&library, 0x100001011ULL);
    CHECK(trk_a != DEN_MODEL_TRACK_NONE);
    CHECK(trk_b != DEN_MODEL_TRACK_NONE);
    CHECK(trk_c != DEN_MODEL_TRACK_NONE);

    src_map.bad_track = DEN_MODEL_TRACK_NONE;
    src_map.rg_track = DEN_MODEL_TRACK_NONE;
    src_map.mp3_track = DEN_MODEL_TRACK_NONE;
    src_map.wav_a_track = trk_a;
    src_map.unopenable_track = trk_b;
    src_map.wav_b_track = trk_c;

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, trk_a,
                                                            0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, trk_b,
                                                            0u),
             1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, trk_c,
                                                            0u),
             1);

    app.ui_router.now_playing.playing = 1u;
    for (passes = 0u; passes < 1500u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.current == trk_c)
            break;
    }

    CHECK_EQ(playback.current, trk_c);
    CHECK_EQ(playback.started, 1u);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(playback.playing_number, 3u);
    CHECK_EQ(playback.history_count, 1u);
    CHECK_EQ(playback.history[0], trk_a);
    CHECK(src_map.fail_calls >= 1u);

    index_fixture_free(&fx);
    return 0;
}

/* Wave 3B through the app: the Queue UI materialises a 32-row window
 * (queue_base/queue_window) over a long upcoming run, and the DMA-only
 * pump (the den_disk_yield_fn-shaped hook) issues no storage read. */
static int case_wave3b_queue_window_and_dma_only_pump(void)
{
    den_model_track w0;
    uint32_t reads_before;
    uint32_t i;

    if (boot_full_env(0u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    w0 = den_library_bridge_find_by_hash(&library, 0x100001003ULL);
    CHECK(w0 != DEN_MODEL_TRACK_NONE);
    src_map.wav_a_track = w0;

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w0, 0u),
             1);
    for (i = 0u; i < 69u; ++i)
    {
        CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback,
                                                                w0, 0u),
                 1);
    }
    CHECK_EQ(den_model_queue_count(&playback.queue), 70u);

    app.ui_router.now_playing.queue_first = 40u;
    app.ui_router.now_playing.queue_selected = 45u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);
    CHECK_EQ(den_playback_bridge_queue_drop(&playback), 1);
    CHECK_EQ(app.ui_router.now_playing.queue_count, 69u);
    CHECK_EQ(app.ui_router.now_playing.queue_window,
             DEN_PLAYBACK_UI_QUEUE_WINDOW);
    /* Window backfilled to the last full 32 rows: [37, 69). */
    CHECK_EQ(app.ui_router.now_playing.queue_base, 37u);

    /* Let the decoder publish PCM, then pump DMA-only: the track source
     * is not read again (the prefetch ring owns the bytes now). */
    app.ui_router.now_playing.playing = 1u;
    for (i = 0u; i < 24u; ++i)
        den_playback_bridge_service(&playback);
    reads_before = s_wave_reads;
    for (i = 0u; i < 8u; ++i)
        den_playback_bridge_service_dma_only(&playback);
    CHECK_EQ(s_wave_reads, reads_before);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 10: paused Next/Prev stage silently; explicit play sounds ------ */

static int case_paused_next_prev_and_explicit_play(void)
{
    den_model_track w0;
    den_model_track w1;
    den_model_track w2;
    uint32_t passes;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;
    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    build_wav(&wav_b, WAV_SMALL_FRAMES, 500);

    w0 = den_library_bridge_find_by_hash(&library, 0x100001003ULL);
    w1 = den_library_bridge_find_by_hash(&library, 0x10000100aULL);
    w2 = den_library_bridge_find_by_hash(&library, 0x100001011ULL);
    CHECK(w0 != DEN_MODEL_TRACK_NONE);
    CHECK(w1 != DEN_MODEL_TRACK_NONE);
    CHECK(w2 != DEN_MODEL_TRACK_NONE);
    src_map.wav_b_track = w1;
    if (bind_fake_audio() != 0)
        return 1;

    /* Explicit selection from a list sounds, as §6.4's "play the selection". */
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w0, 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w1, 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w2, 0u), 1);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(playback.audio_unmuted, 1u);

    /* Pause: the output is muted and stopped. */
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&playback);
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(i2s.running, 0u);
    CHECK_EQ(playback.audio_unmuted, 0u);

    /* Paused Next: the track changes, nothing sounds, the play bit does not
     * flip (pb_set_metadata mirrors running, so running must never have
     * been 1, not even momentarily), and service passes decode nothing. */
    den_playback_bridge_next(&playback);
    CHECK_EQ(playback.current, w1);
    CHECK_EQ(playback.started, 1u);
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(playback.ui_playing, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(i2s.running, 0u);
    CHECK_EQ(playback.audio_unmuted, 0u);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);
    for (passes = 0u; passes < 8u; ++passes)
        den_playback_bridge_service(&playback);
    CHECK_EQ(playback.current, w1);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);
    CHECK_EQ(codec.muted, 1u);

    /* Paused Prev inside three seconds pops history, still silently. */
    den_playback_bridge_prev(&playback);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);
    CHECK_EQ(codec.muted, 1u);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);

    /* The Play edge begins the staged track: unmuted, clock running. */
    app.ui_router.now_playing.playing = 1u;
    for (passes = 0u; (passes < 16u)
                      && (den_playback_bridge_elapsed(&playback) == 0u);
         ++passes)
        den_playback_bridge_service(&playback);
    CHECK(den_playback_bridge_elapsed(&playback) > 0u);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(playback.audio_unmuted, 1u);

    /* Paused Prev past three seconds seeks to zero, still silently. */
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&playback);
    CHECK_EQ(codec.muted, 1u);
    playback.duration_ms = 10000u;
    CHECK_EQ(den_playback_bridge_seek_ms(&playback, 3500u), DEN_OK);
    CHECK(den_playback_bridge_elapsed(&playback) >= 3000u);
    den_playback_bridge_prev(&playback);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);
    CHECK_EQ(codec.muted, 1u);

    /* Centre "play from here" in the queue is explicit intent: it sounds
     * even from paused (§6.4), and the play bit follows. */
    app.ui_router.now_playing.queue_selected = 1u; /* Up Next row 2: w2 */
    CHECK_EQ(den_playback_bridge_queue_play_from(&playback), 1);
    CHECK_EQ(playback.current, w2);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(playback.ui_playing, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    CHECK_EQ(codec.muted, 0u);
    CHECK_EQ(playback.audio_unmuted, 1u);

    index_fixture_free(&fx);
    return 0;
}

/* --- Case 11: manual Next/Prev ignored mid-carry; natural end drops ------ */

static int case_carry_manual_ignored_and_natural_end_drop(void)
{
    den_model_track w0;
    den_model_track w1;
    den_model_track w2;
    den_model_track row_track = DEN_MODEL_TRACK_NONE;
    den_prefs_queue_record qrec;
    uint32_t passes;
    uint32_t i;
    int32_t w2_at = -1;
    int32_t w1_at = -1;
    uint8_t saw_w1 = 0u;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;
    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    build_wav(&wav_b, WAV_SMALL_FRAMES, 500);

    w0 = den_library_bridge_find_by_hash(&library, 0x100001003ULL);
    w1 = den_library_bridge_find_by_hash(&library, 0x10000100aULL);
    w2 = den_library_bridge_find_by_hash(&library, 0x100001011ULL);
    CHECK(w0 != DEN_MODEL_TRACK_NONE);
    CHECK(w1 != DEN_MODEL_TRACK_NONE);
    CHECK(w2 != DEN_MODEL_TRACK_NONE);
    src_map.wav_b_track = w1;
    if (bind_fake_audio() != 0)
        return 1;

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w0, 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w1, 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, w2, 0u), 1);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(playback.running, 1u);

    /* Pick up w1 and move it below w2: the run is [w0, w2, w1], held. */
    app.ui_router.now_playing.queue_selected = 0u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 1);
    CHECK_EQ(den_playback_bridge_queue_move_carry(&playback, 1), 1);
    CHECK_EQ(playback.slots[1], w2);
    CHECK_EQ(playback.slots[2], w1);

    /* Manual Next mirrors Prev mid-carry: ignored entirely — same track,
     * same run, carry intact in model and UI, so Menu can still cancel. */
    den_playback_bridge_next(&playback);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 1);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 1u);
    CHECK_EQ(playback.slots[1], w2);
    CHECK_EQ(playback.slots[2], w1);
    den_playback_bridge_prev(&playback);
    CHECK_EQ(playback.current, w0);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 1);

    /* Menu cancellation puts the row back where it came from. */
    CHECK_EQ(den_playback_bridge_queue_cancel(&playback), 1);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 0);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 0u);
    CHECK_EQ(playback.slots[1], w1);
    CHECK_EQ(playback.slots[2], w2);

    /* Pick up and move again, then let w0 end naturally while held: the
     * carry drops where it landed and the landed row (w2) plays next —
     * playback does not stop, and w1 never becomes current. */
    app.ui_router.now_playing.queue_selected = 0u;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);
    CHECK_EQ(den_playback_bridge_queue_move_carry(&playback, 1), 1);
    for (passes = 0u; (passes < 6000u) && (playback.current == w0); ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.current == w1)
            saw_w1 = 1u;
    }
    CHECK_EQ(playback.current, w2);
    CHECK_EQ(saw_w1, 0u);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 0);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 0u);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);
    CHECK_EQ(den_model_queue_row(&playback.queue, 0u, &row_track), 1);
    CHECK_EQ(row_track, w2);
    CHECK_EQ(den_model_queue_row(&playback.queue, 1u, &row_track), 1);
    CHECK_EQ(row_track, w1);
    CHECK(playback.history_count >= 1u);
    CHECK_EQ(playback.history[playback.history_count - 1u], w0);

    /* The persisted queue record keeps the landed order: w2 before w1. */
    CHECK_EQ(den_prefs_load_queue(&prefs, &qrec), DEN_OK);
    CHECK(qrec.count >= 2u);
    for (i = 0u; i < qrec.count; ++i)
    {
        if (qrec.hashes[i] == 0x100001011ULL)
            w2_at = (int32_t)i;
        if (qrec.hashes[i] == 0x10000100aULL)
            w1_at = (int32_t)i;
    }
    CHECK(w2_at >= 0);
    CHECK(w1_at > w2_at);

    /* Repeat One at a natural end mid-carry: the carry drops, the same
     * track loops, and the held row never becomes current. */
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ONE),
             DEN_OK);
    app.ui_router.now_playing.queue_selected = 0u; /* Up Next row 1: w1 */
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);
    saw_w1 = 0u;
    for (passes = 0u; passes < 6000u; ++passes)
    {
        den_playback_bridge_service(&playback);
        if (playback.current == w1)
            saw_w1 = 1u;
    }
    CHECK_EQ(playback.current, w2);
    CHECK_EQ(saw_w1, 0u);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 0);
    CHECK_EQ(app.ui_router.now_playing.queue_carrying, 0u);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);

    index_fixture_free(&fx);
    return 0;
}

struct test_sim_ctx
{
    uint8_t bytes[128];
    uint8_t present;
};

static int test_sim_cover_read(void *context, const char *path,
                               void *buffer, size_t capacity,
                               size_t *out_size)
{
    const struct test_sim_ctx *ctx = (const struct test_sim_ctx *)context;
    size_t len;

    if ((ctx == NULL) || (ctx->present == 0u) || (path == NULL)
        || (buffer == NULL) || (capacity < 128u))
        return -1;
    len = strlen(path);
    if ((len < 4u) || (strcmp(path + len - 4u, ".sim") != 0))
        return -1;
    memcpy(buffer, ctx->bytes, 128u);
    if (out_size != NULL)
        *out_size = 128u;
    return 0;
}

static void build_dnm1(uint8_t out[128], uint64_t source_hash,
                       const uint64_t *neighbors, const uint8_t *pcts,
                       uint8_t count)
{
    uint32_t crc;
    unsigned i;

    memset(out, 0, 128u);
    out[0] = 'D';
    out[1] = 'N';
    out[2] = 'M';
    out[3] = '1';
    put_le64(&out[4], source_hash);
    out[12] = count;
    for (i = 0u; i < count; ++i)
    {
        put_le64(&out[16u + i * 8u], neighbors[i]);
        out[112u + i] = pcts[i];
    }
    crc = den_crc32c(0u, out, 124u);
    put_le32(&out[124], crc);
}

static int case_lyric_seek_and_sonic_dna_similar(void)
{
    struct test_sim_ctx sim;
    uint64_t src_hash = 0x100001003ULL;
    uint64_t neighbors[2] = { 0x10000100aULL, 0x100001011ULL };
    uint8_t pcts[2] = { 94u, 81u };
    den_model_track t0, t1, t2;
    uint8_t sim_count = 0u;
    const den_model_track *sim_tracks;

    if (boot_full_env(1u) != 0)
        return 1;
    if (open_fixture_library(30u) != 0)
        return 1;

    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    build_wav(&wav_b, WAV_SMALL_FRAMES, 200);

    t0 = den_library_bridge_find_by_hash(&library, src_hash);
    t1 = den_library_bridge_find_by_hash(&library, neighbors[0]);
    t2 = den_library_bridge_find_by_hash(&library, neighbors[1]);
    CHECK(t0 != DEN_MODEL_TRACK_NONE);
    CHECK(t1 != DEN_MODEL_TRACK_NONE);
    CHECK(t2 != DEN_MODEL_TRACK_NONE);

    src_map.wav_a_track = t0;
    src_map.wav_b_track = t1;

    /* 1) Lyric Navigation: browse -> Centre seeks to line timestamp & resumes. */
    lrc_ctx.text =
        "[00:00.01]Opening line\n[00:00.05]Second verse\n[00:00.08]Chorus line\n";
    den_library_bridge_set_lrc_reader(&library, test_lrc_read, &lrc_ctx);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, t0, 0u), 1);
    app.ui_router.now_playing.playing = 1u;
    for (unsigned pass = 0u; pass < 4u; ++pass)
        den_playback_bridge_service(&playback);
    CHECK_EQ(playback.started, 1u);
    CHECK_EQ(app.ui_router.now_playing.lyric_count, 3u);

    /* Pause, enter Lyrics view, scroll to line 2 ("Chorus line" at 80 ms), seek. */
    playback.running = 0u;
    app.ui_router.now_playing.playing = 0u;
    app.ui_router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_LYRICS;
    den_playback_bridge_note_lyric_scroll(&playback);
    den_ui_now_playing_wheel(&app.ui_router.now_playing, 2);
    CHECK_EQ(app.ui_router.now_playing.lyric_browsing, 1u);
    CHECK_EQ(app.ui_router.now_playing.lyric_selected, 2u);
    CHECK_EQ(den_playback_bridge_seek_lyric(&playback, 2u), DEN_OK);
    CHECK_EQ(app.ui_router.now_playing.lyric_browsing, 0u);
    CHECK_EQ(playback.lyric_user_scrolled, 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_active, 2u);
    CHECK_EQ(den_model_playback_elapsed(&playback.playback), 80u);
    CHECK_EQ(playback.running, 1u);
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);

    /* Menu cancel helper resets lyric_user_scrolled and lyric_browsing. */
    den_playback_bridge_note_lyric_scroll(&playback);
    app.ui_router.now_playing.lyric_browsing = 1u;
    den_playback_bridge_reset_lyric_scroll(&playback);
    CHECK_EQ(playback.lyric_user_scrolled, 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_browsing, 0u);

    /* 2) Sonic DNA .sim (DNM1): corrupted CRC is rejected, valid loads & plays. */
    memset(&sim, 0, sizeof sim);
    sim.present = 1u;
    build_dnm1(sim.bytes, src_hash, neighbors, pcts, 2u);
    sim.bytes[50] ^= 0xFFu; /* break CRC */
    den_library_bridge_set_cover_reader(&library, test_sim_cover_read, &sim);
    CHECK_EQ(den_library_bridge_load_similar(&library, src_hash), 0u);
    CHECK_EQ(app.ui_router.similar_count, 0u);

    build_dnm1(sim.bytes, src_hash, neighbors, pcts, 2u);
    CHECK_EQ(den_library_bridge_load_similar(&library, src_hash), 2u);
    CHECK_EQ(app.ui_router.similar_count, 2u);
    CHECK(app.ui_router.similar_items[0].title != NULL);
    CHECK(app.ui_router.similar_items[0].title[0] != '\0');
    CHECK_STR(app.ui_router.similar_items[0].match, "94%");
    CHECK_STR(app.ui_router.similar_items[1].match, "81%");

    sim_tracks = den_library_bridge_similar_tracks(&library, &sim_count);
    CHECK(sim_tracks != NULL);
    CHECK_EQ(sim_count, 2u);
    CHECK_EQ(sim_tracks[0], t1);
    CHECK_EQ(sim_tracks[1], t2);

    /* Play all similar -> queues t1 followed by t2 and starts playing t1. */
    CHECK_EQ(den_playback_bridge_play_similar(&playback, 0u), 1);
    CHECK_EQ(playback.current, t1);
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);
    CHECK_EQ(playback.running, 1u);

    index_fixture_free(&fx);
    return 0;
}

static int open_listening_fixture(void)
{
    static const uint32_t minutes[] = {6u, 3u, 7u, 1u, 2u, 0u, 20u, 16u, 1u};
    struct den_index index;
    index_fixture_free(&fx);
    CHECK_EQ(index_fixture_build(&fx, sizeof minutes / sizeof minutes[0], 0u, 0u), 0);
    CHECK_EQ(den_index_open(&index, fixture_read_cb, &fx, (uint64_t)fx.size), DEN_INDEX_OK);
    for (uint32_t i = 0u; i < sizeof minutes / sizeof minutes[0]; ++i)
    {
        uint8_t *record = fx.bytes + index.header.records_offset + i * DEN_INDEX_RECORD_BYTES;
        record[38] = DEN_INDEX_FORMAT_WAV;
        put_le32(&record[28], minutes[i] * 60000u);
        if (i == 4u)
            record[40] = DEN_INDEX_FLAG_UNPLAYABLE;
        if (i == 3u || i == 8u)
        {
            uint32_t path = (uint32_t)record[8] | ((uint32_t)record[9] << 8) |
                            ((uint32_t)record[10] << 16) | ((uint32_t)record[11] << 24);
            uint8_t *text = fx.bytes + index.header.text_offset + path;
            if (i == 3u)
                memcpy(text, "/Podcasts/", sizeof "/Podcasts/" - 1u);
            else
                memcpy(text, "/Audiobooks/", sizeof "/Audiobooks/" - 1u);
        }
    }

    CHECK_EQ(den_library_bridge_open_index(&library, fixture_read_cb, &fx,
                                           (uint64_t)fx.size), DEN_OK);
    den_playback_bridge_bind_library(&playback, &library);
    den_playback_bridge_set_track_source(&playback, map_track_source, &src_map);
    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    return 0;
}

#define MOOD_FIXTURE_ENTRIES 2051u

struct mood_fixture
{
    uint8_t bytes[16u + MOOD_FIXTURE_ENTRIES * 12u];
    size_t size;
    size_t read_limit;
    uint8_t absent;
};

static struct mood_fixture mood;

static uint64_t fixture_hash(uint32_t number)
{
    return 0x100000000ull + index_fixture_hash_low(number);
}

static void mood_build(uint32_t count)
{
    memset(&mood, 0, sizeof mood);
    mood.size = 16u + count * 12u;
    mood.read_limit = mood.size;
    memcpy(mood.bytes, "DNMC", 4u);
    put_le32(mood.bytes + 4u, 1u);
    put_le32(mood.bytes + 8u, count);
}

static void mood_entry(uint32_t row, uint64_t hash, int8_t v, int8_t a)
{
    uint8_t *entry = mood.bytes + 12u + row * 12u;
    put_le64(entry, hash);
    entry[8] = (uint8_t)v;
    entry[9] = (uint8_t)a;
}

static void mood_seal(void)
{
    put_le32(mood.bytes + mood.size - 4u,
             den_crc32c(0u, mood.bytes, mood.size - 4u));
}

static int mood_read(void *context, uint64_t offset, void *buffer, size_t length)
{
    const struct mood_fixture *fixture = context;
    if (offset > fixture->read_limit || length > fixture->read_limit - offset
        || length > 512u)
        return -1;
    memcpy(buffer, fixture->bytes + (size_t)offset, length);
    return 0;
}

static int mood_open(void *context, const char *path, den_library_read_fn *read,
                     void **file, uint64_t *size)
{
    const struct mood_fixture *fixture = context;
    if (fixture->absent || strcmp(path, "/.denpod/mood-compass.bin") != 0)
        return -1;
    *read = mood_read;
    *file = context;
    *size = fixture->size;
    return 0;
}

static int case_otg_menu_add_play_and_clear(void)
{
    den_prefs_otg list;
    den_model_track first, second, row;
    uint32_t writes;

    if (boot_full_env(1u) != 0 || open_listening_fixture() != 0)
        return 1;
    first = den_library_bridge_find_by_hash(&library, fixture_hash(7u));
    second = den_library_bridge_find_by_hash(&library, fixture_hash(2u));
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, first, 0u), 1);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_EXTRAS_ROWS - 1u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    for (uint32_t i = 0u; i < 6u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.listening.page, DEN_UI_LISTENING_OTG);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_STR(app.ui_router.listening.status, "Saved to On-the-Go");
    writes = prefs.writes;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(prefs.writes, writes);
    pump_app(1u, 1500001u);
    CHECK(app.ui_router.listening.status == NULL);

    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, second, 0u), 1);
    CHECK_EQ(den_playback_bridge_next(&playback), 1);
    CHECK_EQ(playback.current_hash, fixture_hash(2u));
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(den_prefs_load_otg(&prefs, &list), DEN_OK);
    CHECK_EQ(list.count, 2u);
    CHECK_EQ(list.hashes[0], fixture_hash(7u));
    CHECK_EQ(list.hashes[1], fixture_hash(2u));
    list.hashes[2] = list.hashes[1];
    list.hashes[1] = UINT64_MAX; /* A removed library track. */
    list.count = 3u;
    CHECK_EQ(den_prefs_save_otg(&prefs, &list), DEN_OK);
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(playback.current, first);
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);
    CHECK_EQ(den_model_queue_row(&playback.queue, 1u, &row), 1);
    CHECK_EQ(row, second);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.extras_page = DEN_UI_EXTRAS_LISTENING;
    app.ui_router.listening.page = DEN_UI_LISTENING_OTG;
    app.ui_router.listening.otg_selected = 2u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_STR(app.ui_router.listening.status, "On-the-Go cleared");
    CHECK_EQ(den_prefs_load_otg(&prefs, &list), DEN_OK);
    CHECK_EQ(list.count, 0u);
    CHECK_EQ(den_model_queue_count(&playback.queue), 2u);
    return 0;
}

static int case_mood_format_and_ranking(void)
{
    den_model_track tracks[DEN_LIBRARY_MOOD_TRACKS];
    static const struct { uint8_t offset; uint8_t bad; } invalid[] = {
        {0u, 'X'}, {4u, 2u}, {8u, 255u}, {20u, 101u},
        {21u, 155u}, {22u, 1u}, {23u, 1u}
    };

    if (boot_full_env(0u) != 0 || open_fixture_library(6u) != 0)
        return 1;
    den_library_bridge_set_mood_reader(&library, mood_open, &mood);
    mood_build(7u);
    mood_entry(0u, fixture_hash(4u), 0, 94); /* distance squared 36 */
    mood_entry(1u, fixture_hash(3u), 4, 96); /* 32, after two ties */
    mood_entry(2u, fixture_hash(2u), -3, 96); /* 25 */
    mood_entry(3u, fixture_hash(1u), 0, 95); /* 25, lower full hash */
    mood_entry(4u, fixture_hash(5u), -100, -100);
    mood_entry(5u, 0x200001000ull, 0, 100); /* missing from index */
    mood_entry(6u, fixture_hash(3u), 100, -100); /* duplicate */
    mood_seal();

    CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 5u);
    for (uint32_t i = 0u; i < 5u; ++i)
        CHECK_EQ(tracks[i], den_library_bridge_find_by_hash(&library, fixture_hash(i + 1u)));
    CHECK_EQ(den_library_bridge_mood_tracks(&library, 101, 100, tracks), 0u);

    mood.bytes[mood.size - 1u] ^= 1u;
    CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 0u);
    mood_seal();
    for (size_t i = 0u; i < sizeof invalid / sizeof invalid[0]; ++i)
    {
        uint8_t saved = mood.bytes[invalid[i].offset];
        mood.bytes[invalid[i].offset] = invalid[i].bad;
        mood_seal();
        CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 0u);
        mood.bytes[invalid[i].offset] = saved;
    }
    mood_seal();
    --mood.size;
    CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 0u);
    mood.size += 2u;
    CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 0u);
    --mood.size;
    --mood.read_limit;
    CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 0u);
    mood_build(0u);
    mood_seal();
    CHECK_EQ(den_library_bridge_mood_tracks(&library, 0, 100, tracks), 0u);
    return 0;
}

static int case_mood_streams_and_caps_the_queue(void)
{
    den_model_track tracks[DEN_LIBRARY_MOOD_TRACKS];

    if (boot_full_env(0u) != 0 || open_fixture_library(26u) != 0)
        return 1;
    den_library_bridge_set_mood_reader(&library, mood_open, &mood);
    mood_build(MOOD_FIXTURE_ENTRIES);
    for (uint32_t i = 0u; i < MOOD_FIXTURE_ENTRIES - 26u; ++i)
        mood_entry(i, fixture_hash(25u), 100, -100);
    for (uint32_t i = 0u; i < 26u; ++i)
        mood_entry(MOOD_FIXTURE_ENTRIES - 26u + i, fixture_hash(25u - i), -100, 100);
    mood_seal();

    CHECK_EQ(den_library_bridge_mood_tracks(&library, -100, 100, tracks),
             DEN_LIBRARY_MOOD_TRACKS);
    for (uint32_t i = 0u; i < DEN_LIBRARY_MOOD_TRACKS; ++i)
        CHECK_EQ(tracks[i], den_library_bridge_find_by_hash(&library, fixture_hash(i)));
    /* Reject a bad entry in the final chunk even with a matching CRC. */
    mood.bytes[mood.size - 5u] = 1u;
    mood_seal();
    CHECK_EQ(den_library_bridge_mood_tracks(&library, -100, 100, tracks), 0u);
    return 0;
}

static int case_mood_selector_launches_and_handles_unavailable(void)
{
    den_model_track track;

    if (boot_full_env(0u) != 0 || open_listening_fixture() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback,
        den_library_bridge_find_by_hash(&library, fixture_hash(7u)), 0u), 1);
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&playback);
    CHECK_EQ(playback.current_hash, fixture_hash(7u));
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = DEN_UI_EXTRAS_ROWS - 1u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    for (uint32_t i = 0u; i < 5u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    for (uint32_t i = 0u; i < 2u; ++i)
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);

    mood_build(1u);
    mood_entry(0u, 0x200001000ull, 100, 0);
    mood_seal();
    den_library_bridge_set_mood_reader(&library, mood_open, &mood);
    for (uint8_t i = 0u; i < 3u; ++i)
    {
        /* Missing file, corrupt trailer, then a valid but unresolved hash. */
        mood.absent = (uint8_t)(i == 0u);
        mood_seal();
        if (i == 1u)
            mood.bytes[mood.size - 1u] ^= 1u;
        wheel_down(DEN_WHEEL_RAW_CENTRE);
        wheel_up(DEN_WHEEL_RAW_CENTRE);
        CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_GAMES);
        CHECK(app.ui_router.listening.status != NULL);
        CHECK_STR(app.ui_router.listening.status, "Sync Mood Compass from DenPod Companion");
        CHECK_EQ(playback.current_hash, fixture_hash(7u));
        CHECK_EQ(den_model_queue_count(&playback.queue), 1u);
        CHECK_EQ(playback.running, 0u);
    }
    mood_build(3u);
    mood_entry(0u, fixture_hash(0u), 0, 100);
    mood_entry(1u, fixture_hash(1u), 99, -1);
    mood_entry(2u, fixture_hash(2u), 100, 0);
    mood_seal();
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(den_playback_bridge_is_playing(&playback), 1u);
    CHECK_EQ(playback.current_hash, fixture_hash(2u));
    CHECK_EQ(den_model_queue_count(&playback.queue), 3u);
    CHECK_EQ(den_model_queue_row(&playback.queue, 1u, &track), 1);
    CHECK_EQ(track, den_library_bridge_find_by_hash(&library, fixture_hash(1u)));
    CHECK_EQ(den_model_queue_row(&playback.queue, 2u, &track), 1);
    CHECK_EQ(track, den_library_bridge_find_by_hash(&library, fixture_hash(0u)));
    CHECK_EQ(den_ui_router_shuffle(&app.ui_router), 1u);
    return 0;
}

struct liner_fixture
{
    const char *text;
    size_t length;
};

static int liner_read(void *context, const char *path, void *buffer,
                      size_t capacity, size_t *size)
{
    const struct liner_fixture *fixture = context;
    if (strcmp(path, "/Covers/000000010000100a.txt") != 0
        || capacity != DEN_LIBRARY_LINER_NOTE_BYTES)
        return -1;
    *size = fixture->length;
    if (*size <= capacity)
        memcpy(buffer, fixture->text, *size);
    return 0;
}

static int case_liner_sidecar_loads_and_tracks_playback(void)
{
    static const char note[] = "Été à Montréal.\nFrom my friend Zoë.";
    char full[DEN_LIBRARY_LINER_NOTE_BYTES];
    struct liner_fixture liner = {note, sizeof note - 1u};
    den_model_track run[2];
    den_ui_now_playing *np = &app.ui_router.now_playing;
    const char *text;

    if (boot_full_env(0u) != 0 || open_fixture_library(12u) != 0)
        return 1;
    den_library_bridge_set_cover_reader(&library, liner_read, &liner);
    CHECK(den_library_bridge_load_liner_note(&library, fixture_hash(0u)) == NULL);
    text = den_library_bridge_load_liner_note(&library, fixture_hash(10u));
    CHECK(text != NULL);
    CHECK_STR(text, note);
    memset(full, 'x', sizeof full);
    liner.text = full;
    liner.length = sizeof full;
    text = den_library_bridge_load_liner_note(&library, fixture_hash(10u));
    CHECK(text != NULL);
    CHECK_EQ(strlen(text), DEN_LIBRARY_LINER_NOTE_BYTES);
    CHECK_EQ(text[DEN_LIBRARY_LINER_NOTE_BYTES - 1u], 'x');
    liner.length += 1u;
    CHECK(den_library_bridge_load_liner_note(&library, fixture_hash(10u)) == NULL);
    liner.length = 0u;
    CHECK(den_library_bridge_load_liner_note(&library, fixture_hash(10u)) == NULL);
    liner.text = note;
    liner.length = sizeof note;
    CHECK(den_library_bridge_load_liner_note(&library, fixture_hash(10u)) == NULL);
    --liner.length;

    /* Both tracks must use the fixture WAV decoder. */
    struct den_index index;
    CHECK_EQ(den_index_open(&index, fixture_read_cb, &fx, (uint64_t)fx.size), DEN_INDEX_OK);
    fx.bytes[index.header.records_offset + 10u * DEN_INDEX_RECORD_BYTES + 38u] =
        DEN_INDEX_FORMAT_WAV;
    fx.bytes[index.header.records_offset + 11u * DEN_INDEX_RECORD_BYTES + 38u] =
        DEN_INDEX_FORMAT_WAV;
    CHECK_EQ(den_library_bridge_open_index(&library, fixture_read_cb, &fx,
                                           (uint64_t)fx.size), DEN_OK);
    build_wav(&wav_a, WAV_SMALL_FRAMES, 100);
    run[0] = den_library_bridge_find_by_hash(&library, fixture_hash(10u));
    run[1] = den_library_bridge_find_by_hash(&library, fixture_hash(11u));
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, run[0], 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, run[1], 0u), 1);
    CHECK(np->liner_note != NULL);
    CHECK_STR(np->liner_note, note);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    for (uint8_t i = 0u; i < 3u; ++i)
    {
        wheel_down(DEN_WHEEL_RAW_CENTRE);
        wheel_up(DEN_WHEEL_RAW_CENTRE);
    }
    CHECK_EQ(np->view, DEN_UI_NP_VIEW_NOTES);
    den_playback_bridge_next(&playback);
    CHECK_EQ(playback.current_hash, fixture_hash(11u));
    CHECK(np->liner_note == NULL);
    CHECK_EQ(np->view, DEN_UI_NP_VIEW_FULL);
    for (uint8_t i = 0u; i < 3u; ++i)
    {
        wheel_down(DEN_WHEEL_RAW_CENTRE);
        wheel_up(DEN_WHEEL_RAW_CENTRE);
    }
    CHECK_EQ(np->view, DEN_UI_NP_VIEW_QUEUE);
    return 0;
}

static int case_listening_modes_follow_the_audible_track(void)
{
    den_prefs_pin_record pin[2];
    uint32_t count;
    if (boot_full_env(1u) != 0 || open_listening_fixture() != 0)
        return 1;
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ALBUM_INFO), DEN_OK);
    (void)den_library_bridge_service(&library);
    CHECK_EQ(den_library_bridge_album_track_count(&library), 9u);
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL), DEN_OK);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = (uint8_t)(DEN_UI_EXTRAS_ROWS - 1u);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.blind_mode, 1u);
    CHECK_EQ(den_ui_router_handle_event(&app.ui_router, DEN_UI_INPUT_WHEEL_CW), DEN_OK);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(app.ui_router.now_playing.premiere_mode, 1u);
    CHECK_EQ(playback.current_hash, 0x100001000ull);
    CHECK_EQ(playback.shuffle_seen, 0u);

    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.blind_revealed, 1u);
    CHECK_EQ(app.ui_router.now_playing.view, DEN_UI_NP_VIEW_FULL);
    CHECK_EQ(den_model_playback_seek(&playback.playback, 88u), 1);
    CHECK_EQ(den_playback_bridge_pin_current(&playback), DEN_OK);
    CHECK_EQ(den_prefs_load_pins(&prefs, pin, 2u, &count), DEN_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(pin[0].content_hash, 0x100001000ull);
    CHECK_EQ(pin[0].position_ms, 88u);
    CHECK_EQ(pin[0].flags, 0u);

    den_playback_bridge_next(&playback);
    CHECK_EQ(playback.current_hash, 0x100001001ull);
    CHECK_EQ(app.ui_router.now_playing.blind_mode, 1u);
    CHECK_EQ(app.ui_router.now_playing.blind_revealed, 0u);
    CHECK_EQ(app.ui_router.now_playing.premiere_mode, 1u);
    for (uint32_t i = 0u; i < 3000u && playback.started; ++i)
        den_playback_bridge_service(&playback);
    CHECK_EQ(playback.started, 0u);
    CHECK_EQ(app.ui_router.now_playing.premiere_mode, 0u);
    CHECK_EQ(den_ui_router_repeat(&app.ui_router), DEN_UI_NP_REPEAT_ALL);

    CHECK_EQ(den_playback_bridge_start_premiere(&playback), DEN_OK);
    den_playback_bridge_select(&playback, 1u);
    CHECK_EQ(app.ui_router.now_playing.premiere_mode, 0u);

    /* A spoken pin sets the flag consumed by the companion. */
    den_playback_bridge_stop(&playback);
    CHECK_EQ(den_model_queue_clear(&playback.queue), 1);
    den_model_track spoken = den_library_bridge_find_by_hash(&library, 0x100001003ull);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, spoken, 1u), 1);
    app.ui_router.now_playing.playing = 0u;
    den_playback_bridge_service(&playback);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    app.ui_router.games.selected = (uint8_t)(DEN_UI_EXTRAS_ROWS - 1u);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    app.ui_router.listening.selected = 3u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_STR(app.ui_router.listening.status, "Memory pin saved");
    CHECK_EQ(den_prefs_load_pins(&prefs, pin, 2u, &count), DEN_OK);
    CHECK_EQ(count, 2u);
    CHECK_EQ(pin[1].content_hash, 0x100001003ull);
    CHECK_EQ(pin[1].flags, DEN_PREFS_PIN_FLAG_SPOKEN);
    return 0;
}

static int case_duration_queue_fits_with_a_swap(void)
{
    den_model_track one_track[1];
    den_model_track track;
    uint32_t total;
    uint32_t count;
    if (boot_full_env(0u) != 0 || open_listening_fixture() != 0)
        return 1;
    CHECK_EQ(den_playback_bridge_play_perfect_duration(&playback, 9u, &total, &count),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_playback_bridge_play_perfect_duration(&playback, 10u, &total, &count),
             DEN_OK);
    CHECK_EQ(total, 600000u);
    CHECK_EQ(count, 2u);
    CHECK_EQ(playback.current_hash, 0x100001001ull);
    CHECK_EQ(den_model_queue_next(&playback.queue, &track), 1);
    CHECK_EQ(track, den_library_bridge_find_by_hash(&library, 0x100001002ull));
    CHECK_EQ(app.ui_router.now_playing.playing, 1u);
    CHECK_EQ(den_library_bridge_build_duration(&library, 10u, one_track, 1u,
                                               &total, &count), DEN_OK);
    CHECK_EQ(total, 420000u);
    CHECK_EQ(count, 1u);
    CHECK_EQ(one_track[0], track);

    /* With no fitting song the shortest eligible track wins. */
    const uint64_t base = library.index.header.records_offset;
    for (uint32_t i = 0u; i < 3u; ++i)
        put_le32(&fx.bytes[base + i * DEN_INDEX_RECORD_BYTES + 28u], 1200000u);
    CHECK_EQ(den_library_bridge_open_index(&library, fixture_read_cb, &fx,
                                           (uint64_t)fx.size), DEN_OK);
    CHECK_EQ(den_playback_bridge_play_perfect_duration(&playback, 10u, &total, &count),
             DEN_OK);
    CHECK_EQ(total, 960000u);
    CHECK_EQ(count, 1u);
    CHECK_EQ(playback.current_hash, 0x100001007ull);
    return 0;
}

static int case_listening_rooms_switch_and_restore(void)
{
    if (boot_full_env(1u) != 0 || open_listening_fixture() != 0)
        return 1;
    den_model_track first = den_library_bridge_find_by_hash(&library, 0x100001000ull);
    den_model_track next = den_library_bridge_find_by_hash(&library, 0x100001001ull);
    den_model_track late = den_library_bridge_find_by_hash(&library, 0x100001002ull);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, first, 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, next, 0u), 1);
    den_playback_bridge_next(&playback);
    CHECK_EQ(den_model_playback_seek(&playback.playback, 127u), 1);
    den_ui_router_set_volume(&app.ui_router, 77u, 0u);
    CHECK_EQ(den_ui_router_set_eq_preset(&app.ui_router, 3u), DEN_OK);
    CHECK_EQ(den_ui_router_set_shuffle(&app.ui_router, 1u), DEN_OK);
    CHECK_EQ(den_ui_router_set_repeat(&app.ui_router, DEN_UI_NP_REPEAT_ALL), DEN_OK);
    CHECK_EQ(den_ui_router_set_brightness_index(&app.ui_router, 3u), DEN_OK);

    /* Let the outgoing room reach disk, then refuse the active-room marker. */
    tsm.fail_after = 3u;
    tsm.fail_writes = UINT32_MAX;
    CHECK_EQ(den_playback_bridge_switch_room(&playback, 1u), DEN_ERR_STATE);
    CHECK_EQ(app.ui_router.listening.room_active, 0u);
    CHECK_EQ(playback.current_hash, 0x100001001ull);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 127u);
    tsm.fail_writes = 0u;

    CHECK_EQ(den_playback_bridge_switch_room(&playback, 1u), DEN_OK);
    CHECK_EQ(app.ui_router.listening.room_active, 1u);
    CHECK_EQ(den_model_queue_count(&playback.queue), 0u);
    CHECK(app.ui_router.now_playing.title == NULL);
    CHECK_EQ(app.ui_router.now_playing.volume_255, DEN_PREFS_DEFAULT_VOLUME);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, late, 0u), 1);
    CHECK_EQ(den_model_playback_seek(&playback.playback, 55u), 1);
    den_ui_router_set_volume(&app.ui_router, 49u, 0u);
    CHECK_EQ(den_ui_router_set_brightness_index(&app.ui_router, 0u), DEN_OK);

    CHECK_EQ(den_playback_bridge_switch_room(&playback, 0u), DEN_OK);
    CHECK_EQ(playback.current_hash, 0x100001001ull);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 127u);
    CHECK_EQ(playback.history_count, 1u);
    CHECK_EQ(playback.history[0], first);
    CHECK_EQ(playback.running, 0u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 77u);
    CHECK_EQ(den_ui_router_eq_preset(&app.ui_router), 3u);
    CHECK_EQ(den_ui_router_shuffle(&app.ui_router), 1u);
    CHECK_EQ(den_ui_router_repeat(&app.ui_router), DEN_UI_NP_REPEAT_ALL);
    CHECK_EQ(den_ui_router_brightness_index(&app.ui_router), 3u);

    CHECK_EQ(den_playback_bridge_switch_room(&playback, 1u), DEN_OK);
    CHECK_EQ(playback.current_hash, 0x100001002ull);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 55u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 49u);
    CHECK_EQ(den_ui_router_brightness_index(&app.ui_router), 0u);
    den_playback_bridge_save_queue(&playback);
    struct den_state_media handle = tsm_handle();
    CHECK_EQ(den_prefs_open_media(&prefs_again, &handle), DEN_OK);
    CHECK_EQ(den_app_set_prefs(&app, &prefs_again), DEN_OK);
    den_playback_bridge_init(&playback, &app);
    den_playback_bridge_bind_library(&playback, &library);
    den_playback_bridge_set_track_source(&playback, map_track_source, &src_map);
    den_playback_bridge_restore_queue(&playback);
    CHECK_EQ(app.ui_router.listening.room_active, 1u);
    CHECK_EQ(playback.current_hash, 0x100001002ull);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 55u);
    CHECK_EQ(app.ui_router.now_playing.volume_255, 49u);
    CHECK_EQ(playback.running, 0u);
    return 0;
}

static int case_lyric_seek_waits_for_header_and_reports_failure(void)
{
    if (boot_full_env(0u) != 0 || open_listening_fixture() != 0)
        return 1;
    struct test_lrc_ctx lyrics = { .text = "[00:00.01]Opening\n[00:00.08]Second\n" };
    den_library_bridge_set_lrc_reader(&library, test_lrc_read, &lyrics);
    den_model_track track = den_library_bridge_find_by_hash(&library, fixture_hash(0u));
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, track, 0u), 1);
    CHECK_EQ(playback.sample_rate, 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_active, UINT32_MAX);
    CHECK_EQ(den_playback_bridge_seek_lyric(&playback, 1u), DEN_ERR_BUSY);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_active, UINT32_MAX);
    CHECK_EQ(playback.pending_seek_ms, 80u);
    for (uint32_t i = 0u; i < 30u && playback.lyric_seek_waiting; ++i)
        den_playback_bridge_service(&playback);
    CHECK_EQ(playback.lyric_seek_waiting, 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_active, 1u);
    CHECK_EQ(den_playback_bridge_elapsed(&playback), 80u);

    den_playback_bridge_stop(&playback);
    /* The stopped track's lyrics are no longer published, and a lyric seek
     * refused against the stopped stream exits manual browsing instead of
     * stranding the view on lines that are gone. */
    CHECK(app.ui_router.now_playing.lyrics == NULL);
    CHECK_EQ(app.ui_router.now_playing.lyric_count, 0u);
    app.ui_router.now_playing.lyric_browsing = 1u;
    CHECK_EQ(den_playback_bridge_seek_lyric(&playback, 0u), DEN_ERR_STATE);
    CHECK_EQ(app.ui_router.now_playing.lyric_browsing, 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_active, 1u);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    app.ui_router.now_playing.view = DEN_UI_NP_VIEW_LYRICS;
    app.ui_router.now_playing.lyric_browsing = 1u;
    app.ui_router.now_playing.lyric_selected = 0u;
    app.ui_router.now_playing.lyric_seek_pending = 1u;
    app.ui_router.similar_play_pending = 1u;
    CHECK_EQ(den_app_set_playback(&app, NULL), DEN_OK);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.lyric_active, 1u);
    /* No lyrics are published, so Centre confirms no line: the pending
     * flags are consumed and browsing ends. */
    CHECK_EQ(app.ui_router.now_playing.lyric_browsing, 0u);
    CHECK_EQ(app.ui_router.now_playing.lyric_seek_pending, 0u);
    CHECK_EQ(app.ui_router.similar_play_pending, 0u);
    return 0;
}

static int case_failed_run_preserves_carry_and_playing_track(void)
{
    if (boot_full_env(0u) != 0 || open_listening_fixture() != 0)
        return 1;
    den_model_track first = den_library_bridge_find_by_hash(&library, fixture_hash(0u));
    den_model_track next = den_library_bridge_find_by_hash(&library, fixture_hash(1u));
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ALBUM_INFO), DEN_OK);
    (void)den_library_bridge_service(&library);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, first, 0u), 1);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, next, 0u), 1);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    app.ui_router.now_playing.view = DEN_UI_NP_VIEW_QUEUE;
    CHECK_EQ(den_playback_bridge_queue_pick_up(&playback), 1);

    library.similar_tracks[0] = next;
    library.similar_count = 1u;
    uint32_t total = 0u, count = 0u;
    CHECK_EQ(den_playback_bridge_play_similar(&playback, 0u), 0);
    CHECK_EQ(den_playback_bridge_start_premiere(&playback), DEN_ERR_STATE);
    CHECK_EQ(den_playback_bridge_play_perfect_duration(&playback, 10u,
                                                       &total, &count), DEN_ERR_STATE);
    CHECK_EQ(playback.orig_count, 2u);
    CHECK_EQ(playback.orig_slots[0], first);
    CHECK_EQ(playback.orig_slots[1], next);
    CHECK_EQ(playback.current_hash, fixture_hash(0u));

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_CHARGING), DEN_OK);
    CHECK_EQ(den_model_queue_carrying(&playback.queue), 0);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ALBUM_INFO), DEN_OK);
    (void)den_library_bridge_service(&library);
    src_map.unopenable_track = next;
    CHECK_EQ(den_playback_bridge_play_similar(&playback, 0u), 0);
    CHECK_EQ(playback.current_hash, fixture_hash(0u));
    app.album_info.selected = 1u;
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ALBUM_INFO);
    CHECK_EQ(playback.current_hash, fixture_hash(0u));
    CHECK_STR(app.ui_router.now_playing.title, playback.now_title);
    return 0;
}

static int case_room_restore_refusal_and_save_retry(void)
{
    if (boot_full_env(1u) != 0 || open_listening_fixture() != 0)
        return 1;
    den_model_track track = den_library_bridge_find_by_hash(&library, fixture_hash(0u));
    CHECK_EQ(den_playback_bridge_switch_room(&playback, 1u), DEN_OK);
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, track, 0u), 1);
    CHECK_EQ(den_model_playback_seek(&playback.playback, 45u), 1);
    tsm.fail_writes = UINT32_MAX;
    den_playback_bridge_save_queue(&playback);
    CHECK_EQ(playback.room_save_pending, 1u);
    tsm.fail_writes = 0u;
    den_fake_time_advance(1000000u);
    den_playback_bridge_service_room(&playback);
    CHECK_EQ(playback.room_save_pending, 0u);
    den_prefs_room_record room;
    CHECK_EQ(den_prefs_load_room(&prefs, 1u, &room), DEN_OK);
    CHECK_EQ(room.elapsed_ms, 45u);

    uint8_t invalid = UINT8_MAX;
    CHECK_EQ(den_state_log_append(&prefs.log, DEN_PREFS_TYPE_ROOM, 1u,
                                   &invalid, sizeof invalid), DEN_STATE_OK);
    den_playback_bridge_restore_queue(&playback);
    CHECK_EQ(playback.rooms_enabled, 0u);
    CHECK_EQ(app.ui_router.listening.room_active, 0u);
    CHECK_EQ(den_model_queue_count(&playback.queue), 0u);
    CHECK(app.ui_router.now_playing.title == NULL);
    CHECK_EQ(den_playback_bridge_switch_room(&playback, 1u), DEN_ERR_STATE);
    return 0;
}

static int case_now_playing_play_hold_pins_without_changing_transport(void)
{
    if (boot_full_env(1u) != 0 || open_listening_fixture() != 0)
        return 1;
    den_model_track track = den_library_bridge_find_by_hash(&library, fixture_hash(0u));
    CHECK_EQ(den_playback_bridge_queue_play_or_append_track(&playback, track, 0u), 1);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);

    /* A short Centre still changes view and a short Play still pauses. */
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.view, DEN_UI_NP_VIEW_MINIMAL);
    wheel_down(DEN_WHEEL_RAW_PLAY);
    wheel_up(DEN_WHEEL_RAW_PLAY);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);

    wheel_down(DEN_WHEEL_RAW_PLAY);
    pump_app(1u, DEN_APP_PLAY_HOLD_US);
    CHECK_STR(app.pin_status, "Memory pin saved");
    pump_app(1u, 100000u);
    wheel_up(DEN_WHEEL_RAW_PLAY);
    CHECK_EQ(app.ui_router.now_playing.view, DEN_UI_NP_VIEW_MINIMAL);
    CHECK_EQ(app.ui_router.now_playing.playing, 0u);
    den_prefs_pin_record pins[2];
    uint32_t count = 0u;
    CHECK_EQ(den_prefs_load_pins(&prefs, pins, 2u, &count), DEN_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(pins[0].content_hash, fixture_hash(0u));
    pump_app(1u, 1500000u);
    CHECK(app.pin_status == NULL);

    app.ui_router.now_playing.blind_mode = 1u;
    app.ui_router.now_playing.blind_revealed = 0u;
    app.ui_router.now_playing.view = DEN_UI_NP_VIEW_NOTES;
    pump_app(1u, 1000u);
    CHECK_EQ(app.ui_router.now_playing.view, DEN_UI_NP_VIEW_FULL);
    wheel_down(DEN_WHEEL_RAW_CENTRE);
    wheel_up(DEN_WHEEL_RAW_CENTRE);
    CHECK_EQ(app.ui_router.now_playing.blind_revealed, 1u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "a deferred lyric seek publishes only after landing",
          case_lyric_seek_waits_for_header_and_reports_failure },
        { "failed starts preserve playback and leaving Queue cancels carry",
          case_failed_run_preserves_carry_and_playing_track },
        { "failed room restore clears UI and a refused save is retried",
          case_room_restore_refusal_and_save_retry },
        { "Now Playing Play hold pins while Centre and short Play keep their actions",
          case_now_playing_play_hold_pins_without_changing_transport },
        { "DNMC format validation and exact mood ranking", case_mood_format_and_ranking },
        { "DNMC full streaming validation and 20-track cap", case_mood_streams_and_caps_the_queue },
        { "Mood Compass launches a ranked queue and handles missing data",
          case_mood_selector_launches_and_handles_unavailable },
        { "On-the-Go menu adds uniquely, plays in order and clears its saved list",
          case_otg_menu_add_play_and_clear },
        { "liner note sidecar bounds, UTF-8 and audible track changes",
          case_liner_sidecar_loads_and_tracks_playback },
        { "blind reveal, album premiere and memory pins follow playback",
          case_listening_modes_follow_the_audible_track },
        { "duration queue skips spoken tracks and improves its fit by swapping",
          case_duration_queue_fits_with_a_swap },
        { "listening rooms switch atomically and restore paused after reopen",
          case_listening_rooms_switch_and_restore },
        { "lyric seek on Centre and Sonic DNA DNM1 similar queue",
          case_lyric_seek_and_sonic_dna_similar },
        { "prefs extra settings, queue, failure and settings.bin import",
          case_prefs_extra_and_import_settings },
        { "library bridge hash, seek anchors, ladder letter and lrc",
          case_library_bridge_extensions },
        { "ladder letter resolves after the window refill",
          case_ladder_after_window_refill },
        { "playback shuffle, repeat, prev 3s/history and end-of-album sleep",
          case_playback_shuffle_repeat_prev_and_sleep },
        { "playback WAV seek, accelerating scrub and MP3 VBR seek anchors",
          case_playback_seek_scrub_and_mp3_anchors },
        { "queue pick/carry/drop/cancel/remove/restore and true gapless",
          case_playback_queue_persistence_and_gapless },
        { "custom EQ, ReplayGain scan, lyrics lock and bad-track failure log",
          case_playback_eq_replaygain_lyrics_and_bad_track },
        { "app hold timers and Error 3s + 10s Safe Mode countdown",
          case_app_hold_timers_and_safe_mode },
        { "gapless skips unopenable track without queue/history corruption",
          case_gapless_skips_unopenable_track_without_corruption },
        { "wave 3b queue window and dma-only pump read nothing",
          case_wave3b_queue_window_and_dma_only_pump },
        { "paused Next/Prev stage silently; explicit plays sound",
          case_paused_next_prev_and_explicit_play },
        { "carry: manual Next/Prev ignored, natural end drops in place",
          case_carry_manual_ignored_and_natural_end_drop }
    };

    return den_test_run("player_interactions", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
