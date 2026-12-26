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
    "DenPod 0.1.2 Fix-1 GPL-2.0-or-later";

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

static const den_ui_setting_row sections[] = {
    {"Audio", "5", 0}, {"Customisation", "5", 0},
    {"System information", "3", 0}, {"Other Settings", "3", 0}
};
static const uint8_t group_size[] = {4,5,5,3,3};
static const uint8_t groups[][5] = {
    {2,5,9,3,8}, {0,1,7,12,13}, {6,6,6}, {4,10,11}
};

static den_err grouped_settings(den_ui_frame *frame, const den_ui_router *r)
{
    den_ui_settings view = r->settings;
    den_ui_setting_row rows[5];
    unsigned i, group = r->category;
    view.first = 0u;
    view.count = group_size[group];
    view.selected = r->category_row;
    view.rows = sections;
    view.heading = "Settings";
    view.count_text = NULL;
    if (group == 3u)
    {
        char charge[12];
        den_ui_games_fmt_u32(charge,sizeof charge,((unsigned)r->battery_percent_255*100u+128u)>>8);
        rows[0] = r->setting_rows[DEN_UI_ROUTER_ROW_ABOUT];
        rows[1] = (den_ui_setting_row){"Battery (%)",charge,0};
        rows[2] = (den_ui_setting_row){"Power",r->battery_charging ? "Charging" :
                                       r->battery_plugged ? "Connected" : "Battery",0};
        view.heading = sections[2].label;
        view.rows = rows;
        view.count = 3u;
        return den_ui_settings_draw(frame,&view);
    }
    if (group)
    {
        for (i = 0; i < view.count; ++i)
        {
            unsigned key = groups[group-1][i];
            rows[i] = r->setting_rows[key];
            if (key==DEN_UI_ROUTER_ROW_FORMAT || key==DEN_UI_ROUTER_ROW_VOLUME_LIMIT ||
                key==DEN_UI_ROUTER_ROW_SHUFFLE)
                view.switches |= (uint8_t)(1u<<i);
        }
        view.heading = sections[group-1].label;
        view.rows = rows;
    }
    return den_ui_settings_draw(frame, &view);
}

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
    if (screen == DEN_UI_SCREEN_SETTINGS)
        router->category = router->category_row = 0u;
    if (screen == DEN_UI_SCREEN_GAMES)
    {
        router->extras_page = 0u;
        router->similar_open = 0u;
    }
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

enum {
    EXTRAS_PROFILE = 1, EXTRAS_JOURNEY, EXTRAS_LISTENING,
    EXTRAS_DURATION, EXTRAS_ROOMS, EXTRAS_MOOD
};

enum {
    LISTEN_BLIND, LISTEN_PREMIERE, LISTEN_DURATION, LISTEN_PIN, LISTEN_ROOMS,
    LISTEN_MOOD,
    LISTEN_COUNT
};

static const char *const room_names[] = {"Default", "Late Night", "On the Road"};

static void move_listening(den_ui_router *r, int32_t delta)
{
    int32_t first = 0;
    int32_t last;
    int32_t step = 1;
    uint8_t *selected;

    switch (r->extras_page)
    {
    case EXTRAS_LISTENING:
        selected = &r->listening_selected;
        last = LISTEN_COUNT - 1;
        break;
    case EXTRAS_DURATION:
        selected = &r->duration_minutes;
        first = 15;
        last = 120;
        step = 5;
        break;
    case EXTRAS_ROOMS:
        selected = &r->room_selected;
        last = (int32_t)(sizeof room_names / sizeof room_names[0]) - 1;
        break;
    case EXTRAS_MOOD:
        r->mood_selected = (uint8_t)(((uint32_t)r->mood_selected
            + (uint32_t)delta) & (DEN_UI_MOOD_DIRECTIONS - 1u));
        r->listening_status = NULL;
        return;
    default:
        return;
    }

    int32_t next = (int32_t)*selected + delta * step;
    if (next < first)
        next = first;
    if (next > last)
        next = last;
    *selected = (uint8_t)next;
    r->listening_status = NULL;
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
        if (delta > 0 && router->category_row + 1u < group_size[router->category])
            ++router->category_row;
        else if (delta < 0 && router->category_row)
            --router->category_row;
        if (router->category)
            den_ui_settings_select(&router->settings, groups[router->category-1][router->category_row]);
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
        if (!router->extras_page)
        {
            if (delta > 0 && router->games.selected + 1u < DEN_UI_EXTRAS_ROWS)
                ++router->games.selected;
            else if (delta < 0 && router->games.selected)
                --router->games.selected;
        }
        else if (router->extras_page == 1u && router->similar_open != 0u &&
                 router->similar_count > 0u)
        {
            uint32_t total = (uint32_t)router->similar_count + 1u;
            int32_t next = (int32_t)router->similar_selected + delta;
            if (next < 0) next = 0;
            if ((uint32_t)next >= total) next = (int32_t)(total - 1u);
            router->similar_selected = (uint8_t)next;
            if (router->similar_selected < router->similar_first)
                router->similar_first = router->similar_selected;
            if ((uint32_t)(router->similar_selected - router->similar_first)
                >= DEN_UI_SIMILAR_ROWS)
            {
                router->similar_first =
                    (uint8_t)((router->similar_selected - DEN_UI_SIMILAR_ROWS) + 1u);
            }
        }
        else
            move_listening(router, delta);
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

void den_ui_router_set_blind_mode(den_ui_router *router, uint8_t enabled)
{
    if (router != NULL && router->now_playing.blind_mode != (enabled != 0u))
    {
        router->now_playing.blind_mode = (uint8_t)(enabled != 0u);
        router->now_playing.blind_revealed = 0u;
    }
}

den_ui_listening_action den_ui_router_take_listening_action(
    den_ui_router *router, uint8_t *argument)
{
    if (router == NULL)
        return DEN_UI_LISTENING_NONE;
    den_ui_listening_action action = router->listening_action;
    router->listening_action = DEN_UI_LISTENING_NONE;
    if (argument != NULL)
        *argument = action == DEN_UI_LISTENING_DURATION ? router->duration_minutes :
                    action == DEN_UI_LISTENING_ROOM ? router->room_selected :
                    action == DEN_UI_LISTENING_MOOD ? router->mood_selected : 0u;
    return action;
}

static void center_listening(den_ui_router *r)
{
    r->listening_status = NULL;
    if (r->extras_page == EXTRAS_DURATION)
        r->listening_action = DEN_UI_LISTENING_DURATION;
    else if (r->extras_page == EXTRAS_ROOMS)
        r->listening_action = DEN_UI_LISTENING_ROOM;
    else if (r->extras_page == EXTRAS_MOOD)
        r->listening_action = DEN_UI_LISTENING_MOOD;
    else if (r->extras_page == EXTRAS_LISTENING)
    {
        switch (r->listening_selected)
        {
        case LISTEN_BLIND:
            den_ui_router_set_blind_mode(r, (uint8_t)!r->now_playing.blind_mode);
            break;
        case LISTEN_PREMIERE:
            r->listening_action = DEN_UI_LISTENING_PREMIERE;
            break;
        case LISTEN_DURATION:
            r->extras_page = EXTRAS_DURATION;
            break;
        case LISTEN_PIN:
            r->listening_action = DEN_UI_LISTENING_PIN;
            break;
        case LISTEN_ROOMS:
            r->room_selected = r->room_active;
            r->extras_page = EXTRAS_ROOMS;
            break;
        case LISTEN_MOOD:
            r->extras_page = EXTRAS_MOOD;
            break;
        default:
            break;
        }
    }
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
        uint32_t index;
        if (!router->category)
        {
            router->category = (uint8_t)(router->category_row + 1u);
            router->category_row = 0u;
            den_ui_settings_select(&router->settings, groups[router->category-1][0]);
            break;
        }
        if (router->category == 3u) break;
        index = groups[router->category-1][router->category_row];
        den_ui_router_toggle_setting(router, index);
        break;
    }
    case DEN_UI_SCREEN_EQUALIZER:
        den_ui_equalizer_next_band(&router->equalizer);
        break;
    case DEN_UI_SCREEN_GAMES:
    {
        if (router->extras_page == 1u)
        {
            if (router->similar_open == 0u)
            {
                if ((router->similar_count > 0u) && (router->similar_items != NULL))
                {
                    router->similar_open = 1u;
                    router->similar_selected = 0u;
                    router->similar_first = 0u;
                }
            }
            else if ((router->similar_count > 0u) && (router->similar_items != NULL))
            {
                uint8_t start = (router->similar_selected > 0u)
                                    ? (uint8_t)(router->similar_selected - 1u)
                                    : 0u;
                if (start >= router->similar_count)
                {
                    start = 0u;
                }
                router->similar_play_index = start;
                router->similar_play_pending = 1u;
                router->similar_open = 0u;
                router->extras_page = 0u;
                (void)den_ui_router_push_or_replace(router,
                                                    DEN_UI_SCREEN_NOW_PLAYING);
            }
            break;
        }
        if (router->extras_page != 0u)
        {
            center_listening(router);
            break;
        }
        if (router->games.selected >= 5u)
        {
            router->extras_page = (uint8_t)(router->games.selected - 4u);
            router->similar_open = 0u;
            router->listening_status = NULL;
            break;
        }
        router->history_open = 0u;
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
    if (router->active == DEN_UI_SCREEN_SETTINGS && router->category)
    {
        router->category_row = (uint8_t)(router->category - 1u);
        router->category = 0u;
        return;
    }
    if (router->active == DEN_UI_SCREEN_GAMES && router->extras_page)
    {
        if (router->extras_page == 1u && router->similar_open != 0u)
        {
            router->similar_open = 0u;
            return;
        }
        router->extras_page = router->extras_page >= EXTRAS_DURATION ?
                              EXTRAS_LISTENING : 0u;
        router->listening_status = NULL;
        return;
    }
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
    router->category = router->category_row = router->extras_page = 0u;
    router->history_index = router->history_open = router->rounds_dirty = router->journey_count = 0u;
    router->similar_items = NULL;
    router->similar_count = 0u;
    router->similar_open = 0u;
    router->similar_selected = 0u;
    router->similar_first = 0u;
    router->similar_play_pending = 0u;
    router->similar_play_index = 0u;
    router->listening_selected = LISTEN_BLIND;
    router->duration_minutes = 60u;
    router->room_selected = 0u;
    router->room_active = 0u;
    router->listening_action = DEN_UI_LISTENING_NONE;
    router->mood_selected = 0u;
    router->listening_status = NULL;
    for (i = 0u; i < 5u; ++i)
    {
        uint32_t j;
        for (j=0;j<3;j++) for (unsigned k=0;k<3;k++) router->recent[i][j][k]=0;
        for (j=0;j<5;j++) for (unsigned k=0;k<3;k++) for (unsigned a=0;a<3;a++)
            router->replay[i][j][k][a]=0;
        for (j = 0u; j < 5u; ++j)
        {
            unsigned k;
            for (k=0;k<6;k++) router->rounds[i][j][k]=0u;
        }
    }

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
        router->history_open = 0u;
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

/* A resumed game is still the same round. Archive only when its saved
 * position is replaced, keeping the current game visible separately. */
static void round_summary(const den_ui_router *r, uint8_t row[6])
{
    unsigned i;
    uint32_t score = 0;
    row[0] = 1u;
    row[1] = 0u;
    if (r->active == DEN_UI_SCREEN_GAME2048)
    {
        score = r->game2048.score;
        row[1] = r->game2048.won ? 1u : r->game2048.over ? 2u : 0u;
    }
    else if (r->active == DEN_UI_SCREEN_SUDOKU)
    {
        score = r->sudoku.puzzle + 1u;
        row[1] = r->sudoku.solved;
    }
    else if (r->active == DEN_UI_SCREEN_CHESS)
        row[1] = r->chess.result == 1u ? (r->chess.pos.side ? 3u : 4u) :
                 r->chess.result ? 5u : 0u;
    else
    {
        const den_quiz_save *s = &r->quiz[r->active == DEN_UI_SCREEN_TIMELINE].save;
        score = s->score;
        row[1] = s->stage == DEN_QUIZ_COMPLETE ? 6u : 0u;
    }
    for (i=0;i<4;i++) row[2+i]=(uint8_t)(score>>(i*8u));
}

static void remember_action(den_ui_router *r,uint8_t from,uint8_t to,uint8_t value)
{
    uint8_t (*a)[3] = r->recent[r->active-DEN_UI_SCREEN_GAME2048];
    for (unsigned k=0;k<3;k++) { a[0][k]=a[1][k]; a[1][k]=a[2][k]; }
    a[2][0]=(uint8_t)(from+1u);
    a[2][1]=to;
    a[2][2]=value;
}

int den_ui_router_chess_tick(den_ui_router *r)
{
    if (!den_ui_chess_tick(&r->chess)) return 0;
    if (r->chess.last_to < 64)
        remember_action(r,r->chess.last_from,r->chess.last_to,
                        (uint8_t)r->chess.pos.board[r->chess.last_to]);
    return 1;
}

static void archive_round(den_ui_router *r, int restart)
{
    uint8_t (*rows)[6] = r->rounds[r->active-DEN_UI_SCREEN_GAME2048];
    unsigned i,j;
    for (i=4;i;i--)
        for (j=0;j<6;j++) rows[i][j]=rows[i-1][j];
    unsigned game = (unsigned)r->active-DEN_UI_SCREEN_GAME2048;
    for (j=0;j<3;j++) for (unsigned k=0;k<3;k++)
    {
        for (i=4;i;i--) r->replay[game][i][j][k]=r->replay[game][i-1][j][k];
        r->replay[game][0][j][k]=r->recent[game][j][k];
        r->recent[game][j][k]=0;
    }
    round_summary(r,rows[0]);
    rows[0][0] = restart ? 2u : 1u;
    r->rounds_dirty = 1u;
}

static den_err draw_history(den_ui_frame *f, const den_ui_router *r, const char *name)
{
    static const char *const results[] = {"","Won","Game over","White wins","Black wins","Draw","Finished"};
    uint8_t current[6];
    unsigned i;
    round_summary(r,current);
    den_ui_albums_draw_header(f,name,"History",DEN_UI_ROOM_QUIET);
    for (i=0;i<6;i++)
    {
        const uint8_t *row = i ? r->rounds[r->active-DEN_UI_SCREEN_GAME2048][i-1] : current;
        char value[12];
        int16_t y=(int16_t)(57+((int)i*27)+den_ui_arrival_y(&f->motion,i));
        if (row[0] && i==r->history_index+1u)
            (void)den_ui_fill(f,(den_ui_rect){0,(uint16_t)(y-14+f->motion.dy),3,18},DEN_UI_ACCENT);
        const char *result = row[1] && row[1]<7 ? results[row[1]] :
            !i ? "Current" : row[0]==2 ? "Restarted" : "Replaced";
        if (!row[0]) break;
        (void)den_ui_type_draw(f,DEN_UI_NAME,12,y,result,i == r->history_index+1u ? DEN_UI_ACCENT : DEN_UI_INK);
        if (r->active != DEN_UI_SCREEN_CHESS)
        {
            uint32_t score = row[2] | ((uint32_t)row[3]<<8) | ((uint32_t)row[4]<<16) | ((uint32_t)row[5]<<24);
            den_ui_games_fmt_u32(value,sizeof value,score);
            (void)den_ui_type_draw(f,DEN_UI_META,169,y,r->active==DEN_UI_SCREEN_SUDOKU ? "Puzzle" : "Score",DEN_UI_MUTED);
            (void)den_ui_type_draw(f,DEN_UI_INFO,(uint16_t)(308u-den_ui_type_width(DEN_UI_INFO,value)),y,value,DEN_UI_INK);
        }
    }
    (void)den_ui_hairline(f,12,68,296);
    if (i==1) den_ui_type_draw_centered(f,DEN_UI_INFO,130,"No previous rounds",DEN_UI_MUTED);
    const uint8_t (*moves)[3] = r->replay[r->active-DEN_UI_SCREEN_GAME2048][r->history_index];
    if (moves[2][0] && !(r->active == DEN_UI_SCREEN_GAME2048 && r->game2048.still) &&
        !(r->active == DEN_UI_SCREEN_SUDOKU && r->sudoku.still))
    {
        /* Each recorded action gets one travel and one hold. Empty
         * leading slots must not repeat the first available action. */
        unsigned first = moves[0][0] ? 0u : moves[1][0] ? 1u : 2u;
        unsigned clock = (f->motion.sampled-f->motion.pulse)/1024u;
        unsigned step = first == 0u ? (clock>>10)%3u : first == 1u ? 1u+((clock>>10)&1u) : 2u;
        unsigned a = moves[step][0]-1u, b = moves[step][1];
        unsigned t = den_ui_ease(clock&1023u,720);
        unsigned cols = r->active==DEN_UI_SCREEN_CHESS ? 8u :
            r->active==DEN_UI_SCREEN_SUDOKU ? 9u : 4u;
        (void)den_ui_type_draw(f,DEN_UI_META,12,228,"Round replay",DEN_UI_MUTED);
        /* Project a saved move onto a small board without touching the game. */
        unsigned cells = cols==4u && r->active!=DEN_UI_SCREEN_GAME2048 ? 4u : cols*cols;
        if (a<cells && b<cells)
        {
            int ax=0, bx=0;
            while (a>=cols) { a-=cols; ++ax; }
            while (b>=cols) { b-=cols; ++bx; }
            int x=den_ui_between((int)a*5,(int)b*5,t);
            int y=den_ui_between(ax*4,bx*4,t);
            unsigned rows=cols==4u && r->active!=DEN_UI_SCREEN_GAME2048 ? 1u : cols;
            int left=159-(int)(cols*5u)/2, top=220-(int)(rows*4u)/2;
            for (unsigned j=0;j<rows;j++) for (unsigned k=0;k<cols;k++)
                (void)den_ui_fill(f,(den_ui_rect){(uint16_t)(left+(int)k*5),(uint16_t)(top+(int)j*4),
                    4,3},DEN_UI_HAIRLINE_ROLE);
            (void)den_ui_fill(f,(den_ui_rect){(uint16_t)(left+x),(uint16_t)(top+y),4,3},DEN_UI_ACCENT);
            if (r->active==DEN_UI_SCREEN_NEEDLE || r->active==DEN_UI_SCREEN_TIMELINE)
            {
                (void)den_ui_type_draw(f,DEN_UI_META,183,224,
                                       moves[step][2] ? "Right" : "Miss",DEN_UI_INK);
                den_ui_fade(f,(den_ui_rect){183,208,46,24},t);
            }
            if (r->active==DEN_UI_SCREEN_SUDOKU)
            {
                char digit[2]={(char)('0'+(moves[step][2] <= 9u ? moves[step][2] : 0u)),0};
                (void)den_ui_type_draw(f,DEN_UI_NAME,190,228,digit[0]=='0' ? "-" : digit,DEN_UI_ACCENT);
                den_ui_fade(f,(den_ui_rect){190,210,20,22},t);
            }
        }
        (void)den_ui_type_draw(f,DEN_UI_META,230,228,"Menu returns",DEN_UI_MUTED);
    }
    else den_ui_type_draw_centered(f,DEN_UI_META,228,"Latest first   ·   Menu returns",DEN_UI_MUTED);
    return DEN_OK;
}

static uint8_t option_count(const den_ui_router *r)
{
    return (r->active == DEN_UI_SCREEN_NEEDLE || r->active == DEN_UI_SCREEN_TIMELINE) ? 5u : 7u;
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
        r->history_open = 0u;
        *row = r->confirm_restart = 0u;
        den_ui_router_hold(r);
        return;
    }
    if (*row && r->history_open)
    {
        if (chess && (event == DEN_UI_INPUT_PREV || event == DEN_UI_INPUT_NEXT))
            delta = event == DEN_UI_INPUT_NEXT ? 1 : -1;
        if (event == DEN_UI_INPUT_MENU || event == DEN_UI_INPUT_CENTER)
            r->history_open = 0u;
        else if (delta < 0 && r->history_index)
            --r->history_index;
        else if (delta > 0 && r->history_index < 4u &&
                 r->rounds[r->active-DEN_UI_SCREEN_GAME2048][r->history_index+1u][0])
            ++r->history_index;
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
            if (*row == option_count(r))
            {
                r->history_index = 0u;
                r->history_open = 1u;
                return;
            }
            switch (*row)
            {
            case 2:
            case 3:
                if (!r->confirm_restart)
                {
                    r->confirm_restart = 1u;
                    return;
                }
                archive_round(r, *row == 2u);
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
            if (den_ui_game2048_move(&r->game2048, dir))
                for (uint8_t k=0;k<16;k++)
                    if (r->game2048.before[k] && r->game2048.target[k]!=k)
                    {
                        remember_action(r,k,r->game2048.target[k],r->game2048.before[k]);
                        break;
                    }
        }
    }
    else if (chess)
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            uint8_t side = c->pos.side;
            den_ui_chess_choose(c);
            if (side != c->pos.side && c->last_to < 64)
                remember_action(r,c->last_from,c->last_to,(uint8_t)c->pos.board[c->last_to]);
        }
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
        {
            uint8_t at = r->sudoku.cursor, writing = r->sudoku.editing;
            den_ui_sudoku_press_center(&r->sudoku);
            if (writing && at < 81) remember_action(r,at,at,r->sudoku.entries[at]);
        }
        else if (delta)
            den_ui_sudoku_wheel(&r->sudoku, delta);
    }
    else
    {
        if (event == DEN_UI_INPUT_CENTER)
        {
            uint8_t choice = q->save.selected, stage = q->save.stage;
            den_ui_music_choose(q);
            if (stage == DEN_QUIZ_READY) remember_action(r,choice,choice,q->correct);
        }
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
                           "Back to Extra's",
                           chess ? "Opponent" : "Animations",
                           chess    ? "Legal moves"
                           : sudoku ? "Show conflicts"
                                    : "Accent tiles"};
    uint32_t i;
    (void)den_ui_frame_clear(frame, DEN_UI_GROUND);
    if (r->history_open)
        return draw_history(frame,r,titles[r->active-DEN_UI_SCREEN_GAME2048]);
    den_ui_albums_draw_header(frame, titles[r->active - DEN_UI_SCREEN_GAME2048], "Options",
                              DEN_UI_ROOM_QUIET);
    for (i = 0u; i < option_count(r); i++)
    {
        uint16_t y = (uint16_t)(53 + 25*(int)i + den_ui_arrival_y(&frame->motion,i));
        int selected = r->game_options == i + 1u;
        if (selected)
        {
            den_ui_rect mark = {0u, (uint16_t)(y - 14 + frame->motion.dy), 3u, 18u};
            (void)den_ui_fill(frame, mark, DEN_UI_ACCENT);
        }
        (void)den_ui_type_draw(frame, DEN_UI_NAME, 12u, (int16_t)y, i+1u==option_count(r) ? "Game history" : names[i],
                               selected ? DEN_UI_ACCENT : DEN_UI_INK);
        if (i >= 4u && i+1u < option_count(r))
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

static const char *sonic_energy_label(uint8_t energy)
{
    if (energy < 64u) return "Calm";
    if (energy < 128u) return "Moderate";
    if (energy < 192u) return "Energetic";
    return "Intense";
}

void den_ui_router_set_similar(den_ui_router *router,
                               const den_ui_similar_item *items,
                               uint8_t count)
{
    if (router == NULL)
    {
        return;
    }
    if ((items == NULL) || (count == 0u))
    {
        router->similar_items = NULL;
        router->similar_count = 0u;
        router->similar_open = 0u;
        router->similar_selected = 0u;
        router->similar_first = 0u;
        return;
    }
    if (count > DEN_UI_SIMILAR_MAX)
    {
        count = (uint8_t)DEN_UI_SIMILAR_MAX;
    }
    router->similar_items = items;
    router->similar_count = count;
    if (router->similar_selected > count)
    {
        router->similar_selected = 0u;
        router->similar_first = 0u;
    }
}

uint8_t den_ui_router_take_similar_play(den_ui_router *router,
                                        uint8_t *out_start_index)
{
    if ((router == NULL) || (router->similar_play_pending == 0u))
    {
        return 0u;
    }
    if (out_start_index != NULL)
    {
        *out_start_index = router->similar_play_index;
    }
    router->similar_play_pending = 0u;
    return 1u;
}

static den_err draw_similar_list(den_ui_frame *f, const den_ui_router *r)
{
    char count_buf[16];
    char num_buf[12];
    uint32_t total = (uint32_t)r->similar_count + 1u;
    unsigned row;
    unsigned k = 0u;
    const char *suffix = (r->similar_count == 1u) ? " match" : " matches";

    den_ui_games_fmt_u32(num_buf, sizeof num_buf, r->similar_count);
    while ((num_buf[k] != '\0') && (k < (sizeof count_buf - 1u)))
    {
        count_buf[k] = num_buf[k];
        ++k;
    }
    while ((*suffix != '\0') && (k < (sizeof count_buf - 1u)))
    {
        count_buf[k++] = *suffix++;
    }
    count_buf[k] = '\0';

    den_ui_albums_draw_header(f, "Similar Tracks", count_buf, DEN_UI_ROOM_QUIET);

    for (row = 0u; row < DEN_UI_SIMILAR_ROWS; ++row)
    {
        uint32_t idx = (uint32_t)r->similar_first + row;
        int16_t row_y = (int16_t)(48 + (int)row * 46 + den_ui_arrival_y(&f->motion, row));
        uint8_t is_sel = (uint8_t)(idx == r->similar_selected);

        if (idx >= total)
        {
            break;
        }
        if (is_sel)
        {
            den_ui_rect bar;
            bar.x = 0u;
            bar.y = (uint16_t)(row_y + 6 + f->motion.dy);
            bar.w = 3u;
            bar.h = 26u;
            (void)den_ui_fill(f, bar, DEN_UI_ACCENT);
        }
        if (idx == 0u)
        {
            (void)den_ui_type_draw_width(f, DEN_UI_NAME, 12, (int16_t)(row_y + 18),
                                         "Play all similar",
                                         is_sel ? DEN_UI_ACCENT : DEN_UI_INK, 296u);
            (void)den_ui_type_draw_width(f, DEN_UI_META, 12, (int16_t)(row_y + 34),
                                         "Queue matched tracks in order",
                                         DEN_UI_MUTED, 296u);
        }
        else if (r->similar_items != NULL)
        {
            const den_ui_similar_item *it = &r->similar_items[idx - 1u];
            uint16_t match_w = 0u;

            if (it->match != NULL)
            {
                uint32_t mw = den_ui_type_width(DEN_UI_META, it->match);
                if (mw < 60u)
                {
                    match_w = (uint16_t)(mw + 10u);
                    (void)den_ui_type_draw(f, DEN_UI_META,
                                           (uint16_t)(308u - mw),
                                           (int16_t)(row_y + 18),
                                           it->match,
                                           is_sel ? DEN_UI_ACCENT : DEN_UI_MUTED);
                }
            }
            if (it->title != NULL)
            {
                (void)den_ui_type_draw_width(f, DEN_UI_NAME, 12,
                                             (int16_t)(row_y + 18), it->title,
                                             is_sel ? DEN_UI_ACCENT : DEN_UI_INK,
                                             (uint16_t)(296u - match_w));
            }
            if (it->artist != NULL)
            {
                (void)den_ui_type_draw_width(f, DEN_UI_META, 12,
                                             (int16_t)(row_y + 34), it->artist,
                                             DEN_UI_MUTED, 296u);
            }
        }
        if ((row + 1u) < DEN_UI_SIMILAR_ROWS && (idx + 1u) < total)
        {
            (void)den_ui_hairline(f, 12u, (uint16_t)(row_y + 43), 296u);
        }
    }
    return DEN_OK;
}

static den_err draw_listening(den_ui_frame *f, const den_ui_router *r)
{
    static const char *const labels[LISTEN_COUNT] = {
        "Blind Listening", "Album Premiere", "One Perfect Hour",
        "Pin current position", "Listening Rooms", "Mood Compass"
    };
    static const char *const moods[DEN_UI_MOOD_DIRECTIONS] = {
        "Energetic", "Energetic & Upbeat", "Upbeat", "Calm & Upbeat",
        "Calm", "Calm & Melancholy", "Melancholy", "Energetic & Melancholy"
    };
    const char *status = r->listening_status;

    (void)den_ui_frame_clear(f, DEN_UI_GROUND);
    if (r->extras_page == EXTRAS_DURATION)
    {
        char number[4];
        den_ui_albums_draw_header(f, "One Perfect Hour", NULL, DEN_UI_ROOM_QUIET);
        den_ui_games_fmt_u32(number, sizeof number, r->duration_minutes);
        den_ui_type_draw_centered(f, DEN_UI_DISPLAY, 109, number, DEN_UI_ACCENT);
        den_ui_type_draw_centered(f, DEN_UI_INFO, 134, "minutes", DEN_UI_MUTED);
        den_ui_type_draw_centered(f, DEN_UI_INFO, 178, "Turn wheel to adjust", DEN_UI_MUTED);
        if (status == NULL)
            status = "Centre · Build and play";
    }
    else
    {
        const char *const *items = labels;
        const char *title = "Listening";
        uint8_t selected = r->listening_selected;
        uint32_t count = LISTEN_COUNT;
        uint32_t first = 58u;
        uint32_t step = 28u;
        uint8_t rooms = (uint8_t)(r->extras_page == EXTRAS_ROOMS);

        if (rooms)
        {
            items = room_names;
            title = "Listening Rooms";
            selected = r->room_selected;
            count = sizeof room_names / sizeof room_names[0];
            step = 31u;
        }
        else if (r->extras_page == EXTRAS_MOOD)
        {
            items = moods;
            title = "Mood Compass";
            selected = r->mood_selected;
            count = DEN_UI_MOOD_DIRECTIONS;
            first = 49u;
            step = 22u;
        }
        den_ui_albums_draw_header(f, title, NULL, DEN_UI_ROOM_QUIET);
        for (uint32_t i = 0u; i < count; ++i)
        {
            uint16_t y = (uint16_t)(first + step * i);
            den_ui_role role = (i == selected) ? DEN_UI_ACCENT : DEN_UI_INK;
            const char *value = NULL;

            if (i == selected)
                (void)den_ui_fill(f, (den_ui_rect){0u, (uint16_t)(y - 14u), 3u, 19u}, role);
            (void)den_ui_type_draw(f, DEN_UI_NAME, 12u, (int16_t)y,
                                   items[i], role);
            if (rooms && i == r->room_active)
                value = "Active";
            else if (r->extras_page == EXTRAS_LISTENING && i == LISTEN_BLIND)
                value = r->now_playing.blind_mode ? "On" : "Off";
            if (value != NULL)
                (void)den_ui_type_draw(f, DEN_UI_META, 260u, (int16_t)y,
                                       value, DEN_UI_MUTED);
        }
    }
    if (status != NULL)
        den_ui_type_draw_centered(f, DEN_UI_INFO, 224, status, DEN_UI_ACCENT);
    return DEN_OK;
}

static den_err draw_discovery(den_ui_frame *f, const den_ui_router *r)
{
    const den_ui_now_playing *np = &r->now_playing;
    unsigned i;
    char bpm[12];
    (void)den_ui_frame_clear(f, DEN_UI_GROUND);
    if (r->extras_page == 2u)
    {
        den_ui_albums_draw_header(f, "Musical Journey", "This session", DEN_UI_ROOM_QUIET);
        if (!r->journey_count)
            den_ui_type_draw_centered(f, DEN_UI_INFO, 126, "Play a song to begin", DEN_UI_MUTED);
        for (i = 0; i < r->journey_count; ++i)
        {
            int16_t y = (int16_t)(64 + 34*(int)i + den_ui_arrival_y(&f->motion,i));
            (void)den_ui_type_draw(f, DEN_UI_META, 12, y, i ? "Earlier" : "Latest", DEN_UI_MUTED);
            (void)den_ui_type_draw_width(f, DEN_UI_NAME, 70, y, r->journey[i],
                                         i ? DEN_UI_INK : DEN_UI_ACCENT, 238);
        }
        return DEN_OK;
    }
    if ((r->similar_open != 0u) && (r->similar_count > 0u) && (r->similar_items != NULL))
    {
        return draw_similar_list(f, r);
    }
    den_ui_albums_draw_header(f, "Sonic DNA", NULL, DEN_UI_ROOM_QUIET);
    if (np->title)
        (void)den_ui_type_draw_width(f, DEN_UI_NAME, 12, 60, np->title, DEN_UI_INK, 296);
    if (!np->waveform_complete || !np->title)
    {
        den_ui_type_draw_centered(f, DEN_UI_INFO, 123, np->title ?
            "Sync this song for audio analysis" : "Play an analysed song to begin", DEN_UI_MUTED);
        return DEN_OK;
    }
    for (i = 0; i < 8; ++i)
    {
        uint16_t height = (uint16_t)(1u + ((np->bands[i]*78u)>>8));
        height=(uint16_t)den_ui_between(1,height,den_ui_arrival(&f->motion,i));
        den_ui_rect bar = {(uint16_t)(14u+i*37u),(uint16_t)(152u-height),32u,height};
        (void)den_ui_fill(f, bar, DEN_UI_ACCENT);
    }
    (void)den_ui_type_draw(f,DEN_UI_META,12,167,"Bass",DEN_UI_MUTED);
    (void)den_ui_type_draw(f,DEN_UI_META,278,167,"Treble",DEN_UI_MUTED);
    den_ui_games_fmt_u32(bpm, sizeof bpm, np->bpm);
    (void)den_ui_type_draw(f,DEN_UI_INFO,12,191,"BPM",DEN_UI_MUTED);
    (void)den_ui_type_draw(f,DEN_UI_INFO,48,191,np->bpm ? bpm : "Free",DEN_UI_INK);
    (void)den_ui_type_draw(f,DEN_UI_INFO,148,191,"Energy",DEN_UI_MUTED);
    (void)den_ui_type_draw(f,DEN_UI_INFO,204,191,sonic_energy_label(np->energy),DEN_UI_INK);
    (void)den_ui_hairline(f, 12u, 204u, 296u);
    if ((r->similar_count > 0u) && (r->similar_items != NULL))
    {
        char cnt[16];
        char nb[12];
        unsigned k = 0u;
        const char *sfx = (r->similar_count == 1u) ? " song" : " songs";
        uint32_t cw;

        den_ui_games_fmt_u32(nb, sizeof nb, r->similar_count);
        while ((nb[k] != '\0') && (k < (sizeof cnt - 1u)))
        {
            cnt[k] = nb[k];
            ++k;
        }
        while ((*sfx != '\0') && (k < (sizeof cnt - 1u)))
        {
            cnt[k++] = *sfx++;
        }
        cnt[k] = '\0';
        (void)den_ui_type_draw(f, DEN_UI_INFO, 12, 226,
                               "Centre - Find similar", DEN_UI_ACCENT);
        cw = den_ui_type_width(DEN_UI_META, cnt);
        (void)den_ui_type_draw(f, DEN_UI_META, (uint16_t)(308u - cw), 226,
                               cnt, DEN_UI_MUTED);
    }
    else
    {
        (void)den_ui_type_draw(f, DEN_UI_META, 12, 226,
                               "Sync more tracks to find similar", DEN_UI_MUTED);
    }
    return DEN_OK;
}

/* Only borrow the current window for this draw. No pointer outlives a refill. */
unsigned den_ui_router_preview_slot(unsigned index, unsigned count, unsigned base, unsigned window)
{
    unsigned n = count > base ? count-base : 0u;
    index &= 255u;
    if (window && window < n) n = window;
    if (!n) return 256u;
    if (n == 1u) return 0u;
    while (index >= n) index -= n;
    return index;
}

    /* Eleven by eleven silhouettes for the five games and two music views. */
static const uint16_t icons[7][11] = {
        {0x78f,0x78f,0x78f,0x78f,0,0,0,0x78f,0x78f,0x78f,0x78f},
        {0x7ff,0x491,0x591,0x7ff,0x491,0x495,0x7ff,0x491,0x4d1,0x491,0x7ff},
        {0x07f,0x07f,0x042,0x042,0x042,0x04e,0x1de,0x3ce,0x3c0,0x180,0},
        {0x020,0x070,0x020,0x18c,0x3fe,0x3fe,0x1fc,0x0f8,0x0f8,0,0x1fc},
        {0x104,0x7ff,0x505,0x7ff,0x401,0x555,0x401,0x555,0x401,0x401,0x7ff},
        {0x020,0x020,0x022,0x0a2,0x2aa,0x7ff,0x2aa,0x0a2,0x022,0x020,0x020},
        {0x070,0x18c,0x202,0x422,0x421,0x439,0x401,0x402,0x202,0x18c,0x070}
    };

static void home_tile(den_ui_frame *f, const den_ui_router_library *l,
                      unsigned section, unsigned id, uint16_t x, unsigned opacity)
{
    static const char *const labels[] = {"2048","Sudoku","Needle Drop","Chess","Music Timeline","Sonic DNA","Musical Journey"};
    const char *name = NULL;
    unsigned slot;
    if (!opacity || section == DEN_UI_ROOT_SLEEP) return;
    switch (section)
    {
    case DEN_UI_ROOT_ALBUMS:
        if (l->albums && l->albums->items)
        {
            const den_ui_albums *v = l->albums;
            slot = den_ui_router_preview_slot(id,v->count,v->items_base,v->items_window);
            if (slot == 256u) break;
            name = v->items[slot].title;
            den_ui_albums_draw_cover_68(f,x,46,v->items[slot].cover_68,v->items[slot].cover_kind);
        }
        break;
    case DEN_UI_ROOT_ARTISTS:
        if (l->artists && l->artists->items)
        {
            const den_ui_artists *v = l->artists;
            slot = den_ui_router_preview_slot(id,v->count,v->items_base,v->items_window);
            if (slot == 256u) break;
            name = v->items[slot].name;
            den_ui_artists_draw_tile_68(f,x,46,v->items[slot].monogram,name,1);
        }
        break;
    case DEN_UI_ROOT_PLAYLISTS:
        if (l->playlists && l->playlists->items)
        {
            const den_ui_playlists *v = l->playlists;
            slot = den_ui_router_preview_slot(id,v->count,v->items_base,v->items_window);
            if (slot == 256u) break;
            name = v->items[slot].title;
            den_ui_playlists_draw_mosaic_68(f,x,46,v->items[slot].cover_68,v->items[slot].mosaic_kinds);
        }
        break;
    case DEN_UI_ROOT_PODCASTS:
        if (l->podcasts && l->podcasts->items)
        {
            const den_ui_podcasts *v = l->podcasts;
            slot = den_ui_router_preview_slot(id,v->count,v->items_base,v->items_window);
            if (slot == 256u) break;
            name = v->items[slot].title;
            den_ui_albums_draw_cover_68(f,x,46,v->items[slot].cover_68,v->items[slot].cover_kind);
        }
        break;
    case DEN_UI_ROOT_AUDIOBOOKS:
        if (l->audiobooks && l->audiobooks->items)
        {
            const den_ui_audiobooks *v = l->audiobooks;
            slot = den_ui_router_preview_slot(id,v->count,v->items_base,v->items_window);
            if (slot == 256u) break;
            name = v->items[slot].title;
            den_ui_albums_draw_cover_68(f,x,46,v->items[slot].cover_68,v->items[slot].cover_kind);
        }
        break;
    case DEN_UI_ROOT_GAMES:
        slot = den_ui_router_preview_slot(id,7,0,0);
        name = labels[slot];
        (void)den_ui_fill(f,(den_ui_rect){x,46,68,68},DEN_UI_ACCENT);
        if (slot==DEN_UI_GAME_2048)
        {
            unsigned phase=f->motion.rhythm;
            for (unsigned k=0;k<4;k++)
            {
                unsigned local=(phase+64u*k)&255u;
                unsigned t=den_ui_ease(local<128u ? local : 256u-local,96u);
                int inset=den_ui_between(0,5,t);
                int left=(k&1u) ? 40-inset : 12+inset;
                int top=(k&2u) ? 40-inset : 12+inset;
                (void)den_ui_fill(f,(den_ui_rect){(uint16_t)(x+left),(uint16_t)(46+top),16,16},DEN_UI_GROUND);
            }
            break;
        }
        for (unsigned y=0;y<11;y++)
            for (unsigned bit=0;bit<11;bit++)
            {
                unsigned t=f->motion.sweep;
                int bounce=(int)((t*(256u-t))>>11);
                int dx = 0, dy = 0;
                if (slot == DEN_UI_GAME_SUDOKU && y!=10 && bit!=10 && y%3 && bit%3)
                {
                    unsigned phase = f->motion.rhythm;
                    if (phase < y*16u || phase > 200u+y*5u) continue;
                }
                if (slot == DEN_UI_GAME_NEEDLE)
                {
                    /* The two note heads rock around the beam. */
                    unsigned beat=(f->motion.rhythm*2u)&255u;
                    int lift=(int)((beat*(256u-beat))>>12);
                    dy = -bounce/2 + (bit<5u ? -lift : lift);
                }
                if (slot == DEN_UI_GAME_CHESS)
                {
                    unsigned hop=(2u*f->motion.rhythm)&255u;
                    dy=-(int)((hop*(256u-hop))>>11);
                    dx=den_ui_between(-6,6,den_ui_ease(f->motion.rhythm<128u ?
                        hop : 256u-hop,256u));
                }
                /* Calendar dates appear in order and recede before the loop. */
                if (slot == DEN_UI_GAME_TIMELINE && (y==5 || y==7) && bit && bit<10u)
                {
                    unsigned date = (y==7 ? 4u : 0u) + (bit>>1);
                    unsigned phase = f->motion.rhythm;
                    if (phase < date*18u || phase > 207u+date*6u) continue;
                }
                if (icons[slot][y] & (1024u>>bit))
                    (void)den_ui_fill(f,(den_ui_rect){(uint16_t)((int)x+12+(int)bit*4+dx),
                        (uint16_t)(58+(int)y*4+dy),4,4},DEN_UI_GROUND);
            }
        break;
    case DEN_UI_ROOT_SETTINGS:
        name = sections[id & 3u].label;
        for (slot=0;slot<3;slot++)
        {
            uint16_t y = (uint16_t)(61u+slot*18u);
            (void)den_ui_hairline(f,x,y,68);
            (void)den_ui_fill(f,(den_ui_rect){(uint16_t)(x+8u+((slot*23u+id*13u)&47u)),(uint16_t)(y-4u),7,9},DEN_UI_ACCENT);
        }
        break;
    default: break;
    }
    den_ui_fade(f,(den_ui_rect){x,46,68,68},opacity);
    if (opacity<=128u) return;
    if (name)
    {
        uint32_t w = den_ui_type_width(DEN_UI_BODY,name);
        (void)den_ui_type_draw_width(f,DEN_UI_BODY,w<136u?(uint16_t)(240u-(w>>1)):172u,136,name,DEN_UI_INK,136);
    }
    else
    {
        (void)den_ui_type_draw(f,DEN_UI_NAME,172,80,den_ui_root_item_label((den_ui_root_item)section),DEN_UI_INK);
        (void)den_ui_type_draw(f,DEN_UI_META,172,100,"No items yet",DEN_UI_MUTED);
    }

    den_ui_fade(f,(den_ui_rect){166,119,150,30},(opacity-128u)*2u);
    if (!name) den_ui_fade(f,(den_ui_rect){166,55,150,55},(opacity-128u)*2u);
}

static den_err draw_home(den_ui_frame *f, const den_ui_router *r)
{
    const den_ui_now_playing *np = &r->now_playing;
    den_ui_root home = r->root;
    if (np->title && np->title[0])
    {
        home.now_playing.active = 1u;
        home.now_playing.title = np->title;
        home.now_playing.artist = np->artist;
        home.now_playing.playing = np->playing;
        home.now_playing.progress_255 = np->progress_255;
        home.now_playing.cover_112 = np->cover_112;
    }
    {
        den_err err = den_ui_root_draw(f, &home);
        if (err != DEN_OK) return err;
    }
    if (home.selected == DEN_UI_ROOT_SLEEP || home.update_notice || home.previews[home.selected].rows[0])
        return DEN_OK;
    (void)den_ui_fill(f,(den_ui_rect){166,35,150,118},DEN_UI_GROUND);
    const den_ui_motion *m=&f->motion;
    if (m->preview_active || m->home_change)
    {
        unsigned t=m->preview_active ? m->preview : m->progress;
        int direction=m->home_change && m->origin>0 ? -1 : 1;
        int shift=den_ui_between(0,82,t);
        unsigned prev=m->home_change ? m->prior_home : home.selected;
        unsigned id=m->home_change ? m->prior_index : home.preview_index;
        unsigned next=m->preview_active ? (uint8_t)(id+1u) : home.preview_index;
        den_ui_frame layer=*f;
        unsigned left=layer.clip.x>166u ? layer.clip.x : 166u;
        unsigned right=(unsigned)layer.clip.x+layer.clip.w;
        if (right>314u) right=314u;
        if (left>=right) return DEN_OK;
        layer.clip.x=(uint16_t)left;
        layer.clip.w=(uint16_t)(right-left);
        if (t<128u)
            home_tile(&layer,&r->library,prev,id,(uint16_t)(206-direction*shift),256u-t);
        home_tile(&layer,&r->library,home.selected,next,(uint16_t)(206+direction*(82-shift)),t);
        if (t>=128u)
            home_tile(&layer,&r->library,prev,id,(uint16_t)(206-direction*shift),256u-t);
    }
    else home_tile(f,&r->library,home.selected,home.preview_index,206,256);
    return DEN_OK;
}

static uint32_t grid_first(const den_ui_router *r)
{
    const den_ui_router_library *l = &r->library;
    switch (r->active)
    {
    case DEN_UI_SCREEN_ALBUMS: return l->albums ? l->albums->first_row : 0;
    case DEN_UI_SCREEN_ARTISTS: return l->artists ? l->artists->first_row : 0;
    case DEN_UI_SCREEN_PLAYLISTS: return l->playlists ? l->playlists->first_row : 0;
    case DEN_UI_SCREEN_PODCASTS: return l->podcasts ? l->podcasts->first_row : 0;
    case DEN_UI_SCREEN_AUDIOBOOKS: return l->audiobooks ? l->audiobooks->first_row : 0;
    default: return 0;
    }
}

void den_ui_motion_turn(den_ui_motion *m,const den_ui_router *r,int32_t rows,uint32_t now)
{
    uint32_t row=0, count=0;
    const den_ui_router_library *l=&r->library;
    unsigned steps=rows<0 ? 0u-(unsigned)rows : (unsigned)rows;
    switch (r->active)
    {
    case DEN_UI_SCREEN_ROOT:
        if (r->root.focus != DEN_UI_ROOT_FOCUS_NAV) return;
        row=r->root.selected; count=DEN_UI_ROOT_COUNT; break;
    case DEN_UI_SCREEN_SETTINGS: row=r->category_row; count=group_size[r->category]; break;
    case DEN_UI_SCREEN_GAMES:
        if (r->extras_page >= EXTRAS_LISTENING) return;
        row=r->games.selected; count=DEN_UI_EXTRAS_ROWS; break;
    case DEN_UI_SCREEN_ALBUMS:
        if (l->albums) { row=l->albums->selected; count=l->albums->count; } break;
    case DEN_UI_SCREEN_ARTISTS:
        if (l->artists) { row=l->artists->selected; count=l->artists->count; } break;
    case DEN_UI_SCREEN_PLAYLISTS:
        if (l->playlists) { row=l->playlists->selected; count=l->playlists->count; } break;
    case DEN_UI_SCREEN_PODCASTS:
        if (l->podcasts) { row=l->podcasts->selected; count=l->podcasts->count; } break;
    case DEN_UI_SCREEN_AUDIOBOOKS:
        if (l->audiobooks) { row=l->audiobooks->selected; count=l->audiobooks->count; } break;
    default: return;
    }
    if (!count || !rows) return;
    m->force = (uint8_t)(steps > 6u ? 6u : steps);
    m->edge = !row && rows<0 ? 1u : row+1u==count && rows>0 ? 2u : 0u;
    m->wheel = 1;
    m->wheel_at = now;
}

/* Only the firmware clock requests frames. A direct draw remains a still. */
int den_ui_motion_due(const den_ui_motion *m, const den_ui_router *r, uint32_t now)
{
    if (!m->ready) return 0;
    uint32_t elapsed = now-m->sampled;
    if (m->track_change || m->direction || m->focus_active || m->preview_active || m->reorder || m->boot || m->duration || m->wheel ||
        m->record || m->ended || m->append || m->blending ||
        (r->active == DEN_UI_SCREEN_SYNC && r->sync.progress_255 < 255u))
        return elapsed >= DEN_UI_FRAME_US;
    if (elapsed < 32000u) return 0;
    if (r->history_open && is_game(r->active))
        return !(r->active==DEN_UI_SCREEN_GAME2048 && r->game2048.still) &&
               !(r->active==DEN_UI_SCREEN_SUDOKU && r->sudoku.still) &&
               r->replay[r->active-DEN_UI_SCREEN_GAME2048][r->history_index][2][0] != 0;
    if (r->active == DEN_UI_SCREEN_ROOT)
    {
        if (r->root.selected == DEN_UI_ROOT_GAMES) return 1;
        if ((!r->now_playing.title || !r->now_playing.title[0]) &&
            (m->phase>=18u || elapsed >= (18u-m->phase)*160000u)) return 1;
    }
    if (m->audible || (r->active==DEN_UI_SCREEN_CHARGING && r->battery_charging &&
                       r->battery_percent_255<255u)) return 1;
    if (r->active == DEN_UI_SCREEN_NOW_PLAYING && r->now_playing.playing)
    {
        if (r->now_playing.view == DEN_UI_NP_VIEW_FULL &&
            r->now_playing.progress_style == DEN_UI_NP_WAVEFORM) return 1;
        if (r->now_playing.view == DEN_UI_NP_VIEW_LYRICS) return 1;
    }
    return r->battery_charging && r->battery_percent_255<255u && elapsed>=160000u;
}

/* Coordinates are relative to the first visible item. A long turn can
 * cross a window, but the marker never flies in from outside the screen. */
static int focus_position(const den_ui_router *r, int *x, uint32_t *tile)
{
    const den_ui_router_library *l=&r->library;
    const den_ui_now_playing *np=&r->now_playing;
    *x=0;
    *tile=0;
    if (is_game(r->active) && r->game_options)
        return r->history_open ? 27*r->history_index : 25*(r->game_options-1);
    switch (r->active)
    {
    case DEN_UI_SCREEN_SETTINGS: return 28*r->category_row;
    case DEN_UI_SCREEN_GAMES:
        if (r->extras_page == 1u && r->similar_open != 0u)
            return 46*(int)(r->similar_selected - r->similar_first);
        return 25*(r->games.selected >= 7u ? 6 : r->games.selected) +
               (r->games.selected >= 5u ? 8 : 0);
    case DEN_UI_SCREEN_EQUALIZER: return 33*r->equalizer.selected_band;
    case DEN_UI_SCREEN_CHESS:
        *x=24*(r->chess.cursor&7);
        return 24*(r->chess.cursor>>3);
    case DEN_UI_SCREEN_NEEDLE:
    case DEN_UI_SCREEN_TIMELINE:
    {
        const den_quiz_save *s=&r->quiz[r->active==DEN_UI_SCREEN_TIMELINE].save;
        return 37*(s->stage==DEN_QUIZ_READY ? s->selected : s->answer);
    }
    case DEN_UI_SCREEN_ALBUM_INFO:
        if (l->album_info) return 27*(int)(l->album_info->selected-l->album_info->first);
        break;
    case DEN_UI_SCREEN_ARTIST_DETAIL:
        if (l->artist_detail) return 27*(int)(l->artist_detail->selected-l->artist_detail->first);
        break;
    case DEN_UI_SCREEN_PLAYLIST_DETAIL:
        if (l->playlist_detail) return 27*(int)(l->playlist_detail->selected-l->playlist_detail->first);
        break;
    case DEN_UI_SCREEN_AUDIOBOOK_DETAIL:
        if (l->audiobook_detail) return 37*(int)(l->audiobook_detail->selected-l->audiobook_detail->first);
        break;
    case DEN_UI_SCREEN_PODCAST_DETAIL:
        if (l->podcast_detail) return 37*(int)(l->podcast_detail->selected-l->podcast_detail->first);
        break;
    case DEN_UI_SCREEN_NOW_PLAYING:
        if (np->view==DEN_UI_NP_VIEW_QUEUE) return 30*(int)(np->queue_selected-np->queue_first);
        if (np->view==DEN_UI_NP_VIEW_LYRICS)
        {
            uint32_t focus_line = np->lyric_browsing ? np->lyric_selected : np->lyric_active;
            if (focus_line>=np->lyric_first && focus_line-np->lyric_first<DEN_UI_NP_LYRIC_ROWS)
                return 28*(int)(focus_line-np->lyric_first);
        }
        break;
    case DEN_UI_SCREEN_ALBUMS: if (l->albums) *tile=l->albums->selected; break;
    case DEN_UI_SCREEN_ARTISTS: if (l->artists) *tile=l->artists->selected; break;
    case DEN_UI_SCREEN_PLAYLISTS: if (l->playlists) *tile=l->playlists->selected; break;
    case DEN_UI_SCREEN_PODCASTS: if (l->podcasts) *tile=l->podcasts->selected; break;
    case DEN_UI_SCREEN_AUDIOBOOKS: if (l->audiobooks) *tile=l->audiobooks->selected; break;
    default: break;
    }
    return 0;
}

static void sample_navigation(den_ui_motion *m,const den_ui_router *r,uint32_t now,int changed)
{
    int x;
    uint32_t tile;
    int y=focus_position(r,&x,&tile);
    unsigned pane = r->active==DEN_UI_SCREEN_SETTINGS ? r->category :
                    r->active==DEN_UI_SCREEN_GAMES ? (r->similar_open ? 5u :
                        r->extras_page == EXTRAS_ROOMS ? 6u : r->extras_page) :
                    r->active==DEN_UI_SCREEN_NOW_PLAYING ? r->now_playing.view :
                    is_game(r->active) && r->game_options ? 1u+r->history_open : 0u;
    if (changed || pane!=m->pane)
    {
        int back=changed ? r->depth<m->depth : pane<m->pane;
        int system=r->active>=DEN_UI_SCREEN_CHARGING && r->active<=DEN_UI_SCREEN_ERROR;
        int still=(r->active==DEN_UI_SCREEN_GAME2048 && r->game2048.still) ||
                  (r->active==DEN_UI_SCREEN_SUDOKU && r->sudoku.still);
        m->direction=0;
        if (m->ready && !system && !still && !m->intro && !m->cover_x)
            m->direction=back ? -1 : 1;
        m->page_at=now;
        m->focus_active=0;
        m->prior_pane=changed ? 0u : m->pane;
        m->pane=(uint8_t)pane;
        m->depth=(uint8_t)r->depth;
    }
    else if (x!=m->focus_x || y!=m->focus_y || tile!=m->tile)
    {
        m->start_x=(int16_t)(m->focus_x+m->dx-x);
        m->start_y=(int16_t)(m->focus_y+m->dy-y);
        m->focus_at=now;
        m->focus_active=1;
    }
    m->tile=tile;
    m->focus_x=(int16_t)x;
    m->focus_y=(int16_t)y;
    m->focus_progress=m->focus_active ? (uint16_t)den_ui_ease(now-m->focus_at,DEN_UI_SELECT) : 256u;
    m->dx=(int16_t)den_ui_between(m->start_x,0,m->focus_progress);
    m->dy=(int16_t)den_ui_between(m->start_y,0,m->focus_progress);
    if (m->focus_progress==256u) m->focus_active=0;
    m->page_progress=m->direction ? (uint16_t)den_ui_ease(now-m->page_at,DEN_UI_PAGE) : 256u;
    if (m->page_progress==256u) m->direction=0;
}

void den_ui_motion_sample(den_ui_motion *m, const den_ui_router *r, uint32_t now)
{
    const den_ui_now_playing *np = &r->now_playing;
    const den_ui_albums *a = r->library.albums;
    int changed = !m->ready || r->active != m->screen;
    int home = !changed && r->active == DEN_UI_SCREEN_ROOT && r->root.selected != m->home;
    uint32_t first = grid_first(r);
    int scroll = !changed && first != m->first;
    int player = !changed && r->active == DEN_UI_SCREEN_NOW_PLAYING;
    int chess = !changed && r->active == DEN_UI_SCREEN_CHESS &&
        r->chess.last_from < 64 && r->chess.last_to < 64 &&
        (m->chess_from != r->chess.last_from || m->chess_to != r->chess.last_to);
    unsigned setting = r->settings.selected;
    const char *value = setting < DEN_UI_ROUTER_ROWS ? r->setting_rows[setting].value : NULL;
    uint8_t enabled = den_ui_router_str_eq(value,"On");
    int toggle = !changed && r->active == DEN_UI_SCREEN_SETTINGS && r->category &&
        m->setting == setting && enabled != m->enabled &&
        (enabled || den_ui_router_str_eq(value,"Off"));
    int eq = changed && r->active == DEN_UI_SCREEN_EQUALIZER && m->ready;
    m->setting = (uint8_t)setting;
    m->enabled = enabled;
    if (now-m->boot_at >= DEN_UI_COVER || r->active != DEN_UI_SCREEN_ROOT) m->boot = 0;
    if (changed)
    {
        m->track_change = m->record = m->wheel = m->ended = 0;
        if (r->active != DEN_UI_SCREEN_NOW_PLAYING) m->append = 0;
        m->palette_valid = m->blending = 0;
    }
    if (!changed && r->active == DEN_UI_SCREEN_GAME2048 && !r->game2048.still &&
        r->game2048.best > m->best && m->best && r->game2048.score == r->game2048.best &&
        !m->record)
    {
        m->record = 1;
        m->record_at = now;
    }
    m->best = r->game2048.best;
    m->chess_from = r->chess.last_from;
    m->chess_to = r->chess.last_to;
    if (now-m->wheel_at >= DEN_UI_SELECT) m->wheel = 0;
    if (now-m->record_at >= 2u*DEN_UI_TRACK_TIME) m->record = 0;
    if (now-m->append_at >= DEN_UI_TRACK_TIME) m->append = 0;
    if (now-m->end_at >= DEN_UI_TRACK_TIME || np->playing) m->ended = 0;
    if (now-m->palette_at >= DEN_UI_TRACK_TIME) m->blending = 0;
    unsigned i;
    for (i=0;i<5;i++)
        if (!changed && r->active == DEN_UI_SCREEN_EQUALIZER &&
            m->levels[i] != r->equalizer.levels_db[i]) eq = 1;
    if (changed || toggle || chess || home || eq || scroll || (player &&
        (m->playing != np->playing || m->volume != np->volume_visible ||
         m->queue != np->queue_count || m->selection != np->queue_selected ||
         m->carry != np->queue_carrying)))
    {
        uint32_t travelled = m->sampled - m->started;
        unsigned old_x = m->cover_x;
        uint16_t old_y = m->cover_y;
        m->started = now;
        m->previous = m->screen;
        m->duration = eq ? DEN_UI_PAGE : changed ? 0u : DEN_UI_SELECT;
        if (player || scroll) m->duration=DEN_UI_PAGE;
        m->toggle = (uint8_t)toggle;
        if (toggle) m->duration = DEN_UI_PRESS;
        m->intro = changed && m->ready && m->screen == DEN_UI_SCREEN_GAMES && is_game(r->active) &&
            !(r->active == DEN_UI_SCREEN_GAME2048 && r->game2048.still) &&
            !(r->active == DEN_UI_SCREEN_SUDOKU && r->sudoku.still);
        if (m->intro) m->duration = DEN_UI_TRACK_TIME;
        m->moving = (uint8_t)chess;
        if (chess) m->duration = DEN_UI_PAGE;
        if (home && (!m->home_change || m->progress>=128u))
        {
            m->prior_home = m->home;
            m->prior_index = m->last_index;
        }
        if (home) m->duration=DEN_UI_PAGE;
        m->home_change = (uint8_t)home;
        m->origin = home ? (int16_t)(m->marker + ((int)m->home-r->root.selected)*24) : 0;
        m->eq_change = (uint8_t)eq;
        m->volume_change = player && m->volume != np->volume_visible;
        m->play_change = player && m->playing != np->playing;
        m->queue_change = player && np->queue_count < m->queue && !np->queue_carrying;
        m->cover_x = m->cover_y = m->card = 0;
        const den_ui_artists *artists=r->library.artists;
        const den_ui_playlists *lists=r->library.playlists;
        unsigned cell=6u;
        if (artists && r->library.artist_detail &&
            ((m->screen==DEN_UI_SCREEN_ARTISTS && r->active==DEN_UI_SCREEN_ARTIST_DETAIL) ||
             (m->screen==DEN_UI_SCREEN_ARTIST_DETAIL && r->active==DEN_UI_SCREEN_ARTISTS)))
        {
            cell=artists->selected-artists->first_row*3u;
            if (artists->selected<artists->count && cell<6u) m->card=DEN_UI_SCREEN_ARTISTS;
        }
        if (lists && r->library.playlist_detail &&
            ((m->screen==DEN_UI_SCREEN_PLAYLISTS && r->active==DEN_UI_SCREEN_PLAYLIST_DETAIL) ||
             (m->screen==DEN_UI_SCREEN_PLAYLIST_DETAIL && r->active==DEN_UI_SCREEN_PLAYLISTS)))
        {
            cell=lists->selected-lists->first_row*3u;
            if (lists->selected<lists->count && cell<6u) m->card=DEN_UI_SCREEN_PLAYLISTS;
        }
        if (a && a->selected >= a->first_row*3u && a->selected-a->first_row*3u < 6u &&
            ((m->screen == DEN_UI_SCREEN_ALBUMS && r->active == DEN_UI_SCREEN_ALBUM_INFO) ||
             (m->screen == DEN_UI_SCREEN_ALBUM_INFO && r->active == DEN_UI_SCREEN_ALBUMS)))
        {
            cell = a->selected-a->first_row*3u;
            m->card=DEN_UI_SCREEN_ALBUMS;
        }
        if (m->card)
        {
            unsigned stride=m->card==DEN_UI_SCREEN_PLAYLISTS ? 102u : 90u;
            m->cover_x = (uint16_t)(12u+stride*(cell%3u));
            m->cover_y = (uint16_t)(40u+98u*(cell/3u));
            if (a && r->active == DEN_UI_SCREEN_ALBUM_INFO && a->hover_us>1200000u)
                m->cover_y = (uint16_t)(m->cover_y-den_ui_between(0,4,
                    den_ui_ease(a->hover_us-1200000u,DEN_UI_SELECT)));
            /* Reverse from the last presented sample, including the hover lift. */
            if (old_x == m->cover_x && travelled < DEN_UI_COVER)
            {
                m->started = now - (DEN_UI_COVER - travelled);
                m->cover_y = old_y;
            }
            m->duration = DEN_UI_COVER;
        }
        m->scroll = scroll ? (first > m->first ? 1 : -1) : 0;
        for (i=0;i<5;i++)
            m->from[i] = changed ? 0 : m->eq_change && m->progress<256u ?
                (int8_t)den_ui_between(m->from[i],m->levels[i],m->progress) : m->levels[i];
    }
    /* Integrate only presented, playing time. A pause or a return from
     * another pane must not move the label through the missed interval. */
    if (player && m->pane==DEN_UI_NP_VIEW_LYRICS && np->view==DEN_UI_NP_VIEW_LYRICS &&
        m->playing && np->playing) m->rotation+=now-m->sampled;
    if (m->track_change)
    {
        m->track_progress=(uint16_t)den_ui_ease(now-m->track_at,DEN_UI_PAGE);
        if (m->track_progress==256u) m->track_change=0;
    }
    sample_navigation(m,r,now,changed);
    if (m->pending_order && r->active == DEN_UI_SCREEN_NOW_PLAYING &&
        np->view == DEN_UI_NP_VIEW_QUEUE)
    {
        m->pending_order = 0;
        m->reorder = 1;
        m->reorder_at = now;
    }
    if (now-m->reorder_at >= DEN_UI_COVER || r->active != DEN_UI_SCREEN_NOW_PLAYING ||
        np->view != DEN_UI_NP_VIEW_QUEUE) m->reorder = 0;
    uint8_t slot = r->history_open ? (uint8_t)(r->history_index+1u) : 0u;
    int new_round = slot != m->history_slot;
    m->history_slot = slot;
    if (changed || home || new_round)
    {
        m->pulse = now;
        m->phase = 0;
        m->preview_active = 0;
    }
    uint32_t cycle = (now-m->pulse)%1280000u;
    m->sweep = (uint16_t)den_ui_ease(cycle,1280000u);
    m->rhythm = (uint16_t)(cycle/5000u);
    if (m->preview_active)
        m->preview = (uint16_t)den_ui_ease(now-m->preview_at,DEN_UI_TRACK_TIME);
    m->phase=(uint8_t)(((now-m->pulse)/160000u)&31u);
    m->ready = 1;
    m->screen = (uint8_t)r->active;
    m->home = r->root.selected;
    m->last_index = (uint8_t)(r->root.preview_index+(m->preview_active && m->preview>=128u));
    m->first = first;
    m->playing = np->playing;
    m->volume = np->volume_visible;
    m->queue = np->queue_count;
    m->selection = np->queue_selected;
    m->carry = np->queue_carrying;
    for (i=0;i<5;i++) m->levels[i] = r->equalizer.levels_db[i];
    m->sampled = now;
    m->progress = (uint16_t)den_ui_ease(now-m->started,m->duration);
    /* Keep the marker attached to quick reversals. The preview settles
     * independently, after the marker has reached its row. */
    unsigned follow = den_ui_ease(now-m->started,DEN_UI_SELECT);
    m->marker = (int16_t)den_ui_between(m->origin,0,follow);
    if (m->progress == 256u)
    {
        m->duration = m->cover_x = m->cover_y = m->card = 0;
        m->volume_change = m->play_change = m->queue_change = 0;
        m->home_change = m->eq_change = 0;
        m->intro = m->toggle = m->moving = 0;
        m->scroll = 0;
    }
}

/* The 68 px tile belongs to both screens. Keep just its coordinates
 * across frames and borrow the populated detail tile on each draw. */
static den_err draw_card(den_ui_frame *f,const den_ui_router *r)
{
    const den_ui_motion *m=&f->motion;
    const den_ui_router_library *l=&r->library;
    unsigned t=m->card==r->active ? 256u-m->progress : m->progress;
    int artist=m->card==DEN_UI_SCREEN_ARTISTS;
    den_err status;
    if (t<128u)
    {
        status=artist ? den_ui_artists_draw(f,l->artists) : den_ui_playlists_draw(f,l->playlists);
        if (status!=DEN_OK) return status;
        (void)den_ui_fill(f,(den_ui_rect){(uint16_t)(m->cover_x-2),(uint16_t)(m->cover_y-2),72,72},DEN_UI_GROUND);
        den_ui_fade(f,(den_ui_rect){0,33,320,207},den_ui_ease(128u-t,128u));
        den_ui_fade(f,(den_ui_rect){0,0,260,32},den_ui_ease(128u-t,48u));
    }
    else
    {
        status=artist ? den_ui_artist_detail_draw(f,l->artist_detail) :
                        den_ui_playlist_detail_draw(f,l->playlist_detail);
        if (status!=DEN_OK) return status;
        (void)den_ui_fill(f,(den_ui_rect){12,42,68,68},DEN_UI_GROUND);
        den_ui_fade(f,(den_ui_rect){0,0,260,32},den_ui_ease(t-128u,48u));
        den_ui_fade(f,(den_ui_rect){0,33,320,84},den_ui_ease(t>241u ? t-241u : 0u,15u));
        den_ui_fade(f,(den_ui_rect){0,117,320,123},den_ui_ease(t-128u,112u));
    }
    uint16_t x=(uint16_t)den_ui_between(m->cover_x,12,t);
    uint16_t y=(uint16_t)(den_ui_between(m->cover_y,42,t)-(int)((t*(256u-t))>>12));
    if (t<32u) den_ui_tile_outline(f,x,y,68);
    if (artist)
        den_ui_artists_draw_tile_68(f,x,y,l->artist_detail->meta.monogram,l->artist_detail->meta.name,1u);
    else
        den_ui_playlists_draw_mosaic_68(f,x,y,l->playlist_detail->meta.cover_68,
                                        l->playlist_detail->meta.mosaic_kinds);
    return DEN_OK;
}

static den_err draw_screen(den_ui_frame *frame, const den_ui_router *router)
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

    if ((frame->motion.card==DEN_UI_SCREEN_ARTISTS && router->library.artists && router->library.artist_detail) ||
        (frame->motion.card==DEN_UI_SCREEN_PLAYLISTS && router->library.playlists && router->library.playlist_detail))
        return draw_card(frame,router);

    if (frame->motion.card==DEN_UI_SCREEN_ALBUMS && router->library.albums && router->library.album_info)
    {
        unsigned t = frame->motion.progress;
        unsigned to_detail = active == DEN_UI_SCREEN_ALBUM_INFO ? t : 256u-t;
        den_err status;
        if (to_detail < 128u)
        {
            frame->motion.progress = (uint16_t)(256u-to_detail);
            status = den_ui_albums_draw(frame,router->library.albums);
        }
        else
        {
            frame->motion.progress = (uint16_t)to_detail;
            status = den_ui_album_info_draw(frame,router->library.album_info);
        }
        frame->motion.progress = (uint16_t)t;
        return status;
    }
    switch (router->active)
    {
    case DEN_UI_SCREEN_ROOT:
        return draw_home(frame, router);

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
        return grouped_settings(frame, router);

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
        if (router->extras_page >= EXTRAS_LISTENING)
            return draw_listening(frame, router);
        if (router->extras_page)
            return draw_discovery(frame, router);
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

den_err den_ui_router_draw(den_ui_frame *frame, const den_ui_router *router)
{
    den_err status = draw_screen(frame,router);
    if (status != DEN_OK) return status;
    if (frame->motion.intro && is_game(router->active) && !router->game_options)
    {
        unsigned t = frame->motion.progress;
        unsigned slot = (unsigned)router->active-DEN_UI_SCREEN_GAME2048;
        /* The glyph expands from a single stamp. Fade it away before
         * revealing the board, keeping the heading and margins steady. */
        /* Reveal from the centre out in bands. Each band has a soft
         * leading edge instead of the old hard rectangle. */
        for (int j=0;j<26;j++)
        {
            int distance = j<13 ? 12-j : j-13;
            unsigned begin = (unsigned)(52+distance*7);
            den_ui_fade(frame,(den_ui_rect){0,(uint16_t)(33+j*8),320,8},
                        den_ui_ease(t>begin ? t-begin : 0u,120u));
        }
        if (slot==DEN_UI_GAME_2048 && t<212u)
        {
            /* The four coloured squares separate and land at the four
             * corners of the playing area as its inner cells appear. */
            unsigned flight=den_ui_ease(t,212u);
            int spread=den_ui_between(12,66,flight);
            int half=den_ui_between(9,20,flight);
            for (int k=0;k<4;k++)
            {
                int x=160+((k&1)?spread:-spread);
                int y=126+((k&2)?spread:-spread);
                den_ui_rect tile={(uint16_t)(x-half),(uint16_t)(y-half),
                                  (uint16_t)(2*half),(uint16_t)(2*half)};
                (void)den_ui_fill(frame,tile,DEN_UI_ACCENT);
                den_ui_fade(frame,tile,den_ui_ease(212u-t,150u));
            }
        }
        else if (t<156u)
        {
            int side=den_ui_between(48,92,t);
            int x=160-side/2, y=132-side/2;
            den_ui_rect stamp={(uint16_t)x,(uint16_t)y,(uint16_t)side,(uint16_t)side};
            (void)den_ui_fill(frame,stamp,DEN_UI_ACCENT);
            for (int j=0;j<11;j++) for (int i=0;i<11;i++)
            {
                if (!(icons[slot][j] & (1024u>>i))) continue;
                int x0=((i+2)*side+7)/15, y0=((j+2)*side+7)/15;
                int x1=((i+3)*side+7)/15, y1=((j+3)*side+7)/15;
                (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+x0),(uint16_t)(y+y0),
                    (uint16_t)(x1-x0),(uint16_t)(y1-y0)},DEN_UI_GROUND);
            }
            den_ui_fade(frame,stamp,den_ui_ease(156u-t,110u));
        }
    }
    /* Leave the header and the A-Z rail steady. Covers arrive first,
     * with a short diagonal delay rather than a whole-screen flash. */
    den_ui_screen screen=router->active;
    if (frame->motion.direction && (screen==DEN_UI_SCREEN_ALBUMS ||
        screen==DEN_UI_SCREEN_ARTISTS || screen==DEN_UI_SCREEN_PLAYLISTS ||
        screen==DEN_UI_SCREEN_PODCASTS || screen==DEN_UI_SCREEN_AUDIOBOOKS))
    {
        unsigned step=(screen==DEN_UI_SCREEN_ALBUMS || screen==DEN_UI_SCREEN_ARTISTS) ? 90u : 102u;
        for (unsigned j=0;j<2;j++) for (unsigned i=0;i<3;i++)
        {
            unsigned phase=den_ui_arrival(&frame->motion,2u*(i+j));
            den_ui_rect tile={(uint16_t)(10u+i*step),
                (uint16_t)(38+98*(int)j+den_ui_arrival_y(&frame->motion,3u*j)),72,72};
            den_ui_fade(frame,tile,152u+((phase*104u)>>8));
        }
    }
    if (frame->motion.append)
    {
        unsigned t = den_ui_ease(frame->motion.sampled-frame->motion.append_at,DEN_UI_TRACK_TIME);
        int x = den_ui_between(42,278,t), y = den_ui_between(65,13,t);
        int size = den_ui_between(25,9,t);
        const den_rgb565 *cover = NULL;
        if (frame->motion.previous == DEN_UI_SCREEN_ALBUM_INFO && router->library.album_info)
            cover = router->library.album_info->meta.cover_68;
        if (frame->motion.previous == DEN_UI_SCREEN_PLAYLIST_DETAIL && router->library.playlist_detail)
            cover = router->library.playlist_detail->meta.cover_68;
        if (cover)
        {
            static const unsigned steps[] = {1934,1740,1582,1450,1339,1243,1160,1088,1024,
                                             967,916,870,828,791,756,725,696};
            unsigned stride = steps[size-9];
            for (int j=0;j<size;j++) for (int i=0;i<size;i++)
            {
                unsigned sx = ((unsigned)i*stride)>>8, sy = ((unsigned)j*stride)>>8;
                if (sx>67) sx=67;
                if (sy>67) sy=67;
                den_ui_frame_fill_clipped_rgb(frame,(uint16_t)(x+i),(uint16_t)(y+j),1,1,cover[sy*68+sx]);
            }
        }
        else
        {
        (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)x,(uint16_t)y,(uint16_t)size,(uint16_t)size},DEN_UI_ACCENT);
        (void)den_ui_fill(frame,(den_ui_rect){(uint16_t)(x+size/3),(uint16_t)(y+size/3),
            (uint16_t)(size/3),(uint16_t)(size/3)},DEN_UI_GROUND);
        }
        for (int j=0;j<3;j++)
            (void)den_ui_fill(frame,(den_ui_rect){290,(uint16_t)(12+j*4),12,2},DEN_UI_INK);
    }
    return status;
}
