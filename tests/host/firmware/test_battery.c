/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_battery.c — §3.6's charging screen, fed by §12.6's PMU reading.
 *
 * The reading itself is the HAL lane's (den_test_battery.c drives the ADC and
 * the discharge curve). What this case owns is the program's half: the text a
 * person reads, the bar's 0..255, the cable's rule that the screen may appear
 * on the Root and leave it when the cable does, and the fact that a screen a
 * person opened is not taken. The framebuffer is the real one, bound to a local
 * pixel array, so "the screen was redrawn" is the framebuffer's own count and
 * not a flag this module keeps.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_app.h"
#include "den_ui_router.h"
#include "den_test.h"

static den_app app;
static den_fb fb;
static den_rgb565 pixels[DEN_FB_PIXELS];

static void fresh(void)
{
    memset(&app, 0, sizeof app);
    den_fb_bind(&fb, pixels, NULL);
    den_ui_frame_bind(&app.ui_frame, &fb);
    den_ui_router_init(&app.ui_router);
    app.booted = 1u;
}

static den_battery_status reading(uint8_t percent, uint8_t charging,
                                  uint8_t full, uint8_t usb_present)
{
    den_battery_status batt;

    batt.millivolts = 4000u;
    batt.percent = percent;
    batt.charging = charging;
    batt.full = full;
    batt.usb_present = usb_present;
    return batt;
}

static int case_text_and_level(void)
{
    den_battery_status batt;

    fresh();
    batt = reading(84u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);

    /* "84%" is three characters and the terminator, and the bar is the
     * (percent * 653 + 128) >> 8 mapping the whole ladder is built on. */
    CHECK_STR(app.ui_router.charging.percent_text, "84%");
    CHECK_EQ(app.ui_router.charging.percent_255, 214u);
    CHECK_STR(app.ui_router.charging.status_text, "On battery");
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);

    /* Both ends of the ladder, and a reading that is out of range is clamped
     * rather than wrapped. */
    batt = reading(100u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_STR(app.ui_router.charging.percent_text, "100%");
    CHECK_EQ(app.ui_router.charging.percent_255, 255u);

    batt = reading(0u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_STR(app.ui_router.charging.percent_text, "0%");
    CHECK_EQ(app.ui_router.charging.percent_255, 0u);

    batt = reading(200u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.charging.percent_255, 255u);
    return 0;
}

static int case_the_cable_owns_the_root(void)
{
    den_battery_status batt;
    uint32_t marks;

    fresh();
    batt = reading(84u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);

    /* A cable that charges, on the Root: the screen appears and remembers that
     * the program put it there. */
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(app.battery_charging_auto, 1u);
    CHECK_STR(app.ui_router.charging.status_text, "Charging");
    CHECK(app.ui_frame.fills != 0u);
    CHECK_EQ(app.ui_dirty, 1u);

    /* The same reading again is no change, so nothing is drawn a second time. */
    marks = fb.stat.dirty_marks;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(fb.stat.dirty_marks, marks);

    /* A different level is a change and marks rows. */
    batt = reading(80u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK(fb.stat.dirty_marks > marks);

    /* Unplugged: the program leaves the screen it entered. */
    batt = reading(80u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.battery_charging_auto, 0u);
    return 0;
}

static int case_full_is_a_cable_too(void)
{
    den_battery_status batt;

    fresh();
    /* A full battery with the adapter still on it: charging is over and the
     * cable is still the screen's, because the person can see it is plugged
     * in. */
    batt = reading(100u, 0u, 1u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(app.battery_charging_auto, 1u);
    CHECK_STR(app.ui_router.charging.status_text, "Fully charged");

    batt = reading(100u, 0u, 1u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    return 0;
}

static int case_a_person_s_screen_is_not_taken(void)
{
    den_battery_status batt;

    fresh();
    /* A screen the person opened. The cable is not a reason to replace it. */
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_ALBUMS), DEN_OK);
    batt = reading(84u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ALBUMS);
    CHECK_EQ(app.battery_charging_auto, 0u);

    /* The Sync screen owns the cable: `usb_data_active` keeps Charging out of
     * the way of the bridge's own screen. */
    fresh();
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(den_app_update_battery(&app, &batt, 1u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SYNC);
    CHECK_EQ(app.battery_charging_auto, 0u);
    return 0;
}

static int case_now_playing_is_mirrored(void)
{
    den_battery_status batt;
    uint32_t marks;

    fresh();
    app.ui_router.now_playing.title = "A Track";
    app.ui_router.now_playing.artist = "An Artist";
    app.ui_router.now_playing.playing = 1u;
    batt = reading(50u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);

    CHECK_STR(app.ui_router.charging.track_title, "A Track");
    CHECK_STR(app.ui_router.charging.track_artist, "An Artist");
    CHECK_STR(app.ui_router.charging.playback_state, "Playing");

    /* Toggling playing/paused alone must trigger a redraw of the Charging
     * bottom bar even when track text and battery level stay identical. */
    marks = fb.stat.dirty_marks;
    app.ui_router.now_playing.playing = 0u;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_STR(app.ui_router.charging.playback_state, "Paused");
    CHECK(fb.stat.dirty_marks > marks);

    marks = fb.stat.dirty_marks;
    app.ui_router.now_playing.title = "Another";
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_STR(app.ui_router.charging.track_title, "Another");
    CHECK(fb.stat.dirty_marks > marks);
    return 0;
}

static int case_refusals(void)
{
    den_battery_status batt = reading(50u, 0u, 0u, 0u);

    fresh();
    CHECK_EQ(den_app_update_battery(NULL, &batt, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_app_update_battery(&app, NULL, 0u), DEN_ERR_ARGUMENT);

    app.booted = 0u;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_ERR_STATE);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "the percentage is text and a bar", case_text_and_level },
        { "a charging cable owns the Root and leaves it", case_the_cable_owns_the_root },
        { "a full battery on the adapter is the cable too",
          case_full_is_a_cable_too },
        { "a screen the person opened is not taken",
          case_a_person_s_screen_is_not_taken },
        { "Now Playing is mirrored into the bar", case_now_playing_is_mirrored },
        { "null and pre-boot are refused", case_refusals }
    };

    return den_test_run("battery", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
