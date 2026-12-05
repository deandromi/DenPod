/* SPDX-License-Identifier: GPL-2.0-or-later */
/* den_host_sim.h — the firmware as a host library a Swift UI can drive.
 *
 * The companion's live simulator screen (SwiftUI + AVAudioEngine) has no C in
 * it and no device in front of it. This header is the one contract between the
 * two: a fixed-size status struct a Swift `dlsym` caller can read without
 * guessing a C layout, a framebuffer copy in the panel's own pixels, and a PCM
 * pull the audio engine calls from its real-time callback.
 *
 * Nothing here decides a §5 visual or a §4 screen: the library composes the
 * firmware's own den_app, den_library_bridge and den_playback_bridge over the
 * fake HAL, exactly as the host suites do. §14.5's word for what a green run
 * proves is `tested`, never `run`.
 */
#ifndef DEN_HOST_SIM_H_INCLUDED
#define DEN_HOST_SIM_H_INCLUDED

#include <stdint.h>

#define DEN_SIM_WIDTH 320u
#define DEN_SIM_HEIGHT 240u
#define DEN_SIM_RGBA_BYTES (DEN_SIM_WIDTH * DEN_SIM_HEIGHT * 4u)

/* Matches DEN_WHEEL_RAW_* in shared/hal/den_wheel.h. The simulator's Swift
 * caller names buttons with these bits so a press is one model call. */
#define DEN_SIM_BTN_CENTRE 0x0004u
#define DEN_SIM_BTN_PLAY 0x0008u
#define DEN_SIM_BTN_MENU 0x0010u
#define DEN_SIM_BTN_HOLD 0x0020u
#define DEN_SIM_BTN_PREV 0x0040u
#define DEN_SIM_BTN_NEXT 0x0080u

/* Plain fixed-size C types only: the Swift side asserts
 * den_sim_status_size() == MemoryLayout<DenSimStatus>.size before it reads a
 * field, so an accidental `int` or enum width cannot make two layouts agree by
 * luck on one machine and disagree on the next. */
typedef struct den_sim_status
{
    uint32_t screen;
    uint32_t sample_rate_hz;
    uint32_t elapsed_ms;
    uint32_t duration_ms;
    uint32_t watchdog_slips;
    uint32_t scrobble_count;
    uint32_t pcm_buffered_frames;
    uint8_t booted;
    uint8_t backlight_on;
    uint8_t display_on;
    uint8_t playing;
    uint8_t muted;
    uint8_t volume_255;
    uint8_t battery_percent;
    uint8_t safe_mode;
    char title[64];
    char artist[64];
    char album[64];
    char format[64];
} den_sim_status;

#if defined(_WIN32)
#define DEN_SIM_API __declspec(dllexport)
#elif defined(__GNUC__)
#define DEN_SIM_API __attribute__((visibility("default")))
#else
#define DEN_SIM_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* The ABI check. `(uint32_t)sizeof(den_sim_status)`. */
DEN_SIM_API uint32_t den_sim_status_size(void);

/* Boot the firmware over the fake board and load the built-in demo library.
 * Idempotent while started. Returns 0, or -1 when the state partition or the
 * boot refused. */
DEN_SIM_API int den_sim_start(void);

/* Stop playback, release the state partition and forget the library. Safe to
 * call more than once. */
DEN_SIM_API void den_sim_stop(void);

/* Replace the demo library with a real volume rooted at `root_dir`:
 * `<root>/denpod-index`, the M3U files under `<root>/Playlists`, the covers
 * under `<root>/Covers`, `<root>/.denpod/settings.bin` and the tracks
 * themselves. A volume that cannot be opened restores the demo library and
 * returns -1. */
DEN_SIM_API int den_sim_load_volume(const char *root_dir);

/* Write the whole 64 MiB state partition to `path`. 0 on success, -1 on a
 * missing buffer or a short write. */
DEN_SIM_API int den_sim_save_state_image(const char *path);

/* 1: do not decode faster than the PCM ring can be drained by the caller.
 * 0: decode on every simulated slice (the parser/UI suites' mode). */
DEN_SIM_API void den_sim_set_audio_pacing(int enabled);

/* Advance the fake clock in 4 ms slices and poll the firmware. The SwiftUI
 * display timer calls this; the audio callback calls den_sim_pull_pcm, and the
 * library's mutex is what keeps the two from sharing a half-written state. */
DEN_SIM_API void den_sim_advance_us(uint64_t delta_us);

/* One detent per unit; the sign is the direction a thumb turned it. */
DEN_SIM_API void den_sim_wheel_turn(int32_t detents);

/* Press (`down` non-zero) or release one DEN_SIM_BTN_* contact. */
DEN_SIM_API void den_sim_button(uint32_t mask, int32_t down);

/* Feed §10.8's PMU reading through the program's own charging path. */
DEN_SIM_API void den_sim_set_battery(uint8_t percent, uint8_t usb_present,
                                     uint8_t charging);

/* Push one den_ui_screen (see den_ui_router.h) from outside the wheel. */
DEN_SIM_API void den_sim_show_screen(uint32_t screen_id);

/* Copy the panel's current 320x240 RGB565 GRAM as RGBA8888. Returns a hash the
 * caller compares with the previous call; the backlight and display bits are
 * folded in, so a dark screen that changed only because the light went out is
 * still a changed frame. */
DEN_SIM_API uint32_t den_sim_copy_rgba(uint8_t *rgba_out,
                                       uint32_t capacity_bytes);

/* Pull up to `max_frames` interleaved stereo pairs from the library's capture
 * ring. The sample rate, the codec's mute and the knob are written beside the
 * samples because they belong to the same instant. Returns the pairs copied. */
DEN_SIM_API uint32_t den_sim_pull_pcm(int16_t *interleaved_out,
                                      uint32_t max_frames,
                                      uint32_t *out_sample_rate,
                                      uint8_t *out_volume_255,
                                      uint8_t *out_muted);

/* Fill the fixed status struct. Safe after stop (all zeroes). */
DEN_SIM_API void den_sim_get_state(den_sim_status *out);

#ifdef __cplusplus
}
#endif

#endif /* DEN_HOST_SIM_H_INCLUDED */
