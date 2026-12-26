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

#define PREFS_ROOM_HEADER_BYTES 16u
#define PREFS_ROOM_VERSION 1u
#define PREFS_ROOM_ACTIVE_KEY DEN_PREFS_ROOM_COUNT

typedef char den_room_record_fits[
    (PREFS_ROOM_HEADER_BYTES + 8u * DEN_PREFS_ROOM_MAX_TRACKS <=
     DEN_STATE_MAX_PAYLOAD) ? 1 : -1];

#include <stddef.h>

#include "den_crc32c.h"

/* One scan's answers. */
struct prefs_scan
{
    uint16_t type;
    uint32_t key;
    uint32_t want_high;
    uint8_t match_any_key;
    uint8_t found_byte;
    uint8_t byte;
    uint8_t found_resume;
    uint32_t elapsed_ms;
    uint8_t found_eq_custom;
    den_prefs_eq_custom eq_custom;
    uint8_t found_u64;
    uint64_t u64_val;
    uint8_t found_queue;
    den_prefs_queue_record *queue_out;
    /* The chunked queue assembly: a manifest seen, the chunks it still
     * waits for, and which of them have arrived (one bit per chunk index,
     * at most DEN_PREFS_QUEUE_CHUNKS_MAX of them). */
    uint8_t queue_chunked;
    uint16_t queue_total;
    uint16_t queue_chunks_needed;
    uint16_t queue_chunk_mask;
    uint16_t queue_chunk_full_mask;
    uint8_t found_failure;
    den_prefs_failure_record failure_out;
    uint8_t *game_data;
    uint32_t game_len;
    uint8_t found_data;
    den_prefs_room_record *room_out;
    uint8_t found_game2048;
    den_prefs_game2048_record game2048_out;
    uint8_t found_game_sudoku;
    den_prefs_game_sudoku_record game_sudoku_out;
};

/* The scrobble ring's one scan: `records` and `occupied` are the caller's
 * 32-entry table (NULL when only the highest sequence is wanted), and
 * `max_seq` is the newest sequence seen anywhere in the log. */
struct prefs_scrobble_scan
{
    den_prefs_scrobble_record *records;
    uint8_t *occupied;
    uint32_t max_seq;
    uint8_t found;
};

static uint16_t prefs_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t prefs_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static uint64_t prefs_le64(const uint8_t *p)
{
    return (uint64_t)prefs_le32(&p[0])
           | ((uint64_t)prefs_le32(&p[4]) << 32);
}

static void prefs_put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void prefs_put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void prefs_put64(uint8_t *p, uint64_t value)
{
    prefs_put32(&p[0], (uint32_t)(value & 0xFFFFFFFFu));
    prefs_put32(&p[4], (uint32_t)(value >> 32));
}

/* The chunk arithmetic, by subtraction only: this image has no divide
 * (§1.2), and at most nine iterations separate the two spellings. */
static uint16_t prefs_queue_chunks_needed(uint16_t total)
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
static uint16_t prefs_queue_chunk_expected(uint16_t total, uint16_t index)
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

static void prefs_scan_init(struct prefs_scan *scan, uint16_t type, uint32_t key)
{
    uint32_t i;
    uint8_t *bytes = (uint8_t *)scan;

    for (i = 0u; i < (uint32_t)sizeof *scan; ++i)
    {
        bytes[i] = 0u;
    }
    scan->type = type;
    scan->key = key;
}

static int prefs_room_valid(uint16_t count, uint16_t cursor, uint8_t eq,
                            uint8_t shuffle, uint8_t repeat, uint8_t brightness)
{
    return count <= DEN_PREFS_ROOM_MAX_TRACKS &&
           (count == 0u ? cursor == 0u : cursor < count) &&
           eq <= 6u && shuffle <= 1u && repeat <= 2u && brightness <= 3u;
}

static void prefs_decode_room(const uint8_t *bytes, uint32_t length,
                              den_prefs_room_record *room)
{
    if (length < PREFS_ROOM_HEADER_BYTES || bytes[13] != PREFS_ROOM_VERSION)
        return;
    uint16_t count = prefs_le16(bytes);
    uint16_t cursor = prefs_le16(&bytes[2]);
    if (length != PREFS_ROOM_HEADER_BYTES + (uint32_t)count * 8u ||
        !prefs_room_valid(count, cursor, bytes[9], bytes[10], bytes[11], bytes[12]))
        return;

    room->count = count;
    room->cursor = cursor;
    room->elapsed_ms = prefs_le32(&bytes[4]);
    room->volume = bytes[8];
    room->eq_preset = bytes[9];
    room->shuffle = bytes[10];
    room->repeat = bytes[11];
    room->brightness = bytes[12];
    for (uint32_t i = 0u; i < count; ++i)
        room->hashes[i] = prefs_le64(&bytes[PREFS_ROOM_HEADER_BYTES + i * 8u]);
}

static void prefs_scrobble_scan_init(struct prefs_scrobble_scan *scan,
                                     den_prefs_scrobble_record *records,
                                     uint8_t *occupied)
{
    uint8_t *bytes = (uint8_t *)scan;
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof *scan; ++i)
    {
        bytes[i] = 0u;
    }
    scan->records = records;
    scan->occupied = occupied;
}

/* Every valid scrobble is also a candidate for the highest sequence; only a
 * caller with a table gets the records themselves. `max_seq` is the answer
 * den_prefs_log_scrobble needs after a reboot, and it is scanned here rather
 * than kept in the log's header because the payload owns the meaning. */
static den_state_status prefs_visit_scrobble(void *context, uint16_t type,
                                             uint32_t key,
                                             const void *payload,
                                             uint32_t length)
{
    struct prefs_scrobble_scan *scan = (struct prefs_scrobble_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint32_t sequence;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type != DEN_PREFS_TYPE_SCROBBLE)
        || (length != DEN_PREFS_SCROBBLE_BYTES))
    {
        return DEN_STATE_OK;
    }
    sequence = prefs_le32(&bytes[16]);
    if ((scan->found == 0u) || (sequence > scan->max_seq))
    {
        scan->max_seq = sequence;
        scan->found = 1u;
    }
    if ((scan->records != NULL) && (scan->occupied != NULL)
        && (key < DEN_PREFS_SCROBBLE_RING_SLOTS))
    {
        scan->records[key].content_hash = prefs_le64(&bytes[0]);
        scan->records[key].played_ms = prefs_le32(&bytes[8]);
        scan->records[key].duration_ms = prefs_le32(&bytes[12]);
        scan->records[key].sequence = sequence;
        scan->records[key].flags = prefs_le32(&bytes[20]);
        scan->occupied[key] = 1u;
    }
    return DEN_STATE_OK;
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
    /* A queue scan takes the manifest type and its chunk type together; the
     * chunk assembly below is what tells a live chunk from a stale one. */
    if (((type != scan->type)
         && !((scan->type == DEN_PREFS_TYPE_QUEUE)
              && (type == DEN_PREFS_TYPE_QUEUE_CHUNK)))
        || ((scan->match_any_key == 0u) && (key != scan->key)
            && (type != DEN_PREFS_TYPE_QUEUE_CHUNK)))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_SETTING) && (key == DEN_PREFS_KEY_EQ_CUSTOM)
        && (length == DEN_PREFS_EQ_CUSTOM_BYTES))
    {
        uint32_t i;

        scan->found_eq_custom = 1u;
        scan->eq_custom.active = (bytes[0] != 0u) ? 1u : 0u;
        for (i = 0u; i < 5u; ++i)
        {
            scan->eq_custom.bands[i] = (int8_t)bytes[1u + i];
        }
    }
    else if ((type == DEN_PREFS_TYPE_SETTING)
             && (key == DEN_PREFS_KEY_SETTINGS_TS) && (length == 8u))
    {
        scan->found_u64 = 1u;
        scan->u64_val = prefs_le64(bytes);
    }
    else if ((type == DEN_PREFS_TYPE_ROOM) && (scan->room_out != NULL))
    {
        prefs_decode_room(bytes, length, scan->room_out);
    }
    else if ((length == 1u) &&
             ((type == DEN_PREFS_TYPE_SETTING) ||
              ((type == DEN_PREFS_TYPE_ROOM) && (key == PREFS_ROOM_ACTIVE_KEY)
               && (bytes[0] < DEN_PREFS_ROOM_COUNT))))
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
    else if ((type == DEN_PREFS_TYPE_QUEUE) && (scan->queue_out != NULL)
             && (length >= DEN_PREFS_QUEUE_HEADER_BYTES))
    {
        uint16_t count = prefs_le16(&bytes[0]);
        uint16_t cursor = prefs_le16(&bytes[2]);

        if ((count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
            && (length
                == DEN_PREFS_QUEUE_HEADER_BYTES + ((uint32_t)count * 8u)))
        {
            /* The legacy single record, complete on its own — including
             * every record an older firmware wrote. It supersedes any
             * chunked assembly in progress: chunk records still in the log
             * from an earlier, larger queue are not this queue's tail. */
            uint32_t i;

            scan->queue_chunked = 0u;
            scan->queue_total = count;
            scan->queue_chunks_needed = 1u;
            scan->queue_chunk_mask = 0u;
            scan->queue_chunk_full_mask = 0u;
            scan->found_queue = 1u;
            scan->queue_out->count = count;
            scan->queue_out->cursor = cursor;
            scan->queue_out->elapsed_ms = prefs_le32(&bytes[4]);
            for (i = 0u; i < (uint32_t)count; ++i)
            {
                scan->queue_out->hashes[i] =
                    prefs_le64(&bytes[DEN_PREFS_QUEUE_HEADER_BYTES
                                      + (i * 8u)]);
            }
        }
        else if ((count > DEN_PREFS_QUEUE_CHUNK_TRACKS)
                 && (count <= DEN_PREFS_QUEUE_MAX_TRACKS)
                 && (length == DEN_PREFS_QUEUE_HEADER_BYTES))
        {
            /* The chunked manifest: header alone, hashes in the chunk
             * records that follow it (compaction preserves that order, so
             * the live manifest still precedes its live chunks). The
             * assembly starts empty; refusal to complete is a torn save,
             * answered by found_queue staying clear. */
            uint16_t i;

            scan->queue_chunked = 1u;
            scan->queue_total = count;
            scan->queue_chunks_needed = prefs_queue_chunks_needed(count);
            scan->queue_chunk_mask = 0u;
            scan->queue_chunk_full_mask = 0u;
            for (i = 0u; i < scan->queue_chunks_needed; ++i)
            {
                scan->queue_chunk_full_mask
                    = (uint16_t)(scan->queue_chunk_full_mask
                                 | (uint16_t)(1u << i));
            }
            scan->found_queue = 0u;
            scan->queue_out->count = count;
            scan->queue_out->cursor = cursor;
            scan->queue_out->elapsed_ms = prefs_le32(&bytes[4]);
        }
    }
    else if ((type == DEN_PREFS_TYPE_QUEUE_CHUNK)
             && (scan->queue_out != NULL) && (scan->queue_chunked != 0u)
             && (length >= DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES))
    {
        uint16_t chunk_count = prefs_le16(&bytes[0]);
        uint16_t chunk_index = prefs_le16(&bytes[2]);
        uint16_t total = prefs_le16(&bytes[4]);
        uint16_t bit;

        /* Only this assembly's chunks count: the total is the manifest's
         * identity here, so a chunk left by another queue (above all one
         * with a different total) cannot splice into this one. */
        if ((total == scan->queue_total)
            && (chunk_index < scan->queue_chunks_needed)
            && (chunk_count
                == prefs_queue_chunk_expected(total, chunk_index))
            && (chunk_count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
            && (length == DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES
                            + ((uint32_t)chunk_count * 8u)))
        {
            uint32_t offset = (uint32_t)chunk_index
                                * DEN_PREFS_QUEUE_CHUNK_TRACKS;
            uint32_t i;

            for (i = 0u; i < (uint32_t)chunk_count; ++i)
            {
                scan->queue_out->hashes[offset + i] =
                    prefs_le64(&bytes[DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES
                                      + (i * 8u)]);
            }
            bit = (uint16_t)(1u << chunk_index);
            scan->queue_chunk_mask
                = (uint16_t)(scan->queue_chunk_mask | bit);
            if (scan->queue_chunk_mask == scan->queue_chunk_full_mask)
                scan->found_queue = 1u;
        }
    }
    else if ((type == DEN_PREFS_TYPE_FAILURE)
             && (length == DEN_PREFS_FAILURE_BYTES))
    {
        scan->found_failure = 1u;
        scan->failure_out.source = prefs_le16(&bytes[0]);
        scan->failure_out.code = prefs_le16(&bytes[2]);
        scan->failure_out.detail = prefs_le32(&bytes[4]);
        scan->failure_out.context = prefs_le64(&bytes[8]);
    }
    else if ((type == DEN_PREFS_TYPE_GAME)
             && (key == DEN_PREFS_KEY_GAME_2048)
             && ((length == DEN_PREFS_GAME2048_LEGACY_BYTES) || (length == DEN_PREFS_GAME2048_BYTES)))
    {
        uint32_t i;

        scan->found_game2048 = 1u;
        for (i = 0u; i < 16u; ++i)
        {
            scan->game2048_out.tiles[i] = bytes[i];
        }
        scan->game2048_out.score = prefs_le32(&bytes[16]);
        scan->game2048_out.best = prefs_le32(&bytes[20]);
        scan->game2048_out.aim = bytes[24];
        scan->game2048_out.over = bytes[25];
        scan->game2048_out.won = bytes[26];
        scan->game2048_out.keep_going = bytes[27];
        scan->game2048_out.rng_state = prefs_le32(&bytes[28]);
        scan->game2048_out.opening_seed = length == DEN_PREFS_GAME2048_BYTES ? prefs_le32(&bytes[32]) : 0u;
    }
    else if ((type == DEN_PREFS_TYPE_GAME)
             && (key == DEN_PREFS_KEY_GAME_SUDOKU)
             && (length == DEN_PREFS_GAME_SUDOKU_BYTES))
    {
        uint32_t i;

        scan->found_game_sudoku = 1u;
        for (i = 0u; i < DEN_PREFS_GAME_SUDOKU_CELLS; ++i)
        {
            scan->game_sudoku_out.entries[i] = bytes[i];
        }
        scan->game_sudoku_out.cursor = bytes[81];
        scan->game_sudoku_out.puzzle = bytes[82];
        scan->game_sudoku_out.solved = bytes[83];
    }
    else if (type==DEN_PREFS_TYPE_GAME && scan->game_data && length==scan->game_len)
    {
        uint32_t i;
        for (i=0u;i<length;i++) scan->game_data[i]=bytes[i];
        scan->found_data=1u;
    }
    return DEN_STATE_OK;
}

static den_err prefs_read_log(den_prefs *prefs, den_state_visit visit,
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

static den_err prefs_scan_log(den_prefs *prefs, struct prefs_scan *scan)
{
    return prefs_read_log(prefs, prefs_visit, scan);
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
    prefs_scan_init(&scan, DEN_PREFS_TYPE_SETTING, key);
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
    return prefs_load_byte(prefs, DEN_PREFS_KEY_ACCENT, accent);
}

den_err den_prefs_save_accent(den_prefs *prefs, uint8_t accent)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_ACCENT, accent);
}

den_err den_prefs_load_backlight(den_prefs *prefs, uint8_t *index)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_BACKLIGHT, index);
}

den_err den_prefs_save_backlight(den_prefs *prefs, uint8_t index)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_BACKLIGHT, index);
}

/* The one place the sleep timer's offered set lives. Both the log record
 * and settings.bin byte 32 are judged against it, so the two spellings of
 * the setting cannot drift into two sets (§3.1.2). */
static uint8_t prefs_sleep_timer_valid(uint8_t minutes)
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

den_err den_prefs_load_sleep_timer(den_prefs *prefs, uint8_t *minutes)
{
    uint8_t value = 0u;
    den_err err;

    if (minutes == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    err = prefs_load_byte(prefs, DEN_PREFS_KEY_SLEEP_TIMER, &value);
    if (err != DEN_OK)
    {
        return err;
    }
    if (prefs_sleep_timer_valid(value) == 0u)
    {
        return DEN_ERR_ARGUMENT;
    }
    *minutes = value;
    return DEN_OK;
}

den_err den_prefs_save_sleep_timer(den_prefs *prefs, uint8_t minutes)
{
    if (prefs_sleep_timer_valid(minutes) == 0u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_byte(prefs, DEN_PREFS_KEY_SLEEP_TIMER, minutes);
}

den_err den_prefs_load_sleep_album(den_prefs *prefs, uint8_t *active)
{
    uint8_t value = 0u;
    den_err err;

    if (active == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    err = prefs_load_byte(prefs, DEN_PREFS_KEY_SLEEP_ALBUM, &value);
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
    return prefs_save_byte(prefs, DEN_PREFS_KEY_SLEEP_ALBUM, active);
}

den_err den_prefs_load_battery_icon(den_prefs *prefs, uint8_t *always_visible)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_BATTERY_ICON, always_visible);
}

den_err den_prefs_save_battery_icon(den_prefs *prefs, uint8_t always_visible)
{
    if (always_visible > 1u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_byte(prefs, DEN_PREFS_KEY_BATTERY_ICON, always_visible);
}

den_err den_prefs_load_brightness(den_prefs *prefs, uint8_t *index)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_BRIGHTNESS, index);
}

den_err den_prefs_save_brightness(den_prefs *prefs, uint8_t index)
{
    if (index >= 4u)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_byte(prefs, DEN_PREFS_KEY_BRIGHTNESS, index);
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
    prefs_scan_init(&scan, DEN_PREFS_TYPE_RESUME,
                    (uint32_t)(content_hash & 0xFFFFFFFFu));
    scan.want_high = (uint32_t)(content_hash >> 32);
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
    hash = ((uint64_t)prefs_le32(&bytes[0]) << 32) | (uint64_t)key;
    elapsed = prefs_le32(&bytes[4]);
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
    return prefs_read_log(prefs, prefs_visit_resumes, &scan);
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

den_err den_prefs_load_album_view(den_prefs *prefs, uint8_t *is_list)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_ALBUM_VIEW, is_list);
}

den_err den_prefs_save_album_view(den_prefs *prefs, uint8_t is_list)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_ALBUM_VIEW, is_list);
}

den_err den_prefs_load_player(den_prefs *prefs, uint8_t *value)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_PLAYER, value);
}

den_err den_prefs_save_player(den_prefs *prefs, uint8_t value)
{
    if (value > 5u)
        return DEN_ERR_ARGUMENT;
    return prefs_save_byte(prefs, DEN_PREFS_KEY_PLAYER, value);
}

den_err den_prefs_load_show_format(den_prefs *prefs, uint8_t *enabled)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_SHOW_FORMAT, enabled);
}

den_err den_prefs_save_show_format(den_prefs *prefs, uint8_t enabled)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_SHOW_FORMAT, enabled);
}

den_err den_prefs_load_replaygain(den_prefs *prefs, uint8_t *mode)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_REPLAYGAIN, mode);
}

den_err den_prefs_save_replaygain(den_prefs *prefs, uint8_t mode)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_REPLAYGAIN, mode);
}

den_err den_prefs_load_eq_custom(den_prefs *prefs, den_prefs_eq_custom *out)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_scan_init(&scan, DEN_PREFS_TYPE_SETTING, DEN_PREFS_KEY_EQ_CUSTOM);
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_eq_custom == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.eq_custom;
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
    return prefs_append(prefs, DEN_PREFS_TYPE_SETTING, DEN_PREFS_KEY_EQ_CUSTOM,
                        payload, (uint32_t)sizeof payload);
}

den_err den_prefs_load_settings_ts(den_prefs *prefs, uint64_t *ts)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (ts == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_scan_init(&scan, DEN_PREFS_TYPE_SETTING, DEN_PREFS_KEY_SETTINGS_TS);
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_u64 == 0u)
    {
        return DEN_ERR_STATE;
    }
    *ts = scan.u64_val;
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
    prefs_put64(payload, ts);
    return prefs_append(prefs, DEN_PREFS_TYPE_SETTING, DEN_PREFS_KEY_SETTINGS_TS,
                        payload, (uint32_t)sizeof payload);
}

/* Generationed chunked queues. The manifest is the commit record, so the
 * first pass only collects committed descriptors; the second pass proves that
 * every chunk for one descriptor is present before exposing it. Two file-static
 * workspaces keep the 8 KiB assembly off the device stack. */
typedef struct
{
    uint16_t count;
    uint16_t cursor;
    uint32_t elapsed_ms;
    uint32_t generation;
    uint32_t epoch;
    uint8_t parity;
    uint8_t valid;
} prefs_queue_v2_manifest;

typedef struct
{
    prefs_queue_v2_manifest candidate[2];
    uint32_t epoch;
} prefs_queue_v2_scan;

typedef struct
{
    const prefs_queue_v2_manifest *want;
    den_prefs_queue_record *assembly;
    uint32_t epoch;
    uint16_t mask;
    uint16_t full_mask;
    uint8_t seen_manifest;
    uint8_t done;
} prefs_queue_v2_assembly_scan;

static den_prefs_queue_record s_prefs_queue_v2_assembly;

static void prefs_queue_v2_clear(void *memory, uint32_t length)
{
    uint8_t *bytes = (uint8_t *)memory;
    uint32_t i;

    for (i = 0u; i < length; ++i)
    {
        bytes[i] = 0u;
    }
}

static uint8_t prefs_queue_old_manifest(uint16_t type, uint32_t key,
                                        const uint8_t *bytes, uint32_t length)
{
    uint16_t count;

    if ((type != DEN_PREFS_TYPE_QUEUE)
        || (key != DEN_PREFS_KEY_QUEUE_STATE)
        || (length < DEN_PREFS_QUEUE_HEADER_BYTES))
    {
        return 0u;
    }
    count = prefs_le16(&bytes[0]);
    if (count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
    {
        return (length == DEN_PREFS_QUEUE_HEADER_BYTES
                           + ((uint32_t)count * 8u))
                   ? 1u : 0u;
    }
    return ((count <= DEN_PREFS_QUEUE_MAX_TRACKS)
            && (length == DEN_PREFS_QUEUE_HEADER_BYTES))
               ? 1u : 0u;
}

static uint8_t prefs_queue_v2_manifest_at(uint16_t type, uint32_t key,
                                          const uint8_t *bytes, uint32_t length,
                                          prefs_queue_v2_manifest *out)
{
    uint16_t count;
    uint32_t generation;
    uint32_t parity;

    if ((type != DEN_PREFS_TYPE_QUEUE)
        || (key < DEN_PREFS_QUEUE_V2_KEY_BASE)
        || (key > (DEN_PREFS_QUEUE_V2_KEY_BASE + 1u))
        || (length != DEN_PREFS_QUEUE_V2_HEADER_BYTES))
    {
        return 0u;
    }
    count = prefs_le16(&bytes[0]);
    generation = prefs_le32(&bytes[8]);
    parity = key - DEN_PREFS_QUEUE_V2_KEY_BASE;
    if ((count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
        || (count > DEN_PREFS_QUEUE_MAX_TRACKS)
        || (prefs_le16(&bytes[12]) != DEN_PREFS_QUEUE_V2_VERSION)
        || (prefs_le16(&bytes[14]) != 0u)
        || ((generation & 1u) != parity))
    {
        return 0u;
    }
    out->count = count;
    out->cursor = prefs_le16(&bytes[2]);
    out->elapsed_ms = prefs_le32(&bytes[4]);
    out->generation = generation;
    out->parity = (uint8_t)parity;
    out->valid = 1u;
    return 1u;
}

static den_state_status prefs_queue_v2_scan_visit(void *context, uint16_t type,
                                                  uint32_t key,
                                                  const void *payload,
                                                  uint32_t length)
{
    prefs_queue_v2_scan *scan = (prefs_queue_v2_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    prefs_queue_v2_manifest parsed;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if (prefs_queue_old_manifest(type, key, bytes, length) != 0u)
    {
        /* A legacy save is a complete queue and starts a new generation
         * epoch. Older generationed candidates must not supersede it. */
        scan->epoch++;
        prefs_queue_v2_clear(scan->candidate,
                             (uint32_t)sizeof scan->candidate);
        return DEN_STATE_OK;
    }
    if (prefs_queue_v2_manifest_at(type, key, bytes, length, &parsed) != 0u)
    {
        parsed.epoch = scan->epoch;
        scan->candidate[parsed.parity] = parsed;
    }
    return DEN_STATE_OK;
}

static uint8_t prefs_queue_generation_newer(uint32_t left, uint32_t right)
{
    return ((left != right)
            && ((uint32_t)(left - right) < 0x80000000u))
               ? 1u : 0u;
}

static den_state_status prefs_queue_v2_assembly_visit(void *context,
                                                      uint16_t type,
                                                      uint32_t key,
                                                      const void *payload,
                                                      uint32_t length)
{
    prefs_queue_v2_assembly_scan *scan =
        (prefs_queue_v2_assembly_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    const prefs_queue_v2_manifest *want;
    uint16_t chunk_count;
    uint16_t chunk_index;
    uint32_t offset;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL) || (scan->done != 0u))
    {
        return DEN_STATE_OK;
    }
    want = scan->want;
    if (prefs_queue_old_manifest(type, key, bytes, length) != 0u)
    {
        scan->epoch++;
        if (scan->epoch > want->epoch)
        {
            scan->done = 1u;
        }
        else if (scan->epoch == want->epoch)
        {
            scan->mask = 0u;
        }
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_QUEUE)
        && (key == (DEN_PREFS_QUEUE_V2_KEY_BASE + want->parity))
        && (scan->epoch == want->epoch) && (length == DEN_PREFS_QUEUE_V2_HEADER_BYTES)
        && (prefs_le32(&bytes[8]) == want->generation))
    {
        prefs_queue_v2_manifest parsed;

        if ((prefs_queue_v2_manifest_at(type, key, bytes, length, &parsed) != 0u)
            && (parsed.count == want->count)
            && (parsed.cursor == want->cursor)
            && (parsed.elapsed_ms == want->elapsed_ms))
        {
            scan->seen_manifest = 1u;
            scan->done = 1u; /* commit-last: later chunks are another save */
        }
        return DEN_STATE_OK;
    }
    if ((type != DEN_PREFS_TYPE_QUEUE_CHUNK)
        || (scan->epoch != want->epoch)
        || (length < DEN_PREFS_QUEUE_V2_HEADER_BYTES))
    {
        return DEN_STATE_OK;
    }

    chunk_count = prefs_le16(&bytes[0]);
    chunk_index = prefs_le16(&bytes[2]);
    if ((prefs_le16(&bytes[4]) != want->count)
        || (prefs_le32(&bytes[8]) != want->generation)
        || (prefs_le16(&bytes[6]) != 0u)
        || (prefs_le16(&bytes[12]) != DEN_PREFS_QUEUE_V2_VERSION)
        || (prefs_le16(&bytes[14]) != 0u)
        || (chunk_index >= prefs_queue_chunks_needed(want->count))
        || (chunk_count != prefs_queue_chunk_expected(want->count, chunk_index))
        || (length != DEN_PREFS_QUEUE_V2_HEADER_BYTES
                         + ((uint32_t)chunk_count * 8u))
        || (key != (DEN_PREFS_QUEUE_V2_KEY_BASE
                    + ((uint32_t)want->parity * DEN_PREFS_QUEUE_V2_KEY_STRIDE)
                    + chunk_index)))
    {
        return DEN_STATE_OK;
    }

    offset = (uint32_t)chunk_index * DEN_PREFS_QUEUE_CHUNK_TRACKS;
    for (i = 0u; i < (uint32_t)chunk_count; ++i)
    {
        scan->assembly->hashes[offset + i] =
            prefs_le64(&bytes[DEN_PREFS_QUEUE_V2_HEADER_BYTES + (i * 8u)]);
    }
    scan->mask = (uint16_t)(scan->mask | (uint16_t)(1u << chunk_index));
    return DEN_STATE_OK;
}

static den_err prefs_queue_v2_assemble(den_prefs *prefs,
                                       const prefs_queue_v2_manifest *want,
                                       den_prefs_queue_record *out,
                                       uint8_t *complete)
{
    prefs_queue_v2_assembly_scan scan;
    den_err err;
    uint16_t bit;

    scan.want = want;
    scan.assembly = &s_prefs_queue_v2_assembly;
    scan.epoch = 0u;
    scan.mask = 0u;
    scan.full_mask = 0u;
    scan.seen_manifest = 0u;
    scan.done = 0u;
    for (bit = 0u; bit < prefs_queue_chunks_needed(want->count); ++bit)
    {
        scan.full_mask = (uint16_t)(scan.full_mask | (uint16_t)(1u << bit));
    }
    *complete = 0u;
    err = prefs_read_log(prefs, prefs_queue_v2_assembly_visit, &scan);
    if (err != DEN_OK)
    {
        return err;
    }
    if ((scan.seen_manifest == 0u) || (scan.mask != scan.full_mask))
    {
        return DEN_OK;
    }

    *complete = 1u;
    if (out != NULL)
    {
        uint32_t i;

        out->count = want->count;
        out->cursor = want->cursor;
        out->elapsed_ms = want->elapsed_ms;
        for (i = 0u; i < (uint32_t)want->count; ++i)
        {
            out->hashes[i] = s_prefs_queue_v2_assembly.hashes[i];
        }
    }
    return DEN_OK;
}

static den_err prefs_load_v2_queue(den_prefs *prefs,
                                   den_prefs_queue_record *out,
                                   uint32_t *generation, uint8_t *found)
{
    prefs_queue_v2_scan scan;
    int first = -1;
    int second = -1;
    uint32_t i;
    den_err err;

    if ((prefs == NULL) || (generation == NULL) || (found == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_queue_v2_clear(&scan, (uint32_t)sizeof scan);
    err = prefs_read_log(prefs, prefs_queue_v2_scan_visit, &scan);
    if (err != DEN_OK)
    {
        return err;
    }
    *generation = 0u;
    *found = 0u;

    for (i = 0u; i < 2u; ++i)
    {
        if (scan.candidate[i].valid == 0u)
        {
            continue;
        }
        if (first < 0)
        {
            first = (int)i;
        }
        else if (prefs_queue_generation_newer(
                     scan.candidate[i].generation,
                     scan.candidate[first].generation) != 0u)
        {
            second = first;
            first = (int)i;
        }
        else
        {
            second = (int)i;
        }
    }

    for (i = 0u; i < 2u; ++i)
    {
        int selected = (i == 0u) ? first : second;
        uint8_t complete = 0u;

        if (selected < 0)
        {
            continue;
        }
        err = prefs_queue_v2_assemble(prefs, &scan.candidate[selected], out,
                                      &complete);
        if (err != DEN_OK)
        {
            return err;
        }
        if (complete != 0u)
        {
            *generation = scan.candidate[selected].generation;
            *found = 1u;
            return DEN_OK;
        }
    }
    return DEN_OK;
}

den_err den_prefs_load_queue(den_prefs *prefs, den_prefs_queue_record *out)
{
    struct prefs_scan scan;
    uint32_t generation = 0u;
    uint8_t found = 0u;
    den_err err;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    out->count = 0u;
    out->cursor = 0u;
    out->elapsed_ms = 0u;
    err = prefs_load_v2_queue(prefs, out, &generation, &found);
    if (err != DEN_OK)
    {
        return err;
    }
    if (found != 0u)
    {
        return DEN_OK;
    }

    /* No complete generationed queue: read the original legacy/chunked
     * format exactly as before. */
    prefs_scan_init(&scan, DEN_PREFS_TYPE_QUEUE, DEN_PREFS_KEY_QUEUE_STATE);
    scan.queue_out = out;
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_queue == 0u)
    {
        return DEN_ERR_STATE;
    }
    return DEN_OK;
}

den_err den_prefs_save_queue(den_prefs *prefs, const den_prefs_queue_record *q)
{
    /* One chunk's worth of payload at a time — the old single-record buffer
     * grew with the queue, and 1024 hashes are 8 KiB of stack this frame
     * does not have to spend (§12.10's arena is the caller's, not a local's). */
    uint8_t payload[DEN_PREFS_QUEUE_V2_HEADER_BYTES
                    + (DEN_PREFS_QUEUE_CHUNK_TRACKS * 8u)];
    den_err err;
    uint32_t generation = 1u;
    uint32_t latest_generation = 0u;
    uint32_t parity;
    uint8_t found = 0u;
    uint32_t i;

    if ((prefs == NULL) || (q == NULL)
        || (q->count > DEN_PREFS_QUEUE_MAX_TRACKS))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }

    if (q->count <= DEN_PREFS_QUEUE_CHUNK_TRACKS)
    {
        /* The legacy one-record queue, byte for byte: a device that never
         * heard of chunks reads it exactly as it always has. */
        uint32_t len;

        prefs_put16(&payload[0], q->count);
        prefs_put16(&payload[2], q->cursor);
        prefs_put32(&payload[4], q->elapsed_ms);
        for (i = 0u; i < (uint32_t)q->count; ++i)
        {
            prefs_put64(&payload[DEN_PREFS_QUEUE_HEADER_BYTES + (i * 8u)],
                        q->hashes[i]);
        }
        len = DEN_PREFS_QUEUE_HEADER_BYTES + ((uint32_t)q->count * 8u);
        return prefs_append(prefs, DEN_PREFS_TYPE_QUEUE,
                            DEN_PREFS_KEY_QUEUE_STATE, payload, len);
    }

    /* Only a complete generation advances the next save's number. An
     * interrupted, uncommitted generation is therefore retried in the same
     * slot instead of overwriting the last complete one. */
    err = prefs_load_v2_queue(prefs, NULL, &latest_generation, &found);
    if (err != DEN_OK)
    {
        return err;
    }
    if (found != 0u)
    {
        generation = latest_generation + 1u;
    }
    parity = generation & 1u;

    /* Chunks first, manifest last. Until that final append succeeds there is
     * no commit record for this generation and readers keep the previous
     * complete queue. */
    {
        uint32_t offset = 0u;
        uint32_t index = 0u;

        while (offset < (uint32_t)q->count)
        {
            uint32_t remaining = (uint32_t)q->count - offset;
            uint32_t chunk_count = (remaining > DEN_PREFS_QUEUE_CHUNK_TRACKS)
                                       ? DEN_PREFS_QUEUE_CHUNK_TRACKS
                                       : remaining;
            uint32_t len;
            uint32_t key = DEN_PREFS_QUEUE_V2_KEY_BASE
                           + (parity * DEN_PREFS_QUEUE_V2_KEY_STRIDE) + index;

            prefs_put16(&payload[0], (uint16_t)chunk_count);
            prefs_put16(&payload[2], (uint16_t)index);
            prefs_put16(&payload[4], q->count);
            prefs_put16(&payload[6], 0u);
            prefs_put32(&payload[8], generation);
            prefs_put16(&payload[12], DEN_PREFS_QUEUE_V2_VERSION);
            prefs_put16(&payload[14], 0u);
            for (i = 0u; i < chunk_count; ++i)
            {
                prefs_put64(&payload[DEN_PREFS_QUEUE_V2_HEADER_BYTES
                                     + (i * 8u)],
                            q->hashes[offset + i]);
            }
            len = DEN_PREFS_QUEUE_V2_HEADER_BYTES + (chunk_count * 8u);
            err = prefs_append(prefs, DEN_PREFS_TYPE_QUEUE_CHUNK, key,
                               payload, len);
            if (err != DEN_OK)
            {
                return err;
            }
            offset += chunk_count;
            ++index;
        }
    }

    prefs_put16(&payload[0], q->count);
    prefs_put16(&payload[2], q->cursor);
    prefs_put32(&payload[4], q->elapsed_ms);
    prefs_put32(&payload[8], generation);
    prefs_put16(&payload[12], DEN_PREFS_QUEUE_V2_VERSION);
    prefs_put16(&payload[14], 0u);
    return prefs_append(prefs, DEN_PREFS_TYPE_QUEUE,
                        DEN_PREFS_QUEUE_V2_KEY_BASE + parity, payload,
                        DEN_PREFS_QUEUE_V2_HEADER_BYTES);
}

den_err den_prefs_log_failure(den_prefs *prefs, uint16_t source, uint16_t code,
                              uint32_t detail, uint64_t context)
{
    uint8_t payload[DEN_PREFS_FAILURE_BYTES];

    if (prefs == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    prefs_put16(&payload[0], source);
    prefs_put16(&payload[2], code);
    prefs_put32(&payload[4], detail);
    prefs_put64(&payload[8], context);
    return prefs_append(prefs, DEN_PREFS_TYPE_FAILURE,
                        DEN_PREFS_KEY_FAILURE_LAST, payload,
                        (uint32_t)sizeof payload);
}

den_err den_prefs_load_last_failure(den_prefs *prefs,
                                    den_prefs_failure_record *out)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_scan_init(&scan, DEN_PREFS_TYPE_FAILURE, DEN_PREFS_KEY_FAILURE_LAST);
    scan.match_any_key = 1u;
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_failure == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.failure_out;
    return DEN_OK;
}

den_err den_prefs_log_scrobble(den_prefs *prefs, uint64_t content_hash,
                               uint32_t played_ms, uint32_t duration_ms,
                               uint32_t flags)
{
    uint8_t payload[DEN_PREFS_SCROBBLE_BYTES];
    struct prefs_scrobble_scan scan;
    den_err err;
    uint32_t sequence;
    uint32_t key;

    if ((prefs == NULL) || (content_hash == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    if (prefs->scrobble_seq_loaded == 0u)
    {
        prefs_scrobble_scan_init(&scan, NULL, NULL);
        if (prefs_read_log(prefs, prefs_visit_scrobble, &scan) != DEN_OK)
        {
            return DEN_ERR_STATE;
        }
        prefs->scrobble_next_seq = scan.max_seq + 1u;
        prefs->scrobble_seq_loaded = 1u;
    }

    sequence = prefs->scrobble_next_seq;
    prefs_put64(&payload[0], content_hash);
    prefs_put32(&payload[8], played_ms);
    prefs_put32(&payload[12], duration_ms);
    prefs_put32(&payload[16], sequence);
    prefs_put32(&payload[20], flags);
    key = (sequence - 1u) & (DEN_PREFS_SCROBBLE_RING_SLOTS - 1u);
    err = prefs_append(prefs, DEN_PREFS_TYPE_SCROBBLE, key, payload,
                       DEN_PREFS_SCROBBLE_BYTES);
    if (err == DEN_OK)
    {
        prefs->scrobble_next_seq = sequence + 1u;
    }
    return err;
}

den_err den_prefs_load_scrobbles(den_prefs *prefs,
                                 den_prefs_scrobble_record *out,
                                 uint32_t capacity, uint32_t *out_count)
{
    struct prefs_scrobble_scan scan;
    den_prefs_scrobble_record table[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint8_t occupied[DEN_PREFS_SCROBBLE_RING_SLOTS];
    uint8_t *table_bytes = (uint8_t *)table;
    uint32_t count = 0u;
    uint32_t written;
    uint32_t i;

    if ((prefs == NULL) || (out_count == NULL)
        || ((capacity > 0u) && (out == NULL)))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    for (i = 0u; i < (uint32_t)sizeof table; ++i)
    {
        table_bytes[i] = 0u;
    }
    for (i = 0u; i < DEN_PREFS_SCROBBLE_RING_SLOTS; ++i)
    {
        occupied[i] = 0u;
    }
    prefs_scrobble_scan_init(&scan, table, occupied);
    if (prefs_read_log(prefs, prefs_visit_scrobble, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }

    /* The visitor leaves one record per key; compact those to the front, then
     * order them by sequence. Insertion sort rather than recursion: 32 entries
     * and no call stack beyond this frame (§13.6). */
    for (i = 0u; i < DEN_PREFS_SCROBBLE_RING_SLOTS; ++i)
    {
        if (occupied[i] != 0u)
        {
            table[count] = table[i];
            ++count;
        }
    }
    for (i = 1u; i < count; ++i)
    {
        den_prefs_scrobble_record hold = table[i];
        uint32_t j = i;

        while ((j > 0u) && (table[j - 1u].sequence > hold.sequence))
        {
            table[j] = table[j - 1u];
            --j;
        }
        table[j] = hold;
    }

    written = (count < capacity) ? count : capacity;
    for (i = 0u; i < written; ++i)
    {
        out[i] = table[i];
    }
    *out_count = written;
    return DEN_OK;
}

typedef struct prefs_pin_scan
{
    uint32_t newest;
    den_prefs_pin_record *slots;
} prefs_pin_scan;

static den_state_status prefs_visit_pin(void *context, uint16_t type,
                                        uint32_t key, const void *payload,
                                        uint32_t length)
{
    prefs_pin_scan *scan = context;
    const uint8_t *bytes = payload;
    if (type != DEN_PREFS_TYPE_PIN || length != DEN_PREFS_PIN_BYTES)
        return DEN_STATE_OK;

    uint64_t hash = prefs_le64(bytes);
    uint32_t sequence = prefs_le32(&bytes[12]);
    if (hash == 0u || sequence == 0u ||
        key != ((sequence - 1u) & (DEN_PREFS_PIN_RING_SLOTS - 1u)))
        return DEN_STATE_OK;
    if (sequence > scan->newest)
        scan->newest = sequence;
    if (scan->slots != NULL && sequence > scan->slots[key].sequence)
    {
        scan->slots[key].content_hash = hash;
        scan->slots[key].position_ms = prefs_le32(&bytes[8]);
        scan->slots[key].sequence = sequence;
        scan->slots[key].flags = prefs_le32(&bytes[16]);
    }
    return DEN_STATE_OK;
}

den_err den_prefs_log_pin(den_prefs *prefs, uint64_t content_hash,
                         uint32_t position_ms, uint32_t flags)
{
    uint8_t payload[DEN_PREFS_PIN_BYTES];
    if (prefs == NULL || content_hash == 0u)
        return DEN_ERR_ARGUMENT;
    if (prefs->open == 0u)
        return DEN_ERR_STATE;
    if (!prefs->pin_seq_loaded)
    {
        prefs_pin_scan scan = {0u, NULL};
        den_err err = prefs_read_log(prefs, prefs_visit_pin, &scan);
        if (err != DEN_OK)
            return err;
        prefs->pin_next_seq = scan.newest + 1u;
        prefs->pin_seq_loaded = 1u;
    }
    uint32_t sequence = prefs->pin_next_seq;
    if (sequence == 0u)
        return DEN_ERR_FULL;

    prefs_put64(payload, content_hash);
    prefs_put32(&payload[8], position_ms);
    prefs_put32(&payload[12], sequence);
    prefs_put32(&payload[16], flags);
    den_err err = prefs_append(prefs, DEN_PREFS_TYPE_PIN,
        (sequence - 1u) & (DEN_PREFS_PIN_RING_SLOTS - 1u), payload, sizeof payload);
    if (err == DEN_OK)
        prefs->pin_next_seq = sequence + 1u;
    return err;
}

static den_prefs_pin_record s_pin_slots[DEN_PREFS_PIN_RING_SLOTS];

den_err den_prefs_load_pins(den_prefs *prefs, den_prefs_pin_record *out,
                           uint32_t capacity, uint32_t *out_count)
{
    if (prefs == NULL || out_count == NULL || (capacity != 0u && out == NULL))
        return DEN_ERR_ARGUMENT;
    for (uint32_t i = 0u; i < DEN_PREFS_PIN_RING_SLOTS; ++i)
        s_pin_slots[i].sequence = 0u;

    prefs_pin_scan scan = {0u, s_pin_slots};
    den_err err = prefs_read_log(prefs, prefs_visit_pin, &scan);
    if (err != DEN_OK)
        return err;
    uint32_t count = 0u;
    if (scan.newest != 0u)
    {
        uint32_t live = scan.newest < DEN_PREFS_PIN_RING_SLOTS ?
                        scan.newest : DEN_PREFS_PIN_RING_SLOTS;
        for (uint32_t i = 0u; i < live && count < capacity; ++i)
        {
            uint32_t sequence = scan.newest - (live - 1u - i);
            uint32_t key = (sequence - 1u) & (DEN_PREFS_PIN_RING_SLOTS - 1u);
            if (s_pin_slots[key].sequence == sequence)
                out[count++] = s_pin_slots[key];
        }
    }
    *out_count = count;
    return DEN_OK;
}

den_err den_prefs_save_room(den_prefs *prefs, uint8_t room_id,
                            const den_prefs_room_record *room)
{
    uint8_t bytes[PREFS_ROOM_HEADER_BYTES + 8u * DEN_PREFS_ROOM_MAX_TRACKS];
    if (prefs == NULL || room == NULL || room_id >= DEN_PREFS_ROOM_COUNT ||
        !prefs_room_valid(room->count, room->cursor, room->eq_preset,
                          room->shuffle, room->repeat, room->brightness))
        return DEN_ERR_ARGUMENT;
    if (!prefs->open)
        return DEN_ERR_STATE;

    prefs_put16(bytes, room->count);
    prefs_put16(&bytes[2], room->cursor);
    prefs_put32(&bytes[4], room->elapsed_ms);
    bytes[8] = room->volume;
    bytes[9] = room->eq_preset;
    bytes[10] = room->shuffle;
    bytes[11] = room->repeat;
    bytes[12] = room->brightness;
    bytes[13] = PREFS_ROOM_VERSION;
    prefs_put16(&bytes[14], 0u);
    for (uint32_t i = 0u; i < room->count; ++i)
        prefs_put64(&bytes[PREFS_ROOM_HEADER_BYTES + i * 8u], room->hashes[i]);
    return prefs_append(prefs, DEN_PREFS_TYPE_ROOM, room_id, bytes,
                        PREFS_ROOM_HEADER_BYTES + (uint32_t)room->count * 8u);
}

den_err den_prefs_load_room(den_prefs *prefs, uint8_t room_id,
                            den_prefs_room_record *room)
{
    struct prefs_scan scan;
    if (prefs == NULL || room == NULL || room_id >= DEN_PREFS_ROOM_COUNT)
        return DEN_ERR_ARGUMENT;
    room->count = 0u;
    room->cursor = 0u;
    room->elapsed_ms = 0u;
    room->volume = DEN_PREFS_DEFAULT_VOLUME;
    room->eq_preset = 0u;
    room->shuffle = 0u;
    room->repeat = 0u;
    room->brightness = 1u;
    prefs_scan_init(&scan, DEN_PREFS_TYPE_ROOM, room_id);
    scan.room_out = room;
    return prefs_scan_log(prefs, &scan);
}

den_err den_prefs_save_active_room(den_prefs *prefs, uint8_t room_id)
{
    if (prefs == NULL || room_id >= DEN_PREFS_ROOM_COUNT)
        return DEN_ERR_ARGUMENT;
    if (!prefs->open)
        return DEN_ERR_STATE;
    return prefs_append(prefs, DEN_PREFS_TYPE_ROOM, PREFS_ROOM_ACTIVE_KEY, &room_id, 1u);
}

den_err den_prefs_load_active_room(den_prefs *prefs, uint8_t *room_id)
{
    struct prefs_scan scan;
    if (prefs == NULL || room_id == NULL)
        return DEN_ERR_ARGUMENT;
    prefs_scan_init(&scan, DEN_PREFS_TYPE_ROOM, PREFS_ROOM_ACTIVE_KEY);
    den_err err = prefs_scan_log(prefs, &scan);
    if (err != DEN_OK || !scan.found_byte)
        return DEN_ERR_STATE;
    *room_id = scan.byte;
    return DEN_OK;
}

den_err den_prefs_load_game_data(den_prefs *prefs, uint32_t key, uint8_t *data, uint32_t len)
{
    struct prefs_scan scan;
    if (!prefs || !data || key < DEN_PREFS_KEY_CHESS || key > DEN_PREFS_KEY_ROUNDS ||
        !len || len > DEN_STATE_MAX_PAYLOAD)
        return DEN_ERR_ARGUMENT;
    prefs_scan_init(&scan, DEN_PREFS_TYPE_GAME, key);
    scan.game_data = data;
    scan.game_len = len;
    return (prefs_scan_log(prefs, &scan) == DEN_OK && scan.found_data) ? DEN_OK
                                                                       : DEN_ERR_STATE;
}

den_err den_prefs_save_game_data(den_prefs *prefs, uint32_t key, const uint8_t *data,
                                 uint32_t len)
{
    if (!prefs || !data || key < DEN_PREFS_KEY_CHESS || key > DEN_PREFS_KEY_ROUNDS ||
        !len || len > DEN_STATE_MAX_PAYLOAD)
        return DEN_ERR_ARGUMENT;
    if (!prefs->open)
        return DEN_ERR_STATE;
    return prefs_append(prefs, DEN_PREFS_TYPE_GAME, key, data, len);
}

den_err den_prefs_load_game_options(den_prefs *prefs, uint8_t *flags)
{
    return prefs_load_byte(prefs, DEN_PREFS_KEY_GAME_OPTIONS, flags);
}

den_err den_prefs_save_game_options(den_prefs *prefs, uint8_t flags)
{
    return prefs_save_byte(prefs, DEN_PREFS_KEY_GAME_OPTIONS, flags);
}

den_err den_prefs_load_game2048(den_prefs *prefs,
                                den_prefs_game2048_record *out)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_scan_init(&scan, DEN_PREFS_TYPE_GAME, DEN_PREFS_KEY_GAME_2048);
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_game2048 == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.game2048_out;
    return DEN_OK;
}

den_err den_prefs_save_game2048(den_prefs *prefs,
                                const den_prefs_game2048_record *record)
{
    uint8_t payload[DEN_PREFS_GAME2048_BYTES];
    uint32_t i;

    if ((prefs == NULL) || (record == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    for (i = 0u; i < 16u; ++i)
    {
        payload[i] = record->tiles[i];
    }
    prefs_put32(&payload[16], record->score);
    prefs_put32(&payload[20], record->best);
    payload[24] = record->aim;
    payload[25] = record->over;
    payload[26] = record->won;
    payload[27] = record->keep_going;
    prefs_put32(&payload[28], record->rng_state);
    prefs_put32(&payload[32], record->opening_seed);
    return prefs_append(prefs, DEN_PREFS_TYPE_GAME, DEN_PREFS_KEY_GAME_2048,
                        payload, sizeof payload);
}

den_err den_prefs_load_game_sudoku(den_prefs *prefs,
                                   den_prefs_game_sudoku_record *out)
{
    struct prefs_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    prefs_scan_init(&scan, DEN_PREFS_TYPE_GAME, DEN_PREFS_KEY_GAME_SUDOKU);
    if (prefs_scan_log(prefs, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found_game_sudoku == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.game_sudoku_out;
    return DEN_OK;
}

den_err den_prefs_save_game_sudoku(den_prefs *prefs,
                                   const den_prefs_game_sudoku_record *record)
{
    uint8_t payload[DEN_PREFS_GAME_SUDOKU_BYTES];
    uint32_t i;

    if ((prefs == NULL) || (record == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    for (i = 0u; i < DEN_PREFS_GAME_SUDOKU_CELLS; ++i)
    {
        payload[i] = record->entries[i];
    }
    payload[81] = record->cursor;
    payload[82] = record->puzzle;
    payload[83] = record->solved;
    return prefs_append(prefs, DEN_PREFS_TYPE_GAME, DEN_PREFS_KEY_GAME_SUDOKU,
                        payload, DEN_PREFS_GAME_SUDOKU_BYTES);
}

den_err den_prefs_decode_settings_bin(const uint8_t *bytes, size_t length,
                                      den_prefs_settings_bin *out)
{
    den_prefs_settings_bin decoded;
    uint16_t version;
    uint16_t flags;
    uint32_t stored_crc;
    uint32_t actual_crc;
    uint32_t i;

    if ((bytes == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (length != DEN_PREFS_SETTINGS_BIN_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs_le32(&bytes[0]) != DEN_PREFS_SETTINGS_BIN_MAGIC)
    {
        return DEN_ERR_STATE;
    }
    version = prefs_le16(&bytes[4]);
    if (version != DEN_PREFS_SETTINGS_BIN_VERSION)
    {
        return DEN_ERR_STATE;
    }
    stored_crc = prefs_le32(&bytes[60]);
    actual_crc = den_crc32c(0u, bytes, 60u);
    if (stored_crc != actual_crc)
    {
        return DEN_ERR_STATE;
    }

    /* Refuse the whole image before the caller applies its first field. These
     * are the companion's enum and Boolean domains, not values to clamp into
     * a different setting. Volume is the exception: every uint8_t is valid. */
    if ((bytes[8] > 4u) || (bytes[9] > 4u) || (bytes[10] > 1u)
        || (bytes[11] > 2u) || (bytes[12] > 1u) || (bytes[13] > 6u)
        || (bytes[15] > 1u) || (bytes[16] > 1u) || (bytes[17] > 2u)
        || (bytes[23] > 4u) || (prefs_sleep_timer_valid(bytes[32]) == 0u)
        || (bytes[33] > 1u) || (bytes[34] > 1u) || (bytes[35] > 2u))
    {
        return DEN_ERR_ARGUMENT;
    }

    flags = prefs_le16(&bytes[6]);
    decoded.accent = bytes[8];
    decoded.backlight_index = bytes[9];
    decoded.shuffle = bytes[10];
    decoded.repeat = bytes[11];
    decoded.volume_limit = bytes[12];
    decoded.eq_preset = bytes[13];
    decoded.volume_255 = bytes[14];
    decoded.album_view_list = bytes[15];
    decoded.show_format = bytes[16];
    decoded.replaygain_mode = bytes[17];
    /* The companion ignores flag bits it does not know and clamps custom EQ
     * bands to its -12..+12 dB domain. Keep that wire compatibility rather
     * than inventing a new refusal or preservation policy here. */
    decoded.eq_custom_active =
        ((flags & DEN_PREFS_SETTINGS_FLAG_EQ_CUSTOM) != 0u) ? 1u : 0u;
    for (i = 0u; i < 5u; ++i)
    {
        int8_t g = (int8_t)bytes[18u + i];
        if (g < -12)
        {
            g = -12;
        }
        else if (g > 12)
        {
            g = 12;
        }
        decoded.eq_custom_db[i] = g;
    }
    /* Byte 23 is BacklightBrightness (0 legacy/unset -> 1 = 50%, 1..4 -> 0..3). */
    decoded.brightness_index =
        (bytes[23] == 0u) ? 1u : (uint8_t)(bytes[23] - 1u);
    decoded.updated_unix_s = prefs_le64(&bytes[24]);
    /* Byte 32 was reserved zero before the sleep timer existed. Zero is both
     * that legacy value and Off; 15 and 45 retain their legacy mappings. */
    decoded.sleep_timer_minutes = bytes[32];
    decoded.battery_always_visible = bytes[33];
    decoded.player_layout = bytes[34];
    decoded.progress_style = bytes[35];
    *out = decoded;
    return DEN_OK;
}
