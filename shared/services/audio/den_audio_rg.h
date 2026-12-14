/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_AUDIO_RG_H
#define DEN_AUDIO_RG_H

/*
 * den_audio_rg.h — §11.12 ReplayGain tag scanner and fixed-point dB->Q29.
 *
 * Pure integer arithmetic: no floats, no divides, no heap, no I/O (§11.4,
 * §12.10, §13.9). Scans ID3v2.3/v2.4 TXXX frames, FLAC Vorbis Comments, MP4
 * freeform `----` atoms, and RIFF WAV `id3 ` chunks within a caller-owned
 * header buffer, or through a caller-owned bounded read callback when the
 * metadata extends past the first window. Converts decibel strings into the
 * Q29 scalar expected by den_audio_eq_set_replaygain().
 */

#include <stdint.h>

#define DEN_AUDIO_RG_UNITY_Q29 536870912
#define DEN_AUDIO_RG_MIN_Q29 33874264
#define DEN_AUDIO_RG_MAX_Q29 2137321597
#define DEN_AUDIO_RG_MIN_DB_X100 (-2400)
#define DEN_AUDIO_RG_MAX_DB_X100 1200

/* Bounds for the extra stream scan that reaches tags behind large cover art
 * or padding: at most 1 MiB from the start of the file and at most 1024 read
 * calls. Only container headers and small tag bodies are read, so a huge
 * picture block is skipped without reading it. */
#define DEN_AUDIO_RG_SCAN_LIMIT_BYTES (1024u * 1024u)
#define DEN_AUDIO_RG_SCAN_MAX_READS 1024u
#define DEN_AUDIO_RG_SCRATCH_MIN 64u

typedef struct
{
    uint8_t has_track;
    uint8_t has_album;
    int32_t track_db_x100;
    int32_t album_db_x100;
    int32_t track_q29;
    int32_t album_q29;
} den_audio_rg;

void den_audio_rg_init(den_audio_rg *rg);

/* Convert a ReplayGain offset in hundredths of a decibel (-2400..+1200,
 * clamped) to Q29 linear gain (1.0 == 1 << 29) with zero floats/divides. */
int32_t den_audio_rg_db_x100_to_q29(int32_t db_x100);

/* Parse a ReplayGain dB string such as "-6.50 dB", "+1.25", "0 dB" into
 * `*out_db_x100` and `*out_q29`. Returns 1 on success, 0 on parse failure. */
int32_t den_audio_rg_parse_db(const char *text, uint32_t len,
                              int32_t *out_db_x100, int32_t *out_q29);

/* Scan a header/tag buffer for REPLAYGAIN_TRACK_GAIN and REPLAYGAIN_ALBUM_GAIN
 * tags across ID3v2, FLAC VorbisComment, MP4 `----` atoms, and WAV `id3 `. */
void den_audio_rg_scan_header(const uint8_t *buf, uint32_t len,
                              den_audio_rg *out);

/* Random-access byte read in the same 0 = success, nonzero = failure form the
 * playback bridge's reader uses. `length` is small (a container header or tag
 * body), never a whole media block. */
typedef int (*den_audio_rg_read_fn)(void *context, uint64_t offset,
                                    void *buffer, uint32_t length);

/* Bounded extra scan for tags the first window could not reach. Walks the
 * container headers through `read` (ID3v2 frames, FLAC metadata blocks, WAV
 * chunks, MP4 atoms), skipping large bodies by offset and reading only small
 * TAG bodies into `scratch` (>= DEN_AUDIO_RG_SCRATCH_MIN bytes). Scans at most
 * `max_scan_bytes` from offset 0 and at most DEN_AUDIO_RG_SCAN_MAX_READS
 * reads; no heap, no divide, no float. Adds any tags found to `out` without
 * clearing fields already set. Returns 1 when the scan ran, 0 for NULL
 * arguments, too-small scratch or a read failure. */
int32_t den_audio_rg_scan_stream(den_audio_rg *out, den_audio_rg_read_fn read,
                                 void *context, uint64_t file_length,
                                 uint32_t max_scan_bytes, uint8_t *scratch,
                                 uint32_t scratch_bytes);

/* 1 when the container metadata in this prefix may continue past `len` (an
 * ID3v2 tag, FLAC metadata block, WAV tag chunk or MP4 moov/atom extends
 * beyond the buffer), so the bounded stream scan is worth running; 0 when the
 * prefix's metadata is complete or the container is not recognised. */
int32_t den_audio_rg_header_needs_more(const uint8_t *buf, uint32_t len);

#endif /* DEN_AUDIO_RG_H */
