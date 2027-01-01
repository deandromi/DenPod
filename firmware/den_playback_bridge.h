/* den_playback_bridge.h — the queue, the clock, the decoders and the ring.
 *
 * §12.2's layers meet in one program file here, exactly as they do in
 * den_usb_bridge.c: the model owns what is playing and how far in (§4.4,
 * §4.5), the audio service owns the ring and the equaliser (§12.9, §11.11),
 * the formats tree owns the six decoders (§11.3), and this file owns the
 * composition and the mix of decisions none of them may make alone:
 *
 *   - which format byte selects which decoder,
 *   - how a file becomes a feed window and a feed window becomes ring chunks,
 *   - when the UI's play/pause bit, its equaliser curve and its Next/Prev
 *     buttons reach the model,
 *   - which end of the ring reaches the CS42L55, and when the master mute is
 *     the pause (§11.2, §11.10).
 *
 * What it deliberately does not do: it does not allocate (§12.10 — every
 * buffer is a member), it does not start a thread (§12.18), it does not read a
 * disk itself (the caller supplies a byte-range reader), and it does not touch
 * a codec register except through den_codec.h. The DAC and the I2S are
 * borrowed by den_playback_bridge_bind_audio; a host suite binds neither and
 * the ring is then consumed by the step, which is the shape this module had
 * before the hardware landed.
 *
 * One bounded step per pass (§11.13, §12.12): a step feeds at most one unit,
 * pulls at most one unit, publishes one chunk, or hands one chunk to the DMA.
 * It never loops until the file ends, and it never waits on the drive beyond
 * the caller's own read callback.
 *
 * No floating point and no divide helper: the two ratios this file needs (a
 * chunk's duration in milliseconds and a progress byte) are computed by a
 * shift/subtract divide written here, because both divisors are runtime values
 * and `/` would become `__aeabi_uidiv` in a `-nostdlib` image.
 */
#ifndef DEN_PLAYBACK_BRIDGE_H_INCLUDED
#define DEN_PLAYBACK_BRIDGE_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_aac.h"
#include "den_aiff.h"
#include "den_alac.h"
#include "den_app.h"
#include "den_audio_eq.h"
#include "den_audio_rg.h"
#include "den_audio_ring.h"
#include "den_audio_speed.h"
#include "den_codec.h"
#include "den_err.h"
#include "den_flac.h"
#include "den_i2s.h"
#include "den_index.h" /* the format byte's vocabulary, DEN_INDEX_FORMAT_* */
#include "den_mp3.h"
#include "den_model_playback.h"
#include "den_model_queue.h"
#include "den_model_track.h"
#include "den_prefs.h"
#include "den_time.h"
#include "den_wav.h"

/* The queue's arena. A run longer than this keeps the first rows; the queue's
 * capacity is the caller's choice and this is the program's. 8,192 rows is
 * `uint32_t` throughout (the widened den_model_queue), so selecting track
 * #500 of a long album never clamps to a byte-sized row. */
#define DEN_PLAYBACK_QUEUE_ROWS 8192u

/* The Now Playing queue view shows a 32-row window of that arena, never the
 * whole run: ui_queue_* below hold only the visible window around
 * `queue_first`, published with `queue_base`/`queue_window`. */
#define DEN_PLAYBACK_UI_QUEUE_WINDOW 32u

/* 864 frames at 0.85x always fit one 1,024-frame ring chunk. */
#define DEN_PLAYBACK_SPEED_INPUT_FRAMES 864u
/* A Q15 envelope with a minimum step of 21 reaches zero within 1,562 frames. */
#define DEN_PLAYBACK_FADE_FRAMES 1562u

/* Decoded PCM ring: 256 chunks of 1,024 stereo pairs = 1 MiB (5.94 s at
 * 44.1 kHz), §12.9's fixed-chunk shape. The chunk is the unit §12.12 yields
 * at; 256 is a power of two so indexing is a mask, never a divide. */
#define DEN_PLAYBACK_RING_CHUNKS 256u
#define DEN_PLAYBACK_RING_MASK (DEN_PLAYBACK_RING_CHUNKS - 1u)
#define DEN_PLAYBACK_CHUNK_PAIRS 1024u

/* Compressed prefetch ring: 32 MiB of the 64 MiB DRAM holds the next
 * tracks' compressed bytes, so a whole burst (to the 28 MiB high watermark,
 * past several tracks) plays from RAM while the HDD sleeps. Power of two:
 * every index is `& DEN_PLAYBACK_PREFETCH_MASK`, no divide or modulo. The
 * guard lets a host build shrink it, but the default is the device size and
 * host instances are `static` (33.5 MiB never fits a stack frame). */
#ifndef DEN_PLAYBACK_PREFETCH_BYTES
#define DEN_PLAYBACK_PREFETCH_BYTES (1u << 25)
#endif
#define DEN_PLAYBACK_PREFETCH_MASK (DEN_PLAYBACK_PREFETCH_BYTES - 1u)
#define DEN_PLAYBACK_PREFETCH_LOW (DEN_PLAYBACK_PREFETCH_BYTES >> 3)
#define DEN_PLAYBACK_PREFETCH_HIGH \
    (DEN_PLAYBACK_PREFETCH_BYTES - DEN_PLAYBACK_PREFETCH_LOW)
#define DEN_PLAYBACK_PREFETCH_CHUNK 65536u
#define DEN_PLAYBACK_PREFETCH_SEGMENTS 16u

/* The feed window. The largest atomic unit the accepted streams declare is a
 * FLAC frame under 37 KiB (den_flac.h), so 64 KiB leaves room for a frame plus
 * the padding a bit reader may look past. */
#define DEN_PLAYBACK_WINDOW_BYTES 65536u

/* The shapes a screen reads; one per field so a title cannot be overwritten by
 * the artist that follows it. */
#define DEN_PLAYBACK_TEXT_BYTES 64u
#define DEN_PLAYBACK_TIME_BYTES 12u
#define DEN_PLAYBACK_HISTORY_MAX 32u

/* Scratch for the bounded ReplayGain tag scan past the first window. */
#define DEN_PLAYBACK_RG_SCRATCH_BYTES 512u

typedef int (*den_playback_read_fn)(void *context, uint64_t offset,
                                    void *buffer, size_t length);

typedef uint32_t (*den_playback_i2s_write_fn)(den_i2s *i2s,
                                              const int16_t *stereo_frames,
                                              uint32_t frame_pairs);

typedef int (*den_playback_track_source_fn)(void *context,
                                            den_model_track track,
                                            den_playback_read_fn *out_read,
                                            void **out_ctx,
                                            uint64_t *out_length);

struct den_library_bridge;

/* One track's run inside the prefetch ring. Segments are queued in play
 * order: segment 0 is the track the decoder is feeding from, the tail is
 * the last track whose bytes are still being burst in. `ring_start` +
 * `ring_bytes` locate the segment's bytes in the circular ring (wrapping
 * at DEN_PLAYBACK_PREFETCH_MASK); `read_cursor` counts segment bytes
 * already handed to the decoder window, `file_filled` counts disk bytes
 * already read into the ring. `base_offset` is the file offset at
 * `ring_start` (non-zero only for a segment seeded by a seek, whose ring
 * bytes begin mid-file). */
typedef struct den_playback_prefetch_segment
{
    uint8_t valid;
    uint8_t eof;
    uint8_t format;
    uint8_t reserved;
    den_model_track track;
    uint64_t file_len;
    uint64_t file_filled;
    uint32_t ring_start;
    uint32_t ring_bytes;
    uint32_t read_cursor;
    uint64_t base_offset;
    den_playback_read_fn read;
    void *read_context;
} den_playback_prefetch_segment;

typedef struct den_playback_room_controls
{
    uint8_t volume;
    uint8_t eq_preset;
    uint8_t shuffle;
    uint8_t repeat;
    uint8_t brightness;
} den_playback_room_controls;

typedef struct den_playback_bridge
{
    den_app *app;                    /* for the UI's live metadata, borrowed */
    struct den_library_bridge *library; /* for the next track's file, borrowed */

    den_model_queue queue;
    den_model_playback playback;
    den_audio_ring ring;
    den_audio_eq eq;

    den_model_track slots[DEN_PLAYBACK_QUEUE_ROWS];
    int16_t chunks[DEN_PLAYBACK_RING_CHUNKS][DEN_PLAYBACK_CHUNK_PAIRS * 2u];
    uint32_t chunk_pairs[DEN_PLAYBACK_RING_CHUNKS];

    /* One union because only one decoder is active at a time, and each of the
     * six owns its whole arena (den_flac.h, den_alac.h, ...). */
    union
    {
        den_flac flac;
        den_alac alac;
        den_wav wav;
        den_aiff aiff;
        den_mp3 mp3;
        den_aac aac;
    } decoder;

    uint8_t window[DEN_PLAYBACK_WINDOW_BYTES] __attribute__((aligned(4)));

    den_playback_read_fn read;
    void *read_context;
    uint64_t file_length;
    uint64_t file_offset;
    uint32_t window_len;
    uint32_t window_pos;

    uint32_t sample_rate;
    uint32_t format;
    uint32_t playing_number; /* one-based row for "n of m" */
    uint32_t duration_ms;    /* the current track's length, from the library */
    den_model_track current;
    /* Needle Drop borrows the decoder while keeping the queue intact. */
    den_model_track saved_track;
    uint32_t saved_ms, saved_listened;
    uint8_t preview, saved_started, saved_running, saved_logged;
    uint64_t current_hash;   /* §9.10's content hash, for a cover and a resume */

    /* The DAC and the wire (§11.2, §11.10). Both are borrowed and may be NULL:
     * a host suite drives the composed path to the ring and stops there. */
    den_codec *codec;
    den_i2s *i2s;
    /* NULL selects den_i2s_write. A host suite can supply a bounded partial-
     * write fake without replacing the HAL or manufacturing batch state. */
    den_playback_i2s_write_fn i2s_write_fn;
    uint8_t (*i2s_active_fn)(const den_i2s *i2s); /* optional host DMA model */
    uint32_t i2s_inflight; /* submitted pairs still owned by DMA */
    den_pmu *pmu; /* borrowed by bind_pmu; the codec's lazy power-off door */

    /* Lazy codec power-off: 5 s after playback stops being `running` the
     * codec is powered down (den_codec_power_off) and brought back muted
     * by the next pb_audio_begin. `pause_since_ms` is stamped from
     * den_time_now() at the transition; `pause_since_valid` distinguishes
     * "never paused" from a stamp of zero. */
    uint8_t codec_powered_down;
    uint8_t pause_since_valid;
    uint32_t pause_since_ms;
    uint32_t last_clock_ms;
    uint32_t last_clock_sec;
    uint8_t last_clock_valid;

    /* The 32 MiB compressed prefetch ring and its segment queue. Static
     * `.bss` on device (~33.5 MiB of 64 MiB DRAM with the PCM ring); a host
     * instance is likewise file-static, never a stack local. */
    uint8_t prefetch_ring[DEN_PLAYBACK_PREFETCH_BYTES]
        __attribute__((aligned(4)));
    den_playback_prefetch_segment
        prefetch_segments[DEN_PLAYBACK_PREFETCH_SEGMENTS];
    uint32_t prefetch_segment_count;
    uint32_t prefetch_buffered_bytes; /* ring bytes not yet handed to a window */
    uint32_t prefetch_write_pos;
    uint8_t prefetch_filling;  /* a burst is reading from storage */
    uint8_t prefetch_no_next;  /* tail is EOF and no next segment could open */
    uint32_t prefetch_bursts;  /* bursts completed (high watermark or all EOF) */
    uint32_t prefetch_reads;   /* bounded disk reads performed for the ring */

    /* One assembled DMA batch: up to DEN_I2S_HALF_FRAMES (4,096 frames =
     * four 1,024-pair chunks) copied from consecutive ring chunks. Ring
     * chunks stay published until their whole original extent retires.
     * `i2s_batch_len` includes the in-flight prefix and unsent suffix.
     * `i2s_batch_accepted` counts retired pairs in the first ring chunk;
     * `i2s_batch_pairs` keeps the original chunk lengths. */
    int16_t i2s_batch[DEN_I2S_HALF_FRAMES * 2u];
    uint32_t i2s_batch_len;
    uint32_t i2s_batch_accepted;
    uint32_t i2s_batch_pairs[16];
    uint32_t i2s_batch_chunk_count;

    den_audio_speed speed;
    uint8_t speed_level;
    uint8_t chunk_speed_level[DEN_PLAYBACK_RING_CHUNKS];
    uint32_t speed_frame_fraction;
    int16_t speed_input[DEN_PLAYBACK_SPEED_INPUT_FRAMES * 2u];

    int16_t fade_pcm[DEN_PLAYBACK_FADE_FRAMES * 2u];
    int16_t last_sample[2];
    uint32_t fade_in_gain;
    uint32_t fade_out_step;
    uint32_t fade_out_sent;
    den_time_t fade_deadline;
    uint8_t last_sample_valid;
    uint8_t fade_out;
    uint8_t fade_resume_pending;
    uint8_t audio_start_pending;

    uint32_t i2s_out_pos;
    uint32_t i2s_chunk;
    uint8_t i2s_draining;

    /* §4.4's transient volume bar: two seconds after the last turn. */
    den_time_t vol_overlay_until_us;
    uint8_t vol_visible_seen;
    /* Debounced volume persistence: a wheel turn marks the knob dirty
     * (and writes the codec at once); the state-log append waits for
     * about a second of quiet, or a pause/stop/track change flush. */
    uint8_t volume_dirty;
    den_time_t volume_dirty_since_us;
    /* Fractional millisecond carry for chunk clocks: pairs * 1000 /
     * rate truncates per chunk, so the remainder counts toward the
     * next chunk instead of being lost. Reset on start, seek and
     * sample-rate change. */
    uint32_t ms_rem_acc;
    uint8_t audio_unmuted;   /* the codec's mute is released and I2S is running */
    uint8_t last_vol_255;    /* the knob last written to the codec */
    uint8_t last_vol_limit;  /* the ceiling last written */
    uint8_t eq_preset_seen;  /* §4.4's preset last applied to the curve */
    uint8_t current_spoken;  /* the track is a podcast or an audiobook */

    /* §9.5's scrobble record: the milliseconds of the current track that
     * reached the ring, and whether its one record has been appended. The
     * counter is what the person heard, not the model's clock, so a seek does
     * not count and a pause keeps the total. */
    uint32_t scrobble_played_ms;
    uint8_t scrobble_logged;

    char now_title[DEN_PLAYBACK_TEXT_BYTES];
    char now_artist[DEN_PLAYBACK_TEXT_BYTES];
    char now_album[DEN_PLAYBACK_TEXT_BYTES];
    char now_duration[DEN_PLAYBACK_TIME_BYTES];
    char now_elapsed[DEN_PLAYBACK_TIME_BYTES];
    char now_remaining[DEN_PLAYBACK_TIME_BYTES];
    char now_track_of[DEN_PLAYBACK_TIME_BYTES];
    char now_format[DEN_PLAYBACK_TEXT_BYTES];
    uint8_t now_bitrate; /* index units of 8 kbit/s */
    uint8_t quality_ready;

    den_playback_track_source_fn track_source;
    void *track_source_context;

    den_audio_rg track_rg;
    uint8_t rg_mode_seen;
    uint8_t rg_scanned;
    uint8_t rg_scratch[DEN_PLAYBACK_RG_SCRATCH_BYTES];

    den_model_track orig_slots[DEN_PLAYBACK_QUEUE_ROWS];
    uint32_t orig_count;
    uint8_t shuffle_seen;
    uint8_t rooms_enabled;
    uint8_t room_restore_failed;
    uint8_t queue_refresh_pending;
    /* The scroll position the materialised queue window was built at
     * (den_playback_queue_sync_ui writes both back clamped), so a service
     * pass can tell a wheel scroll from a parked selection cheaply. */
    uint32_t queue_synced_selected;
    uint32_t queue_synced_first;
    uint8_t room_saved_id;
    uint8_t room_save_pending;
    den_time_t room_save_since;
    den_playback_room_controls room_seen;
    den_prefs_room_record room_saved;
    den_model_track room_saved_refs[DEN_PREFS_ROOM_MAX_TRACKS];
    uint8_t published_spoken;
    uint32_t rng_state;

    den_model_track history[DEN_PLAYBACK_HISTORY_MAX];
    uint32_t history_numbers[DEN_PLAYBACK_HISTORY_MAX];
    uint32_t history_count;

    uint32_t current_artist_id;
    uint32_t current_album_id;
    uint32_t consecutive_bad_tracks;
    uint32_t pending_seek_ms;
    uint8_t decoded_pcm;
    uint8_t lyric_seek_waiting;
    uint8_t seek_waiting_for_frame; /* FLAC: publish the decoded landing sample */
    uint32_t gapless_tail_chunks; /* PCM ring chunks of the old track left */
    uint8_t gapless_pending;
    uint8_t lyric_user_scrolled;
    uint8_t eq_custom_seen;
    uint8_t album_sleep_expired;
    uint8_t queue_mixed_spoken;
    uint32_t lyric_last_active;

    den_ui_np_queue_item ui_queue_items[DEN_PLAYBACK_UI_QUEUE_WINDOW];
    char ui_queue_nums[DEN_PLAYBACK_UI_QUEUE_WINDOW][6];
    char ui_queue_titles[DEN_PLAYBACK_UI_QUEUE_WINDOW][DEN_PLAYBACK_TEXT_BYTES];
    char ui_queue_durs[DEN_PLAYBACK_UI_QUEUE_WINDOW][DEN_PLAYBACK_TIME_BYTES];
    char ui_queue_count_text[24];

    int8_t eq_levels[DEN_AUDIO_EQ_BANDS];
    uint8_t eq_ready;
    uint8_t started;  /* a decoder is initialised for `format` */
    uint8_t running;  /* the model is playing, not paused */
    uint8_t finished; /* 0: input open, 1: EOF awaiting feed, 2: decoder done */
    uint8_t ui_playing; /* the UI's last play/pause bit, mirrored */
    uint8_t have_levels;
    uint8_t refused;  /* the stream was refused; the UI shows stopped */
} den_playback_bridge;

/* Build the model, the ring and the equaliser. Does not open a file; a bridge
 * with no track is the stopped state. NULL is a no-op. */
void den_playback_bridge_init(den_playback_bridge *bridge, den_app *app);

/* Borrow the library the queue's tracks and files come from. NULL unbinds; the
 * bridge still decodes anything handed to den_playback_bridge_play(). */
void den_playback_bridge_bind_library(den_playback_bridge *bridge,
                                      struct den_library_bridge *library);

/* Borrow the DAC and the I2S transmitter. NULL unbinds either; both NULL leaves
 * the composed path ending at the ring, which is what the host suite drives and
 * what this image did before the codec landed. A bound pair is started, muted,
 * stopped and re-rated by the bridge: the codec's master mute is the pause
 * (§11.10), and the I2S is started only when a track begins. Changing either
 * output while a partial DMA batch is retained stops the current stream so its
 * accepted frames cannot be accounted again; the next explicit start is clean. */
void den_playback_bridge_bind_audio(den_playback_bridge *bridge,
                                    den_codec *codec, den_i2s *i2s);

/* Start one file. `format` is DEN_INDEX_FORMAT_*; `read` answers exact byte
 * ranges and is the only thing this module knows about storage. Refused for a
 * format with no decoder, a NULL reader, or a zero length. Stops whatever was
 * playing first, so a start is never two streams at once. */
den_err den_playback_bridge_play(den_playback_bridge *bridge, uint8_t format,
                                 den_playback_read_fn read, void *context,
                                 uint64_t length);

/* Stop and clear the current stream. The queue and the person's settings are
 * untouched; the clock is stopped. */
void den_playback_bridge_stop(den_playback_bridge *bridge);

/* Pause the saved stream and remove audio load without accessing storage. */
void den_playback_bridge_charge_hold(den_playback_bridge *bridge);

/* §6.4's "play from here" in Album Info: the album's track run becomes the
 * queue and `track_index` becomes row 0. Does nothing without a library or for
 * an index past the loaded album (the caller's screen already refuses both). */
den_err den_playback_bridge_select(den_playback_bridge *bridge,
                                uint32_t track_index);

den_err den_playback_bridge_start_premiere(den_playback_bridge *bridge);
den_err den_playback_bridge_play_perfect_duration(den_playback_bridge *bridge,
    uint16_t target_minutes, uint32_t *out_total_ms, uint32_t *out_count);
den_err den_playback_bridge_play_mood(den_playback_bridge *bridge,
                                     int8_t valence, int8_t arousal);
den_err den_playback_bridge_pin_current(den_playback_bridge *bridge);
den_err den_playback_bridge_otg_add(den_playback_bridge *bridge);
den_err den_playback_bridge_otg_play(den_playback_bridge *bridge);
den_err den_playback_bridge_otg_clear(den_playback_bridge *bridge);
den_err den_playback_bridge_switch_room(den_playback_bridge *bridge,
                                        uint8_t room_id);

/* The same from §4.3's three other drill-downs. The row that was chosen plays
 * and the rest of the screen's list is the queue; `spoken` also marks the run
 * for §6.8's resume record, so a podcast episode or a chapter remembers where
 * it stopped. The album form above keeps the queue behaviour it always had. */
den_err den_playback_bridge_select_playlist(den_playback_bridge *bridge,
                                         uint32_t track_index);
den_err den_playback_bridge_select_podcast(den_playback_bridge *bridge,
                                        uint32_t track_index);
den_err den_playback_bridge_select_audiobook(den_playback_bridge *bridge,
                                          uint32_t track_index);

/* One pass: mirror the UI's play/pause bit and equaliser curve into the model,
 * advance one bounded decode step, and update Now Playing's live text. */
void den_playback_bridge_service(den_playback_bridge *bridge);

/* §6.4's Next: consume the playing row and play the new row 0. At the end the
 * clock stops and the queue empties as the model defines it. */
int den_playback_bridge_next(den_playback_bridge *bridge);

/* §6.4's Prev: the three-second rule is the model's elapsed, and because the
 * queue keeps no history this restarts the track that is playing rather than
 * inventing a row it does not have. */
int den_playback_bridge_prev(den_playback_bridge *bridge);

/* The position inside the current track, in milliseconds. */
uint32_t den_playback_bridge_elapsed(const den_playback_bridge *bridge);

/* Optional host track-source resolver overriding den_library_bridge_track_source. */
void den_playback_bridge_set_track_source(den_playback_bridge *bridge,
                                          den_playback_track_source_fn fn,
                                          void *context);

/* Seek the active stream. FLAC returns DEN_ERR_BUSY until the first frame
 * at the new offset provides the landing sample. */
den_err den_playback_bridge_seek_ms(den_playback_bridge *bridge,
                                    uint32_t target_ms);

/* §6.4 accelerating Prev/Next scrub step and release. */
void den_playback_bridge_scrub_step(den_playback_bridge *bridge,
                                    int32_t direction,
                                    uint32_t hold_elapsed_ms);
void den_playback_bridge_scrub_end(den_playback_bridge *bridge);

/* §6.4 / §6.5 queue manipulation in Now Playing -> Queue view. */
int den_playback_bridge_queue_pick_up(den_playback_bridge *bridge);
int den_playback_bridge_queue_move_carry(den_playback_bridge *bridge,
                                         int32_t steps);
int den_playback_bridge_queue_drop(den_playback_bridge *bridge);
int den_playback_bridge_queue_cancel(den_playback_bridge *bridge);
int den_playback_bridge_queue_remove(den_playback_bridge *bridge);
int den_playback_bridge_queue_play_from(den_playback_bridge *bridge);
int den_playback_bridge_queue_play_or_append_track(den_playback_bridge *bridge,
                                                   den_model_track track,
                                                   uint8_t spoken);

/* §6.8 queue persistence via 0xDF state log. */
void den_playback_bridge_save_queue(den_playback_bridge *bridge);
/* Sample room controls each pass and persist after a quiet second. */
void den_playback_bridge_service_room(den_playback_bridge *bridge);
void den_playback_bridge_restore_queue(den_playback_bridge *bridge);

/* Notify that the user manually scrolled the Lyrics view with the wheel. */
void den_playback_bridge_note_lyric_scroll(den_playback_bridge *bridge);

/* Cancel manual lyric browsing and snap the Lyrics window back to live follow. */
void den_playback_bridge_reset_lyric_scroll(den_playback_bridge *bridge);

/* Seek playback to the timestamp of timed lyric line `lyric_index`, resume
 * live auto-scroll and start playback if paused. DEN_ERR_BUSY means the
 * request is queued behind header parsing or waiting for the landing frame. */
den_err den_playback_bridge_seek_lyric(den_playback_bridge *bridge,
                                       uint32_t lyric_index);

/* Queue the currently loaded Sonic DNA similar tracks starting at `start_index`
 * and begin playback. Returns 1 when a queue was started, 0 otherwise. */
int den_playback_bridge_play_similar(den_playback_bridge *bridge,
                                     uint8_t start_index);

/* Kept for source compatibility with settings imports. The device root owns
 * the one sleep timer now, so the bridge has no per-track countdown or fade
 * and this is a harmless no-op. */
void den_playback_bridge_set_sleep_timer_minutes(den_playback_bridge *bridge,
                                                 uint8_t minutes);

/* Contract D (Wave 4A power hooks). Borrow the PMU the codec's supply and
 * bus live on, so the lazy codec power-off can re-initialise it; NULL
 * unbinds (no lazy power-off then). */
void den_playback_bridge_bind_pmu(den_playback_bridge *bridge, den_pmu *pmu);

/* 1 while a stream is actually sounding toward the ring: started, running
 * and not refused. 0 for NULL. */
uint8_t den_playback_bridge_is_playing(const den_playback_bridge *bridge);

/* 1 when the HDD may sleep: nothing is started, or a burst has completed
 * (filling stopped at/above the low watermark), or every queued track is
 * buffered to EOF. Drops to 0 the moment a burst is filling or the
 * buffered bytes fall below DEN_PLAYBACK_PREFETCH_LOW. */
uint8_t den_playback_bridge_disk_can_sleep(const den_playback_bridge *bridge);

/* 1 while a prefetch burst is reading storage, or while playing with the
 * decoded PCM ring below half full (fast decode refill); else the CPU
 * governor may cruise. */
uint8_t den_playback_bridge_needs_cpu_boost(const den_playback_bridge *bridge);

/* DMA-only pump, signature-identical to den_disk_yield_fn: while playing,
 * hand already-decoded PCM (up to DEN_I2S_HALF_FRAMES) to the I2S without
 * touching storage, the app, or starting any disk read. Safe to call from
 * a storage wake yield during HDD spin-up. `context` is the bridge. */
void den_playback_bridge_service_dma_only(void *context);

#endif /* DEN_PLAYBACK_BRIDGE_H_INCLUDED */
