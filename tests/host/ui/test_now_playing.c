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
    static const den_ui_np_queue_item q[9] = {
        { "So What", "9:22" },
        { "Freddie Freeloader", "9:46" },
        { "Blue in Green", "5:37" },
        { "All Blues", "11:33" },
        { "Flamenco Sketches", "9:26" },
        { "Nardis", "5:49" },
        { "Milestones", "5:45" },
        { "Round Midnight", "5:57" },
        { "Stella by Starlight", "4:46" }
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
    np.queue_count = 9u;
    den_ui_now_playing_wheel(&np, 7);
    CHECK_EQ(np.queue_selected, 7u);
    CHECK_EQ(np.queue_first, 1u);

    den_ui_now_playing_wheel(&np, -10);
    CHECK_EQ(np.queue_selected, 0u);
    CHECK_EQ(np.queue_first, 0u);
    return 0;
}

static int test_np_draw_all_views(void)
{
    static const char *const lyrics[4] = {
        "First line of verse",
        "Second line active",
        "Third line below",
        "Fourth line"
    };
    static const den_ui_np_queue_item q[2] = {
        { "So What", "9:22" },
        { "Freddie Freeloader", "9:46" }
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
    np.album = "Kind of Blue";
    np.track_of = "1 of 5";
    np.elapsed = "4:41";
    np.remaining = "-4:41";
    np.format = "FLAC 24/96";
    np.lyrics = lyrics;
    np.lyric_count = 4u;
    np.lyric_active = 1u;
    np.queue = q;
    np.queue_count = 2u;
    np.queue_count_text = "2";

    /* FULL: progress bar half-filled in accent at (20, 184) */
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(20u, 184u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(280u, 184u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    /* MINIMAL */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);

    /* LYRICS + vinyl */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(68u, 128u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(76u, 128u), palette.rgb[DEN_UI_ACCENT]);

    /* QUEUE: 3px accent bar on row 0 */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(1u, 44u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static const struct den_test_case cases[] = {
    { "np_guards", test_np_guards },
    { "np_stack_cycle_and_menu", test_np_stack_cycle_and_menu },
    { "np_wheel_volume_and_queue", test_np_wheel_volume_and_queue },
    { "np_draw_all_views", test_np_draw_all_views }
};

int main(void)
{
    return den_test_run("now_playing", cases, sizeof(cases) / sizeof(cases[0]));
}
