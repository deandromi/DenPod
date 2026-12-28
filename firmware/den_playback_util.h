/* den_playback_util.h — shared integer and text helpers for the playback
 * family. No floating point, no runtime divide: den_playback_udiv64 is the
 * shift/subtract divide §1.2 requires in the -nostdlib image. */

#ifndef DEN_PLAYBACK_UTIL_H_INCLUDED
#define DEN_PLAYBACK_UTIL_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

/* Inside the playback family: what this module gives its siblings. */

uint32_t den_playback_udiv64(uint64_t numerator, uint32_t denominator);

uint32_t den_playback_chunk_ms(uint32_t *rem_acc, uint32_t pairs,
                               uint32_t rate);

uint32_t den_playback_now_ms(void);

void den_playback_text(char *out, uint32_t capacity, const char *text);

void den_playback_time(char *out, uint32_t capacity, uint32_t ms);

void den_playback_track_of(char *out, uint32_t capacity, uint32_t n, uint32_t m);

uint32_t den_playback_decimal(char *out, uint32_t capacity,
                               uint32_t value);

#endif /* DEN_PLAYBACK_UTIL_H_INCLUDED */
