/* den_playback_track.h — the track lifecycle's contract with its siblings. */

#ifndef DEN_PLAYBACK_TRACK_H_INCLUDED
#define DEN_PLAYBACK_TRACK_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

uint8_t den_playback_track_is_spoken(den_playback_bridge *b, den_model_track track,
                                     uint8_t fallback);

void den_playback_track_play_current(den_playback_bridge *b, uint8_t start_playing);

void den_playback_track_advance_to_next(den_playback_bridge *b);

void den_playback_track_on_failure(den_playback_bridge *b, uint16_t code,
                                   uint32_t detail, uint64_t ctx);

int den_playback_track_gapless_prepare_next(den_playback_bridge *b);

den_err den_playback_track_start_stream(den_playback_bridge *bridge, uint8_t format,
                                        den_playback_read_fn read, void *context,
                                        uint64_t length, int32_t adopt_index,
                                        uint8_t start_playing);

void den_playback_track_stop_stream(den_playback_bridge *b, uint8_t save_resume);

#endif /* DEN_PLAYBACK_TRACK_H_INCLUDED */
