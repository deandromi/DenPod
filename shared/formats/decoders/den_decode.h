#ifndef DEN_DECODE_H
#define DEN_DECODE_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_decode.h — the feeding contract every decoder shares, stated once.
 *
 * §11.13 makes a decoder a thing that runs in bounded slices and hands the CPU
 * back, so all six formats answer the same four verbs:
 *
 *     den_<fmt>_init     once per track
 *     den_<fmt>_feed     bytes in, from a window the caller owns and grows
 *     den_<fmt>_finish   no more bytes exist
 *     den_<fmt>_pull     interleaved 16-bit left/right out, one unit at a time
 *
 * The verbs are the same, so the contract is stated here once and each
 * decoder's header names only its own atomic units. This is the part a caller
 * can get wrong:
 *
 * **Window.** `bytes`/`len` is the file from the current position onward, and
 * it is only read. The decoder copies the bytes of a unit into its own storage
 * before it decodes them, so the caller may move or reuse the window as soon as
 * `feed` returns.
 *
 * **Consumed.** `feed` always sets `*consumed` to the number of bytes at the
 * front of the window that the caller may drop; the caller slides the window
 * by exactly that. A NULL `consumed` is a caller bug and is refused with the
 * decoder's base refusal without touching the decoder. `*consumed` is never
 * larger than `len`, and on a refusal it names only the bytes the decoder
 * accepted before it refused — never the bytes of the unit that failed.
 *
 * **Atomic unit.** A unit is either fully consumed or not at all. A header, a
 * table entry, a packet, a frame or a block is one unit; a unit that is only
 * partly in the window is not consumed, and the caller must offer a longer
 * window. Bytes the decoder safely stepped over between units (a resync scan, a
 * skipped metadata body) are consumed, because they are not a unit.
 *
 * **One unit per feed.** A call stages at most one output unit — one frame or
 * one block — so `pull` always has a single unit to drain before the next
 * `feed`. Small container headers may be walked in one call, because each is
 * O(1); a metadata walk stops at a block boundary, because a run of small
 * blocks is not bounded by the window.
 *
 * **Finish.** When no more bytes exist, the caller calls `finish` and offers
 * the same window again. A unit that is still short is then judged: a declared
 * unit that the file never completed is the decoder's named truncation refusal,
 * and a partial frame that the format says is damage is skipped per §11.14.
 * Calling `feed` after `finish` is legal and sees the same window.
 *
 * **DONE before finish.** `DEN_DEC_DONE` is a statement about the input, not a
 * habit: it is returned when a finished input has nothing decodable left, or
 * when the stream itself declared its exact end (a MPEG-4 sample table, a LAME
 * frame count) and that end has been reached. A decoder that has merely run out
 * of window returns `DEN_DEC_MORE`, never DONE. DONE never discards a staged
 * unit: pull it first.
 *
 * **Staged-drain-first.** A feed that stages an output unit leaves it there
 * until `pull` has handed all of it over. Calling `feed` again in that state is
 * a caller bug: it consumes nothing and returns the decoder's base refusal
 * (`DEN_DEC_REFUSED`), because the alternative is silently overwriting samples
 * the ring has not taken yet. Drain, then feed.
 *
 * Status of one feed call. Fixed-width values, not an enum: §13.7. Each decoder
 * aliases these names onto its own (`DEN_FLAC_OK` and so on) so a reader keeps
 * the format's vocabulary and the values live in one place.
 */
#define DEN_DEC_OK 0        /* progress: *consumed > 0, or a unit was staged */
#define DEN_DEC_MORE 1      /* the window ended inside a unit; grow it or finish */
#define DEN_DEC_DONE 2      /* the input is finished, or its declared end reached */
#define DEN_DEC_REFUSED (-1) /* the stream is refused, or a staged unit waited */

#endif /* DEN_DECODE_H */
