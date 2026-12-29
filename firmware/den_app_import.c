/* den_app_import.c — the den_app family's companion-import module: decode and
 * import Companion /.denpod/settings.bin when its timestamp is new.
 *
 * The import is one transaction against the live router: the old settings are
 * snapshotted, the validated image is applied, and any setter refusal restores
 * the snapshot so no partially imported generation is left behind. Store
 * refusals are returned with their saved markers left retryable; the timestamp
 * is appended last and remembered only after every settings append succeeds.
 *
 * The public entry point is den_app_import_settings_bin, declared in
 * den_app.h; this header exists so the module has its own contract (§13.14).
 */
#include "den_app_import.h"

#include "den_playback_bridge.h"
#include "den_prefs.h"

#include "den_app_power.h"
#include "den_app_settings.h"

struct app_import_snapshot
{
    den_prefs_settings_bin bin;
    uint8_t volume_visible;
    uint8_t sleep_mode;
};

static void app_import_take_snapshot(den_app *app,
                                     struct app_import_snapshot *snapshot)
{
    den_prefs_settings_bin *old = &snapshot->bin;

    old->accent = (uint8_t)den_ui_router_accent(&app->ui_router);
    old->backlight_index = den_ui_router_backlight_index(&app->ui_router);
    old->shuffle = den_ui_router_shuffle(&app->ui_router);
    old->repeat = (uint8_t)den_ui_router_repeat(&app->ui_router);
    old->volume_limit = den_ui_router_volume_limit_level(&app->ui_router);
    old->playback_speed = den_ui_router_playback_speed(&app->ui_router);
    old->eq_preset = den_ui_router_eq_preset(&app->ui_router);
    old->volume_255 = app->ui_router.now_playing.volume_255;
    old->album_view_list = den_ui_router_album_view_list(&app->ui_router);
    old->player_layout = app->ui_router.now_playing.layout;
    old->progress_style = app->ui_router.now_playing.progress_style;
    old->show_format = den_ui_router_show_format(&app->ui_router);
    old->replaygain_mode = (uint8_t)den_ui_router_replaygain(&app->ui_router);
    old->eq_custom_active = den_ui_router_is_eq_custom(&app->ui_router);
    (void)den_ui_router_eq_bands(&app->ui_router, old->eq_custom_db);
    old->brightness_index = den_ui_router_brightness_index(&app->ui_router);
    old->updated_unix_s = 0u;
    old->sleep_timer_minutes =
        (uint8_t)den_ui_router_sleep_minutes(&app->ui_router);
    old->battery_always_visible =
        den_ui_router_battery_always_visible(&app->ui_router);
    snapshot->volume_visible = app->ui_router.now_playing.volume_visible;
    snapshot->sleep_mode = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
}

static void app_import_restore_router(den_app *app,
                                      const struct app_import_snapshot *snapshot)
{
    const den_prefs_settings_bin *old = &snapshot->bin;
    uint32_t i;

    (void)den_ui_router_set_accent(&app->ui_router, (den_ui_accent)old->accent);
    (void)den_ui_router_set_backlight_index(&app->ui_router,
                                            old->backlight_index);
    (void)den_ui_router_set_brightness_index(&app->ui_router,
                                             old->brightness_index);
    den_app_power_apply_brightness(app);
    (void)den_ui_router_set_shuffle(&app->ui_router, old->shuffle);
    (void)den_ui_router_set_repeat(&app->ui_router,
                                   (den_ui_np_repeat)old->repeat);
    (void)den_ui_router_set_volume_limit_level(&app->ui_router, old->volume_limit);
    (void)den_ui_router_set_playback_speed(&app->ui_router, old->playback_speed);
    den_ui_router_set_volume(&app->ui_router, old->volume_255,
                             snapshot->volume_visible);
    (void)den_ui_router_set_album_view_list(&app->ui_router,
                                            old->album_view_list);
    (void)den_ui_router_set_show_format(&app->ui_router, old->show_format);
    (void)den_ui_router_set_player(&app->ui_router, old->player_layout,
                                   old->progress_style);
    (void)den_ui_router_set_replaygain(&app->ui_router,
                                       (den_ui_rg_mode)old->replaygain_mode);
    (void)den_ui_router_set_battery_always_visible(
        &app->ui_router, old->battery_always_visible);

    /* Restore the bands as well as the preset/custom word. In particular, a
     * nonzero preset does not itself rewrite the router's mirrored bands. */
    (void)den_ui_router_set_eq_custom(&app->ui_router, old->eq_custom_db);
    if (old->eq_custom_active == 0u)
    {
        (void)den_ui_router_set_eq_preset(&app->ui_router, old->eq_preset);
    }
    for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
    {
        app->ui_router.equalizer.levels_db[i] = old->eq_custom_db[i];
    }
    (void)den_ui_router_set_sleep_mode(&app->ui_router,
                                       (den_ui_root_sleep)snapshot->sleep_mode);
}

/* Apply the already validated image as one live-router transaction. No store
 * write has happened yet, so an unexpected setter refusal can restore the old
 * router without leaving a partially imported generation behind. */
static den_err app_import_apply_router(den_app *app,
                                       const den_prefs_settings_bin *bin)
{
    struct app_import_snapshot snapshot;
    den_err err;

    app_import_take_snapshot(app, &snapshot);
    err = den_ui_router_set_accent(&app->ui_router, (den_ui_accent)bin->accent);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_backlight_index(&app->ui_router,
                                            bin->backlight_index);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_brightness_index(&app->ui_router,
                                             bin->brightness_index);
    if (err != DEN_OK) goto fail;
    den_app_power_apply_brightness(app);
    err = den_ui_router_set_shuffle(&app->ui_router, bin->shuffle);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_repeat(&app->ui_router,
                                   (den_ui_np_repeat)bin->repeat);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_volume_limit_level(&app->ui_router, bin->volume_limit);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_playback_speed(&app->ui_router, bin->playback_speed);
    if (err != DEN_OK) goto fail;
    den_ui_router_set_volume(&app->ui_router, bin->volume_255, 0u);
    err = den_ui_router_set_album_view_list(&app->ui_router,
                                            bin->album_view_list);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_show_format(&app->ui_router, bin->show_format);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_player(&app->ui_router, bin->player_layout,
                                   bin->progress_style);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_replaygain(&app->ui_router,
                                       (den_ui_rg_mode)bin->replaygain_mode);
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_battery_always_visible(
        &app->ui_router, bin->battery_always_visible);
    if (err != DEN_OK) goto fail;
    if (bin->eq_custom_active != 0u)
    {
        err = den_ui_router_set_eq_custom(&app->ui_router, bin->eq_custom_db);
    }
    else
    {
        err = den_ui_router_set_eq_preset(&app->ui_router, bin->eq_preset);
    }
    if (err != DEN_OK) goto fail;
    err = den_ui_router_set_sleep_minutes(&app->ui_router,
                                          bin->sleep_timer_minutes);
    if (err != DEN_OK) goto fail;
    return DEN_OK;

fail:
    app_import_restore_router(app, &snapshot);
    return err;
}

typedef den_err (*app_import_save_byte_fn)(den_prefs *prefs, uint8_t value);

static den_err app_import_save_byte(den_app *app,
                                    app_import_save_byte_fn save,
                                    uint8_t value, uint8_t *saved)
{
    den_err err;

    if (value == *saved)
    {
        return DEN_OK;
    }
    if (app->prefs == NULL)
    {
        *saved = value;
        return DEN_OK;
    }
    err = save(app->prefs, value);
    if (err != DEN_OK)
    {
        app->prefs_faults++;
        return err;
    }
    *saved = value;
    return DEN_OK;
}

static void app_import_first_error(den_err err, den_err *first)
{
    if ((*first == DEN_OK) && (err != DEN_OK))
    {
        *first = err;
    }
}

static den_err app_import_save_sleep(den_app *app,
                                     const den_prefs_settings_bin *bin)
{
    uint8_t mode = (uint8_t)den_ui_router_sleep_mode(&app->ui_router);
    den_err album_err;
    den_err timer_err;

    if (mode == app->sleep_mode_saved)
    {
        return DEN_OK;
    }
    if (app->prefs == NULL)
    {
        app->sleep_mode_saved = mode;
        return DEN_OK;
    }

    /* Companion import always selects minutes, never End of album. Preserve
     * the raw byte (including legacy 45) while the router exposes its mapped
     * 40-minute choice. Both records are attempted; the marker waits for both. */
    album_err = den_prefs_save_sleep_album(app->prefs, 0u);
    timer_err = den_prefs_save_sleep_timer(app->prefs, bin->sleep_timer_minutes);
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
        return DEN_OK;
    }
    return (album_err != DEN_OK) ? album_err : timer_err;
}

static den_err app_import_save_eq_custom(den_app *app)
{
    uint8_t active = den_ui_router_is_eq_custom(&app->ui_router);
    int8_t bands[DEN_UI_EQ_BANDS];
    den_prefs_eq_custom eqc;
    uint8_t different = (uint8_t)(active != app->eq_custom_active_saved);
    uint32_t i;
    den_err err;

    (void)den_ui_router_eq_bands(&app->ui_router, bands);
    if ((different == 0u) && (active != 0u))
    {
        for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
        {
            if (bands[i] != app->eq_custom_saved[i])
            {
                different = 1u;
                break;
            }
        }
    }
    if (different == 0u)
    {
        return DEN_OK;
    }

    eqc.active = active;
    for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
    {
        eqc.bands[i] = bands[i];
    }
    if (app->prefs == NULL)
    {
        err = DEN_OK;
    }
    else
    {
        err = den_prefs_save_eq_custom(app->prefs, &eqc);
        if (err != DEN_OK)
        {
            app->prefs_faults++;
            return err;
        }
    }
    app->eq_custom_active_saved = active;
    for (i = 0u; i < DEN_UI_EQ_BANDS; ++i)
    {
        app->eq_custom_saved[i] = bands[i];
    }
    return DEN_OK;
}

static den_err app_import_persist_router(den_app *app,
                                         const den_prefs_settings_bin *bin)
{
    den_err status = DEN_OK;
    den_err err;

    /* This is deliberately not den_app_settings_persist: an import must not flush
     * unrelated game state, and its volume write supersedes any older wheel
     * debounce. Each successful marker still lets the next ordinary poll avoid
     * a duplicate append; a failed marker remains dirty for retry. */
    err = app_import_save_byte(app, den_prefs_save_accent, bin->accent,
                               &app->accent_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_backlight,
                               bin->backlight_index, &app->backlight_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_brightness,
                               bin->brightness_index, &app->brightness_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_shuffle, bin->shuffle,
                               &app->shuffle_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_repeat, bin->repeat,
                               &app->repeat_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_volume_limit,
                               bin->volume_limit, &app->volume_limit_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_playback_speed,
                               bin->playback_speed, &app->playback_speed_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_eq_preset,
                               den_ui_router_eq_preset(&app->ui_router),
                               &app->eq_preset_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_volume, bin->volume_255,
                               &app->volume_saved);
    app_import_first_error(err, &status);
    if ((err == DEN_OK) && (app->playback != NULL))
    {
        app->playback->volume_dirty = 0u;
    }
    err = app_import_save_byte(app, den_prefs_save_battery_icon,
                               bin->battery_always_visible,
                               &app->battery_always_visible_saved);
    app_import_first_error(err, &status);
    err = app_import_save_sleep(app, bin);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_player,
                               den_app_settings_player_style(&app->ui_router.now_playing),
                               &app->player_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_album_view,
                               bin->album_view_list, &app->album_view_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_show_format, bin->show_format,
                               &app->show_format_saved);
    app_import_first_error(err, &status);
    err = app_import_save_byte(app, den_prefs_save_replaygain,
                               bin->replaygain_mode, &app->replaygain_saved);
    app_import_first_error(err, &status);
    err = app_import_save_eq_custom(app);
    app_import_first_error(err, &status);

    /* The timestamp is the import's commit marker for dedupe and retry. It is
     * written last and remembered only after that append succeeds. */
    if (status == DEN_OK)
    {
        if (app->prefs == NULL)
        {
            app->settings_ts_saved = bin->updated_unix_s;
        }
        else
        {
            err = den_prefs_save_settings_ts(app->prefs, bin->updated_unix_s);
            if (err != DEN_OK)
            {
                app->prefs_faults++;
                status = err;
            }
            else
            {
                app->settings_ts_saved = bin->updated_unix_s;
            }
        }
    }
    return status;
}

den_err den_app_import_settings_bin(den_app *app, const uint8_t *bytes,
                                    size_t length)
{
    den_prefs_settings_bin bin;
    den_err err;

    if ((app == NULL) || (bytes == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (den_ui_router_safe_mode(&app->ui_router) != 0u)
    {
        return DEN_ERR_STATE;
    }

    err = den_prefs_decode_settings_bin(bytes, length, &bin);
    if (err != DEN_OK)
    {
        return err;
    }
    if ((bin.updated_unix_s == 0u)
        || (bin.updated_unix_s <= app->settings_ts_saved))
    {
        return DEN_OK;
    }

    err = app_import_apply_router(app, &bin);
    if (err != DEN_OK)
    {
        return err;
    }
    err = app_import_persist_router(app, &bin);

    /* A store refusal is returned to the caller, but the validated live choice
     * still needs to be drawn; its unsaved markers retry on the next pass. */
    if ((app->booted != 0u) && (app->ui_frame.fb != NULL))
    {
        (void)den_app_draw_router(app);
    }
    return err;
}
