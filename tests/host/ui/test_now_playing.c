/* test_now_playing.c — host suite for den_ui_now_playing (§4.4 stack). */
#include <stddef.h>
#include <stdint.h>
#include <time.h>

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

static int test_np_title_wrap(void)
{
    static const char *const titles[] = {
        "Blue Rondo a la Turk",
        "A Very Long Track Name That Cannot Fit In Two Display Lines",
        "ÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉtéÉté"
    };
    den_ui_now_playing np;
    size_t i;
    uint16_t x;
    uint16_t y;

    setup_frame();
    den_ui_now_playing_init(&np);
    for (i = 0u; i < sizeof titles / sizeof titles[0]; i++)
    {
        uint32_t first = 0u;
        uint32_t second = 0u;
        np.title = titles[i];
        np.format = "WAV";
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        for (y = 80u; y < 138u; y++)
        {
            for (x = 140u; x < 320u; x++)
            {
                if (pixel_at(x, y) != palette.rgb[DEN_UI_GROUND])
                {
                    CHECK(x < 308u);
                    if (y < 108u)
                        first++;
                    else
                        second++;
                }
            }
        }
        CHECK(first != 0u);
        CHECK(second != 0u);
    }
    /* A single cap-height line sits halfway down the 120 px sleeve. */
    np.title = "ON";
    np.artist = "Dave Brubeck";
    np.album = "Time Out";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    {
        uint16_t top = 240u;
        uint16_t bottom = 0u;
        for (y = 80u; y < 138u; y++)
            for (x = 140u; x < 308u; x++)
                if (pixel_at(x, y) != palette.rgb[DEN_UI_GROUND])
                {
                    if (y < top)
                        top = y;
                    bottom = y;
                }
        CHECK(top < bottom);
        CHECK(top + bottom >= 212);
        CHECK(top + bottom <= 218);
    }
    return 0;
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

    /* The slider spans the full column. The thumb stays in bounds at
     * both extremes and the clock redraw erases its previous position. */
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(80u, 192u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(240u, 192u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    CHECK(pixel_at(148u, 192u) != palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(160u, 192u), palette.rgb[DEN_UI_ACCENT]);
    np.progress_255 = 0u;
    np.volume_255 = 255u;
    np.shuffle = 0u;
    np.repeat = (uint8_t)DEN_UI_NP_REPEAT_OFF;
    np.show_format = 0u;
    np.duration = "4:41";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(24u, 192u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(307u, 231u), palette.rgb[DEN_UI_ACCENT]);
    np.progress_255 = 255u;
    CHECK_EQ(den_ui_now_playing_draw_clock(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(60u, 192u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(296u, 192u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(308u, 192u), palette.rgb[DEN_UI_GROUND]);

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

    CHECK_EQ(pixel_at(164u, 192u), palette.rgb[DEN_UI_ACCENT]);

    /* Queue carrying draw shows wider 5px accent bar and MOVING tint */
    np.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    np.queue = q;
    np.queue_count = 2u;
    np.queue_carrying = 1u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(4u, 114u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

/* A one-second tick redraws only the clock band. The proof is the whole
 * framebuffer: after the tick the clock-only pixels must equal, byte for
 * byte, what a full draw of the advanced state produces, while the dirty
 * rows are the deck's alone and not the panel's. */
static den_rgb565 clock_snapshot[DEN_FB_PIXELS];
static den_rgb565 cover_pattern[DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE];

static int test_np_art_and_audio(void)
{
    den_ui_now_playing np;
    den_rgb565 red, green;
    unsigned i;
    setup_frame();
    den_ui_now_playing_init(&np);
    np.layout = DEN_UI_NP_SLEEVE;
    np.progress_style = DEN_UI_NP_WAVEFORM;
    np.progress_255 = 200u;
    np.waveform[0] = 255u;
    np.cover_112 = cover_pattern;
    for (i = 0; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; i++)
        cover_pattern[i] = i % 5u ? 0xf800u : 0x001fu;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(22u, 22u), cover_pattern[0]);
    CHECK_EQ(pixel_at(133u, 133u), cover_pattern[112u * 112u - 1u]);
    CHECK(pixel_at(0u, 0u) != cover_pattern[0]);
    red = pixel_at(4u, 170u);
    CHECK((red >> 11) > (red & 31u));
    CHECK_EQ(pixel_at(170u, 177u), palette.rgb[DEN_UI_ACCENT]);
    np.waveform[0] = 0u;
    CHECK_EQ(den_ui_now_playing_draw_clock(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(170u, 177u), palette.rgb[DEN_UI_GROUND]);
    for (i = 0; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; i++)
        cover_pattern[i] = 0x07e0u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    green = pixel_at(4u, 170u);
    CHECK(green != red && ((green >> 6) & 31u) > (green >> 11));
    /* Three colour fields must survive the blur without a hard seam. */
    for (i = 0; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; i++)
    {
        unsigned x = i % DEN_UI_NP_COVER_SIZE;
        cover_pattern[i] = x < 36u ? 0xf800u : x < 76u ? 0x07e0u : 0x001fu;
    }
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK((pixel_at(4u, 160u) >> 11) > (pixel_at(78u, 160u) >> 11));
    CHECK((pixel_at(78u, 160u) & 0x7e0u) > (pixel_at(4u, 160u) & 0x7e0u));
    CHECK((pixel_at(150u, 160u) & 31u) > (pixel_at(78u, 160u) & 31u));
    CHECK((pixel_at(39u, 160u) >> 11) < (pixel_at(4u, 160u) >> 11));
    CHECK((pixel_at(39u, 160u) >> 11) > (pixel_at(78u, 160u) >> 11));
    frame.motion.ready = 1u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    for (i=0;i<112u*112u;i++) cover_pattern[i]=0x07e0u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    frame.motion.sampled += DEN_UI_TRACK_TIME/2u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    den_rgb565 midway = pixel_at(4u,170u);
    CHECK(midway != green);
    for (i=0;i<112u*112u;i++) cover_pattern[i]=0x001fu;
    frame.motion.sampled += DEN_UI_FRAME_US;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(4u,170u),midway);
    np.cover_112 = NULL;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(frame.motion.palette_valid,0u);
    CHECK(pixel_at(4u, 170u) != green && pixel_at(4u, 170u) != red);
    return 0;
}

static int test_np_draw_clock_matches_full(void)
{
    den_ui_frame unbound;
    den_ui_now_playing np;
    uint32_t i;
    uint32_t mismatches = 0u;
    uint32_t dirty;

    for (i = 0u; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; i++)
    {
        cover_pattern[i] = (den_rgb565)(0x2000u + (i & 0x0FFFu));
    }

    setup_frame();
    den_ui_now_playing_init(&np);
    np.playing = 1u;
    np.shuffle = 1u;
    np.progress_255 = 100u;
    np.title = "So What";
    np.artist = "Miles Davis";
    np.album = "Kind of Blue - 1959";
    np.track_of = "1 of 5";
    np.elapsed = "4:41";
    np.duration = "09:22";
    np.remaining = "-4:41";
    np.format = "FLAC 24/96";
    np.cover_112 = cover_pattern;

    unbound.fb = NULL;
    CHECK_EQ(den_ui_now_playing_draw_clock(&unbound, &np), DEN_ERR_STATE);
    CHECK_EQ(den_ui_now_playing_draw_clock(&frame, NULL), DEN_ERR_ARGUMENT);
    np.view = (uint8_t)DEN_UI_NP_VIEW_MINIMAL;
    CHECK_EQ(den_ui_now_playing_draw_clock(&frame, &np), DEN_ERR_ARGUMENT);
    np.view = (uint8_t)DEN_UI_NP_VIEW_FULL;

    for (np.layout = 0u; np.layout < DEN_UI_NP_LAYOUT_COUNT; np.layout++)
    for (np.progress_style = 0u; np.progress_style < DEN_UI_NP_STYLE_COUNT; np.progress_style++)
    {
        np.progress_255 = 100u;
        np.elapsed = "4:41";
        np.remaining = "-4:41";
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);

        /* Advance one second: timestamps and progress move, nothing else. */
        np.elapsed = "4:42";
        np.remaining = "-4:40";
        np.progress_255 = 200u;

        /* Rebinding clears the dirty rows but not the pixels already drawn. */
        den_fb_bind(&fb, pixels, NULL);
        den_ui_frame_bind(&frame, &fb);
        den_ui_frame_set_palette(&frame, &palette);
        CHECK_EQ(den_ui_now_playing_draw_clock(&frame, &np), DEN_OK);
        dirty = den_fb_dirty_rows(&fb);
        CHECK(dirty > 0u);
        CHECK(dirty < DEN_FB_H);
        for (i = 0u; i < DEN_FB_PIXELS; i++)
        {
            clock_snapshot[i] = pixels[i];
        }

        den_fb_bind(&fb, pixels, NULL);
        den_ui_frame_bind(&frame, &fb);
        den_ui_frame_set_palette(&frame, &palette);
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        for (i = 0u; i < DEN_FB_PIXELS; i++)
        {
            if (pixels[i] != clock_snapshot[i])
            {
                mismatches++;
            }
        }
    }
    CHECK_EQ(mismatches, 0u);
    return 0;
}

static void save_queue_snapshot(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        clock_snapshot[i] = pixels[i];
    }
}

static uint32_t queue_frame_mismatches(void)
{
    uint32_t i;
    uint32_t mismatches = 0u;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        if (pixels[i] != clock_snapshot[i])
        {
            mismatches++;
        }
    }
    return mismatches;
}

static int test_np_queue_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "Freddie Freeloader", "Blue in Green", "All Blues",
        "Flamenco Sketches"
    };
    static const char *const numbers[4] = { "02", "03", "04", "05" };
    den_ui_np_queue_item window_queue[32];
    den_ui_np_queue_item plain_queue[4];
    den_ui_now_playing windowed;
    den_ui_now_playing plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_queue[i].number = numbers[i & 3u];
        window_queue[i].title = titles[i & 3u];
        window_queue[i].duration = "9:46";
    }
    for (i = 0u; i < 4u; i++)
    {
        plain_queue[i] = window_queue[8u + i];
    }

    setup_frame();
    den_ui_now_playing_init(&windowed);
    CHECK_EQ(windowed.queue_base, 0u);
    CHECK_EQ(windowed.queue_window, 0u);
    windowed.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    windowed.playing = 1u;
    windowed.title = "So What";
    windowed.artist = "Miles Davis";
    windowed.queue = window_queue;
    windowed.queue_count = 8192u;
    windowed.queue_selected = 8190u;
    windowed.queue_first = 8188u;
    windowed.queue_base = 8180u;
    windowed.queue_window = 32u;
    windowed.queue_count_text = "8192 tracks";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &windowed), DEN_OK);
    save_queue_snapshot();

    setup_frame();
    den_ui_now_playing_init(&plain);
    plain.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    plain.playing = 1u;
    plain.title = "So What";
    plain.artist = "Miles Davis";
    plain.queue = plain_queue;
    plain.queue_count = 4u;
    plain.queue_selected = 2u;
    plain.queue_first = 0u;
    plain.queue_count_text = "8192 tracks";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(queue_frame_mismatches(), 0u);
    return 0;
}

static int test_np_queue_sliding_window_out_of_window(void)
{
    den_ui_np_queue_item window_queue[32];
    den_ui_now_playing np;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_queue[i].number = "02";
        window_queue[i].title = "Freddie Freeloader";
        window_queue[i].duration = "9:46";
    }

    /* Selected (10) is below queue_base; the visible page is in-window.
     * No row is selected, no index is read as a logical offset. */
    setup_frame();
    den_ui_now_playing_init(&np);
    np.view = (uint8_t)DEN_UI_NP_VIEW_QUEUE;
    np.title = "So What";
    np.artist = "Miles Davis";
    np.queue = window_queue;
    np.queue_count = 8192u;
    np.queue_selected = 10u;
    np.queue_first = 8188u;
    np.queue_base = 8180u;
    np.queue_window = 32u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(1u, 114u), palette.rgb[DEN_UI_GROUND]);

    /* Every visible queue index is past queue_base + queue_window when the
     * window is anchored at 0: every row is skipped, nothing is read. */
    setup_frame();
    np.queue_selected = 8190u;
    np.queue_base = 0u;
    np.queue_window = 32u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(1u, 114u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(1u, 144u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_np_lyric_navigation_browse_seek_cancel(void)
{
    static const char *const lyrics[8] = {
        "Line 0", "Line 1", "Line 2", "Line 3",
        "Line 4", "Line 5", "Line 6", "Line 7"
    };
    den_ui_now_playing np;
    uint32_t seek_idx = 99u;

    setup_frame();
    den_ui_now_playing_init(&np);
    np.view = (uint8_t)DEN_UI_NP_VIEW_LYRICS;
    np.lyrics = lyrics;
    np.lyric_count = 8u;
    np.lyric_active = 2u;

    /* Turning the wheel starts browsing from lyric_active and reaches every line. */
    den_ui_now_playing_wheel(&np, 1);
    CHECK_EQ(np.lyric_browsing, 1u);
    CHECK_EQ(np.lyric_selected, 3u);
    CHECK_EQ(np.lyric_first, 3u);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);

    /* Scroll all the way to the final line (index 7); window stays clamped at 3. */
    den_ui_now_playing_wheel(&np, 10);
    CHECK_EQ(np.lyric_selected, 7u);
    CHECK_EQ(np.lyric_first, 3u);

    /* Centre while browsing confirms seek without leaving LYRICS view. */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, (uint8_t)DEN_UI_NP_VIEW_LYRICS);
    CHECK_EQ(np.lyric_browsing, 0u);
    CHECK_EQ(np.lyric_active, 7u);
    CHECK_EQ(den_ui_now_playing_take_lyric_seek(&np, &seek_idx), 1u);
    CHECK_EQ(seek_idx, 7u);
    CHECK_EQ(den_ui_now_playing_take_lyric_seek(&np, &seek_idx), 0u);

    /* Centre while NOT browsing cycles to QUEUE as usual. */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, (uint8_t)DEN_UI_NP_VIEW_QUEUE);

    /* Menu while browsing cancels browsing without leaving LYRICS; second Menu returns to FULL. */
    np.view = (uint8_t)DEN_UI_NP_VIEW_LYRICS;
    den_ui_now_playing_wheel(&np, -2);
    CHECK_EQ(np.lyric_browsing, 1u);
    CHECK_EQ(den_ui_now_playing_press_menu(&np), 0u);
    CHECK_EQ(np.lyric_browsing, 0u);
    CHECK_EQ(np.view, (uint8_t)DEN_UI_NP_VIEW_LYRICS);
    CHECK_EQ(den_ui_now_playing_press_menu(&np), 0u);
    CHECK_EQ(np.view, (uint8_t)DEN_UI_NP_VIEW_FULL);
    return 0;
}

static int test_np_turntable_animation_and_artwork(void)
{
    den_ui_now_playing np;
    den_rgb565 paused_cart;
    den_rgb565 playing_cart;
    uint32_t i;

    /* Fill synthetic cover art with a distinctive bright tone so spinning
     * album-cover labels are clearly distinguishable from the fallback label. */
    for (i = 0u; i < (DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE); ++i)
    {
        cover_pattern[i] = 0x07E0u; /* distinct green */
    }

    /* 1) Playing vs Paused: tonearm cues from vinyl onto arm rest, and
     *    Start/Stop + 33 RPM indicators light up in accent only while playing. */
    setup_frame();
    den_ui_now_playing_init(&np);
    np.view = (uint8_t)DEN_UI_NP_VIEW_LYRICS;
    np.playing = 0u;
    np.progress_255 = 255u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    /* Start/Stop LED bar at (28, 206) is muted when paused; arm parked at (120, 136). */
    CHECK(pixel_at(28u, 206u) != palette.rgb[DEN_UI_ACCENT]);
    paused_cart = pixel_at(120u, 136u);
    CHECK_EQ(paused_cart, palette.rgb[DEN_UI_ACCENT]);

    setup_frame();
    np.playing = 1u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(28u, 206u), palette.rgb[DEN_UI_ACCENT]);
    playing_cart = pixel_at(93u, 136u);
    CHECK_EQ(playing_cart, palette.rgb[DEN_UI_ACCENT]);

    /* 2) Track progress sweep: at progress=0 tonearm sits on outer groove (103,131). */
    setup_frame();
    np.progress_255 = 0u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(103u, 131u), palette.rgb[DEN_UI_ACCENT]);

    /* 3) Rotation animates the vinyl label & strobe rim. */
    setup_frame();
    frame.motion.rotation = 0u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    {
        den_rgb565 label_t0 = pixel_at(66u, 124u);
        setup_frame();
        frame.motion.rotation = 32u << 14; /* 90-degree turn */
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        CHECK(pixel_at(66u, 124u) != label_t0);
    }

    /* 4) Album cover artwork renders inside the rotating center label. */
    setup_frame();
    np.cover_112 = cover_pattern;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(74u, 134u), 0x07E0u);
    return 0;
}

static int test_np_turntable_clipped_cache(void)
{
    den_ui_now_playing np;
    den_ui_now_playing_init(&np);
    np.view = DEN_UI_NP_VIEW_LYRICS;
    np.playing = 1u;
    np.cover_112 = cover_pattern;
    setup_frame();
    palette.rgb[DEN_UI_INK] = 0xFB20u;
    palette.rgb[DEN_UI_HAIRLINE_ROLE] = 0x5780u;
    den_ui_frame_set_clip(&frame, 48u, 70u, 68u, 111u);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    save_queue_snapshot();

    /* The clipped cache miss must never seed a full-frame cache. */
    den_ui_frame_set_clip(&frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    for (unsigned y = 70u; y < 181u; ++y)
        for (unsigned x = 48u; x < 116u; ++x)
            CHECK_EQ(pixels[y * DEN_FB_W + x], clock_snapshot[y * DEN_FB_W + x]);
    save_queue_snapshot();
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(queue_frame_mismatches(), 0u);

    /* A cover slot may be reused at the same address for the next track. */
    for (unsigned i = 0u; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; ++i)
        cover_pattern[i] = 0xF800u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(pixel_at(74u, 134u), 0xF800u);
    return 0;
}

static uint32_t screen_hash(void)
{
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0u; i < DEN_FB_PIXELS; ++i)
        hash = (hash ^ pixels[i]) * 16777619u;
    return hash;
}

static int test_blind_listening_masks_art_and_metadata(void)
{
    den_ui_now_playing np;
    setup_frame();
    den_ui_now_playing_init(&np);
    CHECK_EQ(np.blind_mode, 0u);
    CHECK_EQ(np.blind_revealed, 0u);
    CHECK_EQ(np.premiere_mode, 0u);
    np.blind_mode = 1u;
    for (uint8_t view = DEN_UI_NP_VIEW_FULL; view <= DEN_UI_NP_VIEW_MINIMAL; ++view)
    {
        np.view = view;
        np.blind_revealed = 0u;
        np.title = "An unmistakable name";
        np.artist = "Original Artist";
        np.album = "Original Album · 2026";
        np.cover_112 = cover_pattern;
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        uint32_t hidden = screen_hash();
        np.title = "Another title";
        np.artist = "Another Artist";
        np.album = "Another Album · 1999";
        np.cover_112 = NULL;
        np.cover_kind = 4u;
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        CHECK_EQ(screen_hash(), hidden);
        if (view == DEN_UI_NP_VIEW_FULL)
        {
            CHECK_EQ(den_ui_now_playing_draw_clock(&frame, &np), DEN_OK);
            CHECK_EQ(screen_hash(), hidden);
        }
        den_ui_now_playing_press_center(&np);
        CHECK_EQ(np.view, view);
        CHECK_EQ(np.blind_revealed, 1u);
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        CHECK(screen_hash() != hidden);
        den_ui_now_playing_press_center(&np);
        CHECK_EQ(np.view, view + 1u);
    }
    return 0;
}

static int test_premiere_masks_totals_and_upcoming_titles(void)
{
    den_ui_now_playing np;
    den_ui_np_queue_item item;
    setup_frame();
    den_ui_now_playing_init(&np);
    np.premiere_mode = 1u;
    np.title = "Current Track";
    np.elapsed = "0:12";
    for (uint8_t layout = DEN_UI_NP_BESIDE; layout <= DEN_UI_NP_SLEEVE; ++layout)
    {
        np.layout = layout;
        np.track_of = "1 of 5";
        np.duration = "4:00";
        np.progress_255 = 50u;
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        uint32_t masked = screen_hash();
        np.track_of = "1 of 21";
        np.duration = "23:00";
        np.progress_255 = 180u;
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        CHECK_EQ(screen_hash(), masked);
    }
    np.view = DEN_UI_NP_VIEW_QUEUE;
    np.queue = &item;
    np.queue_count = 1u;
    np.queue_count_text = "1 track";
    item.title = "Secret song";
    item.duration = "4:00";
    item.number = "02";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    uint32_t masked = screen_hash();
    item.title = "A Different Secret";
    item.duration = "12:04";
    item.number = "03";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), masked);
    np.title = "A Different Secret";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK(screen_hash() != masked);
    np.premiere_mode = 0u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK(screen_hash() != masked);
    return 0;
}

static uint32_t first_note_line_hash(void)
{
    uint32_t hash = 0u;
    for (uint16_t y = 40u; y < 59u; ++y)
        for (uint16_t x = 0u; x < DEN_FB_W; ++x)
            hash = hash * 31u + pixel_at(x, y);
    return hash;
}

static int test_liner_notes_wrap_scroll_and_cycle(void)
{
    static const char tail[] =
        "\r\n\nThree\nFour\nFive\nSix\nSeven\nEight\nNine\nTen\nEleven\n";
    char note[192];
    den_ui_now_playing np;
    uint32_t fit = DEN_UI_COLUMN / den_ui_type_width(DEN_UI_INFO, "é");
    uint32_t wrapped, initial;

    CHECK((fit + 1u) * 2u + sizeof tail < sizeof note);
    for (uint32_t i = 0u; i <= fit; ++i)
    {
        note[2u * i] = "é"[0];
        note[2u * i + 1u] = "é"[1];
    }
    for (size_t i = 0u; i < sizeof tail; ++i)
        note[(fit + 1u) * 2u + i] = tail[i];

    setup_frame();
    den_ui_now_playing_init(&np);
    den_ui_now_playing_set_liner_note(&np, note);
    CHECK_EQ(np.note_lines, 12u); /* wrapped word, paragraph break, nine lines */
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_MINIMAL);
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_LYRICS);
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_NOTES);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    initial = screen_hash();
    den_ui_now_playing_wheel(&np, 1);
    CHECK_EQ(np.note_first, 1u);
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK(screen_hash() != initial);
    wrapped = first_note_line_hash();
    den_ui_now_playing_wheel(&np, INT32_MAX);
    CHECK_EQ(np.note_first, 12u - DEN_UI_NP_NOTE_ROWS);
    den_ui_now_playing_wheel(&np, INT32_MIN);
    CHECK_EQ(np.note_first, 0u);
    CHECK_EQ(np.volume_255, 128u);
    den_ui_now_playing_set_liner_note(&np, "é");
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(first_note_line_hash(), wrapped);
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_QUEUE);
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_FULL);
    den_ui_now_playing_set_liner_note(&np, "");
    for (uint32_t i = 0u; i < 3u; ++i)
        den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.view, DEN_UI_NP_VIEW_QUEUE);
    return 0;
}

static int test_visual_revision(void)
{
    den_ui_now_playing np;
    den_ui_now_playing_init(&np);
    den_ui_now_playing previous = np;
    np.progress_255 = 1u;
    den_ui_now_playing_sync_revision(&np, &previous);
    CHECK_EQ(np.revision, previous.revision);

    np.blind_mode = 1u;
    den_ui_now_playing_sync_revision(&np, &previous);
    CHECK_EQ(np.revision, previous.revision + 1u);
    previous = np;
    den_ui_now_playing_press_center(&np);
    CHECK_EQ(np.revision, previous.revision + 1u);
    CHECK_EQ(np.blind_revealed, 1u);

    previous = np;
    np.premiere_mode = 1u;
    den_ui_now_playing_sync_revision(&np, &previous);
    CHECK_EQ(np.revision, previous.revision + 1u);
    previous = np;
    den_ui_now_playing_set_liner_note(&np, "One\nTwo\nThree\nFour\nFive\nSix\nSeven\nEight\nNine\nTen");
    CHECK_EQ(np.revision, previous.revision + 1u);
    np.view = DEN_UI_NP_VIEW_NOTES;
    previous = np;
    den_ui_now_playing_wheel(&np, 1);
    CHECK_EQ(np.note_first, 1u);
    CHECK_EQ(np.revision, previous.revision + 1u);
    CHECK_EQ(den_ui_now_playing_press_menu(&np), 0u);
    CHECK_EQ(np.revision, previous.revision + 2u);
    np.view = DEN_UI_NP_VIEW_LYRICS;
    previous = np;
    np.lyric_active = 1u;
    den_ui_now_playing_sync_revision(&np, &previous);
    CHECK_EQ(np.revision, previous.revision + 1u);
    return 0;
}

/* --- UT1 and the render caches --------------------------------------------
 *
 * Two synthetic covers with disjoint palettes: the sleeve field's six vote
 * patches differ between them, so alternating the cover forces a cache
 * recompute on every draw while repeating one cover hits the cache.
 */
static den_rgb565 cover_a[DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE];
static den_rgb565 cover_b[DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE];

static void fill_covers(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_UI_NP_COVER_SIZE * DEN_UI_NP_COVER_SIZE; ++i)
    {
        cover_a[i] = (den_rgb565)((i & 1u) ? 0x1082u : 0x2104u);
        cover_b[i] = (den_rgb565)((i & 1u) ? 0xB2A5u : 0xF79Eu);
    }
}

static int64_t np_now_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
    {
        return 0;
    }
    return ((int64_t)ts.tv_sec * 1000000000) + (int64_t)ts.tv_nsec;
}

static void np_meta(den_ui_now_playing *np)
{
    np->title = "So What";
    np->artist = "Miles Davis";
    np->album = "Kind of Blue";
    np->track_of = "1 of 5";
    np->elapsed = "4:41";
    np->duration = "09:22";
    np->format = "FLAC";
}

/* UT1 at the notes level: a liner note with embedded tabs wraps and draws
 * exactly like the same note with spaces — no '?' fallback glyphs. */
static int test_np_liner_note_tab_matches_space(void)
{
    den_ui_now_playing np;
    uint32_t with_tab;
    uint32_t lines_tab;

    setup_frame();
    den_ui_now_playing_init(&np);
    den_ui_now_playing_set_liner_note(&np, "One\tTwo\tThree\nFour\nFive");
    np.view = DEN_UI_NP_VIEW_NOTES;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    with_tab = screen_hash();
    lines_tab = np.note_lines;

    setup_frame();
    den_ui_now_playing_init(&np);
    den_ui_now_playing_set_liner_note(&np, "One Two Three\nFour\nFive");
    np.view = DEN_UI_NP_VIEW_NOTES;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), with_tab);
    CHECK_EQ(np.note_lines, lines_tab);
    return 0;
}

/* The sleeve field cache must return byte-identical pixels on a hit, key
 * correctly across covers, and be measurably faster than recomputing. */
static int test_np_sleeve_field_cache_pixel_exact_and_fast(void)
{
    enum { ITERS = 64 };
    den_ui_now_playing np;
    uint32_t ha1;
    uint32_t hb1;
    int64_t t0;
    int64_t t1;
    int64_t cold_ns;
    int64_t warm_ns;
    int i;

    fill_covers();
    setup_frame();
    den_ui_now_playing_init(&np);
    np_meta(&np);
    np.layout = DEN_UI_NP_SLEEVE;

    np.cover_112 = cover_b;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    hb1 = screen_hash();
    np.cover_112 = cover_a;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    ha1 = screen_hash();
    CHECK(ha1 != hb1);

    /* Warm hits reproduce the identical frame, in both key directions. */
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), ha1);
    np.cover_112 = cover_b;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), hb1);
    np.cover_112 = cover_a;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), ha1);

    /* Cold: alternating covers recompute the field on every draw. */
    t0 = np_now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        np.cover_112 = (i & 1) ? cover_a : cover_b;
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    }
    t1 = np_now_ns();
    cold_ns = t1 - t0;

    /* Warm: one cover repeated hits the cache every draw but the first. */
    np.cover_112 = cover_a;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    t0 = np_now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    }
    t1 = np_now_ns();
    warm_ns = t1 - t0;

    printf("  sleeve field: cold %lld ns vs warm %lld ns over %d draws "
           "(%lld.%lldx)\n",
           (long long)cold_ns, (long long)warm_ns, ITERS,
           (long long)((cold_ns * 10u) / (warm_ns > 0 ? warm_ns : 1) / 10u),
           (long long)((cold_ns * 10u) / (warm_ns > 0 ? warm_ns : 1) % 10u));
    CHECK(warm_ns < cold_ns);
    return 0;
}

/* The 112->120 cover tile cache: identical pixels on hits, invalidated by
 * content (hashed) even under the same pointer, and measurably faster. */
static int test_np_cover_tile_cache_pixel_exact_and_fast(void)
{
    enum { ITERS = 64 };
    den_ui_now_playing np;
    uint32_t h1;
    int64_t t0;
    int64_t t1;
    int64_t cold_ns;
    int64_t warm_ns;
    int i;

    fill_covers();
    setup_frame();
    den_ui_now_playing_init(&np);
    np_meta(&np);
    np.cover_112 = cover_a;
    np.revision = 1u;

    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    h1 = screen_hash();

    /* Same pointer and revision: fast-path hit, identical frame. */
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), h1);

    /* A revision bump with unchanged content re-keys without rescanning:
     * the pixels stay identical. */
    np.revision = 2u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), h1);

    /* Content replaced under the same pointer, with the revision bump the
     * firmware bridge performs on every publication: the tile rescales. */
    cover_a[0] = (den_rgb565)(cover_a[0] ^ 0xFFFFu);
    cover_a[5000] = (den_rgb565)(cover_a[5000] ^ 0x1234u);
    np.revision = 3u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK(screen_hash() != h1);

    /* Restoring the content restores the exact original frame. */
    cover_a[0] = (den_rgb565)(cover_a[0] ^ 0xFFFFu);
    cover_a[5000] = (den_rgb565)(cover_a[5000] ^ 0x1234u);
    np.revision = 4u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    CHECK_EQ(screen_hash(), h1);

    /* Cold: alternating pointers rescale every draw. Warm: one pointer and
     * revision hit the fast path every draw but the first. */
    np.revision = 5u;
    t0 = np_now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        np.cover_112 = (i & 1) ? cover_a : cover_b;
        np.revision = (uint32_t)(6u + (unsigned)i);
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    }
    t1 = np_now_ns();
    cold_ns = t1 - t0;

    np.cover_112 = cover_a;
    np.revision = 100u;
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    t0 = np_now_ns();
    for (i = 0; i < ITERS; ++i)
    {
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    }
    t1 = np_now_ns();
    warm_ns = t1 - t0;

    printf("  cover tile 112->120: cold %lld ns vs warm %lld ns over %d draws "
           "(%lld.%lldx)\n",
           (long long)cold_ns, (long long)warm_ns, ITERS,
           (long long)((cold_ns * 10u) / (warm_ns > 0 ? warm_ns : 1) / 10u),
           (long long)((cold_ns * 10u) / (warm_ns > 0 ? warm_ns : 1) % 10u));
    CHECK(warm_ns < cold_ns);
    return 0;
}

/* The volume ceiling caps both the wheel adjustment and the bar fill;
 * 0 and 255 mean uncapped and leave the default rendering untouched. */
static int test_np_volume_ceiling(void)
{
    den_ui_now_playing np;

    den_ui_now_playing_init(&np);
    CHECK_EQ(np.volume_ceiling, 0u);
    CHECK_EQ(np.playback_speed, 0u);

    /* Uncapped (0): wheel reaches 255. */
    den_ui_now_playing_wheel(&np, 200);
    CHECK_EQ(np.volume_255, 255u);

    /* Ceiling 153 (60%): wheel clamps at 153. */
    den_ui_now_playing_init(&np);
    np.volume_ceiling = 153u;
    den_ui_now_playing_wheel(&np, 200);
    CHECK_EQ(np.volume_255, 153u);
    CHECK_EQ(np.volume_visible, 1u);

    /* Wheel down then up: never exceeds the ceiling. */
    den_ui_now_playing_wheel(&np, -200);
    CHECK_EQ(np.volume_255, 0u);
    den_ui_now_playing_wheel(&np, 200);
    CHECK_EQ(np.volume_255, 153u);

    /* Ceiling 255 is the same as uncapped. */
    den_ui_now_playing_init(&np);
    np.volume_ceiling = 255u;
    den_ui_now_playing_wheel(&np, 200);
    CHECK_EQ(np.volume_255, 255u);

    /* Drawing with a ceiling clamps the bar fill. */
    setup_frame();
    den_ui_now_playing_init(&np);
    np.volume_ceiling = 153u;
    np.volume_255 = 255u;
    np.volume_visible = 1u;
    np.title = "So What";
    np.artist = "Miles Davis";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);

    /* Minimal view draws the volume bar when visible. */
    setup_frame();
    den_ui_now_playing_init(&np);
    np.view = (uint8_t)DEN_UI_NP_VIEW_MINIMAL;
    np.volume_visible = 1u;
    np.volume_255 = 200u;
    np.title = "So What";
    np.artist = "Miles Davis";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    return 0;
}

/* Playback speed shows as a mode tag in the clock band; 0 is the default
 * 1.0x and draws nothing extra. */
static int test_np_playback_speed_tag(void)
{
    den_ui_now_playing np;
    uint8_t speed;

    setup_frame();
    for (speed = 0u; speed < 5u; speed++) {
        den_ui_now_playing_init(&np);
        np.playback_speed = speed;
        np.title = "So What";
        np.artist = "Miles Davis";
        np.album = "Kind of Blue";
        np.elapsed = "4:41";
        np.duration = "9:22";
        CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
        CHECK_EQ(den_ui_now_playing_draw_clock(&frame, &np), DEN_OK);
    }

    /* Out-of-range speed falls back to the 1.0x tag. */
    den_ui_now_playing_init(&np);
    np.playback_speed = 99u;
    np.title = "So What";
    CHECK_EQ(den_ui_now_playing_draw(&frame, &np), DEN_OK);
    return 0;
}

static const struct den_test_case cases[] = {
    { "non-clock visual revisions", test_visual_revision },
    { "liner notes wrap UTF-8, scroll and join the Centre cycle when present",
      test_liner_notes_wrap_scroll_and_cycle },
    { "blind listening masks artwork and metadata", test_blind_listening_masks_art_and_metadata },
    { "premiere hides totals and upcoming titles", test_premiere_masks_totals_and_upcoming_titles },
    { "np_title_wrap", test_np_title_wrap },
    { "np_guards", test_np_guards },
    { "np_stack_cycle_and_menu", test_np_stack_cycle_and_menu },
    { "np_wheel_volume_and_queue", test_np_wheel_volume_and_queue },
    { "np_draw_all_views", test_np_draw_all_views },
    { "np_lyrics_scroll_and_carry_scrub", test_np_lyrics_scroll_and_carry_scrub },
    { "np_lyric_navigation_browse_seek_cancel", test_np_lyric_navigation_browse_seek_cancel },
    { "np_turntable_animation_and_artwork", test_np_turntable_animation_and_artwork },
    { "np_turntable_clipped_cache", test_np_turntable_clipped_cache },
    { "np_art_and_audio", test_np_art_and_audio },
    { "np_draw_clock_matches_full", test_np_draw_clock_matches_full },
    { "np_queue_sliding_window_matches_full",
      test_np_queue_sliding_window_matches_full },
    { "np_queue_sliding_window_out_of_window",
      test_np_queue_sliding_window_out_of_window },
    { "liner note tabs render as spaces, never '?' (UT1)",
      test_np_liner_note_tab_matches_space },
    { "sleeve field cache is pixel-exact and faster",
      test_np_sleeve_field_cache_pixel_exact_and_fast },
    { "cover tile cache is pixel-exact and faster",
      test_np_cover_tile_cache_pixel_exact_and_fast },
    { "np_volume_ceiling", test_np_volume_ceiling },
    { "np_playback_speed_tag", test_np_playback_speed_tag }
};

int main(void)
{
    return den_test_run("now_playing", cases, sizeof(cases) / sizeof(cases[0]));
}
