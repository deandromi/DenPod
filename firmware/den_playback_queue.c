/* den_playback_queue.c — the queue's visible face: the Now Playing queue
 * window and its row motion, the play history, the run's premiere/repeat
 * mode, and the §6.5 queue gestures (pick up, carry, drop, cancel, remove,
 * play from, append). The queue model itself lives in den_model_queue.h. */

#include "den_playback_queue.h"
#include "den_playback_bridge.h"
#include "den_playback_util.h"
#include "den_playback_track.h"
#include "den_playback_run.h"
#include "den_library_bridge.h"
#include "den_model_queue.h"
#include "den_time.h"

/* One screen (DEN_UI_NP_QUEUE_ROWS rows): how close to a materialised
 * window's edge the selection may come before the window is re-based. */
#define DEN_PLAYBACK_QUEUE_EDGE 4u

void den_playback_queue_set_premiere(den_playback_bridge *b, uint8_t active)
{
    if (b->app != NULL && b->app->ui_router.now_playing.premiere_mode != active)
    {
        b->app->ui_router.now_playing.premiere_mode = active;
        ++b->app->ui_router.now_playing.revision;
        b->app->draw_pending = 1u;
    }
}

uint8_t den_playback_queue_is_premiere(const den_playback_bridge *b)
{
    return b->app != NULL ? b->app->ui_router.now_playing.premiere_mode : 0u;
}

den_ui_np_repeat den_playback_queue_repeat_for_run(const den_playback_bridge *b)
{
    return (b->app == NULL || den_playback_queue_is_premiere(b)) ? DEN_UI_NP_REPEAT_OFF :
           den_ui_router_repeat(&b->app->ui_router);
}

static void pb_queue_two_digits(char *out, uint32_t capacity, uint32_t val)
{
    uint32_t q = val / 10u;
    uint32_t r = val % 10u;

    if ((out == NULL) || (capacity < 3u))
        return;
    if (q < 10u)
    {
        out[0] = (char)('0' + (char)q);
        out[1] = (char)('0' + (char)r);
        out[2] = '\0';
    }
    else
    {
        (void)den_playback_decimal(out, capacity, val);
    }
}

void den_playback_queue_sync_ui(den_playback_bridge *b)
{
    uint32_t total;
    uint32_t upcoming;
    uint32_t window;
    uint32_t base;
    uint32_t first;
    uint32_t selected;
    uint32_t i;

    if (b->app == NULL)
        return;

    b->queue_refresh_pending = 0u;
    total = den_model_queue_count(&b->queue);
    upcoming = (total > 1u) ? (total - 1u) : 0u;
    window = (upcoming > DEN_PLAYBACK_UI_QUEUE_WINDOW)
                 ? DEN_PLAYBACK_UI_QUEUE_WINDOW
                 : upcoming;

    /* Normalise the screen's scroll state before materialising.
     * `queue_first` is the top row drawn (DEN_UI_NP_QUEUE_ROWS rows a
     * screen), `queue_selected` the inverted row. When the run shrinks
     * under a stale scroll position, clamp the selection to the last
     * upcoming row and the top to the last full screen and within one
     * screen above the selection, and write both back — otherwise the
     * screen draws from a first past the end and shows nothing. */
    selected = b->app->ui_router.now_playing.queue_selected;
    first = b->app->ui_router.now_playing.queue_first;
    if (upcoming == 0u)
    {
        selected = 0u;
        first = 0u;
    }
    else
    {
        uint32_t max_first;

        if (selected >= upcoming)
            selected = upcoming - 1u;
        max_first = (upcoming > DEN_UI_NP_QUEUE_ROWS)
                        ? (upcoming - DEN_UI_NP_QUEUE_ROWS)
                        : 0u;
        if (first > max_first)
            first = max_first;
        if (first > selected)
            first = selected;
        if ((selected - first) >= DEN_UI_NP_QUEUE_ROWS)
            first = (selected - DEN_UI_NP_QUEUE_ROWS) + 1u;
    }

    /* Materialised window (<=32 rows): base = min(first,
     * upcoming - window), so it ends at the run's end without running
     * past it. The window is at least a screen wide — or holds every
     * upcoming row — and the selection sits within one screen below
     * first, so first and selected are always inside it. Only these
     * rows are materialised; queue_count stays the full upcoming
     * count the screen's scrolling arithmetic speaks. */
    base = first;
    if (base > (upcoming - window))
        base = upcoming - window;
    b->app->ui_router.now_playing.queue_selected = selected;
    b->app->ui_router.now_playing.queue_first = first;
    b->queue_synced_selected = selected;
    b->queue_synced_first = first;

    for (i = 0u; i < window; ++i)
    {
        den_model_track trk = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;

        (void)den_model_queue_row(&b->queue, base + i + 1u, &trk);
        pb_queue_two_digits(b->ui_queue_nums[i],
                            (uint32_t)sizeof b->ui_queue_nums[i],
                            base + i + 2u);
        b->ui_queue_titles[i][0] = '\0';
        b->ui_queue_durs[i][0] = '\0';
        if ((b->library != NULL) && (trk != DEN_MODEL_TRACK_NONE))
        {
            (void)den_library_bridge_display_title(b->library, trk,
                                                   b->ui_queue_titles[i],
                                                   (uint32_t)sizeof
                                                       b->ui_queue_titles[i]);
            if (den_library_bridge_track_info(b->library, trk, &info) == 0)
            {
                den_playback_time(b->ui_queue_durs[i],
                        (uint32_t)sizeof b->ui_queue_durs[i],
                        info.duration_ms);
            }
        }
        b->ui_queue_items[i].number = b->ui_queue_nums[i];
        b->ui_queue_items[i].title = b->ui_queue_titles[i];
        b->ui_queue_items[i].duration = b->ui_queue_durs[i];
    }

    {
        uint32_t at = den_playback_decimal(b->ui_queue_count_text,
                                           (uint32_t)sizeof
                                               b->ui_queue_count_text,
                                           upcoming);
        uint32_t k;
        const char *suf = (upcoming == 1u) ? " track" : " tracks";

        for (k = 0u;
             (suf[k] != '\0')
             && (at + 1u < (uint32_t)sizeof b->ui_queue_count_text);
             ++k, ++at)
        {
            b->ui_queue_count_text[at] = suf[k];
        }
        b->ui_queue_count_text[at] = '\0';
    }

    b->app->ui_router.now_playing.queue =
        (window > 0u) ? b->ui_queue_items : NULL;
    b->app->ui_router.now_playing.queue_count = upcoming;
    b->app->ui_router.now_playing.queue_base = base;
    b->app->ui_router.now_playing.queue_window = window;
    b->app->ui_router.now_playing.queue_count_text =
        (upcoming > 0u) ? b->ui_queue_count_text : NULL;
    /* Selection and top were clamped and written back before the
     * materialisation loop above; an empty run only still has to
     * publish the cleared carry and window beside them. */
    if (upcoming == 0u)
    {
        b->app->ui_router.now_playing.queue_carrying = 0u;
        b->app->ui_router.now_playing.queue_base = 0u;
        b->app->ui_router.now_playing.queue_window = 0u;
    }
}

void den_playback_queue_sync_ui_if_scrolled(den_playback_bridge *b)
{
    den_ui_now_playing *np;
    uint32_t base;
    uint32_t window;
    uint32_t high;
    uint32_t selected;
    uint32_t first;

    if ((b == NULL) || (b->app == NULL))
        return;
    if (b->app->ui_router.active != DEN_UI_SCREEN_NOW_PLAYING)
        return;
    np = &b->app->ui_router.now_playing;
    if (np->view != (uint8_t)DEN_UI_NP_VIEW_QUEUE)
        return;
    base = np->queue_base;
    window = np->queue_window;
    if (window == 0u)
    {
        /* Rows to show but nothing materialised yet: publish the window. */
        if (np->queue_count != 0u)
            den_playback_queue_sync_ui(b);
        return;
    }
    selected = np->queue_selected;
    first = np->queue_first;
    if ((selected == b->queue_synced_selected)
        && (first == b->queue_synced_first))
    {
        /* Parked where the window was built: nothing to re-base. */
        return;
    }
    high = base + window;
    /* Outside the window, or within one screen of either edge: re-base
     * around the selection. The near-edge terms are only reached with
     * selected inside [base, high), so the subtractions cannot wrap. */
    if ((selected < base) || (selected >= high)
        || (first < base) || (first >= high)
        || ((selected - base) < DEN_PLAYBACK_QUEUE_EDGE)
        || ((high - 1u - selected) < DEN_PLAYBACK_QUEUE_EDGE))
    {
        den_playback_queue_sync_ui(b);
    }
}

void den_playback_queue_push_history(den_playback_bridge *b, den_model_track track,
                                     uint32_t track_num)
{
    uint32_t i;

    if (track == DEN_MODEL_TRACK_NONE)
        return;
    if (b->history_count >= DEN_PLAYBACK_HISTORY_MAX)
    {
        for (i = 0u; i + 1u < DEN_PLAYBACK_HISTORY_MAX; ++i)
        {
            b->history[i] = b->history[i + 1u];
            b->history_numbers[i] = b->history_numbers[i + 1u];
        }
        b->history_count = DEN_PLAYBACK_HISTORY_MAX - 1u;
    }
    b->history[b->history_count] = track;
    b->history_numbers[b->history_count] = track_num;
    b->history_count++;
}

/* Match visible occurrences once each. Repeated tracks must not all
 * travel from the first instance. No references survive the queue edit. */

void den_playback_queue_visible_rows(den_playback_bridge *b,den_model_track rows[4])
{
    for (unsigned i=0;i<4;i++)
    {
        rows[i]=DEN_MODEL_TRACK_NONE;
        (void)den_model_queue_row(&b->queue,b->app->ui_router.now_playing.queue_first+i+1u,&rows[i]);
    }
}

void den_playback_queue_row_motion(den_playback_bridge *b,den_model_track before[4])
{
    den_model_track after[4];
    den_ui_motion *m=&b->app->ui_frame.motion;
    den_playback_queue_visible_rows(b,after);
    m->pending_order=0;
    m->entering=0;
    for (int i=0;i<4;i++)
    {
        m->delta[i]=0;
        if (after[i]==DEN_MODEL_TRACK_NONE) continue;
        uint8_t bit = (uint8_t)(1u<<i);
        m->entering |= bit;
        for (int j=0;j<4;j++) if (after[i]==before[j])
        {
            m->entering &= (uint8_t)~bit;
            before[j]=DEN_MODEL_TRACK_NONE;
            m->delta[i]=(int8_t)(j-i);
            break;
        }
        if (m->delta[i] || (m->entering & bit)) m->pending_order=1;
    }
}

int den_playback_bridge_queue_pick_up(den_playback_bridge *bridge)
{
    uint32_t model_row;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    model_row = bridge->app->ui_router.now_playing.queue_selected + 1u;
    if (den_model_queue_pick_up(&bridge->queue, model_row) != 1)
        return 0;
    bridge->app->ui_router.now_playing.queue_carrying = 1u;
    return 1;
}

int den_playback_bridge_queue_move_carry(den_playback_bridge *bridge,
                                         int32_t steps)
{
    uint32_t carried = 0u;
    uint32_t ui_row;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    den_model_track before[4];
    den_playback_queue_visible_rows(bridge,before);
    if (den_model_queue_carry_move(&bridge->queue, steps) != 1)
        return 0;
    if (den_model_queue_carry_row(&bridge->queue, &carried) != 1)
        return 0;
    ui_row = (carried > 0u) ? (carried - 1u) : 0u;
    bridge->app->ui_router.now_playing.queue_selected = ui_row;
    if (ui_row < bridge->app->ui_router.now_playing.queue_first)
        bridge->app->ui_router.now_playing.queue_first = ui_row;
    if (ui_row
        >= (bridge->app->ui_router.now_playing.queue_first
            + DEN_UI_NP_QUEUE_ROWS))
    {
        bridge->app->ui_router.now_playing.queue_first =
            (ui_row - DEN_UI_NP_QUEUE_ROWS) + 1u;
    }
    den_playback_queue_sync_ui(bridge);
    den_playback_queue_row_motion(bridge,before);
    return 1;
}

int den_playback_bridge_queue_drop(den_playback_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    if (den_model_queue_carry_drop(&bridge->queue) != 1)
        return 0;
    bridge->app->ui_router.now_playing.queue_carrying = 0u;
    den_playback_queue_sync_ui(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
}

int den_playback_bridge_queue_cancel(den_playback_bridge *bridge)
{
    uint32_t origin;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    den_model_track before[4];
    den_playback_queue_visible_rows(bridge,before);
    origin = bridge->queue.origin;
    if (den_model_queue_carry_cancel(&bridge->queue) != 1)
        return 0;
    bridge->app->ui_router.now_playing.queue_carrying = 0u;
    if (origin > 0u)
        bridge->app->ui_router.now_playing.queue_selected = origin - 1u;
    if (bridge->app->charge_hold != 0u)
    {
        /* Restore the order in RAM. Load the row text when Queue is visible
         * again after Charge Hold has ended. */
        bridge->queue_refresh_pending = 1u;
        return 1;
    }
    den_playback_queue_sync_ui(bridge);
    den_playback_queue_row_motion(bridge,before);
    return 1;
}

int den_playback_bridge_queue_remove(den_playback_bridge *bridge)
{
    uint32_t model_row;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    model_row = bridge->app->ui_router.now_playing.queue_selected + 1u;
    {
        den_model_track removed = DEN_MODEL_TRACK_NONE;

        (void)den_model_queue_row(&bridge->queue, model_row, &removed);
        if (den_model_queue_remove(&bridge->queue, model_row) != 1)
            return 0;
        /* Repeat All wraps from orig_slots: a removed track must leave
         * that list too, or the wrap resurrects it. Matched by track,
         * so a shuffled queue removes the right original entry. */
        if (removed != DEN_MODEL_TRACK_NONE)
        {
            uint32_t i;

            for (i = 0u; i < (uint32_t)bridge->orig_count; ++i)
            {
                if (bridge->orig_slots[i] == removed)
                {
                    uint32_t j;

                    for (j = i + 1u; j < (uint32_t)bridge->orig_count; ++j)
                        bridge->orig_slots[j - 1u] = bridge->orig_slots[j];
                    bridge->orig_count--;
                    break;
                }
            }
        }
    }
    den_playback_queue_sync_ui(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
}

int den_playback_bridge_queue_play_from(den_playback_bridge *bridge)
{
    uint32_t model_row;
    den_model_track trk = DEN_MODEL_TRACK_NONE;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    bridge->consecutive_bad_tracks = 0u;
    model_row = bridge->app->ui_router.now_playing.queue_selected + 1u;
    if (bridge->current != DEN_MODEL_TRACK_NONE)
        den_playback_queue_push_history(bridge, bridge->current, bridge->playing_number);
    if (den_model_queue_play_from(&bridge->queue, model_row) != 1)
        return 0;
    bridge->playing_number += model_row;
    bridge->app->ui_router.now_playing.queue_carrying = 0u;
    bridge->app->ui_router.now_playing.queue_selected = 0u;
    bridge->app->ui_router.now_playing.queue_first = 0u;
    if (den_model_queue_playing(&bridge->queue, &trk) == 1)
        bridge->current = trk;
    (void)den_model_playback_start(&bridge->playback);
    den_playback_queue_sync_ui(bridge);
    /* §6.4's Centre in the queue is "play from here": explicit sounding
     * intent, even from paused. */
    den_playback_track_play_current(bridge, 1u);
    den_playback_bridge_save_queue(bridge);
    return 1;
}

int den_playback_bridge_queue_play_or_append_track(den_playback_bridge *bridge,
                                                   den_model_track track,
                                                   uint8_t spoken)
{
    if ((bridge == NULL) || (track == DEN_MODEL_TRACK_NONE))
        return 0;
    if (den_model_queue_count(&bridge->queue) == 0u)
    {
        den_model_track arr[1];
        arr[0] = track;
        (void)den_playback_run_start_selected(bridge, arr, 1u, 0u, 0u, spoken,
                                               0u, 0u, 0u);
        return 1;
    }
    if (den_model_queue_append(&bridge->queue, track) != 1)
        return 0;
    den_playback_queue_set_premiere(bridge, 0u);
    if ((spoken != 0u) != (bridge->current_spoken != 0u))
        bridge->queue_mixed_spoken = 1u;
    if (bridge->orig_count < DEN_PLAYBACK_QUEUE_ROWS)
    {
        bridge->orig_slots[bridge->orig_count] = track;
        bridge->orig_count++;
    }
    if (bridge->app)
    {
        bridge->app->ui_frame.motion.append_at = den_time_now();
        bridge->app->ui_frame.motion.append = 1u;
        bridge->app->draw_pending = 1u;
    }
    /* A newly appended track is a next segment the burst may now open. */
    bridge->prefetch_no_next = 0u;
    den_playback_queue_sync_ui(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
}
