/* den_prefs_settings.c — the type-1 byte settings, eq_custom, settings_ts,
 * and the type-2 resume records, split from den_prefs.c.
 *
 * Every byte-valued setting is a one-line call into den_prefs_load_byte /
 * den_prefs_save_byte from the core module; only the settings with a
 * validated domain (sleep timer, sleep album, battery icon, brightness,
 * player layout) or a multi-byte payload (eq_custom, settings_ts, resume)
 * carry a function of their own beyond that call. Each multi-byte record
 * gets a small focused visitor rather than sharing a monolithic scan
 * struct, so a reader of this file sees one record format at a time.
 */
#include "den_prefs_settings.h"

#include <stddef.h>

/* --- the plain byte settings -------------------------------------------- */
/* Each pair is load-then-save against den_prefs_load_byte / den_prefs_save_byte.
 * The key is the setting's identity; the store does not interpret the byte. */

den_err den_prefs_load_accent(den_prefs *prefs, uint8_t *accent)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_ACCENT, accent);
}

den_err den_prefs_save_accent(den_prefs *prefs, uint8_t accent)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_ACCENT, accent);
}

den_err den_prefs_load_backlight(den_prefs *prefs, uint8_t *index)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_BACKLIGHT, index);
}

den_err den_prefs_save_backlight(den_prefs *prefs, uint8_t index)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_BACKLIGHT, index);
}

den_err den_prefs_load_shuffle(den_prefs *prefs, uint8_t *enabled)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_SHUFFLE, enabled);
}

den_err den_prefs_save_shuffle(den_prefs *prefs, uint8_t enabled)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_SHUFFLE, enabled);
}

den_err den_prefs_load_repeat(den_prefs *prefs, uint8_t *repeat)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_REPEAT, repeat);
}

den_err den_prefs_save_repeat(den_prefs *prefs, uint8_t repeat)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_REPEAT, repeat);
}

den_err den_prefs_load_volume_limit(den_prefs *prefs, uint8_t *level)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_VOLUME_LIMIT, level);
}

den_err den_prefs_save_volume_limit(den_prefs *prefs, uint8_t level)
{
    if (level >= DEN_PREFS_VOLUME_LIMIT_LEVELS)
        return DEN_ERR_ARGUMENT;
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_VOLUME_LIMIT, level);
}

den_err den_prefs_load_playback_speed(den_prefs *prefs, uint8_t *speed)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_PLAYBACK_SPEED, speed);
}

den_err den_prefs_save_playback_speed(den_prefs *prefs, uint8_t speed)
{
    if (speed >= DEN_PREFS_PLAYBACK_SPEED_LEVELS)
        return DEN_ERR_ARGUMENT;
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_PLAYBACK_SPEED, speed);
}

den_err den_prefs_load_eq_preset(den_prefs *prefs, uint8_t *preset)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_EQ_PRESET, preset);
}

den_err den_prefs_save_eq_preset(den_prefs *prefs, uint8_t preset)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_EQ_PRESET, preset);
}

den_err den_prefs_load_volume(den_prefs *prefs, uint8_t *volume)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_VOLUME, volume);
}

den_err den_prefs_save_volume(den_prefs *prefs, uint8_t volume)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_VOLUME, volume);
}

den_err den_prefs_load_album_view(den_prefs *prefs, uint8_t *is_list)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_ALBUM_VIEW, is_list);
}

den_err den_prefs_save_album_view(den_prefs *prefs, uint8_t is_list)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_ALBUM_VIEW, is_list);
}

den_err den_prefs_load_show_format(den_prefs *prefs, uint8_t *enabled)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_SHOW_FORMAT, enabled);
}

den_err den_prefs_save_show_format(den_prefs *prefs, uint8_t enabled)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_SHOW_FORMAT, enabled);
}

den_err den_prefs_load_replaygain(den_prefs *prefs, uint8_t *mode)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_REPLAYGAIN, mode);
}

den_err den_prefs_save_replaygain(den_prefs *prefs, uint8_t mode)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_REPLAYGAIN, mode);
}

den_err den_prefs_load_game_options(den_prefs *prefs, uint8_t *flags)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_GAME_OPTIONS, flags);
}

den_err den_prefs_save_game_options(den_prefs *prefs, uint8_t flags)
{
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_GAME_OPTIONS, flags);
}

/* --- the byte settings with a validated domain --------------------------- */

den_err den_prefs_load_brightness(den_prefs *prefs, uint8_t *index)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_BRIGHTNESS, index);
}

den_err den_prefs_save_brightness(den_prefs *prefs, uint8_t index)
{
    if (index >= 4u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_BRIGHTNESS, index);
}

den_err den_prefs_load_battery_icon(den_prefs *prefs, uint8_t *always_visible)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_BATTERY_ICON,
                               always_visible);
}

den_err den_prefs_save_battery_icon(den_prefs *prefs, uint8_t always_visible)
{
    if (always_visible > 1u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_BATTERY_ICON,
                               always_visible);
}

den_err den_prefs_load_player(den_prefs *prefs, uint8_t *value)
{
    return den_prefs_load_byte(prefs, DEN_PREFS_KEY_PLAYER, value);
}

den_err den_prefs_save_player(den_prefs *prefs, uint8_t value)
{
    if (value > 5u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_PLAYER, value);
}

den_err den_prefs_load_sleep_timer(den_prefs *prefs, uint8_t *minutes)
{
    uint8_t value = 0u;
    den_err err;

    if (minutes == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    err = den_prefs_load_byte(prefs, DEN_PREFS_KEY_SLEEP_TIMER, &value);
    if (err != DEN_OK)
    {
        return err;
    }
    if (den_prefs_sleep_timer_valid(value) == 0u)
    {
        return DEN_ERR_ARGUMENT;
    }
    *minutes = value;
    return DEN_OK;
}

den_err den_prefs_save_sleep_timer(den_prefs *prefs, uint8_t minutes)
{
    if (den_prefs_sleep_timer_valid(minutes) == 0u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_SLEEP_TIMER, minutes);
}

den_err den_prefs_load_sleep_album(den_prefs *prefs, uint8_t *active)
{
    uint8_t value = 0u;
    den_err err;

    if (active == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    err = den_prefs_load_byte(prefs, DEN_PREFS_KEY_SLEEP_ALBUM, &value);
    if (err != DEN_OK)
    {
        return err;
    }
    if (value > 1u)
    {
        return DEN_ERR_ARGUMENT;
    }
    *active = value;
    return DEN_OK;
}

den_err den_prefs_save_sleep_album(den_prefs *prefs, uint8_t active)
{
    if (active > 1u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return den_prefs_save_byte(prefs, DEN_PREFS_KEY_SLEEP_ALBUM, active);
}

/* --- eq_custom: one 6-byte record, active flag + five signed bands -------- */

struct prefs_eq_custom_scan
{
    uint8_t found;
    den_prefs_eq_custom eq;
};

static den_state_status prefs_visit_eq_custom(void *context, uint16_t type,
                                              uint32_t key,
                                              const void *payload,
                                              uint32_t length)
{
    struct prefs_eq_custom_scan *scan =
        (struct prefs_eq_custom_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_SETTING)
        && (key == DEN_PREFS_KEY_EQ_CUSTOM)
        && (length == DEN_PREFS_EQ_CUSTOM_BYTES))
    {
        scan->found = 1u;
        scan->eq.active = (bytes[0] != 0u) ? 1u : 0u;
        for (i = 0u; i < 5u; ++i)
        {
            scan->eq.bands[i] = (int8_t)bytes[1u + i];
        }
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_eq_custom(den_prefs *prefs, den_prefs_eq_custom *out)
{
    struct prefs_eq_custom_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.found = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_eq_custom, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.eq;
    return DEN_OK;
}

den_err den_prefs_save_eq_custom(den_prefs *prefs,
                                 const den_prefs_eq_custom *eq)
{
    uint8_t payload[DEN_PREFS_EQ_CUSTOM_BYTES];
    uint32_t i;

    if ((prefs == NULL) || (eq == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    payload[0] = (eq->active != 0u) ? 1u : 0u;
    for (i = 0u; i < 5u; ++i)
    {
        payload[1u + i] = (uint8_t)eq->bands[i];
    }
    return den_prefs_append(prefs, DEN_PREFS_TYPE_SETTING,
                            DEN_PREFS_KEY_EQ_CUSTOM, payload,
                            (uint32_t)sizeof payload);
}

/* --- settings_ts: one 8-byte little-endian companion timestamp ------------- */

struct prefs_u64_scan
{
    uint32_t key;
    uint8_t found;
    uint64_t value;
};

static den_state_status prefs_visit_u64(void *context, uint16_t type,
                                        uint32_t key, const void *payload,
                                        uint32_t length)
{
    struct prefs_u64_scan *scan = (struct prefs_u64_scan *)context;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_SETTING) && (key == scan->key)
        && (length == 8u))
    {
        scan->found = 1u;
        scan->value = den_prefs_le64((const uint8_t *)payload);
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_settings_ts(den_prefs *prefs, uint64_t *ts)
{
    struct prefs_u64_scan scan;

    if ((prefs == NULL) || (ts == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.key = DEN_PREFS_KEY_SETTINGS_TS;
    scan.found = 0u;
    scan.value = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_u64, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    *ts = scan.value;
    return DEN_OK;
}

den_err den_prefs_save_settings_ts(den_prefs *prefs, uint64_t ts)
{
    uint8_t payload[8];

    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    den_prefs_put64(payload, ts);
    return den_prefs_append(prefs, DEN_PREFS_TYPE_SETTING,
                            DEN_PREFS_KEY_SETTINGS_TS, payload,
                            (uint32_t)sizeof payload);
}

/* --- resume: type 2, keyed by the hash's low word, high word in payload ---- */

struct prefs_resume_scan
{
    uint32_t key;
    uint32_t want_high;
    uint8_t found;
    uint32_t elapsed_ms;
};

static den_state_status prefs_visit_resume(void *context, uint16_t type,
                                           uint32_t key, const void *payload,
                                           uint32_t length)
{
    struct prefs_resume_scan *scan = (struct prefs_resume_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_RESUME) && (key == scan->key)
        && (length == DEN_PREFS_RESUME_BYTES)
        && (den_prefs_le32(&bytes[0]) == scan->want_high))
    {
        scan->found = 1u;
        scan->elapsed_ms = den_prefs_le32(&bytes[4]);
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_resume(den_prefs *prefs, uint64_t content_hash,
                              uint32_t *elapsed_ms)
{
    struct prefs_resume_scan scan;

    if ((prefs == NULL) || (elapsed_ms == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.key = (uint32_t)(content_hash & 0xFFFFFFFFu);
    scan.want_high = (uint32_t)(content_hash >> 32);
    scan.found = 0u;
    scan.elapsed_ms = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_resume, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    *elapsed_ms = scan.elapsed_ms;
    return DEN_OK;
}

den_err den_prefs_save_resume(den_prefs *prefs, uint64_t content_hash,
                              uint32_t elapsed_ms)
{
    uint8_t payload[DEN_PREFS_RESUME_BYTES];

    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    den_prefs_put32(&payload[0], (uint32_t)(content_hash >> 32));
    den_prefs_put32(&payload[4], elapsed_ms);
    den_prefs_put32(&payload[8], 0u);
    return den_prefs_append(prefs, DEN_PREFS_TYPE_RESUME,
                            (uint32_t)(content_hash & 0xFFFFFFFFu), payload,
                            (uint32_t)sizeof payload);
}

/* --- resumes: resolve many hashes in one sequential walk ------------------- */

struct prefs_resumes_scan
{
    const uint64_t *hashes;
    uint32_t count;
    uint32_t *elapsed_ms;
    uint8_t *found;
};

static den_state_status prefs_visit_resumes(void *context, uint16_t type,
                                            uint32_t key, const void *payload,
                                            uint32_t length)
{
    struct prefs_resumes_scan *scan = (struct prefs_resumes_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint64_t hash;
    uint32_t elapsed;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL))
        return DEN_STATE_OK;
    if ((type != DEN_PREFS_TYPE_RESUME) || (length != DEN_PREFS_RESUME_BYTES))
        return DEN_STATE_OK;
    hash = ((uint64_t)den_prefs_le32(&bytes[0]) << 32) | (uint64_t)key;
    elapsed = den_prefs_le32(&bytes[4]);
    for (i = 0u; i < scan->count; ++i)
    {
        if (scan->hashes[i] == hash)
        {
            scan->elapsed_ms[i] = elapsed;
            scan->found[i] = 1u;
        }
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_resumes(den_prefs *prefs, const uint64_t *hashes,
                               uint32_t count, uint32_t *elapsed_ms,
                               uint8_t *found)
{
    struct prefs_resumes_scan scan;
    uint32_t i;

    if ((prefs == NULL) || ((count > 0u) && ((hashes == NULL)
                                             || (elapsed_ms == NULL)
                                             || (found == NULL))))
    {
        return DEN_ERR_ARGUMENT;
    }
    for (i = 0u; i < count; ++i)
    {
        elapsed_ms[i] = 0u;
        found[i] = 0u;
    }
    if (count == 0u)
    {
        return (prefs->open != 0u) ? DEN_OK : DEN_ERR_STATE;
    }
    scan.hashes = hashes;
    scan.count = count;
    scan.elapsed_ms = elapsed_ms;
    scan.found = found;
    return den_prefs_read_log(prefs, prefs_visit_resumes, &scan);
}
