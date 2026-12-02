/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_AUDIO_RG_H
#define DEN_AUDIO_RG_H

/*
 * den_audio_rg.h — §11.12 ReplayGain tag scanner and fixed-point dB->Q29.
 *
 * Pure integer arithmetic: no floats, no divides, no heap, no I/O (§11.4,
 * §12.10, §13.9). Scans ID3v2.3/v2.4 TXXX frames, FLAC Vorbis Comments, MP4
 * freeform `----` atoms, and RIFF WAV `id3 ` chunks within a caller-owned
 * header buffer. Converts decibel strings into the Q29 scalar expected by
 * den_audio_eq_set_replaygain().
 */

#include <stdint.h>

#define DEN_AUDIO_RG_UNITY_Q29 536870912
#define DEN_AUDIO_RG_MIN_Q29 33874264
#define DEN_AUDIO_RG_MAX_Q29 2137321597
#define DEN_AUDIO_RG_MIN_DB_X100 (-2400)
#define DEN_AUDIO_RG_MAX_DB_X100 1200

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

#endif /* DEN_AUDIO_RG_H */
