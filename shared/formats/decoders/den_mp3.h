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
 * The feeding contract, stated once because it is the part a caller can get
 * wrong: `den_mp3_feed` looks at a WINDOW — `len` bytes starting at `bytes`,
 * which is the file from the current position onward. It consumes from the
 * front and reports the drop through `*consumed`; the caller slides its
 * window by that amount. A frame is atomic: it is either fully consumed or
 * not at all, so a call never leaves the decoder mid-frame. `DEN_MP3_MORE`
 * means "the window ended inside a unit" — the caller either feeds a longer
 * window from the new offset, or, when the file has no more bytes, calls
 * `den_mp3_finish` and feeds the same window again.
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
 * refusals below. A damaged FRAME is none of those: it is skipped, counted in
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
 * asking this module for anything.
 */

#include <stdint.h>

/* The largest MPEG-1 Layer III frame: 320 kbit/s at 32 kHz is 1,440 bytes,
 * plus the padding slot. 1,441 is also the bound the input copy is sized to,
 * and eight guard bytes follow it for libmad's 32-bit bit reader. */
#define DEN_MP3_MAX_FRAME 1441u
#define DEN_MP3_INPUT_PADDING 8u
#define DEN_MP3_INPUT_BYTES (DEN_MP3_MAX_FRAME + DEN_MP3_INPUT_PADDING)

/* libmad's main_data reservoir: 511 bytes of back-pointer, the largest
 * Layer III part3, and the guard. */
#define DEN_MP3_MDLEN (511u + 2048u + 8u)

/* Samples per channel in one MPEG-1 Layer III frame. */
#define DEN_MP3_MAX_SAMPLES 1152u

/* The largest end padding a LAME tag may declare is 2,304 samples; after the
 * 529-sample decoder latency the holdback is at most 1,775. One extra slot so
 * the ring never has to distinguish full from empty. */
#define DEN_MP3_HOLD_MAX 1775u
#define DEN_MP3_HOLD_SLOTS (DEN_MP3_HOLD_MAX + 1u)

/* How far a resync scans in one feed call before it yields (§11.13). */
#define DEN_MP3_RESYNC_CHUNK 2048u

/* Status of one feed call. Fixed-width values, not an enum: §13.7. */
#define DEN_MP3_OK 0    /* progress: *consumed > 0 */
#define DEN_MP3_MORE 1  /* the window ended inside a unit; grow it or finish */
#define DEN_MP3_DONE 2  /* a finished input has nothing decodable left */

/* Named refusals. Any negative status is a refusal; the specific value says
 * which contract the file broke, because "unplayable" is a sync decision and
 * the sync needs the reason. */
#define DEN_MP3_BAD_HEADER (-1)    /* no sync word, or a reserved header field */
#define DEN_MP3_BAD_LAYER (-2)     /* Layer I or Layer II */
#define DEN_MP3_BAD_RATE (-3)      /* not 32,000, 44,100 or 48,000 Hz */
#define DEN_MP3_BAD_CHANNELS (-4)  /* not one or two channels */
#define DEN_MP3_BAD_BITRATE (-5)   /* forbidden index, or free format */
#define DEN_MP3_BAD_TRUNCATED (-6) /* a finished input inside the first frame */

/* --- libmad's types, carried because the struct below is caller-owned -----
 * These are the upstream shapes with the upstream names prefixed; nothing
 * outside den_mp3.c is meant to touch them. The names are `den_mad_` rather
 * than `den_` because they are the ported library, not this repository's
 * contract. */

typedef int32_t den_mad_fixed_t;
typedef int32_t den_mad_fixed64hi_t;
typedef int32_t den_mad_fixed64lo_t;
typedef int64_t den_mad_fixed64_t;

struct den_mad_bitptr
{
    uint32_t *ptr;
    uint32_t readbit;
};

/* An enum that crosses an interface is a compiler choice (§13.7), and this
 * struct is in the header, so the vocabulary is a fixed-width type and named
 * constants: the same values, with a width the caller can see. */
typedef int32_t den_mad_error;
#define DENMAD_ERROR_NONE 0x0000
#define DENMAD_ERROR_BUFLEN 0x0001
#define DENMAD_ERROR_BUFPTR 0x0002
#define DENMAD_ERROR_NOMEM 0x0031
#define DENMAD_ERROR_LOSTSYNC 0x0101
#define DENMAD_ERROR_BADLAYER 0x0102
#define DENMAD_ERROR_BADBITRATE 0x0103
#define DENMAD_ERROR_BADSAMPLERATE 0x0104
#define DENMAD_ERROR_BADEMPHASIS 0x0105
#define DENMAD_ERROR_BADCRC 0x0201
#define DENMAD_ERROR_BADBITALLOC 0x0211
#define DENMAD_ERROR_BADSCALEFACTOR 0x0221
#define DENMAD_ERROR_BADMODE 0x0222
#define DENMAD_ERROR_BADFRAMELEN 0x0231
#define DENMAD_ERROR_BADBIGVALUES 0x0232
#define DENMAD_ERROR_BADBLOCKTYPE 0x0233
#define DENMAD_ERROR_BADSCFSI 0x0234
#define DENMAD_ERROR_BADDATAPTR 0x0235
#define DENMAD_ERROR_BADPART3LEN 0x0236
#define DENMAD_ERROR_BADHUFFTABLE 0x0237
#define DENMAD_ERROR_BADHUFFDATA 0x0238
#define DENMAD_ERROR_BADSTEREO 0x0239

typedef int32_t den_mad_layer;
#define DENMAD_LAYER_I 1
#define DENMAD_LAYER_II 2
#define DENMAD_LAYER_III 3

typedef int32_t den_mad_mode;
#define DENMAD_MODE_SINGLE_CHANNEL 0
#define DENMAD_MODE_DUAL_CHANNEL 1
#define DENMAD_MODE_JOINT_STEREO 2
#define DENMAD_MODE_STEREO 3

typedef int32_t den_mad_emphasis;
#define DENMAD_EMPHASIS_NONE 0
#define DENMAD_EMPHASIS_50_15_US 1
#define DENMAD_EMPHASIS_RESERVED 2
#define DENMAD_EMPHASIS_CCITT_J_17 3

struct den_mad_stream
{
    unsigned char const *buffer;
    unsigned char const *bufend;
    int sync;
    unsigned long freerate;
    unsigned char const *this_frame;
    unsigned char const *next_frame;
    struct den_mad_bitptr ptr;
    struct den_mad_bitptr anc_ptr;
    unsigned int anc_bitlen;
    unsigned char (*main_data)[DEN_MP3_MDLEN];
    unsigned int md_len;
    int options;
    den_mad_error error;
};

struct den_mad_header
{
    den_mad_layer layer;
    den_mad_mode mode;
    unsigned int mode_extension;
    den_mad_emphasis emphasis;
    unsigned long bitrate;
    unsigned int samplerate;
    unsigned short crc_check;
    unsigned short crc_target;
    int flags;
    int private_bits;
};

struct den_mad_frame
{
    struct den_mad_header header;
    int options;
    den_mad_fixed_t (*sbsample)[2][36][32];
    den_mad_fixed_t (*sbsample_prev)[2][36][32];
    den_mad_fixed_t (*overlap)[2][32][18];
};

struct den_mad_pcm
{
    unsigned int samplerate;
    unsigned short channels;
    unsigned short length;
    den_mad_fixed_t samples[2][DEN_MP3_MAX_SAMPLES];
};

struct den_mad_synth
{
    den_mad_fixed_t filter[2][2][2][16][8];
    unsigned int phase;
    struct den_mad_pcm pcm;
};

/* The feed state machine. */
#define DEN_MP3_S_SCAN 0u
#define DEN_MP3_S_FRAME 1u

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
    uint32_t frame_samples; /* pairs staged in out[] */
    uint32_t frame_offset;  /* pairs of that frame already pulled */
    uint32_t hold_head;     /* the tail holdback ring's oldest slot */
    uint32_t hold_len;      /* pairs in the ring */
    uint32_t scan_left;     /* resync bytes still allowed this episode */

    /* --- the ported decoder's own state; read for diagnostics, never
     *     written by a caller --- */
    struct den_mad_stream stream;
    struct den_mad_frame frame;
    struct den_mad_synth synth;
    den_mad_fixed_t sbsample[2][36][32];  /* frame.sbsample and _prev point here */
    den_mad_fixed_t overlap[2][32][18];
    unsigned char main_data[DEN_MP3_MDLEN];
    uint8_t in[DEN_MP3_INPUT_BYTES];

    /* --- the LAME padding holdback and the interleaved output staging --- */
    int16_t hold[2u * DEN_MP3_HOLD_SLOTS];
    int16_t out[2u * DEN_MP3_MAX_SAMPLES];
} den_mp3;

/* A fresh decoder at the start of a file. Idempotent: a second call on the
 * same struct is the same as the first. NULL is survivable and does nothing. */
void den_mp3_init(den_mp3 *m);

/* Offers `len` bytes starting at `bytes` — the file from the current position
 * onward — and consumes from the front. Always sets `*consumed` (to 0 when
 * nothing is safe to drop; NULL `consumed` is a caller bug and is reported as
 * DEN_MP3_BAD_HEADER without touching the decoder).
 *
 * Returns DEN_MP3_OK for progress (a header frame skipped, a resync slice, or
 * one decoded frame — check `has_frame`), DEN_MP3_MORE when the window ended
 * inside a unit, DEN_MP3_DONE when a finished input is exhausted or the
 * declared sample window has been handed out, and one of the named refusals
 * when the stream is outside the header's scope. One frame at most is decoded
 * per call. DONE does not discard a staged frame: pull may still return the
 * last pairs an earlier feed produced.
 *
 * The window is only read; the decoder copies the bytes it decodes into its
 * own padded buffer. A NULL window with a nonzero length is refused with
 * DEN_MP3_BAD_HEADER. Idempotent at the end: a DONE decoder consumes 0 and
 * stays DONE. */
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

#endif /* DEN_MP3_H */
