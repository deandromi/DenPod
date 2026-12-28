/* den_input.c — one pass: expire the floor, poll the wheel, decide the policy.
 *
 * The order inside den_input_poll is the design:
 *
 *   1. expire §6.2's floor, so a sub-detent remainder left from before this
 *      pass decays before this pass can build on it;
 *   2. the one poll (§1.2);
 *   3. §6.6's gate, because hold blocks everything below it;
 *   4. the 400 ms window's expiry, the curve, and the edges, in that order —
 *      the curve needs the window *including* this pass's tick, because speed
 *      is what the last 400 ms demonstrated.
 *
 * Everything below is integer arithmetic: one multiply, shifts, compares. No
 * divide anywhere (§1.2), no float, no heap, no recursion (§13.5, §13.6).
 */
#include "den_input.h"

static uint8_t next_slot(uint8_t slot)
{
    slot = (uint8_t)(slot + 1u);
    if (slot >= DEN_INPUT_HISTORY)
    {
        slot = 0u;
    }
    return slot;
}

/* A burst ends here — by reversal (§6.2: "a reversal resets the acceleration
 * immediately"), by a hold flip (§6.6: blocked is not slow), or by a window
 * that emptied while nothing moved. The ladder's history goes with it: one
 * window, one reset rule. */
static void burst_reset(den_input *in)
{
    in->head = 0u;
    in->tail = 0u;
    in->count = 0u;
    in->window_ticks = 0u;
    in->window_rows = 0u;
    in->carry = 0;
    in->dir = 0;
}

static void window_drop_oldest(den_input *in)
{
    const den_input_pass *old = &in->pass[in->head];

    in->window_ticks -= old->ticks;
    in->window_rows -= old->rows;
    in->head = next_slot(in->head);
    in->count = (uint8_t)(in->count - 1u);
}

/* Entries expire in arrival order, so each one enters once and leaves once:
 * the sums below stay exact without ever walking the ring to add it up. */
static void window_expire(den_input *in)
{
    while (in->count != 0u)
    {
        if (den_time_since(in->pass[in->head].at) <= DEN_INPUT_WINDOW_US)
        {
            break;
        }
        window_drop_oldest(in);
    }
}

/* The slot the pass was written to comes back to the caller: the rows are not
 * known until after the curve has been evaluated, and guessing the slot as
 * tail-1 is one branch that succeeds only while the ring does not wrap. */
static uint8_t window_push(den_input *in, den_time_t at, uint16_t ticks)
{
    uint8_t slot;

    if (in->count >= DEN_INPUT_HISTORY)
    {
        /* A pass faster than ~4 ms for a whole 400 ms burst. Undercounting is
         * the safe direction for both the curve and the ladder. */
        window_drop_oldest(in);
    }
    slot = in->tail;
    in->pass[slot].at = at;
    in->pass[slot].ticks = ticks;
    in->pass[slot].rows = 0u;
    in->window_ticks += ticks;
    in->tail = next_slot(in->tail);
    in->count = (uint8_t)(in->count + 1u);
    return slot;
}

/* The entry just pushed holds the rows once they are known; the tick count
 * had to be in the window before the curve could be evaluated. */
static void window_set_rows(den_input *in, uint8_t slot, uint16_t rows)
{
    in->window_rows = in->window_rows - in->pass[slot].rows + rows;
    in->pass[slot].rows = rows;
}

/* §6.2: "rows per tick grow with the speed of turning, continuously and with
 * a ceiling — not in steps, and not without one." One knee, one slope, one
 * cap: a ramp over ticks-per-window, which is as continuous as integer ticks
 * get once the fraction is carried. */
static uint32_t scale_for(uint32_t window_ticks)
{
    uint32_t scale = 256u;

    if (window_ticks > DEN_INPUT_SLOW_TICKS)
    {
        scale = 256u + ((window_ticks - DEN_INPUT_SLOW_TICKS) * DEN_INPUT_TICK_STEP);
        if (scale > DEN_INPUT_ROWS_CEIL)
        {
            scale = DEN_INPUT_ROWS_CEIL;
        }
    }
    return scale;
}

den_err den_input_init(den_input *in, den_wheel_read_fn read)
{
    if ((in == 0) || (read == 0))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (den_wheel_init(&in->wheel, read) != DEN_OK)
    {
        return DEN_ERR_ARGUMENT;
    }
    burst_reset(in);
    in->blocked_down = 0u;
    return DEN_OK;
}

den_err den_input_poll(den_input *in, den_input_event *out)
{
    den_wheel_event raw;
    den_time_t at;

    if ((in == 0) || (out == 0))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (in->wheel.read == 0)
    {
        return DEN_ERR_STATE;
    }

    at = den_time_now();

    /* The floor first, the read second: the window is measured from the last
     * decoded movement either way, and a stale remainder must not survive
     * into a burst that is about to use it. */
    (void)den_wheel_expire(&in->wheel, DEN_INPUT_FLOOR_US);
    if (den_wheel_poll(&in->wheel, &raw) != DEN_OK)
    {
        /* Cannot happen while this module owns the wheel; kept so a wheel
         * re-embedded elsewhere cannot fail silently. */
        return DEN_ERR_STATE;
    }

    out->hold = raw.hold;
    out->hold_changed = raw.hold_changed;

    /* --- §6.6: the switch blocks the wheel and every button --------------
     * Blocked is no events: rows zero, edges swallowed, down nothing. The
     * flipping pass reports the flip alone, because a movement decoded on it
     * cannot be attributed to either state of the switch, and a button that
     * went down under hold must not fire a phantom edge when it lifts. A
     * flip also drops the HAL's partial detent, sampled above, so quarters
     * decoded under hold (or banked just before it) cannot complete a
     * detent after release. */
    if (raw.hold != 0u)
    {
        in->blocked_down |= raw.down;
        if (raw.hold_changed != 0u)
        {
            burst_reset(in);
            den_wheel_reset_quarter(&in->wheel);
        }
        out->rows = 0;
        out->pressed = 0u;
        out->down = 0u;
        out->ladder = 0u;
        return DEN_OK;
    }
    if (raw.hold_changed != 0u)
    {
        /* Hold came off. Reconcile the block list with the buttons really
         * down instead of ORing into it: a button pressed under Hold and
         * already released keeps no stale bit past the flip, and one still
         * down stays blocked until its real release (§6.6). */
        in->blocked_down = raw.down;
        burst_reset(in);
        den_wheel_reset_quarter(&in->wheel);
        out->rows = 0;
        out->pressed = 0u;
        out->down = 0u;
        out->ladder = 0u;
        return DEN_OK;
    }

    /* A button first pressed under Hold stays blocked until its real release.
     * Otherwise the first ordinary pass after the flip would adopt it as a
     * fresh down state and could start a Menu hold that §6.6 forbids. */
    in->blocked_down &= raw.down;

    window_expire(in);

    if (raw.turns == 0)
    {
        if (in->window_ticks == 0u)
        {
            /* Nothing has moved for 400 ms: the burst is over, and so is any
             * fraction of a row it had earned. */
            in->carry = 0;
            in->dir = 0;
        }
        out->rows = 0;
    }
    else
    {
        const int turned = (raw.turns > 0) ? 1 : -1;
        uint16_t moved;
        uint8_t slot;
        int32_t magnitude;

        if ((in->dir != 0) && (turned != (int)in->dir))
        {
            burst_reset(in);
        }

        moved = (uint16_t)((raw.turns > 0) ? raw.turns : -raw.turns);
        slot = window_push(in, at, moved);

        /* The 8.8 multiply, and the carry that keeps the curve continuous:
         * what the shift floors away this pass is the first thing the next
         * pass adds, so a burst's total is exact however it happens to be
         * sliced into passes. The accumulation is in magnitude domain and
         * the sign is applied after the rows are extracted: a signed carry
         * shifted right floors toward minus infinity, which spends the
         * earned extra row a cycle early in the up-list direction (and
         * raises the ladder there sooner) for the same thumb speed. The
         * subtraction is a multiply by 256, not a left shift. */
        in->carry += (uint32_t)moved * scale_for(in->window_ticks);
        magnitude = (int32_t)(in->carry >> 8);
        in->carry -= (uint32_t)magnitude * 256u;
        out->rows = (turned > 0) ? magnitude : -magnitude;

        window_set_rows(in, slot, (uint16_t)magnitude);
        in->dir = (int8_t)turned;
    }

    /* --- §6.4's five buttons: edges through, state through ---------------- */
    out->pressed = (uint8_t)(raw.pressed & (uint8_t)~in->blocked_down);
    out->down = (uint8_t)(raw.down & (uint8_t)~in->blocked_down);

    /* --- §6.2's ladder: "more than six rows in under 400 milliseconds" --- */
    out->ladder = (in->window_rows > DEN_INPUT_LADDER_ROWS) ? 1u : 0u;
    return DEN_OK;
}

uint32_t den_input_window_rows(const den_input *in)
{
    return (in == 0) ? 0u : in->window_rows;
}
