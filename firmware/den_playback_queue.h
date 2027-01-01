/* den_playback_queue.h — the queue module's contract with its siblings:
 * the queue UI window, history and run-mode helpers the other playback
 * modules publish through, plus the §6.5 queue gestures defined here. */

#ifndef DEN_PLAYBACK_QUEUE_H_INCLUDED
#define DEN_PLAYBACK_QUEUE_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

void den_playback_queue_set_premiere(den_playback_bridge *b, uint8_t active);

uint8_t den_playback_queue_is_premiere(const den_playback_bridge *b);

den_ui_np_repeat den_playback_queue_repeat_for_run(const den_playback_bridge *b);

void den_playback_queue_sync_ui(den_playback_bridge *b);

/* Re-base and re-materialise the 32-row window when the Queue view's scroll
 * position (queue_selected/queue_first) has left the materialised
 * [queue_base, queue_base + queue_window) window or come within one screen
 * of its edge — the draw reads rows through queue_base/queue_window, and a
 * row outside the window draws blank. A no-op off the Queue view, and while
 * the scroll position is unchanged since the window was built. */
void den_playback_queue_sync_ui_if_scrolled(den_playback_bridge *b);

void den_playback_queue_push_history(den_playback_bridge *b, den_model_track track,
                                     uint32_t track_num);

void den_playback_queue_visible_rows(den_playback_bridge *b,den_model_track rows[4]);

void den_playback_queue_row_motion(den_playback_bridge *b,den_model_track before[4]);

/* Public entry points defined in den_playback_queue.c;
 * the whole program sees them through den_playback_bridge.h. */

int den_playback_bridge_queue_pick_up(den_playback_bridge *bridge);

int den_playback_bridge_queue_move_carry(den_playback_bridge *bridge,
                                         int32_t steps);

int den_playback_bridge_queue_drop(den_playback_bridge *bridge);

int den_playback_bridge_queue_cancel(den_playback_bridge *bridge);

int den_playback_bridge_queue_remove(den_playback_bridge *bridge);

int den_playback_bridge_queue_play_from(den_playback_bridge *bridge);

int den_playback_bridge_queue_play_or_append_track(den_playback_bridge *bridge,
                                                   den_model_track track,
                                                   uint8_t spoken);

#endif /* DEN_PLAYBACK_QUEUE_H_INCLUDED */
