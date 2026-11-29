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
    /* Progress bar at bottom of cover 0 (y = 42 + 68 - 2 = 108). */
    CHECK_EQ(pixel_at(12u, 108u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(79u, 108u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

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

static const struct den_test_case cases[] = {
    { "podcasts_grid_and_unplayed", test_podcasts_grid_and_unplayed },
    { "podcast_detail_split_and_episodes",
      test_podcast_detail_split_and_episodes },
    { "audiobooks_grid_and_progress", test_audiobooks_grid_and_progress },
    { "audiobook_detail_split_and_chapters",
      test_audiobook_detail_split_and_chapters }
};

int main(void)
{
    return den_test_run("spoken", cases, sizeof(cases) / sizeof(cases[0]));
}
