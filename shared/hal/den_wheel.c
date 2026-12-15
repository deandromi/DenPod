/* den_wheel.c — quadrature, contacts, and one read per pass.
 */
#include "den_wheel.h"

/* The buttons and the switch. The phases are decoded separately, because a
 * turning wheel must not restart the debounce window of a button that happens
 * to be held while it turns. */
#define DEN_WHEEL_RAW_CONTACTS                                                  \
    (DEN_WHEEL_RAW_CENTRE | DEN_WHEEL_RAW_PLAY | DEN_WHEEL_RAW_MENU             \
     | DEN_WHEEL_RAW_PREV | DEN_WHEEL_RAW_NEXT | DEN_WHEEL_RAW_HOLD)

/* One step of the quadrature sequence, indexed by (previous << 2) | current.
 *
 * Forward is 00 -> 01 -> 11 -> 10 and back is the same run reversed. A pair
 * that is two steps apart cannot be produced by one step of a real wheel, so it
 * decodes as zero: that is not a filter and it has no constant to tune, which
 * matters because every tunable here belongs to §6.2 and §6.2 is frozen.
 */
static const int8_t k_quadrature[16] = {
     0,  1, -1,  0,  /* previous 00 */
    -1,  0,  0,  1,  /* previous 01 */
     1,  0,  0, -1,  /* previous 10 */
     0, -1,  1,  0   /* previous 11 */
};

static uint8_t phase_of(uint32_t raw)
{
    uint8_t phase = 0u;

    if ((raw & DEN_WHEEL_RAW_PHASE_A) != 0u)
    {
        phase = (uint8_t)(phase | 2u);
    }
    if ((raw & DEN_WHEEL_RAW_PHASE_B) != 0u)
    {
        phase = (uint8_t)(phase | 1u);
    }
    return phase;
}

static uint8_t contacts_of(uint32_t raw)
{
    uint8_t buttons = 0u;

    if ((raw & DEN_WHEEL_RAW_CENTRE) != 0u)
    {
        buttons = (uint8_t)(buttons | DEN_WHEEL_BTN_CENTRE);
    }
    if ((raw & DEN_WHEEL_RAW_PLAY) != 0u)
    {
        buttons = (uint8_t)(buttons | DEN_WHEEL_BTN_PLAY);
    }
    if ((raw & DEN_WHEEL_RAW_MENU) != 0u)
    {
        buttons = (uint8_t)(buttons | DEN_WHEEL_BTN_MENU);
    }
    if ((raw & DEN_WHEEL_RAW_PREV) != 0u)
    {
        buttons = (uint8_t)(buttons | DEN_WHEEL_BTN_PREV);
    }
    if ((raw & DEN_WHEEL_RAW_NEXT) != 0u)
    {
        buttons = (uint8_t)(buttons | DEN_WHEEL_BTN_NEXT);
    }
    return buttons;
}

static int8_t add_turns(int8_t turns, int step)
{
    int32_t sum = (int32_t)turns + (int32_t)step;

    if (sum > 127)
    {
        sum = 127;
    }
    if (sum < -127)
    {
        sum = -127;
    }
    return (int8_t)sum;
}

den_err den_wheel_init(den_wheel *wheel, den_wheel_read_fn read)
{
    if ((wheel == 0) || (read == 0))
    {
        return DEN_ERR_ARGUMENT;
    }
    wheel->read = read;
    wheel->raw = 0u;
    wheel->raw_since = den_time_now();
    wheel->stable = 0u;
    wheel->phase = 0u;
    wheel->phase_valid = 0u;
    wheel->phase_since = den_time_now();
    wheel->quarter = 0;
    wheel->down = 0u;
    wheel->hold = 0u;
    wheel->delta = 0;
    return DEN_OK;
}

den_err den_wheel_poll(den_wheel *wheel, den_wheel_event *out)
{
    const den_time_t now = den_time_now();
    uint32_t raw;
    uint32_t contacts;
    uint8_t phase;
    uint8_t buttons;
    uint8_t hold;

    if ((wheel == 0) || (out == 0))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (wheel->read == 0)
    {
        return DEN_ERR_STATE;
    }

    /* One read. §1.2: once per pass, no interrupt, so there is no second reader
     * to disagree with this one. */
    raw = wheel->read();

    /* --- the wheel: quadrature, decoded raw ---------------------------------
     * The phases are not debounced through the stability window below. A wheel
     * that leaks a spurious pair is already handled by the table: a pair
     * reaching a state the sequence cannot reach in one step contributes zero.
     */
    out->turns = 0;
    phase = phase_of(raw);
    /* The timestamp the noise floor is measured on: it moves on every decoded
     * phase change and on nothing else, so it ages exactly as long as the
     * wheel has been still at the phase level (§6.2's window, den_wheel_expire). */
    if ((wheel->phase_valid == 0u) || (phase != wheel->phase))
    {
        wheel->phase_since = now;
    }
    if (wheel->phase_valid != 0u)
    {
        const uint8_t index = (uint8_t)((wheel->phase << 2) | phase);
        out->turns = add_turns(0, (int)k_quadrature[index]);
    }
    wheel->phase = phase;
    wheel->phase_valid = 1u;

    /* Four transitions make one detent. Counting transitions and emitting a
     * tick per completion is what keeps a slow turn and a fast one in the same
     * unit; the remainder stays in `quarter` so a turn split across two passes
     * still adds up. No divide is used (§1.2). */
    if (out->turns != 0)
    {
        wheel->quarter = (int8_t)(wheel->quarter + out->turns);
        out->turns = 0;
        while (wheel->quarter >= 4)
        {
            wheel->quarter = (int8_t)(wheel->quarter - 4);
            out->turns = add_turns(out->turns, 1);
        }
        while (wheel->quarter <= -4)
        {
            wheel->quarter = (int8_t)(wheel->quarter + 4);
            out->turns = add_turns(out->turns, -1);
        }
    }

    /* --- the contacts: a switch that has not been still is not a press ------
     * §6.2 says small deltas are discarded with a low filter, and that rule is
     * about the wheel and about feel. This window is neither: it is how long a
     * dome switch rattles, and 8 ms is a datasheet figure, marked unconfirmed
     * until a device says otherwise (§14.7).
     */
    contacts = raw & DEN_WHEEL_RAW_CONTACTS;
    if (contacts != wheel->raw)
    {
        wheel->raw = contacts;
        wheel->raw_since = now;
    }
    if (den_time_since(wheel->raw_since) >= DEN_WHEEL_DEBOUNCE_US)
    {
        wheel->stable = contacts;
    }

    buttons = contacts_of(wheel->stable);
    hold = ((wheel->stable & DEN_WHEEL_RAW_HOLD) != 0u) ? 1u : 0u;

    out->pressed = (uint8_t)(buttons & (uint8_t)~wheel->down);
    out->down = buttons;
    wheel->down = buttons;
    out->hold = hold;
    out->hold_changed = (hold != wheel->hold) ? 1u : 0u;
    wheel->hold = hold;

    /* --- the delta ---------------------------------------------------------
     * Signed, saturating, and never wrapping: a wrap would show a hard flick as
     * a turn the other way, which is the one wrong answer a person notices.
     */
    wheel->delta += (int32_t)out->turns;
    if (wheel->delta > DEN_WHEEL_DELTA_LIMIT)
    {
        wheel->delta = DEN_WHEEL_DELTA_LIMIT;
    }
    if (wheel->delta < -DEN_WHEEL_DELTA_LIMIT)
    {
        wheel->delta = -DEN_WHEEL_DELTA_LIMIT;
    }
    out->delta = wheel->delta;

    if (out->turns > 0)
    {
        out->dir = DEN_WHEEL_DIR_DOWN;
    }
    else if (out->turns < 0)
    {
        out->dir = DEN_WHEEL_DIR_UP;
    }
    else
    {
        out->dir = DEN_WHEEL_DIR_NONE;
    }

    return DEN_OK;
}

void den_wheel_reset_delta(den_wheel *wheel)
{
    if (wheel != 0)
    {
        wheel->delta = 0;
    }
}

den_err den_wheel_expire(den_wheel *wheel, uint32_t window_us)
{
    if (wheel == 0)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (den_time_since(wheel->phase_since) >= window_us)
    {
        wheel->quarter = 0;
    }
    return DEN_OK;
}

void den_wheel_reset_quarter(den_wheel *wheel)
{
    if (wheel != 0)
    {
        wheel->quarter = 0;
    }
}
