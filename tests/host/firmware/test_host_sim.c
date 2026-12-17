/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_host_sim.c — the host simulator's contract, in the order Swift uses it.
 *
 * The cases are the library's promises: the status layout is the one the Swift
 * side asserts, the firmware boots over the fake board, a wheel turn and two
 * Centre presses navigate the product's own screens until Now Playing decodes
 * real WAV samples into the capture ring, the charging and error paths update
 * the telemetry without a watchdog slip, the state partition saves as a valid
 * 0xDF image, and stop/start leave nothing behind.
 *
 * What a green run says is *tested* (§14.5), never *run*: no image from this
 * repository has been on a device.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "den_host_sim.h"
#include "den_state_log.h"
#include "den_test.h"
#include "den_ui_router.h"
#include "index_fixture.h"

#define TEST_STATE_PATH "/tmp/denpod-sim-state-test.img"
#define TEST_VOL_DIR "/tmp/denpod-sim-vol-test"
#define TEST_VOL_INDEX "/tmp/denpod-sim-vol-test/denpod-index"
#define TEST_PCM_FRAMES 4096u

static uint8_t s_rgba[DEN_SIM_RGBA_BYTES];
static int16_t s_pcm[TEST_PCM_FRAMES * 2u];

static uint32_t color_pixels(const uint8_t *rgba)
{
    uint32_t x;
    uint32_t y;
    uint32_t count = 0u;

    for (y = 0u; y < DEN_SIM_HEIGHT; ++y) {
        for (x = 0u; x < DEN_SIM_WIDTH; ++x) {
            const uint8_t *pixel =
                rgba + ((size_t)y * DEN_SIM_WIDTH + (size_t)x) * 4u;

            if ((pixel[0] != 12u) || (pixel[1] != 12u)
                || (pixel[2] != 12u))
                ++count;
        }
    }
    return count;
}

static int pcm_is_audible(const int16_t *pcm, uint32_t frames)
{
    uint32_t i;

    for (i = 0u; i < frames * 2u; ++i) {
        if (pcm[i] != 0)
            return 1;
    }
    return 0;
}

static int case_status_size(void)
{
    CHECK_EQ(den_sim_status_size(), (uint32_t)sizeof(den_sim_status));
    CHECK(den_sim_status_size() > 0u);
    return 0;
}

static int case_start_boots_the_root(void)
{
    den_sim_status status;
    uint32_t hash;

    CHECK_EQ(den_sim_start(), 0);
    CHECK(den_sim_load_volume(NULL) == -1);
    den_sim_get_state(&status);

    CHECK_EQ(status.booted, 1u);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ROOT);
    CHECK_EQ(status.watchdog_slips, 0u);
    CHECK_EQ(status.backlight_on, 1u);
    CHECK_EQ(status.display_on, 1u);

    hash = den_sim_copy_rgba(s_rgba, (uint32_t)sizeof s_rgba);
    CHECK(hash != 0u);
    /* The Root screen is a picture, not the panel's power-on white. */
    CHECK(color_pixels(s_rgba) > 1000u);
    return 0;
}

static int case_wheel_and_centre_play_real_pcm(void)
{
    den_sim_status status;
    uint32_t before;
    uint32_t after;
    uint32_t frames;
    uint32_t sample_rate = 0u;
    uint8_t volume = 0u;
    uint8_t muted = 1u;

    CHECK_EQ(den_sim_start(), 0);
    before = den_sim_copy_rgba(s_rgba, (uint32_t)sizeof s_rgba);

    /* Root: Centre opens Albums. */
    den_sim_button(DEN_SIM_BTN_CENTRE, 1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 0);
    den_sim_get_state(&status);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ALBUMS);

    /* A detent right and a detent left move the same list and come back to
     * the first album (Time Out), which is the music the demo is for. */
    den_sim_wheel_turn(1);
    den_sim_wheel_turn(-1);
    den_sim_get_state(&status);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ALBUMS);

    /* Centre on the album opens Album Info; a detent picks the second track
     * and Centre starts it. */
    den_sim_button(DEN_SIM_BTN_CENTRE, 1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 0);
    den_sim_get_state(&status);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ALBUM_INFO);

    den_sim_wheel_turn(1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 0);
    den_sim_get_state(&status);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_NOW_PLAYING);
    CHECK_EQ(status.playing, 1u);
    CHECK_EQ(status.muted, 0u);
    CHECK_EQ(status.duration_ms, 45000u);
    CHECK(status.title[0] != '\0');

    /* The decoder has real frames to give the audio engine, and they are not
     * silence: the demo WAV is generated through the product's WAV path. */
    den_sim_advance_us(200000u);
    frames = den_sim_pull_pcm(s_pcm, TEST_PCM_FRAMES, &sample_rate, &volume,
                              &muted);
    CHECK(frames > 0u);
    CHECK_EQ(sample_rate, 44100u);
    CHECK_EQ(muted, 0u);
    CHECK(pcm_is_audible(s_pcm, frames));

    after = den_sim_copy_rgba(s_rgba, (uint32_t)sizeof s_rgba);
    CHECK(before != after);
    return 0;
}

static void sim_tap(uint32_t key)
{
    den_sim_button(key, 1);
    den_sim_button(key, 0);
}

static int case_needle_drop(void)
{
    den_sim_status before, after;
    uint32_t rate = 0u, frames;
    uint8_t volume = 0u, muted = 1u;
    den_sim_stop();
    CHECK_EQ(den_sim_start(), 0);
    den_sim_show_screen(DEN_UI_SCREEN_NEEDLE);
    den_sim_advance_us(200000u);
    frames = den_sim_pull_pcm(s_pcm, TEST_PCM_FRAMES, &rate, &volume, &muted);
    CHECK(frames > 0u);
    CHECK(pcm_is_audible(s_pcm, frames));
    CHECK_EQ(muted, 0u);
    den_sim_advance_us(6000000u);
    den_sim_get_state(&after);
    CHECK_EQ(after.playing, 0u);
    sim_tap(DEN_SIM_BTN_NEXT);
    den_sim_advance_us(150000u);
    den_sim_get_state(&after);
    CHECK_EQ(after.playing, 1u);
    sim_tap(DEN_SIM_BTN_CENTRE);
    den_sim_get_state(&after);
    CHECK_EQ(after.playing, 0u);
    sim_tap(DEN_SIM_BTN_MENU);
    den_sim_stop();
    CHECK_EQ(den_sim_start(), 0);
    sim_tap(DEN_SIM_BTN_CENTRE);
    sim_tap(DEN_SIM_BTN_CENTRE);
    sim_tap(DEN_SIM_BTN_CENTRE);
    den_sim_advance_us(600000u);
    den_sim_get_state(&before);
    CHECK(before.elapsed_ms > 0u);
    den_sim_show_screen(DEN_UI_SCREEN_NEEDLE);
    den_sim_advance_us(200000u);
    sim_tap(DEN_SIM_BTN_MENU);
    den_sim_get_state(&after);
    CHECK_EQ(after.playing, 1u);
    CHECK(strcmp(before.title, after.title) == 0);
    CHECK(after.elapsed_ms >= before.elapsed_ms);
    CHECK(after.elapsed_ms < before.elapsed_ms + 500u);
    sim_tap(DEN_SIM_BTN_PLAY);
    den_sim_show_screen(DEN_UI_SCREEN_NEEDLE);
    den_sim_advance_us(200000u);
    sim_tap(DEN_SIM_BTN_MENU);
    den_sim_get_state(&after);
    CHECK_EQ(after.playing, 0u);
    return 0;
}

static int case_battery_and_error_update_telemetry(void)
{
    den_sim_status status;

    CHECK_EQ(den_sim_start(), 0);
    den_sim_set_battery(80u, 1u, 1u);
    den_sim_show_screen((uint32_t)DEN_UI_SCREEN_ERROR);
    den_sim_get_state(&status);

    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ERROR);
    CHECK_EQ(status.battery_percent, 80u);
    CHECK_EQ(status.watchdog_slips, 0u);
    return 0;
}

static int case_state_image_is_a_valid_dnb1(void)
{
    FILE *file;
    uint8_t magic[4];
    off_t size;

    CHECK(den_sim_save_state_image(NULL) == -1);
    CHECK_EQ(den_sim_save_state_image(TEST_STATE_PATH), 0);

    file = fopen(TEST_STATE_PATH, "rb");
    CHECK(file != NULL);
    CHECK_EQ(fread(magic, 1u, sizeof magic, file), sizeof magic);
    CHECK_EQ(memcmp(magic, "DNB1", 4u), 0);
    CHECK_EQ(fseeko(file, 0, SEEK_END), 0);
    size = ftello(file);
    CHECK_EQ((uint64_t)size, (uint64_t)DEN_STATE_PARTITION_BYTES);
    CHECK_EQ(fclose(file), 0);

    CHECK_EQ(remove(TEST_STATE_PATH), 0);
    return 0;
}

static int case_stop_cleans_up_and_restarts(void)
{
    den_sim_status status;
    uint32_t hash;

    den_sim_stop();
    den_sim_get_state(&status);
    CHECK_EQ(status.booted, 0u);
    CHECK_EQ(status.screen, 0u);
    CHECK_EQ(status.playing, 0u);

    hash = den_sim_copy_rgba(s_rgba, (uint32_t)sizeof s_rgba);
    CHECK_EQ(hash, 0u);

    /* And the same process can boot the library again with no stale state. */
    CHECK_EQ(den_sim_start(), 0);
    den_sim_get_state(&status);
    CHECK_EQ(status.booted, 1u);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ROOT);
    den_sim_stop();
    return 0;
}

static int case_load_volume_clears_stale_demo_playback(void)
{
    den_sim_status status;
    struct index_fixture fx;
    FILE *file;

    den_sim_stop();
    CHECK_EQ(den_sim_start(), 0);

    /* Navigate Root -> Albums -> Album Info -> track 2 -> Now Playing. */
    den_sim_button(DEN_SIM_BTN_CENTRE, 1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 0);
    den_sim_button(DEN_SIM_BTN_CENTRE, 1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 0);
    den_sim_wheel_turn(1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 1);
    den_sim_button(DEN_SIM_BTN_CENTRE, 0);
    den_sim_advance_us(200000u);

    den_sim_get_state(&status);
    CHECK_EQ(status.playing, 1u);
    CHECK(status.title[0] != '\0');
    CHECK(status.pcm_buffered_frames > 0u);

    if (index_fixture_build(&fx, 10u, 0u, 0u) != 0)
        return 1;
    (void)remove(TEST_VOL_INDEX);
    (void)rmdir(TEST_VOL_DIR);
    CHECK_EQ(mkdir(TEST_VOL_DIR, 0700), 0);
    file = fopen(TEST_VOL_INDEX, "wb");
    CHECK(file != NULL);
    CHECK_EQ(fwrite(fx.bytes, 1u, fx.size, file), fx.size);
    CHECK_EQ(fclose(file), 0);

    CHECK_EQ(den_sim_load_volume(TEST_VOL_DIR), 0);
    den_sim_get_state(&status);
    CHECK_EQ(status.playing, 0u);
    CHECK_EQ(status.title[0], '\0');
    CHECK_EQ(status.artist[0], '\0');
    CHECK_EQ(status.album[0], '\0');
    CHECK_EQ(status.format[0], '\0');
    CHECK_EQ(status.pcm_buffered_frames, 0u);
    CHECK_EQ(status.elapsed_ms, 0u);
    CHECK_EQ(status.duration_ms, 0u);
    CHECK_EQ(status.screen, (uint32_t)DEN_UI_SCREEN_ROOT);

    /* Pressing Play on the fresh volume does not resurrect the demo track. */
    den_sim_button(DEN_SIM_BTN_PLAY, 1);
    den_sim_button(DEN_SIM_BTN_PLAY, 0);
    den_sim_advance_us(100000u);
    den_sim_get_state(&status);
    CHECK_EQ(status.playing, 0u);
    CHECK_EQ(status.pcm_buffered_frames, 0u);

    den_sim_stop();
    index_fixture_free(&fx);
    CHECK_EQ(remove(TEST_VOL_INDEX), 0);
    CHECK_EQ(rmdir(TEST_VOL_DIR), 0);
    return 0;
}

static int case_motion_under_audio_backpressure(void)
{
    den_sim_status before,after;
    den_sim_stop();
    CHECK_EQ(den_sim_start(),0);
    den_sim_set_audio_pacing(1);
    sim_tap(DEN_SIM_BTN_CENTRE);
    sim_tap(DEN_SIM_BTN_CENTRE);
    sim_tap(DEN_SIM_BTN_CENTRE);
    den_sim_advance_us(600000);
    den_sim_get_state(&before);
    CHECK(before.playing);
    CHECK(before.pcm_buffered_frames>0u);
    den_sim_show_screen(DEN_UI_SCREEN_ROOT);
    den_sim_advance_us(300000);
    den_sim_wheel_turn(3);
    uint32_t last=den_sim_copy_rgba(s_rgba,sizeof s_rgba);
    unsigned changes=0;
    for (unsigned i=0;i<15;i++)
    {
        den_sim_advance_us(16667);
        uint32_t hash=den_sim_copy_rgba(s_rgba,sizeof s_rgba);
        if (last!=hash) ++changes;
        last=hash;
    }
    den_sim_get_state(&after);
    CHECK(changes>=10u);
    CHECK_EQ(before.pcm_buffered_frames,after.pcm_buffered_frames);
    den_sim_stop();
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "motion continues with a full audio buffer", case_motion_under_audio_backpressure },
        { "the status struct is the ABI Swift asserts", case_status_size },
        { "start boots the firmware onto the Root", case_start_boots_the_root },
        { "wheel and Centre reach Now Playing with real PCM",
          case_wheel_and_centre_play_real_pcm },
        { "needle drop preserves playback", case_needle_drop },
        { "battery and the error screen update telemetry",
          case_battery_and_error_update_telemetry },
        { "the state image is a valid DNB1 partition",
          case_state_image_is_a_valid_dnb1 },
        { "stop cleans up and the library restarts",
          case_stop_cleans_up_and_restarts },
        { "load volume clears stale demo playback and Now Playing state",
          case_load_volume_clears_stale_demo_playback }
    };

    return den_test_run("host_sim", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
