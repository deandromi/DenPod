/* den_playback_listening.h — the listening features and persistence defined
 * in den_playback_listening.c. Their public entry points are declared in
 * den_playback_bridge.h; this header states what the module defines. */

#ifndef DEN_PLAYBACK_LISTENING_H_INCLUDED
#define DEN_PLAYBACK_LISTENING_H_INCLUDED

#include "den_playback_bridge.h"

/* Public entry points defined in den_playback_listening.c;
 * the whole program sees them through den_playback_bridge.h. */

den_err den_playback_bridge_start_premiere(den_playback_bridge *bridge);

den_err den_playback_bridge_play_mood(den_playback_bridge *bridge,
                                     int8_t valence, int8_t arousal);

den_err den_playback_bridge_pin_current(den_playback_bridge *bridge);

int den_playback_bridge_play_similar(den_playback_bridge *bridge,
                                     uint8_t start_index);

den_err den_playback_bridge_switch_room(den_playback_bridge *bridge,
                                        uint8_t room_id);

void den_playback_bridge_service_room(den_playback_bridge *bridge);

void den_playback_bridge_save_queue(den_playback_bridge *bridge);

void den_playback_bridge_restore_queue(den_playback_bridge *bridge);

#endif /* DEN_PLAYBACK_LISTENING_H_INCLUDED */
