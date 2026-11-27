/* den_gaps.h — the steps of §10.8 this image does not run, named.
 *
 * §10.8 orders the boot: clock and PMU, then the bootloader's half, then
 *
 *     panel and wheel up  ·  state partition opened
 *       → index opened  →  audio initialised  →  playback
 *
 * Only one of those steps has a module on `main` today, so only one is
 * registered with den_startup. The rest are not stubbed: a stub of another
 * lane's contract is a second implementation of it (§3.1.2), and a step that
 * returns success without doing the work is worse than a step that is absent,
 * because the self-test page and the boot-state promotion both read it.
 *
 * So the program carries its own list of what it did not open, in the order it
 * would have opened it, and the suite compares that list against §10.8. The
 * list is data, not logic: when a module lands, its entry leaves this table and
 * a den_startup_step takes its place, and the suite fails in between. That is
 * the ratchet that keeps "not built yet" from becoming "quietly skipped".
 *
 * Nothing here is a promise about how long a gap lasts. `owner` names the lane
 * whose path would fill it (AGENTS.md §3.1's table) and `section` names the part
 * of DenPod.md that owns the step, so the reader can tell a missing module from
 * a missing decision.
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
    const char *owner;   /* the lane whose module is missing (§3.1) */
    const char *reason;  /* why this image does not run it */
    uint8_t     group;   /* §10.8's group, or DEN_GAP_NO_GROUP */
} den_gap;

/* The whole list, in §10.8's order. Six entries today: five steps of the order
 * (§10.8 names six positions, one of which is the panel this image does run)
 * and the promotion, which is not a step but is the one thing §10.5 asks of the
 * firmware and this image cannot do. */
uint32_t den_gap_count(void);

/* NULL past the end, which is how a caller walks the list without a bound of
 * its own (§13.14: the subset of errors, not the enumeration). */
const den_gap *den_gap_at(uint32_t index);

#endif /* DEN_GAPS_H_INCLUDED */
