#ifndef DEN_WAV_H
#define DEN_WAV_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_wav.h — a WAV reader that is fed and produces, and nothing else.
 *
 * §11.3 puts WAV third among the six formats and gives its decode arithmetic
 * as "none — the samples are the file". This module is that sentence made
 * concrete: after the RIFF walk it copies 16-bit little-endian words into the
 * device's interleaved output, and not one arithmetic operation touches a
 * sample. Gapless is the same fact seen from §11.8: the data chunk's size
 * divided by the block alignment is the exact sample count, so there is no
 * padding to trim and no encoder delay to undo.
 *
 * The seam is den_flac.h's, because §11.13 makes every decoder a thing that
 * runs in bounded slices and hands the CPU back:
 *
 *     den_wav_init    once per track
 *     den_wav_feed    bytes in, from a window the caller owns and grows
 *     den_wav_finish  no more bytes exist
 *     den_wav_pull    interleaved 16-bit left/right out, one block at a time
 *
 * The decoder never reads a disk and never pushes a ring (§11.13: "It is fed
 * and it produces"). It holds no lock, keeps no timer, and allocates nothing.
 *
 * The feeding contract, stated once because it is the part a caller can get
 * wrong: `den_wav_feed` looks at a WINDOW — `len` bytes starting at `bytes`,
 * which is the file from the current position onward. It consumes from the
 * front and reports the drop through `*consumed`; the caller slides its
 * window by that amount. A chunk header and a fmt body are units: each is
 * either fully taken or not at all, and `DEN_WAV_MORE` means the window ended
 * before one of them was complete. The caller either feeds a longer window
 * from the new offset, or, when the file has no more bytes, calls
 * `den_wav_finish` and feeds the same window again, which turns a short unit
 * into the named refusal it really is. A skipped chunk is consumed in slices,
 * because a LIST can be larger than the caller's window and skipping it is
 * not decoding it; a data block takes whole frames only, so a sample is never
 * split across two calls.
 *
 * Bounded work per call: one header, one fmt body (at most 64 bytes), one
 * slice of a skipped chunk, or one block of at most 4,096 sample frames. The
 * block is the unit of yielding, not the track (§11.13). A block is staged
 * as the device's output pairs, so `pull` is a copy and never a conversion:
 * WAV's little-endian words are already the device's order.
 *
 * The RIFF walk, which is the actual work here:
 *
 *   - the header must be "RIFF" and "WAVE"; RIFX is refused, because its
 *     samples are big-endian and this is not the AIFF module;
 *   - every chunk is skipped by its declared size, plus one pad byte when
 *     that size is odd, so a LIST, a bext, an id3 or a chunk nobody has heard
 *     of costs a seek rather than a parse;
 *   - the rate and the channel count come from `fmt `, never from the data;
 *   - `data` must follow `fmt `, because a fed decoder cannot seek back to a
 *     format it has already passed.
 *
 * Scope, which is §11.3's and §11.6's rather than this module's ambition:
 * 16-bit PCM, one or two channels. `WAVE_FORMAT_EXTENSIBLE` is refused by its
 * own name even when its subformat is PCM, because its valid-bits and channel
 * mask fields are decisions this module would otherwise be silently ignoring;
 * every other non-PCM tag is refused by `DEN_WAV_BAD_FORMAT`. A data chunk
 * whose size is not a whole number of frames is `DEN_WAV_BAD_LENGTH`: in
 * 16-bit PCM that can only be half a sample, and dropping it silently would
 * be inventing a sample count.
 *
 * Rates: 32,000, 44,100 and 48,000 Hz are accepted, and nothing else is. §11.5
 * names 44.1 and 48 as native and 32 kHz as playable by running the codec with
 * an 8 MHz master clock; the firmware contains no rate converter (§11.15), so
 * any other rate would have to be bent by this module, which it will not do.
 * The sync converts everything else before the device sees it (§7.7), and the
 * refusal is how that decision reaches the index (§11.3).
 *
 * Errors it can actually return (§13.14): DEN_WAV_MORE for a window that
 * ended early; DEN_WAV_DONE when a finished input has nothing left; and the
 * named refusals below. There is no damaged-frame path like FLAC's (§11.14):
 * PCM has no frame boundaries and no checksum, so a truncated data chunk is
 * DEN_WAV_BAD_TRUNCATED rather than a silent skip of samples whose position
 * nobody can verify.
 *
 * Memory: one `den_wav` is about 16 KiB, almost all of it the staged
 * interleaved block (4,096 frames of two 16-bit channels). The caller owns
 * the storage (§12.10: no heap), and the struct is in this header so the
 * caller can place it in an arena without asking this module for anything.
 */

#include <stdint.h>

/* The staged block, in sample frames. 4,096 is the slice the scheduler
 * already budgets for ALAC (§11.13), and it is a power of two so the frame
 * arithmetic is a shift — this module has no divide anywhere, because a
 * divide is a library call on this core (§1.2, §11.4). */
#define DEN_WAV_MAX_BLOCK 4096u

/* The RIFF header and the largest fmt body this module accepts. PCM's fmt is
 * 16 or 18 bytes; extensible's is 40. Anything larger is not a format this
 * module can honour, and refusing at the header keeps the unit bounded. */
#define DEN_WAV_HEADER 12u
#define DEN_WAV_FMT_MIN 16u
#define DEN_WAV_FMT_MAX 64u

/* Status of one feed call. Fixed-width values, not an enum: §13.7. */
#define DEN_WAV_OK 0    /* progress: *consumed > 0 */
#define DEN_WAV_MORE 1  /* the window ended inside a unit; grow it or finish */
#define DEN_WAV_DONE 2  /* a finished input has nothing decodable left */

/* Named refusals. Any negative status is a refusal; the specific value says
 * which contract the file broke, because "unplayable" is a sync decision and
 * the sync needs the reason. */
#define DEN_WAV_BAD (-1)            /* not RIFF/WAVE, or malformed */
#define DEN_WAV_BAD_EXTENSIBLE (-2) /* WAVE_FORMAT_EXTENSIBLE, by name */
#define DEN_WAV_BAD_FORMAT (-3)     /* any format tag other than 1 (PCM) */
#define DEN_WAV_BAD_DEPTH (-4)      /* bits per sample is not 16 */
#define DEN_WAV_BAD_CHANNELS (-5)   /* zero, or more than two, channels */
#define DEN_WAV_BAD_RATE (-6)       /* a rate §11.5 has no clock for */
#define DEN_WAV_BAD_ORDER (-7)      /* data before fmt, or no data at all */
#define DEN_WAV_BAD_LENGTH (-8)     /* a size or alignment that cannot be PCM */
#define DEN_WAV_BAD_TRUNCATED (-9)  /* the input ended inside a declared chunk */

typedef struct
{
    /* --- the stream, from RIFF and fmt; valid once have_fmt is set --- */
    uint32_t sample_rate;   /* Hz; one of 32000, 44100, 48000 */
    uint32_t total_samples; /* per channel, from the data chunk's size */
    uint32_t data_bytes;    /* the data chunk's declared size */
    uint32_t data_left;     /* bytes not yet staged */
    uint32_t riff_size;     /* the header's size field, for diagnostics */
    uint32_t chunks_skipped; /* chunks walked past, for diagnostics */
    uint64_t skipped_bytes;  /* their body bytes, pads excluded */
    uint32_t block_frames;   /* frames staged in pair[] */
    uint32_t block_offset;   /* frames of that block already pulled */
    uint16_t channels;       /* 1 or 2; anything else was refused */
    uint16_t bps;            /* bits per sample; 16, or the file was refused */
    uint8_t frame_shift;     /* log2(bytes per frame): 1 mono, 2 stereo */
    uint8_t state;           /* the feed state machine's position */
    uint8_t finished;        /* den_wav_finish() was called */
    uint8_t has_block;       /* frames are staged; pull before feeding again */
    uint8_t have_fmt;        /* a fmt chunk was accepted */
    uint8_t data_started;    /* a data chunk was accepted */
    uint64_t skip_left;      /* bytes left in the chunk being skipped */
    uint32_t fmt_size;       /* the fmt body waiting to be parsed */

    /* --- the staged block, already in the device's interleaved order.
     *     mono duplicates its sample into both slots, as pull does for FLAC
     *     and ALAC, so the consumer never has a channel-count branch. --- */
    int16_t pair[2u * DEN_WAV_MAX_BLOCK];
} den_wav;

/* A fresh decoder at the start of a file. Idempotent: a second call on the
 * same struct is the same as the first. NULL is survivable and does nothing. */
void den_wav_init(den_wav *w);

/* Offers `len` bytes starting at `bytes` — the file from the current position
 * onward — and consumes from the front. Always sets `*consumed` (to 0 when
 * nothing is safe to drop; NULL `consumed` is a caller bug and is reported
 * as DEN_WAV_BAD without touching the decoder).
 *
 * Returns DEN_WAV_OK for progress (a header, a skipped slice, a fmt body, or
 * one staged block — check `has_block`), DEN_WAV_MORE when the window ended
 * inside a unit, DEN_WAV_DONE when a finished input is exhausted, and one of
 * the named refusals when the file is outside the header's scope. One block
 * at most is staged per call.
 *
 * The window is only read; the decoder copies the frames it stages into its
 * own interleaved block. A NULL window with a nonzero length is refused with
 * DEN_WAV_BAD. */
int32_t den_wav_feed(den_wav *w, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed);

/* Declares that no more bytes exist. A window that the decoder kept asking
 * to grow is then judged as complete: a chunk header, fmt body or skipped
 * chunk that is still short becomes DEN_WAV_BAD_TRUNCATED, and a data chunk
 * with bytes still owed becomes the same. Calling feed afterwards is legal
 * and sees the same window. */
void den_wav_finish(den_wav *w);

/* Writes the staged block as interleaved left/right 16-bit samples up to
 * `max_pairs`, and sets `*pairs`. A block larger than `max_pairs` stays
 * staged with its place kept in `block_offset`, so a small ring refills it
 * across calls. Returns 1 when anything was written, 0 when no block is
 * staged (or `max_pairs` is zero, which is a legal empty request, not an
 * error). A named refusal is reported by feed, never here: feed touches no
 * output, and pull writes only what an earlier feed staged. */
int32_t den_wav_pull(den_wav *w, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs);

#endif /* DEN_WAV_H */
