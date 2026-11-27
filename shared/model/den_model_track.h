/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_MODEL_TRACK_H
#define DEN_MODEL_TRACK_H
/*
 * den_model_track.h — the one thing every part of the model layer speaks: a
 * reference to one track, and the value that means "no track".
 *
 * It is a header with no .c on purpose, the way shared/core/den_err.h is one:
 * a type and one constant are a contract, not a module, and §13.14's "one
 * header per module" is about .c files that need a public contract to be
 * called through. Everything that includes it lives in this directory, so
 * §12.2's rule sees one layer talking to itself.
 *
 * The reference is 64 bits because §9.8's rule is "sixty-four bits,
 * everywhere", and a smaller in-memory type would be a narrowing that exists
 * only to be widened again at the next boundary. What the number *means* is
 * deliberately not decided here: the library module (§12.6's "library") is the
 * one that will translate between the index's records and this value, and
 * until that module exists nothing below this layer is included at all.
 *
 * 0 means "no track". Every real reference is nonzero, so a fresh struct of
 * zeros is already the honest empty state — the same property the queue and
 * the position state both rely on for init.
 */

#include <stdint.h>

typedef uint64_t den_model_track;

#define DEN_MODEL_TRACK_NONE ((den_model_track)0u)

#endif /* DEN_MODEL_TRACK_H */
