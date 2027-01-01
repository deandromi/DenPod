/* den_prefs_import.c — the type-7 game records and the settings.bin decoder,
 * split from den_prefs.c.
 *
 * The game snapshots are fixed-width little-endian records: the store keeps
 * the bytes and the UI modules validate the fields on restore. The settings.bin
 * decoder is the companion's 64-byte image; it refuses the whole blob before
 * the caller applies its first field, so a corrupt import cannot half-apply.
 */
#include "den_prefs_import.h"

#include <stddef.h>

#include "den_crc32c.h"

/* --- type 7: generic game data blobs (keys 3..6) ---------------------------- */

struct prefs_game_data_scan
{
    uint32_t key;
    uint8_t *data;
    uint32_t len;
    uint8_t found;
};

static den_state_status prefs_visit_game_data(void *context, uint16_t type,
                                              uint32_t key,
                                              const void *payload,
                                              uint32_t length)
{
    struct prefs_game_data_scan *scan =
        (struct prefs_game_data_scan *)context;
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

den_err den_prefs_load_game_data(den_prefs *prefs, uint32_t key, uint8_t *data,
                                 uint32_t len)
{
    struct prefs_game_data_scan scan;

    if ((prefs == NULL) || (data == NULL)
        || (key < DEN_PREFS_KEY_CHESS) || (key > DEN_PREFS_KEY_ROUNDS)
        || (len == 0u) || (len > DEN_STATE_MAX_PAYLOAD))
        return DEN_ERR_ARGUMENT;
    scan.key = key;
    scan.data = data;
    scan.len = len;
    scan.found = 0u;
    return (den_prefs_read_log(prefs, prefs_visit_game_data, &scan) == DEN_OK
            && scan.found != 0u)
               ? DEN_OK
               : DEN_ERR_STATE;
}

den_err den_prefs_save_game_data(den_prefs *prefs, uint32_t key,
                                 const uint8_t *data, uint32_t len)
{
    if ((prefs == NULL) || (data == NULL)
        || (key < DEN_PREFS_KEY_CHESS) || (key > DEN_PREFS_KEY_ROUNDS)
        || (len == 0u) || (len > DEN_STATE_MAX_PAYLOAD))
        return DEN_ERR_ARGUMENT;
    if (prefs->open == 0u)
        return DEN_ERR_STATE;
    return den_prefs_append(prefs, DEN_PREFS_TYPE_GAME, key, data, len);
}

/* --- type 7: the 2048 snapshot (key 1) --------------------------------------- */

struct prefs_game2048_scan
{
    uint8_t found;
    den_prefs_game2048_record record;
};

static den_state_status prefs_visit_game2048(void *context, uint16_t type,
                                             uint32_t key, const void *payload,
                                             uint32_t length)
{
    struct prefs_game2048_scan *scan =
        (struct prefs_game2048_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_GAME) && (key == DEN_PREFS_KEY_GAME_2048)
        && ((length == DEN_PREFS_GAME2048_LEGACY_BYTES)
            || (length == DEN_PREFS_GAME2048_BYTES)))
    {
        scan->found = 1u;
        for (i = 0u; i < 16u; ++i)
        {
            scan->record.tiles[i] = bytes[i];
        }
        scan->record.score = den_prefs_le32(&bytes[16]);
        scan->record.best = den_prefs_le32(&bytes[20]);
        scan->record.aim = bytes[24];
        scan->record.over = bytes[25];
        scan->record.won = bytes[26];
        scan->record.keep_going = bytes[27];
        scan->record.rng_state = den_prefs_le32(&bytes[28]);
        scan->record.opening_seed =
            (length == DEN_PREFS_GAME2048_BYTES)
                ? den_prefs_le32(&bytes[32])
                : 0u;
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_game2048(den_prefs *prefs,
                                den_prefs_game2048_record *out)
{
    struct prefs_game2048_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.found = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_game2048, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.record;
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
    den_prefs_put32(&payload[16], record->score);
    den_prefs_put32(&payload[20], record->best);
    payload[24] = record->aim;
    payload[25] = record->over;
    payload[26] = record->won;
    payload[27] = record->keep_going;
    den_prefs_put32(&payload[28], record->rng_state);
    den_prefs_put32(&payload[32], record->opening_seed);
    return den_prefs_append(prefs, DEN_PREFS_TYPE_GAME, DEN_PREFS_KEY_GAME_2048,
                            payload, (uint32_t)sizeof payload);
}

/* --- type 7: the sudoku snapshot (key 2) ------------------------------------- */

struct prefs_game_sudoku_scan
{
    uint8_t found;
    den_prefs_game_sudoku_record record;
};

static den_state_status prefs_visit_game_sudoku(void *context, uint16_t type,
                                                uint32_t key,
                                                const void *payload,
                                                uint32_t length)
{
    struct prefs_game_sudoku_scan *scan =
        (struct prefs_game_sudoku_scan *)context;
    const uint8_t *bytes = (const uint8_t *)payload;
    uint32_t i;

    if ((scan == NULL) || (payload == NULL))
    {
        return DEN_STATE_OK;
    }
    if ((type == DEN_PREFS_TYPE_GAME) && (key == DEN_PREFS_KEY_GAME_SUDOKU)
        && (length == DEN_PREFS_GAME_SUDOKU_BYTES))
    {
        scan->found = 1u;
        for (i = 0u; i < DEN_PREFS_GAME_SUDOKU_CELLS; ++i)
        {
            scan->record.entries[i] = bytes[i];
        }
        scan->record.cursor = bytes[81];
        scan->record.puzzle = bytes[82];
        scan->record.solved = bytes[83];
    }
    return DEN_STATE_OK;
}

den_err den_prefs_load_game_sudoku(den_prefs *prefs,
                                   den_prefs_game_sudoku_record *out)
{
    struct prefs_game_sudoku_scan scan;

    if ((prefs == NULL) || (out == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    scan.found = 0u;
    if (den_prefs_read_log(prefs, prefs_visit_game_sudoku, &scan) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }
    if (scan.found == 0u)
    {
        return DEN_ERR_STATE;
    }
    *out = scan.record;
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
    return den_prefs_append(prefs, DEN_PREFS_TYPE_GAME,
                            DEN_PREFS_KEY_GAME_SUDOKU, payload,
                            DEN_PREFS_GAME_SUDOKU_BYTES);
}

/* --- the companion's settings.bin decoder ------------------------------------- */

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
    if (den_prefs_le32(&bytes[0]) != DEN_PREFS_SETTINGS_BIN_MAGIC)
    {
        return DEN_ERR_STATE;
    }
    version = den_prefs_le16(&bytes[4]);
    if (version != DEN_PREFS_SETTINGS_BIN_VERSION)
    {
        return DEN_ERR_STATE;
    }
    stored_crc = den_prefs_le32(&bytes[60]);
    actual_crc = den_crc32c(0u, bytes, 60u);
    if (stored_crc != actual_crc)
    {
        return DEN_ERR_STATE;
    }

    /* Refuse the whole image before the caller applies its first field. These
     * are the companion's enum and Boolean domains, not values to clamp into
     * a different setting. Volume is the exception: every uint8_t is valid.
     * Byte 12 is the volume limit level: 0=Off, 1=80% (legacy On), 2=60%,
     * 3=70%, 4=85%, 5=90%; anything above 5 is refused. */
    if ((bytes[8] > 4u) || (bytes[9] > 4u) || (bytes[10] > 1u)
        || (bytes[11] > 2u) || (bytes[12] > 5u) || (bytes[13] > 6u)
        || (bytes[15] > 1u) || (bytes[16] > 1u) || (bytes[17] > 2u)
        || (bytes[23] > 4u) || (den_prefs_sleep_timer_valid(bytes[32]) == 0u)
        || (bytes[33] > 1u) || (bytes[34] > 1u) || (bytes[35] > 2u)
        || (bytes[DEN_PREFS_SETTINGS_BIN_SPEED_OFFSET]
            >= DEN_PREFS_PLAYBACK_SPEED_LEVELS))
    {
        return DEN_ERR_ARGUMENT;
    }

    flags = den_prefs_le16(&bytes[6]);
    decoded.accent = bytes[8];
    decoded.backlight_index = bytes[9];
    decoded.shuffle = bytes[10];
    decoded.repeat = bytes[11];
    decoded.volume_limit = bytes[12]; /* 0=Off, 1=80% (legacy On), 2..5=60/70/85/90%. */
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
    decoded.updated_unix_s = den_prefs_le64(&bytes[24]);
    /* Byte 32 was reserved zero before the sleep timer existed. Zero is both
     * that legacy value and Off; 15 and 45 retain their legacy mappings. */
    decoded.sleep_timer_minutes = bytes[32];
    decoded.battery_always_visible = bytes[33];
    decoded.player_layout = bytes[34];
    decoded.progress_style = bytes[35];
    decoded.playback_speed = bytes[DEN_PREFS_SETTINGS_BIN_SPEED_OFFSET];
    *out = decoded;
    return DEN_OK;
}
