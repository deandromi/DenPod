#ifndef DEN_AIFF_H
#define DEN_AIFF_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_aiff.h — an AIFF reader that is fed and produces, and nothing else.
 *
 * §11.3 puts AIFF fourth among the six formats and gives its decode
 * arithmetic as "none", the same sentence as WAV's: the samples are the file.
 * What is not the same is the byte order and the sample rate. AIFF samples
 * are big-endian two's complement, so the decode path byteswaps each word
 * into the device's interleaved 16-bit output — a shift of the two bytes and
 * nothing else, not a conversion, not a scaling, not a round trip through a
 * wider type. And COMM's sample rate is an 80-bit IEEE 754 extended value,
 * which is the famous trap in this format: §11.4 forbids floating point in
 * any image, so this module parses sign, exponent and mantissa with integer
 * arithmetic and never lets the value near a float.
 *
 * The seam is den_flac.h's, because §11.13 makes every decoder a thing that
 * runs in bounded slices and hands the CPU back:
 *
 *     den_aiff_init     once per track
 *     den_aiff_feed     bytes in, from a window the caller owns and grows
 *     den_aiff_finish   no more bytes exist
 *     den_aiff_pull     interleaved 16-bit left/right out, one block at a time
 *
 * The decoder never reads a disk and never pushes a ring (§11.13: "It is fed
 * and it produces"). It holds no lock, keeps no timer, and allocates nothing.
 *
 * The feeding contract is den_wav.h's, stated there in full: a WINDOW is the
 * file from the current position onward, `*consumed` is what may be dropped,
 * a FORM header, a chunk header and a COMM body are units that are either
 * fully taken or not at all, a skipped chunk and an SSND offset are consumed
 * in slices, and `DEN_AIFF_MORE` means the window ended before a unit was
 * complete. A data block takes whole frames only, so a sample is never split
 * across two calls. `den_aiff_finish` turns a short unit at the end of the
 * file into the named refusal it really is.
 *
 * The IFF walk:
 *
 *   - the header must be "FORM" and the form type "AIFF". AIFF-C ("AIFC") is
 *     refused with DEN_AIFF_BAD_FORM: its COMM carries a compression type and
 *     a name, and §11.3's list is AIFF. The sync writes BEI16 AIFF (§7.7), so
 *     the device never sees the compressed variant;
 *   - every chunk is skipped by its declared size plus a pad byte when that
 *     size is odd, so NAME, AUTH, ANNO, APPL, COMT and anything unknown cost
 *     a seek rather than a parse;
 *   - COMM must come before SSND, because a fed decoder cannot seek back to a
 *     byte count it has already passed;
 *   - SSND's offset field is the number of bytes before the samples inside
 *     the chunk, and it is skipped; its block-size field must be zero, which
 *     is what plain interleaved PCM means.
 *
 * The 80-bit extended rate, exactly as this module reads it. The ten bytes
 * are one sign bit, a 15-bit exponent and a 64-bit mantissa with an explicit
 * integer bit, so the value is
 *
 *     (-1)^sign * mantissa * 2^(exponent - 16383 - 63)
 *
 * The parser refuses, with DEN_AIFF_BAD_EXTENDED, a negative sign, exponent
 * zero (zero or denormal), exponent 0x7FFF (infinity or NaN), a mantissa
 * whose discarded bits are nonzero (a fractional rate), and a value above
 * 2^32 - 1. What survives is an exact integer rate, and then the accepted-rate
 * list applies: 32,000, 44,100 and 48,000 Hz, the three §11.5 names. 44.1 and
 * 48 are native; 32 kHz is played by running the codec with the 8 MHz master
 * clock. Everything else is DEN_AIFF_BAD_RATE, because the firmware has no
 * rate converter (§11.15) and the sync converts it before the device sees it
 * (§7.7). The two refusals are deliberately different: a malformed 80-bit
 * number is not the same fact as a well-formed 96 kHz one, and the sync
 * should not have to guess which it is looking at.
 *
 * Scope, which is §11.3's and §11.6's rather than this module's ambition:
 * 16-bit PCM, one or two channels. A COMM with another depth or channel
 * count is refused by name; so is an SSND whose payload disagrees with
 * COMM's numSampleFrames, because there is no honest way to choose which of
 * the two numbers to believe.
 *
 * Gapless is the format's own (§11.8): COMM's numSampleFrames is the exact
 * sample count per channel, and the SSND payload must match it byte for byte.
 * There is no padding to trim and no encoder delay to undo.
 *
 * Errors it can actually return (§13.14): DEN_AIFF_MORE for a window that
 * ended early; DEN_AIFF_DONE when a finished input has nothing left; and the
 * named refusals below. There is no damaged-frame skip like FLAC's (§11.14):
 * PCM has no frame boundaries and no checksum, so a truncated SSND is
 * DEN_AIFF_BAD_TRUNCATED rather than a guess about which samples survived.
 *
 * Memory: one `den_aiff` is about 16 KiB, almost all of it the staged
 * interleaved block (4,096 frames of two 16-bit channels). The caller owns
 * the storage (§12.10: no heap), and the struct is in this header so the
 * caller can place it in an arena without asking this module for anything.
 */

#include <stdint.h>

/* The staged block, in sample frames. 4,096 is the slice the scheduler
 * already budgets for ALAC (§11.13), and it is a power of two so the frame
 * arithmetic is a shift — this module has no divide anywhere, because a
 * divide is a library call on this core (§1.2, §11.4). */
#define DEN_AIFF_MAX_BLOCK 4096u

/* The FORM header and the bounds on a COMM body. AIFF's COMM is 18 bytes;
 * the cap leaves room for writers that append private fields while keeping
 * the unit bounded. */
#define DEN_AIFF_HEADER 12u
#define DEN_AIFF_COMM_MIN 18u
#define DEN_AIFF_COMM_MAX 64u

/* Status of one feed call. Fixed-width values, not an enum: §13.7. */
#define DEN_AIFF_OK 0    /* progress: *consumed > 0 */
#define DEN_AIFF_MORE 1  /* the window ended inside a unit; grow it or finish */
#define DEN_AIFF_DONE 2  /* a finished input has nothing decodable left */

/* Named refusals. Any negative status is a refusal; the specific value says
 * which contract the file broke, because "unplayable" is a sync decision and
 * the sync needs the reason. */
#define DEN_AIFF_BAD (-1)            /* not an IFF FORM, or malformed */
#define DEN_AIFF_BAD_FORM (-2)       /* the form type is not AIFF (AIFC) */
#define DEN_AIFF_BAD_DEPTH (-3)      /* sample size is not 16 bits */
#define DEN_AIFF_BAD_CHANNELS (-4)   /* zero, or more than two, channels */
#define DEN_AIFF_BAD_RATE (-5)       /* an exact rate §11.5 has no clock for */
#define DEN_AIFF_BAD_EXTENDED (-6)   /* a rate that is not a finite integer */
#define DEN_AIFF_BAD_ORDER (-7)      /* SSND before COMM, or no samples at all */
#define DEN_AIFF_BAD_LENGTH (-8)     /* SSND disagrees with COMM, or is not PCM */
#define DEN_AIFF_BAD_TRUNCATED (-9)  /* the input ended inside a declared chunk */

typedef struct
{
    /* --- the stream, from FORM and COMM; valid once have_comm is set --- */
    uint32_t sample_rate;   /* Hz; one of 32000, 44100, 48000 */
    uint32_t total_samples; /* per channel, COMM's numSampleFrames */
    uint32_t data_bytes;    /* SSND's sample bytes, the offset excluded */
    uint32_t data_left;     /* sample bytes not yet staged */
    uint32_t form_size;     /* the header's size field, for diagnostics */
    uint32_t chunks_skipped; /* chunks walked past, for diagnostics */
    uint64_t skipped_bytes;  /* their body bytes, pads excluded */
    uint32_t block_frames;   /* frames staged in pair[] */
    uint32_t block_offset;   /* frames of that block already pulled */
    uint16_t channels;       /* 1 or 2; anything else was refused */
    uint16_t bps;            /* bits per sample; 16, or the file was refused */
    uint8_t frame_shift;     /* log2(bytes per frame): 1 mono, 2 stereo */
    uint8_t state;           /* the feed state machine's position */
    uint8_t finished;        /* den_aiff_finish() was called */
    uint8_t has_block;       /* frames are staged; pull before feeding again */
    uint8_t have_comm;       /* a COMM chunk was accepted */
    uint8_t data_started;    /* an SSND chunk was accepted */
    uint64_t skip_left;      /* bytes left in the chunk or offset being skipped */
    uint32_t comm_size;      /* the COMM body waiting to be parsed */
    uint32_t ssnd_size;      /* the SSND size from its header */

    /* --- the staged block, already in the device's interleaved order.
     *     mono duplicates its sample into both slots, as pull does for FLAC
     *     and ALAC, so the consumer never has a channel-count branch. --- */
    int16_t pair[2u * DEN_AIFF_MAX_BLOCK];
} den_aiff;

/* A fresh decoder at the start of a file. Idempotent: a second call on the
 * same struct is the same as the first. NULL is survivable and does nothing. */
void den_aiff_init(den_aiff *a);

/* Offers `len` bytes starting at `bytes` — the file from the current position
 * onward — and consumes from the front. Always sets `*consumed` (to 0 when
 * nothing is safe to drop; NULL `consumed` is a caller bug and is reported
 * as DEN_AIFF_BAD without touching the decoder).
 *
 * Returns DEN_AIFF_OK for progress (a header, a skipped slice, a COMM body,
 * the SSND offset, or one staged block — check `has_block`), DEN_AIFF_MORE
 * when the window ended inside a unit, DEN_AIFF_DONE when a finished input is
 * exhausted, and one of the named refusals when the file is outside the
 * header's scope. One block at most is staged per call.
 *
 * The window is only read; the decoder copies the frames it stages into its
 * own interleaved block. A NULL window with a nonzero length is refused with
 * DEN_AIFF_BAD. */
int32_t den_aiff_feed(den_aiff *a, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed);

/* Declares that no more bytes exist. A window that the decoder kept asking
 * to grow is then judged as complete: a header, COMM body, SSND offset or
 * skipped chunk that is still short becomes DEN_AIFF_BAD_TRUNCATED, and an
 * SSND with bytes still owed becomes the same. Calling feed afterwards is
 * legal and sees the same window. */
void den_aiff_finish(den_aiff *a);

/* Writes the staged block as interleaved left/right 16-bit samples up to
 * `max_pairs`, and sets `*pairs`. A block larger than `max_pairs` stays
 * staged with its place kept in `block_offset`, so a small ring refills it
 * across calls. Returns 1 when anything was written, 0 when no block is
 * staged (or `max_pairs` is zero, which is a legal empty request, not an
 * error). A named refusal is reported by feed, never here: feed touches no
 * output, and pull writes only what an earlier feed staged. */
int32_t den_aiff_pull(den_aiff *a, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs);

#endif /* DEN_AIFF_H */
