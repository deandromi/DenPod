/* den_playback_run.c — whole-run staging: the smart shuffle (§4.7), the
 * shuffle toggle's write-back, the select-run family that turns a library
 * list into a queue (album, playlist, podcast, audiobook, One Perfect Hour),
 * and Prev's history prepend. Owns the family's one staging arena
 * (s_pb_queue_rebuild): single-threaded (§12.18), never held across a
 * nested use. */

#include "den_playback_run.h"
#include "den_playback_bridge.h"
#include "den_playback_queue.h"
#include "den_playback_track.h"
#include "den_playback_nowplaying.h"
#include "den_playback_audio.h"
#include "den_playback_prefetch.h"
#include "den_library_bridge.h"
#include "den_model_queue.h"
#include "den_model_playback.h"
#include "den_time.h"

static uint32_t pb_rand_u32(den_playback_bridge *b, uint32_t limit)
{
    uint32_t x = b->rng_state;

    if (x == 0u)
        x = 0x13579BDFu;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    b->rng_state = x;
    if (limit <= 1u)
        return 0u;
    return (uint32_t)(((uint64_t)(x & 0xFFFFu) * (uint64_t)limit) >> 16);
}

static den_model_track s_pb_shuffle_snap[DEN_PLAYBACK_QUEUE_ROWS];

/* Contiguous staging for a whole logical queue run, handed to
 * den_model_queue_set when the ring's head has moved and the physical
 * slots no longer spell logical order (shuffle write-back, unshuffle,
 * Prev's prepend). File-static like the shuffle snapshot beside it,
 * and never held across a nested use: the toggle, the restore and
 * Prev each stage and set within one call, on this one thread
 * (§12.18). */

static den_model_track s_pb_queue_rebuild[DEN_PLAYBACK_QUEUE_ROWS];

/* --- §4.7 smart shuffling ---------------------------------------------------
 * The toggle's order is no longer a plain Fisher-Yates permutation. The
 * policy lives in the model (den_model_playback_smart_shuffle); this bridge
 * only supplies its facts: each queued track's album and artist ids from
 * the library, whether the track is in the just-played history ring
 * (§2.7), and a random draw. Validity travels separately from the id: a
 * successfully read id zero is a real group; a track the library cannot
 * describe is explicitly unknown and clumps with nothing. */

static uint32_t pb_random_for_smart_shuffle(void *context, uint32_t limit)
{
    return pb_rand_u32((den_playback_bridge *)context, limit);
}

static void pb_track_group_ids(den_playback_bridge *b, den_model_track track,
                               uint32_t *album_id, uint32_t *artist_id,
                               uint8_t *album_valid, uint8_t *artist_valid)
{
    struct den_model_library_track_info info;

    *album_id = 0u;
    *artist_id = 0u;
    *album_valid = DEN_MODEL_SHUFFLE_ID_UNKNOWN;
    *artist_valid = DEN_MODEL_SHUFFLE_ID_UNKNOWN;
    if ((b->library == NULL) || (track == DEN_MODEL_TRACK_NONE))
        return;
    if (den_library_bridge_track_info(b->library, track, &info) != 0)
        return;
    *album_id = info.album_id;
    *artist_id = info.artist_id;
    *album_valid = DEN_MODEL_SHUFFLE_ID_KNOWN;
    *artist_valid = DEN_MODEL_SHUFFLE_ID_KNOWN;
}

static uint8_t pb_track_just_played(den_playback_bridge *b,
                                    den_model_track track)
{
    uint32_t i;

    for (i = 0u; i < b->history_count; ++i)
    {
        if (b->history[i] == track)
            return 1u;
    }
    return 0u;
}

static den_model_playback_shuffle_entry
    s_pb_smart_entries[DEN_PLAYBACK_QUEUE_ROWS];

void den_playback_run_shuffle_slots(den_playback_bridge *b, uint32_t first,
                                    uint32_t count)
{
    uint32_t n;
    uint32_t i;
    uint32_t prev_album_id = 0u;
    uint32_t prev_artist_id = 0u;
    uint8_t prev_album_valid = DEN_MODEL_SHUFFLE_ID_UNKNOWN;
    uint8_t prev_artist_valid = DEN_MODEL_SHUFFLE_ID_UNKNOWN;
    int has_prev = 0;

    if ((b == NULL) || (count <= (first + 1u)))
        return;
    /* `first`/`count` are logical rows (§4.5), never physical slots:
     * advance/play_from move the ring head. Snapshot the run, permute
     * the snapshot, set it back whole. A refused row read aborts with
     * the queue untouched (the accessor leaves its destination
     * unwritten on refusal, so scratch is never trusted unread). */
    if (count > den_model_queue_count(&b->queue))
        count = den_model_queue_count(&b->queue);
    if (count <= (first + 1u))
        return;
    if (count > DEN_PLAYBACK_QUEUE_ROWS)
        count = DEN_PLAYBACK_QUEUE_ROWS;
    n = count - first;

    for (i = 0u; i < count; ++i)
    {
        if (den_model_queue_row(&b->queue, i, &s_pb_queue_rebuild[i]) != 1)
            return;
    }

    for (i = 0u; i < n; ++i)
    {
        den_model_track track = s_pb_queue_rebuild[first + i];

        s_pb_smart_entries[i].track = track;
        pb_track_group_ids(b, track, &s_pb_smart_entries[i].album_id,
                           &s_pb_smart_entries[i].artist_id,
                           &s_pb_smart_entries[i].album_id_valid,
                           &s_pb_smart_entries[i].artist_id_valid);
        s_pb_smart_entries[i].just_played = pb_track_just_played(b, track);
    }

    /* The predecessor the first placed track must not clump with: the
     * track in the row before the shuffled range (the one playing now,
     * when the tail behind it is shuffled), or, when the whole run is
     * reshuffled, the last track the history ring recorded. */
    if (first > 0u)
    {
        pb_track_group_ids(b, s_pb_queue_rebuild[first - 1u], &prev_album_id,
                           &prev_artist_id, &prev_album_valid,
                           &prev_artist_valid);
        has_prev = 1;
    }
    else if (b->history_count > 0u)
    {
        pb_track_group_ids(b, b->history[b->history_count - 1u],
                           &prev_album_id, &prev_artist_id, &prev_album_valid,
                           &prev_artist_valid);
        has_prev = 1;
    }

    if (den_model_playback_smart_shuffle_ex(
            s_pb_smart_entries, n, prev_album_id, prev_artist_id,
            prev_album_valid, prev_artist_valid, has_prev,
            pb_random_for_smart_shuffle, b)
        == 1)
    {
        for (i = 0u; i < n; ++i)
            s_pb_queue_rebuild[first + i] = s_pb_smart_entries[i].track;
        (void)den_model_queue_set(&b->queue, s_pb_queue_rebuild, count);
        return;
    }

    /* The policy refused (it refuses only a bad call, which this is not):
     * fall back to the plain permutation rather than leave the run
     * unshuffled behind a toggle that says it shuffled. */
    for (i = count - 1u; i > first; --i)
    {
        uint32_t j = first + pb_rand_u32(b, (i - first) + 1u);
        den_model_track tmp = s_pb_queue_rebuild[i];

        s_pb_queue_rebuild[i] = s_pb_queue_rebuild[j];
        s_pb_queue_rebuild[j] = tmp;
    }
    (void)den_model_queue_set(&b->queue, s_pb_queue_rebuild, count);
}

void den_playback_run_sync_shuffle(den_playback_bridge *b)
{
    uint8_t shuf;
    uint32_t count;

    if (b->app == NULL)
        return;
    if (den_playback_queue_is_premiere(b))
        return;
    shuf = den_ui_router_shuffle(&b->app->ui_router);
    if (shuf == b->shuffle_seen)
        return;
    (void)den_model_playback_set_shuffle(&b->playback, shuf);
    b->shuffle_seen = shuf;

    count = den_model_queue_count(&b->queue);
    if ((count <= 2u) || (den_model_queue_carrying(&b->queue) != 0))
        return;

    den_model_track before[4];
    den_playback_queue_visible_rows(b,before);
    if (shuf != 0u)
    {
        if (b->rng_state == 0u)
            b->rng_state = (uint32_t)den_time_now() ^ (uint32_t)b->current_hash;
        den_playback_run_shuffle_slots(b, 1u, count);
    }
    else if (b->orig_count > 0u)
    {
        uint32_t write_pos = 1u;
        uint32_t start = 0u;
        uint32_t i;
        den_model_track playing = DEN_MODEL_TRACK_NONE;

        /* Logical rows once more: with the head moved, slots[0] is a
         * consumed row, not the playing one. Snapshot the upcoming
         * rows (each consumed as the original order claims it), stage
         * the restored run, set it whole: playing row unmoved, every
         * upcoming track placed exactly once — original order first,
         * shuffled leftovers behind it. Any refused row read leaves
         * the shuffled run in place. */
        (void)den_model_queue_row(&b->queue, 0u, &playing);
        if (playing != DEN_MODEL_TRACK_NONE)
        {
            int staged = 1;

            for (i = 1u; i < count; ++i)
            {
                if (den_model_queue_row(&b->queue, i,
                                        &s_pb_shuffle_snap[i])
                    != 1)
                {
                    staged = 0;
                }
            }
            s_pb_queue_rebuild[0] = playing;

            for (i = 0u; i < b->orig_count; ++i)
            {
                if (b->orig_slots[i] == playing)
                {
                    start = i + 1u;
                    break;
                }
            }
            for (i = start; (i < b->orig_count) && (write_pos < count); ++i)
            {
                uint32_t k;

                for (k = 1u; k < count; ++k)
                {
                    if (s_pb_shuffle_snap[k] == b->orig_slots[i])
                    {
                        s_pb_queue_rebuild[write_pos] = b->orig_slots[i];
                        s_pb_shuffle_snap[k] = DEN_MODEL_TRACK_NONE;
                        ++write_pos;
                        break;
                    }
                }
            }
            for (i = 1u; (i < count) && (write_pos < count); ++i)
            {
                if (s_pb_shuffle_snap[i] != DEN_MODEL_TRACK_NONE)
                {
                    s_pb_queue_rebuild[write_pos] = s_pb_shuffle_snap[i];
                    ++write_pos;
                }
            }
            /* Matches plus leftovers always refill the run; only a
             * full, fully-read staging is set. */
            if ((staged != 0) && (write_pos == count))
            {
                (void)den_model_queue_set(&b->queue, s_pb_queue_rebuild,
                                          count);
            }
        }
    }
    den_playback_queue_sync_ui(b);
    den_playback_queue_row_motion(b,before);
}

/* Commit the staged run once it can start. When the selected list
 * fits the 8,192-row arena `orig_slots` holds the whole list and
 * `queue_offset` is the chosen track's index in it, so Repeat All wraps to
 * the list's first track; the queue itself is set from the chosen track on,
 * which is what keeps a selection past the arena playing at row 0 with up
 * to 8,192 upcoming tracks behind it — never clamped to row 127. A list
 * past the arena keeps the windowed copy and an offset of 0. `track_index`
 * is the chosen track's index in the full list, kept for the "n of m"
 * number (and the shuffle seed). Mood runs preserve their ranked order when
 * first queued, even with smart shuffle enabled. */

den_err den_playback_run_start_selected(den_playback_bridge *bridge,
                                        const den_model_track *refs, uint32_t count,
                                        uint32_t track_index, uint32_t queue_offset,
                                        uint8_t spoken, uint8_t premiere,
                                        uint8_t preserve_order, uint8_t require_audio)
{
    den_model_track track;
    struct den_model_library_track_info info;
    den_playback_read_fn read = NULL;
    void *context = NULL;
    uint64_t length = 0u;
    int has_source;

    if ((bridge == NULL) || (bridge->library == NULL) || (count == 0u)
        || (queue_offset >= count) || den_model_queue_carrying(&bridge->queue))
        return DEN_ERR_STATE;
    track = refs[queue_offset];
    has_source = bridge->track_source != NULL || bridge->library->has_filesystem;
    if (require_audio || (has_source && bridge->started))
    {
        if (den_library_bridge_track_info(bridge->library, track, &info) != 0
            || (info.flags & DEN_INDEX_FLAG_UNPLAYABLE) != 0u
            || info.format == DEN_INDEX_FORMAT_UNKNOWN
            || info.format > DEN_INDEX_FORMAT_AAC
            || den_playback_prefetch_resolve_source(bridge, track, &read, &context, &length) != 0
            || read == NULL || length == 0u)
            return DEN_ERR_STATE;
    }
    if (den_model_queue_set(&bridge->queue, refs + queue_offset,
                            count - queue_offset) != 1)
        return DEN_ERR_STATE;
    if (bridge->current != DEN_MODEL_TRACK_NONE)
        den_playback_audio_resume_save(bridge);
    for (uint32_t i = 0u; i < count; ++i)
        bridge->orig_slots[i] = refs[i];
    bridge->orig_count = count;
    bridge->history_count = 0u;
    bridge->consecutive_bad_tracks = 0u;
    bridge->album_sleep_expired = 0u;
    den_playback_queue_set_premiere(bridge, premiere);
    bridge->playing_number = track_index + 1u;
    bridge->current_spoken = (spoken != 0u) ? 1u : 0u;
    bridge->queue_mixed_spoken = 0u;

    if ((bridge->app != NULL) && !premiere
        && (den_ui_router_shuffle(&bridge->app->ui_router) != 0u))
    {
        uint32_t c = den_model_queue_count(&bridge->queue);

        bridge->shuffle_seen = 1u;
        if (preserve_order == 0u)
        {
            if (bridge->rng_state == 0u)
                bridge->rng_state = (uint32_t)den_time_now() ^ track_index;
            den_playback_run_shuffle_slots(bridge, 1u, c);
        }
    }
    else
    {
        bridge->shuffle_seen = 0u;
    }

    bridge->current = track;
    den_playback_queue_sync_ui(bridge);
    /* Choosing from a list is §6.4's "play the selection": explicit intent
     * to sound, even when the previous track was paused. */
    if (read != NULL)
    {
        den_err err = den_playback_track_start_stream(bridge, info.format, read, context, length,
                                      -1, 1u);
        if (err != DEN_OK)
            return err;
        den_playback_nowplaying_load_lrc(bridge);
        den_playback_audio_resume_restore(bridge);
    }
    else
        den_playback_track_play_current(bridge, 1u);
    if (bridge->started || !has_source)
        den_playback_bridge_save_queue(bridge);
    if (bridge->app != NULL)
    {
        uint8_t active = (bridge->started != 0u) ? 1u : 0u;
        bridge->app->ui_router.now_playing.playing = active;
        bridge->ui_playing = active;
    }
    return (bridge->started || !has_source) ? DEN_OK : DEN_ERR_STATE;
}

/* Contract C (Wave 3A): the loaded list's count and a copy out of it. A
 * list that fits the arena is copied whole from index 0 (Repeat All then
 * wraps to its first track, and the queue starts at `track_index` via the
 * offset den_playback_run_start_selected applies); a longer list keeps the windowed
 * copy from `track_index`, so the chosen track is row 0 however long the
 * list is. */

den_err den_playback_run_select_library(den_playback_bridge *bridge, uint32_t kind,
                                        uint32_t track_index, uint8_t spoken,
                                        uint8_t premiere)
{
    uint32_t count = 0u;
    uint32_t copy_start;
    uint32_t cap;
    uint32_t copied;

    if ((bridge == NULL) || (bridge->library == NULL))
        return DEN_ERR_STATE;
    switch (kind)
    {
    case DEN_PLAYBACK_RUN_SELECT_ALBUM:
        count = den_library_bridge_album_track_count(bridge->library);
        break;
    case DEN_PLAYBACK_RUN_SELECT_PLAYLIST:
        count = den_library_bridge_playlist_track_count(bridge->library);
        break;
    case DEN_PLAYBACK_RUN_SELECT_PODCAST:
        count = den_library_bridge_podcast_track_count(bridge->library);
        break;
    default:
        count = den_library_bridge_audiobook_track_count(bridge->library);
        break;
    }
    if ((count == 0u) || (track_index >= count))
        return DEN_ERR_STATE;
    if (count <= DEN_PLAYBACK_QUEUE_ROWS)
    {
        copy_start = 0u;
        cap = count;
    }
    else
    {
        copy_start = track_index;
        cap = count - track_index;
        if (cap > DEN_PLAYBACK_QUEUE_ROWS)
            cap = DEN_PLAYBACK_QUEUE_ROWS;
    }
    switch (kind)
    {
    case DEN_PLAYBACK_RUN_SELECT_ALBUM:
        copied = den_library_bridge_copy_album_tracks(bridge->library,
                                                      copy_start,
                                                      s_pb_queue_rebuild, cap);
        break;
    case DEN_PLAYBACK_RUN_SELECT_PLAYLIST:
        copied = den_library_bridge_copy_playlist_tracks(bridge->library,
                                                         copy_start,
                                                         s_pb_queue_rebuild,
                                                         cap);
        break;
    case DEN_PLAYBACK_RUN_SELECT_PODCAST:
        copied = den_library_bridge_copy_podcast_tracks(bridge->library,
                                                        copy_start,
                                                        s_pb_queue_rebuild,
                                                        cap);
        break;
    default:
        copied = den_library_bridge_copy_audiobook_tracks(bridge->library,
                                                          copy_start,
                                                          s_pb_queue_rebuild,
                                                          cap);
        break;
    }
    if (copied != cap)
        return DEN_ERR_STATE;
    return den_playback_run_start_selected(bridge, s_pb_queue_rebuild, copied, track_index,
                                 track_index - copy_start, spoken, premiere,
                                 0u, premiere);
}

den_err den_playback_bridge_select(den_playback_bridge *bridge,
                                uint32_t track_index)
{
    return den_playback_run_select_library(bridge, DEN_PLAYBACK_RUN_SELECT_ALBUM, track_index, 0u, 0u);
}

den_err den_playback_bridge_play_perfect_duration(den_playback_bridge *bridge,
    uint16_t target_minutes, uint32_t *out_total_ms, uint32_t *out_count)
{
    if (bridge == NULL || out_total_ms == NULL || out_count == NULL)
        return DEN_ERR_ARGUMENT;
    den_err err = den_library_bridge_build_duration(bridge->library, target_minutes,
        s_pb_queue_rebuild, DEN_PLAYBACK_QUEUE_ROWS, out_total_ms, out_count);
    if (err != DEN_OK)
        return err;

    err = den_playback_run_start_selected(bridge, s_pb_queue_rebuild, *out_count, 0u, 0u,
                                0u, 0u, 0u, 1u);
    if (err != DEN_OK)
    {
        *out_total_ms = 0u;
        *out_count = 0u;
    }
    return err;
}

den_err den_playback_bridge_select_playlist(den_playback_bridge *bridge,
                                         uint32_t track_index)
{
    return den_playback_run_select_library(bridge, DEN_PLAYBACK_RUN_SELECT_PLAYLIST, track_index, 0u, 0u);
}

den_err den_playback_bridge_select_podcast(den_playback_bridge *bridge,
                                        uint32_t track_index)
{
    return den_playback_run_select_library(bridge, DEN_PLAYBACK_RUN_SELECT_PODCAST, track_index, 1u, 0u);
}

den_err den_playback_bridge_select_audiobook(den_playback_bridge *bridge,
                                          uint32_t track_index)
{
    return den_playback_run_select_library(bridge, DEN_PLAYBACK_RUN_SELECT_AUDIOBOOK, track_index, 1u, 0u);
}

int den_playback_bridge_prev(den_playback_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->library == NULL))
        return 0;
    if (bridge->current == DEN_MODEL_TRACK_NONE)
        return 0;
    if (den_model_queue_carrying(&bridge->queue) != 0)
        return 0;
    bridge->consecutive_bad_tracks = 0u;
    /* Explicit intent for the restart below: Prev while paused restages
     * silently, Prev while sounding keeps sounding. (The >= 3 s seek path
     * needs none: a seek never touches the output state.) */
    uint8_t was_running = bridge->running;

    if (den_model_playback_elapsed(&bridge->playback) >= 3000u)
    {
        if (bridge->started != 0u)
            (void)den_playback_bridge_seek_ms(bridge, 0u);
        else
            (void)den_model_playback_seek(&bridge->playback, 0u);
        return 1;
    }
    if (bridge->history_count > 0u)
    {
        den_model_track prev_trk = bridge->history[bridge->history_count - 1u];
        uint32_t prev_num = bridge->history_numbers[bridge->history_count - 1u];
        uint32_t count = den_model_queue_count(&bridge->queue);
        uint32_t i;
        int staged = 1;

        if (count >= DEN_PLAYBACK_QUEUE_ROWS)
            count = DEN_PLAYBACK_QUEUE_ROWS - 1u;
        /* Prepend through the model, not the physical slots: after a
         * play-from jump the head sits on the jumped-to row and
         * slots[0] is a skipped row, so the old shift wrote prev at a
         * physical end the logical queue never reads. Stage [prev,
         * ...logical rows] and set whole: active/upcoming order and
         * multiplicity preserved, skipped rows stay skipped (the
         * model consumed them; history holds the pre-jump track),
         * tail row drops only at a full arena. History is consumed
         * only once the new run is in place; a refused read or set
         * leaves queue and history untouched. */
        s_pb_queue_rebuild[0] = prev_trk;
        for (i = 0u; i < count; ++i)
        {
            if (den_model_queue_row(&bridge->queue, i,
                                    &s_pb_queue_rebuild[i + 1u])
                != 1)
            {
                staged = 0;
            }
        }
        if ((staged != 0)
            && (den_model_queue_set(&bridge->queue, s_pb_queue_rebuild,
                                    count + 1u)
                == 1))
        {
            bridge->history_count--;
            bridge->playing_number = prev_num;
            (void)den_model_playback_start(&bridge->playback);
            den_playback_queue_sync_ui(bridge);
            den_playback_track_play_current(bridge, was_running);
            den_playback_bridge_save_queue(bridge);
            return 1;
        }
    }
    den_playback_track_play_current(bridge, was_running);
    return 1;
}
