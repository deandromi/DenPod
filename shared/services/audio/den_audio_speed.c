/* den_audio_speed.c — Q16.16 source phase and linear interpolation. */
#include "den_audio_speed.h"

uint32_t den_audio_speed_step(uint8_t level)
{
    static const uint32_t steps[DEN_AUDIO_SPEED_LEVELS] = {
        DEN_AUDIO_SPEED_UNITY, 55706u, 75366u, 81920u, 98304u
    };
    return level < DEN_AUDIO_SPEED_LEVELS ? steps[level] : DEN_AUDIO_SPEED_UNITY;
}

void den_audio_speed_init(den_audio_speed *speed, uint8_t level)
{
    speed->step = den_audio_speed_step(level);
    speed->phase = 0u;
    speed->has_previous = 0u;
}

static int16_t interpolate(int16_t first, int16_t last, uint32_t phase)
{
    int32_t delta = (int32_t)last - first;
    uint32_t distance = (uint32_t)(delta < 0 ? -delta : delta);
    int32_t advance = (int32_t)((distance * phase) >> 16);

    return (int16_t)(first + (delta < 0 ? -advance : advance));
}

uint32_t den_audio_speed_process(den_audio_speed *speed,
                                  const int16_t *input, uint32_t frames,
                                  int16_t *output, uint32_t capacity,
                                  uint32_t *consumed)
{
    uint32_t in = 0u;
    uint32_t out = 0u;

    if (speed->step == DEN_AUDIO_SPEED_UNITY)
    {
        out = frames < capacity ? frames : capacity;
        for (uint32_t i = 0u; i < out * 2u; ++i)
            output[i] = input[i];
        *consumed = out;
        return out;
    }

    if (!speed->has_previous && frames != 0u)
    {
        speed->previous[0] = input[0];
        speed->previous[1] = input[1];
        speed->has_previous = 1u;
        ++in;
    }
    while (in < frames)
    {
        const int16_t *next = &input[in * 2u];
        if (speed->phase < DEN_AUDIO_SPEED_UNITY)
        {
            if (out == capacity)
                break;
            output[out * 2u] = interpolate(speed->previous[0], next[0], speed->phase);
            output[out * 2u + 1u] = interpolate(speed->previous[1], next[1], speed->phase);
            speed->phase += speed->step;
            ++out;
        }
        else
        {
            speed->phase -= DEN_AUDIO_SPEED_UNITY;
            speed->previous[0] = next[0];
            speed->previous[1] = next[1];
            ++in;
        }
    }
    *consumed = in;
    return out;
}

uint32_t den_audio_speed_finish(den_audio_speed *speed, int16_t *output,
                                 uint32_t capacity)
{
    uint32_t out = 0u;

    while (speed->has_previous && speed->phase < DEN_AUDIO_SPEED_UNITY && out < capacity)
    {
        output[out * 2u] = speed->previous[0];
        output[out * 2u + 1u] = speed->previous[1];
        speed->phase += speed->step;
        ++out;
    }
    if (speed->phase >= DEN_AUDIO_SPEED_UNITY)
        speed->has_previous = 0u;
    return out;
}
