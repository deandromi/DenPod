/* test_spoken.c — host suite for podcasts (PC1, PE2) and audiobooks (AB1, BD2). */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_audiobook_detail.h"
#include "den_ui_audiobooks.h"
#include "den_ui_frame.h"
#include "den_ui_podcast_detail.h"
#include "den_ui_podcasts.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;
static den_rgb565 cover_68[68u * 68u];
static den_rgb565 cover_96[96u * 96u];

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

static int test_podcasts_grid_and_unplayed(void)
{
    static const den_ui_podcast_item items[7] = {
        { "99% Invisible", "4 new - Nov 28", cover_68, 0u, 1u },
        { "In Our Time", "2 new - Nov 26", NULL, 2u, 1u },
        { "Desert Island", "Played - Nov 22", NULL, 4u, 0u },
        { "Song Exploder", "1 new - Nov 20", NULL, 1u, 1u },
        { "The Rest Is", "3 new - Nov 19", NULL, 3u, 1u },
        { "Broken Record", "Played - Nov 14", NULL, 5u, 0u },
        { "Extra Show", "1 new - Nov 10", NULL, 0u, 1u }
    };
    den_ui_podcasts podcasts;
    uint32_t chosen = 0u;
    uint32_t i;

    for (i = 0u; i < (68u * 68u); i++)
    {
        cover_68[i] = 0x2468u;
    }

    setup_frame();
    den_ui_podcasts_init(&podcasts, items, 7u);
    podcasts.count_text = "7 shows";
    podcasts.room_state = DEN_UI_ROOM_PLAYING;
    CHECK_EQ(den_ui_podcasts_draw(&frame, &podcasts), DEN_OK);
    CHECK_EQ(pixel_at(20u, 50u), 0x2468u);
    /* Unplayed accent dot at (12 + 68 - 8, 42 + 4) = (72, 46). */
    CHECK_EQ(pixel_at(72u, 46u), palette.rgb[DEN_UI_ACCENT]);
    /* Selection ring at (10, 40). */
    CHECK_EQ(pixel_at(10u, 40u), palette.rgb[DEN_UI_ACCENT]);

    den_ui_podcasts_move(&podcasts, 6);
    CHECK_EQ(podcasts.first_row, 1u);
    CHECK_EQ(den_ui_podcasts_press_center(&podcasts, &chosen), 1u);
    CHECK_EQ(chosen, 6u);
    return 0;
}

static int test_podcast_detail_split_and_episodes(void)
{
    static const den_ui_podcast_episode eps[6] = {
        { "The Lost Subways", "Nov 28 - 27m left", 1u },
        { "Acoustic Mirrors", "Nov 21 - 38m", 1u },
        { "Paper Cities", "Nov 14 - 44m", 0u },
        { "Concrete & Rain", "Nov 07 - 36m", 0u },
        { "Night Ferries", "Oct 31 - 41m", 0u },
        { "Old Bridges", "Oct 24 - 40m", 0u }
    };
    den_ui_podcast_meta meta = {
        "99% Invisible", "Roman Mars", "4 unplayed", cover_96, 0u
    };
    den_ui_podcast_detail detail;
    uint32_t chosen = 0u;
    uint32_t i;

    for (i = 0u; i < (96u * 96u); i++)
    {
        cover_96[i] = 0x1357u;
    }

    setup_frame();
    den_ui_podcast_detail_init(&detail, &meta, eps, 6u);
    detail.count_text = "12 episodes";
    CHECK_EQ(den_ui_podcast_detail_draw(&frame, &detail), DEN_OK);
    CHECK_EQ(pixel_at(20u, 60u), 0x1357u);
    /* Vertical hairline at x = 120. */
    CHECK_EQ(pixel_at(120u, 100u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    /* Selected episode bar at x = 126, y = 48. */
    CHECK_EQ(pixel_at(126u, 48u), palette.rgb[DEN_UI_ACCENT]);

    den_ui_podcast_detail_move(&detail, 5);
    CHECK_EQ(detail.selected, 5u);
    CHECK_EQ(detail.first, 1u);
    CHECK_EQ(den_ui_podcast_detail_press_center(&detail, &chosen), 1u);
    CHECK_EQ(chosen, 5u);
    return 0;
}

static int test_audiobooks_grid_and_progress(void)
{
    static const den_ui_audiobook_item books[4] = {
        { "Dune", "Frank Herbert", NULL, 4u, 108u },
        { "Solaris", "Stanislaw Lem", NULL, 0u, 217u },
        { "Piranesi", "Susanna Clarke", NULL, 2u, 0u },
        { "Invisible Cities", "Italo Calvino", NULL, 1u, 255u }
    };
    den_ui_audiobooks ab;
    uint32_t chosen = 0u;

    setup_frame();
    den_ui_audiobooks_init(&ab, books, 4u);
    ab.count_text = "4 books";
    CHECK_EQ(den_ui_audiobooks_draw(&frame, &ab), DEN_OK);
    /* Progress bar at bottom of cover 0 (y = 40 + 68 - 2 = 106). */
    CHECK_EQ(pixel_at(12u, 106u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(79u, 106u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    den_ui_audiobooks_select(&ab, 3u);
    CHECK_EQ(den_ui_audiobooks_press_center(&ab, &chosen), 1u);
    CHECK_EQ(chosen, 3u);
    return 0;
}

static int test_audiobook_detail_split_and_chapters(void)
{
    static const den_ui_audiobook_chapter chs[6] = {
        { "05", "Arrakis", "48:10" },
        { "06", "The Gom Jabbar", "24:15 left" },
        { "07", "Caladan", "51:04" },
        { "08", "The Spacing Guild", "44:22" },
        { "09", "House Harkonnen", "39:18" },
        { "10", "Thopters", "42:00" }
    };
    den_ui_audiobook_meta meta = {
        "Dune", "Frank Herbert", "11h 18m left", NULL, 4u, 108u
    };
    den_ui_audiobook_detail detail;
    uint32_t chosen = 0u;

    setup_frame();
    den_ui_audiobook_detail_init(&detail, &meta, chs, 6u);
    detail.count_text = "Ch. 6 / 14";
    den_ui_audiobook_detail_select(&detail, 1u);
    CHECK_EQ(den_ui_audiobook_detail_draw(&frame, &detail), DEN_OK);
    /* Overall progress bar at (12, 200). */
    CHECK_EQ(pixel_at(12u, 200u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(107u, 200u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    /* Vertical split hairline at x = 120. */
    CHECK_EQ(pixel_at(120u, 100u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);
    /* Selected chapter 1 bar at x = 126, y = 42 + 37 + 5 = 84. */
    CHECK_EQ(pixel_at(126u, 84u), palette.rgb[DEN_UI_ACCENT]);

    den_ui_audiobook_detail_move(&detail, 4);
    CHECK_EQ(detail.selected, 5u);
    CHECK_EQ(detail.first, 1u);
    CHECK_EQ(den_ui_audiobook_detail_press_center(&detail, &chosen), 1u);
    CHECK_EQ(chosen, 5u);
    return 0;
}

static den_rgb565 ref_pixels[DEN_FB_PIXELS];

static void save_ref_pixels(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        ref_pixels[i] = pixels[i];
    }
}

static uint32_t frame_mismatches(void)
{
    uint32_t i;
    uint32_t mismatches = 0u;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        if (pixels[i] != ref_pixels[i])
        {
            mismatches++;
        }
    }
    return mismatches;
}

static int test_podcasts_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "99% Invisible", "In Our Time", "Desert Island", "Song Exploder"
    };
    den_ui_podcast_item window_items[32];
    den_ui_podcast_item plain_items[6];
    den_ui_podcasts windowed;
    den_ui_podcasts plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_items[i].title = titles[i & 3u];
        window_items[i].meta = "4 new - Nov 28";
        window_items[i].cover_68 = NULL;
        window_items[i].cover_kind = (uint8_t)(i & 3u);
        window_items[i].has_unplayed = (uint8_t)(i & 1u);
    }
    for (i = 0u; i < 6u; i++)
    {
        plain_items[i] = window_items[3u + i];
    }

    setup_frame();
    den_ui_podcasts_init(&windowed, window_items, 1000u);
    CHECK_EQ(windowed.items_base, 0u);
    CHECK_EQ(windowed.items_window, 0u);
    windowed.selected = 605u;
    windowed.first_row = 201u; /* visible 603..608, local 3..8 */
    windowed.items_base = 600u;
    windowed.items_window = 32u;
    windowed.count_text = "1000 shows";
    CHECK_EQ(den_ui_podcasts_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_podcasts_init(&plain, plain_items, 6u);
    plain.selected = 2u;
    plain.first_row = 0u;
    plain.count_text = "1000 shows";
    CHECK_EQ(den_ui_podcasts_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: cells skipped, no read. */
    setup_frame();
    windowed.items_base = 0u;
    windowed.items_window = 32u;
    CHECK_EQ(den_ui_podcasts_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(12u, 42u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_podcast_detail_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "The Lost Subways", "Acoustic Mirrors", "Paper Cities",
        "Concrete & Rain"
    };
    den_ui_podcast_episode window_eps[32];
    den_ui_podcast_episode plain_eps[5];
    den_ui_podcast_meta meta = {
        "99% Invisible", "Roman Mars", "4 unplayed", NULL, 0u
    };
    den_ui_podcast_detail windowed;
    den_ui_podcast_detail plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_eps[i].title = titles[i & 3u];
        window_eps[i].meta = "Nov 28 - 27m left";
        window_eps[i].unplayed = (uint8_t)(i & 1u);
    }
    for (i = 0u; i < 5u; i++)
    {
        plain_eps[i] = window_eps[4u + i];
    }

    setup_frame();
    den_ui_podcast_detail_init(&windowed, &meta, window_eps, 512u);
    CHECK_EQ(windowed.episodes_base, 0u);
    CHECK_EQ(windowed.episodes_window, 0u);
    windowed.selected = 506u;
    windowed.first = 504u;
    windowed.episodes_base = 500u;
    windowed.episodes_window = 32u;
    windowed.count_text = "12 episodes";
    CHECK_EQ(den_ui_podcast_detail_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_podcast_detail_init(&plain, &meta, plain_eps, 5u);
    plain.selected = 2u;
    plain.first = 0u;
    plain.count_text = "12 episodes";
    CHECK_EQ(den_ui_podcast_detail_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: rows skipped, no read. */
    setup_frame();
    windowed.episodes_base = 0u;
    windowed.episodes_window = 32u;
    CHECK_EQ(den_ui_podcast_detail_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(126u, 48u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_audiobooks_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "Dune", "Solaris", "Piranesi", "Invisible Cities"
    };
    den_ui_audiobook_item window_items[32];
    den_ui_audiobook_item plain_items[6];
    den_ui_audiobooks windowed;
    den_ui_audiobooks plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_items[i].title = titles[i & 3u];
        window_items[i].author = "Frank Herbert";
        window_items[i].cover_68 = NULL;
        window_items[i].cover_kind = (uint8_t)(i & 3u);
        window_items[i].progress_255 = (uint8_t)(128u + (i & 3u));
    }
    for (i = 0u; i < 6u; i++)
    {
        plain_items[i] = window_items[3u + i];
    }

    setup_frame();
    den_ui_audiobooks_init(&windowed, window_items, 1000u);
    CHECK_EQ(windowed.items_base, 0u);
    CHECK_EQ(windowed.items_window, 0u);
    windowed.selected = 605u;
    windowed.first_row = 201u; /* visible 603..608, local 3..8 */
    windowed.items_base = 600u;
    windowed.items_window = 32u;
    windowed.count_text = "1000 books";
    CHECK_EQ(den_ui_audiobooks_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_audiobooks_init(&plain, plain_items, 6u);
    plain.selected = 2u;
    plain.first_row = 0u;
    plain.count_text = "1000 books";
    CHECK_EQ(den_ui_audiobooks_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: cells skipped, no read. */
    setup_frame();
    windowed.items_base = 0u;
    windowed.items_window = 32u;
    CHECK_EQ(den_ui_audiobooks_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(12u, 42u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_audiobook_detail_sliding_window_matches_full(void)
{
    static const char *const titles[4] = {
        "Arrakis", "The Gom Jabbar", "Caladan", "The Spacing Guild"
    };
    den_ui_audiobook_chapter window_chs[32];
    den_ui_audiobook_chapter plain_chs[5];
    den_ui_audiobook_meta meta = {
        "Dune", "Frank Herbert", "11h 18m left", NULL, 4u, 108u
    };
    den_ui_audiobook_detail windowed;
    den_ui_audiobook_detail plain;
    uint32_t i;

    for (i = 0u; i < 32u; i++)
    {
        window_chs[i].number = "06";
        window_chs[i].title = titles[i & 3u];
        window_chs[i].meta = "24:15 left";
    }
    for (i = 0u; i < 5u; i++)
    {
        plain_chs[i] = window_chs[4u + i];
    }

    setup_frame();
    den_ui_audiobook_detail_init(&windowed, &meta, window_chs, 512u);
    CHECK_EQ(windowed.chapters_base, 0u);
    CHECK_EQ(windowed.chapters_window, 0u);
    windowed.selected = 506u;
    windowed.first = 504u;
    windowed.chapters_base = 500u;
    windowed.chapters_window = 32u;
    windowed.count_text = "Ch. 6 / 14";
    CHECK_EQ(den_ui_audiobook_detail_draw(&frame, &windowed), DEN_OK);
    save_ref_pixels();

    setup_frame();
    den_ui_audiobook_detail_init(&plain, &meta, plain_chs, 5u);
    plain.selected = 2u;
    plain.first = 0u;
    plain.count_text = "Ch. 6 / 14";
    CHECK_EQ(den_ui_audiobook_detail_draw(&frame, &plain), DEN_OK);
    CHECK_EQ(frame_mismatches(), 0u);

    /* Visible page entirely past the window: rows skipped, no read. */
    setup_frame();
    windowed.chapters_base = 0u;
    windowed.chapters_window = 32u;
    CHECK_EQ(den_ui_audiobook_detail_draw(&frame, &windowed), DEN_OK);
    CHECK_EQ(pixel_at(126u, 48u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static const struct den_test_case cases[] = {
    { "podcasts_grid_and_unplayed", test_podcasts_grid_and_unplayed },
    { "podcast_detail_split_and_episodes",
      test_podcast_detail_split_and_episodes },
    { "audiobooks_grid_and_progress", test_audiobooks_grid_and_progress },
    { "audiobook_detail_split_and_chapters",
      test_audiobook_detail_split_and_chapters },
    { "podcasts_sliding_window_matches_full",
      test_podcasts_sliding_window_matches_full },
    { "podcast_detail_sliding_window_matches_full",
      test_podcast_detail_sliding_window_matches_full },
    { "audiobooks_sliding_window_matches_full",
      test_audiobooks_sliding_window_matches_full },
    { "audiobook_detail_sliding_window_matches_full",
      test_audiobook_detail_sliding_window_matches_full }
};

int main(void)
{
    return den_test_run("spoken", cases, sizeof(cases) / sizeof(cases[0]));
}
