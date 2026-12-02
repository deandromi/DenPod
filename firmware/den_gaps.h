/* den_gaps.h — the steps of §10.8 this image does not run, named.
 *
 * §10.8 orders the boot: clock and PMU, then the bootloader's half, then
 *
 *     panel and wheel up  ·  state partition opened
 *       → index opened  →  audio initialised  →  playback
 *
 * Every step of that order is composed today, and §10.5's promotion — the one
 * item that was never a step of the order — is composed too: main.c decodes the
 * boot-info page and promotes the slot it names after den_app's own self-test
 * passes. So the list is empty, and the type is kept because the boot report
 * still iterates it and because an empty list that says so is a stronger claim
 * than a table nobody calls.
 *
 * The ratchet that made the list useful is unchanged: the suite compares each
 * entry's `step` against den_startup's registered names and refuses a gap whose
 * step is also registered (§3.1.2). With no entries the comparison is trivial
 * and the count is the assertion — a step that stops being composed must put
 * its name back here rather than disappear.
 */
#ifndef DEN_GAPS_H_INCLUDED
#define DEN_GAPS_H_INCLUDED

#include <stdint.h>

/* §10.8's order has four groups (den_startup.h). An entry that is not a step of
 * that order carries this one; no entry does today. */
#define DEN_GAP_NO_GROUP 0xFFu

typedef struct den_gap
{
    const char *step;    /* what §10.8 would run here */
    const char *section; /* the part of DenPod.md that owns it */
    const char *owner;   /* the lane whose path fills it (§3.1) */
    const char *reason;  /* why this image does not run it */
    uint8_t     group;   /* §10.8's group, or DEN_GAP_NO_GROUP */
} den_gap;

/* The whole list. Zero today: every step is composed and promotion is called
 * from main.c. */
uint32_t den_gap_count(void);

/* NULL past the end, and NULL for every index while the list is empty, which is
 * how a caller walks the list without a bound of its own (§13.14: the subset of
 * errors, not the enumeration). */
const den_gap *den_gap_at(uint32_t index);

#endif /* DEN_GAPS_H_INCLUDED */
