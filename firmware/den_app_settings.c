/* den_app_settings.c — the den_app family's settings module: every §4.7/§4.4
 * setting's restore-at-boot and append-on-change pair, in the order §4.7 lists
 * them.
 *
 * The router owns each row, screen and value; this module owns only the
 * question "did it change since I last read it" and the one append that
 * answers it, so there is no second copy of a setting to drift (§3.1.2). The
 * persist half of a byte setting is one shape — compare against the last
 * loaded or written value, append on a change, advance the marker only when
 * the append succeeded — and lives in app_persist_byte; the load half stays
 * per setting because each validation is that setting's own policy.
 *
 * Game state is not here: den_app_games_state.c owns the snapshots, and the
 * two are called from den_app_settings_load / den_app_settings_persist.
 * §4.7 row 7's About text is here too: it is a Settings row, set at boot and
 * on a library bind rather than persisted.
 */
#include "den_app_settings.h"

#include "den_playback_bridge.h"
#include "den_prefs.h"

#include "den_app_games_state.h"
#include "den_app_power.h"

/* §15.7's About row carries name, version, build hash and licence on one
 * Settings row; device builds supply DEN_BUILD_HASH from git HEAD while host
 * simulations default to "dev" so baseline snapshots stay commit-independent.
 * APP_VERSION_TEXT itself lives in den_app.h: the core's update notice uses
 * the same version string. */
#ifndef DEN_BUILD_HASH
#define DEN_BUILD_HASH "dev"
#endif

/* One line for §15.7's About row. Refused by den_ui_router_set_about_value if
 * it ever exceeds DEN_UI_ROUTER_ABOUT_MAX. */
#define APP_ABOUT_BYTES DEN_UI_ROUTER_ABOUT_MAX

/* State key 18 packs layout in bit zero and progress style in bits 1..2. */
uint8_t den_app_settings_player_style(const den_ui_now_playing *np)
{
    return (uint8_t)(np->layout | (np->progress_style << 1));
}


/* --- the one persist shape -------------------------------------------------
 *
 * The persist half of a byte setting is one shape, nine times over: compare
 * the owner's current value against the marker last loaded or written, append
 * on a change, and advance the marker only when the append succeeded (a NULL
 * store just moves the marker, which keeps the session-only behavior). One
 * helper carries the shape; each call site names the setting, its getter, its
 * marker and its saver. The settings with their own policy — the backlight and
 * brightness option ranges, the brightness apply, the volume debounce — gate
 * the call at the callsite instead of growing a second copy of the shape. */

typedef den_err (*app_save_byte_fn)(den_prefs *prefs, uint8_t value);

static void app_persist_byte(den_app *app, uint8_t current, uint8_t *saved,
                             app_save_byte_fn save)
{
    if (current == *saved)
    {
        return;
    }
    if (app->prefs == NULL)
    {
        *saved = current;
        return;
    }
    if (save(app->prefs, current) != DEN_OK)
    {
        app->prefs_faults++;
        return;
    }
    *saved = current;
}

/* Restore §5.6's accent from §9.5's log, when one is bound. The router's
 * set_accent is the only writer of the palette and the Settings row, so a saved
 * value goes through the same door a button press does. A store that answers
 * "nothing" or a value outside the table leaves §5.6's terracotta default. */
static void app_load_accent(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_accent(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if ((uint32_t)saved >= (uint32_t)DEN_UI_ACCENT_COUNT)
    {
        return;
    }
    if (den_ui_router_set_accent(&app->ui_router, (den_ui_accent)saved) == DEN_OK)
    {
        app->accent_saved = saved;
    }
}

/* Restore §4.7 row 5 before the first frame is drawn, so the person sees the
 * timeout they chose. A store that has no record, or one outside the five
 * options, leaves the router's 15 s default alone. */
static void app_load_backlight(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_backlight(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (den_ui_router_set_backlight_index(&app->ui_router, saved) == DEN_OK)
    {
        app->backlight_saved = saved;
    }
}

static void app_load_brightness(den_app *app)
{
    uint8_t saved = 1u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_brightness(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (den_ui_router_set_brightness_index(&app->ui_router, saved) == DEN_OK)
    {
        app->brightness_saved = saved;
        den_app_power_apply_brightness(app);
    }
}

/* --- the other five remembered settings ----------------------------------
 *
 * The router owns the row, the screen and the value; this file owns only the
 * question "did it change since I last read it" and the one append that
 * answers it. The five have the same shape as the accent and the backlight for
 * the same reason: a getter reads the owner, so there is no second copy of a
 * setting to drift (§3.1.2).
 */

/* §4.7 row 4's "Smart shuffling". */
static void app_load_shuffle(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_shuffle(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (saved > 1u)
    {
        return;
    }
    (void)den_ui_router_set_shuffle(&app->ui_router, saved);
}

/* §4.4's repeat mode. The store keeps the byte; a value outside the three words
 * is a record this build does not understand and is left alone. */
static void app_load_repeat(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_repeat(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (den_ui_router_set_repeat(&app->ui_router, (den_ui_np_repeat)saved)
        != DEN_OK)
    {
        return;
    }
}

/* §4.7 row 6's "Volume limit". */
static void app_load_volume_limit(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_volume_limit(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    (void)den_ui_router_set_volume_limit_level(&app->ui_router, saved);
}

/* §4.4's equalizer preset. The curve itself is the playback bridge's: it owns
 * the audio stage and applies the preset's five gains on the next service pass,
 * which also writes them into `equalizer.levels_db` for the screen to draw.
 * This file restores the index and stores it; it does not keep a second copy of
 * a curve (§3.1.2). */
static void app_load_eq_preset(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_eq_preset(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    (void)den_ui_router_set_eq_preset(&app->ui_router, saved);
}

/* §4.4's volume knob. The default is chosen here and labelled: the middle of
 * the ladder, so a first boot is audible without the person finding the wheel
 * first. The screen's overlay is not shown by a restore: `visible` is 0 because
 * nothing was turned. */
static void app_load_volume(den_app *app)
{
    uint8_t saved = DEN_PREFS_DEFAULT_VOLUME;

    if ((app->prefs != NULL)
        && (den_prefs_load_volume(app->prefs, &saved) != DEN_OK))
    {
        saved = DEN_PREFS_DEFAULT_VOLUME;
    }
    den_ui_router_set_volume(&app->ui_router, saved, 0u);
}

/* The header battery icon's always-visible choice. The router owns the row;
 * this file only restores it and appends a change, exactly as for shuffle. */
static void app_load_battery_icon(den_app *app)
{
    uint8_t saved = 0u;

    if (app->prefs == NULL)
    {
        return;
    }
    if (den_prefs_load_battery_icon(app->prefs, &saved) != DEN_OK)
    {
        return;
    }
    if (saved > 1u)
    {
        return;
    }
    (void)den_ui_router_set_battery_always_visible(&app->ui_router, saved);
}

/* §4.1's unified sleep timer: the companion's settings.bin byte 32 (minutes)
 * and the root's End-of-album flag are one choice in the router. A store with
 * no record leaves the timer off. */
static void app_load_sleep_timer(den_app *app)
{
    uint8_t minutes = 0u;
    uint8_t album = 0u;

    if (app->prefs != NULL)
    {
        if (den_prefs_load_sleep_timer(app->prefs, &minutes) == DEN_OK)
        {
            /* The saved minute count becomes the root selection. */
            (void)den_ui_router_set_sleep_minutes(&app->ui_router, minutes);
        }
        if ((den_ui_router_sleep_mode(&app->ui_router) == DEN_UI_SLEEP_OFF)
            && (den_prefs_load_sleep_album(app->prefs, &album) == DEN_OK)
            && (album != 0u))
        {
            (void)den_ui_router_set_sleep_mode(&app->ui_router,
                                               DEN_UI_SLEEP_ALBUM);
        }
    }
    app->sleep_mode_saved = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
}

void den_app_settings_persist_sleep_timer(den_app *app)
{
    uint8_t mode = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
    uint8_t minutes;
    uint8_t album;
    den_err album_err;
    den_err timer_err;

    if (mode == app->sleep_mode_saved)
    {
        return;
    }
    if (mode == (uint8_t)DEN_UI_SLEEP_ALBUM)
    {
        minutes = 0u;
        album = 1u;
    }
    else
    {
        minutes = (uint8_t)den_ui_router_sleep_minutes(&app->ui_router);
        album = 0u;
    }
    if (app->prefs == NULL)
    {
        app->sleep_mode_saved = mode;
        return;
    }

    /* The mode is one logical choice carried by two records. Attempt both,
     * but advance its only saved marker after both appends succeed; otherwise
     * the next pass retries the pair instead of stranding a half-new timer. */
    album_err = den_prefs_save_sleep_album(app->prefs, album);
    timer_err = den_prefs_save_sleep_timer(app->prefs, minutes);
    if (album_err != DEN_OK)
    {
        app->prefs_faults++;
    }
    if (timer_err != DEN_OK)
    {
        app->prefs_faults++;
    }
    if ((album_err == DEN_OK) && (timer_err == DEN_OK))
    {
        app->sleep_mode_saved = mode;
    }
}

/* The settings, in one place, in the order §4.7 lists them. Called before
 * the first frame and again when a store is bound after the boot; a store with
 * no record for a setting leaves that setting's default alone. */
void den_app_settings_load(den_app *app)
{
    app->accent_saved = (uint8_t)den_ui_router_accent(&app->ui_router);
    app_load_accent(app);
    app->backlight_saved = den_ui_router_backlight_index(&app->ui_router);
    app_load_backlight(app);
    app->brightness_saved = den_ui_router_brightness_index(&app->ui_router);
    app_load_brightness(app);

    /* The "last loaded" copies are what a persist compares against, so they are
     * taken after the loads rather than before: a restore is not a change. */
    app_load_shuffle(app);
    app_load_repeat(app);
    app_load_volume_limit(app);
    if (app->prefs != NULL)
    {
        uint8_t speed;
        if (den_prefs_load_playback_speed(app->prefs, &speed) == DEN_OK)
            (void)den_ui_router_set_playback_speed(&app->ui_router, speed);
    }
    app_load_eq_preset(app);
    app_load_volume(app);
    app_load_battery_icon(app);
    app_load_sleep_timer(app);
    den_app_games_load(app);

    app->battery_always_visible_saved =
        den_ui_router_battery_always_visible(&app->ui_router);
    app->shuffle_saved = den_ui_router_shuffle(&app->ui_router);
    app->repeat_saved = (uint8_t)den_ui_router_repeat(&app->ui_router);
    app->volume_limit_saved = den_ui_router_volume_limit_level(&app->ui_router);
    app->playback_speed_saved = den_ui_router_playback_speed(&app->ui_router);
    app->eq_preset_saved = den_ui_router_eq_preset(&app->ui_router);
    app->volume_saved = app->ui_router.now_playing.volume_255;

    {
        uint8_t av = den_ui_router_album_view_list(&app->ui_router);
        uint8_t player = 0u;
        uint8_t sf = den_ui_router_show_format(&app->ui_router);
        uint8_t rg = (uint8_t)den_ui_router_replaygain(&app->ui_router);
        den_prefs_eq_custom eqc;
        uint64_t ts = 0u;
        uint32_t i;

        if ((app->prefs != NULL)
            && (den_prefs_load_album_view(app->prefs, &av) == DEN_OK)
            && (av <= 1u))
        {
            (void)den_ui_router_set_album_view_list(&app->ui_router, av);
        }
        app->album_view_saved = den_ui_router_album_view_list(&app->ui_router);

        if ((app->prefs != NULL)
            && (den_prefs_load_show_format(app->prefs, &sf) == DEN_OK)
            && (sf <= 1u))
        {
            (void)den_ui_router_set_show_format(&app->ui_router, sf);
        }
        app->show_format_saved = den_ui_router_show_format(&app->ui_router);
        if (app->prefs && den_prefs_load_player(app->prefs, &player) == DEN_OK)
            (void)den_ui_router_set_player(&app->ui_router, player & 1u, player >> 1);
        app->player_saved = den_app_settings_player_style(&app->ui_router.now_playing);

        if ((app->prefs != NULL)
            && (den_prefs_load_replaygain(app->prefs, &rg) == DEN_OK)
            && (rg < (uint8_t)DEN_UI_RG_COUNT))
        {
            (void)den_ui_router_set_replaygain(&app->ui_router,
                                               (den_ui_rg_mode)rg);
        }
        app->replaygain_saved = (uint8_t)den_ui_router_replaygain(&app->ui_router);

        if ((app->prefs != NULL)
            && (den_prefs_load_eq_custom(app->prefs, &eqc) == DEN_OK)
            && (eqc.active != 0u))
        {
            (void)den_ui_router_set_eq_custom(&app->ui_router, eqc.bands);
        }
        app->eq_custom_active_saved = den_ui_router_is_eq_custom(&app->ui_router);
        for (i = 0u; i < 5u; ++i)
        {
            app->eq_custom_saved[i] = app->ui_router.equalizer.levels_db[i];
        }

        if ((app->prefs != NULL)
            && (den_prefs_load_settings_ts(app->prefs, &ts) == DEN_OK))
        {
            app->settings_ts_saved = ts;
        }
    }
}

static void app_persist_extra_settings(den_app *app)
{
    uint8_t eq_act = den_ui_router_is_eq_custom(&app->ui_router);
    int8_t bands[DEN_UI_EQ_BANDS];
    uint8_t eq_diff = 0u;
    uint32_t i;

    app_persist_byte(app, den_app_settings_player_style(&app->ui_router.now_playing),
                     &app->player_saved, den_prefs_save_player);
    app_persist_byte(app, den_ui_router_album_view_list(&app->ui_router),
                     &app->album_view_saved, den_prefs_save_album_view);
    app_persist_byte(app, den_ui_router_show_format(&app->ui_router),
                     &app->show_format_saved, den_prefs_save_show_format);
    app_persist_byte(app, (uint8_t)den_ui_router_replaygain(&app->ui_router),
                     &app->replaygain_saved, den_prefs_save_replaygain);

    (void)den_ui_router_eq_bands(&app->ui_router, bands);
    if (eq_act != app->eq_custom_active_saved)
    {
        eq_diff = 1u;
    }
    else if (eq_act != 0u)
    {
        for (i = 0u; i < 5u; ++i)
        {
            if (bands[i] != app->eq_custom_saved[i])
            {
                eq_diff = 1u;
                break;
            }
        }
    }
    if (eq_diff != 0u)
    {
        den_prefs_eq_custom eqc;
        den_err err = DEN_OK;

        eqc.active = eq_act;
        for (i = 0u; i < 5u; ++i)
        {
            eqc.bands[i] = bands[i];
        }
        if (app->prefs != NULL)
        {
            err = den_prefs_save_eq_custom(app->prefs, &eqc);
            if (err != DEN_OK)
            {
                app->prefs_faults++;
            }
        }
        if (err == DEN_OK)
        {
            app->eq_custom_active_saved = eq_act;
            for (i = 0u; i < 5u; ++i)
            {
                app->eq_custom_saved[i] = bands[i];
            }
        }
    }
}

/* The same settings, compared and appended, in the order §4.7 lists them. One
 * callsite, once per loop pass. */
void den_app_settings_persist(den_app *app)
{
    uint8_t current;

    app_persist_byte(app, (uint8_t)den_ui_router_accent(&app->ui_router),
                     &app->accent_saved, den_prefs_save_accent);

    current = den_ui_router_backlight_index(&app->ui_router);
    if (current < DEN_UI_ROUTER_BACKLIGHT_OPTIONS)
    {
        /* A value this firmware does not know: nothing to store. */
        app_persist_byte(app, current, &app->backlight_saved,
                         den_prefs_save_backlight);
    }

    current = den_ui_router_brightness_index(&app->ui_router);
    if (current < DEN_UI_ROUTER_BRIGHTNESS_OPTIONS)
    {
        /* The light follows the row before the log does, and only on a
         * change: an unchanged brightness costs one compare. */
        if (current != app->brightness_saved)
        {
            den_app_power_apply_brightness(app);
        }
        app_persist_byte(app, current, &app->brightness_saved,
                         den_prefs_save_brightness);
    }

    app_persist_byte(app, den_ui_router_shuffle(&app->ui_router),
                     &app->shuffle_saved, den_prefs_save_shuffle);
    app_persist_byte(app, (uint8_t)den_ui_router_repeat(&app->ui_router),
                     &app->repeat_saved, den_prefs_save_repeat);
    app_persist_byte(app, den_ui_router_volume_limit_level(&app->ui_router),
                     &app->volume_limit_saved, den_prefs_save_volume_limit);
    app_persist_byte(app, den_ui_router_playback_speed(&app->ui_router),
                     &app->playback_speed_saved, den_prefs_save_playback_speed);
    app_persist_byte(app, den_ui_router_eq_preset(&app->ui_router),
                     &app->eq_preset_saved, den_prefs_save_eq_preset);

    /* The playback bridge debounces wheel volume: while its write is pending
     * this pass must not append the same change on the detent. The bridge's
     * flush updates volume_saved itself when it writes. */
    if ((app->playback == NULL) || (app->playback->volume_dirty == 0u))
    {
        app_persist_byte(app, app->ui_router.now_playing.volume_255,
                         &app->volume_saved, den_prefs_save_volume);
    }

    app_persist_byte(app, den_ui_router_battery_always_visible(&app->ui_router),
                     &app->battery_always_visible_saved,
                     den_prefs_save_battery_icon);
    den_app_settings_persist_sleep_timer(app);
    app_persist_extra_settings(app);
    den_app_games_persist(app);
    den_playback_bridge_service_room(app->playback);
}

/* --- §4.7 row 7's About text -------------------------------------------------
 *
 * The program sets the row once at boot and again when a library is bound or
 * unbound, because the row's second half is the track count. The text is built
 * here rather than in the core so the core stays the loop and the order; the
 * row is a Settings row, and this module owns the Settings rows. */

/* Append `text`, reporting 0 on success or -1 when `text` would truncate
 * before its NUL byte so den_app_update_about refuses partial strings. */
static int app_append(char *out, uint32_t capacity, uint32_t *at,
                      const char *text)
{
    uint32_t i;

    for (i = 0u; text[i] != '\0'; ++i)
    {
        if ((*at + 1u) >= capacity)
        {
            return -1;
        }
        out[*at] = text[i];
        (*at)++;
    }
    return 0;
}

den_err den_app_update_about(den_app *app)
{
    char text[APP_ABOUT_BYTES];
    uint32_t at = 0u;

    if (app == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    if ((app_append(text, (uint32_t)sizeof text, &at, "DenPod ") != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, APP_VERSION_TEXT)
            != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, " ") != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, DEN_BUILD_HASH) != 0)
        || (app_append(text, (uint32_t)sizeof text, &at, " GPL-2.0-or-later")
            != 0))
    {
        return DEN_ERR_STATE;
    }
    text[at] = '\0';
    return den_ui_router_set_about_value(&app->ui_router, text);
}
