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
 * is the whole of §4.4's shuffle state here. What §4.7's "smart shuffling"
 * does with it is the ordering policy below
 * (den_model_playback_smart_shuffle): this module owns the order, and the
 * caller that chooses the run supplies the facts (each entry's album and
 * artist ids and whether it was just played, §2.7's history) and the
 * randomness. It is not stored in this struct, because an order is the
 * queue's to hold once chosen. The repeat value is a three-word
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

/*
 * The largest run the whole-run smart shuffle is applied to at once. At or
 * below this count the policy above runs over the whole run exactly as
 * written; above it the run is shuffled in blocks of this size (see
 * den_model_playback_smart_shuffle), so the cost stays linear in count
 * instead of growing with its square.
 */
#define DEN_MODEL_SHUFFLE_BLOCK_MAX 512u

/*
 * §4.7's smart shuffling, as an ordering policy over plain facts.
 *
 * The definition, in the order it is applied at each position of the run:
 *
 *   1. De-clumping first: an entry that shares its predecessor's album or
 *      artist is placed only when every entry still remaining shares one
 *      of those with the predecessor.
 *   2. Just-played second: among entries equal on (1), one the person has
 *      just heard (§2.7's history, marked by the caller) is placed only
 *      when every remaining entry was just heard.
 *   3. Spreading third: among entries equal on (1) and (2), the ones from
 *      the largest still-remaining album group come first, then the
 *      largest still-remaining artist group — the biggest clump is spent
 *      while there is still something to alternate it with.
 *   4. Random last: among entries equal on all of the above, the caller's
 *      random_fn chooses.
 *
 * (1) is a per-position promise, stated exactly: a same-album or
 * same-artist adjacency appears only when, at that position, no remaining
 * entry avoided it. It is not a promise that a cleverer whole-run order
 * could never do better across both attributes at once.
 *
 * The facts are the caller's, because they are other modules' answers:
 * album_id and artist_id are the library's grouping keys
 * (den_model_library_track_info). Their validity fields distinguish a real
 * id zero from an unreadable id: legacy zero fields infer nonzero-as-known,
 * KNOWN includes zero, and UNKNOWN matches nothing. just_played is the
 * caller's history ring speaking, any nonzero value counting as just played.
 * The predecessor
 * for position 0 is the caller's has_prev/prev_album_id/prev_artist_id —
 * the track playing now when a tail is shuffled, the track just finished
 * when a whole run is reshuffled; from position 1 on, the predecessor is
 * the entry already placed.
 *
 * random_fn returns a value below limit (limit is the number of entries
 * equal-best at this position, and is never called with limit below 2);
 * a return at or above limit is clamped to the last of them rather than
 * believed. The entries are reordered in place; the same entries come
 * out, permuted. Nothing is allocated: the group counts of (3) are
 * computed once into the entries' own album_group/artist_group fields
 * and decremented as entries are placed. For count at or below
 * DEN_MODEL_SHUFFLE_BLOCK_MAX that whole-run order is applied exactly —
 * quadratic in count, tens of thousands of comparisons at a few hundred
 * rows. For a larger count the run is partitioned, by subtraction only,
 * into blocks of up to DEN_MODEL_SHUFFLE_BLOCK_MAX entries and the same
 * policy is applied inside each block, with the previous block's last
 * placed entry passed as the predecessor for the next block's first
 * position, so the seam between blocks is de-clumped against it too.
 * Group sizes then count within a block, and the cost is
 * DEN_MODEL_SHUFFLE_BLOCK_MAX comparisons per entry — linear in count
 * (8,192 rows is millions of simple comparisons, not 67 million).
 * Refused, touching nothing, when entries is null or when count exceeds
 * one and random_fn is null. A count of zero or one is a success that
 * changes nothing and never calls random_fn.
 */
typedef uint32_t (*den_model_playback_random_fn)(void *context,
                                                 uint32_t limit);

/* Validity is separate from the id's value. Legacy callers leave these zero,
 * which preserves the original nonzero-means-known rule; the library bridge
 * uses KNOWN after a successful read (including id zero) and UNKNOWN after a
 * failed one. */
#define DEN_MODEL_SHUFFLE_ID_LEGACY 0u
#define DEN_MODEL_SHUFFLE_ID_KNOWN 1u
#define DEN_MODEL_SHUFFLE_ID_UNKNOWN 2u

typedef struct den_model_playback_shuffle_entry
{
    den_model_track track;
    uint32_t album_id;      /* the library's album grouping key */
    uint32_t artist_id;     /* the library's artist grouping key */
    uint8_t album_id_valid; /* DEN_MODEL_SHUFFLE_ID_* */
    uint8_t artist_id_valid;/* DEN_MODEL_SHUFFLE_ID_* */
    uint8_t just_played;    /* nonzero when §2.7's history holds this track */
    uint32_t album_group;   /* working fields: still-remaining group sizes, */
    uint32_t artist_group;  /* written by the shuffle, not by the caller */
} den_model_playback_shuffle_entry;

int den_model_playback_smart_shuffle(
    den_model_playback_shuffle_entry *entries, uint32_t count,
    uint32_t prev_album_id, uint32_t prev_artist_id, int has_prev,
    den_model_playback_random_fn random_fn, void *random_context);

/* The same policy with explicit predecessor validity. Entry validity fields
 * serve the same purpose for every remaining candidate. The original entry
 * point above is the legacy-validity wrapper and remains source-compatible. */
int den_model_playback_smart_shuffle_ex(
    den_model_playback_shuffle_entry *entries, uint32_t count,
    uint32_t prev_album_id, uint32_t prev_artist_id,
    uint8_t prev_album_valid, uint8_t prev_artist_valid, int has_prev,
    den_model_playback_random_fn random_fn, void *random_context);

#endif /* DEN_MODEL_PLAYBACK_H */
