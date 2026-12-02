#ifndef DEN_MP3_H
#define DEN_MP3_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_mp3.h — an MP3 (MPEG-1 Layer III) decoder that is fed and produces,
 * and nothing else.
 *
 * §11.3 puts MP3 fifth among the six formats with "fixed point" as its decode
 * arithmetic and "only with the encoder's own timing data" as its gapless
 * answer. §12.5 names the decoders as the one place where Rockbox's code is
 * carried rather than its knowledge, and Rockbox's MP3 path is libmad: the
 * library in lib/rbcodec/codecs/libmad/, driven by the codec entry in
 * lib/rbcodec/codecs/mpa.c. This module is a port of exactly that path —
 * upstream master be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf, the same commit
 * den_flac.c records — and den_mp3.c carries the file-by-file provenance and
 * every deviation.
 *
 * The seam is den_flac.h's, because §11.13 makes every decoder a thing that
 * runs in bounded slices and hands the CPU back:
 *
 *     den_mp3_init    once per track
 *     den_mp3_feed    bytes in, from a window the caller owns and grows
 *     den_mp3_finish  no more bytes exist
 *     den_mp3_pull    interleaved 16-bit left/right out, one frame at a time
 *
 * The decoder never reads a disk and never pushes a ring (§11.13: "It is fed
 * and it produces"). It holds no lock, keeps no timer, and allocates nothing.
 *
 * The feeding contract is den_decode.h's, stated once there: a feed looks at a
 * window, consumes whole units from the front and reports the drop through
 * `*consumed`; `DEN_MP3_MORE` means the window ended inside a unit; a feed
 * with a frame already staged returns DEN_MP3_STAGED, so pull first; and when the
 * file has
 * no more bytes `den_mp3_finish` is called and the same window is offered
 * again. This module's atomic units are a frame header, a Xing/Info header
 * frame and one decoded frame.
 *
 * Bounded work per call: one frame header, one Xing/Info header frame, or one
 * decoded frame of 1,152 samples. A resync scans at most DEN_MP3_RESYNC_CHUNK
 * bytes per call. The frame is the unit of yielding, not the track (§11.13).
 *
 * Gapless (§11.8) is the LAME tag's: a Xing or Info header frame carries the
 * encoder's delay and padding, the feed turns them into the sample window the
 * file really holds (`lead_skip`, `tail_skip`, and `total_samples` when the
 * header also declares the frame count), and `pull` hands out that window and
 * nothing else. The arithmetic is the one Rockbox's metadata parser and
 * mp3.c use: the encoder delay is `delay + 529` samples, the padding is
 * `padding - 529` samples, and 529 is the layer III decoder latency. A file
 * with no timing data is played as decoded: §11.8's "short and honest
 * silence" rather than a fade.
 *
 * Scope, which is §11.3's and §11.5's rather than this module's ambition:
 * MPEG-1 Layer III at 32,000, 44,100 or 48,000 Hz, mono or stereo, at any of
 * the fourteen MPEG-1 Layer III bitrates. Everything else is refused by name:
 * Layers I and II (there is no decoder for them here), the MPEG-2/2.5 rates
 * (16,000 Hz and below; the codec has no clock for them, §11.5), free-format
 * bitrate (a frame length cannot be bounded), and a header that is not MPEG-1
 * Layer III at all. A file outside this scope is decided at sync (§11.3), not
 * discovered mid-album.
 *
 * Errors it can actually return (§13.14): DEN_MP3_MORE for a window that
 * ended early; DEN_MP3_DONE when a finished input has nothing decodable left,
 * or when the declared sample window has been handed out; and the named
 * refusals below; and DEN_MP3_STAGED — not a refusal — when a feed arrives
 * with a frame still staged, which is the caller's bug (den_decode.h). A
 * damaged FRAME is none of those: it is skipped, counted in
 * `bad_frames`, and playback continues around it, per §11.14. A stream's
 * reservoir may make the frame after the damage differ from the clean decode;
 * the test measures where it reconverges rather than pretending it did not.
 * A trailing ID3v1 or APE tag is not damage and is not counted: a refused
 * header only becomes a lost frame when a later frame decodes.
 *
 * Memory: one `den_mp3` is about 43 KiB — the two synthesis buffers (13.8 KiB),
 * the polyphase filterbank (4 KiB), the PCM frame (9 KiB), the main_data
 * reservoir (2.5 KiB), the LAME padding holdback (7 KiB), the input copy and
 * the output staging. The caller owns the storage (§12.10: no heap), and the
 * struct is in this header so the caller can place it in an arena without
 * asking this module for anything. The carried decoder's own fields are an
 * opaque, aligned byte arena here, so libmad's names, types and macros stay in
 * den_mp3.c where §13.7's boundary does not have to defend them.
 */

#include <stdint.h>
#include "den_decode.h"

/* The largest MPEG-1 Layer III frame: 320 kbit/s at 32 kHz is 1,440 bytes,
 * plus the padding slot. The carried decoder sizes its private input copy from
 * it; the number is public because it is the bound a window must offer. */
#define DEN_MP3_MAX_FRAME 1441u

/* Samples per channel in one MPEG-1 Layer III frame. */
#define DEN_MP3_MAX_SAMPLES 1152u

/* The largest end padding a LAME tag may declare is 2,304 samples; after the
 * 529-sample decoder latency the holdback is at most 1,775. */
#define DEN_MP3_HOLD_MAX 1775u

/* How far a resync scans in one feed call before it yields (§11.13). */
#define DEN_MP3_RESYNC_CHUNK 2048u

/* Status of one feed call, in the seam's one vocabulary (den_decode.h). */
#define DEN_MP3_OK DEN_DEC_OK       /* progress: *consumed > 0 */
#define DEN_MP3_MORE DEN_DEC_MORE   /* the window ended inside a unit */
#define DEN_MP3_DONE DEN_DEC_DONE   /* the input, or the declared window, ended */
#define DEN_MP3_BAD_HEADER DEN_DEC_REFUSED /* no usable header: the stream is refused */

/* Not a refusal: a feed arrived while a unit was staged and not drained,
 * which is the caller's bug (den_decode.h). */
#define DEN_MP3_STAGED DEN_DEC_STAGED

/* Named refusals, below the shared base. */
#define DEN_MP3_BAD_LAYER (-2)     /* Layer I or Layer II */
#define DEN_MP3_BAD_RATE (-3)      /* not 32,000, 44,100 or 48,000 Hz */
#define DEN_MP3_BAD_CHANNELS (-4)  /* not one or two channels */
#define DEN_MP3_BAD_BITRATE (-5)   /* forbidden index, or free format */
#define DEN_MP3_BAD_TRUNCATED (-6) /* an input that never held a whole frame */

/* The carried libmad decoder's own state is a private struct: libmad's names,
 * types and macros are not this module's contract (§13.7). It lives in this
 * opaque, aligned byte arena, sized for the host build where a pointer is eight
 * bytes; den_mp3.c refuses to compile if the struct outgrows it. The same
 * pattern den_aac.h uses. */
#define DEN_MP3_STATE_BYTES 43072u

typedef union
{
    uint64_t align;
    uint8_t bytes[DEN_MP3_STATE_BYTES];
} den_mp3_state;

typedef struct
{
    /* --- the stream; valid once the first audio frame is parsed --- */
    uint32_t sample_rate;   /* Hz; 32000, 44100 or 48000 */
    uint32_t total_samples; /* per channel; 0 when no timing data declares it */
    uint32_t bitrate;       /* bps of the first audio frame; diagnostics */
    uint32_t frames;        /* audio frames decoded */
    uint32_t bad_frames;    /* frames refused since init, §11.14's counter */
    uint32_t samples_out;   /* pairs handed out or staged; the total at EOF */
    uint32_t decoded_samples; /* samples the decoder has produced, lead in */
    uint32_t decoder_delay; /* LAME tag's raw delay, for diagnostics */
    uint32_t padding;       /* LAME tag's raw padding, for diagnostics */
    uint32_t lead_skip;     /* decoder_delay + 529 */
    uint32_t tail_skip;     /* padding - 529, or 0 */
    uint16_t channels;      /* 1 or 2 */
    uint8_t has_timing;     /* a LAME tag with usable delay/padding was read */
    uint8_t has_xing;       /* the first frame was a Xing/Info header frame */
    uint8_t total_declared; /* the Xing frame count gave total_samples */
    uint8_t state;          /* the feed state machine's position */
    uint8_t finished;       /* den_mp3_finish() was called */
    uint8_t has_frame;      /* a decoded frame is staged; pull it first */
    uint8_t resyncing;      /* the last frame header was refused, §11.14 */
    uint8_t pending_bad;    /* a refused header, counted once a frame survives */
    uint8_t complete;       /* the declared window has been handed out */
    uint8_t first_frame;    /* the next valid header is the file's first */
    uint32_t frame_samples; /* pairs staged in the impl's output */
    uint32_t frame_offset;  /* pairs of that frame already pulled */
    uint32_t hold_head;     /* the tail holdback ring's oldest slot */
    uint32_t hold_len;      /* pairs in the ring */
    uint32_t scan_left;     /* resync bytes still allowed this episode */
    uint64_t file_pos;      /* byte offset reached in input stream */
    uint64_t audio_start_offset; /* byte offset of first audio frame after Xing */

    /* --- the ported decoder's own state; read for diagnostics, never
     *     written by a caller. Opaque because its shape is libmad's. --- */
    den_mp3_state impl;
} den_mp3;

/* A fresh decoder at the start of a file. Idempotent: a second call on the
 * same struct is the same as the first. NULL is survivable and does nothing. */
void den_mp3_init(den_mp3 *m);

/* One feed under den_decode.h's contract. The unit is a frame header, a
 * Xing/Info header frame or one decoded frame; one frame at most is decoded
 * per call. DONE may come from a finished input or from the Xing frame count's
 * declared window; it never discards a staged frame, and a feed with one
 * staged returns DEN_MP3_STAGED. */
int32_t den_mp3_feed(den_mp3 *m, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed);

/* Declares that no more bytes exist. A frame that is still incomplete is then
 * judged: one that failed inside the stream is a damaged frame and is counted
 * and skipped (§11.14); an input that never held a complete frame is
 * DEN_MP3_BAD_TRUNCATED at the next feed. Calling feed afterwards is legal
 * and sees the same window. */
void den_mp3_finish(den_mp3 *m);

/* Writes the staged frame as interleaved left/right 16-bit samples — a mono
 * stream writes its sample to both channels — up to `max_pairs` of them, and
 * sets `*pairs`. A frame larger than `max_pairs` stays staged with its place
 * kept in `frame_offset`, so a small ring refills a frame across calls.
 * Returns 1 when anything was written, 0 when no frame is staged (or
 * `max_pairs` is zero, which is a legal empty request, not an error). A named
 * refusal is reported by feed, never here. */
int32_t den_mp3_pull(den_mp3 *m, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs);

/* Reset decoder/reservoir/synthesis state for caller-directed byte seeking
 * while keeping parsed header/duration fields. `target_sample` updates the
 * output position counters. Returns DEN_MP3_OK or DEN_MP3_BAD_HEADER. */
int32_t den_mp3_seek_reset(den_mp3 *m, uint32_t target_sample);

#endif /* DEN_MP3_H */
