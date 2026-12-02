/* test_now_playing.c — host suite for den_ui_now_playing (§4.4 stack). */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_frame.h"
#include "den_ui_now_playing.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

static void setup_frame(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    (void)den_ui_frame_palette_accent(&palette, DEN_UI_ACCENT_TERRACOTTA);
    den_ui_frame_set_palette(&frame, &palette);
}

static den_rgb565 pixel_at(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + x];
}

static int test_np_guards(void)
{
    den_ui_frame unbound;
    den_ui_now_playing np;

    unbound.fb = NULL;
    den_ui_now_playing_init(&np);
    CHECK_EQ(den_ui_now_playing_draw(&unbound, &np), DEN_ERR_STATE);

    setup_frame();
    CHECK_EQ(den_ui_now_playing_draw(&frame, NULL), DEN_ERR_ARGUMENT);

    np.view = 99u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_ERR_ARGUMENT);
    return 0;
}

static int test_np_stack_cycle_and_menu(void)
{
    den_ui_now_playing np;

    den_ui_now_playing_init(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_FULL);

    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_MINIMAL);

    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_LYRICS);

    /* Menu in Lyrics steps back to FULL and stays in Now Playing (returns 0). */
    CHECK_EQ(den_ui_now_playing_press_menu(&np), 0u);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_FULL);

    /* Menu at FULL leaves Now Playing (returns 1). */
    CHECK_EQ(den_ui_now_playing_press_menu(&np), 1u);

    den_ui_now_playing_press_center(&np);
    den_ui_now_playing_press_center(&np);
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_QUEUE);

    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_FULL);
    return 0;
}

static int test_np_wheel_volume_and_queue(void)
{
    static const den_ui_np_queue_item q[6] = {
        { "02", "Freddie Freeloader", "9:46" },
        { "03", "Blue in Green", "5:37" },
        { "04", "All Blues", "11:33" },
        { "05", "Flamenco Sketches", "9:26" },
        { "06", "Nardis", "5:49" },
        { "07", "Milestones", "5:45" }
    };
    den_ui_now_playing np;

    den_ui_now_playing_init(&np);
    CHECK_EQ(np.volume_255, 128u);
    CHECK_EQ(np.volume_visible, 0u);

    den_ui_now_playing_wheel(&np, 200);
    CHECK_EQ(np.volume_255, 255u);
    CHECK_EQ(np.volume_visible, 1u);

    den_ui_now_playing_wheel(&np, -300);
    CHECK_EQ(np.volume_255, 0u);

    np.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    np.queue = q;
    np.queue_count = 6u;
    den_ui_now_playing_wheel(&np, 4);
    CHECK_EQ(np.queue_selected, 4u);
    CHECK_EQ(np.queue_first, 1u);

    den_ui_now_playing_wheel(&np, -10);
    CHECK_EQ(np.queue_selected, 0u);
    CHECK_EQ(np.queue_first, 0u);
    return 0;
}

static int test_np_draw_all_views(void)
{
    static const char *const lyrics[4] = {
        "Introductory bass motif",
        "Trumpet theme enters",
        "Muted brass response",
        "Modal chord shift"
    };
    static const den_ui_np_queue_item q[2] = {
        { "02", "Freddie Freeloader", "9:46" },
        { "03", "Blue in Green", "5:37" }
    };
    den_ui_now_playing np;

    setup_frame();
    den_ui_now_playing_init(&np);
    np.playing = 1u;
    np.shuffle = 1u;
    np.repeat = (uint8_t)DEN_UI_NP_REPEAT_ALL;
    np.progress_255 = 128u;
    np.volume_255 = 180u;
    np.volume_visible = 1u;
    np.title = "So What";
    np.artist = "Miles Davis";
    np.album = "Kind of Blue - 1959";
    np.track_of = "1 of 5";
    np.elapsed = "4:41";
    np.duration = "09:22";
    np.remaining = "-4:41";
    np.format = "FLAC 24/96";
    np.lyrics = lyrics;
    np.lyric_count = 4u;
    np.lyric_active = 1u;
    np.queue = q;
    np.queue_count = 2u;
    np.queue_count_text = "5 tracks";

    /* FULL (NP-B): progress bar inside warm transport deck at y=188 */
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(32u, 188u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(280u, 188u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    /* MINIMAL */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);

    /* LYRICS + turntable with tonearm: spindle hole shows plinth at (66, 134),
     * label accent at (74, 134), cartridge accent at (93, 136) */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK(pixel_at(66u, 134u) != palette.rgb[DEN_UI_INK]);
    CHECK(pixel_at(66u, 134u) != palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(74u, 134u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(93u, 136u), palette.rgb[DEN_UI_ACCENT]);

    /* QUEUE (Q1): 3px accent bar on Up Next row 0 at y=114 */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(1u, 114u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static int test_np_lyrics_scroll_and_carry_scrub(void)
{
    static const char *const lyrics[8] = {
        "Line 1", "Line 2", "Line 3", "Line 4",
        "Line 5", "Line 6", "Line 7", "Line 8"
    };
    static const den_ui_np_queue_item q[2] = {
        { "02", "Freddie Freeloader", "9:46" },
        { "03", "Blue in Green", "5:37" }
    };
    den_ui_now_playing np;

    setup_frame();
    den_ui_now_playing_init(&np);
    np.lyrics = lyrics;
    np.lyric_count = 8u;
    np.view = (uint8_t)DEN_UI_NP_VIEW_LYRICS;

    /* Wheel in LYRICS scrolls lyric_first without touching volume */
    den_ui_now_playing_wheel(&np, 2);
    CHECK_EQ(np.lyric_first, 2u);
    CHECK_EQ(np.volume_255, 128u);
    CHECK_EQ(np.volume_visible, 0u);
    den_ui_now_playing_wheel(&np, 20);
    CHECK_EQ(np.lyric_first, 3u);
    den_ui_now_playing_wheel(&np, -10);
    CHECK_EQ(np.lyric_first, 0u);

    /* Scrub draw */
    np.view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    np.scrub_active = 1u;
    np.progress_255 = 128u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);

    /* Queue carrying draw shows wider 5px accent bar and MOVING tint */
    np.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    np.queue = q;
    np.queue_count = 2u;
    np.queue_carrying = 1u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(4u, 114u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static const struct den_test_case cases[] = {
    { "np_guards", test_np_guards },
    { "np_stack_cycle_and_menu", test_np_stack_cycle_and_menu },
    { "np_wheel_volume_and_queue", test_np_wheel_volume_and_queue },
    { "np_draw_all_views", test_np_draw_all_views },
    { "np_lyrics_scroll_and_carry_scrub", test_np_lyrics_scroll_and_carry_scrub }
};

int main(void)
{
    return den_test_run("now_playing", cases, sizeof(cases) / sizeof(cases[0]));
}
