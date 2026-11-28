#ifndef DEN_AAC_H
#define DEN_AAC_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_aac.h — an AAC-LC decoder that is fed and produces, and nothing else.
 *
 * §11.3 puts AAC-LC sixth among the six formats, with "fixed point" as its
 * arithmetic and "only with the container's timing tables" as its gapless
 * answer. §12.5 names the decoders as the one place Rockbox's code is
 * carried; Rockbox's AAC path is fixed-point FAAD2 in
 * lib/rbcodec/codecs/libfaad/, driven by lib/rbcodec/codecs/aac.c. This
 * module is a port of that path — upstream master be8d9fe1, the same commit
 * den_alac.c and den_mp3.c record — and den_aac.c carries the file-by-file
 * provenance, the pinned SHA-256 list and every deviation.
 *
 * The seam is den_alac.h's, because §11.13 makes every decoder a thing that
 * runs in bounded slices and hands the CPU back:
 *
 *     den_aac_init    once per track
 *     den_aac_feed    bytes in, from a window the caller owns and grows
 *     den_aac_finish  no more bytes exist
 *     den_aac_pull    interleaved 16-bit left/right out, one frame at a time
 *
 * The decoder never reads a disk and never allocates (§12.10: the caller
 * owns the whole struct). It holds no lock and keeps no timer. The feeding
 * contract is den_alac.h's: feed looks at a window, consumes from the front
 * and reports the drop through `*consumed`; a unit is atomic. `DEN_AAC_MORE`
 * means the window ended inside a unit; when the file has no more bytes the
 * caller calls `den_aac_finish` and feeds the same window again.
 *
 * Two containers, one arithmetic:
 *
 *   - .m4a is den_m4a.h's atom walk: the `mp4a`/`esds` AudioSpecificConfig,
 *     the sample tables and iTunSMPB. One packet is one raw_data_block.
 *   - A raw .aac stream is ADTS: a seven- or nine-byte header and one
 *     raw_data_block per frame, found by the 12-bit sync word.
 *
 * Gapless (§11.8) is the container's timing, not a fade: .m4a files carry
 * iTunSMPB's encoder delay and valid sample count, so the first `priming`
 * decoded samples are dropped and `pull` stops after the valid window. ADTS
 * has no such record, so a raw stream is played as decoded — the short,
 * honest silence §11.8 prefers to a lie. The decoded samples are upstream's
 * own; the trim only chooses which of them to hand out.
 *
 * Scope, which is §11.3's and §11.5's rather than this module's ambition:
 * AAC-LC (object type 2), mono or stereo, at 32,000, 44,100 or 48,000 Hz.
 * HE-AAC (object type 5 or 29) is refused by name — it is the one profile
 * §11.3 refuses explicitly — and Main, SSR, LTP, LD, a fourth rate and a
 * third channel each have their own refusal. Anything the sync cannot make
 * fit is decided there, not discovered mid-album.
 *
 * Errors it can actually return (§13.14): DEN_AAC_MORE for a window that
 * ended early; DEN_AAC_DONE when a finished input has nothing decodable
 * left; and the negative refusals below. A damaged FRAME is none of those:
 * it is skipped by the container's own boundary (stsz for .m4a, the ADTS
 * frame length for a stream), counted in `bad_frames`, and playback
 * continues at the next packet (§11.14). A sync scan that has to skip bytes
 * to find the next ADTS header counts as one bad frame.
 *
 * Memory: one `den_aac` is about 174 KiB, almost all of it den_m4a's bounded
 * packet-size table and the packet copy, plus this decoder's 17 KiB of
 * caller-owned FAAD state. The carried library also keeps about 63 KiB of
 * file-scope scratch (its two element contexts, the transform buffer, the
 * spectral arrays and the 2 KiB bit-reader copy), because upstream declares
 * those at file scope and one stream is active at a time. That is static
 * storage, not heap: §12.10's no-allocator rule holds. The internal state is
 * an opaque, aligned byte arena in this header so the caller can place it
 * without including the carried library's types.
 */

#include <stdint.h>
#include "den_m4a.h"

/* One AAC-LC frame is 1,024 samples per channel. */
#define DEN_AAC_MAX_SAMPLES 1024u

/* FAAD's bit reader copies each packet into a 2,048-byte buffer and needs
 * twelve bytes of headroom, so a packet larger than 2,036 bytes is outside
 * the carried path. The .m4a walk allows ALAC's larger packets; this module
 * refuses an AAC packet above this cap by counting it as a bad frame. */
#define DEN_AAC_MAX_PACKET 2036u

/* An opaque arena for the carried decoder. den_aac.c refuses to compile if
 * sizeof(den_aac_impl) grows past it. */
#define DEN_AAC_STATE_BYTES 17408u

/* Status of one feed call. Fixed-width values, not an enum: §13.7. */
#define DEN_AAC_OK 0    /* progress: *consumed > 0 */
#define DEN_AAC_MORE 1  /* the window ended inside a unit; grow it or finish */
#define DEN_AAC_DONE 2  /* a finished input has nothing decodable left */

/* Named refusals. Any negative status is a refusal; the specific value says
 * which contract the file broke, because "unplayable" is a sync decision and
 * the sync needs the reason. */
#define DEN_AAC_BAD (-1)          /* not an AAC file, or damaged beyond a frame */
#define DEN_AAC_BAD_PROFILE (-2)  /* not AAC-LC (Main, SSR, LTP, LD) */
#define DEN_AAC_BAD_HEAAC (-3)    /* HE-AAC, refused by §11.3 */
#define DEN_AAC_BAD_RATE (-4)     /* not 32,000, 44,100 or 48,000 Hz */
#define DEN_AAC_BAD_CHANNELS (-5) /* not mono or stereo */
#define DEN_AAC_BAD_LAYOUT (-6)   /* bad .m4a atom/table, or no ADTS sync */
#define DEN_AAC_BAD_FRAME (-7)    /* a frame is larger than the carried cap */
#define DEN_AAC_BAD_CONFIG (-8)   /* no AudioSpecificConfig, or it is invalid */

typedef union
{
    uint64_t align;
    uint8_t bytes[DEN_AAC_STATE_BYTES];
} den_aac_state;

typedef struct
{
    /* --- the container walk, public for the same reason den_alac's is --- */
    den_m4a m4a;

    /* --- what the stream says --- */
    uint32_t sample_rate;    /* Hz; one of §11.5's three families */
    uint32_t total_samples;  /* gapless output count, or 0 when ADTS has none */
    uint32_t priming;        /* samples dropped before the first output */
    uint32_t samples_decoded;/* untrimmed samples decoded, per channel */
    uint32_t samples_out;    /* samples handed out, per channel */
    uint32_t frame_samples;  /* samples per channel in the staged window */
    uint32_t frame_offset;   /* samples of the staged window already pulled */
    uint32_t frame_skip;     /* source offset in the decoder's frame */
    uint32_t bad_frames;     /* frames refused since init, §11.14's counter */
    uint32_t packets;        /* packets seen in the container */
    uint16_t channels;       /* 1 or 2; anything else was refused */
    uint8_t has_frame;       /* a frame is staged; pull it before feeding */
    uint8_t finished;        /* den_aac_finish() was called */
    uint8_t state;           /* 0 at init; see the .c state machine */
    uint8_t is_adts;         /* the stream walk, not the .m4a walk */

    /* --- the carried decoder, opaque and caller-owned --- */
    den_aac_state impl;
} den_aac;

/* A fresh decoder at the start of a file. Idempotent; NULL is survivable. */
void den_aac_init(den_aac *a);

/* Offers `len` bytes from the current position and consumes from the front.
 * Always sets `*consumed` (NULL is a caller bug, refused with DEN_AAC_BAD).
 *
 * Returns DEN_AAC_OK for progress (an atom, a table slice, or one decoded
 * frame — check `has_frame`), DEN_AAC_MORE when the window ended inside a
 * unit, DEN_AAC_DONE when a finished input is exhausted, and one of the
 * named refusals. One frame at most is decoded per call.
 *
 * The window is only read; the .m4a walk copies its packet and FAAD copies
 * the packet it decodes, so the caller's buffer may move as soon as the call
 * returns. A NULL window with a nonzero length is refused with DEN_AAC_BAD. */
int32_t den_aac_feed(den_aac *a, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed);

/* Declares that no more bytes exist. A window that the decoder kept asking
 * to grow is then judged as complete. */
void den_aac_finish(den_aac *a);

/* Writes the staged frame as interleaved left/right 16-bit samples — a mono
 * stream writes its sample to both channels — up to `max_pairs` of them, and
 * sets `*pairs`. A frame larger than `max_pairs` stays staged with its place
 * kept in `frame_offset`. Returns 1 when anything was written, 0 when no
 * frame is staged (or `max_pairs` is zero, a legal empty request). */
int32_t den_aac_pull(den_aac *a, int16_t *out, uint32_t max_pairs,
                     uint32_t *pairs);

#endif /* DEN_AAC_H */
