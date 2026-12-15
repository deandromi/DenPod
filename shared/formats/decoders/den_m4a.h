#ifndef DEN_M4A_H
#define DEN_M4A_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_m4a.h — the MPEG-4 audio container walk: one module, two codecs.
 *
 * §3.1.2 is the reason this file exists. The atom walk and the sample tables
 * (moov/trak/mdia/minf/stbl/stsd, stts, stsc, stco/co64, stsz), the sample
 * entry, the AudioSpecificConfig of an `esds` box and the iTunSMPB gapless
 * record were written once inside den_alac.c. AAC-LC in an .m4a needs exactly
 * the same walk, and a second copy would be two contracts that drift apart.
 * This module is that one walk, fed and bounded, and both decoders use it.
 *
 * The seam is the same four verbs as the decoders:
 *
 *     den_m4a_init    once per file
 *     den_m4a_feed    bytes in, one atom, one table slice or one packet out
 *     den_m4a_finish  no more bytes exist
 *
 * It never reads a disk and never allocates (§12.10: the caller owns the
 * struct). The feeding contract is den_decode.h's, moved down one level: a
 * feed looks at a window, consumes whole units from the front, reports the drop
 * through `*consumed`, and never leaves itself mid-unit. `DEN_M4A_MORE` means
 * the window ended inside a unit; when the file has no more bytes the caller
 * calls `den_m4a_finish` and feeds the same window again. A packet is atomic:
 * the container copies it into `packet[]` and advances by the sample-size
 * table, so a damaged packet is skipped without a resync scan.
 *
 * Layout, which is a scope decision rather than a limitation discovered
 * later: `moov` before `mdat` (the optimized layout CoreAudio's afconvert
 * and the sync write). A fed decoder cannot seek back to a table it has
 * passed, and guessing is worse than a refusal. 32-bit `stco` only; a `co64`
 * table is refused rather than truncated. Every table has a named cap above
 * it instead of an allocation.
 *
 * The codec is recognised from the sample entry: `alac` hands back the
 * 28-byte ALAC cookie, `mp4a` walks the nested `esds` descriptor and hands
 * back the AudioSpecificConfig. It does not interpret either beyond their
 * length; the two decoders own their own vocabulary.
 *
 * Gapless is the container's own (§11.8): stts gives the exact duration and
 * iTunSMPB, when present, carries the encoder's priming, its padding and the
 * valid sample count. The module exposes all three and picks `valid` as
 * `total_samples` when it is no larger than stts; a file without the tag
 * falls back to stts, which is exact for ALAC and honest for AAC (a short
 * silence rather than a fade).
 *
 * One fallback joins iTunSMPB, for AAC only: a single-entry edit list
 * (`elst`) in the audio trak, at normal rate, whose segment duration is in
 * the movie timescale, gives the valid count, and whose media time gives
 * the priming. It is exposed (`have_elst`, `elst_priming`, `elst_valid`)
 * only when every part of that reading is unambiguous: exactly one entry,
 * a non-empty segment, a non-negative media time, rate exactly 1.0, the
 * trak is the one whose sample entry was accepted, and the movie and
 * media timescales are equal, non-zero and the track's sample rate.
 * That equality is what lets the segment duration name samples directly;
 * a decoder may not divide (§11.4, §13.9), so any other timescale — even
 * movie and media agreeing with each other — refuses the fallback rather
 * than converting it. iTunSMPB, when present, still wins, and ALAC never
 * reads the fallback: its `total_samples` is exactly what it was.
 */

#include <stdint.h>
#include "den_decode.h"

/* The largest packet either codec can carry. ALAC's 16-bit stereo frame is
 * 16,384 bytes plus a header; AAC-LC at 320 kbit/s and 48 kHz is under 1 KiB,
 * and Rockbox's own FAAD byte buffer is 2,036. The cap leaves room for the
 * bit reader's bounded read-ahead. */
#define DEN_M4A_MAX_PACKET 20480u
#define DEN_M4A_INPUT_PADDING 8u
#define DEN_M4A_PACKET_BYTES (DEN_M4A_MAX_PACKET + DEN_M4A_INPUT_PADDING)

/* The bounded sample table: 65,536 packets is about 100 minutes of 44.1 kHz
 * ALAC in 4,096-sample frames, and about 25 minutes of AAC in 1,024-sample
 * frames. A longer file is refused at the table, not decoded halfway. */
#define DEN_M4A_MAX_PACKETS 65536u

/* Bounded container tables. CoreAudio writes one chunk, two stts entries and
 * one stsc entry; the caps leave room for files from other muxers. */
#define DEN_M4A_MAX_CHUNKS 1024u
#define DEN_M4A_MAX_STSC 64u
#define DEN_M4A_MAX_DEPTH 8u

/* The ALAC cookie is 28 bytes inside its box; an AudioSpecificConfig is two
 * bytes for every LC stream in use and the descriptor walk bounds it here. */
#define DEN_M4A_MAX_COOKIE 28u
#define DEN_M4A_MAX_CONFIG 64u

/* Status of one feed call, in the seam's one vocabulary (den_decode.h). */
#define DEN_M4A_OK DEN_DEC_OK       /* progress: *consumed > 0 */
#define DEN_M4A_MORE DEN_DEC_MORE   /* the window ended inside a unit */
#define DEN_M4A_DONE DEN_DEC_DONE   /* every packet in stsz has been handed out */
#define DEN_M4A_BAD DEN_DEC_REFUSED /* not an MPEG-4 audio file, or damaged */

/* Named refusals, below the shared base. */
#define DEN_M4A_BAD_LAYOUT (-2)   /* mdat before moov, bad table, no audio track */
#define DEN_M4A_BAD_PACKETS (-3)  /* more packets than DEN_M4A_MAX_PACKETS */
#define DEN_M4A_BAD_PACKET (-4)   /* a packet is larger than DEN_M4A_MAX_PACKET */
#define DEN_M4A_BAD_CODEC (-5)    /* no alac/mp4a entry, or two answers */
#define DEN_M4A_BAD_CONFIG (-6)   /* no cookie or AudioSpecificConfig */

#define DEN_M4A_CODEC_NONE 0u
#define DEN_M4A_CODEC_ALAC 1u
#define DEN_M4A_CODEC_AAC 2u

/* Bounded table work per feed call. A slice is a yield point (§11.13), not a
 * limit on the file: the caller simply feeds the same window again. */
#define DEN_M4A_STTS_SLICE 64u
#define DEN_M4A_STSC_SLICE 16u
#define DEN_M4A_STCO_SLICE 64u
#define DEN_M4A_STSZ_SLICE 128u

typedef struct
{
    /* --- what the container found --- */
    uint8_t codec;        /* DEN_M4A_CODEC_* */
    uint8_t channels;     /* from the ALAC cookie or the AAC config */
    uint8_t bps;          /* from the sample entry; 16 in scope */
    uint8_t finished;     /* den_m4a_finish() was called */
    uint8_t packet_ready; /* a packet is in packet[]; the next feed clears it */
    uint8_t have_cookie;  /* the 28-byte ALAC cookie is in cookie[] */
    uint8_t have_config;  /* the AudioSpecificConfig is in config[] */
    uint8_t have_stts;
    uint8_t have_stsc;
    uint8_t have_stco;
    uint8_t have_stsz;
    uint8_t have_smpb;
    uint8_t have_elst;      /* the qualifying single-entry edit list (AAC) */
    uint8_t trak_has_audio; /* the accepted sample entry is in this trak */
    uint8_t trak_elst_seen;
    uint8_t trak_elst_bad;  /* seen, but ambiguous or unsupported: no guess */
    uint8_t trak_media_seen;
    uint8_t want_smpb;
    uint8_t atom_depth;
    uint8_t seen_stbl;
    uint8_t audio_started;

    uint32_t sample_rate;    /* Hz, from the cookie or the config */
    uint32_t total_samples;  /* per channel, stts or iTunSMPB's valid count */
    uint32_t stts_total;     /* the duration table's count, before gapless */
    uint32_t smpb_priming;   /* iTunSMPB's encoder delay, samples */
    uint32_t smpb_padding;   /* iTunSMPB's end padding, samples */
    uint32_t smpb_valid;     /* iTunSMPB's valid sample count */
    uint32_t elst_priming;   /* edit list media time, when have_elst */
    uint32_t elst_valid;     /* edit list segment, media samples, when have_elst */
    uint32_t movie_timescale;/* mvhd timescale; 0 when unread or refused */
    uint32_t trak_media_ts;  /* current trak's mdhd timescale */
    uint64_t trak_elst_seg;  /* current trak's edit segment, movie timescale */
    int64_t trak_elst_media; /* current trak's edit media time, media timescale */
    uint32_t packet_count;   /* entries in stsz */
    uint32_t packet_index;   /* the next packet to hand out */
    uint32_t packet_bytes;   /* size of the packet in packet[] */
    uint32_t fixed_size;     /* stsz's constant packet size, or 0 */
    uint32_t config_len;     /* AudioSpecificConfig length, else 0 */

    /* --- feed state; read for diagnostics, never written by a caller --- */
    uint8_t state;           /* the feed state machine's position */
    uint64_t file_pos;       /* absolute offset of the window's first byte */
    uint64_t mdat_body;      /* absolute offset of the first packet byte */
    uint64_t mdat_end;       /* absolute end of the mdat atom */
    uint64_t skip_left;      /* bytes left in the atom being skipped */
    uint32_t table_left;     /* entries left in the table being parsed */
    uint32_t table_index;    /* entries already parsed */
    uint64_t table_sum;      /* stts's running sample total */
    uint64_t atom_end[DEN_M4A_MAX_DEPTH]; /* absolute end of each container */
    uint32_t chunk_index;    /* current chunk in stco */
    uint32_t chunk_count;
    uint32_t samples_in_chunk;
    uint32_t frame_in_chunk;

    /* --- bounded tables: stsc, stco/co64 and stsz --- */
    uint32_t stsc_first[DEN_M4A_MAX_STSC];
    uint32_t stsc_samples[DEN_M4A_MAX_STSC];
    uint32_t stsc_count;
    uint64_t chunk_offset[DEN_M4A_MAX_CHUNKS];
    uint16_t packet_sizes[DEN_M4A_MAX_PACKETS];

    /* --- the two codec records the walk hands back --- */
    uint8_t cookie[DEN_M4A_MAX_COOKIE];
    uint8_t config[DEN_M4A_MAX_CONFIG];

    /* --- the packet the container hands up, with its read-ahead padding --- */
    uint8_t packet[DEN_M4A_PACKET_BYTES];
} den_m4a;

/* A fresh walk at the start of a file. Idempotent; NULL is survivable. */
void den_m4a_init(den_m4a *m);

/* Returns 1 when the window begins with an atom header this walk can read: at
 * least eight bytes, a 32-bit size of at least eight, and four printable type
 * bytes. This is the sniff a caller uses to tell an MPEG-4 file from a raw
 * stream; it is deliberately shallow (it does not validate the atom body) and
 * reads nothing. A NULL window, or one shorter than eight bytes, answers 0. */
int den_m4a_probe(const uint8_t *bytes, uint32_t len);

/* One feed under den_decode.h's contract, one level down. The unit is an atom,
 * a table slice or one packet (`packet_ready` and `packet_bytes`). The packet
 * is copied into the struct, so the caller's window may move as soon as the
 * call returns. */
int32_t den_m4a_feed(den_m4a *m, const uint8_t *bytes, uint32_t len,
                     uint32_t *consumed);

/* Declares that no more bytes exist. A window that the walk kept asking to
 * grow is then judged as complete. */
void den_m4a_finish(den_m4a *m);

/* Reposition the container cursor to `target_packet` (clamped to
 * `packet_count`) using parsed `stco`/`stsc`/`stsz` tables, returning the
 * exact file byte offset in `*out_file_offset`. */
int32_t den_m4a_seek_packet(den_m4a *m, uint32_t target_packet,
                            uint64_t *out_file_offset);

#endif /* DEN_M4A_H */
