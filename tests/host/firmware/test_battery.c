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
#include "den_fake_panel.h"
#include "den_fake_time.h"
#include "den_fake_wheel.h"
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
    /* The router draws on the caller's frame directly: its fills and
     * its installed palette pointer land on app.ui_frame. */
    CHECK(app.ui_frame.fills != 0u);
    CHECK(app.ui_frame.palette == &app.ui_router.palette);
    CHECK(fb.stat.dirty_marks != 0u);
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

static int case_dismiss_and_return_after_30s(void)
{
    den_battery_status batt;
    uint32_t i;

    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H,
                 0u);
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
    (void)den_time_init(den_fake_time_read);
    memset(&app, 0, sizeof app);
    fp_register_region(app.bringup.pixels,
                       (uint32_t)sizeof app.bringup.pixels);
    fp_register_region(app.bringup.lli, (uint32_t)sizeof app.bringup.lli);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), NULL, den_fake_wheel_read),
             DEN_OK);
    for (i = 0u; i < 16u; ++i)
    {
        den_err st = den_app_poll(&app);
        if (st == DEN_OK)
            break;
        CHECK_EQ(st, DEN_ERR_BUSY);
    }
    CHECK_EQ(app.booted, 1u);

    /* Plugged in: enters Charging. */
    batt = reading(70u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(app.charging_dismissed, 0u);

    /* Any button press (here Centre) dismisses Charging back to Root. */
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 1);
    den_fake_time_advance(1000u);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.charging_dismissed, 1u);
    den_fake_wheel_press(DEN_WHEEL_RAW_CENTRE, 0);
    den_fake_time_advance(1000u);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK_EQ(den_app_poll(&app), DEN_OK);

    /* Within 30 s of interaction, battery polls stay on Root. */
    den_fake_time_advance(15000000u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);

    /* After 30 s idle, battery poll re-enters Charging. */
    den_fake_time_advance(16000000u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(app.charging_dismissed, 0u);

    /* Unplugging clears auto-charging back to Root. */
    batt = reading(70u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    return 0;
}

/* den_app_force_charging: the program shows Charging itself (the USB
 * bridge's charger-idle entry), owns it, and clears any dismissal. */
static int case_force_charging_shows_and_owns(void)
{
    fresh();
    app.charging_dismissed = 1u;

    den_app_force_charging(&app);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(app.battery_charging_auto, 1u);
    CHECK_EQ(app.charging_dismissed, 0u);

    den_app_force_charging(NULL); /* a NULL app is a no-op, not a crash */
    return 0;
}

/* The exit rule is !(charging || (present && full)): a cable still on the
 * port but neither charging nor full no longer holds the screen. */
static int case_charging_exit_when_present_but_idle(void)
{
    den_battery_status batt;

    fresh();
    batt = reading(80u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);

    batt = reading(80u, 0u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.battery_charging_auto, 0u);
    return 0;
}

/* Menu on the Charging screen dismisses it and sets the dismissal flag,
 * so the next battery poll within the idle window does not snap back. */
static int case_menu_dismisses_charging(void)
{
    den_battery_status batt;
    uint32_t i;

    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H,
                 0u);
    fp_set_dma_polls(1u);
    den_fake_time_reset();
    den_fake_wheel_reset();
    (void)den_time_init(den_fake_time_read);
    memset(&app, 0, sizeof app);
    fp_register_region(app.bringup.pixels,
                       (uint32_t)sizeof app.bringup.pixels);
    fp_register_region(app.bringup.lli, (uint32_t)sizeof app.bringup.lli);
    CHECK_EQ(den_app_init(&app, den_board_6g_panel(), NULL, den_fake_wheel_read),
             DEN_OK);
    for (i = 0u; i < 16u; ++i)
    {
        den_err st = den_app_poll(&app);
        if (st == DEN_OK)
            break;
        CHECK_EQ(st, DEN_ERR_BUSY);
    }
    CHECK_EQ(app.booted, 1u);

    batt = reading(70u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);

    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 1);
    den_fake_time_advance(1000u);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.charging_dismissed, 1u);
    den_fake_wheel_press(DEN_WHEEL_RAW_MENU, 0);
    den_fake_time_advance(1000u);
    CHECK_EQ(den_app_poll(&app), DEN_OK);
    den_fake_time_advance(DEN_WHEEL_DEBOUNCE_US);
    CHECK_EQ(den_app_poll(&app), DEN_OK);

    /* No snap-back on the next reading inside the idle window. */
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    return 0;
}

static int case_in_place_track_text_change_repaints(void)
{
    den_battery_status batt = reading(55u, 1u, 0u, 1u);
    char title_buf[32];
    char artist_buf[32];
    uint32_t marks;

    fresh();
    memcpy(title_buf, "Track One", 10u);
    memcpy(artist_buf, "Artist A", 9u);
    app.ui_router.now_playing.title = title_buf;
    app.ui_router.now_playing.artist = artist_buf;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);

    /* Mutate strings in place (same pointers) — must still mark dirty. */
    marks = fb.stat.dirty_marks;
    memcpy(title_buf, "Track Two", 10u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK(fb.stat.dirty_marks > marks);

    marks = fb.stat.dirty_marks;
    memcpy(artist_buf, "Artist B", 9u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK(fb.stat.dirty_marks > marks);
    return 0;
}

/* The header icon is fed live from every PMU reading: percent maps onto
 * the bar's 0..255, charging/plugged follow the reading, and any change
 * — including the laptop-Sync transition (usb_data_active) on a reading
 * whose numbers did not move — redraws the active screen. */
static int case_header_icon_follows_every_reading(void)
{
    den_battery_status batt;
    uint32_t marks;

    fresh();
    batt = reading(84u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.battery_percent_255, 214u);
    CHECK_EQ(app.ui_router.battery_charging, 0u);
    CHECK_EQ(app.ui_router.battery_plugged, 0u);
    CHECK_EQ(app.battery_usb_present, 0u);

    /* Plugged (full still on the adapter) reads as plugged. */
    batt = reading(84u, 0u, 1u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 1u), DEN_OK);
    CHECK_EQ(app.ui_router.battery_plugged, 1u);
    CHECK_EQ(app.battery_usb_present, 1u);
    CHECK_EQ(app.battery_usb_data_active, 1u);

    /* Same numbers, Sync screen in front, usb_data_active drops: the
     * transition alone redraws the active screen. */
    CHECK_EQ(den_ui_router_show(&app.ui_router, DEN_UI_SCREEN_SYNC), DEN_OK);
    marks = fb.stat.dirty_marks;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK(fb.stat.dirty_marks > marks);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_SYNC);

    /* Identical reading again: no redraw. */
    marks = fb.stat.dirty_marks;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(fb.stat.dirty_marks, marks);

    /* Toggling the always-visible setting alone also redraws. */
    CHECK_EQ(den_ui_router_set_battery_always_visible(&app.ui_router, 1u),
             DEN_OK);
    marks = fb.stat.dirty_marks;
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK(fb.stat.dirty_marks > marks);
    return 0;
}

/* §4.4: the battery icon is a list/header affordance only. Now Playing (all
 * views), Error, Sync and Charging never draw it even when the setting is
 * Always. */
static int case_battery_icon_hidden_on_system_screens(void)
{
    static const den_ui_np_view views[] = {
        DEN_UI_NP_VIEW_FULL, DEN_UI_NP_VIEW_MINIMAL, DEN_UI_NP_VIEW_LYRICS,
        DEN_UI_NP_VIEW_NOTES, DEN_UI_NP_VIEW_QUEUE
    };
    den_battery_status batt;
    uint32_t view;

    fresh();
    den_ui_router_set_battery_always_visible(&app.ui_router, 1u);
    batt = reading(84u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_ROOT);
    CHECK_EQ(app.ui_frame.battery_visible, 1u);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SETTINGS), DEN_OK);
    CHECK_EQ(app.ui_frame.battery_visible, 1u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_GAMES), DEN_OK);
    CHECK_EQ(app.ui_frame.battery_visible, 1u);

    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_NOW_PLAYING), DEN_OK);
    den_ui_now_playing_set_liner_note(&app.ui_router.now_playing, "Personal note");
    for (view = 0u; view < sizeof views / sizeof views[0]; view++)
    {
        CHECK_EQ(app.ui_router.now_playing.view, views[view]);
        CHECK_EQ(den_ui_router_draw(&app.ui_frame, &app.ui_router), DEN_OK);
        CHECK_EQ(app.ui_frame.battery_visible, 0u);
        CHECK_EQ(den_ui_router_handle_event(&app.ui_router,
                                            DEN_UI_INPUT_CENTER),
                 DEN_OK);
    }
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_SYNC), DEN_OK);
    CHECK_EQ(app.ui_frame.battery_visible, 0u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ERROR), DEN_OK);
    CHECK_EQ(app.ui_frame.battery_visible, 0u);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_ROOT), DEN_OK);
    CHECK_EQ(den_app_show_screen(&app, DEN_UI_SCREEN_CHARGING), DEN_OK);
    CHECK_EQ(app.ui_frame.battery_visible, 0u);
    return 0;
}

/* Battery and Charging-screen policy do not own the standby interlock. main.c
 * assigns it after USB and battery polling, so neither a stale "on battery"
 * answer nor a new charging answer may change the flag in this module. */
static int case_battery_does_not_own_standby_interlock(void)
{
    den_battery_status batt;

    fresh();
    app.charging_active = 1u;
    batt = reading(80u, 0u, 0u, 0u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.charging_active, 1u);

    app.charging_active = 0u;
    batt = reading(80u, 1u, 0u, 1u);
    CHECK_EQ(den_app_update_battery(&app, &batt, 0u), DEN_OK);
    CHECK_EQ(app.charging_active, 0u);

    den_app_force_charging(&app);
    CHECK_EQ(app.ui_router.active, DEN_UI_SCREEN_CHARGING);
    CHECK_EQ(app.charging_active, 0u);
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
        { "null and pre-boot are refused", case_refusals },
        { "Charging dismisses on button press and returns after 30 s idle",
          case_dismiss_and_return_after_30s },
        { "in-place track metadata changes trigger Charging repaint",
          case_in_place_track_text_change_repaints },
        { "force_charging shows and owns the screen",
          case_force_charging_shows_and_owns },
        { "present but not charging leaves Charging",
          case_charging_exit_when_present_but_idle },
        { "Menu dismisses Charging without snap-back",
          case_menu_dismisses_charging },
        { "the header icon follows every reading, Sync included",
          case_header_icon_follows_every_reading },
        { "the header icon is hidden on Now Playing, Error and Sync",
          case_battery_icon_hidden_on_system_screens },
        { "battery updates do not own the standby interlock",
          case_battery_does_not_own_standby_interlock }
    };

    return den_test_run("battery", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
