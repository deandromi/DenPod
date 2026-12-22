/* den_input.h — §6.2's curve, §6.4's five buttons, §6.6's hold, as events.
 *
 * Layer 3 of §12.2, on top of the wheel HAL. This is the policy layer that
 * den_wheel.h said did not exist yet: the HAL decodes a phase sequence and
 * some contacts, and everything §6.2 and §6.6 say a turn and a switch *mean*
 * is decided here and nowhere below.
 *
 * The service owns one den_wheel and polls it exactly once per pass (§1.2),
 * which is the whole reason it may exist at all — two pollers would be two
 * opinions about one wheel. It emits one event per pass:
 *
 *   rows — wheel ticks carried through §6.2's acceleration and its ceiling.
 *     "Rows per tick grow with the speed of turning, continuously and with a
 *     ceiling — not in steps, and not without one." The curve is the ramp
 *     below, and its fractional part is carried within a burst, which is what
 *     "continuously" costs in integers: over eight ticks at one-and-a-half
 *     rows per tick, twelve rows arrive, not eight. "A reversal resets the
 *     acceleration immediately", so a reversal clears the burst. "Momentum:
 *     none": rows are emitted on ticks and on nothing else. Positive rows are
 *     later in the list, the sense den_wheel.h names DOWN.
 *
 *   pressed / down — §6.4's five buttons as edges and as state. Held-button
 *     behaviour (Menu held, Play/Pause held) is per-screen and stays with the
 *     consumer: this service has no screen (§3.2) and does not time holds.
 *
 *   hold / hold_changed — §6.6: while the switch is on it "blocks the wheel
 *     and every button", so rows are zero, edges are swallowed and down
 *     reports nothing. The pass that flips the switch reports the flip and
 *     nothing else — in particular a button that went down under hold
 *     produces no press edge when hold comes off, because that press was
 *     blocked while it happened, and its down state stays suppressed until
 *     that button is really released. What a dark screen does with a turn
 *     (§3.6: wake without moving) and the 30 s / 1.5 min timers of §6.6 are
 *     the consumer's: they are screen policy, not input.
 *
 *   ladder — §6.2's own threshold, computed here because both of its numbers
 *     are wheel arithmetic and §6.8 wants them able to fail a build: 1 when
 *     the last 400 ms covered more than six rows, else 0. It shares the
 *     burst's history, so a reversal puts the indicator away with the
 *     acceleration until the next fast plow. Which letter shows, and that
 *     anything shows at all, is the consumer's (§3.2).
 */
#ifndef DEN_INPUT_H
#define DEN_INPUT_H

#include <stdint.h>

#include "den_err.h"
#include "den_time.h"
#include "den_wheel.h"

/* --- §6.2's curve, in 8.8 fixed point (256 is one row per tick) ------------
 *
 * Only the window is the document's own number: 400 ms is the span the letter
 * ladder is judged over, so the speed is judged over the same span and the
 * ladder's arithmetic comes free with the acceleration's. The knee (4 ticks
 * in the window, ten per second), the growth (an eighth of a row per tick
 * beyond the knee) and the ceiling (three rows per tick) are unconfirmed:
 * §6's own cost note says the curve "can only be tuned by feel", which means
 * on the device and not in a document (§14.7). They are constants so that
 * tuning is a number, never a rewrite.
 *
 * At the ceiling a hard flick moves three rows per tick and no more, which is
 * the whole point of having one: "nothing moves faster than that ceiling, so
 * a hard flick can never overshoot the item you were aiming at."
 */
#define DEN_INPUT_WINDOW_US  400000u /* the ladder's window, and the speed's */
#define DEN_INPUT_SLOW_TICKS 4u      /* up to this many ticks in the window: 256 */
#define DEN_INPUT_TICK_STEP   32u    /* 8.8: an eighth of a row per tick past the knee */
#define DEN_INPUT_ROWS_CEIL   768u   /* 8.8: the ceiling, three rows per tick */

/* §6.2's letter ladder, both numbers the document's: "appears once the wheel
 * covers more than six rows in under 400 milliseconds." */
#define DEN_INPUT_LADDER_ROWS 6u

/* §6.2's noise floor, "set low": sub-detent movement that has not completed
 * a detent within this long is discarded, because a wheel nobody is touching
 * is the only thing that accumulates that slowly — a deliberate turn
 * completes a detent in tens of milliseconds and cannot meet it. The document
 * resolves the tension itself: "a slow deliberate turn must never be eaten by
 * it. When the two conflict, favour the deliberate turn." The mechanism is
 * the HAL's, den_wheel_expire(); the number lives here with the rest of the
 * feel. Unconfirmed until a device says otherwise (§14.7).
 */
#define DEN_INPUT_FLOOR_US    1000000u

/* The five buttons of §6.1 ("Everything else is five buttons"), §6.4's
 * matrix without its behaviour. The bits are laid out to match the wheel
 * HAL's so an edge passes through untouched, but the names are this
 * module's: the vocabulary above the HAL is decided here (§12.3). */
#define DEN_INPUT_BTN_CENTRE 0x01u
#define DEN_INPUT_BTN_PLAY   0x02u
#define DEN_INPUT_BTN_MENU   0x04u
#define DEN_INPUT_BTN_PREV   0x08u
#define DEN_INPUT_BTN_NEXT   0x10u

typedef struct
{
    int32_t rows;         /* §6.2: rows this pass; + is later in the list */
    uint8_t pressed;      /* DEN_INPUT_BTN_* edges this pass */
    uint8_t down;        /* held now; 0 under Hold and until blocked release */
    uint8_t hold;        /* §6.6: the hold switch */
    uint8_t hold_changed;
    uint8_t ladder;      /* §6.2: 1 when the window covered > 6 rows */
} den_input_event;

/* One pass that moved, as the 400 ms window remembers it. Public only
 * because den_input embeds the ring; nothing outside this header reads it. */
typedef struct
{
    den_time_t at;   /* the pass the tick landed on */
    uint16_t   ticks;
    uint16_t   rows;
} den_input_pass;

/* 96 entries hold a 400 ms burst at any pass interval down to ~4 ms; the pass
 * deadline is 33 ms (§6.7), so every legal pass fits with room to spare. A
 * build whose pass beats 4 ms evicts the oldest live entry, which
 * undercounts the window — the safe direction — rather than growing it. */
#define DEN_INPUT_HISTORY 96u

typedef struct
{
    den_wheel      wheel; /* this service is the wheel's one poller (§1.2) */
    den_input_pass pass[DEN_INPUT_HISTORY];
    uint8_t        head;  /* the oldest live entry */
    uint8_t        tail;  /* one past the newest */
    uint8_t        count;
    uint32_t       window_ticks; /* ticks in the last DEN_INPUT_WINDOW_US */
    uint32_t       window_rows;  /* rows ditto; the number behind the ladder */
    uint32_t       carry;        /* 8.8 rows earned but not yet emitted (magnitude) */
    int8_t         dir;          /* the burst's sign; 0 when none is alive */
    uint8_t        blocked_down; /* pressed under Hold; clears on real release */
} den_input;

/* Installs the wheel's raw reader and zeroes the policy state. The clock must
 * already have a source, because both windows are measured on it.
 * DEN_ERR_ARGUMENT for a NULL. */
den_err den_input_init(den_input *in, den_wheel_read_fn read);

/* One pass: expires §6.2's floor, polls the wheel once, applies the curve,
 * and fills `out`. DEN_ERR_ARGUMENT for a NULL, DEN_ERR_STATE before
 * init. */
den_err den_input_poll(den_input *in, den_input_event *out);

/* The rows the last DEN_INPUT_WINDOW_US covered — the number behind the
 * ladder flag. A suite reads it, and a diagnostic may; the flag is what a
 * consumer should act on. */
uint32_t den_input_window_rows(const den_input *in);

#endif /* DEN_INPUT_H */
