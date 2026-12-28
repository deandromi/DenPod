/* den_app_power.c — the den_app family's power and screen-policy module:
 * Charge Hold and the anti-brownout interlock, the backlight and sleep
 * timers, §6.6's auto-standby, §8.9's safe mode, §3.6's charging screen, the
 * battery reading and the Wave 4 CPU/idle/disk governor.
 *
 * The governor's three policy functions are pure: no register, no clock read —
 * every input arrives as an argument, so the host suite decides BOOST/NORMAL/
 * CRUISE, the WFI budget and the disk-sleep moment exactly as main.c will.
 *
 * Charge Hold (den_app_set_charge_hold) is the anti-brownout interlock: while
 * main.c holds the battery load, only input and display are scheduled, the
 * light is capped (APP_CHARGE_HOLD_LIGHT) and its timeout shortened
 * (APP_CHARGE_HOLD_LIGHT_MS), and the charging screen says why.
 */
#include "den_app_power.h"

#include "den_library_bridge.h"
#include "den_playback_bridge.h"

#include "den_app_input.h"
#include "den_app_settings.h"

/* Chosen charge-hold caps: six-bit LEDOUT and a short status-view window. */
#define APP_CHARGE_HOLD_LIGHT 4u
#define APP_CHARGE_HOLD_LIGHT_MS 5000u
#define APP_CHARGE_HOLD_STATUS "Charging before playback"

/* §3.6 / §6.6: Charging is dismissed by any press and returns after 30 s of
 * no interaction. */
#define APP_CHARGING_IDLE_US 30000000u

void den_app_power_apply_brightness(den_app *app)
{
    if (app->light != NULL)
    {
        uint8_t level = den_ui_router_brightness_level(&app->ui_router);
        if (app->charge_hold != 0u && level > APP_CHARGE_HOLD_LIGHT)
            level = APP_CHARGE_HOLD_LIGHT;
        if (app->light->level != level)
            (void)den_backlight_level(app->light, level);
    }
}

/* 1 when a panel actually booted and can be slept and woken. A degraded
 * boot (no panel table, or the panel step refused) keeps the plain
 * backlight behaviour: there is no glass to put to sleep. */
static uint8_t app_panel_usable(const den_app *app)
{
    return ((app->panel_table != NULL) && (app->panel_error == DEN_OK))
               ? 1u
               : 0u;
}

/* Drain a transfer already started before removing the panel's clock.
 * Dirty rows that haven't started can wait for wake. */
static void app_finish_transfer(den_app *app)
{
    uint8_t done = 0u;
    uint32_t steps = 0u;

    while (app->bringup.fb.flushing != 0u && done == 0u
           && steps < DEN_BRINGUP_MAX_FLUSH_STEPS)
    {
        if (den_fb_flush_step(&app->bringup.fb, &done) != DEN_OK)
            break;
        steps++;
    }
}

void den_app_blank_display(den_app *app)
{
    uint32_t rotation;

    if (app == NULL || app->light_off != 0u)
        return;
    if (app_panel_usable(app) != 0u)
    {
        app_finish_transfer(app);
        (void)den_bringup_sleep(&app->bringup);
        app->panel_asleep = 1u;
    }
    else if (app->light != NULL)
    {
        (void)den_backlight_off(app->light);
    }
    if (app->lcd_clock_fn != NULL)
        app->lcd_clock_fn(app->lcd_clock_ctx, 0u);
    app->light_off = 1u;
    app->ui_dirty = 0u;

    /* Drop transient animations once, preserving the last vinyl angle. */
    rotation = app->ui_frame.motion.rotation;
    app->ui_frame.motion = (den_ui_motion){0};
    app->ui_frame.motion.rotation = rotation;
}

/* A person touched the device. The light comes back without moving anything
 * (§3.6: "wake without moving" is the dark screen's rule), and the idle timer
 * restarts from here. A sleep that already fired is cancelled by the same
 * touch. On a panel wake the order is the panel's own: the LCD clock is
 * restored first, changes are drawn in memory, then den_bringup_wake
 * transfers the picture before lighting the panel. */
void den_app_power_note_activity(den_app *app)
{
    app->last_activity_us = den_time_now();
    app->last_input_us = app->last_activity_us;
    app->auto_standby_due = 0u;
    if (app->light_off != 0u)
    {
        uint8_t was_asleep = app->panel_asleep;
        uint8_t need_redraw = (uint8_t)(
            (app->redraw_needed_on_wake != 0u) || (app->draw_pending != 0u)
                ? 1u
                : 0u);

        app->light_off = 0u;
        if ((was_asleep != 0u) && (app_panel_usable(app) != 0u))
        {
            if (app->lcd_clock_fn != NULL)
                app->lcd_clock_fn(app->lcd_clock_ctx, 1u);
            /* Compose in RAM. Wake transfers the latest picture before
             * enabling the light, including when GRAM lost power. */
            app->panel_asleep = 0u;
            if (((need_redraw != 0u) && (den_app_paint_router(app) != DEN_OK))
                || (den_bringup_wake(&app->bringup) != DEN_OK))
            {
                app->display_faults++;
                app->panel_asleep = 1u;
                app->light_off = 1u;
                app->redraw_needed_on_wake = 1u;
                return;
            }
            app->ui_dirty = 0u;
            app->draw_pending = 0u;
            app->redraw_needed_on_wake = 0u;
        }
        else if (app->light != NULL)
        {
            (void)den_backlight_on(app->light);
        }
    }
    app->sleep_expired = 0u;
}

/* §6.6's auto-standby (Wave 4), once per pass. Due only when nothing is
 * playing, nothing is plugged in (charging_active, set by main.c from VBUS,
 * USB activity or the charging screen), and the idle reference is older
 * than the threshold — 90 s, or 30 s under Hold. The reference is the last
 * input, reset again whenever playback pauses or stops, so pausing after
 * hours of playback earns the full grace after the pause instead of an
 * instant power-off. */
static void app_service_auto_standby(den_app *app)
{
    uint8_t playing =
        (app->playback != NULL)
            ? den_playback_bridge_is_playing(app->playback)
            : 0u;
    den_time_t now_us = den_time_now();
    uint32_t limit_us;

    if ((app->prev_playing != 0u) && (playing == 0u))
    {
        app->last_input_us = now_us;
    }
    app->prev_playing = playing;

    if ((playing != 0u) || (app->charging_active != 0u))
    {
        app->auto_standby_due = 0u;
        return;
    }
    limit_us = (app->hold_active != 0u) ? DEN_APP_HOLD_STANDBY_MS
                                        : DEN_APP_AUTO_STANDBY_MS;
    /* Subtract in microseconds, then scale: dividing each timestamp to
     * milliseconds first made an idle span straddling the wrap read as
     * ~49 days and fired standby at once. The product is 30 s or 90 s in
     * microseconds, far inside 32 bits, and the idle span itself is far
     * below den_time's comparison range, so the unsigned difference is
     * unambiguous either side of a wrap. */
    if ((uint32_t)(now_us - app->last_input_us)
        >= limit_us * APP_US_PER_MS)
    {
        app->auto_standby_due = 1u;
    }
}

/* §8.9's firmware-side interaction allowlist. Root is deliberately not a
 * safe-mode destination: its Artists, Playlists, Sleep and Settings rows are
 * outside the limited album-list/playback interface. Charging, Sync and Error
 * remain reachable because cable recovery must not be locked out. */
uint8_t den_app_power_safe_mode_screen_allowed(den_ui_screen screen)
{
    switch (screen)
    {
    case DEN_UI_SCREEN_ALBUMS:
    case DEN_UI_SCREEN_ALBUM_INFO:
    case DEN_UI_SCREEN_NOW_PLAYING:
    case DEN_UI_SCREEN_CHARGING:
    case DEN_UI_SCREEN_SYNC:
    case DEN_UI_SCREEN_ERROR:
        return 1u;
    default:
        return 0u;
    }
}

/* Close the shared router's bypasses at the firmware composition seam. The
 * shared screen filter still owns ordinary navigation; this pass also covers
 * direct show calls, Menu-hold's Root reset, and Now Playing's subviews. */
uint8_t den_app_power_safe_mode_enforce(den_app *app)
{
    den_ui_screen old_screen;
    uint8_t old_view;
    uint8_t old_carrying;

    if (den_ui_router_safe_mode(&app->ui_router) == 0u)
    {
        return 0u;
    }
    old_screen = app->ui_router.active;
    old_view = app->ui_router.now_playing.view;
    old_carrying = app->ui_router.now_playing.queue_carrying;

    if (den_app_power_safe_mode_screen_allowed(old_screen) == 0u)
    {
        /* Root's show operation resets the stack, so Albums can be opened even
         * when a forbidden direct call left the router at full depth. */
        (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ROOT);
        (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ALBUMS);
    }
    if ((app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
        && ((app->ui_router.now_playing.view >= (uint8_t)DEN_UI_NP_VIEW_COUNT)
            || (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_LYRICS)
            || (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_QUEUE)
            || (app->ui_router.now_playing.view
                == (uint8_t)DEN_UI_NP_VIEW_NOTES)))
    {
        app->ui_router.now_playing.view = (uint8_t)DEN_UI_NP_VIEW_FULL;
    }
    if (app->ui_router.now_playing.queue_carrying != 0u)
    {
        if (app->playback != NULL)
        {
            (void)den_playback_bridge_queue_cancel(app->playback);
        }
        app->ui_router.now_playing.queue_carrying = 0u;
    }
    return (uint8_t)((old_screen != app->ui_router.active)
                     || (old_view != app->ui_router.now_playing.view)
                     || (old_carrying
                         != app->ui_router.now_playing.queue_carrying));
}

uint8_t den_app_power_safe_mode_countdown_cancel(den_app *app)
{
    uint8_t changed = (uint8_t)((app->safe_mode_counting != 0u)
                                || (app->ui_router.error.safe_mode_countdown
                                    != 0u));

    app->safe_mode_counting = 0u;
    app->safe_mode_tick_at = 0u;
    app->ui_router.error.safe_mode_countdown = 0u;
    return changed;
}

uint32_t den_app_power_backlight_timeout_ms(const den_app *app)
{
    uint32_t timeout = den_ui_router_backlight_timeout_ms(&app->ui_router);

    if (app->charge_hold != 0u && (timeout == 0u || timeout > APP_CHARGE_HOLD_LIGHT_MS))
        return APP_CHARGE_HOLD_LIGHT_MS;
    return timeout;
}

void den_app_power_service_backlight(den_app *app)
{
    uint32_t timeout_ms = den_app_power_backlight_timeout_ms(app);

    if (timeout_ms != 0u && app->light_off == 0u
        && den_time_since(app->last_activity_us) >= timeout_ms * APP_US_PER_MS)
        den_app_blank_display(app);
}

/* §4.7 row 5's backlight timeout and §4.1's sleep timer, once per loop pass.
 * Both are settings the router owns; this function reads them through the
 * router's getters and acts only through the light's module and the timer's
 * own clear, so there is no second copy of either value (§3.1.2). */
void den_app_power_service_timers(den_app *app)
{
    den_ui_root_sleep mode;
    uint32_t minutes;
    uint8_t safe_redraw;

    if (app->booted == 0u)
    {
        return;
    }

    safe_redraw = den_app_power_safe_mode_enforce(app);
    if ((app->safe_mode_counting != 0u)
        && ((app->ui_router.active != DEN_UI_SCREEN_ERROR)
            || (app->ui_router.error.safe_mode_available == 0u)
            || (app->centre_down == 0u)
            || (den_ui_router_safe_mode(&app->ui_router) != 0u)))
    {
        safe_redraw = (uint8_t)(safe_redraw
                                | den_app_power_safe_mode_countdown_cancel(app));
    }
    if (safe_redraw != 0u)
    {
        (void)den_app_draw_router(app);
    }

    /* Arm on a change of mode, and only then: re-arming every pass would make
     * the timer a timeout on the last input rather than the choice a person
     * made. Off and End of album both carry no minutes and clear the countdown;
     * sleep_mode tells the two 0s apart, and this only needs the minutes. The
     * countdown is a uint32_t remainder rather than a signed deadline compare
     * so 45 and 60 minutes are unambiguous across den_time_t's 35-minute
     * comparison range. */
    mode = den_ui_router_sleep_mode(&app->ui_router);

    /* While the cable owns the screen the sleep timer must not power the
     * device off mid-sync: disarm it outright rather than deferring the
     * expiry to the first pass after the cable leaves. Clear the router's
     * selection and persist Off too, so Root and the next boot do not show an
     * active timer whose countdown is gone; sleep_mode_seen follows the
     * cleared mode, so leaving Sync cannot re-arm the old choice. */
    if (app->ui_router.active == DEN_UI_SCREEN_SYNC)
    {
        app->sleep_remaining_us = 0u;
        app->sleep_last_us = 0u;
        app->sleep_deadline_us = 0u;
        app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
        if (app->playback != NULL)
        {
            app->playback->album_sleep_expired = 0u;
        }
        den_ui_router_clear_sleep(&app->ui_router);
        den_app_settings_persist_sleep_timer(app);
    }
    else if ((uint8_t)mode != app->sleep_mode_seen)
    {
        den_time_t now = den_time_now();

        app->sleep_mode_seen = (uint8_t)mode;
        minutes = den_ui_router_sleep_minutes(&app->ui_router);
        if (minutes > 0u)
        {
            uint64_t span = (uint64_t)minutes * APP_US_PER_MINUTE;

            app->sleep_remaining_us = span;
            app->sleep_last_us = now;
            app->sleep_deadline_us = (den_time_t)(now + span);
        }
        else
        {
            app->sleep_remaining_us = 0u;
            app->sleep_last_us = 0u;
            app->sleep_deadline_us = 0u;
        }
    }

    if ((app->ui_router.active != DEN_UI_SCREEN_SYNC)
        && (app->sleep_remaining_us > 0u))
    {
        den_time_t now = den_time_now();
        uint32_t delta = (uint32_t)(now - app->sleep_last_us);

        app->sleep_last_us = now;
        if (delta >= app->sleep_remaining_us)
        {
            app->sleep_remaining_us = 0u;
            app->sleep_last_us = 0u;
            app->sleep_deadline_us = 0u;
            app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
            den_ui_router_clear_sleep(&app->ui_router);
            den_app_settings_persist_sleep_timer(app);
            den_app_blank_display(app);
            app->sleep_expired = 1u;
            (void)den_app_draw_router(app);
        }
        else
        {
            app->sleep_remaining_us -= delta;
            if (!app->light_off && app->ui_router.active == DEN_UI_SCREEN_ROOT &&
                app->ui_router.root.selected == DEN_UI_ROOT_SLEEP &&
                ((app->sleep_remaining_us+delta)>>22) != (app->sleep_remaining_us>>22))
                app->draw_pending = 1u;
            app->sleep_deadline_us =
                (den_time_t)(now + app->sleep_remaining_us);
        }
    }

    if ((app->playback != NULL) && (app->playback->album_sleep_expired != 0u))
    {
        app->playback->album_sleep_expired = 0u;
        app->sleep_remaining_us = 0u;
        app->sleep_last_us = 0u;
        app->sleep_deadline_us = 0u;
        app->sleep_mode_seen = (uint8_t)DEN_UI_SLEEP_OFF;
        den_ui_router_clear_sleep(&app->ui_router);
        den_app_settings_persist_sleep_timer(app);
        den_app_blank_display(app);
        app->sleep_expired = 1u;
        (void)den_app_draw_router(app);
    }

    /* §6.6's standby, beside the two timers above: same pass cadence, same
     * "the program acts on the flag" split (main.c powers off). */
    app_service_auto_standby(app);

    if (app->safe_mode_counting != 0u)
    {
        if (den_time_since(app->safe_mode_tick_at) >= 1000000u)
        {
            app->safe_mode_tick_at = den_time_now();
            if (app->ui_router.error.safe_mode_countdown > 1u)
            {
                app->ui_router.error.safe_mode_countdown--;
            }
            else
            {
                app->safe_mode_counting = 0u;
                app->safe_mode_tick_at = 0u;
                app->ui_router.error.safe_mode_countdown = 0u;
                den_ui_router_set_safe_mode(&app->ui_router, 1u);
                /* Release or invalidation cancels before this point, so a
                 * completed hold always opens the §8.9 album list itself,
                 * never the unrestricted Root menu. Reset the stack first so
                 * an Error screen at full depth cannot refuse the transition. */
                (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ROOT);
                (void)den_ui_router_show(&app->ui_router, DEN_UI_SCREEN_ALBUMS);
                (void)den_app_power_safe_mode_enforce(app);
            }
            (void)den_app_draw_router(app);
        }
    }
}

void den_app_set_charge_hold(den_app *app, uint8_t held)
{
    if (app == NULL || app->booted == 0u || app->charge_hold == held)
        return;

    app->charge_hold = held;
    app->auto_standby_due = 0u;
    app->sleep_expired = 0u;
    app->last_input_us = den_time_now();
    app->last_activity_us = app->last_input_us;
    den_app_power_apply_brightness(app);
    if (held != 0u)
    {
        den_app_input_reset_held(app);
        (void)den_app_power_safe_mode_countdown_cancel(app);
        den_playback_bridge_charge_hold(app->playback);
        app->ui_router.now_playing.playing = 0u;
        app->ui_router.charging.status_text = APP_CHARGE_HOLD_STATUS;
        app->ui_router.charging.playback_state = "Paused";
        den_app_force_charging(app);
    }
    else
    {
        /* Recover into the usual UI with playback still paused. A timer
         * running before charge hold resumes from the remaining time. */
        app->sleep_last_us = den_time_now();
    }
}

/* --- the power governor (Wave 4) -------------------------------------------
 *
 * Pure policy, exported for main.c and for the host suite: the same answers
 * in both places, from the same numbers. No clock is read here — now_ms and
 * last_disk_ms are the caller's — and no register is touched.
 */

/* BOOST whenever the machine has real work at full speed: a USB session, a
 * burst or refill the bridge says needs it, an awake disk under an open
 * library (ATA PIO wants HCLK at its full 108 MHz), or an actively lit
 * screen (drawing, flushing, or a half-second from the last touch, inside
 * §6.7's 33 ms feel). CRUISE only in the pocket case: light off, no USB, no
 * boost owed, and the disk already asleep while playback runs from the
 * RAM ring. Everything else — lit idle — is NORMAL. */
uint8_t den_app_desired_cpu_perf(const den_app *app, uint8_t usb_active,
                                 uint8_t disk_sleeping, uint8_t needs_boost,
                                 den_time_t now_us)
{
    uint8_t disk_open;

    if (app == NULL)
    {
        return (uint8_t)DEN_BOARD_PERF_NORMAL;
    }
    if ((usb_active != 0u) || (needs_boost != 0u))
    {
        return (uint8_t)DEN_BOARD_PERF_BOOST;
    }
    disk_open =
        ((app->library != NULL) && (app->library->open != 0u)) ? 1u : 0u;
    if ((disk_sleeping == 0u) && (disk_open != 0u))
    {
        return (uint8_t)DEN_BOARD_PERF_BOOST;
    }
    if ((app->light_off == 0u)
        && ((app->bringup.fb.flushing != 0u) || (app->ui_dirty != 0u)
            || (app->draw_pending != 0u)
            || ((uint32_t)(now_us - app->last_input_us)
                < 500u * APP_US_PER_MS)))
    {
        return (uint8_t)DEN_BOARD_PERF_BOOST;
    }
    if ((app->light_off != 0u) && (usb_active == 0u)
        && (needs_boost == 0u) && (disk_sleeping != 0u))
    {
        return (uint8_t)DEN_BOARD_PERF_CRUISE;
    }
    return (uint8_t)DEN_BOARD_PERF_NORMAL;
}

/* The WFI budget for the next loop pass. Zero — no sleep — during USB negotiation or data,
 * disk IO is busy, or a frame is still being pushed. Lit idle gets 8 ms, so
 * a wheel turn or button still lands well inside the 33 ms pass budget.
 * Dark playback gets 45 ms: the 1 MiB PCM ring holds ~5.9 s and each
 * 4,096-frame I2S half ~93 ms, so a 45 ms park cannot starve either. Dark
 * and paused reserves half the 100 ms wake budget for debounce and drawing. */
uint32_t den_app_desired_idle_us(const den_app *app, uint8_t usb_active,
                                 uint8_t busy_io)
{
    if (app == NULL)
    {
        return 0u;
    }
    if ((usb_active != 0u) || (busy_io != 0u)
        || (app->bringup.fb.flushing != 0u) || (app->ui_dirty != 0u))
    {
        return 0u;
    }
    if (den_app_display_visible(app) != 0u
        && (app->draw_pending != 0u || app->redraw_needed_on_wake != 0u))
        return 0u;
    /* Stay responsive across detent boundaries. A finger resting partway
     * through a detent should not keep the CPU polling at full speed. */
    if ((app->input.wheel.raw != app->input.wheel.stable)
        || ((app->hold_active == 0u) && (app->input.wheel.phase_valid != 0u)
            && (den_time_since(app->input.wheel.phase_since) < 32000u)))
        return DEN_APP_INPUT_SLICE_US;
    if (den_app_display_visible(app) != 0u)
    {
        return 8000u;
    }
    if ((app->playback != NULL)
        && (den_playback_bridge_is_playing(app->playback) != 0u))
    {
        return 45000u;
    }
    return 50000u;
}

/* The disk-sleep moment. While playing, the burst's end is the moment when
 * the ring can run alone: dark, immediately once the bridge says the disk
 * may sleep; lit, after 2 s quiet so a tap that needs the disk does not pay
 * a spin-up. Paused or browsing, 4 s of disk quiet. Already asleep, closed,
 * or no app: never (again). */
uint8_t den_app_should_sleep_disk(const den_app *app, uint8_t disk_open,
                                  uint8_t disk_sleeping,
                                  uint8_t disk_can_sleep,
                                  uint32_t last_disk_ms, uint32_t now_ms)
{
    uint8_t playing;

    if ((app == NULL) || (disk_open == 0u) || (disk_sleeping != 0u))
    {
        return 0u;
    }
    playing =
        (app->playback != NULL)
            ? den_playback_bridge_is_playing(app->playback)
            : 0u;
    if (playing != 0u)
    {
        if (disk_can_sleep == 0u)
        {
            return 0u;
        }
        if (app->light_off != 0u)
        {
            return 1u;
        }
        return ((uint32_t)(now_ms - last_disk_ms) >= 2000u) ? 1u : 0u;
    }
    return ((uint32_t)(now_ms - last_disk_ms) >= 4000u) ? 1u : 0u;
}

/* 0..100 percent as the bar's 0..255: (percent * 653 + 128) >> 8 is 65535/256
 * scaled, and 100 maps to 255 exactly. No runtime divide. */
static uint8_t app_battery_level_255(uint8_t percent)
{
    uint32_t level = (((uint32_t)percent * 653u) + 128u) >> 8;

    if (level > 255u)
    {
        level = 255u;
    }
    return (uint8_t)level;
}

static void app_battery_percent_text(char *out, uint32_t capacity,
                                     uint8_t percent)
{
    uint32_t at = den_app_decimal(out, capacity, (uint32_t)percent);

    if ((at > 0u) && (at + 1u < capacity))
    {
        out[at] = '%';
        out[at + 1u] = '\0';
    }
}

static uint8_t app_str_eq(const char *a, const char *b)
{
    uint32_t i = 0u;

    if (a == NULL)
        a = "";
    if (b == NULL)
        b = "";
    while ((a[i] != '\0') && (b[i] != '\0'))
    {
        if (a[i] != b[i])
            return 0u;
        ++i;
    }
    return (a[i] == b[i]) ? 1u : 0u;
}

static void app_copy_str(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u;

    if ((dst == NULL) || (cap == 0u))
        return;
    if (src != NULL)
    {
        while ((src[i] != '\0') && (i + 1u < cap))
        {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

den_err den_app_update_battery(den_app *app, const den_battery_status *batt,
                               uint8_t usb_data_active)
{
    den_ui_charging *charging;
    const char *status;
    const char *title;
    const char *artist;
    uint8_t level;
    uint8_t changed = 0u;

    if ((app == NULL) || (batt == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (app->booted == 0u)
    {
        return DEN_ERR_STATE; /* no router yet: nothing to show a screen on */
    }

    level = app_battery_level_255(batt->percent);
    {
        uint8_t plugged =
            (uint8_t)(((batt->usb_present != 0u) || (batt->full != 0u))
                          ? 1u
                          : 0u);

        (void)den_ui_router_set_battery(&app->ui_router, level,
                                        batt->charging, plugged);
    }
    app_battery_percent_text(app->battery_percent_text,
                             (uint32_t)sizeof app->battery_percent_text,
                             batt->percent);

    status = (app->charge_hold != 0u) ? APP_CHARGE_HOLD_STATUS
             : (batt->full != 0u)
                 ? "Fully charged"
                 : ((batt->charging != 0u) ? "Charging" : "On battery");

    charging = &app->ui_router.charging;
    title = app->ui_router.now_playing.title;
    artist = app->ui_router.now_playing.artist;
    {
        const char *pb_state =
            (app->ui_router.now_playing.playing != 0u) ? "Playing" : "Paused";

        if ((app->battery_seen == 0u) || (level != app->battery_percent_255)
            || (batt->charging != app->battery_charging)
            || (batt->full != app->battery_full)
            || (((batt->usb_present != 0u) || (batt->full != 0u))
                != (app->battery_usb_present != 0u))
            || (usb_data_active != app->battery_usb_data_active)
            || (den_ui_router_battery_always_visible(&app->ui_router)
                != app->battery_always_visible_saved)
            || (app_str_eq(app->battery_track_title, title) == 0u)
            || (app_str_eq(app->battery_track_artist, artist) == 0u)
            || (charging->status_text != status)
            || (charging->playback_state != pb_state))
        {
            changed = 1u;
        }

        app_copy_str(app->battery_track_title,
                     (uint32_t)sizeof app->battery_track_title, title);
        app_copy_str(app->battery_track_artist,
                     (uint32_t)sizeof app->battery_track_artist, artist);
        charging->percent_255 = level;
        charging->percent_text = app->battery_percent_text;
        charging->status_text = status;
        charging->track_title = title;
        charging->track_artist = artist;
        charging->playback_state = pb_state;
    }

    /* The cable owns the screen exactly while it is charging the cell, or
     * a full cell still sits on the adapter. Every other reading — cable
     * gone, or present but neither charging nor full — is the exit. */
    {
        uint8_t cable_charging =
            (uint8_t)(((batt->charging != 0u)
                       || ((batt->usb_present != 0u) && (batt->full != 0u)))
                          ? 1u
                          : 0u);

        /* Screen policy only: main.c owns the standby interlock after its
         * USB and battery polls, so this battery answer cannot overwrite a
         * newer VBUS sample. */
        if (app->charge_hold != 0u)
        {
            app->battery_charging_auto = 1u;
        }
        else if ((usb_data_active == 0u) && (cable_charging != 0u))
        {
            if ((app->ui_router.active == DEN_UI_SCREEN_ROOT)
                && (app->ui_router.root.update_notice == NULL)
                && ((app->charging_dismissed == 0u)
                    || (den_time_since(app->last_activity_us)
                        >= APP_CHARGING_IDLE_US)))
            {
                if (den_ui_router_show(&app->ui_router,
                                       DEN_UI_SCREEN_CHARGING)
                    == DEN_OK)
                {
                    app->battery_charging_auto = 1u;
                    app->charging_dismissed = 0u;
                    changed = 1u;
                }
            }
            else if (app->ui_router.active == DEN_UI_SCREEN_CHARGING)
            {
                /* Already showing the cable's state: it stays the program's
                 * to leave, even if the person turned the wheel on it. */
                app->battery_charging_auto = 1u;
            }
        }
        else if (cable_charging == 0u)
        {
            app->charging_dismissed = 0u;
            if (app->battery_charging_auto != 0u)
            {
                /* The cable's claim is over. If the screen is still in
                 * front, it leaves; if a Sync or a person's screen took it
                 * while the cable was in, only the flag is cleared. */
                if (app->ui_router.active == DEN_UI_SCREEN_CHARGING)
                {
                    (void)den_ui_router_show(&app->ui_router,
                                             DEN_UI_SCREEN_ROOT);
                    changed = 1u;
                }
                app->battery_charging_auto = 0u;
            }
        }
    }

    app->battery_seen = 1u;
    app->battery_percent_255 = level;
    app->battery_charging = batt->charging;
    app->battery_full = batt->full;
    app->battery_usb_present =
        (uint8_t)(((batt->usb_present != 0u) || (batt->full != 0u)) ? 1u : 0u);
    app->battery_usb_data_active = usb_data_active;
    if ((app->ui_router.active != DEN_UI_SCREEN_ERROR)
        && (den_app_power_safe_mode_countdown_cancel(app) != 0u))
    {
        changed = 1u;
    }
    if (den_app_power_safe_mode_enforce(app) != 0u)
    {
        changed = 1u;
    }

    if ((changed != 0u) && (app->ui_frame.fb != NULL))
    {
        /* The active screen, whichever it is: entering and leaving Charging is
         * a picture change, and a reading that moved a number is one too.
         * While dark the change is owed to the wake repaint, not drawn. */
        if ((app->light_off != 0u) || (app->panel_asleep != 0u))
        {
            app->redraw_needed_on_wake = 1u;
        }
        else
        {
            (void)den_app_draw_router(app);
        }
    }
    return DEN_OK;
}
