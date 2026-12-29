/* den_prefs_records.c — the type-4 failure, type-5 scrobble, type-8 memory
 * pin, and type-9 listening room records, split from den_prefs.c.
 *
 * Each record family keeps its own small visitor and scan state rather than
 * sharing a monolithic struct, so a reader of this file sees one wire format
 * at a time. The scrobble and pin rings share their slot arithmetic — the key
 * is (sequence - 1) & (slots - 1) — but their payloads differ (24 vs 20
 * bytes), so the codecs stay separate and explicit.
 */
#include "den_prefs_records.h"

#include <stddef.h>

/* --- type 4: the last failure --------------------------------------------- */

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
    den_prefs_put16(&payload[0], source);
    den_prefs_put16(&payload[2], code);
    den_prefs_put32(&payload[4], detail);
    den_prefs_put64(&payload[8], context);
    return den_prefs_append(prefs, DEN_PREFS_TYPE_FAILURE,
                            DEN_PREFS_KEY_FAILURE_LAST, payload,
                            (uint32_t)sizeof payload);
}

struct prefs_failure_scan
{
    uint8_t found;
    den_prefs_failure_record failure;
};

static den_state_status prefs_visit_failure(void *context, uint16_t type,
                                            uint32_t key, const void *payload,
                                            uint32_t length)
{
    struct prefs_failure_scan *scan = (struct prefs_failure_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    (void)key; /* match_any_key: the last failure of any key wins */
    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    /* match_any_key: the failure record is the last one of its type, whatever
     * key it carried. */
    if ((type == DEN_PREFS_TYPE_FAILURE)
        && (length == DEN_PREFS_FAILURE_BYTES))
    {
        scan->found = 1u;
        scan->failure.source = den_prefs_le16(&bytes[0]);
        scan->failure.code = den_prefs_le16(&bytes[2]);
        scan->failure.detail = den_prefs_le32(&bytes[4]);
        scan->failure.context = den_prefs_le64(&bytes[8]);
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_last_failure(den_prefs *prefs,
                                    den_prefs_failure_record *out)
{
    struct prefs_failure_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.found = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_failure, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.failure;
    return DEN_OK;
}

/* --- type 5: the scrobble ring --------------------------------------------- */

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
    sequence = den_prefs_le32(&bytes[16]);
    if ((scan->found == 0u) || (sequence > scan->max_seq))
    {
        scan->max_seq = sequence;
        scan->found = 1u;
    }
    if ((scan->records != NULL) && (scan->occupied != NULL)
        && (key < DEN_PREFS_SCROBBLE_RING_SLOTS))
    {
        scan->records[key].content_hash = den_prefs_le64(&bytes[0]);
        scan->records[key].played_ms = den_prefs_le32(&bytes[8]);
        scan->records[key].duration_ms = den_prefs_le32(&bytes[12]);
        scan->records[key].sequence = sequence;
        scan->records[key].flags = den_prefs_le32(&bytes[20]);
        scan->occupied[key] = 1u;
    }
    return DEN_STATE_OK;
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
        if (den_prefs_read_log(prefs, prefs_visit_scrobble, &scan) != DEN_OK)
        {
            return DEN_ERR_STATE;
        }
        prefs->scrobble_next_seq = scan.max_seq + 1u;
        prefs->scrobble_seq_loaded = 1u;
    }

    sequence = prefs->scrobble_next_seq;
    den_prefs_put64(&payload[0], content_hash);
    den_prefs_put32(&payload[8], played_ms);
    den_prefs_put32(&payload[12], duration_ms);
    den_prefs_put32(&payload[16], sequence);
    den_prefs_put32(&payload[20], flags);
    key = (sequence - 1u) & (DEN_PREFS_SCROBBLE_RING_SLOTS - 1u);
    err = den_prefs_append(prefs, DEN_PREFS_TYPE_SCROBBLE, key, payload,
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
    if (den_prefs_read_log(prefs, prefs_visit_scrobble, &scan) != DEN_OK)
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

/* --- type 8: the memory pin ring -------------------------------------------- */

typedef struct prefs_pin_scan
{
    uint32_t newest;
    den_prefs_pin_record *slots;
} prefs_pin_scan;

static den_state_status prefs_visit_pin(void *context, uint16_t type,
                                        uint32_t key, const void *payload,
                                        uint32_t length)
{
    prefs_pin_scan *scan = (prefs_pin_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint64_t hash;
    uint32_t sequence;

    if ((type != DEN_PREFS_TYPE_PIN) || (length != DEN_PREFS_PIN_BYTES))
        return DEN_STATE_OK;

    hash = den_prefs_le64(bytes);
    sequence = den_prefs_le32(&bytes[12]);
    if ((hash == 0u) || (sequence == 0u)
        || (key != ((sequence - 1u) & (DEN_PREFS_PIN_RING_SLOTS - 1u))))
        return DEN_STATE_OK;
    if (sequence > scan->newest)
        scan->newest = sequence;
    if ((scan->slots != NULL) && (sequence > scan->slots[key].sequence))
    {
        scan->slots[key].content_hash = hash;
        scan->slots[key].position_ms = den_prefs_le32(&bytes[8]);
        scan->slots[key].sequence = sequence;
        scan->slots[key].flags = den_prefs_le32(&bytes[16]);
    }
    return DEN_STATE_OK;
}

den_err den_prefs_log_pin(den_prefs *prefs, uint64_t content_hash,
                         uint32_t position_ms, uint32_t flags)
{
    uint8_t payload[DEN_PREFS_PIN_BYTES];
    uint32_t sequence;
    den_err err;

    if ((prefs == NULL) || (content_hash == 0u))
        return DEN_ERR_ARGUMENT;
    if (prefs->open == 0u)
        return DEN_ERR_STATE;
    if (prefs->pin_seq_loaded == 0u)
    {
        prefs_pin_scan scan = {0u, NULL};

        err = den_prefs_read_log(prefs, prefs_visit_pin, &scan);
        if (err != DEN_OK)
            return err;
        prefs->pin_next_seq = scan.newest + 1u;
        prefs->pin_seq_loaded = 1u;
    }
    sequence = prefs->pin_next_seq;
    if (sequence == 0u)
        return DEN_ERR_FULL;

    den_prefs_put64(payload, content_hash);
    den_prefs_put32(&payload[8], position_ms);
    den_prefs_put32(&payload[12], sequence);
    den_prefs_put32(&payload[16], flags);
    err = den_prefs_append(prefs, DEN_PREFS_TYPE_PIN,
                           (sequence - 1u) & (DEN_PREFS_PIN_RING_SLOTS - 1u),
                           payload, (uint32_t)sizeof payload);
    if (err == DEN_OK)
        prefs->pin_next_seq = sequence + 1u;
    return err;
}

static den_prefs_pin_record s_pin_slots[DEN_PREFS_PIN_RING_SLOTS];

den_err den_prefs_load_pins(den_prefs *prefs, den_prefs_pin_record *out,
                           uint32_t capacity, uint32_t *out_count)
{
    prefs_pin_scan scan;
    den_err err;
    uint32_t count = 0u;
    uint32_t i;

    if ((prefs == NULL) || (out_count == NULL)
        || ((capacity != 0u) && (out == NULL)))
        return DEN_ERR_ARGUMENT;
    for (i = 0u; i < DEN_PREFS_PIN_RING_SLOTS; ++i)
        s_pin_slots[i].sequence = 0u;

    scan.newest = 0u;
    scan.slots = s_pin_slots;
    err = den_prefs_read_log(prefs, prefs_visit_pin, &scan);
    if (err != DEN_OK)
        return err;
    if (scan.newest != 0u)
    {
        uint32_t live = (scan.newest < DEN_PREFS_PIN_RING_SLOTS)
                            ? scan.newest
                            : DEN_PREFS_PIN_RING_SLOTS;

        for (i = 0u; (i < live) && (count < capacity); ++i)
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

/* --- type 9: the listening rooms -------------------------------------------- */

#define PREFS_ROOM_HEADER_BYTES 16u
#define PREFS_ROOM_VERSION 1u
#define PREFS_ROOM_ACTIVE_KEY DEN_PREFS_ROOM_COUNT

typedef char den_room_record_fits[
    (PREFS_ROOM_HEADER_BYTES + 8u * DEN_PREFS_ROOM_MAX_TRACKS <=
     DEN_STATE_MAX_PAYLOAD) ? 1 : -1];

static int prefs_room_valid(uint16_t count, uint16_t cursor, uint8_t eq,
                            uint8_t shuffle, uint8_t repeat, uint8_t brightness)
{
    return count <= DEN_PREFS_ROOM_MAX_TRACKS &&
           (count == 0u ? cursor == 0u : cursor < count) &&
           eq <= 6u && shuffle <= 1u && repeat <= 2u && brightness <= 3u;
}

static uint8_t prefs_decode_room(const uint8_t *bytes, uint32_t length,
                              den_prefs_room_record *room)
{
    uint16_t count;
    uint16_t cursor;
    uint32_t i;

    if ((length < PREFS_ROOM_HEADER_BYTES)
        || (bytes[13] != PREFS_ROOM_VERSION))
        return 0u;
    count = den_prefs_le16(bytes);
    cursor = den_prefs_le16(&bytes[2]);
    if ((length != PREFS_ROOM_HEADER_BYTES + (uint32_t)count * 8u)
        || !prefs_room_valid(count, cursor, bytes[9], bytes[10], bytes[11],
                             bytes[12]))
        return 0u;

    room->count = count;
    room->cursor = cursor;
    room->elapsed_ms = den_prefs_le32(&bytes[4]);
    room->volume = bytes[8];
    room->eq_preset = bytes[9];
    room->shuffle = bytes[10];
    room->repeat = bytes[11];
    room->brightness = bytes[12];
    for (i = 0u; i < (uint32_t)count; ++i)
        room->hashes[i] =
            den_prefs_le64(&bytes[PREFS_ROOM_HEADER_BYTES + i * 8u]);
    return 1u;
}

den_err den_prefs_save_room(den_prefs *prefs, uint8_t room_id,
                            const den_prefs_room_record *room)
{
    uint8_t bytes[PREFS_ROOM_HEADER_BYTES + 8u * DEN_PREFS_ROOM_MAX_TRACKS];
    uint32_t i;

    if ((prefs == NULL) || (room == NULL)
        || (room_id >= DEN_PREFS_ROOM_COUNT)
        || !prefs_room_valid(room->count, room->cursor, room->eq_preset,
                             room->shuffle, room->repeat, room->brightness))
        return DEN_ERR_ARGUMENT;
    if (prefs->open == 0u)
        return DEN_ERR_STATE;

    den_prefs_put16(bytes, room->count);
    den_prefs_put16(&bytes[2], room->cursor);
    den_prefs_put32(&bytes[4], room->elapsed_ms);
    bytes[8] = room->volume;
    bytes[9] = room->eq_preset;
    bytes[10] = room->shuffle;
    bytes[11] = room->repeat;
    bytes[12] = room->brightness;
    bytes[13] = PREFS_ROOM_VERSION;
    den_prefs_put16(&bytes[14], 0u);
    for (i = 0u; i < (uint32_t)room->count; ++i)
        den_prefs_put64(&bytes[PREFS_ROOM_HEADER_BYTES + i * 8u],
                        room->hashes[i]);
    return den_prefs_append(prefs, DEN_PREFS_TYPE_ROOM, room_id, bytes,
                            PREFS_ROOM_HEADER_BYTES
                                + (uint32_t)room->count * 8u);
}

struct prefs_room_scan
{
    uint32_t key; /* the room_id or PREFS_ROOM_ACTIVE_KEY to match */
    den_prefs_room_record *room_out;
    uint8_t found_data;
    uint8_t found_byte;
    uint8_t byte;
};

static den_state_status prefs_visit_room(void *context, uint16_t type,
                                         uint32_t key, const void *payload,
                                         uint32_t length)
{
    struct prefs_room_scan *scan = (struct prefs_room_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type != DEN_PREFS_TYPE_ROOM) || (key != scan->key))
    {
        return DEN_STATE_OK;
    }
    if (scan->room_out != NULL)
    {
        /* A room snapshot record: decode it into the caller's struct. */
        scan->found_data = 1u;
        scan->found_byte = prefs_decode_room(bytes, length, scan->room_out);
    }
    else
    {
        /* The active-room record: one byte, the room index. */
        scan->found_byte = ((length == 1u) && (bytes[0] < DEN_PREFS_ROOM_COUNT))
                               ? 1u
                               : 0u;
        if (scan->found_byte != 0u)
            scan->byte = bytes[0];
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_room(den_prefs *prefs, uint8_t room_id,
                            den_prefs_room_record *room)
{
    struct prefs_room_scan scan;
    den_err err;

    if ((prefs == NULL) || (room == NULL) || (room_id >= DEN_PREFS_ROOM_COUNT))
        return DEN_ERR_ARGUMENT;
    room->count = 0u;
    room->cursor = 0u;
    room->elapsed_ms = 0u;
    room->volume = DEN_PREFS_DEFAULT_VOLUME;
    room->eq_preset = 0u;
    room->shuffle = 0u;
    room->repeat = 0u;
    room->brightness = 1u;
    scan.key = room_id;
    scan.room_out = room;
    scan.found_data = 0u;
    scan.found_byte = 0u;
    scan.byte = 0u;
    err = den_prefs_read_log(prefs, prefs_visit_room, &scan);
    if ((err == DEN_OK) && (scan.found_data != 0u)
        && (scan.found_byte == 0u))
        return DEN_ERR_STATE;
    return err;
}

den_err den_prefs_save_active_room(den_prefs *prefs, uint8_t room_id)
{
    if ((prefs == NULL) || (room_id >= DEN_PREFS_ROOM_COUNT))
        return DEN_ERR_ARGUMENT;
    if (prefs->open == 0u)
        return DEN_ERR_STATE;
    return den_prefs_append(prefs, DEN_PREFS_TYPE_ROOM, PREFS_ROOM_ACTIVE_KEY,
                            &room_id, 1u);
}

den_err den_prefs_load_active_room(den_prefs *prefs, uint8_t *room_id)
{
    struct prefs_room_scan scan;
    den_err err;

    if ((prefs == NULL) || (room_id == NULL))
        return DEN_ERR_ARGUMENT;
    scan.key = PREFS_ROOM_ACTIVE_KEY;
    scan.room_out = NULL;
    scan.found_data = 0u;
    scan.found_byte = 0u;
    scan.byte = 0u;
    err = den_prefs_read_log(prefs, prefs_visit_room, &scan);
    if ((err != DEN_OK) || (scan.found_byte == 0u))
        return DEN_ERR_STATE;
    *room_id = scan.byte;
    return DEN_OK;
}

/* --- type 7: the click-wheel game snapshots (keys 7..9) -------------------
 *
 * The three snapshots are opaque fixed-width little-endian blobs: the store
 * keeps the bytes and the UI modules validate every field on restore. One
 * visitor and one append serve all three keys; the public functions below
 * are thin wrappers that name the key and the expected length.
 */

struct prefs_game_blob_scan
{
    uint32_t key;
    uint32_t len;
    uint8_t *data;
    uint8_t found;
};

static den_state_status prefs_visit_game_blob(void *context, uint16_t type,
                                              uint32_t key,
                                              const void *payload,
                                              uint32_t length)
{
    struct prefs_game_blob_scan *scan =
        (struct prefs_game_blob_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_GAME) && (key == scan->key)
        && (length == scan->len))
    {
        for (i = 0u; i < length; ++i)
        {
            scan->data[i] = bytes[i];
        }
        scan->found = 1u;
    }
    return DEN_STATE_OK;
}

static den_err prefs_load_game_blob(den_prefs *prefs, uint32_t key,
                                    uint8_t *out, uint32_t len)
{
    struct prefs_game_blob_scan scan;

    if ((prefs == NULL) || (out == NULL) || (len == 0u)
        || (len > DEN_STATE_MAX_PAYLOAD))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.key = key;
    scan.len = len;
    scan.data = out;
    scan.found = 0u;
    return (den_prefs_read_log(prefs, prefs_visit_game_blob, &scan) == DEN_OK
            && scan.found != 0u)
               ? DEN_OK
               : DEN_ERR_STATE;
}

static den_err prefs_save_game_blob(den_prefs *prefs, uint32_t key,
                                    const uint8_t *data, uint32_t len)
{
    if ((prefs == NULL) || (data == NULL) || (len == 0u)
        || (len > DEN_STATE_MAX_PAYLOAD))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (prefs->open == 0u)
    {
        return DEN_ERR_STATE;
    }
    return den_prefs_append(prefs, DEN_PREFS_TYPE_GAME, key, data, len);
}

den_err den_prefs_load_solitaire(den_prefs *prefs, uint8_t *out, uint32_t len)
{
    if (len != DEN_PREFS_GAME_SOLITAIRE_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_SOLITAIRE, out, len);
}

den_err den_prefs_save_solitaire(den_prefs *prefs, const uint8_t *data,
                                 uint32_t len)
{
    if (len != DEN_PREFS_GAME_SOLITAIRE_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_SOLITAIRE, data, len);
}

den_err den_prefs_load_minesweeper(den_prefs *prefs, uint8_t *out,
                                   uint32_t len)
{
    if (len != DEN_PREFS_GAME_MINESWEEPER_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_MINESWEEPER, out, len);
}

den_err den_prefs_save_minesweeper(den_prefs *prefs, const uint8_t *data,
                                   uint32_t len)
{
    if (len != DEN_PREFS_GAME_MINESWEEPER_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_MINESWEEPER, data, len);
}

den_err den_prefs_load_othello(den_prefs *prefs, uint8_t *out, uint32_t len)
{
    if (len != DEN_PREFS_GAME_OTHELLO_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_OTHELLO, out, len);
}

den_err den_prefs_save_othello(den_prefs *prefs, const uint8_t *data,
                               uint32_t len)
{
    if (len != DEN_PREFS_GAME_OTHELLO_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_OTHELLO, data, len);
}

/* --- type 7: the four post-Othello game snapshots (keys 10..13) --------- */

den_err den_prefs_load_snake(den_prefs *prefs, uint8_t *out, uint32_t len)
{
    if (len != DEN_PREFS_GAME_SNAKE_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_SNAKE, out, len);
}

den_err den_prefs_save_snake(den_prefs *prefs, const uint8_t *data,
                             uint32_t len)
{
    if (len != DEN_PREFS_GAME_SNAKE_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_SNAKE, data, len);
}

den_err den_prefs_load_connect4(den_prefs *prefs, uint8_t *out, uint32_t len)
{
    if (len != DEN_PREFS_GAME_CONNECT4_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_CONNECT4, out, len);
}

den_err den_prefs_save_connect4(den_prefs *prefs, const uint8_t *data,
                                uint32_t len)
{
    if (len != DEN_PREFS_GAME_CONNECT4_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_CONNECT4, data, len);
}

den_err den_prefs_load_tetris(den_prefs *prefs, uint8_t *out, uint32_t len)
{
    if (len != DEN_PREFS_GAME_TETRIS_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_TETRIS, out, len);
}

den_err den_prefs_save_tetris(den_prefs *prefs, const uint8_t *data,
                              uint32_t len)
{
    if (len != DEN_PREFS_GAME_TETRIS_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_TETRIS, data, len);
}

den_err den_prefs_load_memory(den_prefs *prefs, uint8_t *out, uint32_t len)
{
    if (len != DEN_PREFS_GAME_MEMORY_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_load_game_blob(prefs, DEN_PREFS_KEY_MEMORY, out, len);
}

den_err den_prefs_save_memory(den_prefs *prefs, const uint8_t *data,
                              uint32_t len)
{
    if (len != DEN_PREFS_GAME_MEMORY_BYTES)
    {
        return DEN_ERR_ARGUMENT;
    }
    return prefs_save_game_blob(prefs, DEN_PREFS_KEY_MEMORY, data, len);
}
