/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_MODEL_QUEUE_H
#define DEN_MODEL_QUEUE_H
/*
 * den_model_queue.h — §4.5's queue, as state and not as a screen.
 *
 * What the design settles, and where each sentence landed here:
 *
 *   - "what plays next, editable" (§4.3's row for this screen). The queue is
 *     the *playing run*: row 0 is the row that is playing, the rows after it
 *     play next, and an empty queue means nothing is playing. Rows that have
 *     finished are consumed, so the run never holds history — §4.3 asks the
 *     view for what plays next, not what already played.
 *   - "items can be removed and reordered" (§4.5). Removal is
 *     den_model_queue_remove, the model's half of §6.5's "holding Centre
 *     removes the highlighted row". Reordering is the carry, whole and entire:
 *     pick up (§6.5's held Play/Pause), move it — and only it — with the wheel,
 *     drop it where it lands (Centre), or put it back where it came from
 *     (Menu). There is no other reorder path, because §6.5 gives none.
 *   - "The row that is playing cannot be picked up. The gesture simply does
 *     not begin there" (§6.5). Row 0 refuses pick_up, and it refuses remove
 *     too: removing the row that is playing would have to decide whether
 *     playback stops or jumps, and that decision is nobody's to make quietly.
 *   - "Nothing is added from the queue — adding happens in the lists" (§4.5).
 *     den_model_queue_append exists for the lists to call; the queue's own
 *     gestures never reach it.
 *   - §6.4's Centre column for this view: "play from here". The rows above
 *     the chosen one are skipped and it becomes the playing row.
 *
 * This module is the one owner of "what is playing". Row 0 is the current
 * track and count is the run ("track 1 of count"); an empty queue means
 * nothing is playing. There is no second copy of that answer in the model:
 * den_model_playback.h holds the elapsed clock and the person's shuffle and
 * repeat, not the track. Whoever changes row 0 — set, advance, play_from —
 * restarts the clock with den_model_playback_start; whoever empties the run
 * stops it. remove, append, the carry and pick_up never move row 0, so they
 * never touch the clock.
 *
 * While a row is carried, every other edit is refused — §6.5's "removing is a
 * separate act from carrying", taken to its conclusion: the person holds one
 * row at a time and the wheel moves one thing at a time, so during a carry the
 * only acts are the carry's own. That includes advance: the design settles no
 * behaviour for "the playing track ends while a row is carried", and this
 * module refuses rather than invents one — the caller drops or cancels first.
 * The carried row can never move above row 1, because row 0 is the playing row
 * and §6.5 protects it from every other gesture.
 *
 * Memory: none (§12.10). The caller owns the row storage and hands it to
 * init, the way den_audio_ring takes a chunk count rather than allocating.
 * The capacity is a uint32_t ceiling the caller chose. The storage is a
 * circular ring: logical rows 0..count-1 start at `head`, and consuming the
 * front rows (advance, play_from) moves `head` O(1) rather than shifting
 * every remaining row.
 *
 * What is deliberately not here: the row that is *highlighted* (that is the
 * screen's, and no model function takes it), the drawing of the carried row
 * (§6.5's accent is §5's ink, and the screen is not this layer's), and
 * persistence (§6.8 hands "the queue is device state" to §9's state log,
 * whose API is still being merged — when it lands, the log reads this struct
 * and writes it back; nothing here may reach for it first). This is memory
 * state only, and every claim against it is *tested*, never *run* (§14.5).
 */

#include <stdint.h>

#include "den_model_track.h"

typedef struct den_model_queue
{
    den_model_track *slots; /* the caller's row storage, capacity long */
    uint32_t capacity;      /* rows the storage can hold */
    uint32_t count;         /* rows in the run, the playing row included */
    uint32_t head;          /* physical slot of logical row 0 (ring start) */
    uint32_t carried;       /* where the carried row is now (§6.5) */
    uint32_t origin;        /* where it was picked up; Menu returns it there */
    uint8_t carrying;       /* 1 while §6.5's row is held */
} den_model_queue;

/*
 * Takes the caller's storage and refuses what cannot hold a row: a null
 * queue, null storage, or a capacity of zero. Returns 1 when the queue is
 * usable, and 0 without touching anything.
 */
int den_model_queue_init(den_model_queue *queue, den_model_track *slots,
                         uint32_t capacity);

/* Rows in the run, the playing row included. Zero means nothing is playing. */
uint32_t den_model_queue_count(const den_model_queue *queue);

/* How many rows play next: count minus the playing row, or zero when empty. */
uint32_t den_model_queue_upcoming(const den_model_queue *queue);

/*
 * The row at `row`, in play order. Row 0 is the row that is playing; row 1 is
 * what plays next. Refused when the row is past the end, so a caller that
 * asks without checking count gets nothing rather than stale storage.
 */
int den_model_queue_row(const den_model_queue *queue, uint32_t row,
                        den_model_track *track);

/* The playing row: row 0. Refused when nothing is playing. */
int den_model_queue_playing(const den_model_queue *queue,
                            den_model_track *track);

/*
 * The row that plays when the current one ends. Refused when nothing is
 * playing or when the playing row is the last one — §4.3's "what plays next"
 * is allowed to be empty, and an empty answer is not an error.
 */
int den_model_queue_next(const den_model_queue *queue, den_model_track *track);

/*
 * Start or replace the playing run: the first track becomes the playing row
 * and the rest follow in order. Refused when the count is past capacity (the
 * queue keeps its old run), when a track is DEN_MODEL_TRACK_NONE, or while a
 * row is carried. A count of zero clears the run, with or without a pointer.
 * After a successful nonempty set the caller restarts the playback clock
 * (den_model_playback_start); a zero count is a clear, and stops it.
 */
int den_model_queue_set(den_model_queue *queue, const den_model_track *tracks,
                        uint32_t count);

/*
 * §4.5's "adding happens in the lists": the last row of the run. Refused when
 * nothing is playing (there is no "next" to follow, so the lists play
 * something first), when the storage is full, when the track is
 * DEN_MODEL_TRACK_NONE, or while a row is carried.
 */
int den_model_queue_append(den_model_queue *queue, den_model_track track);

/*
 * §6.5's removal. Refused for row 0 — the row that is playing is not
 * removable, for the same reason it is not pickable — when the row is past
 * the end, or while a row is carried. Rows below move up; nothing else moves.
 */
int den_model_queue_remove(den_model_queue *queue, uint32_t row);

/*
 * §6.5's pickup: "Holding Play/Pause in the queue picks up the highlighted
 * row." Refused for row 0 ("the gesture simply does not begin there"), while
 * another row is already carried, when the row is past the end, or when
 * nothing is playing.
 */
int den_model_queue_pick_up(den_model_queue *queue, uint32_t row);

/* 1 while a row is carried — the state §6.5's accent and §5's hairline read. */
int den_model_queue_carrying(const den_model_queue *queue);

/*
 * Where the carried row is now, so the caller that moved it by whole wheel
 * steps can still find it after the queue clamped a step. Refused when
 * nothing is carried.
 */
int den_model_queue_carry_row(const den_model_queue *queue, uint32_t *row);

/*
 * §6.5's wheel: "moves it — and only it — up or down." Steps are signed:
 * negative is up the list, positive is down. The row cannot leave the run, so
 * the position clamps at row 1 (row 0 is the playing row and stays put) and
 * at the last row; the ends are hard stops, the way §6.2's lists do not wrap
 * and do not bounce. Zero steps is a turn of the wheel that moved nothing,
 * and succeeds. Refused when nothing is carried.
 */
int den_model_queue_carry_move(den_model_queue *queue, int32_t steps);

/*
 * §6.5's Centre: "drops it where it lands." The carried row stays where it
 * is, the carry ends, and every other edit works again. Refused when nothing
 * is carried.
 */
int den_model_queue_carry_drop(den_model_queue *queue);

/*
 * §6.5's Menu: "puts it back where it came from." The carried row returns to
 * its origin, the carry ends. Refused when nothing is carried.
 */
int den_model_queue_carry_cancel(den_model_queue *queue);

/*
 * The playing track ended: its row is consumed and the next row becomes the
 * playing row. The ring head moves O(1); no other row shifts. Returns 1
 * whenever a row was consumed — including the last
 * one, after which the queue is empty and the run is over, which the caller
 * reads from count. The caller restarts the playback clock on a nonempty
 * result, because row 0 changed; an empty result is a stop. Refused when
 * nothing is playing, or while a row is carried (the design settles no
 * behaviour for a track that ends mid-carry; the caller drops or cancels
 * first).
 */
int den_model_queue_advance(den_model_queue *queue);

/*
 * §6.4's Centre in the queue: "play from here." The rows above the chosen
 * one are skipped and it becomes the playing row; what follows it is
 * unchanged. Skipping is an O(1) ring-head move, not a shift. Choosing
 * row 0 is allowed and changes nothing, because the
 * playing row already plays. A successful call restarts the playback clock;
 * the chosen row is a new track even when it is row 0. Refused when the row
 * is past the end, when nothing is playing, or while a row is carried.
 */
int den_model_queue_play_from(den_model_queue *queue, uint32_t row);

/*
 * Nothing is playing and no row is carried. The caller stops the playback
 * clock (den_model_playback_stop), because the run is over. Refused while a
 * row is carried, like every edit that is not the carry's own.
 */
int den_model_queue_clear(den_model_queue *queue);

#endif /* DEN_MODEL_QUEUE_H */
