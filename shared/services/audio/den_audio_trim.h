#ifndef DEN_AUDIO_TRIM_H
#define DEN_AUDIO_TRIM_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_audio_trim.h — §11.8's accounting: which frames of a stream are music.
 *
 * "No track boundary gets a silent gap that was not in the recording, and no
 * crossfade is inserted to disguise one." That sentence is arithmetic before it
 * is anything else, and this is the arithmetic: a stream of `total` frames has
 * `lead` frames at the head and `tail` frames at the end that are not music —
 * the encoder's own delay and padding, or, for the lossless formats, nothing at
 * all — and the frames in between are what a person is supposed to hear.
 *
 * The second half of §11.8 is the part that is easy to get wrong: "where the
 * data is absent, the person gets a short and honest silence". So absence is a
 * *state* here and not a zero. A stream whose timing is unknown reports
 * DEN_AUDIO_TIMING_ABSENT, keeps every frame it has, and trims nothing — the
 * device then plays the encoder's padding as the silence it is. What this module
 * will not do, and cannot be made to do, is fade the seam to hide it: there is
 * no fade in the file, and adding one would mean changing §11.8 rather than
 * calling it.
 *
 * The seam itself is the caller's: §11.8 makes it structural ("the end of a
 * track is never handled in isolation") because the decoder reads across the
 * boundary, so a chain that plays two tracks passes each track's frames through
 * its own trim and hands the results to one stream. test_trim.c does exactly
 * that with two synthetic tracks and proves the result is the two signals laid
 * end to end with nothing between them.
 *
 * Frames, not samples: one frame is one sample per channel, and the caller knows
 * how many channels it has. Nothing here multiplies by a channel count, so
 * nothing here can get it wrong.
 */

#include <stdint.h>

/* Whether the file told us where its music starts and ends. */
#define DEN_AUDIO_TIMING_ABSENT 0u
#define DEN_AUDIO_TIMING_EXACT  1u

/* What a container or a header says about one stream. All three numbers are
 * frames. For FLAC, ALAC, WAV and AIFF `lead` and `tail` are zero and `total` is
 * the format's own sample count; for MP3 they come from the LAME tag or the Xing
 * header; for AAC-LC from the container's timing tables. Where none of that is
 * present, `timing` is ABSENT and the other three are ignored. */
typedef struct
{
    uint32_t total;
    uint32_t lead;
    uint32_t tail;
    uint8_t  timing;
} den_audio_span;

/* The cursor over one stream. `position` counts stream frames consumed, so it
 * advances by the size of every block whether the block contained music or not:
 * a caller that skips a block would leave the cursor behind the decoder. */
typedef struct
{
    uint32_t start;    /* the first frame of music: the lead, once clamped */
    uint32_t keep;     /* frames of music in the stream */
    uint32_t position; /* frames of the stream consumed so far */
    uint8_t  timing;
    uint8_t  clamped;  /* the tags claimed more than the stream holds */
} den_audio_trim;

/* Returns 1 when the span was usable and 0 for a NULL pointer — the only failure
 * this module has, because a caller bug is not a device condition (§3.1.2: this
 * module takes no side in shared/core's three competing error headers).
 *
 * A span whose lead and tail together exceed its total is a corrupt tag, not a
 * reason to play nothing: it is clamped to "no music", the `clamped` flag is
 * set, and playing continues. §11.14's rule for a damaged stream is the same
 * shape — note it, do not stop the queue for it. */
int den_audio_trim_init(den_audio_trim *trim, const den_audio_span *span);

/* How many frames of a block of `frames` are music, and at which index inside
 * the block the music starts. The intersection is computed rather than assumed:
 * a block may lie entirely before the music, entirely inside it, entirely after
 * it, or straddle either edge, and all four happen in a real buffer.
 *
 * `first` is written only when the return value is not zero; with nothing to
 * emit it is left at zero, so a caller that ignores the return value emits
 * `count` frames from the front and still does not read past the block. */
uint32_t den_audio_trim_block(den_audio_trim *trim, uint32_t frames, uint32_t *first);

uint32_t den_audio_trim_keep(const den_audio_trim *trim);
uint32_t den_audio_trim_position(const den_audio_trim *trim);

/* True once the music of this stream has been passed. It says nothing about
 * whether the stream's tail padding has been seen; a caller that wants the next
 * track's first frame in the same buffer (§11.7) asks the decoder, not this. */
int den_audio_trim_done(const den_audio_trim *trim);

#endif /* DEN_AUDIO_TRIM_H */
