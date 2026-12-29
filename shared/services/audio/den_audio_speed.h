/* den_audio_speed.h — fixed-point stereo playback-rate conversion. */
#ifndef DEN_AUDIO_SPEED_H_INCLUDED
#define DEN_AUDIO_SPEED_H_INCLUDED

#include <stdint.h>

#define DEN_AUDIO_SPEED_UNITY 65536u
#define DEN_AUDIO_SPEED_LEVELS 5u

typedef struct den_audio_speed
{
    uint32_t step;
    uint32_t phase;
    int16_t previous[2];
    uint8_t has_previous;
} den_audio_speed;

/* Level 0 and unknown values select unity. Callers can bypass this
 * stage at unity and forward their original PCM buffer. */
uint32_t den_audio_speed_step(uint8_t level);
void den_audio_speed_init(den_audio_speed *speed, uint8_t level);

/* Return the number of interleaved stereo frames written and set consumed.
 * If output fills, pass the unconsumed suffix again on the next call. The
 * previous frame and fractional source phase carry across input buffers. */
uint32_t den_audio_speed_process(den_audio_speed *speed,
                                  const int16_t *input, uint32_t frames,
                                  int16_t *output, uint32_t capacity,
                                  uint32_t *consumed);

/* Emit any remaining output over the last source frame, held at its own
 * value. Call again if capacity was too small for the entire tail. */
uint32_t den_audio_speed_finish(den_audio_speed *speed, int16_t *output,
                                 uint32_t capacity);

#endif /* DEN_AUDIO_SPEED_H_INCLUDED */
