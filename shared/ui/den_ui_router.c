/* den_ui_router.c — the stack, the Settings rows and the accent.
 *
 * Three jobs, none of them drawing:
 *
 *   the rows    §4.7's seven, in §4.7's order, plus §5.6's accent, Repeat,
 *               ReplayGain, Brightness and the header Battery icon. The
 *               values are the first version's, and the accent row's value is
 *               the accent's name rather than a copy of it.
 *   the accent  a setting and not a colour: den_ui_frame's table holds the
 *               values, this module holds the index, and cycling is the same
 *               helper the Settings screen already exposes.
 *   the stack   four places including the root. Every push goes through one
 *               function so §4.2's rule has one place to be true and one place
 *               to be tested when it refuses.
 *
 * The dispatch is a switch on the active screen and nothing cleverer. A screen
 * the router does not own is a pointer into the caller's struct; when it is
 * NULL there is nothing to move or draw, and saying so with DEN_ERR_STATE is
 * more honest than inventing an empty screen §3.2 has not approved.
 */
#include "den_ui_router.h"

/* §4.7 row 5's cycle and the milliseconds each option means. One table serves
 * both the Centre press that advances the row and the getter the firmware's
 * timer reads, so the string a person sees and the number a timer uses cannot
 * disagree. "Always on" is 0: no timeout at all, which is also why the getter
 * can return 0 without meaning "unset". */
typedef struct den_ui_router_backlight_option
{
    const char *label;
    uint32_t ms;
} den_ui_router_backlight_option;

static const den_ui_router_backlight_option
    den_ui_router_backlight_options[] = {
        { "5 s", 5000u },
        { "15 s", 15000u },
        { "30 s", 30000u },
        { "60 s", 60000u },
        { "Always on", 0u }
    };

/* The header's count and the table are one number: a sixth option added to one
 * and not the other is a compile error, not a cycle that stops at five. */
typedef char den_ui_router_backlight_options_are_counted
    [((sizeof(den_ui_router_backlight_options) /
       sizeof(den_ui_router_backlight_options[0])) ==
      DEN_UI_ROUTER_BACKLIGHT_OPTIONS) ? 1 : -1];

/* §4.7's "Brightness" row and the PCF5063x level each label means. The levels
 * are the chip's six-bit backlight register: 0x20 is the firmware's default
 * (DEN_MAIN_LIGHT_LEVEL), and 0x3F is its maximum. */
typedef struct den_ui_router_brightness_option
{
    const char *label;
    uint8_t level;
} den_ui_router_brightness_option;

static const den_ui_router_brightness_option
    den_ui_router_brightness_options[] = {
        { "25%", 0x10u },
        { "50%", 0x20u },
        { "75%", 0x30u },
        { "100%", 0x3Fu }
    };

/* The same count rule as the backlight table: one number in two places is a
 * compile error, not a cycle that stops early. */
typedef char den_ui_router_brightness_options_are_counted
    [((sizeof(den_ui_router_brightness_options) /
       sizeof(den_ui_router_brightness_options[0])) ==
      DEN_UI_ROUTER_BRIGHTNESS_OPTIONS) ? 1 : -1];

/* §4.4's preset names, in the companion menu's order. Index 0 is Off and is
 * the absence of a name, which is why den_ui_equalizer_init leaves preset_name
 * NULL: "Off" and "nothing shown in the header" are one state, and the getter
 * maps both to 0. The other six are names the equalizer header draws. */
static const char *const den_ui_router_eq_presets[DEN_UI_ROUTER_EQ_PRESETS] = {
    "Off", "Flat", "Warm", "Rock", "Jazz", "Classical", "Vocal"
};

/* §4.7 row 7's first value: the name, the version and the licence (§15.7).
 * A build hash is appended by whoever has one. init copies this into
 * router->about_value, so every later change is a copy and not a borrowed
 * pointer. */
static const char den_ui_router_about_default[] =
    "DenPod 0.1.1 GPL-2.0-or-later";

/* §4.7 rows 1-6, the accent, Repeat, ReplayGain, Brightness and Battery icon.
 * "Equalizer" is a door and not a value, so its value is NULL; the equaliser
 * screen owns its preset name. The accent row's value is written by set_accent
 * and changes with every press. The About row's value is replaced by
 * router->about_value in init, and the Brightness row's by the brightness
 * table. */
static const den_ui_setting_row den_ui_router_rows[DEN_UI_ROUTER_ROWS] = {
    { "Album view", "Covers", 0u },
    { "Format & bitrate", "On", 0u },
    { "Equalizer", NULL, 0u },
    { "Smart shuffling", "Off", 0u },
    { "Backlight timeout", "15 s", 0u },
    { "Volume limit", "Off", 0u },
    { "About", den_ui_router_about_default, 0u },
    { "Accent colour", "Terracotta", 1u },
    { "Repeat", "Off", 0u },
    { "ReplayGain", "Off", 0u },
    { "Brightness", "50%", 0u },
    { "Battery icon", "When charging", 0u },
    { "Now Playing", "Beside cover", 0u },
    { "Progress bar", "Studio", 0u }
};

static const char *den_ui_router_repeat_label(den_ui_np_repeat repeat)
{
    switch (repeat)
    {
    case DEN_UI_NP_REPEAT_ALL:
        return "All";
    case DEN_UI_NP_REPEAT_ONE:
        return "One";
    case DEN_UI_NP_REPEAT_OFF:
    default:
        return "Off";
    }
}

static const char *den_ui_router_rg_label(den_ui_rg_mode mode)
{
    switch (mode)
    {
    case DEN_UI_RG_TRACK:
        return "Track";
    case DEN_UI_RG_ALBUM:
        return "Album";
    case DEN_UI_RG_OFF:
    default:
        return "Off";
    }
}

static uint8_t den_ui_router_screen_allowed(const den_ui_router *router,
                                            den_ui_screen screen)
{
    if (router->safe_mode == 0u)
    {
        return 1u;
    }
    switch (screen)
    {
    case DEN_UI_SCREEN_ROOT:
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

/* §4.2, in one function. A full stack is not an error to hide by overwriting
 * the top: the screen that was there is the one below the fourth, and it is
 * still the truth. The caller hears about it (DEN_ERR_STATE from show) or does
 * not (a Centre press at the deepest point simply stays put). */
static uint8_t den_ui_router_push(den_ui_router *router, den_ui_screen screen)
{
    if (router->depth >= DEN_UI_ROUTER_DEPTH)
    {
        return 0u;
    }
    if ((router->active == DEN_UI_SCREEN_ERROR)
        && (screen != DEN_UI_SCREEN_ERROR))
    {
        router->error_retry_requested = 0u;
    }
    router->stack[router->depth] = screen;
    router->depth++;
    router->active = screen;
    return 1u;
}

static uint8_t den_ui_router_is_anywhere(den_ui_screen screen)
{
    return (uint8_t)((screen == DEN_UI_SCREEN_NOW_PLAYING)
                     || (screen == DEN_UI_SCREEN_CHARGING)
                     || (screen == DEN_UI_SCREEN_SYNC)
                     || (screen == DEN_UI_SCREEN_ERROR));
}

/* Push when below the depth limit, or replace the top slot when already at
 * depth 4 so "Now playing — anywhere" (§4.3) and cable/error screens are never
 * dropped on the deepest browsing path. */
static uint8_t den_ui_router_push_or_replace(den_ui_router *router,
                                             den_ui_screen screen)
{
    if (router->depth < DEN_UI_ROUTER_DEPTH)
    {
        return den_ui_router_push(router, screen);
    }
    if ((router->active == DEN_UI_SCREEN_ERROR)
        && (screen != DEN_UI_SCREEN_ERROR))
    {
        router->error_retry_requested = 0u;
    }
    router->depth = DEN_UI_ROUTER_DEPTH;
    router->stack[DEN_UI_ROUTER_DEPTH - 1u] = screen;
    router->active = screen;
    return 1u;
}

static void den_ui_router_pop(den_ui_router *router)
{
    den_ui_screen previous = router->active;
    den_ui_screen next;

    if (router->depth <= 1u)
    {
        next = DEN_UI_SCREEN_ROOT;
        router->depth = 1u;
        router->active = next;
    }
    else
    {
        router->depth--;
        next = router->stack[router->depth - 1u];
        router->active = next;
    }
    if ((previous == DEN_UI_SCREEN_ERROR) && (next != DEN_UI_SCREEN_ERROR))
    {
        router->error_retry_requested = 0u;
    }
}

static void den_ui_router_hold(den_ui_router *router)
{
    if (router->active == DEN_UI_SCREEN_ERROR)
    {
        router->error_retry_requested = 0u;
    }
    router->depth = 1u;
    router->stack[0] = DEN_UI_SCREEN_ROOT;
    router->active = DEN_UI_SCREEN_ROOT;
    /* A hold is also the cancel of §4.1's inline sleep timer. */
    den_ui_root_press_menu(&router->root);
}

/* §4.1's rows, as §4.3 gives their screens (Games holds Recently added's
 * former row, §4.1 as amended 2026-12-11). Sleep timer does not appear: the
 * root handles it inline and never opens a screen for it. */
static den_ui_screen den_ui_router_root_target(uint8_t selected)
{
    switch ((den_ui_root_item)selected)
    {
    case DEN_UI_ROOT_ALBUMS:
        return DEN_UI_SCREEN_ALBUMS;
    case DEN_UI_ROOT_ARTISTS:
        return DEN_UI_SCREEN_ARTISTS;
    case DEN_UI_ROOT_PLAYLISTS:
        return DEN_UI_SCREEN_PLAYLISTS;
    case DEN_UI_ROOT_PODCASTS:
        return DEN_UI_SCREEN_PODCASTS;
    case DEN_UI_ROOT_AUDIOBOOKS:
        return DEN_UI_SCREEN_AUDIOBOOKS;
    case DEN_UI_ROOT_GAMES:
        return DEN_UI_SCREEN_GAMES;
    case DEN_UI_ROOT_SETTINGS:
        return DEN_UI_SCREEN_SETTINGS;
    case DEN_UI_ROOT_SLEEP:
    default:
        return DEN_UI_SCREEN_ROOT;
    }
}

/* §4.3's "Reached from" column, one level at a time. A detail opens only when
 * its state exists and the list it was reached from has a selection to open:
 * the screen it draws is the caller's, and a pointer that is NULL has no rows
 * to select. An empty list, or a selection the list's own Centre check refuses
 * (its count is 0, or the selection is past the end), has nothing to open
 * either, and Centre stays where it is rather than pushing a detail whose
 * rows belong to some earlier selection.
 *
 * The check is the source list's public press_center, asked with a NULL out
 * pointer: it validates the logical selection (count and index) and knows
 * nothing about which rows are currently loaded. That is deliberate — a valid
 * logical selection outside the loaded window (§12.8's sliding window) still
 * opens, because reloading the window for the detail is the bridge's refresh
 * job, not a reason to refuse the press. */
static den_ui_screen den_ui_router_open_target(const den_ui_router *router,
                                               den_ui_screen screen)
{
    switch (screen)
    {
    case DEN_UI_SCREEN_ALBUMS:
        return ((router->library.album_info != NULL)
                && (den_ui_albums_press_center(router->library.albums, NULL)
                    != 0u))
                   ? DEN_UI_SCREEN_ALBUM_INFO
                   : screen;
    case DEN_UI_SCREEN_ARTISTS:
        return ((router->library.artist_detail != NULL)
                && (den_ui_artists_press_center(router->library.artists, NULL)
                    != 0u))
                   ? DEN_UI_SCREEN_ARTIST_DETAIL
                   : screen;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        return ((router->library.album_info != NULL)
                && (den_ui_artist_detail_press_center(
                        router->library.artist_detail, NULL)
                    != 0u))
                   ? DEN_UI_SCREEN_ALBUM_INFO
                   : screen;
    case DEN_UI_SCREEN_PLAYLISTS:
        return ((router->library.playlist_detail != NULL)
                && (den_ui_playlists_press_center(router->library.playlists,
                                                  NULL)
                    != 0u))
                   ? DEN_UI_SCREEN_PLAYLIST_DETAIL
                   : screen;
    case DEN_UI_SCREEN_PODCASTS:
        return ((router->library.podcast_detail != NULL)
                && (den_ui_podcasts_press_center(router->library.podcasts,
                                                 NULL)
                    != 0u))
                   ? DEN_UI_SCREEN_PODCAST_DETAIL
                   : screen;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        return ((router->library.audiobook_detail != NULL)
                && (den_ui_audiobooks_press_center(
                        router->library.audiobooks, NULL)
                    != 0u))
                   ? DEN_UI_SCREEN_AUDIOBOOK_DETAIL
                   : screen;
    default:
        return screen;
    }
}

static void den_ui_router_move(den_ui_router *router, int32_t delta)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_ROOT:
        den_ui_root_move(&router->root, delta);
        break;
    case DEN_UI_SCREEN_ALBUMS:
        if (router->library.albums != NULL)
        {
            den_ui_albums_move(router->library.albums, delta);
        }
        break;
    case DEN_UI_SCREEN_ARTISTS:
        if (router->library.artists != NULL)
        {
            den_ui_artists_move(router->library.artists, delta);
        }
        break;
    case DEN_UI_SCREEN_PLAYLISTS:
        if (router->library.playlists != NULL)
        {
            den_ui_playlists_move(router->library.playlists, delta);
        }
        break;
    case DEN_UI_SCREEN_PODCASTS:
        if (router->library.podcasts != NULL)
        {
            den_ui_podcasts_move(router->library.podcasts, delta);
        }
        break;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        if (router->library.audiobooks != NULL)
        {
            den_ui_audiobooks_move(router->library.audiobooks, delta);
        }
        break;
    case DEN_UI_SCREEN_ALBUM_INFO:
        if (router->library.album_info != NULL)
        {
            den_ui_album_info_move(router->library.album_info, delta);
        }
        break;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        if (router->library.artist_detail != NULL)
        {
            den_ui_artist_detail_move(router->library.artist_detail, delta);
        }
        break;
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        if (router->library.playlist_detail != NULL)
        {
            den_ui_playlist_detail_move(router->library.playlist_detail,
                                        delta);
        }
        break;
    case DEN_UI_SCREEN_PODCAST_DETAIL:
        if (router->library.podcast_detail != NULL)
        {
            den_ui_podcast_detail_move(router->library.podcast_detail, delta);
        }
        break;
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        if (router->library.audiobook_detail != NULL)
        {
            den_ui_audiobook_detail_move(router->library.audiobook_detail,
                                         delta);
        }
        break;
    case DEN_UI_SCREEN_SETTINGS:
        den_ui_settings_move(&router->settings, delta);
        break;
    case DEN_UI_SCREEN_EQUALIZER:
        den_ui_equalizer_adjust(&router->equalizer, (int8_t)delta);
        router->equalizer.preset_name = "Custom";
        router->eq_custom_active = 1u;
        break;
    case DEN_UI_SCREEN_NOW_PLAYING:
        den_ui_now_playing_wheel(&router->now_playing, delta);
        break;
    case DEN_UI_SCREEN_GAMES:
        den_ui_games_move(&router->games, delta);
        break;
    case DEN_UI_SCREEN_GAME2048:
    case DEN_UI_SCREEN_SUDOKU:
    case DEN_UI_SCREEN_NEEDLE:
    case DEN_UI_SCREEN_TIMELINE:
    case DEN_UI_SCREEN_CHESS:
        /* Routed by game_event before ordinary navigation. */
        break;
    case DEN_UI_SCREEN_CHARGING:
    case DEN_UI_SCREEN_SYNC:
    case DEN_UI_SCREEN_ERROR:
    default:
        break;
    }
}

static uint8_t den_ui_router_str_eq(const char *a, const char *b)
{
    if ((a == NULL) || (b == NULL))
    {
        return 0u;
    }
    while ((*a != '\0') && (*b != '\0'))
    {
        if (*a != *b)
        {
            return 0u;
        }
        a++;
        b++;
    }
    return (*a == *b) ? 1u : 0u;
}

static void den_ui_router_toggle_setting(den_ui_router *router, uint32_t index)
{
    uint32_t i;

    switch (index)
    {
    case DEN_UI_ROUTER_ROW_ALBUM_VIEW:
        router->setting_rows[index].value =
            (den_ui_router_str_eq(router->setting_rows[index].value, "Covers") != 0u)
                ? "List"
                : "Covers";
        break;
    case DEN_UI_ROUTER_ROW_PLAYER_LAYOUT:
        (void)den_ui_router_set_player(router, router->now_playing.layout ^ 1u,
                                       router->now_playing.progress_style);
        break;
    case DEN_UI_ROUTER_ROW_PROGRESS:
    {
        uint8_t next = (uint8_t)(router->now_playing.progress_style + 1u);
        (void)den_ui_router_set_player(router, router->now_playing.layout,
                                       next == DEN_UI_NP_STYLE_COUNT ? 0u : next);
        break;
    }
    case DEN_UI_ROUTER_ROW_FORMAT:
        if (den_ui_router_str_eq(router->setting_rows[index].value, "On") != 0u)
        {
            router->setting_rows[index].value = "Off";
            router->now_playing.show_format = 0u;
        }
        else
        {
            router->setting_rows[index].value = "On";
            router->now_playing.show_format = 1u;
        }
        break;
    case DEN_UI_ROUTER_ROW_EQUALIZER:
        (void)den_ui_router_push(router, DEN_UI_SCREEN_EQUALIZER);
        break;
    case DEN_UI_ROUTER_ROW_SHUFFLE:
        if (den_ui_router_str_eq(router->setting_rows[index].value, "On") != 0u)
        {
            router->setting_rows[index].value = "Off";
            router->now_playing.shuffle = 0u;
        }
        else
        {
            router->setting_rows[index].value = "On";
            router->now_playing.shuffle = 1u;
        }
        break;
    case DEN_UI_ROUTER_ROW_BACKLIGHT:
        for (i = 0u; i < DEN_UI_ROUTER_BACKLIGHT_OPTIONS; i++)
        {
            if (den_ui_router_str_eq(router->setting_rows[index].value,
                                     den_ui_router_backlight_options[i].label)
                != 0u)
            {
                uint32_t next_i = (i + 1u >= DEN_UI_ROUTER_BACKLIGHT_OPTIONS)
                                      ? 0u
                                      : (i + 1u);

                router->setting_rows[index].value =
                    den_ui_router_backlight_options[next_i].label;
                return;
            }
        }
        router->setting_rows[index].value =
            den_ui_router_backlight_options[1].label;
        break;
    case DEN_UI_ROUTER_ROW_VOLUME_LIMIT:
        router->setting_rows[index].value =
            (den_ui_router_str_eq(router->setting_rows[index].value, "Off") != 0u)
                ? "On"
                : "Off";
        break;
    case DEN_UI_ROUTER_ROW_ACCENT:
    {
        /* §5.6's five accents, one press each, wrapping. The row's value
         * and the palette follow in set_accent, so the next frame is the
         * next colour and nothing else has to be repainted by hand. */
        den_ui_accent next = router->accent;

        den_ui_settings_cycle_accent(&next, 1);
        (void)den_ui_router_set_accent(router, next);
        break;
    }
    case DEN_UI_ROUTER_ROW_REPEAT:
    {
        den_ui_np_repeat cur = den_ui_router_repeat(router);
        den_ui_np_repeat next = DEN_UI_NP_REPEAT_OFF;

        if (cur == DEN_UI_NP_REPEAT_OFF)
        {
            next = DEN_UI_NP_REPEAT_ALL;
        }
        else if (cur == DEN_UI_NP_REPEAT_ALL)
        {
            next = DEN_UI_NP_REPEAT_ONE;
        }
        (void)den_ui_router_set_repeat(router, next);
        break;
    }
    case DEN_UI_ROUTER_ROW_REPLAYGAIN:
    {
        den_ui_rg_mode cur = den_ui_router_replaygain(router);
        den_ui_rg_mode next = DEN_UI_RG_OFF;

        if (cur == DEN_UI_RG_OFF)
        {
            next = DEN_UI_RG_TRACK;
        }
        else if (cur == DEN_UI_RG_TRACK)
        {
            next = DEN_UI_RG_ALBUM;
        }
        (void)den_ui_router_set_replaygain(router, next);
        break;
    }
    case DEN_UI_ROUTER_ROW_BRIGHTNESS:
    {
        /* One press is one option, wrapping: the same shape as the
         * backlight row above, and no modulo, so the no-divide rule holds
         * even for a constant divisor. */
        uint8_t next = den_ui_router_brightness_index(router);

        next = (uint8_t)((next + 1u >= DEN_UI_ROUTER_BRIGHTNESS_OPTIONS)
                             ? 0u
                             : (next + 1u));
        (void)den_ui_router_set_brightness_index(router, next);
        break;
    }
    case DEN_UI_ROUTER_ROW_BATTERY_ICON:
        (void)den_ui_router_set_battery_always_visible(
            router,
            (uint8_t)((router->battery_always_visible != 0u) ? 0u : 1u));
        break;
    case DEN_UI_ROUTER_ROW_ABOUT:
    default:
        break;
    }
}

/* Windowed detail lookup (Step 3.0): idx is the logical index a detail
 * screen's press_center returned, and the caller's array holds logical
 * indices [base, base + window). base == 0 && window == 0 is the legacy
 * full array, where local == idx, so behaviour there is unchanged. An
 * idx outside the window has no entry here and is refused. */
static uint8_t den_ui_router_window_local(uint32_t idx, uint32_t base,
                                          uint32_t window,
                                          uint32_t *out_local)
{
    uint32_t local;

    if ((out_local == NULL) || (idx < base))
    {
        return 0u;
    }
    local = idx - base;
    if ((window != 0u) && (local >= window))
    {
        return 0u;
    }
    *out_local = local;
    return 1u;
}

static void den_ui_router_center(den_ui_router *router)
{
    switch (router->active)
    {
    case DEN_UI_SCREEN_ROOT:
    {
        den_ui_root_item item = DEN_UI_ROOT_ALBUMS;
        den_ui_root_action action =
            den_ui_root_press_center(&router->root, &item);

        if (action == DEN_UI_ROOT_ACT_OPEN)
        {
            den_ui_screen target = den_ui_router_root_target((uint8_t)item);

            if ((target != DEN_UI_SCREEN_ROOT) &&
                (den_ui_router_screen_allowed(router, target) != 0u))
            {
                (void)den_ui_router_push(router, target);
            }
        }
        break;
    }
    case DEN_UI_SCREEN_SETTINGS:
    {
        uint32_t index = 0u;

        if (den_ui_settings_press_center(&router->settings, &index) == 0u)
        {
            break;
        }
        den_ui_router_toggle_setting(router, index);
        break;
    }
    case DEN_UI_SCREEN_EQUALIZER:
        den_ui_equalizer_next_band(&router->equalizer);
        break;
    case DEN_UI_SCREEN_GAMES:
    {
        router->game_options = 0u;
        router->confirm_restart = 0u;
        den_ui_screen target = (den_ui_screen)(DEN_UI_SCREEN_GAME2048 +
                                               (int)den_ui_games_selected(&router->games));

        if (den_ui_router_screen_allowed(router, target) != 0u)
        {
            (void)den_ui_router_push(router, target);
        }
        break;
    }
    case DEN_UI_SCREEN_GAME2048:
    case DEN_UI_SCREEN_SUDOKU:
    case DEN_UI_SCREEN_NEEDLE:
    case DEN_UI_SCREEN_TIMELINE:
    case DEN_UI_SCREEN_CHESS:
        /* Routed by game_event before ordinary navigation. */
        break;
    case DEN_UI_SCREEN_NOW_PLAYING:
        den_ui_now_playing_press_center(&router->now_playing);
        break;
    case DEN_UI_SCREEN_ALBUMS:
    case DEN_UI_SCREEN_ARTISTS:
    case DEN_UI_SCREEN_PLAYLISTS:
    case DEN_UI_SCREEN_PODCASTS:
    case DEN_UI_SCREEN_AUDIOBOOKS:
    case DEN_UI_SCREEN_ARTIST_DETAIL:
    {
        den_ui_screen target =
            den_ui_router_open_target(router, router->active);

        if (target != router->active)
        {
            (void)den_ui_router_push(router, target);
        }
        break;
    }
    case DEN_UI_SCREEN_ALBUM_INFO:
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
    case DEN_UI_SCREEN_PODCAST_DETAIL:
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
    {
        uint32_t idx = 0u;
        const char *title = NULL;
        const char *artist = NULL;
        const char *album = NULL;
        const char *duration = NULL;
        uint8_t cover_kind = 0u;
        uint8_t has_item = 0u;
        uint8_t set_duration = 0u;

        if ((router->active == DEN_UI_SCREEN_ALBUM_INFO)
            && (router->library.album_info != NULL)
            && (den_ui_album_info_press_center(router->library.album_info, &idx)
                != 0u))
        {
            const den_ui_album_info *info = router->library.album_info;
            uint32_t local = 0u;

            if ((info->tracks != NULL)
                && (den_ui_router_window_local(idx, info->tracks_base,
                                               info->tracks_window,
                                               &local) != 0u))
            {
                title = info->tracks[local].title;
                artist = info->meta.artist;
                album = info->meta.title;
                duration = info->tracks[local].duration;
                cover_kind = info->meta.cover_kind;
                has_item = 1u;
                set_duration = 1u;
            }
        }
        else if ((router->active == DEN_UI_SCREEN_PLAYLIST_DETAIL)
                 && (router->library.playlist_detail != NULL)
                 && (den_ui_playlist_detail_press_center(
                         router->library.playlist_detail, &idx) != 0u))
        {
            const den_ui_playlist_detail *pl = router->library.playlist_detail;
            uint32_t local = 0u;

            if ((pl->tracks != NULL)
                && (den_ui_router_window_local(idx, pl->tracks_base,
                                               pl->tracks_window,
                                               &local) != 0u))
            {
                title = pl->tracks[local].title;
                artist = pl->meta.title;
                album = pl->tracks[local].meta;
                cover_kind = pl->meta.mosaic_kinds[0];
                has_item = 1u;
            }
        }
        else if ((router->active == DEN_UI_SCREEN_PODCAST_DETAIL)
                 && (router->library.podcast_detail != NULL)
                 && (den_ui_podcast_detail_press_center(
                         router->library.podcast_detail, &idx) != 0u))
        {
            const den_ui_podcast_detail *pod = router->library.podcast_detail;
            uint32_t local = 0u;

            if ((pod->episodes != NULL)
                && (den_ui_router_window_local(idx, pod->episodes_base,
                                               pod->episodes_window,
                                               &local) != 0u))
            {
                title = pod->episodes[local].title;
                artist = pod->meta.title;
                album = pod->episodes[local].meta;
                cover_kind = pod->meta.cover_kind;
                has_item = 1u;
            }
        }
        else if ((router->active == DEN_UI_SCREEN_AUDIOBOOK_DETAIL)
                 && (router->library.audiobook_detail != NULL)
                 && (den_ui_audiobook_detail_press_center(
                         router->library.audiobook_detail, &idx) != 0u))
        {
            const den_ui_audiobook_detail *ab = router->library.audiobook_detail;
            uint32_t local = 0u;

            if ((ab->chapters != NULL)
                && (den_ui_router_window_local(idx, ab->chapters_base,
                                               ab->chapters_window,
                                               &local) != 0u))
            {
                title = ab->chapters[local].title;
                artist = ab->meta.author;
                album = ab->meta.title;
                cover_kind = ab->meta.cover_kind;
                has_item = 1u;
            }
        }
        if ((has_item != 0u)
            && (den_ui_router_push_or_replace(router, DEN_UI_SCREEN_NOW_PLAYING)
                != 0u))
        {
            router->now_playing.title = title;
            router->now_playing.artist = artist;
            router->now_playing.album = album;
            if (set_duration != 0u)
            {
                router->now_playing.duration = duration;
            }
            router->now_playing.cover_kind = cover_kind;
            router->now_playing.cover_112 = NULL;
            router->now_playing.playing = 1u;
        }
        break;
    }
    case DEN_UI_SCREEN_ERROR:
        router->error_retry_requested = 1u;
        break;
    case DEN_UI_SCREEN_CHARGING:
    case DEN_UI_SCREEN_SYNC:
    default:
        break;
    }
}

static void den_ui_router_menu(den_ui_router *router)
{
    if (router->active == DEN_UI_SCREEN_SYNC)
    {
        /* Menu does not pop out of an active sync session, mirroring the
         * root: leaving here would strand the USB device half-unbound. */
        return;
    }
    if (router->active == DEN_UI_SCREEN_SUDOKU)
    {
        /* An open entry is cancelled, not written, and Menu does not also
         * leave the game: one press, one meaning. A second press, with
         * nothing open, pops as usual below. */
        if (den_ui_sudoku_cancel_edit(&router->sudoku) != 0u)
        {
            return;
        }
    }
    if (router->active == DEN_UI_SCREEN_NOW_PLAYING)
    {
        /* §4.6: Menu leaves now playing, but first steps back through §4.4's
         * stack. The screen module owns that distinction; the router only pops
         * once the screen says it is at the first view. */
        if (den_ui_now_playing_press_menu(&router->now_playing) != 0u)
        {
            den_ui_router_pop(router);
        }
        return;
    }
    if (router->active == DEN_UI_SCREEN_ROOT)
    {
        /* §4.6: at the root Menu does nothing. The one exception is §4.1's
         * inline sleep timer, which the root screen treats as a focus step. */
        den_ui_root_press_menu(&router->root);
        return;
    }
    den_ui_router_pop(router);
}

void den_ui_router_init(den_ui_router *router)
{
    uint32_t i;

    if (router == NULL)
    {
        return;
    }

    router->active = DEN_UI_SCREEN_ROOT;
    for (i = 1u; i < DEN_UI_ROUTER_DEPTH; i++)
    {
        router->stack[i] = DEN_UI_SCREEN_ROOT;
    }
    router->stack[0] = DEN_UI_SCREEN_ROOT;
    router->depth = 1u;

    for (i = 0u; i < DEN_UI_ROUTER_ROWS; i++)
    {
        router->setting_rows[i] = den_ui_router_rows[i];
    }
    /* The About row's text is the router's, not the table's literal: the row
     * points into this router so a later set_about_value needs no second copy
     * and no borrowed pointer from a caller that has since returned. */
    (void)den_ui_router_set_about_value(router, den_ui_router_about_default);
    /* Brightness starts at 50%, index 1: written through the setter so the
     * label and the index have one source even if the row literal changes. */
    (void)den_ui_router_set_brightness_index(router, 1u);
    router->battery_percent_255 = 255u;
    router->battery_charging = 0u;
    router->battery_plugged = 0u;
    router->battery_always_visible = 0u;
    (void)den_ui_router_set_battery_always_visible(router, 0u);
    den_ui_settings_init(&router->settings, router->setting_rows,
                         DEN_UI_ROUTER_ROWS);
    router->settings.count_text = "14 items";

    /* The accent last among the owned state, because it writes the row's value
     * and the palette that draw will install. */
    router->accent = DEN_UI_ACCENT_TERRACOTTA;
    router->setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value =
        den_ui_settings_accent_name(router->accent);
    (void)den_ui_frame_palette_accent(&router->palette, router->accent);

    den_ui_root_init(&router->root);
    den_ui_game2048_init(&router->game2048, 0x9E3779B9u);
    den_ui_sudoku_init(&router->sudoku, 0u);
    router->game_options = 0u;
    router->confirm_restart = 0u;
    den_ui_games_init(&router->games);
    den_ui_chess_init(&router->chess);
    router->quiz[0].rng.state = router->quiz[1].rng.state = 0u;
    den_ui_music_reset(&router->quiz[0],0,1);
    den_ui_music_reset(&router->quiz[1],1,1);
    /* The Games rows show each game's own text; the buffers live in the
     * game states and are rewritten whenever the numbers change. */
    router->games.values[DEN_UI_GAME_2048] = router->game2048.best_text;
    router->games.values[DEN_UI_GAME_SUDOKU] = router->sudoku.value_text;
    den_ui_equalizer_init(&router->equalizer);
    den_ui_now_playing_init(&router->now_playing);
    den_ui_charging_init(&router->charging);
    den_ui_sync_init(&router->sync);
    den_ui_error_init(&router->error);

    router->eq_custom_active = 0u;
    router->safe_mode = 0u;
    router->error_retry_requested = 0u;

    router->library.albums = NULL;
    router->library.artists = NULL;
    router->library.playlists = NULL;
    router->library.podcasts = NULL;
    router->library.audiobooks = NULL;
    router->library.album_info = NULL;
    router->library.artist_detail = NULL;
    router->library.playlist_detail = NULL;
    router->library.podcast_detail = NULL;
    router->library.audiobook_detail = NULL;
}

den_err den_ui_router_set_accent(den_ui_router *router, den_ui_accent accent)
{
    den_err err;

    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    err = den_ui_frame_palette_accent(&router->palette, accent);
    if (err != DEN_OK)
    {
        return err;
    }
    router->accent = accent;
    router->setting_rows[DEN_UI_ROUTER_ROW_ACCENT].value =
        den_ui_settings_accent_name(accent);
    return DEN_OK;
}

den_ui_accent den_ui_router_accent(const den_ui_router *router)
{
    if (router == NULL)
    {
        return DEN_UI_ACCENT_TERRACOTTA;
    }
    return router->accent;
}

uint8_t den_ui_router_shuffle(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return (router->now_playing.shuffle != 0u) ? 1u : 0u;
}

den_err den_ui_router_set_shuffle(den_ui_router *router, uint8_t enabled)
{
    if ((router == NULL) || (enabled > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->now_playing.shuffle = enabled;
    router->setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value =
        (enabled != 0u) ? "On" : "Off";
    return DEN_OK;
}

den_ui_np_repeat den_ui_router_repeat(const den_ui_router *router)
{
    if (router == NULL)
    {
        return DEN_UI_NP_REPEAT_OFF;
    }
    switch ((den_ui_np_repeat)router->now_playing.repeat)
    {
    case DEN_UI_NP_REPEAT_ALL:
        return DEN_UI_NP_REPEAT_ALL;
    case DEN_UI_NP_REPEAT_ONE:
        return DEN_UI_NP_REPEAT_ONE;
    case DEN_UI_NP_REPEAT_OFF:
    default:
        return DEN_UI_NP_REPEAT_OFF;
    }
}

den_err den_ui_router_set_repeat(den_ui_router *router, den_ui_np_repeat repeat)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    switch (repeat)
    {
    case DEN_UI_NP_REPEAT_OFF:
    case DEN_UI_NP_REPEAT_ALL:
    case DEN_UI_NP_REPEAT_ONE:
        router->now_playing.repeat = (uint8_t)repeat;
        router->setting_rows[DEN_UI_ROUTER_ROW_REPEAT].value =
            den_ui_router_repeat_label(repeat);
        return DEN_OK;
    default:
        return DEN_ERR_ARGUMENT;
    }
}

uint8_t den_ui_router_volume_limit(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return (den_ui_router_str_eq(
                router->setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value,
                "On") != 0u)
               ? 1u
               : 0u;
}

den_err den_ui_router_set_volume_limit(den_ui_router *router, uint8_t enabled)
{
    if ((router == NULL) || (enabled > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value =
        (enabled != 0u) ? "On" : "Off";
    return DEN_OK;
}

uint8_t den_ui_router_eq_preset(const den_ui_router *router)
{
    uint32_t i;

    if (router == NULL)
    {
        return 0u;
    }
    for (i = 0u; i < DEN_UI_ROUTER_EQ_PRESETS; i++)
    {
        if (den_ui_router_str_eq(router->equalizer.preset_name,
                                 den_ui_router_eq_presets[i]) != 0u)
        {
            return (uint8_t)i;
        }
    }
    /* No name (Off) and a name outside the table are the same answer: the
     * equalizer is not on one of the seven presets the companion offers. */
    return 0u;
}

den_err den_ui_router_set_eq_preset(den_ui_router *router, uint8_t preset)
{
    uint32_t i;

    if ((router == NULL) || (preset >= DEN_UI_ROUTER_EQ_PRESETS))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->eq_custom_active = 0u;
    router->equalizer.preset_name =
        (preset == 0u) ? NULL : den_ui_router_eq_presets[preset];
    if (preset == 0u)
    {
        for (i = 0u; i < DEN_UI_EQ_BANDS; i++)
        {
            router->equalizer.levels_db[i] = 0;
        }
    }
    return DEN_OK;
}

uint8_t den_ui_router_album_view_list(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return (den_ui_router_str_eq(
                router->setting_rows[DEN_UI_ROUTER_ROW_ALBUM_VIEW].value,
                "List") != 0u)
               ? 1u
               : 0u;
}

den_err den_ui_router_set_album_view_list(den_ui_router *router,
                                          uint8_t is_list)
{
    if ((router == NULL) || (is_list > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_ALBUM_VIEW].value =
        (is_list != 0u) ? "List" : "Covers";
    return DEN_OK;
}

uint8_t den_ui_router_show_format(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 1u;
    }
    return (router->now_playing.show_format != 0u) ? 1u : 0u;
}

den_err den_ui_router_set_player(den_ui_router *router, uint8_t layout, uint8_t style)
{
    static const char *const layouts[] = { "Beside cover", "Sleeve" };
    static const char *const styles[] = { "Studio", "Playhead", "Waveform" };
    if (!router || layout >= DEN_UI_NP_LAYOUT_COUNT || style >= DEN_UI_NP_STYLE_COUNT)
        return DEN_ERR_ARGUMENT;
    router->now_playing.layout = layout;
    router->now_playing.progress_style = style;
    router->setting_rows[DEN_UI_ROUTER_ROW_PLAYER_LAYOUT].value = layouts[layout];
    router->setting_rows[DEN_UI_ROUTER_ROW_PROGRESS].value = styles[style];
    return DEN_OK;
}

den_err den_ui_router_set_show_format(den_ui_router *router, uint8_t enabled)
{
    if ((router == NULL) || (enabled > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->now_playing.show_format = enabled;
    router->setting_rows[DEN_UI_ROUTER_ROW_FORMAT].value =
        (enabled != 0u) ? "On" : "Off";
    return DEN_OK;
}

den_ui_rg_mode den_ui_router_replaygain(const den_ui_router *router)
{
    if (router == NULL)
    {
        return DEN_UI_RG_OFF;
    }
    if (den_ui_router_str_eq(
            router->setting_rows[DEN_UI_ROUTER_ROW_REPLAYGAIN].value,
            "Track") != 0u)
    {
        return DEN_UI_RG_TRACK;
    }
    if (den_ui_router_str_eq(
            router->setting_rows[DEN_UI_ROUTER_ROW_REPLAYGAIN].value,
            "Album") != 0u)
    {
        return DEN_UI_RG_ALBUM;
    }
    return DEN_UI_RG_OFF;
}

den_err den_ui_router_set_replaygain(den_ui_router *router,
                                       den_ui_rg_mode mode)
{
    if ((router == NULL) || ((uint32_t)mode >= (uint32_t)DEN_UI_RG_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_REPLAYGAIN].value =
        den_ui_router_rg_label(mode);
    return DEN_OK;
}

den_err den_ui_router_set_eq_custom(den_ui_router *router,
                                      const int8_t bands_db[DEN_UI_EQ_BANDS])
{
    uint32_t i;

    if ((router == NULL) || (bands_db == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    for (i = 0u; i < DEN_UI_EQ_BANDS; i++)
    {
        int8_t v = bands_db[i];
        if (v < DEN_UI_EQ_MIN_DB)
        {
            v = DEN_UI_EQ_MIN_DB;
        }
        else if (v > DEN_UI_EQ_MAX_DB)
        {
            v = DEN_UI_EQ_MAX_DB;
        }
        router->equalizer.levels_db[i] = v;
    }
    router->eq_custom_active = 1u;
    router->equalizer.preset_name = "Custom";
    return DEN_OK;
}

uint8_t den_ui_router_is_eq_custom(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return (router->eq_custom_active != 0u) ? 1u : 0u;
}

den_err den_ui_router_eq_bands(const den_ui_router *router,
                                 int8_t out_db[DEN_UI_EQ_BANDS])
{
    uint32_t i;

    if ((router == NULL) || (out_db == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    for (i = 0u; i < DEN_UI_EQ_BANDS; i++)
    {
        out_db[i] = router->equalizer.levels_db[i];
    }
    return DEN_OK;
}

den_err den_ui_router_seed_games(den_ui_router *router, uint32_t seed)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_game2048_new_game(&router->game2048, seed);
    den_ui_sudoku_new_game(&router->sudoku, seed);
    return DEN_OK;
}

void den_ui_router_set_safe_mode(den_ui_router *router, uint8_t enabled)
{
    if (router == NULL)
    {
        return;
    }
    router->safe_mode = (enabled != 0u) ? 1u : 0u;
    if ((router->safe_mode != 0u) &&
        (den_ui_router_screen_allowed(router, router->active) == 0u))
    {
        den_ui_router_hold(router);
    }
}

uint8_t den_ui_router_safe_mode(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return router->safe_mode;
}

void den_ui_router_set_ladder(den_ui_router *router, uint8_t letter)
{
    if (router == NULL)
    {
        return;
    }
    if (router->library.albums != NULL)
    {
        router->library.albums->ladder_letter = letter;
    }
    if (router->library.artists != NULL)
    {
        router->library.artists->ladder_letter = letter;
    }
    if (router->library.playlists != NULL)
    {
        router->library.playlists->ladder_letter = letter;
    }
    if (router->library.podcasts != NULL)
    {
        router->library.podcasts->ladder_letter = letter;
    }
    if (router->library.audiobooks != NULL)
    {
        router->library.audiobooks->ladder_letter = letter;
    }
}

den_err den_ui_router_set_about_value(den_ui_router *router, const char *text)
{
    uint32_t i;

    if ((router == NULL) || (text == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    /* The last byte the buffer holds is the terminator: a string that needs
     * more than DEN_UI_ROUTER_ABOUT_MAX-1 characters is refused whole, so a
     * version is never shown with its last character missing. */
    for (i = 0u; i < (DEN_UI_ROUTER_ABOUT_MAX - 1u); i++)
    {
        if (text[i] == '\0')
        {
            break;
        }
    }
    if (text[i] != '\0')
    {
        return DEN_ERR_ARGUMENT;
    }
    for (i = 0u; i < DEN_UI_ROUTER_ABOUT_MAX; i++)
    {
        router->about_value[i] = text[i];
        if (text[i] == '\0')
        {
            break;
        }
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_ABOUT].value = router->about_value;
    return DEN_OK;
}

void den_ui_router_set_volume(den_ui_router *router, uint8_t vol_255,
                              uint8_t visible)
{
    if (router == NULL)
    {
        return;
    }
    router->now_playing.volume_255 = vol_255;
    router->now_playing.volume_visible = (visible != 0u) ? 1u : 0u;
}

uint8_t den_ui_router_backlight_index(const den_ui_router *router)
{
    uint32_t i;

    if (router == NULL)
    {
        return (uint8_t)DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX;
    }
    for (i = 0u; i < DEN_UI_ROUTER_BACKLIGHT_OPTIONS; i++)
    {
        if (den_ui_router_str_eq(
                router->setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value,
                den_ui_router_backlight_options[i].label) != 0u)
        {
            return (uint8_t)i;
        }
    }
    return (uint8_t)DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX;
}

uint32_t den_ui_router_backlight_timeout_ms(const den_ui_router *router)
{
    /* A value the table does not know falls back to index DEFAULT (15 s). */
    return den_ui_router_backlight_options[den_ui_router_backlight_index(
                                               router)]
        .ms;
}

den_err den_ui_router_set_backlight_index(den_ui_router *router, uint8_t index)
{
    if ((router == NULL) || (index >= DEN_UI_ROUTER_BACKLIGHT_OPTIONS))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value =
        den_ui_router_backlight_options[index].label;
    return DEN_OK;
}

uint8_t den_ui_router_brightness_index(const den_ui_router *router)
{
    uint32_t i;

    if (router == NULL)
    {
        return 1u;
    }
    for (i = 0u; i < DEN_UI_ROUTER_BRIGHTNESS_OPTIONS; i++)
    {
        if (den_ui_router_str_eq(
                router->setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value,
                den_ui_router_brightness_options[i].label) != 0u)
        {
            return (uint8_t)i;
        }
    }
    /* A row outside the table is the initial 50%, not an invented level. */
    return 1u;
}

den_err den_ui_router_set_brightness_index(den_ui_router *router, uint8_t index)
{
    if ((router == NULL) || (index >= DEN_UI_ROUTER_BRIGHTNESS_OPTIONS))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value =
        den_ui_router_brightness_options[index].label;
    return DEN_OK;
}

uint8_t den_ui_router_brightness_level(const den_ui_router *router)
{
    uint8_t index;

    if (router == NULL)
    {
        return 0x20u;
    }
    index = den_ui_router_brightness_index(router);
    return den_ui_router_brightness_options[index].level;
}

den_err den_ui_router_set_battery(den_ui_router *router,
                                  uint8_t percent_255, uint8_t charging,
                                  uint8_t plugged)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    router->battery_percent_255 = percent_255;
    router->battery_charging = (charging != 0u) ? 1u : 0u;
    router->battery_plugged = (plugged != 0u) ? 1u : 0u;
    return DEN_OK;
}

uint8_t den_ui_router_battery_always_visible(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    return (router->battery_always_visible != 0u) ? 1u : 0u;
}

den_err den_ui_router_set_battery_always_visible(den_ui_router *router,
                                                 uint8_t always_visible)
{
    if ((router == NULL) || (always_visible > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->battery_always_visible = always_visible;
    router->setting_rows[DEN_UI_ROUTER_ROW_BATTERY_ICON].value =
        (always_visible != 0u) ? "Always" : "When charging";
    return DEN_OK;
}

uint32_t den_ui_router_sleep_minutes(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0u;
    }
    if (router->root.sleep_active >= (uint8_t)DEN_UI_SLEEP_ALBUM)
    {
        return 0u;
    }
    return 10u * (uint32_t)router->root.sleep_active;
}

den_ui_root_sleep den_ui_router_sleep_mode(const den_ui_router *router)
{
    if ((router == NULL)
        || (router->root.sleep_active >= (uint8_t)DEN_UI_ROOT_SLEEP_COUNT))
    {
        return DEN_UI_SLEEP_OFF;
    }
    return (den_ui_root_sleep)router->root.sleep_active;
}

den_err den_ui_router_set_sleep_mode(den_ui_router *router,
                                     den_ui_root_sleep mode)
{
    if ((router == NULL) || ((uint32_t)mode >= DEN_UI_ROOT_SLEEP_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_root_set_sleep(&router->root, mode);
    return DEN_OK;
}

den_err den_ui_router_set_sleep_minutes(den_ui_router *router,
                                        uint8_t minutes)
{
    den_ui_root_sleep mode;

    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    /* Legacy v0.1.1 presets use the shorter neighbouring option. */
    if ((minutes == 15u) || (minutes == 45u))
    {
        minutes = (uint8_t)(minutes - 5u);
    }
    for (mode = DEN_UI_SLEEP_OFF; mode < DEN_UI_SLEEP_ALBUM; mode++)
    {
        if (10u * (uint32_t)mode == minutes)
        {
            break;
        }
    }
    if (mode == DEN_UI_SLEEP_ALBUM)
    {
        return DEN_ERR_ARGUMENT;
    }
    den_ui_root_set_sleep(&router->root, mode);
    return DEN_OK;
}

void den_ui_router_clear_sleep(den_ui_router *router)
{
    if (router == NULL)
    {
        return;
    }
    router->root.sleep_active = (uint8_t)DEN_UI_SLEEP_OFF;
    router->root.sleep_cursor = (uint8_t)DEN_UI_SLEEP_OFF;
    router->root.sleep_first = 0u;
}

uint8_t den_ui_router_take_error_retry(den_ui_router *router)
{
    uint8_t requested;

    if (router == NULL)
    {
        return 0u;
    }
    requested = (router->error_retry_requested != 0u) ? 1u : 0u;
    router->error_retry_requested = 0u;
    return requested;
}

den_err den_ui_router_show(den_ui_router *router, den_ui_screen screen)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (((uint32_t)screen >= (uint32_t)DEN_UI_SCREEN_COUNT) || ((uint32_t)screen == 11u))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (screen != router->active)
    {
        router->game_options = 0u;
        router->confirm_restart = 0u;
    }
    if (screen == DEN_UI_SCREEN_ROOT)
    {
        den_ui_router_hold(router);
        return DEN_OK;
    }
    if (screen == router->active)
    {
        return DEN_OK;
    }
    if (den_ui_router_screen_allowed(router, screen) == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (den_ui_router_is_anywhere(screen) != 0u)
    {
        if (den_ui_router_push_or_replace(router, screen) == 0u)
        {
            return DEN_ERR_STATE;
        }
        return DEN_OK;
    }
    if (den_ui_router_push(router, screen) == 0u)
    {
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

static int is_game(den_ui_screen screen)
{
    return screen >= DEN_UI_SCREEN_GAME2048 && screen <= DEN_UI_SCREEN_TIMELINE;
}

static void game_reset(den_ui_router *r, int fresh)
{
    if (r->active == DEN_UI_SCREEN_GAME2048)
    {
        den_ui_game2048 *g = &r->game2048;
        den_ui_game2048_new_game(g, fresh ? den_ui_game_rng_next(&g->rng) : g->opening_seed);
    }
    else if (r->active == DEN_UI_SCREEN_SUDOKU)
    {
        den_ui_sudoku_new_game(&r->sudoku, (uint32_t)r->sudoku.puzzle + (fresh ? 1u : 0u));
    }
    else if (r->active == DEN_UI_SCREEN_CHESS)
    {
        den_ui_chess_reset(&r->chess);
    }
    else
    {
        int timeline = r->active == DEN_UI_SCREEN_TIMELINE;
        den_ui_music_reset(&r->quiz[timeline], timeline, fresh);
    }
}

static uint8_t option_count(const den_ui_router *r)
{
    return (r->active == DEN_UI_SCREEN_NEEDLE || r->active == DEN_UI_SCREEN_TIMELINE) ? 4u
                                                                                      : 6u;
}

static void game_event(den_ui_router *r, den_ui_input_event event)
{
    int sudoku = r->active == DEN_UI_SCREEN_SUDOKU;
    int chess = r->active == DEN_UI_SCREEN_CHESS;
    int tiles = r->active == DEN_UI_SCREEN_GAME2048;
    den_ui_chess *c = &r->chess;
    den_ui_music_game *q = &r->quiz[r->active == DEN_UI_SCREEN_TIMELINE];
    uint8_t *row = &r->game_options;
    int delta = (event == DEN_UI_INPUT_DOWN) - (event == DEN_UI_INPUT_UP);

    if (event == DEN_UI_INPUT_MENU_HOLD)
    {
        *row = r->confirm_restart = 0u;
        den_ui_router_hold(r);
        return;
    }
    if (*row)
    {
        if (chess && (event == DEN_UI_INPUT_PREV || event == DEN_UI_INPUT_NEXT))
            delta = event == DEN_UI_INPUT_NEXT ? 1 : -1;
        if (event != DEN_UI_INPUT_CENTER)
            r->confirm_restart = 0u;
        if (event == DEN_UI_INPUT_MENU)
            *row = 0u;
        else if (delta > 0 && *row < option_count(r))
            (*row)++;
        else if (delta < 0 && *row > 1u)
            (*row)--;
        else if (event == DEN_UI_INPUT_CENTER)
        {
            switch (*row)
            {
            case 2:
            case 3:
                if (!r->confirm_restart)
                {
                    r->confirm_restart = 1u;
                    return;
                }
                game_reset(r, *row == 3u);
                r->confirm_restart = 0u;
                break;
            case 4:
                if (sudoku)
                    (void)den_ui_sudoku_cancel_edit(&r->sudoku);
                if (chess)
                {
                    c->from = 64u;
                    c->promotion = 0u;
                }
                den_ui_router_pop(r);
                break;
            case 5:
                if (sudoku)
                    r->sudoku.still ^= 1u;
                else if (chess)
                {
                    c->pos.mode = c->pos.mode == 2u ? 0u : (uint8_t)(c->pos.mode + 1u);
                    c->from = 64u;
                    c->promotion = c->scan = 0u;
                    c->best = -100000;
                    c->dirty = 1u;
                }
                else
                    r->game2048.still ^= 1u;
                return;
            case 6:
                if (sudoku)
                    r->sudoku.hide_conflicts ^= 1u;
                else if (chess)
                {
                    c->hints ^= 1u;
                    c->dirty = 1u;
                }
                else
                    r->game2048.monochrome ^= 1u;
                return;
            default:
                break;
            }
            *row = 0u;
        }
        return;
    }
    if (event == DEN_UI_INPUT_CENTER_HOLD || (!tiles && !chess && event == DEN_UI_INPUT_PLAY_PAUSE) ||
        (event == DEN_UI_INPUT_CENTER &&
         ((tiles && (!r->game2048.won || r->game2048.over)) || (sudoku && r->sudoku.solved) ||
          (chess && c->result) ||
          (!tiles && !chess && !sudoku && q->save.stage == DEN_QUIZ_COMPLETE))))
    {
        r->game2048.motion = r->sudoku.motion = 0u;
        *row = 1u;
        return;
    }
    if (tiles)
    {
        if (event == DEN_UI_INPUT_CENTER)
            den_ui_game2048_press_center(&r->game2048);
        else if (!r->game2048.won)
        {
            den_ui_2048_dir dir;
            switch (event)
            {
            case DEN_UI_INPUT_MENU:
                dir = DEN_UI_2048_UP;
                break;
            case DEN_UI_INPUT_PLAY_PAUSE:
                dir = DEN_UI_2048_DOWN;
                break;
            case DEN_UI_INPUT_PREV:
                dir = DEN_UI_2048_LEFT;
                break;
            case DEN_UI_INPUT_NEXT:
                dir = DEN_UI_2048_RIGHT;
                break;
            default:
                return;
            }
            (void)den_ui_game2048_move(&r->game2048, dir);
        }
    }
    else if (chess)
    {
        if (event == DEN_UI_INPUT_CENTER)
            den_ui_chess_choose(c);
        else if (event == DEN_UI_INPUT_MENU || event == DEN_UI_INPUT_PLAY_PAUSE)
            den_ui_chess_step(c, 0, event == DEN_UI_INPUT_MENU ? -1 : 1);
        else if (event == DEN_UI_INPUT_PREV || event == DEN_UI_INPUT_NEXT)
            den_ui_chess_step(c, event == DEN_UI_INPUT_PREV ? -1 : 1, 0);
    }
    else if (event == DEN_UI_INPUT_MENU)
        den_ui_router_menu(r);
    else if (sudoku)
    {
        if (event == DEN_UI_INPUT_CENTER)
            den_ui_sudoku_press_center(&r->sudoku);
        else if (delta)
            den_ui_sudoku_wheel(&r->sudoku, delta);
    }
    else
    {
        if (event == DEN_UI_INPUT_CENTER)
            den_ui_music_choose(q);
        else if (delta)
            den_ui_music_turn(q, delta);
        else if (event == DEN_UI_INPUT_NEXT && !q->save.timeline &&
                 q->save.stage == DEN_QUIZ_READY)
            q->request = 1u;
    }
}

static den_err draw_game_options(den_ui_frame *frame, const den_ui_router *r)
{
    static const char *const titles[] = {"2048", "Sudoku", "Needle Drop", "Chess",
                                         "Music Timeline"};
    static const char *const modes[] = {"Two players", "Easy", "Normal"};
    int sudoku = r->active == DEN_UI_SCREEN_SUDOKU;
    int chess = r->active == DEN_UI_SCREEN_CHESS;
    const char *names[] = {"Resume",
                           "Restart",
                           "New game",
                           "Back to Games",
                           chess ? "Opponent" : "Animations",
                           chess    ? "Legal moves"
                           : sudoku ? "Show conflicts"
                                    : "Accent tiles"};
    uint32_t i;
    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    den_ui_albums_draw_header(frame, titles[r->active - DEN_UI_SCREEN_GAME2048], "Options",
                              DEN_UI_ROOM_QUIET);
    for (i = 0u; i < option_count(r); i++)
    {
        uint16_t y = (uint16_t)(56u + 27u * i);
        int selected = r->game_options == i + 1u;
        if (selected)
        {
            den_ui_rect mark = {0u, (uint16_t)(y - 14u), 3u, 18u};
            (void)den_ui_fill(frame, mark, DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12u, (int16_t)y, names[i],
                               selected ? DEN_UI_ACCENT : DEN_UI_INK);
        if (i >= 4u)
        {
            int off = i == 4u  ? (sudoku ? r->sudoku.still : r->game2048.still)
                      : chess  ? !r->chess.hints
                      : sudoku ? r->sudoku.hide_conflicts
                               : r->game2048.monochrome;
            const char *value =
                (chess && i == 4u) ? modes[r->chess.pos.mode] : (off ? "Off" : "On");
            (void)den_ui_type_draw(frame, DEN_UI_INFO,
                                   (uint16_t)(308u - den_ui_type_width(DEN_UI_INFO, value)),
                                   (int16_t)y, value, DEN_UI_MUTED);
        }
    }
    den_ui_type_draw_centered(frame, DEN_UI_META, 228,
                              r->confirm_restart ? "Centre confirms   ·   Menu cancels"
                              : chess ? "Prev / Next choose   ·   Centre selects"
                                      : "Wheel chooses   ·   Centre selects",
                              DEN_UI_MUTED);
    return DEN_OK;
}

den_err den_ui_router_handle_event(den_ui_router *router,
                                   den_ui_input_event event)
{
    if (router == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    if (is_game(router->active))
    {
        if ((uint32_t)event >= DEN_UI_INPUT_COUNT)
            return DEN_ERR_ARGUMENT;
        game_event(router, event);
        return DEN_OK;
    }

    switch (event)
    {
    case DEN_UI_INPUT_WHEEL_CCW:
        den_ui_router_move(router, -1);
        break;
    case DEN_UI_INPUT_WHEEL_CW:
        den_ui_router_move(router, 1);
        break;
    case DEN_UI_INPUT_CENTER:
        den_ui_router_center(router);
        break;
    case DEN_UI_INPUT_MENU:
        den_ui_router_menu(router);
        break;
    case DEN_UI_INPUT_MENU_HOLD:
        den_ui_router_hold(router);
        break;
    case DEN_UI_INPUT_PLAY_PAUSE:
        /* §4.6: pause without leaving the screen. Which row is playing belongs
         * to the model; the flag here is only what the screen draws. */
        router->now_playing.playing =
            (uint8_t)((router->now_playing.playing != 0u) ? 0u : 1u);
        break;
    case DEN_UI_INPUT_PLAY_HOLD:
        if ((router->active != DEN_UI_SCREEN_NOW_PLAYING) &&
            (router->active != DEN_UI_SCREEN_CHARGING) &&
            (router->active != DEN_UI_SCREEN_SYNC) &&
            (router->active != DEN_UI_SCREEN_ERROR))
        {
            (void)den_ui_router_push_or_replace(router,
                                                DEN_UI_SCREEN_NOW_PLAYING);
        }
        break;
    case DEN_UI_INPUT_CENTER_HOLD:
    case DEN_UI_INPUT_PREV:
    case DEN_UI_INPUT_NEXT:
    case DEN_UI_INPUT_COUNT:
    default:
        break;
    }
    return DEN_OK;
}

den_err den_ui_router_draw(den_ui_frame *frame, const den_ui_router *router)
{
    den_ui_screen active;

    if ((frame == NULL) || (router == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }

    /* One palette for every screen: §5.6's accent is a setting and the setting
     * is the router's, so the screen never has to know the accent changed.
     * Installed directly on the caller's frame, so its palette pointer and
     * fill counters update exactly as den_ui_router_draw's contract promises.
     * `plugged` alone (100% on a wall adapter) shows the icon without the
     * active-charging bolt; only `charging` drives the bolt. The battery is
     * owned by Charging and forbidden on Now Playing (§4.4, all views) and on
     * the Sync and Error system screens; list/header screens may show it. */
    active = router->active;
    frame->battery_visible =
        (uint8_t)((active != DEN_UI_SCREEN_CHARGING)
                  && (active != DEN_UI_SCREEN_NOW_PLAYING)
                  && (active != DEN_UI_SCREEN_SYNC)
                  && (active != DEN_UI_SCREEN_ERROR)
                  && ((router->battery_always_visible != 0u)
                      || (router->battery_plugged != 0u)
                      || (router->battery_charging != 0u)));
    frame->battery_percent_255 = router->battery_percent_255;
    frame->battery_charging =
        (router->battery_charging != 0u) ? 1u : 0u;
    den_ui_frame_set_palette(frame, &router->palette);

    if ((router->game_options != 0u) &&
        is_game(active))
        return draw_game_options(frame, router);

    switch (router->active)
    {
    case DEN_UI_SCREEN_ROOT:
        return den_ui_root_draw(frame, &router->root);

    case DEN_UI_SCREEN_ALBUMS:
        if (router->library.albums == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_albums_draw(frame, router->library.albums);

    case DEN_UI_SCREEN_ARTISTS:
        if (router->library.artists == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_artists_draw(frame, router->library.artists);

    case DEN_UI_SCREEN_PLAYLISTS:
        if (router->library.playlists == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_playlists_draw(frame, router->library.playlists);

    case DEN_UI_SCREEN_PODCASTS:
        if (router->library.podcasts == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_podcasts_draw(frame, router->library.podcasts);

    case DEN_UI_SCREEN_AUDIOBOOKS:
        if (router->library.audiobooks == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_audiobooks_draw(frame, router->library.audiobooks);

    case DEN_UI_SCREEN_ALBUM_INFO:
        if (router->library.album_info == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_album_info_draw(frame, router->library.album_info);

    case DEN_UI_SCREEN_ARTIST_DETAIL:
        if (router->library.artist_detail == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_artist_detail_draw(frame,
                                          router->library.artist_detail);

    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        if (router->library.playlist_detail == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_playlist_detail_draw(frame,
                                           router->library.playlist_detail);

    case DEN_UI_SCREEN_PODCAST_DETAIL:
        if (router->library.podcast_detail == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_podcast_detail_draw(frame,
                                          router->library.podcast_detail);

    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        if (router->library.audiobook_detail == NULL)
        {
            return DEN_ERR_STATE;
        }
        return den_ui_audiobook_detail_draw(frame,
                                            router->library.audiobook_detail);

    case DEN_UI_SCREEN_SETTINGS:
        return den_ui_settings_draw(frame, &router->settings);

    case DEN_UI_SCREEN_EQUALIZER:
        return den_ui_equalizer_draw(frame, &router->equalizer);

    case DEN_UI_SCREEN_NOW_PLAYING:
        return den_ui_now_playing_draw(frame, &router->now_playing);

    case DEN_UI_SCREEN_CHARGING:
        return den_ui_charging_draw(frame, &router->charging);

    case DEN_UI_SCREEN_SYNC:
        return den_ui_sync_draw(frame, &router->sync);

    case DEN_UI_SCREEN_ERROR:
        return den_ui_error_draw(frame, &router->error);

    case DEN_UI_SCREEN_GAMES:
    {
        den_ui_games list = router->games;
        const den_ui_chess *c = &router->chess;
        uint32_t i;
        list.values[DEN_UI_GAME_CHESS] = c->result ? "Finished" :
            (c->pos.side || c->pos.quiet || c->pos.rights != 15u || c->last_to != 64u)
            ? "Continue" : c->pos.mode ? "vs iPod" : "Two players";
        for (i = 0u; i < 2u; ++i)
        {
            const den_quiz_save *s = &router->quiz[i].save;
            list.values[i ? DEN_UI_GAME_TIMELINE : DEN_UI_GAME_NEEDLE] =
                s->stage == DEN_QUIZ_COMPLETE ? "Finished" :
                (s->stage == DEN_QUIZ_READY || s->stage == DEN_QUIZ_REVEAL)
                ? "Continue" : i ? "By year" : "5 seconds";
        }
        return den_ui_games_draw(frame, &list);
    }

    case DEN_UI_SCREEN_CHESS:
        return den_ui_chess_draw(frame,&router->chess);
    case DEN_UI_SCREEN_NEEDLE:
    case DEN_UI_SCREEN_TIMELINE:
        return den_ui_music_draw(frame,&router->quiz[router->active==DEN_UI_SCREEN_TIMELINE]);
    case DEN_UI_SCREEN_GAME2048:
        return den_ui_game2048_draw(frame, &router->game2048);

    case DEN_UI_SCREEN_SUDOKU:
        return den_ui_sudoku_draw(frame, &router->sudoku);

    case DEN_UI_SCREEN_COUNT:
    default:
        return DEN_ERR_STATE;
    }
}
