#ifndef DEN_M4A_ATOM_H
#define DEN_M4A_ATOM_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_m4a_atom.h — the internal seam between den_m4a's two translation units.
 *
 * This is not a second contract for the module. §13.14's one-header-per-module
 * rule names den_m4a.h, and it is still the only thing a caller includes: the
 * four verbs live there, and the atom helpers below are referenced by
 * "den_m4a_atom.c" and "den_m4a.c" and by nothing else. The checker's rule for
 * a module with one contract and two bodies is §13.14's `SECOND_BODY` list in
 * tools/checks/den_check.py; this pair does not need it, because the second body
 * has its own name (den_m4a_atom) and therefore its own header, which is what
 * the check asks for.
 *
 * Why the split is a split and not a rewrite: the atom walk is the part of
 * this module that reads bytes and answers questions, and the fed state machine
 * is the part that walks a window and yields. They were one file of 1,351 lines
 * with the state machine interleaved through the helpers, so a reader looking
 * for `esds` had to carry the skip state in his head. Nothing here changed
 * shape in the move.
 *
 * `static` is kept wherever the symbol has no caller in the other unit: only
 * den_m4a_be32, the atom header, the container stack, the descriptor walk, the
 * sample entry and iTunSMPB's two readers cross. The two that do not
 * (den_m4a_be16, den_m4a_be64) stay file-local on purpose — an internal symbol
 * with no second caller is a wider seam than the module needs.
 *
 * The include below is relative because the file is a directory down: den_m4a.h
 * is one level up, and the build passes `-Ishared/formats/decoders` rather than
 * a path per subdirectory (§13.12).
 */

#include <stdint.h>

#include "../den_m4a.h"

/* The big-endian word read every atom field is made of. The 16- and 64-bit
 * forms stay in den_m4a_atom.c: den_m4a.c reads 32-bit fields only. */
uint32_t den_m4a_be32(const uint8_t *p);

/* One atom header: the length and type fields, extended-length included.
 * Returns >0 with the header length when the window has one, 0 when the window
 * is too short, -1 when the size is impossible. */
int32_t den_m4a_atom_header(const uint8_t *w, uint32_t avail, uint64_t *size,
                            uint32_t *type, uint32_t *header);

/* Drops the containers the window position has reached. Returns 0 when the
 * stack is consistent, -1 when a position has run past a container's end. */
int32_t den_m4a_pop(den_m4a *m, uint64_t abs);

/* Copies the DecoderSpecificInfo out of an esds body, two nested loops and no
 * recursion (§13.5). Returns DEN_M4A_OK, DEN_M4A_BAD_CONFIG or
 * DEN_M4A_BAD_CODEC, the last for a stream whose object type is not MPEG-4
 * audio. */
int32_t den_m4a_esds(den_m4a *m, const uint8_t *body, uint32_t len);

/* Reads the AudioSampleEntry fields both codecs share. Returns 0 when the body
 * is too short or its version is not zero, -1 when the version field is not
 * zero, 1 when the channel count and rate were written. */
int32_t den_m4a_sample_entry(den_m4a *m, const uint8_t *w, uint32_t len,
                             uint32_t pos, uint32_t *channels, uint32_t *rate);

/* The eight-byte tag match iTunSMPB is recognised by, and its four hex fields:
 * an unused word, the priming, the padding and the valid sample count. */
int32_t den_m4a_word_is(const uint8_t *text, uint32_t len, const char *word);
void den_m4a_smpb(den_m4a *m, const uint8_t *text, uint32_t len);

#endif /* DEN_M4A_ATOM_H */
