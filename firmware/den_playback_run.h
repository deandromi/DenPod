/* den_playback_run.h — whole-run operations: smart shuffle, the select-run
 * family and the staging arena's users. Public entry points defined here are
 * declared in den_playback_bridge.h. */

#ifndef DEN_PLAYBACK_RUN_H_INCLUDED
#define DEN_PLAYBACK_RUN_H_INCLUDED

#include "den_playback_bridge.h"

/* The loaded-list kinds den_playback_run_select_library dispatches on. */
#define DEN_PLAYBACK_RUN_SELECT_ALBUM 0u
#define DEN_PLAYBACK_RUN_SELECT_PLAYLIST 1u
#define DEN_PLAYBACK_RUN_SELECT_PODCAST 2u
#define DEN_PLAYBACK_RUN_SELECT_AUDIOBOOK 3u

/* Inside the playback family: what this module gives its siblings. */

void den_playback_run_shuffle_slots(den_playback_bridge *b, uint32_t first,
                                    uint32_t count);

void den_playback_run_sync_shuffle(den_playback_bridge *b);

den_err den_playback_run_start_selected(den_playback_bridge *bridge,
                                        const den_model_track *refs, uint32_t count,
                                        uint32_t track_index, uint32_t queue_offset,
                                        uint8_t spoken, uint8_t premiere,
                                        uint8_t preserve_order, uint8_t require_audio);

den_err den_playback_run_select_library(den_playback_bridge *bridge, uint32_t kind,
                                        uint32_t track_index, uint8_t spoken,
                                        uint8_t premiere);

/* Public entry points defined in den_playback_run.c;
 * the whole program sees them through den_playback_bridge.h. */

den_err den_playback_bridge_select(den_playback_bridge *bridge,
                                uint32_t track_index);

den_err den_playback_bridge_select_playlist(den_playback_bridge *bridge,
                                         uint32_t track_index);

den_err den_playback_bridge_select_podcast(den_playback_bridge *bridge,
                                        uint32_t track_index);

den_err den_playback_bridge_select_audiobook(den_playback_bridge *bridge,
                                          uint32_t track_index);

den_err den_playback_bridge_play_perfect_duration(den_playback_bridge *bridge,
    uint16_t target_minutes, uint32_t *out_total_ms, uint32_t *out_count);

int den_playback_bridge_prev(den_playback_bridge *bridge);

#endif /* DEN_PLAYBACK_RUN_H_INCLUDED */
