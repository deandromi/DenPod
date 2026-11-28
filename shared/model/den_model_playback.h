/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_MODEL_PLAYBACK_H
#define DEN_MODEL_PLAYBACK_H
/*
 * den_model_playback.h — §4.4's now playing, as the clock and the person's two
 * settings, and nothing else.
 *
 * "What it holds: cover art, title, artist, album, track n of m, elapsed or
 * remaining time, the progress bar, shuffle and repeat state, and the format
 * and bitrate readout." Only two entries in that list are this module's:
 *
 *   - the elapsed time in milliseconds, advanced by the caller's tick and
 *     saturated rather than wrapped (see advance),
 *   - the shuffle bit and the repeat value of §4.4's last clause.
 *
 * The rest has one owner each, and none of them is this struct:
 *
 *   - what is playing, and "track n of m": the queue. Its row 0 is the
 *     current track and its count is the m; "playing" is count != 0, not a
 *     flag copied here.
 *   - cover, title, artist, album, format and bitrate: the library over §9.9's
 *     index (den_model_library_track and the four text accessors).
 *   - remaining time and the progress bar: elapsed subtracted from the
 *     library's duration_ms, drawn by the screen. Neither is stored here,
 *     because duration is the index's fact and a copy would be a second one.
 *
 * The clock is restarted by whoever changes the queue's row 0 — starting a
 * run, advancing past a finished track, or playing from a chosen row — because
 * that is the moment a new track begins. It is stopped when the run empties.
 * This module has no track field that could disagree with the queue's.
 *
 * Elapsed is what §6.4's three-second Prev rule reads, so it saturates at the
 * top of its type instead of wrapping: a wrapped clock would answer "just
 * started" fifty days into one track, and a lie at that size is the same lie
 * as one at three seconds.
 *
 * Shuffle and repeat are the person's, not the track's: starting or stopping
 * playback never touches them (§3.6: "No shuffle turning itself on"). The bit
 * is the whole of §4.4's shuffle state here; what "smart shuffling" (§4.7)
 * does with it is a policy nobody has wired yet, and it will live wherever the
 * run is chosen, not in this struct. The repeat value is a three-word
 * vocabulary — off, one, all — proposed here because §4.4 says "repeat state"
 * and settles no words of its own; refusing every fourth value is what keeps
 * the proposal checkable.
 *
 * Memory: none (§12.10). The caller owns the struct; a fresh one of zeros is
 * already the stopped state, with shuffle off and repeat off.
 *
 * What is deliberately not here: the play/pause bit (it is the player's, and
 * this module's elapsed answers to whoever advances it), the volume, the
 * screen, and persistence (§6.8's "the queue is device state" hands the log's
 * arrival to §9; the state log's API is still being merged, and this module
 * will not include it first). Memory state only; every claim against it is
 * *tested*, never *run* (§14.5).
 */

#include <stdint.h>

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
    uint32_t elapsed_ms;      /* the position inside the current track */
    uint8_t shuffle;          /* §4.4's shuffle state, 0 or 1 */
    den_model_repeat repeat;  /* §4.4's repeat state, one of the three words */
} den_model_playback;

/* The stopped clock: elapsed zero, shuffle off, repeat off. A fresh struct of
 * zeros is already this state; init is for the caller that wants to say so. */
int den_model_playback_init(den_model_playback *playback);

/*
 * Restart the clock: elapsed becomes zero. Called by whoever changes the
 * queue's row 0 — den_model_queue_set, den_model_queue_advance,
 * den_model_queue_play_from — because a new track begins there. Shuffle and
 * repeat are the person's and survive (§3.6).
 *
 * There is no track argument and no "nothing is playing" refusal, because the
 * answer to that question is the queue's: a restart with an empty queue is a
 * caller that has just cleared the run, not a contradiction this module can
 * detect. A null pointer is refused and touches nothing.
 */
int den_model_playback_start(den_model_playback *playback);

/*
 * Stop the clock: elapsed becomes zero and the person's settings survive.
 * Succeeds even when the clock is already zero, so a stop never has to be
 * conditional. Whether the queue still holds a row is not this module's
 * answer; the caller stops the clock when it empties the run.
 */
int den_model_playback_stop(den_model_playback *playback);

/* The caller's tick: the elapsed time grows by ms. The caller ticks only while
 * the queue holds a row, which is the one condition this module cannot see, so
 * the only refusal is a null pointer. The sum saturates at the top of uint32_t
 * rather than wrapping: 4,294,967,295 ms is forty-nine days into one track, no
 * track is that long, and a clock that wrapped would pretend a track just
 * began. */
int den_model_playback_advance(den_model_playback *playback, uint32_t ms);

/* The position inside the track, right now. Zero when the pointer is null. */
uint32_t den_model_playback_elapsed(const den_model_playback *playback);

/*
 * Set the position inside the track exactly: §6.4's held Prev/Next is a
 * scrub, and its three-second rule restarts the current one, which is a seek
 * to zero. What a wheel step means is the caller's arithmetic; a null pointer
 * is the only refusal, for the same reason advance has only that one.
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
