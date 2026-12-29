/* den_playback_listening.c — the listening features and their persistence:
 * Album Premiere, Mood Compass, Memory Pins, Find Similar, the Listening
 * Rooms (save/load/apply/switch with the quiet-second coalescing), and the
 * §6.8 queue save/restore that shares the rooms' workspace. One Perfect
 * Hour's run build lives in den_playback_run.c with the other run staging. */

#include "den_playback_listening.h"
#include "den_playback_bridge.h"
#include "den_playback_queue.h"
#include "den_playback_track.h"
#include "den_playback_nowplaying.h"
#include "den_playback_audio.h"
#include "den_playback_run.h"
#include "den_library_bridge.h"
#include "den_model_queue.h"
#include "den_prefs.h"
#include "den_prefs_otg.h"
#include "den_time.h"

den_err den_playback_bridge_start_premiere(den_playback_bridge *bridge)
{
    if (bridge == NULL || bridge->app == NULL)
        return DEN_ERR_ARGUMENT;
    return den_playback_run_select_library(bridge, DEN_PLAYBACK_RUN_SELECT_ALBUM, 0u, 0u, 1u);
}

den_err den_playback_bridge_play_mood(den_playback_bridge *bridge,
                                     int8_t valence, int8_t arousal)
{
    den_model_track tracks[DEN_LIBRARY_MOOD_TRACKS];
    uint16_t count;

    if (bridge == NULL)
        return DEN_ERR_ARGUMENT;
    count = den_library_bridge_mood_tracks(bridge->library, valence, arousal, tracks);
    if (count == 0u)
        return DEN_ERR_STATE;

    return den_playback_run_start_selected(bridge, tracks, count, 0u, 0u, 0u, 0u, 1u, 1u);
}

den_err den_playback_bridge_pin_current(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return DEN_ERR_ARGUMENT;
    if (bridge->preview || bridge->current_hash == 0u ||
        bridge->app == NULL || bridge->app->prefs == NULL)
        return DEN_ERR_STATE;
    return den_prefs_log_pin(bridge->app->prefs, bridge->current_hash,
        den_model_playback_elapsed(&bridge->playback),
        bridge->published_spoken ? DEN_PREFS_PIN_FLAG_SPOKEN : 0u);
}

static den_prefs *pb_otg_prefs(const den_playback_bridge *bridge)
{
    return bridge != NULL && bridge->app != NULL ? bridge->app->prefs : NULL;
}

den_err den_playback_bridge_otg_add(den_playback_bridge *bridge)
{
    den_prefs *prefs = pb_otg_prefs(bridge);
    den_prefs_otg list;
    den_err err;
    uint64_t hash;

    if (prefs == NULL || bridge->preview || bridge->current_hash == 0u)
        return DEN_ERR_STATE;
    hash = bridge->current_hash; /* The published track owns the audible tail. */
    err = den_prefs_load_otg(prefs, &list);
    if (err != DEN_OK)
        return err;
    for (uint32_t i = 0u; i < list.count; ++i)
        if (list.hashes[i] == hash)
            return DEN_OK;
    if (list.count == DEN_PREFS_OTG_MAX_TRACKS)
        return DEN_ERR_FULL;
    list.hashes[list.count++] = hash;
    return den_prefs_save_otg(prefs, &list);
}

den_err den_playback_bridge_otg_play(den_playback_bridge *bridge)
{
    den_prefs *prefs = pb_otg_prefs(bridge);
    den_prefs_otg list;
    den_model_track tracks[DEN_PREFS_OTG_MAX_TRACKS];
    uint32_t count = 0u;
    den_err err;

    if (prefs == NULL || bridge->library == NULL || bridge->preview)
        return DEN_ERR_STATE;
    err = den_prefs_load_otg(prefs, &list);
    if (err != DEN_OK)
        return err;
    if (list.count == 0u)
        return DEN_ERR_UNSUPPORTED;
    err = den_library_bridge_resolve_hashes(bridge->library, list.hashes,
                                            list.count, tracks);
    if (err != DEN_OK)
        return err;
    for (uint32_t i = 0u; i < list.count; ++i)
    {
        struct den_model_library_track_info info;
        if (tracks[i] != DEN_MODEL_TRACK_NONE &&
            den_library_bridge_track_info(bridge->library, tracks[i], &info) == 0 &&
            (info.flags & DEN_INDEX_FLAG_UNPLAYABLE) == 0u &&
            info.format > DEN_INDEX_FORMAT_UNKNOWN && info.format <= DEN_INDEX_FORMAT_AAC)
            tracks[count++] = tracks[i];
    }
    if (count == 0u)
        return DEN_ERR_UNSUPPORTED;
    err = den_playback_run_start_selected(bridge, tracks, count, 0u, 0u,
        den_playback_track_is_spoken(bridge, tracks[0], 0u), 0u, 1u, 1u);
    if (err == DEN_OK)
        bridge->queue_mixed_spoken = 1u;
    return err;
}

den_err den_playback_bridge_otg_clear(den_playback_bridge *bridge)
{
    den_prefs *prefs = pb_otg_prefs(bridge);
    den_prefs_otg list;

    if (prefs == NULL)
        return DEN_ERR_STATE;
    list.count = 0u;
    return den_prefs_save_otg(prefs, &list);
}

/* The persisted queue record is 8 KiB of hashes (1,024 tracks): file-static
 * workspace, never a stack frame on either side of the save/restore pair. */

static den_prefs_queue_record s_pb_save_rec;
static den_prefs_queue_record s_pb_restore_rec;
static den_model_track s_pb_restore_resolved[DEN_PLAYBACK_QUEUE_ROWS];
static den_prefs_room_record s_pb_room_save;
static den_prefs_room_record s_pb_room_restore;

static den_playback_room_controls pb_room_controls(const den_ui_router *router)
{
    return (den_playback_room_controls){
        router->now_playing.volume_255, den_ui_router_eq_preset(router),
        den_ui_router_shuffle(router), (uint8_t)den_ui_router_repeat(router),
        den_ui_router_brightness_index(router)
    };
}

static int pb_room_controls_equal(den_playback_room_controls a, den_playback_room_controls b)
{
    return a.volume == b.volume && a.eq_preset == b.eq_preset &&
           a.shuffle == b.shuffle && a.repeat == b.repeat && a.brightness == b.brightness;
}

static den_playback_room_controls pb_saved_controls(const den_prefs_room_record *room)
{
    return (den_playback_room_controls){
        room->volume, room->eq_preset, room->shuffle, room->repeat, room->brightness
    };
}

static den_err pb_save_room(den_playback_bridge *b)
{
    den_prefs_room_record *room = &s_pb_room_save;
    const den_prefs_room_record *saved = &b->room_saved;
    const den_ui_router *router = &b->app->ui_router;
    den_playback_room_controls controls = pb_room_controls(router);
    uint32_t count = den_model_queue_count(&b->queue);
    uint32_t history = b->history_count;
    int same_room = b->room_saved_id == router->listening.room_active;
    den_model_track refs[DEN_PREFS_ROOM_MAX_TRACKS];

    /* Keep current and upcoming rows first if the manifest must be trimmed.
     * The available prefix holds the most recent Prev history. */
    if (count > DEN_PREFS_ROOM_MAX_TRACKS)
        count = DEN_PREFS_ROOM_MAX_TRACKS;
    if (history > DEN_PREFS_ROOM_MAX_TRACKS - count)
        history = DEN_PREFS_ROOM_MAX_TRACKS - count;
    if (count == 0u)
        history = 0u;
    room->count = (uint16_t)(history + count);
    room->cursor = (uint16_t)history;
    room->elapsed_ms = count == 0u || b->gapless_pending ? 0u :
        b->preview ? b->saved_ms : den_model_playback_elapsed(&b->playback);
    room->volume = controls.volume;
    room->eq_preset = controls.eq_preset;
    room->shuffle = controls.shuffle;
    room->repeat = controls.repeat;
    room->brightness = controls.brightness;
    int same = same_room && room->count == saved->count && room->cursor == saved->cursor &&
               room->elapsed_ms == saved->elapsed_ms &&
               pb_room_controls_equal(controls, pb_saved_controls(saved));
    for (uint32_t i = 0u; i < room->count; ++i)
    {
        if (i < history)
            refs[i] = b->history[b->history_count - history + i];
        else if (den_model_queue_row(&b->queue, i - history, &refs[i]) != 1)
            return DEN_ERR_STATE;
        if (same_room && i < saved->count && refs[i] == b->room_saved_refs[i])
            room->hashes[i] = saved->hashes[i];
        else
        {
            struct den_model_library_track_info info;
            if (den_library_bridge_track_info(b->library, refs[i], &info) != 0)
                return DEN_ERR_STATE;
            room->hashes[i] = info.content_hash;
            same = 0;
        }
    }
    if (!same)
    {
        den_err err = den_prefs_save_room(b->app->prefs, router->listening.room_active, room);
        if (err != DEN_OK)
            return err;
        b->room_saved = *room;
        b->room_saved_id = router->listening.room_active;
        for (uint32_t i = 0u; i < room->count; ++i)
            b->room_saved_refs[i] = refs[i];
    }
    b->room_seen = controls;
    b->room_save_pending = 0u;
    return DEN_OK;
}

void den_playback_bridge_service_room(den_playback_bridge *b)
{
    if (b == NULL || !b->rooms_enabled || b->app == NULL || b->app->prefs == NULL ||
        b->library == NULL || !b->library->open)
        return;
    den_playback_room_controls controls = pb_room_controls(&b->app->ui_router);
    den_time_t now = den_time_now();
    if (!pb_room_controls_equal(controls, b->room_seen))
    {
        b->room_seen = controls;
        b->room_save_pending = 1u;
        b->room_save_since = now;
    }
    if (b->room_save_pending != 0u && now - b->room_save_since >= 1000000u &&
        !b->preview && !den_model_queue_carrying(&b->queue))
    {
        if (pb_save_room(b) != DEN_OK)
            b->room_save_since = now;
    }
}

static den_err pb_load_room(den_playback_bridge *b, uint8_t room_id)
{
    den_prefs_room_record *room = &s_pb_room_restore;
    den_err err = den_prefs_load_room(b->app->prefs, room_id, room);
    if (err != DEN_OK)
        return err;
    return den_library_bridge_resolve_hashes(b->library, room->hashes, room->count,
                                             s_pb_restore_resolved);
}

static void pb_reset_run(den_playback_bridge *b)
{
    den_ui_router *router = b->app != NULL ? &b->app->ui_router : NULL;

    den_playback_bridge_stop(b);
    (void)den_model_queue_carry_cancel(&b->queue);
    (void)den_model_queue_clear(&b->queue);
    b->current = DEN_MODEL_TRACK_NONE;
    b->duration_ms = 0u;
    b->current_spoken = 0u;
    b->orig_count = 0u;
    b->history_count = 0u;
    b->playing_number = 0u;
    b->album_sleep_expired = 0u;
    b->queue_mixed_spoken = 0u;
    b->last_clock_valid = 0u;
    if (router != NULL)
    {
        den_ui_now_playing *np = &router->now_playing;
        den_ui_now_playing previous = *np;

        den_ui_now_playing_init(np);
        np->revision = previous.revision + 1u;
        np->blind_mode = previous.blind_mode;
        np->layout = previous.layout;
        np->progress_style = previous.progress_style;
        np->show_format = previous.show_format;
        np->room_override = previous.room_override;
        np->shuffle = previous.shuffle;
        np->repeat = previous.repeat;
        den_ui_router_set_volume(router, previous.volume_255, 0u);
        den_ui_router_set_similar(router, NULL, 0u);
        router->similar_play_pending = 0u;
        b->app->draw_pending = 1u;
    }
}

static void pb_apply_room(den_playback_bridge *b, uint8_t room_id,
                          const den_prefs_room_record *room)
{
    den_model_track *resolved = s_pb_restore_resolved;
    den_ui_router *router = &b->app->ui_router;
    uint32_t start = room->cursor;
    uint32_t cursor = 0u;
    uint32_t count = 0u;
    uint32_t elapsed = room->elapsed_ms;

    /* If the current track disappeared during sync, fall through to the
     * next surviving track, starting it from the beginning. */
    while (start < room->count && resolved[start] == DEN_MODEL_TRACK_NONE)
        ++start;
    if (start != room->cursor)
        elapsed = 0u;
    for (uint32_t i = 0u; i < room->count; ++i)
    {
        if (resolved[i] != DEN_MODEL_TRACK_NONE)
        {
            resolved[count++] = resolved[i];
            if (i < start)
                ++cursor;
        }
    }

    pb_reset_run(b);
    router->listening.room_active = room_id;
    den_ui_router_set_volume(router, room->volume, 0u);
    (void)den_ui_router_set_eq_preset(router, room->eq_preset);
    (void)den_ui_router_set_shuffle(router, room->shuffle);
    (void)den_ui_router_set_repeat(router, (den_ui_np_repeat)room->repeat);
    (void)den_ui_router_set_brightness_index(router, room->brightness);
    b->shuffle_seen = room->shuffle;
    (void)den_model_playback_set_shuffle(&b->playback, room->shuffle);

    if (cursor < count &&
        den_model_queue_set(&b->queue, &resolved[cursor], count - cursor) == 1)
    {
        for (uint32_t i = 0u; i < count; ++i)
        {
            b->orig_slots[i] = resolved[i];
            if (i < cursor)
                den_playback_queue_push_history(b, resolved[i], i + 1u);
        }
        b->orig_count = count;
        b->playing_number = cursor + 1u;
        b->queue_mixed_spoken = 1u;
        den_playback_track_play_current(b, 0u);
        if (b->started)
        {
            if (b->current != resolved[cursor])
                elapsed = 0u;
            if (b->duration_ms != 0u && elapsed > b->duration_ms)
                elapsed = b->duration_ms;
            (void)den_model_playback_seek(&b->playback, elapsed);
            b->pending_seek_ms = elapsed;
            den_playback_nowplaying_update_clock(b);
        }
    }
    den_playback_queue_sync_ui(b);
    if (count == room->count)
    {
        b->room_saved = *room;
        b->room_saved_id = room_id;
        for (uint32_t i = 0u; i < count; ++i)
            b->room_saved_refs[i] = resolved[i];
    }
    b->room_seen = pb_room_controls(router);
    b->room_save_pending = 0u;
    b->app->draw_pending = 1u;
}

den_err den_playback_bridge_switch_room(den_playback_bridge *bridge,
                                        uint8_t room_id)
{
    if (bridge == NULL || room_id >= DEN_PREFS_ROOM_COUNT)
        return DEN_ERR_ARGUMENT;
    if (bridge->app == NULL || bridge->app->prefs == NULL ||
        bridge->library == NULL || !bridge->library->open || bridge->preview ||
        den_model_queue_carrying(&bridge->queue))
        return DEN_ERR_STATE;
    if (bridge->rooms_enabled &&
        room_id == bridge->app->ui_router.listening.room_active)
        return DEN_OK;

    den_prefs *prefs = bridge->app->prefs;
    den_err err = pb_load_room(bridge, room_id);
    if (err == DEN_OK && !bridge->room_restore_failed &&
        (bridge->rooms_enabled || room_id != bridge->app->ui_router.listening.room_active))
        err = pb_save_room(bridge);
    if (err == DEN_OK)
        err = den_prefs_save_active_room(prefs, room_id);
    if (err != DEN_OK)
        return err;

    pb_apply_room(bridge, room_id, &s_pb_room_restore);
    bridge->rooms_enabled = 1u;
    bridge->room_restore_failed = 0u;
    return DEN_OK;
}

void den_playback_bridge_save_queue(den_playback_bridge *bridge)
{
    den_prefs_queue_record *rec = &s_pb_save_rec;
    uint32_t count;
    uint32_t i;

    if ((bridge == NULL) || (bridge->app == NULL)
        || (bridge->app->prefs == NULL) || (bridge->library == NULL))
        return;
    if (bridge->rooms_enabled)
    {
        if (pb_save_room(bridge) != DEN_OK)
        {
            bridge->room_save_pending = 1u;
            bridge->room_save_since = den_time_now();
        }
        return;
    }
    count = den_model_queue_count(&bridge->queue);
    if (count > DEN_PREFS_QUEUE_MAX_TRACKS)
        count = DEN_PREFS_QUEUE_MAX_TRACKS;
    rec->count = (uint16_t)count;
    rec->cursor = 0u;
    rec->elapsed_ms = bridge->preview ? bridge->saved_ms : den_model_playback_elapsed(&bridge->playback);
    for (i = 0u; i < count; ++i)
    {
        struct den_model_library_track_info info;
        den_model_track track = DEN_MODEL_TRACK_NONE;

        rec->hashes[i] = 0u;
        /* Logical rows, not physical slots: the queue ring's head moves
         * as tracks are consumed, and the saved order is play order. */
        if ((den_model_queue_row(&bridge->queue, i, &track) == 1)
            && (den_library_bridge_track_info(bridge->library, track, &info)
                == 0))
        {
            rec->hashes[i] = info.content_hash;
        }
    }
    (void)den_prefs_save_queue(bridge->app->prefs, rec);
}

typedef char den_pb_restore_cap_ok[
    (DEN_PREFS_QUEUE_MAX_TRACKS <= DEN_PLAYBACK_QUEUE_ROWS) ? 1 : -1];

void den_playback_bridge_restore_queue(den_playback_bridge *bridge)
{
    den_prefs_queue_record *rec = &s_pb_restore_rec;
    den_model_track *resolved = s_pb_restore_resolved;
    uint32_t rcount = 0u;
    uint32_t i;
    uint32_t saved_elapsed = 0u;

    if (bridge == NULL)
        return;

    bridge->room_saved_id = DEN_PREFS_ROOM_COUNT;
    bridge->room_save_pending = 0u;
    bridge->rooms_enabled = 0u;
    bridge->room_restore_failed = 0u;

    /* Clear first, before any early return: after a USB reclaim the index
     * may be a different file than the one these track ids came from, and
     * a stale id pointing into the new index is a wrong song (or a track
     * past its end), never a queue worth keeping. Every refusal below
     * therefore restores to the empty queue, not to the previous sync's. */
    pb_reset_run(bridge);
    for (i = 0u; i < DEN_PLAYBACK_QUEUE_ROWS; ++i)
    {
        bridge->slots[i] = DEN_MODEL_TRACK_NONE;
        bridge->orig_slots[i] = DEN_MODEL_TRACK_NONE;
    }
    if (bridge->app != NULL)
        bridge->app->ui_router.listening.room_active = 0u;

    if ((bridge->app == NULL) || (bridge->app->prefs == NULL)
        || (bridge->library == NULL))
        return;
    uint8_t room_id;
    if (den_prefs_load_active_room(bridge->app->prefs, &room_id) == DEN_OK)
    {
        if (pb_load_room(bridge, room_id) == DEN_OK)
        {
            pb_apply_room(bridge, room_id, &s_pb_room_restore);
            bridge->rooms_enabled = 1u;
        }
        else
            bridge->room_restore_failed = 1u;
        return;
    }
    if (den_prefs_load_queue(bridge->app->prefs, rec) != DEN_OK)
        return;
    if (rec->count == 0u)
        return;
    if (rec->count > DEN_PLAYBACK_QUEUE_ROWS)
        rec->count = (uint16_t)DEN_PLAYBACK_QUEUE_ROWS;
    saved_elapsed = rec->elapsed_ms;

    if (den_library_bridge_resolve_hashes(bridge->library, rec->hashes,
                                          rec->count, resolved) != DEN_OK)
        return;
    for (i = 0u; i < (uint32_t)rec->count; ++i)
    {
        if (resolved[i] != DEN_MODEL_TRACK_NONE)
        {
            resolved[rcount] = resolved[i];
            rcount++;
        }
    }
    if (rcount == 0u)
        return;
    if (den_model_queue_set(&bridge->queue, resolved, rcount) != 1)
        return;
    for (i = 0u; i < rcount; ++i)
        bridge->orig_slots[i] = resolved[i];
    bridge->orig_count = rcount;
    bridge->playing_number = 1u;
    bridge->current = resolved[0];
    bridge->current_spoken = den_playback_track_is_spoken(bridge, resolved[0], 0u);
    bridge->queue_mixed_spoken = 1u;
    den_playback_queue_sync_ui(bridge);
    /* Restored silent: the start itself carries paused intent, so the
     * output is never begun and the play bit never flips on the way. */
    den_playback_track_play_current(bridge, 0u);
    /* Restored paused (pause stamp for the codec's lazy power-off). */
    den_playback_audio_note_pause(bridge);
    if (saved_elapsed > 0u)
    {
        (void)den_model_playback_seek(&bridge->playback, saved_elapsed);
        bridge->pending_seek_ms = saved_elapsed;
        /* den_playback_track_play_current already tried the dedicated spoken resume. The
         * queue position is only its fallback: USB stop can append a newer
         * resume after the queue was saved, so apply that record last. Read
         * the model back as well so a newer zero position clears the pending
         * queue seek instead of leaving it armed for the next service pass. */
        den_playback_audio_resume_restore(bridge);
        bridge->pending_seek_ms =
            den_model_playback_elapsed(&bridge->playback);
    }
    /* Restored paused so rebooting never blasts audio unexpectedly. */
    bridge->running = 0u;
    bridge->app->ui_router.now_playing.playing = 0u;
    bridge->ui_playing = 0u;
    den_playback_audio_silence(bridge);
    den_playback_nowplaying_update_clock(bridge);
}

int den_playback_bridge_play_similar(den_playback_bridge *bridge,
                                     uint8_t start_index)
{
    uint8_t count = 0u;
    const den_model_track *tracks;
    uint32_t idx;

    if ((bridge == NULL) || (bridge->library == NULL))
        return 0;
    tracks = den_library_bridge_similar_tracks(bridge->library, &count);
    if ((tracks == NULL) || (count == 0u))
        return 0;
    idx = (start_index < count) ? (uint32_t)start_index : 0u;
    return den_playback_run_start_selected(bridge, tracks, count, idx, idx,
                                 0u, 0u, 0u, 1u) == DEN_OK;
}
