/* den_wheel.h — the click wheel, polled once per pass, decoded into the six
 * things §4.6 and §6.4 give a meaning.
 *
 * §1.2 is the row everything here follows: "Wheel: polled once per main-loop
 * pass, no interrupt". There is no interrupt handler for input, there is no
 * queue filled from one, and there is nothing to synchronise — the pass asks,
 * the wheel answers, and the answer is one word of phase bits.
 *
 * §12.3 is the other row: this file contains no address. The raw word arrives
 * through an injected reader, the board file supplies it, and the host suite
 * supplies a model of it (tests/host/fake). That is also why this module can be
 * complete before a device exists: what is decoded here is a phase sequence and
 * a set of contacts, and neither is a register.
 *
 * What this module deliberately does not do:
 *
 *   It does not accelerate, decelerate, reverse, or apply a noise floor. §6.2
 *   decides all of that, §3.2 freezes it, and the behaviour above this file is
 *   not ours to write. The output is the raw, debounced delta and the edges of
 *   the buttons; a policy layer that does not exist yet turns those into rows.
 *
 *   It does not debounce by feel. The one constant below is a contact-bounce
 *   window, marked unconfirmed, and it is a property of the switch rather than
 *   a decision about the interface.
 */
#ifndef DEN_WHEEL_H
#define DEN_WHEEL_H

#include <stdint.h>

#include "den_status.h"
#include "den_time.h"

/* The raw word, as the board presents it. A bit is set when the contact is
 * closed; a board that reads the opposite polarity inverts in its own file and
 * says so there, because polarity is a board fact and not a shared one (§12.3).
 */
#define DEN_WHEEL_RAW_PHASE_A 0x0001u
#define DEN_WHEEL_RAW_PHASE_B 0x0002u
#define DEN_WHEEL_RAW_CENTRE  0x0004u
#define DEN_WHEEL_RAW_PLAY    0x0008u
#define DEN_WHEEL_RAW_MENU    0x0010u
#define DEN_WHEEL_RAW_HOLD    0x0020u

/* Buttons, as the rest of the tree names them (§6.4's matrix, without the
 * behaviour that matrix describes). */
#define DEN_WHEEL_BTN_CENTRE 0x01u
#define DEN_WHEEL_BTN_PLAY   0x02u
#define DEN_WHEEL_BTN_MENU   0x04u

/* Which way this pass turned, if it turned at all. */
#define DEN_WHEEL_DIR_NONE 0u
#define DEN_WHEEL_DIR_UP   1u /* towards the top of the list */
#define DEN_WHEEL_DIR_DOWN 2u

/* Contact-bounce window. A switch that has not been still for this long has not
 * been pressed. 8 ms is the ordinary figure for a dome switch and it is
 * `unconfirmed` here: nothing in this repository measured it, and §14.7 lists
 * the device as the thing that will. It is a hardware property — §6.2's noise
 * floor, which is a decision about feel, stays with §6.2. */
#define DEN_WHEEL_DEBOUNCE_US 8000u

/* The delta accumulator saturates rather than wrapping: a wrap would show a
 * hard flick as a turn in the opposite direction, which is the one wrong answer
 * a user would notice. */
#define DEN_WHEEL_DELTA_LIMIT 32767

typedef uint32_t (*den_wheel_read_fn)(void);

typedef struct
{
    int8_t  turns;    /* wheel ticks in this pass; sign is the direction.
                       * A tick is one detent — a full quadrature cycle — and
                       * not one transition, because §6.2 counts rows per tick
                       * and a detent is what a thumb feels. */
    int32_t delta;    /* accumulated debounced delta since the last reset */
    uint8_t dir;      /* DEN_WHEEL_DIR_* for this pass */
    uint8_t pressed;  /* DEN_WHEEL_BTN_* edges in this pass */
    uint8_t down;     /* DEN_WHEEL_BTN_* held at the end of this pass */
    uint8_t hold;     /* the hold switch: 1 blocks the wheel and every button */
    uint8_t hold_changed;
} den_wheel_event;

typedef struct
{
    den_wheel_read_fn read;
    uint32_t          raw;         /* last raw word read */
    den_time_t        raw_since;   /* when it last changed */
    uint32_t          stable;      /* the word once it has been still long enough */
    uint8_t           phase;       /* the two quadrature bits, as a 2-bit state */
    uint8_t           phase_valid;
    int8_t            quarter;     /* quarter steps towards the next detent */
    uint8_t           down;        /* debounced buttons at the previous poll */
    uint8_t           hold;        /* debounced hold switch at the previous poll */
    int32_t           delta;
} den_wheel;

/* Installs the raw reader. DEN_ERR_INVALID for a NULL. The clock must already
 * have a source (§den_time.h), because the debounce window is measured on it. */
den_status_t den_wheel_init(den_wheel *wheel, den_wheel_read_fn read);

/* One poll, one raw read. This is the whole of §1.2's "once per pass": call it
 * once from the input participant and not from anywhere else. Returns
 * DEN_ERR_NOT_READY before init and DEN_ERR_INVALID for a NULL out. */
den_status_t den_wheel_poll(den_wheel *wheel, den_wheel_event *out);

/* Zeroes the delta accumulator. It exists for two callers only: the diagnostic
 * program that draws the delta as a bar, and a suite. It is not a behaviour —
 * §6.2's "the list stops when the wheel stops" is a policy above this file. */
void den_wheel_reset_delta(den_wheel *wheel);

#endif /* DEN_WHEEL_H */
