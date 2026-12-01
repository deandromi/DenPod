/* den_gaps.h — the steps of §10.8 this image does not run, named.
 *
 * §10.8 orders the boot: clock and PMU, then the bootloader's half, then
 *
 *     panel and wheel up  ·  state partition opened
 *       → index opened  →  audio initialised  →  playback
 *
 * Every step of §10.8 but the panel, the wheel reader, §9.5's partition,
 * §9.9's index and the audio/playback path is composed today; the two that are
 * not are §10.5's promotion (the bootloader program's) and the hardware DAC/I2S
 * stage the composed audio path cannot reach. They are not stubbed: a stub of
 * another lane's contract is a second implementation of it (§3.1.2), and a step
 * that returns success without doing the work is worse than a step that is
 * absent, because the self-test page and the boot-state promotion both read it.
 *
 * So the program carries its own list of what it did not compose, in the order
 * it would have opened it, and the suite compares that list against §10.8 and
 * against the startup table the program actually registered. The list is data,
 * not logic: when a step is composed and registered, its entry leaves this
 * table, and the suite fails in between — either the count no longer adds to
 * six or the registration duplicates a gap's name. That is the ratchet that
 * keeps "not built yet" from becoming "quietly skipped".
 *
 * Nothing here is a promise about how long a gap lasts. `owner` names the lane
 * whose path would fill it (AGENTS.md §3.1's table) and `section` names the part
 * of DenPod.md that owns the step, so the reader can tell a missing registration
 * from a missing decision.
 */
#ifndef DEN_GAPS_H_INCLUDED
#define DEN_GAPS_H_INCLUDED

#include <stdint.h>

/* §10.8's order has four groups (den_startup.h), and one entry below is not a
 * step of that order at all: §10.5's promotion happens after the self-test,
 * before the loop. It carries this group rather than a number it does not have. */
#define DEN_GAP_NO_GROUP 0xFFu

typedef struct den_gap
{
    const char *step;    /* what §10.8 would run here */
    const char *section; /* the part of DenPod.md that owns it */
    const char *owner;   /* the lane whose path fills it (§3.1) */
    const char *reason;  /* why this image does not run it */
    uint8_t     group;   /* §10.8's group, or DEN_GAP_NO_GROUP */
} den_gap;

/* The whole list, in §10.8's order. Two entries today: §10.5's promotion, which
 * is not a step of the order and belongs to the bootloader program, and the
 * hardware audio output that the composed ring cannot reach yet. */
uint32_t den_gap_count(void);

/* NULL past the end, which is how a caller walks the list without a bound of
 * its own (§13.14: the subset of errors, not the enumeration). */
const den_gap *den_gap_at(uint32_t index);

#endif /* DEN_GAPS_H_INCLUDED */
