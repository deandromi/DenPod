/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_model_playback.c — the position state of what is playing.
 *
 * No floating point, no divide, no allocation, no state outside the struct
 * the caller holds (§12.10). The elapsed clock is one field and two guards,
 * because a clock that can wrap is a clock that can lie (§6.4's Prev rule
 * reads it).
 */
#include "den_model_playback.h"

int den_model_playback_init(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->track = DEN_MODEL_TRACK_NONE;
    playback->ordinal = 0u;
    playback->length = 0u;
    playback->elapsed_ms = 0u;
    playback->shuffle = 0u;
    playback->repeat = DEN_MODEL_REPEAT_OFF;
    return 1;
}

int den_model_playback_start(den_model_playback *playback,
                             den_model_track track, uint32_t ordinal,
                             uint32_t length)
{
    if (playback == 0)
    {
        return 0;
    }
    if (track == DEN_MODEL_TRACK_NONE)
    {
        return 0; /* "no track" is not a thing that can begin (den_model_track.h) */
    }
    if ((length == 0u) || (ordinal >= length))
    {
        return 0; /* the screen would draw an n past its m */
    }
    playback->track = track;
    playback->ordinal = ordinal;
    playback->length = length;
    playback->elapsed_ms = 0u;
    /* shuffle and repeat are the person's and are untouched (§3.6). */
    return 1;
}

int den_model_playback_stop(den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    playback->track = DEN_MODEL_TRACK_NONE;
    playback->ordinal = 0u;
    playback->length = 0u;
    playback->elapsed_ms = 0u;
    /* shuffle and repeat survive the stop (§3.6). */
    return 1;
}

int den_model_playback_playing(const den_model_playback *playback)
{
    if (playback == 0)
    {
        return 0;
    }
    return (playback->track != DEN_MODEL_TRACK_NONE) ? 1 : 0;
}

int den_model_playback_track(const den_model_playback *playback,
                             den_model_track *track)
{
    if ((playback == 0) || (track == 0))
    {
        return 0;
    }
    if (playback->track == DEN_MODEL_TRACK_NONE)
    {
        return 0;
    }
    *track = playback->track;
    return 1;
}

int den_model_playback_position(const den_model_playback *playback,
                                uint32_t *ordinal, uint32_t *length)
{
    if ((playback == 0) || (ordinal == 0) || (length == 0))
    {
        return 0;
    }
    if (playback->track == DEN_MODEL_TRACK_NONE)
    {
        return 0;
    }
    *ordinal = playback->ordinal;
    *length = playback->length;
    return 1;
}

int den_model_playback_advance(den_model_playback *playback, uint32_t ms)
{
    if ((playback == 0) || (playback->track == DEN_MODEL_TRACK_NONE))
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
    if ((playback == 0) || (playback->track == DEN_MODEL_TRACK_NONE))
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
