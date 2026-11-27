/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_model_queue.c — the playing run as rows in the caller's storage.
 *
 * No floating point, no divide, no allocation, no state outside the struct
 * the caller holds (§12.10). Every shift is a loop over rows; there is no
 * memmove to call and no index arithmetic a library helper could hide in.
 * Loop indices are uint32_t even though a run is at most uint16_t rows,
 * because the flags of §13.8 make every narrowing a statement, and a loop
 * counter that never narrows is one less statement to argue about.
 */
#include "den_model_queue.h"

/*
 * Move the row at `from` down to `to`, closing the gap it leaves behind it.
 * Only called with from < to, both inside the run. The other rows shift up
 * by one, which is §6.5's "and only it" in the one direction; the carried
 * value rides in a local because the loop overwrites its old slot first.
 */
static void den_model_queue_move_down(den_model_queue *queue, uint16_t from,
                                      uint16_t to)
{
    den_model_track moved = queue->slots[from];
    uint32_t i;

    for (i = (uint32_t)from; i < (uint32_t)to; i++)
    {
        queue->slots[i] = queue->slots[i + 1u];
    }
    queue->slots[to] = moved;
}

/*
 * Move the row at `from` up to `to`, opening the gap it lands in. Only called
 * with to < from, both inside the run. The rows between shift down by one.
 */
static void den_model_queue_move_up(den_model_queue *queue, uint16_t from,
                                    uint16_t to)
{
    den_model_track moved = queue->slots[from];
    uint32_t i;

    for (i = (uint32_t)from; i > (uint32_t)to; i--)
    {
        queue->slots[i] = queue->slots[i - 1u];
    }
    queue->slots[to] = moved;
}

int den_model_queue_init(den_model_queue *queue, den_model_track *slots,
                         uint16_t capacity)
{
    if ((queue == 0) || (slots == 0) || (capacity == 0u))
    {
        return 0;
    }
    queue->slots = slots;
    queue->capacity = capacity;
    queue->count = 0u;
    queue->carried = 0u;
    queue->origin = 0u;
    queue->carrying = 0u;
    return 1;
}

uint16_t den_model_queue_count(const den_model_queue *queue)
{
    return (queue == 0) ? 0u : queue->count;
}

uint16_t den_model_queue_upcoming(const den_model_queue *queue)
{
    if ((queue == 0) || (queue->count == 0u))
    {
        return 0u;
    }
    return (uint16_t)(queue->count - 1);
}

int den_model_queue_row(const den_model_queue *queue, uint16_t row,
                        den_model_track *track)
{
    if ((queue == 0) || (track == 0) || (row >= queue->count))
    {
        return 0;
    }
    *track = queue->slots[row];
    return 1;
}

int den_model_queue_playing(const den_model_queue *queue,
                            den_model_track *track)
{
    return den_model_queue_row(queue, 0u, track);
}

int den_model_queue_next(const den_model_queue *queue, den_model_track *track)
{
    return den_model_queue_row(queue, 1u, track);
}

int den_model_queue_set(den_model_queue *queue, const den_model_track *tracks,
                        uint16_t count)
{
    uint32_t i;

    if (queue == 0)
    {
        return 0;
    }
    if (queue->carrying != 0u)
    {
        return 0;
    }
    if (count == 0u)
    {
        /* An empty run is a clear, pointer or no pointer. */
        queue->count = 0u;
        return 1;
    }
    if ((tracks == 0) || ((uint32_t)count > (uint32_t)queue->capacity))
    {
        return 0;
    }
    for (i = 0u; i < (uint32_t)count; i++)
    {
        if (tracks[i] == DEN_MODEL_TRACK_NONE)
        {
            return 0; /* a "no track" row is not a row (den_model_track.h) */
        }
    }
    for (i = 0u; i < (uint32_t)count; i++)
    {
        queue->slots[i] = tracks[i];
    }
    queue->count = count;
    return 1;
}

int den_model_queue_append(den_model_queue *queue, den_model_track track)
{
    if ((queue == 0) || (queue->carrying != 0u))
    {
        return 0;
    }
    if ((queue->count == 0u) || (queue->count >= queue->capacity))
    {
        /* Nothing is playing, so there is no "next" to append after; or the
         * caller's storage is full. Both are refusals, not errors. */
        return 0;
    }
    if (track == DEN_MODEL_TRACK_NONE)
    {
        return 0;
    }
    queue->slots[queue->count] = track;
    queue->count = (uint16_t)(queue->count + 1);
    return 1;
}

int den_model_queue_remove(den_model_queue *queue, uint16_t row)
{
    uint32_t i;

    if ((queue == 0) || (queue->carrying != 0u))
    {
        return 0;
    }
    if ((queue->count == 0u) || (row == 0u) || (row >= queue->count))
    {
        /* Row 0 is the row that is playing: §6.5 protects it from pickup, and
         * this module protects it from removal too, because what replacing
         * the playing row mid-play would mean is a decision nobody has made. */
        return 0;
    }
    for (i = (uint32_t)row; i + 1u < (uint32_t)queue->count; i++)
    {
        queue->slots[i] = queue->slots[i + 1u];
    }
    queue->count = (uint16_t)(queue->count - 1);
    return 1;
}

int den_model_queue_pick_up(den_model_queue *queue, uint16_t row)
{
    if ((queue == 0) || (queue->carrying != 0u))
    {
        return 0; /* one row at a time: §6.5's wheel moves it, and only it */
    }
    if ((queue->count == 0u) || (row == 0u) || (row >= queue->count))
    {
        /* "The row that is playing cannot be picked up. The gesture simply
         * does not begin there; nothing happens, and nothing explains
         * itself." (§6.5) */
        return 0;
    }
    queue->carrying = 1u;
    queue->carried = row;
    queue->origin = row;
    return 1;
}

int den_model_queue_carrying(const den_model_queue *queue)
{
    return (queue == 0) ? 0 : (int)queue->carrying;
}

int den_model_queue_carry_row(const den_model_queue *queue, uint16_t *row)
{
    if ((queue == 0) || (row == 0) || (queue->carrying == 0u))
    {
        return 0;
    }
    *row = queue->carried;
    return 1;
}

int den_model_queue_carry_move(den_model_queue *queue, int16_t steps)
{
    int32_t last;
    int32_t target;

    if ((queue == 0) || (queue->carrying == 0u))
    {
        return 0;
    }
    /* int32 holds any uint16 position plus any int16 step, so the sum cannot
     * wrap before the clamps see it. The run has at least two rows while a
     * carry exists, so the lower clamp of 1 is never above the last row. */
    last = (int32_t)queue->count - 1;
    target = (int32_t)queue->carried + (int32_t)steps;
    if (target < 1)
    {
        target = 1; /* row 0 is the playing row, and nothing passes above it */
    }
    if (target > last)
    {
        target = last; /* the last row is a hard stop, the way §6.2's lists
                        * do not wrap and do not bounce */
    }
    if (target == (int32_t)queue->carried)
    {
        return 1; /* clamped onto where it already is: the row did not move */
    }
    if (target > (int32_t)queue->carried)
    {
        den_model_queue_move_down(queue, queue->carried, (uint16_t)target);
    }
    else
    {
        den_model_queue_move_up(queue, queue->carried, (uint16_t)target);
    }
    queue->carried = (uint16_t)target;
    return 1;
}

int den_model_queue_carry_drop(den_model_queue *queue)
{
    if ((queue == 0) || (queue->carrying == 0u))
    {
        return 0;
    }
    queue->carrying = 0u;
    /* "Centre drops it where it lands" (§6.5): the row is already there. */
    return 1;
}

int den_model_queue_carry_cancel(den_model_queue *queue)
{
    if ((queue == 0) || (queue->carrying == 0u))
    {
        return 0;
    }
    if (queue->carried != queue->origin)
    {
        if (queue->origin > queue->carried)
        {
            den_model_queue_move_down(queue, queue->carried, queue->origin);
        }
        else
        {
            den_model_queue_move_up(queue, queue->carried, queue->origin);
        }
    }
    /* "Menu puts it back where it came from" (§6.5). */
    queue->carrying = 0u;
    return 1;
}

int den_model_queue_advance(den_model_queue *queue)
{
    uint32_t i;

    if ((queue == 0) || (queue->carrying != 0u))
    {
        /* Refused mid-carry: the design settles nothing for a track that ends
         * while a row is held, and inventing a fixup for the carried row is
         * worse than making the caller end the carry first. */
        return 0;
    }
    if (queue->count == 0u)
    {
        return 0;
    }
    for (i = 0u; i + 1u < (uint32_t)queue->count; i++)
    {
        queue->slots[i] = queue->slots[i + 1u];
    }
    queue->count = (uint16_t)(queue->count - 1);
    return 1;
}

int den_model_queue_play_from(den_model_queue *queue, uint16_t row)
{
    uint32_t i;

    if ((queue == 0) || (queue->carrying != 0u))
    {
        return 0;
    }
    if ((queue->count == 0u) || (row >= queue->count))
    {
        return 0;
    }
    if (row == 0u)
    {
        return 1; /* the playing row already plays; nothing to skip */
    }
    for (i = 0u; i < (uint32_t)queue->count - (uint32_t)row; i++)
    {
        queue->slots[i] = queue->slots[i + row];
    }
    queue->count = (uint16_t)(queue->count - row);
    return 1;
}

int den_model_queue_clear(den_model_queue *queue)
{
    if ((queue == 0) || (queue->carrying != 0u))
    {
        return 0;
    }
    queue->count = 0u;
    return 1;
}
