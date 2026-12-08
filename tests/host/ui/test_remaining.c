/* test_remaining.c — host suite for recent (RA2), settings (ST1),
 * equalizer (EQ1), charging (CH1), sync (SY1), and error (ER1). */
#include <stddef.h>
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_charging.h"
#include "den_ui_equalizer.h"
#include "den_ui_error.h"
#include "den_ui_frame.h"
#include "den_ui_recent.h"
#include "den_ui_settings.h"
#include "den_ui_sync.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;
static den_rgb565 cover_20[20u * 20u];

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

static int test_recent_list_and_scroll(void)
{
    static const den_ui_recent_item items[7] = {
        { "Blue Train", "John Coltrane - Today", cover_20, 0u },
        { "Vespertine", "Bjork - Nov 27", NULL, 3u },
        { "Moon Safari", "Air - Nov 25", NULL, 2u },
        { "Aja", "Steely Dan - Nov 22", NULL, 4u },
        { "Dummy", "Portishead - Nov 18", NULL, 1u },
        { "Selected 85", "Aphex Twin - Nov 12", NULL, 5u },
        { "Kind of Blue", "Miles Davis - Nov 10", NULL, 0u }
    };
    den_ui_recent recent;
    uint32_t chosen = 0u;
    uint32_t i;

    for (i = 0u; i < (20u * 20u); i++)
    {
        cover_20[i] = 0x3344u;
    }

    setup_frame();
    den_ui_recent_init(&recent, items, 7u);
    recent.count_text = "7 albums";
    CHECK_EQ(den_ui_recent_draw(&frame, &recent), DEN_OK);
    CHECK_EQ(pixel_at(14u, 48u), 0x3344u);
    CHECK_EQ(pixel_at(1u, 48u), palette.rgb[DEN_UI_ACCENT]);

    den_ui_recent_move(&recent, 6);
    CHECK_EQ(recent.first, 1u);
    CHECK_EQ(den_ui_recent_press_center(&recent, &chosen), 1u);
    CHECK_EQ(chosen, 6u);
    return 0;
}

static int test_settings_seven_rows(void)
{
    den_ui_accent accent = DEN_UI_ACCENT_TERRACOTTA;
    den_ui_setting_row rows[8] = {
        { "Album view", "Covers", 0u },
        { "Format & bitrate", "On", 0u },
        { "Equalizer", "Warm", 0u },
        { "Smart shuffling", "On", 0u },
        { "Backlight timeout", "15 s", 0u },
        { "Volume limit", "Off", 0u },
        { "About", "DenPod 0.1.0 GPL-2.0-or-later", 0u },
        { "Accent colour", "Terracotta", 1u }
    };
    den_ui_settings settings;
    uint32_t chosen = 0u;

    setup_frame();
    den_ui_settings_init(&settings, rows, 8u);
    settings.count_text = "8 items";
    den_ui_settings_select(&settings, 2u);
    CHECK_EQ(den_ui_settings_draw(&frame, &settings), DEN_OK);
    /* Row 2 at y = 40 + 2*28 = 96 -> accent bar at (1, 100). */
    CHECK_EQ(pixel_at(1u, 100u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(den_ui_settings_press_center(&settings, &chosen), 1u);
    CHECK_EQ(chosen, 2u);

    /* Scroll to row 7 (Accent colour) and cycle to Indigo. */
    den_ui_settings_select(&settings, 7u);
    CHECK_EQ(settings.first, 1u);
    den_ui_settings_cycle_accent(&accent, -1);
    CHECK_EQ(accent, DEN_UI_ACCENT_INDIGO);
    rows[7].value = den_ui_settings_accent_name(accent);
    CHECK_EQ(den_ui_frame_palette_accent(&palette, accent), DEN_OK);
    den_ui_frame_set_palette(&frame, &palette);
    CHECK_EQ(den_ui_settings_draw(&frame, &settings), DEN_OK);
    /* 10x10 swatch on bottom visible row (row 6 -> y = 40 + 6*28 = 208) at (300, 218). */
    CHECK_EQ(pixel_at(300u, 218u), palette.rgb[DEN_UI_ACCENT]);
    return 0;
}

static int test_equalizer_bands_and_clamp(void)
{
    den_ui_equalizer eq;

    setup_frame();
    den_ui_equalizer_init(&eq);
    eq.preset_name = "Warm";
    den_ui_equalizer_select_band(&eq, 1u);
    den_ui_equalizer_adjust(&eq, 20);
    CHECK_EQ(eq.levels_db[1], DEN_UI_EQ_MAX_DB);
    den_ui_equalizer_adjust(&eq, -30);
    CHECK_EQ(eq.levels_db[1], DEN_UI_EQ_MIN_DB);
    den_ui_equalizer_adjust(&eq, 12);
    CHECK_EQ(eq.levels_db[1], 0);
    den_ui_equalizer_next_band(&eq);
    CHECK_EQ(eq.selected_band, 2u);
    CHECK_EQ(den_ui_equalizer_draw(&frame, &eq), DEN_OK);
    return 0;
}

static int test_charging_sync_and_error(void)
{
    den_ui_charging ch;
    den_ui_sync sy;
    den_ui_error er;

    setup_frame();
    den_ui_charging_init(&ch);
    ch.percent_255 = 214u;
    ch.percent_text = "84%";
    ch.status_text = "Charging - 22 min to full";
    ch.track_title = "So What";
    ch.track_artist = "Miles Davis";
    ch.playback_state = "Playing";
    ch.room_state = DEN_UI_ROOM_PLAYING;
    CHECK_EQ(den_ui_charging_draw(&frame, &ch), DEN_OK);
    CHECK_EQ(pixel_at(108u, 154u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(211u, 154u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    setup_frame();
    den_ui_sync_init(&sy);
    sy.progress_255 = 158u;
    sy.meta_text = "142 / 230 tracks - 1.4 GB";
    CHECK_EQ(den_ui_sync_draw(&frame, &sy), DEN_OK);
    CHECK_EQ(pixel_at(56u, 166u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(263u, 166u), palette.rgb[DEN_UI_HAIRLINE_ROLE]);

    setup_frame();
    den_ui_error_init(&er);
    er.code_text = "E-04";
    er.title = "Disk read timeout";
    er.detail_text = "Code E-04 - ATA sector retry exceeded";
    er.music_safe = 1u;
    CHECK_EQ(den_ui_error_draw(&frame, &er), DEN_OK);
    return 0;
}

static int test_error_safe_mode_countdown(void)
{
    den_ui_error er;
    uint32_t countdown_ink = 0u;
    uint16_t x;
    uint8_t s;

    setup_frame();
    den_ui_error_init(&er);
    er.code_text = "E-09";
    er.title = "Index unavailable";
    er.detail_text = "Cannot open library";
    er.safe_mode_available = 1u;
    CHECK_EQ(den_ui_error_draw(&frame, &er), DEN_OK);

    for (s = 1u; s <= 10u; s++)
    {
        setup_frame();
        er.safe_mode_countdown = s;
        CHECK_EQ(den_ui_error_draw(&frame, &er), DEN_OK);
    }

    for (x = 80u; x < 240u; x++)
    {
        if (pixel_at(x, 195u) != palette.rgb[DEN_UI_GROUND])
        {
            countdown_ink++;
        }
    }
    CHECK(countdown_ink > 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "recent_list_and_scroll", test_recent_list_and_scroll },
    { "settings_seven_rows", test_settings_seven_rows },
    { "equalizer_bands_and_clamp", test_equalizer_bands_and_clamp },
    { "charging_sync_and_error", test_charging_sync_and_error },
    { "error_safe_mode_countdown", test_error_safe_mode_countdown }
};

int main(void)
{
    return den_test_run("remaining", cases, sizeof(cases) / sizeof(cases[0]));
}
