/* den_ui_router_settings.c — typed rows, settings state and grouped drawing. */
#include "den_ui_router_settings.h"
#include "den_ui_router_stack.h"

typedef enum den_ui_router_setting_kind
{
    DEN_UI_ROUTER_SETTING_NOOP = 0,
    DEN_UI_ROUTER_SETTING_OPTIONS,
    DEN_UI_ROUTER_SETTING_REPEAT,
    DEN_UI_ROUTER_SETTING_PLAYER_LAYOUT,
    DEN_UI_ROUTER_SETTING_PROGRESS,
    DEN_UI_ROUTER_SETTING_ACCENT,
    DEN_UI_ROUTER_SETTING_BATTERY,
    DEN_UI_ROUTER_SETTING_EQUALIZER,
    DEN_UI_ROUTER_SETTING_VOLUME_LIMIT
} den_ui_router_setting_kind;

typedef struct den_ui_router_setting_descriptor
{
    const char *label;
    const char *const *options;
    den_ui_router_setting_kind kind;
    uint8_t option_count;
    uint8_t initial_index;
    uint8_t default_index;
    uint8_t unknown_press;
    uint8_t boolean;
    uint8_t show_accent;
    den_err (*write)(den_ui_router *router, uint8_t index);
} den_ui_router_setting_descriptor;

static const char *const den_ui_settings_album_view[] = { "Covers", "List" };
static const char *const den_ui_settings_on_off[] = { "Off", "On" };
/* Level codes are persisted (settings.bin byte 12): 0=Off, 1=80%, 2=60%,
 * 3=70%, 4=85%, 5=90%. The labels must stay in code order. */
static const char *const den_ui_settings_volume_limits[] = {
    "Off", "80%", "60%", "70%", "85%", "90%"
};
/* Centre cycles monotonically by percentage: Off -> 60 -> 70 -> 80 -> 85 ->
 * 90 -> Off. Each entry is the next level code for the current one. */
static const uint8_t den_ui_settings_volume_limit_next[DEN_UI_ROUTER_VOLUME_LIMIT_LEVELS] = {
    2u, 4u, 3u, 1u, 5u, 0u
};
static const char *const den_ui_settings_speed[] = {
    "1.0x", "0.85x", "1.15x", "1.25x", "1.5x"
};
static const char *const den_ui_settings_backlight[] = {
    "5 s", "15 s", "30 s", "60 s", "Always on"
};
static const uint32_t den_ui_settings_backlight_ms[] = {
    5000u, 15000u, 30000u, 60000u, 0u
};
static const char *const den_ui_settings_repeat[] = { "Off", "All", "One" };
static const char *const den_ui_settings_replaygain[] = { "Off", "Track", "Album" };
static const char *const den_ui_settings_brightness[] = { "25%", "50%", "75%", "100%" };
static const uint8_t den_ui_settings_brightness_levels[] = {
    0x10u, 0x20u, 0x30u, 0x3Fu
};
static const char *const den_ui_settings_battery[] = { "When charging", "Always" };
static const char *const den_ui_settings_layouts[] = { "Beside cover", "Sleeve" };
static const char *const den_ui_settings_styles[] = {
    "Studio", "Playhead", "Waveform"
};

static den_err den_ui_settings_write_replaygain(den_ui_router *router,
                                                uint8_t index)
{
    return den_ui_router_set_replaygain(router, (den_ui_rg_mode)index);
}

/* One descriptor owns the row's label, initial value, option cycle, unknown
 * value policy, grouped switch bit, motion classification and typed writer. */
static const den_ui_router_setting_descriptor
    den_ui_settings_descriptors[] = {
    { "Album view", den_ui_settings_album_view, DEN_UI_ROUTER_SETTING_OPTIONS,
      2u, 0u, 0u, 0u, 0u, 0u, den_ui_router_set_album_view_list },
    { "Format & bitrate", den_ui_settings_on_off, DEN_UI_ROUTER_SETTING_OPTIONS,
      2u, 1u, 1u, 1u, 1u, 0u, den_ui_router_set_show_format },
    { "Equalizer", NULL, DEN_UI_ROUTER_SETTING_EQUALIZER,
      0u, 0u, 0u, 0u, 0u, 0u, NULL },
    { "Smart shuffling", den_ui_settings_on_off, DEN_UI_ROUTER_SETTING_OPTIONS,
      2u, 0u, 0u, 1u, 1u, 0u, den_ui_router_set_shuffle },
    { "Backlight timeout", den_ui_settings_backlight, DEN_UI_ROUTER_SETTING_OPTIONS,
      5u, 1u, 1u, 1u, 0u, 0u, den_ui_router_set_backlight_index },
    { "Volume limit", den_ui_settings_volume_limits, DEN_UI_ROUTER_SETTING_VOLUME_LIMIT,
      DEN_UI_ROUTER_VOLUME_LIMIT_LEVELS, 0u, 0u, 0u, 0u, 0u,
      den_ui_router_set_volume_limit_level },
    { "About", NULL, DEN_UI_ROUTER_SETTING_NOOP,
      0u, 0u, 0u, 0u, 0u, 0u, NULL },
    { "Accent colour", NULL, DEN_UI_ROUTER_SETTING_ACCENT,
      0u, 0u, 0u, 0u, 0u, 1u, NULL },
    { "Repeat", den_ui_settings_repeat, DEN_UI_ROUTER_SETTING_REPEAT,
      3u, 0u, 0u, 0u, 0u, 0u, NULL },
    { "ReplayGain", den_ui_settings_replaygain, DEN_UI_ROUTER_SETTING_OPTIONS,
      3u, 0u, 0u, 1u, 0u, 0u, den_ui_settings_write_replaygain },
    { "Brightness", den_ui_settings_brightness, DEN_UI_ROUTER_SETTING_OPTIONS,
      4u, 1u, 1u, 2u, 0u, 0u, den_ui_router_set_brightness_index },
    { "Battery icon", den_ui_settings_battery, DEN_UI_ROUTER_SETTING_BATTERY,
      2u, 0u, 0u, 0u, 0u, 0u, NULL },
    { "Now Playing", den_ui_settings_layouts, DEN_UI_ROUTER_SETTING_PLAYER_LAYOUT,
      2u, 0u, 0u, 0u, 0u, 0u, NULL },
    { "Progress bar", den_ui_settings_styles, DEN_UI_ROUTER_SETTING_PROGRESS,
      3u, 0u, 0u, 0u, 0u, 0u, NULL },
    { "Playback speed", den_ui_settings_speed, DEN_UI_ROUTER_SETTING_OPTIONS,
      DEN_UI_ROUTER_PLAYBACK_SPEED_LEVELS, 0u, 0u, 0u, 0u, 0u,
      den_ui_router_set_playback_speed }
};

typedef char den_ui_settings_rows_are_counted[
    (sizeof(den_ui_settings_descriptors) / sizeof(den_ui_settings_descriptors[0])
     == DEN_UI_ROUTER_ROWS + 1u) ? 1 : -1];
typedef char den_ui_settings_backlight_is_counted[
    (sizeof(den_ui_settings_backlight_ms) / sizeof(den_ui_settings_backlight_ms[0])
     == DEN_UI_ROUTER_BACKLIGHT_OPTIONS) ? 1 : -1];
typedef char den_ui_settings_brightness_is_counted[
    (sizeof(den_ui_settings_brightness_levels)
     / sizeof(den_ui_settings_brightness_levels[0])
     == DEN_UI_ROUTER_BRIGHTNESS_OPTIONS) ? 1 : -1];

static const den_ui_setting_row den_ui_settings_sections[] = {
    { "Audio", "5", 0u }, { "Customisation", "5", 0u },
    { "System information", "3", 0u }, { "Other Settings", "3", 0u }
};
static const uint8_t den_ui_settings_group_size[] = { 4u, 6u, 5u, 3u, 3u };
static const uint8_t den_ui_settings_groups[][6] = {
    { 2u, 5u, 9u, 3u, 8u, DEN_UI_ROUTER_ROW_PLAYBACK_SPEED },
    { 0u, 1u, 7u, 12u, 13u },
    { 6u, 6u, 6u, 0u, 0u },
    { 4u, 10u, 11u, 0u, 0u }
};

static const char den_ui_settings_about_default[] =
    "DenPod 0.2.0 GPL-2.0-or-later";
static const char *const den_ui_settings_eq_presets[DEN_UI_ROUTER_EQ_PRESETS] = {
    "Off", "Flat", "Warm", "Rock", "Jazz", "Classical", "Vocal"
};

static uint8_t den_ui_settings_str_eq(const char *a, const char *b)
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

static uint8_t den_ui_settings_find_option(
    const den_ui_router_setting_descriptor *descriptor, const char *value)
{
    uint8_t i;

    for (i = 0u; i < descriptor->option_count; i++)
    {
        if (den_ui_settings_str_eq(value, descriptor->options[i]) != 0u)
        {
            return i;
        }
    }
    return descriptor->option_count;
}

static uint8_t den_ui_settings_option_or_default(const den_ui_router *router,
                                                 uint32_t row)
{
    const den_ui_router_setting_descriptor *descriptor =
        &den_ui_settings_descriptors[row];
    uint8_t found = den_ui_settings_find_option(
        descriptor, router->setting_rows[row].value);

    return (found < descriptor->option_count) ? found : descriptor->default_index;
}

static void den_ui_settings_toggle(den_ui_router *router, uint32_t row)
{
    const den_ui_router_setting_descriptor *descriptor =
        &den_ui_settings_descriptors[row];

    switch (descriptor->kind)
    {
    case DEN_UI_ROUTER_SETTING_OPTIONS:
    {
        uint8_t next = den_ui_settings_find_option(
            descriptor, router->setting_rows[row].value);
        if (next >= descriptor->option_count)
        {
            next = descriptor->unknown_press;
        }
        else
        {
            next++;
            if (next >= descriptor->option_count)
            {
                next = 0u;
            }
        }
        (void)descriptor->write(router, next);
        break;
    }
    case DEN_UI_ROUTER_SETTING_REPEAT:
    {
        den_ui_np_repeat current = den_ui_router_repeat(router);
        den_ui_np_repeat next = DEN_UI_NP_REPEAT_OFF;

        if (current == DEN_UI_NP_REPEAT_OFF)
        {
            next = DEN_UI_NP_REPEAT_ALL;
        }
        else if (current == DEN_UI_NP_REPEAT_ALL)
        {
            next = DEN_UI_NP_REPEAT_ONE;
        }
        (void)den_ui_router_set_repeat(router, next);
        break;
    }
    case DEN_UI_ROUTER_SETTING_PLAYER_LAYOUT:
        (void)den_ui_router_set_player(router,
                                       router->now_playing.layout ^ 1u,
                                       router->now_playing.progress_style);
        break;
    case DEN_UI_ROUTER_SETTING_PROGRESS:
    {
        uint8_t next = (uint8_t)(router->now_playing.progress_style + 1u);
        (void)den_ui_router_set_player(router, router->now_playing.layout,
                                       next == DEN_UI_NP_STYLE_COUNT ? 0u : next);
        break;
    }
    case DEN_UI_ROUTER_SETTING_ACCENT:
    {
        den_ui_accent next = router->accent;
        den_ui_settings_cycle_accent(&next, 1);
        (void)den_ui_router_set_accent(router, next);
        break;
    }
    case DEN_UI_ROUTER_SETTING_BATTERY:
        (void)den_ui_router_set_battery_always_visible(
            router, (uint8_t)((router->battery_always_visible != 0u) ? 0u : 1u));
        break;
    case DEN_UI_ROUTER_SETTING_EQUALIZER:
        (void)den_ui_router_push(router, DEN_UI_SCREEN_EQUALIZER);
        break;
    case DEN_UI_ROUTER_SETTING_VOLUME_LIMIT:
    {
        uint8_t cur = den_ui_router_volume_limit_level(router);
        uint8_t next = (cur < DEN_UI_ROUTER_VOLUME_LIMIT_LEVELS)
            ? den_ui_settings_volume_limit_next[cur] : 0u;
        (void)den_ui_router_set_volume_limit_level(router, next);
        break;
    }
    case DEN_UI_ROUTER_SETTING_NOOP:
    default:
        break;
    }
}

void den_ui_router_settings_init(den_ui_router *router)
{
    uint32_t i;

    for (i = 0u; i <= DEN_UI_ROUTER_ROW_PLAYBACK_SPEED; i++)
    {
        const den_ui_router_setting_descriptor *descriptor =
            &den_ui_settings_descriptors[i];
        router->setting_rows[i].label = descriptor->label;
        router->setting_rows[i].value = (descriptor->options != NULL)
            ? descriptor->options[descriptor->initial_index] : NULL;
        router->setting_rows[i].show_accent_swatch = descriptor->show_accent;
    }
    (void)den_ui_router_set_about_value(router, den_ui_settings_about_default);
    (void)den_ui_router_set_brightness_index(router, 1u);
    router->battery_percent_255 = 255u;
    router->battery_charging = 0u;
    router->battery_plugged = 0u;
    router->battery_always_visible = 0u;
    (void)den_ui_router_set_battery_always_visible(router, 0u);
    den_ui_settings_init(&router->settings, router->setting_rows,
                         DEN_UI_ROUTER_ROWS);
    router->settings.count_text = "14 items";
    router->playback_speed = 0u;
    router->category = router->category_row = 0u;
}

int den_ui_router_settings_move(den_ui_router *router, int32_t delta)
{
    uint8_t old = router->category_row;

    if ((delta > 0) && (router->category_row + 1u
                        < den_ui_settings_group_size[router->category]))
    {
        router->category_row++;
    }
    else if ((delta < 0) && (router->category_row != 0u))
    {
        router->category_row--;
    }
    if (router->category != 0u)
    {
        den_ui_settings_select(
            &router->settings,
            den_ui_settings_groups[router->category - 1u][router->category_row]);
    }
    return router->category_row != old;
}

int den_ui_router_settings_center(den_ui_router *router)
{
    uint32_t index;
    const char *before;

    if (router->category == 0u)
    {
        router->category = (uint8_t)(router->category_row + 1u);
        router->category_row = 0u;
        den_ui_settings_select(
            &router->settings, den_ui_settings_groups[router->category - 1u][0]);
        return 1;
    }
    if (router->category == 3u)
    {
        return 0;
    }
    index = den_ui_settings_groups[router->category - 1u][router->category_row];
    before = router->setting_rows[index].value;
    den_ui_settings_toggle(router, index);
    return (router->active != DEN_UI_SCREEN_SETTINGS)
           || (router->setting_rows[index].value != before);
}

den_err den_ui_router_settings_draw(den_ui_frame *frame,
                                    const den_ui_router *router)
{
    den_ui_settings view = router->settings;
    den_ui_setting_row rows[6];
    unsigned i;
    unsigned group = router->category;

    view.first = 0u;
    view.count = den_ui_settings_group_size[group];
    view.selected = router->category_row;
    view.rows = den_ui_settings_sections;
    view.heading = "Settings";
    view.count_text = NULL;
    if (group == 3u)
    {
        char charge[12];
        den_ui_games_fmt_u32(charge, sizeof charge,
            ((unsigned)router->battery_percent_255 * 100u + 128u) >> 8);
        rows[0] = router->setting_rows[DEN_UI_ROUTER_ROW_ABOUT];
        rows[1] = (den_ui_setting_row){ "Battery (%)", charge, 0u };
        rows[2] = (den_ui_setting_row){
            "Power", router->battery_charging ? "Charging" :
                     router->battery_plugged ? "Connected" : "Battery", 0u
        };
        view.heading = den_ui_settings_sections[2].label;
        view.rows = rows;
        view.count = 3u;
        return den_ui_settings_draw(frame, &view);
    }
    if (group != 0u)
    {
        for (i = 0u; i < view.count; i++)
        {
            unsigned key = den_ui_settings_groups[group - 1u][i];
            rows[i] = router->setting_rows[key];
            if (den_ui_settings_descriptors[key].boolean != 0u ||
                (key == DEN_UI_ROUTER_ROW_VOLUME_LIMIT &&
                 den_ui_router_volume_limit_level(router) == 0u))
            {
                view.switches |= (uint8_t)(1u << i);
            }
        }
        view.heading = den_ui_settings_sections[group - 1u].label;
        view.rows = rows;
    }
    return den_ui_settings_draw(frame, &view);
}

uint8_t den_ui_router_settings_boolean(const den_ui_router *router,
                                       uint32_t index, uint8_t *enabled)
{
    const den_ui_router_setting_descriptor *descriptor;
    uint8_t found;

    if ((router == NULL) || (enabled == NULL) || (index >= DEN_UI_ROUTER_ROWS))
    {
        return 0u;
    }
    descriptor = &den_ui_settings_descriptors[index];
    if (descriptor->boolean == 0u)
    {
        *enabled = 0u;
        return 0u;
    }
    found = den_ui_settings_find_option(descriptor,
                                        router->setting_rows[index].value);
    *enabled = (found == 1u) ? 1u : 0u;
    return (found < descriptor->option_count) ? 1u : 0u;
}

const char *den_ui_router_settings_section_label(unsigned index)
{
    return den_ui_settings_sections[index & 3u].label;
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
    return (router == NULL) ? DEN_UI_ACCENT_TERRACOTTA : router->accent;
}

uint8_t den_ui_router_shuffle(const den_ui_router *router)
{
    return (router != NULL && router->now_playing.shuffle != 0u) ? 1u : 0u;
}

den_err den_ui_router_set_shuffle(den_ui_router *router, uint8_t enabled)
{
    if ((router == NULL) || (enabled > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->now_playing.shuffle = enabled;
    router->setting_rows[DEN_UI_ROUTER_ROW_SHUFFLE].value =
        den_ui_settings_on_off[enabled];
    return DEN_OK;
}

den_ui_np_repeat den_ui_router_repeat(const den_ui_router *router)
{
    if (router == NULL)
    {
        return DEN_UI_NP_REPEAT_OFF;
    }
    if (router->now_playing.repeat == (uint8_t)DEN_UI_NP_REPEAT_ALL)
    {
        return DEN_UI_NP_REPEAT_ALL;
    }
    if (router->now_playing.repeat == (uint8_t)DEN_UI_NP_REPEAT_ONE)
    {
        return DEN_UI_NP_REPEAT_ONE;
    }
    return DEN_UI_NP_REPEAT_OFF;
}

den_err den_ui_router_set_repeat(den_ui_router *router,
                                 den_ui_np_repeat repeat)
{
    if ((router == NULL) || ((uint32_t)repeat > (uint32_t)DEN_UI_NP_REPEAT_ONE))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->now_playing.repeat = (uint8_t)repeat;
    router->setting_rows[DEN_UI_ROUTER_ROW_REPEAT].value =
        den_ui_settings_repeat[(uint8_t)repeat];
    return DEN_OK;
}

uint8_t den_ui_router_volume_limit(const den_ui_router *router)
{
    return (uint8_t)(den_ui_router_volume_limit_level(router) != 0u);
}

den_err den_ui_router_set_volume_limit(den_ui_router *router, uint8_t enabled)
{
    if (enabled > 1u)
        return DEN_ERR_ARGUMENT;
    return den_ui_router_set_volume_limit_level(router, enabled);
}

uint8_t den_ui_router_volume_limit_level(const den_ui_router *router)
{
    return router == NULL ? 0u : den_ui_settings_option_or_default(
        router, DEN_UI_ROUTER_ROW_VOLUME_LIMIT);
}

den_err den_ui_router_set_volume_limit_level(den_ui_router *router,
                                             uint8_t level)
{
    if ((router == NULL) || (level >= DEN_UI_ROUTER_VOLUME_LIMIT_LEVELS))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_VOLUME_LIMIT].value =
        den_ui_settings_volume_limits[level];
    return DEN_OK;
}

uint8_t den_ui_router_playback_speed(const den_ui_router *router)
{
    return router == NULL ? 0u : router->playback_speed;
}

den_err den_ui_router_set_playback_speed(den_ui_router *router, uint8_t speed)
{
    if ((router == NULL) || (speed >= DEN_UI_ROUTER_PLAYBACK_SPEED_LEVELS))
        return DEN_ERR_ARGUMENT;
    router->playback_speed = speed;
    router->setting_rows[DEN_UI_ROUTER_ROW_PLAYBACK_SPEED].value =
        den_ui_settings_speed[speed];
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
        if (den_ui_settings_str_eq(router->equalizer.preset_name,
                                   den_ui_settings_eq_presets[i]) != 0u)
        {
            return (uint8_t)i;
        }
    }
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
        (preset == 0u) ? NULL : den_ui_settings_eq_presets[preset];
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
    return (den_ui_settings_option_or_default(
                router, DEN_UI_ROUTER_ROW_ALBUM_VIEW) == 1u) ? 1u : 0u;
}

den_err den_ui_router_set_album_view_list(den_ui_router *router,
                                          uint8_t is_list)
{
    if ((router == NULL) || (is_list > 1u))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_ALBUM_VIEW].value =
        den_ui_settings_album_view[is_list];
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

den_err den_ui_router_set_player(den_ui_router *router, uint8_t layout,
                                 uint8_t style)
{
    if ((router == NULL) || (layout >= DEN_UI_NP_LAYOUT_COUNT)
        || (style >= DEN_UI_NP_STYLE_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->now_playing.layout = layout;
    router->now_playing.progress_style = style;
    router->setting_rows[DEN_UI_ROUTER_ROW_PLAYER_LAYOUT].value =
        den_ui_settings_layouts[layout];
    router->setting_rows[DEN_UI_ROUTER_ROW_PROGRESS].value =
        den_ui_settings_styles[style];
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
        den_ui_settings_on_off[enabled];
    return DEN_OK;
}

den_ui_rg_mode den_ui_router_replaygain(const den_ui_router *router)
{
    if (router == NULL)
    {
        return DEN_UI_RG_OFF;
    }
    return (den_ui_rg_mode)den_ui_settings_option_or_default(
        router, DEN_UI_ROUTER_ROW_REPLAYGAIN);
}

den_err den_ui_router_set_replaygain(den_ui_router *router,
                                     den_ui_rg_mode mode)
{
    if ((router == NULL) || ((uint32_t)mode >= (uint32_t)DEN_UI_RG_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_REPLAYGAIN].value =
        den_ui_settings_replaygain[(uint8_t)mode];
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
        int8_t value = bands_db[i];
        if (value < DEN_UI_EQ_MIN_DB)
        {
            value = DEN_UI_EQ_MIN_DB;
        }
        else if (value > DEN_UI_EQ_MAX_DB)
        {
            value = DEN_UI_EQ_MAX_DB;
        }
        router->equalizer.levels_db[i] = value;
    }
    router->eq_custom_active = 1u;
    router->equalizer.preset_name = "Custom";
    return DEN_OK;
}

uint8_t den_ui_router_is_eq_custom(const den_ui_router *router)
{
    return (router != NULL && router->eq_custom_active != 0u) ? 1u : 0u;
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

den_err den_ui_router_set_about_value(den_ui_router *router, const char *text)
{
    uint32_t i;

    if ((router == NULL) || (text == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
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
    if (router == NULL)
    {
        return (uint8_t)DEN_UI_ROUTER_BACKLIGHT_DEFAULT_INDEX;
    }
    return den_ui_settings_option_or_default(router, DEN_UI_ROUTER_ROW_BACKLIGHT);
}

uint32_t den_ui_router_backlight_timeout_ms(const den_ui_router *router)
{
    return den_ui_settings_backlight_ms[den_ui_router_backlight_index(router)];
}

den_err den_ui_router_set_backlight_index(den_ui_router *router, uint8_t index)
{
    if ((router == NULL) || (index >= DEN_UI_ROUTER_BACKLIGHT_OPTIONS))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_BACKLIGHT].value =
        den_ui_settings_backlight[index];
    return DEN_OK;
}

uint8_t den_ui_router_brightness_index(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 1u;
    }
    return den_ui_settings_option_or_default(router, DEN_UI_ROUTER_ROW_BRIGHTNESS);
}

den_err den_ui_router_set_brightness_index(den_ui_router *router, uint8_t index)
{
    if ((router == NULL) || (index >= DEN_UI_ROUTER_BRIGHTNESS_OPTIONS))
    {
        return DEN_ERR_ARGUMENT;
    }
    router->setting_rows[DEN_UI_ROUTER_ROW_BRIGHTNESS].value =
        den_ui_settings_brightness[index];
    return DEN_OK;
}

uint8_t den_ui_router_brightness_level(const den_ui_router *router)
{
    if (router == NULL)
    {
        return 0x20u;
    }
    return den_ui_settings_brightness_levels[den_ui_router_brightness_index(router)];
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
    return (router != NULL && router->battery_always_visible != 0u) ? 1u : 0u;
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
        den_ui_settings_battery[always_visible];
    return DEN_OK;
}
