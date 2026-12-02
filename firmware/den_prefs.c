/* den_prefs.c — see den_prefs.h. The log owns the frames; this file owns what a
 * record means: one type, one key, one payload.
 *
 * Every read is one pass over the active bank, because the log is append-only
 * and its live set is "the last record for each (type, key)". A pass is bounded
 * by the bank's valid prefix, and the firmware asks for a setting when a screen
 * restores it rather than once per loop pass, so the cost is a boot-time scan
 * and not a steady-state one.
 */
#include "den_prefs.h"

#include <stddef.h>

/* One scan's answers. A setting is one byte; a resume record is the hash's high
 * word and a position. `want_high` is what the loader compares the payload
 * against, so a key collision in the low 32 bits is answered as "no record for
 * this track" rather than as another track's position. */
struct prefs_scan
{
    uint16_t type;
    uint32_t key;
    uint32_t want_high;
    uint8_t found_byte;
    uint8_t byte;
    uint8_t found_resume;
    uint32_t elapsed_ms;
};

static uint32_t prefs_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static void prefs_put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

/* The log streams every valid record in order, so the last matching record is
 * the live one and simply overwrites the one before it. A record for a type or
 * key this build does not know is ignored, which is how a later firmware can
 * add a setting without an older one refusing the partition. */
static den_state_status prefs_visit(void *context, uint16_t type, uint32_t key,
                                    const void *payload, uint32_t length)
{
    struct prefs_scan *scan = (struct prefs_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type != scan->type) || (key != scan->key))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_SETTING) && (length == 1u))
    {
        scan->found_byte = 1u;
        scan->byte = bytes[0];
    }
    else if ((type == DEN_PREFS_TYPE_RESUME)
             && (length == DEN_PREFS_RESUME_BYTES))
    {
        if (prefs_le32(&bytes[0]) == scan->want_high)
        {
            scan->found_resume = 1u;
            scan->elapsed_ms = prefs_le32(&bytes[4]);
        }
    }
    return DEN_STATE_OK;
}

static den_err prefs_scan_log(den_prefs *prefs, struct prefs_scan *scan)
{
    den_state_status status;

    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    status = den_state_log_read(&prefs->log, prefs->scratch,
                                (uint32_t)sizeof prefs->scratch, prefs_visit,
                                scan);
    if (status != DEN_STATE_OK)
    {
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

/* One append, with the one compaction this module performs when the active bank
 * is full: a setting is small and the next boot should still find it. */
static den_err prefs_append(den_prefs *prefs, uint16_t type, uint32_t key,
                            const void *payload, uint32_t length)
{
    den_state_status status;

    status = den_state_log_append(&prefs->log, type, key, payload, length);
    if (status == DEN_STATE_FULL)
    {
        status = den_state_log_compact(&prefs->log, prefs->scratch,
                                       (uint32_t)sizeof prefs->scratch);
        if (status == DEN_STATE_OK)
        {
            status = den_state_log_append(&prefs->log, type, key, payload,
                                          length);
        }
    }
    if (status != DEN_STATE_OK)
    {
        prefs->faults++;
        return DEN_ERR_STATE;
    }
    prefs->writes++;
    return DEN_OK;
}

static den_err prefs_load_byte(den_prefs *prefs, uint32_t key, uint8_t *value)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (value == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.type = DEN_PREFS_TYPE_SETTING;
    scan.key = key;
    scan.want_high = 0u;
    scan.found_byte = 0u;
    scan.byte = 0u;
    scan.found_resume = 0u;
    scan.elapsed_ms = 0u;
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_byte == 0u)
    {
        return DEN_ERR_STATE; /* nothing stored: the caller keeps its default */
    }
    *value = scan.byte;
    return DEN_OK;
}

static den_err prefs_save_byte(den_prefs *prefs, uint32_t key, uint8_t value)
{
    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    return prefs_append(prefs, DEN_PREFS_TYPE_SETTING, key, &value, 1u);
}

static void prefs_zero(den_prefs *prefs)
{
    uint8_t *bytes = (uint8_t *)prefs;
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof *prefs; ++i)
    {
        bytes[i] = 0u;
    }
}

static den_err prefs_open_log(den_prefs *prefs,
                              const struct den_state_media *media)
{
    den_state_status status;

    status = den_state_log_open(&prefs->log, media, prefs->index,
                                DEN_PREFS_INDEX_SLOTS);
    if (status != DEN_STATE_OK)
    {
        /* A partition that was never formatted is CORRUPT, and formatting it
         * here would be a write by surprise (§9.4). The caller boots on. */
        return DEN_ERR_STATE;
    }
    prefs->open = 1u;
    return DEN_OK;
}

den_err den_prefs_open_media(den_prefs *prefs,
                             const struct den_state_media *media)
{
    if ((prefs == NULL) || (media == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    prefs_zero(prefs);
    return prefs_open_log(prefs, media);
}

den_err den_prefs_open(den_prefs *prefs, struct den_ata *ata,
                       const struct den_ata_ident *ident, den_offset_t base,
                       den_offset_t length, void (*yield)(void *context),
                       void *yield_context)
{
    if ((prefs == NULL) || (ata == NULL) || (ident == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_zero(prefs);
    if (den_disk_open_state(&prefs->state, ata, ident, base, length, yield,
                            yield_context) != 0)
    {
        return DEN_ERR_STATE;
    }
    return prefs_open_log(prefs, &prefs->state.media);
}

den_err den_prefs_load_accent(den_prefs *prefs, uint8_t *accent)
{
    den_err err;

    err = prefs_load_byte(prefs, DEN_PREFS_KEY_ACCENT, accent);
    if (err == DEN_OK)
    {
        prefs->have_accent = 1u;
        prefs->accent = *accent;
    }
    return err;
}

den_err den_prefs_save_accent(den_prefs *prefs, uint8_t accent)
{
    den_err err;

    err = prefs_save_byte(prefs, DEN_PREFS_KEY_ACCENT, accent);
    if (err == DEN_OK)
    {
        prefs->have_accent = 1u;
        prefs->accent = accent;
    }
    return err;
}

den_err den_prefs_load_backlight(den_prefs *prefs, uint8_t *index)
{
    den_err err;

    err = prefs_load_byte(prefs, DEN_PREFS_KEY_BACKLIGHT, index);
    if (err == DEN_OK)
    {
        prefs->have_backlight = 1u;
        prefs->backlight = *index;
    }
    return err;
}

den_err den_prefs_save_backlight(den_prefs *prefs, uint8_t index)
{
    den_err err;

    err = prefs_save_byte(prefs, DEN_PREFS_KEY_BACKLIGHT, index);
    if (err == DEN_OK)
    {
        prefs->have_backlight = 1u;
        prefs->backlight = index;
    }
    return err;
}

den_err den_prefs_load_shuffle(den_prefs *prefs, uint8_t *enabled)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_SHUFFLE, enabled);
}

den_err den_prefs_save_shuffle(den_prefs *prefs, uint8_t enabled)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_SHUFFLE, enabled);
}

den_err den_prefs_load_repeat(den_prefs *prefs, uint8_t *repeat)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_REPEAT, repeat);
}

den_err den_prefs_save_repeat(den_prefs *prefs, uint8_t repeat)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_REPEAT, repeat);
}

den_err den_prefs_load_volume_limit(den_prefs *prefs, uint8_t *enabled)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_VOLUME_LIMIT, enabled);
}

den_err den_prefs_save_volume_limit(den_prefs *prefs, uint8_t enabled)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_VOLUME_LIMIT, enabled);
}

den_err den_prefs_load_eq_preset(den_prefs *prefs, uint8_t *preset)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_EQ_PRESET, preset);
}

den_err den_prefs_save_eq_preset(den_prefs *prefs, uint8_t preset)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_EQ_PRESET, preset);
}

den_err den_prefs_load_volume(den_prefs *prefs, uint8_t *volume)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_VOLUME, volume);
}

den_err den_prefs_save_volume(den_prefs *prefs, uint8_t volume)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_VOLUME, volume);
}

den_err den_prefs_load_resume(den_prefs *prefs, uint64_t content_hash,
                              uint32_t *elapsed_ms)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (elapsed_ms == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.type = DEN_PREFS_TYPE_RESUME;
    scan.key = (uint32_t)(content_hash & 0xFFFFFFFFu);
    scan.want_high = (uint32_t)(content_hash >> 32);
    scan.found_byte = 0u;
    scan.byte = 0u;
    scan.found_resume = 0u;
    scan.elapsed_ms = 0u;
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_resume == 0u)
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
    prefs_put32(&payload[0], (uint32_t)(content_hash >> 32));
    prefs_put32(&payload[4], elapsed_ms);
    prefs_put32(&payload[8], 0u);
    return prefs_append(prefs, DEN_PREFS_TYPE_RESUME,
                        (uint32_t)(content_hash & 0xFFFFFFFFu), payload,
                        (uint32_t)sizeof payload);
}
