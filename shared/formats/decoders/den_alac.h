#ifndef DEN_ALAC_H
#define DEN_ALAC_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_alac.h — an ALAC decoder that is fed and produces, and nothing else.
 *
 * §12.5 names the decoders as the one place where Rockbox's code is carried
 * rather than its knowledge, and §11.3/§11.4 make ALAC the second lossless
 * integer format: "decoded exactly" is a byte comparison, not a tolerance.
 * This module is a port of Rockbox's reverse-engineered ALAC decoder
 * (lib/rbcodec/codecs/libalac/, upstream master be8d9fe1, head
 * d65530a075; see den_alac.c for the file-by-file provenance and every
 * deviation). The container walk that used to live here is now den_m4a.h,
 * one module shared with AAC-LC: §3.1.2 forbids a second copy of the atom
 * walk, and the extraction kept this file's behaviour identical. The licence
 * consequence is §12.5's own: the firmware is GPL-2.0-or-later, which
 * LICENSE already says.
 *
 * The seam to the rest of the player is the same four verbs as den_flac.h,
 * because §11.13 makes every decoder a thing that runs in bounded slices and
 * hands the CPU back:
 *
 *     den_alac_init    once per track
 *     den_alac_feed    bytes in, from a window the caller owns and grows
 *     den_alac_finish  no more bytes exist
 *     den_alac_pull    interleaved 16-bit left/right out, one frame at a time
 *
 * The decoder never reads a disk and never pushes a ring (§11.13: "It is fed
 * and it produces"). It holds no lock, keeps no timer, and allocates nothing.
 *
 * The feeding contract is den_decode.h's, stated once there: a feed looks at a
 * window, consumes whole units from the front and reports the drop through
 * `*consumed`; `DEN_ALAC_MORE` means the window ended inside a unit; a feed
 * with a frame already staged returns DEN_ALAC_STAGED, so pull first; and when the
 * file has
 * no more bytes `den_alac_finish` is called and the same window is offered
 * again. This module's atomic units are a metadata atom, a bounded table slice
 * and one ALAC frame. The frame is the unit of yielding, not the track
 * (§11.13).
 *
 * Bounded work per call: one atom header, one bounded table slice, or one
 * frame. A frame of the largest accepted stream is 4,096 samples, which is
 * the slice the scheduler budgets.
 *
 * The input is an MPEG-4 audio file (.m4a) with one ALAC track, in the
 * layout CoreAudio's afconvert writes: `moov` before `mdat` (the "optimized"
 * layout), the audio tables in `moov/trak/mdia/minf/stbl`, and the samples
 * in `mdat`. A file with `mdat` before `moov` is refused with
 * DEN_ALAC_BAD_LAYOUT rather than guessed at, because a fed decoder cannot
 * seek back to a table it has already passed; the sync writes the optimized
 * layout, so the device never sees the other one.
 *
 * Scope, which is §11.3's and §11.6's rather than this module's ambition:
 * 16-bit samples, one or two channels, ALAC frame length up to 4,096. A
 * cookie that declares another depth, more channels, a larger frame, a
 * non-ALAC sample entry, or a sample table too large for the bounded arrays
 * is refused with its own named error. Anything the sync cannot make fit is
 * decided there, not discovered mid-album (§11.3).
 *
 * Gapless (§11.8) is the format's own: the container's `stts` gives the exact
 * sample count, and the final ALAC frame is a PARTIAL frame whose header
 * says how many samples it really carries. `pull` never pads the last frame
 * to the block size and never fades it, so the track ends on its own sample.
 *
 * Errors it can actually return (§13.14): DEN_ALAC_MORE for a window that
 * ended early; DEN_ALAC_DONE when a finished input has nothing decodable
 * left; the negative refusals below when the *stream* is refused; and
 * DEN_ALAC_STAGED — not a refusal — when a feed arrives with a frame still
 * staged, which is the caller's bug (den_decode.h). A damaged FRAME is counted in
 * `bad_frames`; ALAC has no sync word and no frame CRC, so the decoder skips
 * the frame using the container's sample-size table and resumes at the next
 * frame. If that table is not trustworthy, playback stops rather than
 * inventing a boundary.
 *
 * Memory: one `den_alac` is about 190 KiB, almost all of it den_m4a's
 * bounded packet-size table (128 KiB, 65,536 packets), the container's chunk
 * map and the packet copy, plus this decoder's two decoded channels (32 KiB)
 * and its predictor tables. The caller owns the storage (§12.10: no heap),
 * and the struct is in this header so the caller can place it in an arena
 * without asking this module for anything.
 */

#include <stdint.h>
#include "den_decode.h"
#include "den_m4a.h"

/* ALAC's frame length is 4,096 samples in every encoder in use; Rockbox's
 * smallest-memory builds cap at the same number. A cookie above it is
 * refused. */
#define DEN_ALAC_MAX_BLOCK 4096u

/* The largest 16-bit stereo 4,096-sample frame is 16,384 bytes of samples
 * plus a header; the cap leaves room for that and for the bit reader's
 * bounded read-ahead. A cookie whose maxFrameBytes is larger is refused. */
#define DEN_ALAC_MAX_FRAME 20480u

/* The bounded sample table: 65,536 frames is about 100 minutes of 44.1 kHz
 * audio in 4,096-sample frames. A longer file is refused at the table, not
 * decoded halfway. */
#define DEN_ALAC_MAX_FRAMES 65536u

/* Status of one feed call, in the seam's one vocabulary (den_decode.h). */
#define DEN_ALAC_OK DEN_DEC_OK       /* progress: *consumed > 0 */
#define DEN_ALAC_MORE DEN_DEC_MORE   /* the window ended inside a unit */
#define DEN_ALAC_DONE DEN_DEC_DONE   /* a finished input is exhausted */
#define DEN_ALAC_BAD DEN_DEC_REFUSED /* the stream is refused: see the scope */

/* Not a refusal: a feed arrived while a unit was staged and not drained,
 * which is the caller's bug (den_decode.h). */
#define DEN_ALAC_STAGED DEN_DEC_STAGED

/* Named refusals, below the shared base. Any negative status is a refusal; the
 * specific value says which contract the file broke, because "unplayable" is a
 * sync decision and the sync needs the reason. */
#define DEN_ALAC_BAD_DEPTH (-2)    /* sample size is not 16 bits */
#define DEN_ALAC_BAD_CHANNELS (-3) /* more than two channels */
#define DEN_ALAC_BAD_BLOCK (-4)    /* frame length is 0 or above 4,096 */
#define DEN_ALAC_BAD_LAYOUT (-5)   /* mdat before moov, no ALAC track, bad table */
#define DEN_ALAC_BAD_FRAMES (-6)   /* more frames than DEN_ALAC_MAX_FRAMES */
#define DEN_ALAC_BAD_FRAME (-7)    /* a frame is larger than DEN_ALAC_MAX_FRAME */

typedef struct
{
    /* --- the container walk, shared with AAC-LC --- */
    den_m4a m4a;

    /* --- the stream, from the ALAC cookie --- */
    uint32_t sample_rate;    /* Hz; §11.5's native families are informational */
    uint32_t total_samples;  /* per channel, from stts or iTunSMPB; never 0 */
    uint32_t frame_length;   /* cookie's max samples per frame, <= 4,096 */
    uint16_t channels;       /* 1 or 2; anything else was refused */
    uint16_t bps;            /* bits per sample; 16, or the stream was refused */
    uint16_t rice_historymult;
    uint16_t rice_initialhistory;
    uint16_t rice_kmodifier;
    uint32_t max_frame_bytes; /* cookie's bound; <= DEN_ALAC_MAX_FRAME */
    uint32_t frames;          /* packets in stsz */
    uint32_t samples_decoded; /* samples already handed out, per channel */

    /* --- the frame waiting to be pulled --- */
    uint64_t frame_first_sample; /* sample number of decoded[?][0] */
    uint32_t frame_samples;      /* samples per channel in that frame */
    uint32_t frame_offset;       /* samples of the staged frame already pulled */
    uint32_t bad_frames;         /* frames refused since init, §11.14's counter */
    uint32_t weighted_frames;    /* stereo frames with interlacing_leftweight */
    uint32_t independent_frames; /* stereo frames without it */
    uint32_t mono_frames;
    uint32_t uncompressed_frames; /* frames with isnotcompressed set */
    uint32_t zero_runs;          /* compressed runs of zeros, the silence path */
    uint32_t size_mismatches;    /* frame bytes consumed != stsz; diagnostics */

    /* --- decoder state; read for diagnostics, never written by a caller --- */
    uint8_t state;      /* the wrapper's position; 0 at init */
    uint8_t finished;   /* den_alac_finish() was called */
    uint8_t has_frame;  /* a frame is staged; pull it before feeding again */
    uint8_t have_cookie;

    int16_t coef[2][32];     /* the predictor tables of the frame being decoded */

    /* --- the decoded frame, at the upstream 29-bit depth. den_alac_pull
     *     shifts down to 16 bits; nothing else needs the 29-bit convention.
     *     The packet it came from is den_m4a's padded copy. --- */
    int32_t decoded[2][DEN_ALAC_MAX_BLOCK];
} den_alac;

/* A fresh decoder at the start of a file. Idempotent: a second call on the
 * same struct is the same as the first. NULL is survivable and does nothing. */
void den_alac_init(den_alac *a);

/* One feed under den_decode.h's contract. The unit is a metadata atom, a
 * bounded table slice or one ALAC frame; one frame at most is decoded per
 * call. The window is only read: the decoder copies the packet it decodes
 * into its own padded buffer. The named refusals above are the stream's. */
int32_t den_alac_feed(den_alac *a, const uint8_t *bytes, uint32_t len,
                      uint32_t *consumed);

/* Declares that no more bytes exist. A window that the decoder kept asking
 * to grow is then judged as complete: a frame that still fails is a damaged
 * frame and is skipped, not waited for. Calling feed afterwards is legal and
 * sees the same window. */
void den_alac_finish(den_alac *a);

/* Writes the staged frame as interleaved left/right 16-bit samples — a mono
 * stream writes its sample to both channels — up to `max_pairs` of them, and
 * sets `*pairs`. A frame larger than `max_pairs` stays staged with its place
 * kept in `frame_offset`, so a small ring refills a frame across calls.
 * Returns 1 when anything was written, 0 when no frame is staged (or
 * `max_pairs` is zero, which is a legal empty request, not an error). */
int32_t den_alac_pull(den_alac *a, int16_t *out, uint32_t max_pairs,
                      uint32_t *pairs);

/* Seek to the packet containing `target_sample` (clamped to `total_samples`).
 * Returns the exact M4A byte offset in `*out_file_offset` and the first sample
 * index of that packet in `*out_actual_sample`. */
int32_t den_alac_seek(den_alac *a, uint32_t target_sample,
                      uint64_t *out_file_offset, uint32_t *out_actual_sample);

#endif /* DEN_ALAC_H */
