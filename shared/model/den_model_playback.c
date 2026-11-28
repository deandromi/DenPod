/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_model_playback.c — the clock of what is playing, and the person's two
 * settings.
 *
 * No floating point, no divide, no allocation, no state outside the struct
 * the caller holds (§12.10). The elapsed clock is one field and two guards,
 * because a clock that can wrap is a clock that can lie (§6.4's Prev rule
 * reads it). Whether a track is playing is not here: that is the queue's
 * count, and a second answer is a second thing to keep in step.
 */
#include "den_model_playback.h"

int den_model_playback_init(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->elapsed_ms = 0u;
    playback->shuffle = 0u;
    playback->repeat = DEN_MODEL_REPEAT_OFF;
    return 1;
}

int den_model_playback_start(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    /* A new row in the queue begins: the old track's clock does not follow it
     * in. shuffle and repeat are the person's and are untouched (§3.6). */
    playback->elapsed_ms = 0u;
    return 1;
}

int den_model_playback_stop(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->elapsed_ms = 0u;
    /* shuffle and repeat survive the stop (§3.6). */
    return 1;
}

int den_model_playback_advance(den_model_playback *playback, uint32_t ms)
{
    if (playback == 0)
    {
        return 0;
    }
    if (playback->elapsed_ms > (UINT32_MAX - ms))
    {
        /* Saturate, never wrap: a wrapped clock answers "just started"
         * (§6.4's three-second rule) at the top of its range, and the honest
         * statement at forty-nine days is that the clock is full. */
        playback->elapsed_ms = UINT32_MAX;
    }
    else
    {
        playback->elapsed_ms = playback->elapsed_ms + ms;
    }
    return 1;
}

uint32_t den_model_playback_elapsed(const den_model_playback *playback)
{
    return (playback == 0) ? 0u : playback->elapsed_ms;
}

int den_model_playback_seek(den_model_playback *playback, uint32_t ms)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->elapsed_ms = ms;
    return 1;
}

int den_model_playback_set_shuffle(den_model_playback *playback, uint8_t on)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->shuffle = (on != 0u) ? 1u : 0u;
    return 1;
}

int den_model_playback_shuffle(const den_model_playback *playback)
{
    return (playback == 0) ? 0 : (int)playback->shuffle;
}

int den_model_playback_set_repeat(den_model_playback *playback,
                                  den_model_repeat repeat)
{
    if (playback == 0)
    {
        return 0;
    }
    if ((repeat != DEN_MODEL_REPEAT_OFF) && (repeat != DEN_MODEL_REPEAT_ONE) &&
        (repeat != DEN_MODEL_REPEAT_ALL))
    {
        return 0; /* a fourth word is not one the screen can draw */
    }
    playback->repeat = repeat;
    return 1;
}

den_model_repeat den_model_playback_repeat(const den_model_playback *playback)
{
    return (playback == 0) ? DEN_MODEL_REPEAT_OFF : playback->repeat;
}
