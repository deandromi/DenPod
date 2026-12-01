/* den_prefs.c — see den_prefs.h. The log owns the frames; this file owns the
 * one record the firmware reads and writes. */
#include "den_prefs.h"

#include <stddef.h>

struct prefs_visit
{
    uint8_t found_accent;
    uint8_t accent;
    uint8_t found_backlight;
    uint8_t backlight;
};

/* The log streams every valid record in order, so the last matching record is
 * the live one and simply overwrites the one before it. Both settings are one
 * byte and one key each; a record for a key this build does not know is ignored,
 * which is how a later firmware can add a setting without an older one
 * refusing the partition. */
static den_state_status prefs_visit(void *context, uint16_t type, uint32_t key,
                                    const void *payload, uint32_t length)
{
    struct prefs_visit *visit = (struct prefs_visit *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    if ((visit == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_SETTING) && (length == 1u))
    {
        if (key == DEN_PREFS_KEY_ACCENT)
        {
            visit->found_accent = 1u;
            visit->accent = bytes[0];
        }
        else if (key == DEN_PREFS_KEY_BACKLIGHT)
        {
            visit->found_backlight = 1u;
            visit->backlight = bytes[0];
        }
    }
    return DEN_STATE_OK;
}

/* One append, with the one compaction this module performs when the active bank
 * is full: a setting is small and the next boot should still find it. */
static den_err prefs_append(den_prefs *prefs, uint32_t key, uint8_t value)
{
    den_state_status status;

    status = den_state_log_append(&prefs->log, DEN_PREFS_TYPE_SETTING, key,
                                  &value, 1u);
    if (status == DEN_STATE_FULL)
    {
        status = den_state_log_compact(&prefs->log, prefs->scratch,
                                       (uint32_t)sizeof prefs->scratch);
        if (status == DEN_STATE_OK)
        {
            status = den_state_log_append(&prefs->log, DEN_PREFS_TYPE_SETTING,
                                          key, &value, 1u);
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

static void prefs_zero(den_prefs *prefs)
{
    uint8_t *bytes = (uint8_t *)prefs;
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof *prefs; ++i)
    {
        bytes[i] = 0u;
    }
}

den_err den_prefs_open_media(den_prefs *prefs,
                             const struct den_state_media *media)
{
    den_state_status status;

    if ((prefs == NULL) || (media == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    prefs_zero(prefs);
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

den_err den_prefs_open(den_prefs *prefs, struct den_ata *ata,
                       const struct den_ata_ident *ident, den_offset_t base,
                       den_offset_t length, void (*yield)(void *context),
                       void *yield_context)
{
    if ((prefs == NULL) || (ata == NULL) || (ident == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (den_disk_open_state(&prefs->state, ata, ident, base, length, yield,
                            yield_context) != 0)
    {
        return DEN_ERR_STATE;
    }
    return den_prefs_open_media(prefs, &prefs->state.media);
}

den_err den_prefs_load_accent(den_prefs *prefs, uint8_t *accent)
{
    struct prefs_visit visit;
    den_state_status status;

    if ((prefs == NULL) || (accent == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }

    visit.found_accent = 0u;
    visit.accent = 0u;
    visit.found_backlight = 0u;
    visit.backlight = 0u;
    status = den_state_log_read(&prefs->log, prefs->scratch,
                                (uint32_t)sizeof prefs->scratch, prefs_visit,
                                &visit);
    if (status != DEN_STATE_OK)
    {
        return DEN_ERR_STATE;
    }
    if (visit.found_accent == 0u)
    {
        return DEN_ERR_STATE; /* nothing stored: the caller keeps its default */
    }

    prefs->have_accent = 1u;
    prefs->accent = visit.accent;
    *accent = visit.accent;
    return DEN_OK;
}

den_err den_prefs_save_accent(den_prefs *prefs, uint8_t accent)
{
    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (prefs_append(prefs, DEN_PREFS_KEY_ACCENT, accent) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }

    prefs->have_accent = 1u;
    prefs->accent = accent;
    return DEN_OK;
}

den_err den_prefs_load_backlight(den_prefs *prefs, uint8_t *index)
{
    struct prefs_visit visit;
    den_state_status status;

    if ((prefs == NULL) || (index == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }

    visit.found_accent = 0u;
    visit.accent = 0u;
    visit.found_backlight = 0u;
    visit.backlight = 0u;
    status = den_state_log_read(&prefs->log, prefs->scratch,
                                (uint32_t)sizeof prefs->scratch, prefs_visit,
                                &visit);
    if (status != DEN_STATE_OK)
    {
        return DEN_ERR_STATE;
    }
    if (visit.found_backlight == 0u)
    {
        return DEN_ERR_STATE; /* nothing stored: the caller keeps its default */
    }

    prefs->have_backlight = 1u;
    prefs->backlight = visit.backlight;
    *index = visit.backlight;
    return DEN_OK;
}

den_err den_prefs_save_backlight(den_prefs *prefs, uint8_t index)
{
    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (prefs_append(prefs, DEN_PREFS_KEY_BACKLIGHT, index) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }

    prefs->have_backlight = 1u;
    prefs->backlight = index;
    return DEN_OK;
}
