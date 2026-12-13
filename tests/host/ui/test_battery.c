/* test_battery.c — host suite for den_ui_battery: outline, fill width,
 * the charging bolt's ground/ink contrast, clip and error behaviour, and
 * the shared header's right-meta shift when the icon is visible. */
#include <stdint.h>

#include "den_fb.h"
#include "den_test.h"
#include "den_ui_albums.h"
#include "den_ui_battery.h"
#include "den_ui_type.h"

static den_rgb565 pixels[DEN_FB_PIXELS];
static den_fb fb;
static den_ui_frame frame;
static den_ui_palette palette;

static void reset(void)
{
    uint32_t i;

    for (i = 0u; i < DEN_FB_PIXELS; i++)
    {
        pixels[i] = 0u;
    }
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&frame, &fb);
    den_ui_frame_palette(&palette);
    (void)den_ui_frame_clear(&frame, DEN_UI_GROUND);
}

static den_rgb565 pixel_at(uint16_t x, uint16_t y)
{
    return pixels[((uint32_t)y * DEN_FB_W) + x];
}

static int test_battery_constants_and_frame_defaults(void)
{
    reset();
    CHECK_EQ(DEN_UI_BATTERY_X, 255u);
    CHECK_EQ(DEN_UI_BATTERY_Y, 11u);
    CHECK_EQ(DEN_UI_BATTERY_W, 20u);
    CHECK_EQ(DEN_UI_BATTERY_H, 10u);
    CHECK_EQ(DEN_UI_BATTERY_META_RIGHT, 247u);
    CHECK_EQ(frame.battery_visible, 0u);
    CHECK_EQ(frame.battery_percent_255, 0u);
    CHECK_EQ(frame.battery_charging, 0u);
    return 0;
}

static int test_battery_outline_and_fill(void)
{
    /* 0%: outline and nub only, cavity stays ground. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 0u, 0u), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(270u, 20u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(255u, 15u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(274u, 15u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(275u, 14u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(276u, 17u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(256u, 15u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(273u, 15u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(257u, 13u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(272u, 18u), palette.rgb[DEN_UI_GROUND]);

    /* 50% (128/255): fill_w 8, so ink runs x=257..264 only. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 128u, 0u), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(257u, 13u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(264u, 15u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(265u, 15u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(272u, 18u), palette.rgb[DEN_UI_GROUND]);

    /* 100%: fill_w 16, the whole cavity is ink. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 255u, 0u), DEN_OK);
    CHECK_EQ(pixel_at(272u, 13u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(272u, 18u), palette.rgb[DEN_UI_INK]);

    /* Any non-zero level shows at least one fill pixel. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 1u, 0u), DEN_OK);
    CHECK_EQ(pixel_at(257u, 15u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(258u, 15u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int test_battery_charging_bolt(void)
{
    /* 100% charging: accent outline/fill, bolt knocked out in ground where
     * it lies over the fill, ink where it falls in the gap rows. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 255u, 1u), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(276u, 15u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(257u, 13u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(260u, 15u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(264u, 14u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(264u, 15u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(264u, 12u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(264u, 19u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(260u, 12u), palette.rgb[DEN_UI_GROUND]);

    /* 0% charging: no fill, so every bolt pixel is ink on the ground. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 0u, 1u), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_ACCENT]);
    CHECK_EQ(pixel_at(264u, 14u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(264u, 12u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(260u, 15u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(257u, 13u), palette.rgb[DEN_UI_GROUND]);

    /* 50% charging: fill_w 8 (x=257..264); the bolt pixel at x=264 is
     * ground over the fill, the one at x=265 is ink past its edge. */
    reset();
    CHECK_EQ(den_ui_battery_draw(&frame, 128u, 1u), DEN_OK);
    CHECK_EQ(pixel_at(264u, 14u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(265u, 14u), palette.rgb[DEN_UI_INK]);
    CHECK_EQ(pixel_at(266u, 13u), palette.rgb[DEN_UI_INK]);
    return 0;
}

static int test_battery_errors_and_clip(void)
{
    den_ui_frame unbound;
    den_fb empty_fb = {0};

    reset();
    CHECK_EQ(den_ui_battery_draw(NULL, 255u, 0u), DEN_ERR_ARGUMENT);

    den_ui_frame_bind(&unbound, &empty_fb);
    CHECK_EQ(den_ui_battery_draw(&unbound, 255u, 0u), DEN_ERR_STATE);

    /* A clip that excludes the icon entirely draws nothing, without error. */
    den_ui_frame_set_clip(&frame, 0u, 0u, 100u, (uint16_t)DEN_FB_H);
    CHECK_EQ(den_ui_battery_draw(&frame, 255u, 0u), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_GROUND]);

    /* A clip through the icon keeps only the part inside it. */
    reset();
    den_ui_frame_set_clip(&frame, 250u, 0u, 20u, (uint16_t)DEN_FB_H);
    CHECK_EQ(den_ui_battery_draw(&frame, 255u, 0u), DEN_OK);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(274u, 11u), palette.rgb[DEN_UI_GROUND]);
    CHECK_EQ(pixel_at(275u, 14u), palette.rgb[DEN_UI_GROUND]);
    return 0;
}

static int32_t leftmost_meta_ink(void)
{
    uint32_t x;
    uint32_t y;
    int32_t leftmost = -1;

    /* x < 255 keeps the battery outline and the room logo out of the
     * measurement; the header hairline is at y=32. */
    for (y = 0u; y < 32u; y++)
    {
        for (x = 0u; x < 255u; x++)
        {
            if (pixel_at((uint16_t)x, (uint16_t)y) ==
                    palette.rgb[DEN_UI_MUTED])
            {
                if ((leftmost < 0) || ((int32_t)x < leftmost))
                {
                    leftmost = (int32_t)x;
                }
            }
        }
    }
    return leftmost;
}

static int test_battery_header_meta_shift(void)
{
    const char *meta = "1234567890";
    int32_t without_icon;
    int32_t with_icon;

    /* Invisible: right edge is the usual 276 and no icon is drawn. */
    reset();
    den_ui_albums_draw_header(&frame, NULL, meta, DEN_UI_ROOM_QUIET);
    without_icon = leftmost_meta_ink();
    CHECK(without_icon > 0);
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_GROUND]);

    /* Visible: the same meta ends at 247 instead, 29 px further left,
     * and the icon itself appears beside the room logo. */
    reset();
    frame.battery_visible = 1u;
    frame.battery_percent_255 = 255u;
    frame.battery_charging = 0u;
    den_ui_albums_draw_header(&frame, NULL, meta, DEN_UI_ROOM_QUIET);
    with_icon = leftmost_meta_ink();
    CHECK(with_icon > 0);
    CHECK_EQ(without_icon - with_icon,
             (int32_t)(276u - DEN_UI_BATTERY_META_RIGHT));
    CHECK_EQ(pixel_at(255u, 11u), palette.rgb[DEN_UI_MUTED]);
    CHECK_EQ(pixel_at(260u, 15u), palette.rgb[DEN_UI_INK]);
    return 0;
}

static const struct den_test_case cases[] = {
    { "constants_and_frame_defaults",
      test_battery_constants_and_frame_defaults },
    { "outline_and_fill", test_battery_outline_and_fill },
    { "charging_bolt", test_battery_charging_bolt },
    { "errors_and_clip", test_battery_errors_and_clip },
    { "header_meta_shift", test_battery_header_meta_shift }
};

int main(void)
{
    return den_test_run("battery", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
