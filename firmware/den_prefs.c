/* den_prefs.c — see den_prefs.h. The log owns the frames; this file owns what a
 * record means: one type, one key, one payload.
 *
 * This is the core module of the prefs family. It holds the little-endian
 * payload codecs, the one append path (with its one compaction), the one log
 * scan primitive, the single-byte setting helpers, and open/close. The record
 * types themselves live in the sibling modules:
 *
 *   den_prefs_settings.c  the type-1 byte settings, eq_custom, settings_ts,
 *                         and the type-2 resume records
 *   den_prefs_queue.c     the type-3 queue (legacy single record and the
 *                         generationed chunked v2 format)
 *   den_prefs_records.c   type-4 failures, type-5 scrobbles, type-8 pins,
 *                         type-9 listening rooms
 *   den_prefs_import.c    type-7 game records and the settings.bin decoder
 *   den_prefs_otg.c       type-10 On-the-Go playlist
 *
 * Every read is one pass over the active bank, because the log is append-only
 * and its live set is "the last record for each (type, key)". A pass is bounded
 * by the bank's valid prefix, and the firmware asks for a setting when a screen
 * restores it rather than once per loop pass, so the cost is a boot-time scan
 * and not a steady-state one.
 */
#include "den_prefs.h"

#include <stddef.h>

/* --- little-endian payload codecs -------------------------------------- */

uint16_t den_prefs_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t den_prefs_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

uint64_t den_prefs_le64(const uint8_t *p)
{
    return (uint64_t)den_prefs_le32(&p[0])
           | ((uint64_t)den_prefs_le32(&p[4]) << 32);
}

void den_prefs_put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
}

void den_prefs_put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

void den_prefs_put64(uint8_t *p, uint64_t value)
{
    den_prefs_put32(&p[0], (uint32_t)(value & 0xFFFFFFFFu));
    den_prefs_put32(&p[4], (uint32_t)(value >> 32));
}

/* --- the queue's chunk arithmetic --------------------------------------- */

/* The chunk arithmetic, by subtraction only: this image has no divide
 * (§1.2), and at most nine iterations separate the two spellings. */
uint16_t den_prefs_queue_chunks_needed(uint16_t total)
{
    uint16_t needed = 0u;
    uint16_t remaining = total;

    while (remaining > 0u)
    {
        uint16_t take = (remaining > DEN_PREFS_QUEUE_CHUNK_TRACKS)
                            ? (uint16_t)DEN_PREFS_QUEUE_CHUNK_TRACKS
                            : remaining;

        remaining = (uint16_t)(remaining - take);
        ++needed;
    }
    return needed;
}

/* How many hashes chunk `index` of a `total`-track queue must carry: a full
 * chunk everywhere but the last, where the remainder (1..chunk) rides. */
uint16_t den_prefs_queue_chunk_expected(uint16_t total, uint16_t index)
{
    uint16_t remaining = total;
    uint16_t i;

    for (i = 0u; i < index; ++i)
    {
        if (remaining > DEN_PREFS_QUEUE_CHUNK_TRACKS)
        {
            remaining = (uint16_t)(remaining
                                   - DEN_PREFS_QUEUE_CHUNK_TRACKS);
        }
        else
        {
            remaining = 0u;
        }
    }
    return (remaining > DEN_PREFS_QUEUE_CHUNK_TRACKS)
               ? (uint16_t)DEN_PREFS_QUEUE_CHUNK_TRACKS
               : remaining;
}

/* --- the one scan and the one append ------------------------------------ */

den_err den_prefs_read_log(den_prefs *prefs, den_state_visit visit,
                           void *context)
{
    den_state_status status;

    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    status = den_state_log_read(&prefs->log, prefs->scratch,
                                (uint32_t)sizeof prefs->scratch, visit,
                                context);
    if (status != DEN_STATE_OK)
    {
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

/* One append, with the one compaction this module performs when the active bank
 * is full: a setting is small and the next boot should still find it. */
den_err den_prefs_append(den_prefs *prefs, uint16_t type, uint32_t key,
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

/* --- the single-byte setting primitives --------------------------------- */

/* The byte-setting scan: the smallest possible visitor. The log streams every
 * valid record in order, so the last matching record is the live one and simply
 * overwrites the one before it. */
struct prefs_byte_scan
{
    uint32_t key;
    uint8_t found;
    uint8_t value;
};

static den_state_status prefs_visit_byte(void *context, uint16_t type,
                                         uint32_t key, const void *payload,
                                         uint32_t length)
{
    struct prefs_byte_scan *scan = (struct prefs_byte_scan *)context;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_SETTING) && (key == scan->key)
        && (length == 1u))
    {
        scan->found = 1u;
        scan->value = ((const uint8_t *)payload)[0];
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_byte(den_prefs *prefs, uint32_t key, uint8_t *value)
{
    struct prefs_byte_scan scan;

    if ((prefs == NULL) || (value == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.key = key;
    scan.found = 0u;
    scan.value = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_byte, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE; /* nothing stored: the caller keeps its default */
    }
    *value = scan.value;
    return DEN_OK;
}

den_err den_prefs_save_byte(den_prefs *prefs, uint32_t key, uint8_t value)
{
    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    return den_prefs_append(prefs, DEN_PREFS_TYPE_SETTING, key, &value, 1u);
}

/* The one place the sleep timer's offered set lives. Both the log record
 * and settings.bin byte 32 are judged against it, so the two spellings of
 * the setting cannot drift into two sets (§3.1.2). */
uint8_t den_prefs_sleep_timer_valid(uint8_t minutes)
{
    switch (minutes)
    {
    case 0u:
    case 15u: /* legacy */
    case 45u: /* legacy */
    case 10u:
    case 20u:
    case 30u:
    case 40u:
    case 50u:
    case 60u:
    case 70u:
    case 80u:
    case 90u:
    case 100u:
    case 110u:
    case 120u:
        return 1u;
    default:
        return 0u;
    }
}

/* --- open and close ------------------------------------------------------ */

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
                       den_offset_t length, den_offset_t music_base,
                       den_offset_t music_length, void (*yield)(void *context),
                       void *yield_context)
{
    if ((prefs == NULL) || (ata == NULL) || (ident == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_zero(prefs);
    if (den_disk_open_state_protected(&prefs->state, ata, ident, base, length,
                                      music_base, music_length, yield,
                                      yield_context) != 0)
    {
        return DEN_ERR_STATE;
    }
    return prefs_open_log(prefs, &prefs->state.media);
}

void den_prefs_close(den_prefs *prefs)
{
    if (prefs != NULL)
        prefs_zero(prefs);
}
