/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_MODEL_PLAYBACK_H
#define DEN_MODEL_PLAYBACK_H
/*
 * den_model_playback.h — §4.4's now playing, as position state and not as a
 * screen.
 *
 * "What it holds: cover art, title, artist, album, track n of m, elapsed or
 * remaining time, the progress bar, shuffle and repeat state, and the format
 * and bitrate readout." Half of that list is metadata — cover, title, artist,
 * album, format, bitrate — and it belongs to the index the library module
 * will read (§9.9); this module holds the other half, the state of the
 * player itself:
 *
 *   - what is playing (a den_model_track, or DEN_MODEL_TRACK_NONE),
 *   - "track n of m": the ordinal is the position in the playing run, and the
 *     length is the run's size. Both are state, set by whoever starts a
 *     track; this module does not reach into any list to source them. The
 *     ordinal is 0-based and the screen draws ordinal + 1 of length.
 *   - the elapsed time in milliseconds, advanced by the caller's tick and
 *     saturated rather than wrapped (see advance),
 *   - the shuffle bit and the repeat value of §4.4's last clause.
 *
 * Elapsed is what §6.4's three-second Prev rule reads, so it saturates at
 * the top of its type instead of wrapping: a wrapped clock would answer
 * "just started" fifty days into one track, and a lie at that size is the
 * same lie as one at three seconds. Remaining time is not held here because
 * it is duration minus elapsed, and duration is the index's fact; the screen
 * that wants remaining asks the library for the duration and subtracts.
 *
 * Shuffle and repeat are the person's, not the track's: starting or stopping
 * playback never touches them (§3.6: "No shuffle turning itself on"). The
 * bit is the whole of §4.4's shuffle state here; what "smart shuffling"
 * (§4.7) does with it is a policy nobody has wired yet, and it will live
 * wherever the run is chosen, not in this struct. The repeat value is a
 * three-word vocabulary — off, one, all — proposed here because §4.4 says
 * "repeat state" and settles no words of its own; refusing every fourth
 * value is what keeps the proposal checkable.
 *
 * Memory: none (§12.10). The caller owns the struct; a fresh one of zeros is
 * already the stopped state, because DEN_MODEL_TRACK_NONE is zero.
 *
 * What is deliberately not here: the play/pause bit (it is the player's, and
 * this module's elapsed answers to whoever advances it), the volume, the
 * screen, and persistence (§6.8's "the queue is device state" hands the
 * log's arrival to §9; the state log's API is still being merged, and this
 * module will not include it first). Memory state only; every claim against
 * it is *tested*, never *run* (§14.5).
 */

#include <stdint.h>

#include "den_model_track.h"

/* The width is stated because this crosses an interface (§13.7). */
typedef uint8_t den_model_repeat;
enum
{
    DEN_MODEL_REPEAT_OFF = 0,
    DEN_MODEL_REPEAT_ONE = 1,
    DEN_MODEL_REPEAT_ALL = 2
};

typedef struct den_model_playback
{
    den_model_track track; /* what is playing; NONE when nothing is */
    uint32_t ordinal;      /* "track n of m": n - 1, 0-based in the run */
    uint32_t length;       /* "track n of m": m, the run's size */
    uint32_t elapsed_ms;   /* the position inside the track */
    uint8_t shuffle;       /* §4.4's shuffle state, 0 or 1 */
    den_model_repeat repeat; /* §4.4's repeat state, one of the three words */
} den_model_playback;

/* The stopped state: nothing playing, no position, no elapsed time. */
int den_model_playback_init(den_model_playback *playback);

/*
 * A track begins: what is playing, its position in the run (0-based; the
 * screen shows ordinal + 1 of length), and the run's size. The elapsed time
 * starts at zero. Refused — with nothing touched — when the track is
 * DEN_MODEL_TRACK_NONE, when the length is zero (a run of nothing cannot be
 * playing), or when the ordinal is past the end (the screen would say n of m
 * with n greater than m). Shuffle and repeat are the person's and survive
 * (§3.6).
 */
int den_model_playback_start(den_model_playback *playback,
                             den_model_track track, uint32_t ordinal,
                             uint32_t length);

/*
 * Nothing is playing: the track, the position and the elapsed time clear,
 * and shuffle and repeat survive. Succeeds even when nothing was playing, so
 * a stop never has to be conditional.
 */
int den_model_playback_stop(den_model_playback *playback);

/* 1 when something is playing. */
int den_model_playback_playing(const den_model_playback *playback);

/* What is playing. Refused when nothing is. */
int den_model_playback_track(const den_model_playback *playback,
                             den_model_track *track);

/*
 * "Track n of m" as one fact, because the screen draws it as one line:
 * *ordinal is the 0-based n, *length is the m. Refused when nothing is
 * playing, and touches neither output then.
 */
int den_model_playback_position(const den_model_playback *playback,
                                uint32_t *ordinal, uint32_t *length);

/* The caller's tick: the elapsed time grows by ms. Refused when nothing is
 * playing. The sum saturates at the top of uint32_t rather than wrapping:
 * 4,294,967,295 ms is forty-nine days into one track, no track is that
 * long, and a clock that wrapped would pretend a track just began. */
int den_model_playback_advance(den_model_playback *playback, uint32_t ms);

/* The position inside the track, right now. Zero when nothing is playing. */
uint32_t den_model_playback_elapsed(const den_model_playback *playback);

/*
 * Set the position inside the track exactly: §6.4's held Prev/Next is a
 * scrub, and its three-second rule restarts the current one, which is a seek
 * to zero. What a wheel step means is the caller's arithmetic. Refused when
 * nothing is playing.
 */
int den_model_playback_seek(den_model_playback *playback, uint32_t ms);

/*
 * §4.4's shuffle state. Any nonzero value is on, so the caller's bool needs
 * no normalising of its own; this module stores 0 or 1.
 */
int den_model_playback_set_shuffle(den_model_playback *playback, uint8_t on);

/* 1 when shuffle is on, 0 when it is off or the pointer is null. */
int den_model_playback_shuffle(const den_model_playback *playback);

/*
 * §4.4's repeat state. Accepts the three words and refuses a fourth value,
 * so a corrupt caller cannot store an answer the screen cannot draw.
 */
int den_model_playback_set_repeat(den_model_playback *playback,
                                  den_model_repeat repeat);

/* The repeat word; DEN_MODEL_REPEAT_OFF when the pointer is null. */
den_model_repeat den_model_playback_repeat(const den_model_playback *playback);

#endif /* DEN_MODEL_PLAYBACK_H */
