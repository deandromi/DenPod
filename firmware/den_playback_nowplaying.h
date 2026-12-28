/* den_playback_nowplaying.h — Now Playing publication's contract with its
 * siblings. */

#ifndef DEN_PLAYBACK_NOWPLAYING_H_INCLUDED
#define DEN_PLAYBACK_NOWPLAYING_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

void den_playback_nowplaying_publish_quality(den_playback_bridge *b, uint32_t rate);

void den_playback_nowplaying_load_lrc(den_playback_bridge *b);

void den_playback_nowplaying_publish_current(den_playback_bridge *b);

void den_playback_nowplaying_update_clock(den_playback_bridge *b);

#endif /* DEN_PLAYBACK_NOWPLAYING_H_INCLUDED */
