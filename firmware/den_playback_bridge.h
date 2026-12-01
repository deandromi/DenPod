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
 *     buttons reach the model.
 *
 * What it deliberately does not do: it does not allocate (§12.10 — every
 * buffer is a member), it does not start a thread (§12.18), it does not read a
 * disk itself (the caller supplies a byte-range reader), and it does not drive
 * a DAC. The I2S codec's DMA is not wired in this image, so `den_gaps.c` still
 * names hardware output as the gap; the ring is filled and consumed here so the
 * composed path is real and testable, not because a speaker hears it.
 *
 * One bounded step per pass (§11.13, §12.12): a step feeds at most one unit,
 * pulls at most one unit, publishes one chunk, or consumes one chunk. It never
 * loops until the file ends, and it never waits on the drive beyond the caller's
 * own read callback.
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
#include "den_audio_ring.h"
#include "den_err.h"
#include "den_flac.h"
#include "den_index.h" /* the format byte's vocabulary, DEN_INDEX_FORMAT_* */
#include "den_mp3.h"
#include "den_model_playback.h"
#include "den_model_queue.h"
#include "den_model_track.h"
#include "den_wav.h"

/* The queue's arena. A run longer than this keeps the first rows; the queue's
 * capacity is the caller's choice and this is the program's. */
#define DEN_PLAYBACK_QUEUE_ROWS 128u

/* Four chunks of 1,024 stereo pairs: 16 KiB of ring, §12.9's fixed-chunk shape.
 * The chunk is the unit §12.12 yields at. */
#define DEN_PLAYBACK_RING_CHUNKS 4u
#define DEN_PLAYBACK_CHUNK_PAIRS 1024u

/* The feed window. The largest atomic unit the accepted streams declare is a
 * FLAC frame under 37 KiB (den_flac.h), so 64 KiB leaves room for a frame plus
 * the padding a bit reader may look past. */
#define DEN_PLAYBACK_WINDOW_BYTES 65536u

/* The shapes a screen reads; one per field so a title cannot be overwritten by
 * the artist that follows it. */
#define DEN_PLAYBACK_TEXT_BYTES 64u
#define DEN_PLAYBACK_TIME_BYTES 12u

typedef int (*den_playback_read_fn)(void *context, uint64_t offset,
                                    void *buffer, size_t length);

struct den_library_bridge;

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
    uint8_t chunk_done[DEN_PLAYBACK_RING_CHUNKS];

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

    char now_title[DEN_PLAYBACK_TEXT_BYTES];
    char now_artist[DEN_PLAYBACK_TEXT_BYTES];
    char now_album[DEN_PLAYBACK_TEXT_BYTES];
    char now_duration[DEN_PLAYBACK_TIME_BYTES];
    char now_elapsed[DEN_PLAYBACK_TIME_BYTES];
    char now_remaining[DEN_PLAYBACK_TIME_BYTES];
    char now_track_of[DEN_PLAYBACK_TIME_BYTES];
    char now_format[DEN_PLAYBACK_TEXT_BYTES];

    int8_t eq_levels[DEN_AUDIO_EQ_BANDS];
    uint8_t eq_ready;
    uint8_t started;  /* a decoder is initialised for `format` */
    uint8_t running;  /* the model is playing, not paused */
    uint8_t finished; /* the last unit has been fed */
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

/* §6.4's "play from here" in Album Info: the album's track run becomes the
 * queue and `track_index` becomes row 0. Does nothing without a library or for
 * an index past the loaded album (the caller's screen already refuses both). */
void den_playback_bridge_select(den_playback_bridge *bridge,
                                uint32_t track_index);

/* One pass: mirror the UI's play/pause bit and equaliser curve into the model,
 * advance one bounded decode step, and update Now Playing's live text. */
void den_playback_bridge_service(den_playback_bridge *bridge);

/* §6.4's Next: consume the playing row and play the new row 0. At the end the
 * clock stops and the queue empties as the model defines it. */
void den_playback_bridge_next(den_playback_bridge *bridge);

/* §6.4's Prev: the three-second rule is the model's elapsed, and because the
 * queue keeps no history this restarts the track that is playing rather than
 * inventing a row it does not have. */
void den_playback_bridge_prev(den_playback_bridge *bridge);

/* The position inside the current track, in milliseconds. */
uint32_t den_playback_bridge_elapsed(const den_playback_bridge *bridge);

#endif /* DEN_PLAYBACK_BRIDGE_H_INCLUDED */
