#ifndef DEN_FLAC_H
#define DEN_FLAC_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_flac.h — a FLAC decoder that is fed and produces, and nothing else.
 *
 * §12.5 names the decoders as the one place where Rockbox's code is carried
 * rather than its knowledge, and §11.3/§11.4 make FLAC the easy case: it is an
 * integer format, so "decoded exactly" is not a tolerance but a byte
 * comparison. This module is a port of Rockbox's fixed-point FLAC decoder
 * (lib/rbcodec/codecs/libffmpegFLAC/, upstream master be8d9fe1, the hardening
 * 7b7a2dde at the head of that directory; see den_flac.c for the file-by-file
 * provenance and every deviation). The licence consequence of that port is
 * §12.5's own: the firmware is GPL-2.0-or-later, which LICENSE already says.
 *
 * The seam to the rest of the player is three verbs, because §11.13 makes the
 * decoder a thing that runs in bounded slices and hands the CPU back:
 *
 *     den_flac_init    once per track
 *     den_flac_feed    bytes in, from a window the caller owns and grows
 *     den_flac_pull    interleaved 16-bit left/right out, one frame at a time
 *
 * The decoder never reads a disk and never pushes a ring (§11.13: "It is fed
 * and it produces"). It holds no lock, keeps no timer, and allocates nothing.
 *
 * The feeding contract, stated once because it is the part a caller can get
 * wrong: `den_flac_feed` looks at a WINDOW — `len` bytes starting at `bytes`,
 * which is the file from the current position onward. It consumes from the
 * front and reports the drop through `*consumed`; the caller slides its
 * window by that amount. A frame is atomic: it is either fully consumed or
 * not at all, so a call never leaves the decoder mid-frame. `DEN_FLAC_MORE`
 * means "the window ended inside a unit" — the caller either feeds a longer
 * window from the new offset, or, when the file has no more bytes, calls
 * `den_flac_finish` and feeds the same window again, which forces the
 * decoder to treat what it sees as complete.
 *
 * Bounded work per call: one metadata block, or one frame. A frame of the
 * largest accepted stream is 4,608 samples, which is the slice the scheduler
 * budgets. The frame is the unit of yielding, not the track (§11.13).
 *
 * Scope, which is §11.3's and §11.6's rather than this module's ambition:
 * 16-bit samples, one or two channels, block sizes up to 4,608. Anything
 * else a STREAMINFO may declare — other depths, more channels, larger
 * blocks — is refused with DEN_FLAC_BAD, because the sync (§7.7) converts
 * it before the device ever sees it, and a file the device cannot play is
 * decided at sync, not discovered mid-album (§11.3).
 *
 * Errors it can actually return (§13.14): DEN_FLAC_MORE for a window that
 * ended early; DEN_FLAC_DONE when a finished input has nothing decodable
 * left; DEN_FLAC_BAD for a stream this decoder refuses outright. A damaged
 * FRAME is none of those: it is skipped silently and counted in
 * `bad_frames`, per §11.14, and playback continues around it.
 *
 * Memory: one `den_flac` is about 78 KiB, almost all of it the two decoded
 * channels (36,864 bytes) and the frame copy buffer (40,968 bytes, sized
 * for a 36,864-byte frame plus the ~1 KiB a corrupt Rice run may read past
 * its end before a guard trips, plus 8 bytes of zero padding the bit reader
 * needs). The caller owns the storage (§12.10: no heap), and the struct is
 * in this header so the caller can place it in an arena without asking
 * this module for anything.
 */

#include <stdint.h>

/* Block sizes above this are refused at STREAMINFO. 4,608 is the cap Rockbox
 * builds for its smallest-memory targets, and 44.1 kHz material from the
 * reference encoder never exceeds it (its default is 4,096). */
#define DEN_FLAC_MAX_BLOCK 4608u

/* The frame copy buffer. A frame is decoded from this copy, not from the
 * caller's window, so the bit reader's 32-bit loads can never run past the
 * caller's allocation: they run into this padding instead. 36,864 bytes is
 * the largest frame a 2-channel, 16-bit, 4,608-sample stream can declare
 * (STREAMINFO's max frame size is capped to that at init); the slack above
 * it absorbs a corrupt Rice partition's bounded over-read. */
#define DEN_FLAC_FRAME_BYTES 36864u
#define DEN_FLAC_INPUT_PADDING 8u

/* The smallest valid FLAC frame (a 16-bit mono constant frame is 11 bytes
 * end to end), so a shorter window at the end of a finished input is not
 * attempted at all. */
#define DEN_FLAC_MIN_FRAME 11u

/* Status of one feed call. Fixed-width values, not an enum: §13.7. */
#define DEN_FLAC_OK 0    /* progress: *consumed > 0 */
#define DEN_FLAC_MORE 1  /* the window ended inside a unit; grow it or finish */
#define DEN_FLAC_DONE 2  /* a finished input has nothing decodable left */
#define DEN_FLAC_BAD (-1) /* the stream is refused; see the header's scope */

typedef struct
{
    /* --- the stream, from STREAMINFO; valid once state passes metadata --- */
    uint32_t sample_rate;    /* Hz; §11.5's native families are informational here */
    uint32_t total_samples;  /* per channel; 0 when the streaminfo field is 0 */
    uint16_t channels;       /* 1 or 2; anything else was refused at init */
    uint16_t bps;            /* bits per sample; 16, or the stream was refused */
    uint16_t min_blocksize;
    uint16_t max_blocksize;  /* <= DEN_FLAC_MAX_BLOCK */
    uint32_t frame_bound;    /* bytes; a frame of this stream fits inside this */

    /* --- the frame waiting to be pulled --- */
    uint64_t frame_first_sample; /* sample number of decoded[?][0] */
    uint32_t frame_samples;      /* samples per channel in that frame */
    uint32_t bad_frames;         /* frames refused since init, §11.14's counter */

    /* --- decoder state; read for diagnostics, never written by a caller --- */
    uint8_t state;      /* the feed state machine's position */
    uint8_t finished;   /* den_flac_finish() was called */
    uint8_t has_frame;  /* a frame is staged; pull it before feeding again */
    uint8_t meta_last;  /* the metadata block being skipped is the last one */
    uint32_t meta_skip;  /* bytes left in the metadata block being skipped */
    uint32_t bad_bytes;  /* scanned garbage since the last good frame */
    uint32_t frame_offset; /* samples of the staged frame already pulled */

    /* --- the decoded frame, at the upstream 29-bit depth, and the frame
     *     copy the bit reader works from. den_flac_pull shifts down to 16
     *     bits; nothing else ever needs to know the 29-bit convention. --- */
    int32_t decoded[2][DEN_FLAC_MAX_BLOCK];
    uint8_t frame[DEN_FLAC_FRAME_BYTES + DEN_FLAC_INPUT_PADDING];
} den_flac;

/* A fresh decoder at the start of a file. Idempotent: a second call on the
 * same struct is the same as the first. NULL is survivable and does nothing. */
void den_flac_init(den_flac *f);

/* Offers `len` bytes starting at `bytes` — the file from the current position
 * onward — and consumes from the front. Always sets `*consumed` (to 0 when
 * nothing is safe to drop; NULL `consumed` is a caller bug and is reported
 * as DEN_FLAC_BAD without touching the decoder).
 *
 * Returns DEN_FLAC_OK for progress (a metadata unit, a skipped block, a
 * resync, or one decoded frame — check `has_frame`), DEN_FLAC_MORE when the
 * window ended inside a unit, DEN_FLAC_DONE when a finished input is
 * exhausted, and DEN_FLAC_BAD when the stream is refused (no fLaC marker, a
 * missing or unusable STREAMINFO, or a stream outside the header's scope).
 * One frame at most is decoded per call.
 *
 * The window is only read; the decoder copies the bytes it decodes into its
 * own padded buffer. A NULL window with a nonzero length is refused with
 * DEN_FLAC_BAD. */
int32_t den_flac_feed(den_flac *f, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed);

/* Declares that no more bytes exist. A window that the decoder kept asking
 * to grow is then judged as complete: a frame that still fails is a damaged
 * frame and is skipped, not waited for. Calling feed afterwards is legal and
 * sees the same window. */
void den_flac_finish(den_flac *f);

/* Writes the staged frame as interleaved left/right 16-bit samples — a mono
 * stream writes its sample to both channels — up to `max_pairs` of them, and
 * sets `*pairs`. A frame larger than `max_pairs` stays staged with its place
 * kept in `frame_offset`, so a small ring refills a frame across calls.
 * Returns 1 when anything was written, 0 when no frame is staged (or
 * `max_pairs` is zero, which is a legal empty request, not an error). */
int32_t den_flac_pull(den_flac *f, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs);

#endif /* DEN_FLAC_H */
