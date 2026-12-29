/* den_prefs.h — the settings the device keeps across a power cut, in §9.5's
 * state partition.
 *
 * The state partition is an append-only log (shared/services/state/den_state_log.h)
 * and this module is the firmware's one reader and writer of it. It exists so a
 * setting is not a second copy of the format: the log owns the frames, the CRC
 * and the banks; this file owns the record's meaning — a type, a key and a
 * payload — and nothing else.
 *
 * Settings, one record each, and the records that are not settings:
 *
 *   type 1 (setting)        key 1 accent          one byte, den_ui_accent
 *                           key 2 backlight       one byte, option index 0..4
 *                           key 3 shuffle         one byte, 0 or 1
 *                           key 4 repeat          one byte, den_ui_np_repeat
 *                           key 5 volume_limit    one byte, level 0..5
 *                           key 6 eq_preset       one byte, 0..6
 *                           key 7 volume          one byte, the knob 0..255
 *                           key 8 album_view      one byte, 0 or 1
 *                           key 9 show_format     one byte, 0 or 1
 *                           key 10 replaygain     one byte, mode
 *                           key 11 eq_custom      6 bytes, active + 5 bands
 *                           key 12 settings_ts   8 bytes, companion timestamp
 *                           key 13 brightness     one byte, index 0..3
 *                           key 14 sleep_timer    one byte, minutes 0 or 10..120 in tens
 *                           key 15 battery_icon   one byte, 0 or 1
 *                           key 16 sleep_album    one byte, end-of-album flag
 *   type 2 (resume)         key: the low 32 bits of the track's content_hash,
 *                           payload 12 bytes: the hash's high 32 bits, then the
 *                           elapsed position in milliseconds, little-endian
 *   type 5 (scrobble)       key: (sequence - 1) mod 32, payload 24 bytes:
 *                           content hash, played ms, duration ms, sequence,
 *                           flags, all little-endian. A 32-slot ring keeps the
 *                           scrobble live set bounded, so compaction's index of
 *                           1024 slots has room for the settings beside it.
 *   type 7 (game)           key 1 = 2048 (32 bytes), key 2 = sudoku (84 bytes);
 *                           fixed little-endian snapshots of the two games.
 *   type 8 (memory pin)     64 ring slots, one 20-byte record per slot.
 *   type 9 (room)           keys 0..2 are room snapshots, and key 3 is the
 *                           active room. Each snapshot stores a versioned
 *                           16-byte header followed by little-endian hashes.
 *
 * The resume record carries the whole 64-bit hash in its payload because the
 * log's key is 32 bits (§9.5's frame, and the companion reads the same frame).
 * Matching the key alone would let two tracks whose hashes share a low word
 * resume each other, so the loader compares the high word from the payload too:
 * a 12-byte record is a 64-bit identity, not a 32-bit one with a position
 * attached.
 *
 * A reader keeps the last record for the key, which is the log's own live-set
 * rule; this module does not need an index to read a handful of settings.
 *
 * A store is optional. main.c opens §9.5's partition when the MBR names one and
 * binds this module; a device whose partition is absent keeps its settings for
 * the session, which is a deliberate absence and not a silent fallback (§9.4:
 * never format on device).
 */
#ifndef DEN_PREFS_H_INCLUDED
#define DEN_PREFS_H_INCLUDED

#include <stdint.h>

#include "den_disk.h"
#include "den_err.h"
#include "den_state_log.h"

/* The record vocabulary. A type is a namespace, a key is a setting inside it,
 * so a later setting is a new key and never a new format. */
#define DEN_PREFS_TYPE_SETTING 1u
#define DEN_PREFS_TYPE_RESUME 2u
#define DEN_PREFS_TYPE_QUEUE 3u
#define DEN_PREFS_TYPE_FAILURE 4u
#define DEN_PREFS_TYPE_SCROBBLE 5u
/* The queue's continuation chunks (see DEN_PREFS_QUEUE_MAX_TRACKS): one record
 * per chunk after the manifest, keyed by chunk index (0-based). */
#define DEN_PREFS_TYPE_QUEUE_CHUNK 6u
#define DEN_PREFS_TYPE_GAME 7u
#define DEN_PREFS_TYPE_PIN 8u
#define DEN_PREFS_TYPE_ROOM 9u
#define DEN_PREFS_TYPE_OTG 10u

#define DEN_PREFS_PIN_BYTES 20u
#define DEN_PREFS_PIN_RING_SLOTS 64u
#define DEN_PREFS_PIN_FLAG_SPOKEN 1u
#define DEN_PREFS_ROOM_COUNT 3u
#define DEN_PREFS_ROOM_MAX_TRACKS 120u
#define DEN_PREFS_DEFAULT_VOLUME 160u

#define DEN_PREFS_KEY_ACCENT 1u
#define DEN_PREFS_KEY_BACKLIGHT 2u
#define DEN_PREFS_KEY_SHUFFLE 3u
#define DEN_PREFS_KEY_REPEAT 4u
#define DEN_PREFS_KEY_VOLUME_LIMIT 5u
#define DEN_PREFS_KEY_EQ_PRESET 6u
#define DEN_PREFS_KEY_VOLUME 7u
#define DEN_PREFS_KEY_ALBUM_VIEW 8u
#define DEN_PREFS_KEY_SHOW_FORMAT 9u
#define DEN_PREFS_KEY_REPLAYGAIN 10u
#define DEN_PREFS_KEY_EQ_CUSTOM 11u
#define DEN_PREFS_KEY_SETTINGS_TS 12u
#define DEN_PREFS_KEY_BRIGHTNESS 13u
#define DEN_PREFS_KEY_SLEEP_TIMER 14u
#define DEN_PREFS_KEY_BATTERY_ICON 15u
#define DEN_PREFS_KEY_SLEEP_ALBUM 16u
#define DEN_PREFS_KEY_GAME_OPTIONS 17u
#define DEN_PREFS_KEY_PLAYER 18u
#define DEN_PREFS_KEY_PLAYBACK_SPEED 19u

#define DEN_PREFS_VOLUME_LIMIT_LEVELS 6u
#define DEN_PREFS_PLAYBACK_SPEED_LEVELS 5u

#define DEN_PREFS_KEY_QUEUE_STATE 1u
#define DEN_PREFS_KEY_FAILURE_LAST 1u
#define DEN_PREFS_KEY_GAME_2048 1u
#define DEN_PREFS_KEY_GAME_SUDOKU 2u
#define DEN_PREFS_KEY_CHESS 3u
#define DEN_PREFS_KEY_NEEDLE 4u
#define DEN_PREFS_KEY_TIMELINE 5u
#define DEN_PREFS_KEY_ROUNDS 6u
#define DEN_PREFS_KEY_SOLITAIRE 7u
#define DEN_PREFS_KEY_MINESWEEPER 8u
#define DEN_PREFS_KEY_OTHELLO 9u
#define DEN_PREFS_KEY_SNAKE 10u
#define DEN_PREFS_KEY_CONNECT4 11u
#define DEN_PREFS_KEY_TETRIS 12u
#define DEN_PREFS_KEY_MEMORY 13u

/* The saved queue holds up to 1024 tracks. One state-log record holds a
 * 1024-byte payload, so at most 120 hashes (8 header bytes + 120 x 8 = 968)
 * ride in the single legacy record. The original chunked format has an
 * 8-byte manifest followed by 8-byte chunk headers; it remains readable.
 *
 * A queue of at most 120 tracks keeps the exact legacy single-record format.
 * New chunked saves instead carry a 32-bit generation in 16-byte headers:
 *
 *   manifest   type DEN_PREFS_TYPE_QUEUE, key 16 + generation parity,
 *              count, cursor, elapsed, generation, version 1, reserved zero;
 *              written last as the commit record.
 *   chunks     type DEN_PREFS_TYPE_QUEUE_CHUNK,
 *              key 16 + parity * 16 + chunk index, with the same generation
 *              and version in a 16-byte header, written before the manifest.
 *
 * Two generation parities have distinct keys, so an interrupted save can
 * overwrite only the older slot; the previous complete generation remains
 * readable and a retry reuses the uncommitted generation. Legacy records
 * form an epoch boundary for the generationed format. The live set stays
 * bounded at two manifests and eighteen chunk keys, beside the settings. */
#define DEN_PREFS_QUEUE_MAX_TRACKS 1024u
#define DEN_PREFS_QUEUE_CHUNK_TRACKS 120u
#define DEN_PREFS_QUEUE_CHUNKS_MAX 9u
#define DEN_PREFS_QUEUE_HEADER_BYTES 8u
#define DEN_PREFS_QUEUE_CHUNK_HEADER_BYTES 8u
#define DEN_PREFS_QUEUE_V2_HEADER_BYTES 16u
#define DEN_PREFS_QUEUE_V2_VERSION 1u
#define DEN_PREFS_QUEUE_V2_KEY_BASE 16u
#define DEN_PREFS_QUEUE_V2_KEY_STRIDE 16u
#define DEN_PREFS_EQ_CUSTOM_BYTES 6u
#define DEN_PREFS_FAILURE_BYTES 16u
#define DEN_PREFS_GAME2048_LEGACY_BYTES 32u
#define DEN_PREFS_GAME2048_BYTES 36u
#define DEN_PREFS_GAME_SUDOKU_CELLS 81u
#define DEN_PREFS_GAME_SUDOKU_BYTES 84u
#define DEN_PREFS_GAME_SOLITAIRE_BYTES 220u
#define DEN_PREFS_GAME_MINESWEEPER_BYTES 111u
#define DEN_PREFS_GAME_OTHELLO_BYTES 76u
#define DEN_PREFS_GAME_SNAKE_BYTES 320u
#define DEN_PREFS_GAME_CONNECT4_BYTES 59u
#define DEN_PREFS_GAME_TETRIS_BYTES 233u
#define DEN_PREFS_GAME_MEMORY_BYTES 36u

/* §9.5's scrobble record: the companion's 0xDF copy reads exactly these bytes.
 * The ring is 32 slots because the log is append-only and compaction's live set
 * is one record per (type, key): a fixed 32-record window is what keeps the
 * scrobbles from crowding the settings out of DEN_PREFS_INDEX_SLOTS. */
#define DEN_PREFS_SCROBBLE_BYTES 24u
#define DEN_PREFS_SCROBBLE_RING_SLOTS 32u
#define DEN_PREFS_SCROBBLE_FLAG_SPOKEN 0x00000001u

#define DEN_PREFS_FAIL_SRC_BOOTLOADER 1u
#define DEN_PREFS_FAIL_SRC_FIRMWARE 2u

#define DEN_PREFS_SETTINGS_BIN_BYTES 64u
#define DEN_PREFS_SETTINGS_BIN_MAGIC 0x54534E44u /* "DNST" LE */
#define DEN_PREFS_SETTINGS_BIN_VERSION 1u
#define DEN_PREFS_SETTINGS_BIN_SPEED_OFFSET 36u
#define DEN_PREFS_SETTINGS_FLAG_EQ_CUSTOM 0x0001u

/* The resume payload: the hash's high word and the position, so the identity is
 * 64 bits even though the frame's key is 32. */
#define DEN_PREFS_RESUME_BYTES 12u

typedef struct den_prefs_eq_custom
{
    uint8_t active;
    int8_t bands[5];
} den_prefs_eq_custom;

typedef struct den_prefs_queue_record
{
    uint16_t count;
    uint16_t cursor;
    uint32_t elapsed_ms;
    uint64_t hashes[DEN_PREFS_QUEUE_MAX_TRACKS];
} den_prefs_queue_record;

typedef struct den_prefs_failure_record
{
    uint16_t source;
    uint16_t code;
    uint32_t detail;
    uint64_t context;
} den_prefs_failure_record;

typedef struct den_prefs_scrobble_record
{
    uint64_t content_hash;
    uint32_t played_ms;
    uint32_t duration_ms;
    uint32_t sequence;
    uint32_t flags;
} den_prefs_scrobble_record;

typedef struct den_prefs_pin_record
{
    uint64_t content_hash;
    uint32_t position_ms;
    uint32_t sequence;
    uint32_t flags;
} den_prefs_pin_record;

typedef struct den_prefs_room_record
{
    uint16_t count;
    uint16_t cursor;
    uint32_t elapsed_ms;
    uint8_t volume;
    uint8_t eq_preset;
    uint8_t shuffle;
    uint8_t repeat;
    uint8_t brightness;
    uint64_t hashes[DEN_PREFS_ROOM_MAX_TRACKS];
} den_prefs_room_record;

/* The two game snapshots. The record layout is fixed and little-endian; the
 * UI modules validate the fields on restore, while the store only keeps the
 * bytes. 2048: tiles[16], score, best, aim, over, won, keep_going, rng_state, opening_seed.
 * Sudoku: entries[81], cursor, puzzle, solved (givens come from the puzzle). */
typedef struct den_prefs_game2048_record
{
    uint8_t tiles[16];
    uint32_t score;
    uint32_t best;
    uint8_t aim;
    uint8_t over;
    uint8_t won;
    uint8_t keep_going;
    uint32_t rng_state;
    uint32_t opening_seed;
} den_prefs_game2048_record;

typedef struct den_prefs_game_sudoku_record
{
    uint8_t entries[DEN_PREFS_GAME_SUDOKU_CELLS];
    uint8_t cursor;
    uint8_t puzzle;
    uint8_t solved;
} den_prefs_game_sudoku_record;

typedef struct den_prefs_settings_bin
{
    uint8_t accent;
    uint8_t backlight_index;
    uint8_t shuffle;
    uint8_t repeat;
    uint8_t volume_limit;
    uint8_t eq_preset;
    uint8_t volume_255;
    uint8_t album_view_list;
    uint8_t player_layout;
    uint8_t progress_style;
    uint8_t show_format;
    uint8_t replaygain_mode;
    uint8_t eq_custom_active;
    int8_t eq_custom_db[5];
    uint8_t brightness_index;
    uint64_t updated_unix_s;
    /* settings.bin byte 32: the companion sleep timer in minutes, one of
     * 0 (off), 10 through 120 in tens. Byte 32 was reserved zero before the
     * setting existed, so an old binary decodes to off and the binary
     * version stays 1. */
    uint8_t sleep_timer_minutes;
    /* settings.bin byte 33: the header battery icon is always visible, 0 or
     * 1. Byte 33 was reserved zero before the setting existed, so an old
     * binary decodes to 0 and the binary version stays 1. */
    uint8_t battery_always_visible;
    uint8_t playback_speed; /* DNST byte 36, zero is 1.0x. */
} den_prefs_settings_bin;

/* One live record per slot: a setting, a resume record per spoken track, the
 * 32-slot scrobble ring, and the queue's manifest plus at most nine chunk
 * records. The slots are room for all of them and a compaction with slack; a
 * log whose live set is larger is refused by compaction rather than silently
 * truncated. The count is a power of two because den_state_log_compact
 * indexes with a mask. */
#define DEN_PREFS_INDEX_SLOTS 1024u

typedef struct den_prefs
{
    struct den_state_log log;
    /* The window the log writes through. The log copies the media struct, and
     * its context points at this disk, so the disk must outlive the log: it is
     * a member here and never a local in den_prefs_open. */
    struct den_disk_state state;
    union den_state_index_slot index[DEN_PREFS_INDEX_SLOTS];
    uint8_t scratch[DEN_STATE_MAX_PAYLOAD];
    uint8_t open;        /* the log opened on the medium */
    uint32_t writes;     /* appends that reached the log */
    uint32_t faults;     /* appends the medium refused */
    uint32_t scrobble_next_seq; /* the next 1-based scrobble sequence */
    uint8_t scrobble_seq_loaded; /* next_seq recovered from the log */
    uint32_t pin_next_seq;
    uint8_t pin_seq_loaded;
} den_prefs;

/* Open the store on a state partition window. The window's base and length are
 * the caller's, as are the final music window's. Both must fit and occupy
 * disjoint ATA sectors (§9.4).
 *
 * A partition that was never formatted opens as DEN_STATE_CORRUPT and this call
 * reports DEN_ERR_STATE: formatting is the companion's act and never a surprise
 * write (§9.4, den_state_log.h's format contract). The caller may treat an
 * unavailable store as "settings do not persist" and boot on.
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL), DEN_ERR_STATE (a window that does not fit,
 * or a log that did not open). */
den_err den_prefs_open(den_prefs *prefs, struct den_ata *ata,
                       const struct den_ata_ident *ident, den_offset_t base,
                       den_offset_t length, den_offset_t music_base,
                       den_offset_t music_length, void (*yield)(void *context),
                       void *yield_context);

/* Invalidate the handle before relinquishing ownership of the drive. */
void den_prefs_close(den_prefs *prefs);

/* The same, on a media the caller already has. This is the host suite's door
 * and the shape a future in-memory or card-backed partition would use. */
den_err den_prefs_open_media(den_prefs *prefs,
                             const struct den_state_media *media);

/* Read the last stored accent. DEN_OK and the value when a record exists;
 * DEN_ERR_STATE when the store is not open or nothing has been written yet
 * (the caller keeps its default, which is §5.6's terracotta). */
den_err den_prefs_load_accent(den_prefs *prefs, uint8_t *accent);

/* Append one accent record. Compaction is attempted once when the active bank
 * is full, because a setting is small and the log should not stop persisting
 * before the next boot; a medium that refuses is a fault the caller may count
 * and ignore. DEN_ERR_STATE when the store is not open. */
den_err den_prefs_save_accent(den_prefs *prefs, uint8_t accent);

/* §4.7 row 5's "Backlight timeout", as the option's row index 0..4 — 5 s,
 * 15 s, 30 s, 60 s, Always on. The index is what the UI row cycles, so storing
 * the index and not the millisecond value keeps the setting stable if the
 * table's numbers are ever corrected. DEN_ERR_STATE when nothing has been
 * stored (the caller keeps its default) or the store is not open. */
den_err den_prefs_load_backlight(den_prefs *prefs, uint8_t *index);
den_err den_prefs_save_backlight(den_prefs *prefs, uint8_t index);

/* Settings row 10 "Brightness", as option index 0..3 (25%, 50%, 75%, 100%). */
den_err den_prefs_load_brightness(den_prefs *prefs, uint8_t *index);
den_err den_prefs_save_brightness(den_prefs *prefs, uint8_t index);

/* The companion sleep timer, in minutes: 0 (off), 10 through 120 in tens — the
 * settings.bin byte-32 set. Loading a stored byte outside the set answers
 * DEN_ERR_ARGUMENT and leaves `*minutes` alone, and saving one is refused
 * the same way, mirroring the brightness byte's rule in
 * den_prefs_decode_settings_bin. */
den_err den_prefs_load_sleep_timer(den_prefs *prefs, uint8_t *minutes);
den_err den_prefs_save_sleep_timer(den_prefs *prefs, uint8_t minutes);

/* The root's End-of-album choice shares the unified timer with the minute
 * record above. It is a separate boolean because settings.bin byte 32 only
 * carries minutes, so the companion layout stays unchanged. Loading an absent
 * record is DEN_ERR_STATE; saving a value above 1 is DEN_ERR_ARGUMENT. */
den_err den_prefs_load_sleep_album(den_prefs *prefs, uint8_t *active);
den_err den_prefs_save_sleep_album(den_prefs *prefs, uint8_t active);

/* The header battery icon's always-visible choice, one byte: 0 draws the
 * icon only while plugged or charging, 1 draws it always. Saving a value
 * above 1 is DEN_ERR_ARGUMENT, mirroring the brightness byte's rule. */
den_err den_prefs_load_battery_icon(den_prefs *prefs, uint8_t *always_visible);
den_err den_prefs_save_battery_icon(den_prefs *prefs, uint8_t always_visible);

/* §4.7 row 4's "Smart shuffling", one byte: 1 is on. DEN_ERR_STATE when nothing
 * has been stored or the store is not open. */
den_err den_prefs_load_shuffle(den_prefs *prefs, uint8_t *enabled);
den_err den_prefs_save_shuffle(den_prefs *prefs, uint8_t enabled);

/* §4.4's repeat mode, as den_ui_np_repeat's value. The store does not know the
 * screen's enumeration; it keeps the byte and the caller refuses a fourth value
 * exactly as den_ui_router_set_repeat does. */
den_err den_prefs_load_repeat(den_prefs *prefs, uint8_t *repeat);
den_err den_prefs_save_repeat(den_prefs *prefs, uint8_t repeat);

/* §4.7 row 6's "Volume limit", one byte: 1 is on. */
den_err den_prefs_load_volume_limit(den_prefs *prefs, uint8_t *level);
den_err den_prefs_save_volume_limit(den_prefs *prefs, uint8_t level);
den_err den_prefs_load_playback_speed(den_prefs *prefs, uint8_t *speed);
den_err den_prefs_save_playback_speed(den_prefs *prefs, uint8_t speed);

/* §4.4's equalizer preset, 0..6 (0 is Off). */
den_err den_prefs_load_eq_preset(den_prefs *prefs, uint8_t *preset);
den_err den_prefs_save_eq_preset(den_prefs *prefs, uint8_t preset);

/* §4.4's volume knob, 0..255. */
den_err den_prefs_load_volume(den_prefs *prefs, uint8_t *volume);
den_err den_prefs_save_volume(den_prefs *prefs, uint8_t volume);

/* A spoken track's position, keyed by the record's 64-bit content hash. DEN_OK
 * and the last stored position; DEN_ERR_STATE when nothing has been stored for
 * this hash or the store is not open. */
den_err den_prefs_load_resume(den_prefs *prefs, uint64_t content_hash,
                              uint32_t *elapsed_ms);

/* Append one resume record. Same compaction rule and same refusals as the
 * settings. */
den_err den_prefs_save_resume(den_prefs *prefs, uint64_t content_hash,
                              uint32_t elapsed_ms);

/* Resolve up to `count` spoken resume hashes in one sequential walk of the
 * state log, writing elapsed_ms and out_found (0 or 1) per slot. */
den_err den_prefs_load_resumes(den_prefs *prefs, const uint64_t *hashes,
                               uint32_t count, uint32_t *elapsed_ms,
                               uint8_t *found);

den_err den_prefs_load_album_view(den_prefs *prefs, uint8_t *is_list);
den_err den_prefs_save_album_view(den_prefs *prefs, uint8_t is_list);

den_err den_prefs_load_player(den_prefs *prefs, uint8_t *value);
den_err den_prefs_save_player(den_prefs *prefs, uint8_t value);
den_err den_prefs_load_show_format(den_prefs *prefs, uint8_t *enabled);
den_err den_prefs_save_show_format(den_prefs *prefs, uint8_t enabled);

den_err den_prefs_load_replaygain(den_prefs *prefs, uint8_t *mode);
den_err den_prefs_save_replaygain(den_prefs *prefs, uint8_t mode);

den_err den_prefs_load_eq_custom(den_prefs *prefs, den_prefs_eq_custom *out);
den_err den_prefs_save_eq_custom(den_prefs *prefs,
                                 const den_prefs_eq_custom *eq);

den_err den_prefs_load_settings_ts(den_prefs *prefs, uint64_t *ts);
den_err den_prefs_save_settings_ts(den_prefs *prefs, uint64_t ts);

den_err den_prefs_load_queue(den_prefs *prefs, den_prefs_queue_record *out);
den_err den_prefs_save_queue(den_prefs *prefs,
                             const den_prefs_queue_record *q);

/* Type 8, key (sequence - 1) & 63. Payload is little-endian hash,
 * position, sequence and flags at offsets 0, 8, 12 and 16. */
den_err den_prefs_log_pin(den_prefs *prefs, uint64_t content_hash,
                         uint32_t position_ms, uint32_t flags);
den_err den_prefs_load_pins(den_prefs *prefs, den_prefs_pin_record *out,
                           uint32_t capacity, uint32_t *out_count);

/* Type 9 uses one atomic record per room and one key for the active room.
 * A room with no record loads with an empty queue and factory settings. */
den_err den_prefs_save_room(den_prefs *prefs, uint8_t room_id,
                            const den_prefs_room_record *room);
den_err den_prefs_load_room(den_prefs *prefs, uint8_t room_id,
                            den_prefs_room_record *room);
den_err den_prefs_save_active_room(den_prefs *prefs, uint8_t room_id);
den_err den_prefs_load_active_room(den_prefs *prefs, uint8_t *room_id);

den_err den_prefs_log_failure(den_prefs *prefs, uint16_t source, uint16_t code,
                              uint32_t detail, uint64_t context);
den_err den_prefs_load_last_failure(den_prefs *prefs,
                                    den_prefs_failure_record *out);

/* Append one scrobble. The sequence is recovered from the log on the first
 * append after open, so a reboot continues numbering rather than starting at
 * one again. The key is (sequence - 1) mod 32, which is the ring's slot, and the
 * payload is exactly DEN_PREFS_SCROBBLE_BYTES of little-endian fields.
 *
 * Errors: DEN_ERR_ARGUMENT (NULL, or a zero content hash — a scrobble names a
 * track), DEN_ERR_STATE (the store is not open, or the medium refused). */
den_err den_prefs_log_scrobble(den_prefs *prefs, uint64_t content_hash,
                               uint32_t played_ms, uint32_t duration_ms,
                               uint32_t flags);

/* Read the 32-slot scrobble ring, oldest sequence first. Only the latest record
 * for each ring key is live, which is the log's own live-set rule; `*out_count`
 * is what was written, and a smaller capacity keeps the oldest entries. Errors:
 * DEN_ERR_ARGUMENT (NULL prefs or count, or a NULL out with capacity > 0),
 * DEN_ERR_STATE (the store is not open). */
den_err den_prefs_load_scrobbles(den_prefs *prefs,
                                 den_prefs_scrobble_record *out,
                                 uint32_t capacity, uint32_t *out_count);

den_err den_prefs_decode_settings_bin(const uint8_t *bytes, size_t length,
                                      den_prefs_settings_bin *out);

/* The game snapshots, stored as one fixed-width record per game (type 7,
 * keys 1 and 2). Loading answers DEN_ERR_STATE when no record exists or the
 * store is not open; saving appends with the same compaction rule as a
 * setting. */
/* Device-local game options, independent of both saved boards. */
den_err den_prefs_load_game_data(den_prefs *prefs,uint32_t key,uint8_t *data,uint32_t len);
den_err den_prefs_save_game_data(den_prefs *prefs,uint32_t key,const uint8_t *data,uint32_t len);
den_err den_prefs_load_game_options(den_prefs *prefs, uint8_t *flags);
den_err den_prefs_save_game_options(den_prefs *prefs, uint8_t flags);

den_err den_prefs_load_game2048(den_prefs *prefs,
                                den_prefs_game2048_record *out);
den_err den_prefs_save_game2048(den_prefs *prefs,
                                const den_prefs_game2048_record *record);
den_err den_prefs_load_game_sudoku(den_prefs *prefs,
                                   den_prefs_game_sudoku_record *out);
den_err den_prefs_save_game_sudoku(den_prefs *prefs,
                                   const den_prefs_game_sudoku_record *record);

/* The three click-wheel game snapshots (type 7, keys 7..9), stored as raw
 * fixed-width little-endian blobs. The UI modules validate the fields on
 * restore; the store only keeps the bytes. Loading answers DEN_ERR_STATE
 * when no record exists or the store is not open. */
den_err den_prefs_load_solitaire(den_prefs *prefs, uint8_t *out,
                                 uint32_t len);
den_err den_prefs_save_solitaire(den_prefs *prefs, const uint8_t *data,
                                 uint32_t len);
den_err den_prefs_load_minesweeper(den_prefs *prefs, uint8_t *out,
                                   uint32_t len);
den_err den_prefs_save_minesweeper(den_prefs *prefs, const uint8_t *data,
                                   uint32_t len);
den_err den_prefs_load_othello(den_prefs *prefs, uint8_t *out, uint32_t len);
den_err den_prefs_save_othello(den_prefs *prefs, const uint8_t *data,
                               uint32_t len);

/* The four post-Othello click-wheel game snapshots (type 7, keys 10..13),
 * stored as raw fixed-width little-endian blobs. The UI modules validate the
 * fields on restore; the store only keeps the bytes. */
den_err den_prefs_load_snake(den_prefs *prefs, uint8_t *out, uint32_t len);
den_err den_prefs_save_snake(den_prefs *prefs, const uint8_t *data,
                             uint32_t len);
den_err den_prefs_load_connect4(den_prefs *prefs, uint8_t *out, uint32_t len);
den_err den_prefs_save_connect4(den_prefs *prefs, const uint8_t *data,
                                uint32_t len);
den_err den_prefs_load_tetris(den_prefs *prefs, uint8_t *out, uint32_t len);
den_err den_prefs_save_tetris(den_prefs *prefs, const uint8_t *data,
                              uint32_t len);
den_err den_prefs_load_memory(den_prefs *prefs, uint8_t *out, uint32_t len);
den_err den_prefs_save_memory(den_prefs *prefs, const uint8_t *data,
                              uint32_t len);

/* --- Internal cross-module helpers -------------------------------------
 * Shared by the den_prefs_*.c modules split from den_prefs.c. These are
 * not public API: outside callers use the functions above. They live here
 * rather than in a separate internal header because §13.14 pairs every
 * header with a .c of the same basename, and den_prefs.c is the core
 * module that defines them. */

/* Little-endian payload codecs. Every record format in this family is
 * little-endian on the wire regardless of the CPU's native order. */
uint16_t den_prefs_le16(const uint8_t *p);
uint32_t den_prefs_le32(const uint8_t *p);
uint64_t den_prefs_le64(const uint8_t *p);
void den_prefs_put16(uint8_t *p, uint16_t value);
void den_prefs_put32(uint8_t *p, uint32_t value);
void den_prefs_put64(uint8_t *p, uint64_t value);

/* One sequential pass over the active bank, streaming every valid record
 * to `visit`. DEN_ERR_STATE when the store is not open or the log refuses. */
den_err den_prefs_read_log(den_prefs *prefs, den_state_visit visit,
                           void *context);

/* One append, with the one compaction this module performs when the active
 * bank is full. Counts writes and faults on the handle. */
den_err den_prefs_append(den_prefs *prefs, uint16_t type, uint32_t key,
                         const void *payload, uint32_t length);

/* The single-byte setting primitives: load the last type-1 record for `key`
 * (DEN_ERR_STATE when absent) and append one. Every byte-valued public
 * setting is a one-line call into these. */
den_err den_prefs_load_byte(den_prefs *prefs, uint32_t key, uint8_t *value);
den_err den_prefs_save_byte(den_prefs *prefs, uint32_t key, uint8_t value);

/* The one place the sleep timer's offered set lives. Both the log record
 * and settings.bin byte 32 are judged against it (§3.1.2). */
uint8_t den_prefs_sleep_timer_valid(uint8_t minutes);

/* The queue's chunk arithmetic, by subtraction only: this image has no
 * divide (§1.2), and at most nine iterations separate the two spellings. */
uint16_t den_prefs_queue_chunks_needed(uint16_t total);
uint16_t den_prefs_queue_chunk_expected(uint16_t total, uint16_t index);

#endif /* DEN_PREFS_H_INCLUDED */
