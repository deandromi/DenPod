/* den_playback_bridge.c — see den_playback_bridge.h.
 *
 * The playback family's core glue: init and binds, the public play/stop, the
 * service pass that mirrors the UI's bits into the model and advances one
 * bounded step, Next, seek (the per-format byte-offset dispatch), scrub, and
 * the lyric-seek gestures. The feature modules live in the den_playback_*.c
 * files beside this one. */

#include "den_playback_bridge.h"
#include "den_playback_util.h"
#include "den_playback_queue.h"
#include "den_playback_run.h"
#include "den_playback_listening.h"
#include "den_playback_quiz.h"
#include "den_playback_audio.h"
#include "den_playback_nowplaying.h"
#include "den_playback_prefetch.h"
#include "den_playback_stream.h"
#include "den_playback_track.h"
#include "den_library_bridge.h"
#include "den_model_queue.h"
#include "den_time.h"
#include <stddef.h>

void den_playback_bridge_set_sleep_timer_minutes(den_playback_bridge *bridge,
                                                 uint8_t minutes)
{
    /* The device root now owns the single sleep timer; the bridge keeps only
     * the album-end expiry flag. This stays as a source-compatible no-op for
     * the settings import. */
    (void)bridge;
    (void)minutes;
}

/* --- the public surface -------------------------------------------------- */

void den_playback_bridge_init(den_playback_bridge *bridge, den_app *app)
{
    if (bridge == NULL)
        return;
    bridge->app = app;
    bridge->library = NULL;
    bridge->codec = NULL;
    bridge->i2s = NULL;
    bridge->i2s_write_fn = NULL;
    bridge->i2s_active_fn = NULL;
    bridge->queue_refresh_pending = 0u;
    bridge->queue_synced_selected = 0u;
    bridge->queue_synced_first = 0u;
    bridge->decoded_pcm = 0u;
    bridge->pmu = NULL;
    bridge->codec_powered_down = 0u;
    bridge->pause_since_valid = 0u;
    bridge->pause_since_ms = 0u;
    bridge->last_clock_ms = 0u;
    bridge->last_clock_sec = 0u;
    bridge->last_clock_valid = 0u;
    bridge->prefetch_bursts = 0u;
    bridge->prefetch_reads = 0u;
    den_playback_prefetch_flush(bridge);
    bridge->i2s_batch_len = 0u;
    bridge->i2s_batch_accepted = 0u;
    bridge->i2s_batch_chunk_count = 0u;
    bridge->read = NULL;
    bridge->read_context = NULL;
    bridge->file_length = 0u;
    bridge->file_offset = 0u;
    bridge->window_len = 0u;
    bridge->window_pos = 0u;
    bridge->sample_rate = 0u;
    bridge->format = DEN_INDEX_FORMAT_UNKNOWN;
    bridge->playing_number = 0u;
    bridge->duration_ms = 0u;
    bridge->preview = 0u;
    bridge->current = DEN_MODEL_TRACK_NONE;
    bridge->current_hash = 0u;
    bridge->current_artist_id = 0u;
    bridge->current_album_id = 0u;
    bridge->consecutive_bad_tracks = 0u;
    bridge->pending_seek_ms = 0u;
    bridge->lyric_seek_waiting = 0u;
    bridge->seek_waiting_for_frame = 0u;
    bridge->gapless_tail_chunks = 0u;
    bridge->gapless_pending = 0u;
    bridge->lyric_user_scrolled = 0u;
    bridge->eq_custom_seen = 0u;
    bridge->album_sleep_expired = 0u;
    bridge->lyric_last_active = 0u;
    bridge->orig_count = 0u;
    bridge->shuffle_seen = 0u;
    bridge->rooms_enabled = 0u;
    bridge->room_restore_failed = 0u;
    bridge->room_saved_id = DEN_PREFS_ROOM_COUNT;
    bridge->room_save_pending = 0u;
    bridge->published_spoken = 0u;
    bridge->rng_state = 0x13579BDFu;
    bridge->history_count = 0u;
    bridge->track_source = NULL;
    bridge->track_source_context = NULL;
    bridge->rg_mode_seen = (uint8_t)DEN_UI_RG_OFF;
    bridge->rg_scanned = 0u;
    den_audio_rg_init(&bridge->track_rg);
    bridge->i2s_out_pos = 0u;
    bridge->i2s_chunk = 0u;
    bridge->i2s_draining = 0u;
    bridge->vol_overlay_until_us = 0u;
    bridge->vol_visible_seen = 0u;
    den_playback_audio_cut(bridge);
    bridge->speed_frame_fraction = 0u;
    den_playback_audio_set_speed(bridge, 0u);
    for (uint32_t i = 0u; i < DEN_PLAYBACK_RING_CHUNKS; ++i)
        bridge->chunk_speed_level[i] = 0u;
    bridge->last_vol_255 = 0u;
    bridge->last_vol_limit = 0u;
    bridge->volume_dirty = 0u;
    bridge->volume_dirty_since_us = 0u;
    bridge->ms_rem_acc = 0u;
    bridge->eq_preset_seen = 0u;
    bridge->current_spoken = 0u;
    bridge->scrobble_played_ms = 0u;
    bridge->scrobble_logged = 0u;
    bridge->started = 0u;
    bridge->running = 0u;
    bridge->finished = 0u;
    bridge->ui_playing = 0u;
    bridge->have_levels = 0u;
    bridge->eq_ready = 0u;
    bridge->refused = 0u;

    (void)den_model_queue_init(&bridge->queue, bridge->slots,
                               DEN_PLAYBACK_QUEUE_ROWS);
    (void)den_model_playback_init(&bridge->playback);
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    bridge->eq_ready = (uint8_t)den_audio_eq_init(&bridge->eq,
                                                  DEN_AUDIO_EQ_RATE_44100);
    den_playback_audio_sync_equaliser(bridge, 1u);
}

void den_playback_bridge_bind_library(den_playback_bridge *bridge,
                                      struct den_library_bridge *library)
{
    if (bridge != NULL)
    {
        if (bridge->library != library)
            bridge->room_saved_id = DEN_PREFS_ROOM_COUNT;
        bridge->library = library;
    }
}

den_err den_playback_bridge_play(den_playback_bridge *bridge, uint8_t format,
                                 den_playback_read_fn read, void *context,
                                 uint64_t length)
{
    /* A direct play is an explicit sounding start, as it always was. */
    den_err err = den_playback_track_start_stream(bridge, format, read, context, length, -1, 1u);
    if (err == DEN_OK)
        den_playback_queue_set_premiere(bridge, 0u);
    return err;
}

void den_playback_bridge_stop(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;
    den_playback_queue_set_premiere(bridge, 0u);
    if (bridge->preview)
    {
        bridge->preview = 0u;
        bridge->current = bridge->saved_track;
        bridge->app->ui_router.quiz[0].playing = 0u;
        den_playback_track_stop_stream(bridge, 0u);
    }
    else den_playback_track_stop_stream(bridge, 1u);
    bridge->consecutive_bad_tracks = 0u;
    if (bridge->app != NULL)
        bridge->app->ui_router.now_playing.playing = 0u;
    (void)den_playback_audio_service_transition(bridge);
}

/* Explicit mapping between the UI repeat vocabulary (OFF=0, ALL=1, ONE=2) and
 * the model repeat vocabulary (OFF=0, ONE=1, ALL=2). */

static den_model_repeat pb_model_repeat(den_ui_np_repeat ui)
{
    switch (ui)
    {
    case DEN_UI_NP_REPEAT_ALL:
        return DEN_MODEL_REPEAT_ALL;
    case DEN_UI_NP_REPEAT_ONE:
        return DEN_MODEL_REPEAT_ONE;
    case DEN_UI_NP_REPEAT_OFF:
    default:
        return DEN_MODEL_REPEAT_OFF;
    }
}

void den_playback_bridge_service(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;

    if (bridge->app != NULL)
    {
        if (den_playback_quiz_service(bridge))
        {
            (void)den_playback_audio_service_transition(bridge);
            return;
        }
        if (bridge->app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING &&
            bridge->app->ui_router.now_playing.view == DEN_UI_NP_VIEW_QUEUE)
        {
            if (bridge->queue_refresh_pending)
                den_playback_queue_sync_ui(bridge);
            else
                den_playback_queue_sync_ui_if_scrolled(bridge);
        }
        uint8_t ui = (bridge->app->ui_router.now_playing.playing != 0u) ? 1u
                                                                       : 0u;

        /* The volume is mirrored before the play/pause edge: a start calls
         * den_playback_audio_begin, which writes the knob, and a change serviced after
         * that would look like no change at all and lose the store append. */
        den_playback_audio_sync_equaliser(bridge, 0u);
        den_playback_run_sync_shuffle(bridge);
        (void)den_model_playback_set_repeat(
            &bridge->playback,
            pb_model_repeat(den_playback_queue_repeat_for_run(bridge)));
        den_playback_audio_service_volume(bridge);

        if (ui != bridge->ui_playing)
        {
            bridge->ui_playing = ui;
            if (bridge->started != 0u)
                bridge->running = ui;
            if (ui == 0u)
            {
                /* Pausing flushes a debounced volume write at once. */
                den_playback_audio_volume_flush(bridge);
                /* §6.8: a spoken track's position is written when the person
                 * pauses it, not only when it ends. Pausing keeps the clock's
                 * elapsed_ms intact so resuming continues mid-track. */
                den_playback_stream_retire_dma(bridge);
                if (bridge->i2s_inflight == 0u)
                    den_playback_audio_resume_save(bridge);
                if (bridge->started == 0u)
                    (void)den_model_playback_stop(&bridge->playback);
                den_playback_audio_silence(bridge);
                bridge->fade_resume_pending = (uint8_t)(bridge->i2s_inflight != 0u);
                /* The pause the lazy codec power-off counts from, and a
                 * paused burst stops reading: the HDD may sleep on the
                 * buffered bytes while the person is paused. */
                den_playback_audio_note_pause(bridge);
                bridge->prefetch_filling = 0u;
            }
            else if (bridge->current != DEN_MODEL_TRACK_NONE)
            {
                if (bridge->started != 0u)
                {
                    den_playback_audio_begin(bridge);
                }
                else
                {
                    /* The Play edge itself is the intent to sound. */
                    den_playback_track_play_current(bridge, 1u);
                    if (bridge->started != 0u)
                    {
                        bridge->running = 1u;
                        bridge->ui_playing = 1u;
                    }
                    else
                    {
                        bridge->ui_playing = 0u;
                        bridge->app->ui_router.now_playing.playing = 0u;
                    }
                }
            }
        }
    }

    den_playback_audio_power_service(bridge);
    if (!den_playback_audio_service_transition(bridge))
        den_playback_stream_step(bridge);
    den_playback_nowplaying_update_clock(bridge);
}

int den_playback_bridge_next(den_playback_bridge *bridge)
{
    if ((bridge == NULL) || (den_model_queue_count(&bridge->queue) == 0u))
        return 0;
    /* Mid-carry a manual Next is ignored, exactly as Prev is: the carry's
     * own acts are the only ones happening (§6.5), and Menu must still be
     * able to put the row back. Only an automatic track end resolves a
     * carry (pb_drop_carry_at_track_end). */
    if (den_model_queue_carrying(&bridge->queue) != 0)
        return 0;
    /* A person's Next ends the failing run: the count belongs to one attempt
     * at one queue, not to the bridge's life. */
    bridge->consecutive_bad_tracks = 0u;
    den_playback_track_advance_to_next(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
}

uint32_t den_playback_bridge_elapsed(const den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return 0u;
    return den_model_playback_elapsed(&bridge->playback);
}

void den_playback_bridge_set_track_source(den_playback_bridge *bridge,
                                          den_playback_track_source_fn fn,
                                          void *context)
{
    if (bridge == NULL)
        return;
    bridge->track_source = fn;
    bridge->track_source_context = context;
}

den_err den_playback_bridge_seek_ms(den_playback_bridge *bridge,
                                    uint32_t target_ms)
{
    uint32_t rate;
    uint32_t target_sample;
    uint64_t byte_off = 0u;
    uint32_t actual;
    uint8_t wait_for_frame = 0u;

    if ((bridge == NULL) || (bridge->started == 0u) || bridge->gapless_pending)
        return DEN_ERR_STATE;
    if ((bridge->duration_ms != 0u) && (target_ms > bridge->duration_ms))
        target_ms = bridge->duration_ms;
    rate = (bridge->sample_rate != 0u) ? bridge->sample_rate : 44100u;
    target_sample = den_playback_udiv64((uint64_t)target_ms * (uint64_t)rate, 1000u);

    actual = target_sample;
    switch (bridge->format)
    {
    case DEN_INDEX_FORMAT_WAV:
        if (den_wav_seek(&bridge->decoder.wav, target_sample, &byte_off) != 0)
            return DEN_ERR_STATE;
        break;
    case DEN_INDEX_FORMAT_AIFF:
        if (den_aiff_seek(&bridge->decoder.aiff, target_sample, &byte_off) != 0)
            return DEN_ERR_STATE;
        break;
    case DEN_INDEX_FORMAT_ALAC:
        if (den_alac_seek(&bridge->decoder.alac, target_sample, &byte_off,
                          &actual)
            != 0)
            return DEN_ERR_STATE;
        break;
    case DEN_INDEX_FORMAT_AAC:
        if (den_aac_seek(&bridge->decoder.aac, target_sample, &byte_off,
                         &actual)
            != 0)
        {
            uint64_t span = bridge->file_length;
            byte_off =
                (bridge->duration_ms != 0u)
                    ? (uint64_t)den_playback_udiv64(span * (uint64_t)target_ms,
                                          bridge->duration_ms)
                    : 0u;
            if (den_aac_seek_reset_adts(&bridge->decoder.aac, target_sample)
                != 0)
                return DEN_ERR_STATE;
            actual = target_sample;
        }
        break;
    case DEN_INDEX_FORMAT_FLAC:
    {
        uint64_t start_off = bridge->decoder.flac.first_frame_offset;
        uint64_t span;

        if (den_flac_seek_reset(&bridge->decoder.flac) != 0)
            return DEN_ERR_STATE;
        if (start_off > bridge->file_length)
            start_off = 0u;
        span = bridge->file_length - start_off;
        byte_off = (bridge->duration_ms != 0u)
                       ? (start_off
                          + (uint64_t)den_playback_udiv64(span * (uint64_t)target_ms,
                                                bridge->duration_ms))
                       : start_off;
        wait_for_frame = 1u;
        break;
    }
    case DEN_INDEX_FORMAT_MP3:
    {
        uint64_t start_off = bridge->decoder.mp3.audio_start_offset;
        uint64_t span;
        uint8_t used_anchor = 0u;

        if (start_off > bridge->file_length)
            start_off = 0u;
        if ((bridge->library != NULL)
            && (bridge->current != DEN_MODEL_TRACK_NONE)
            && (bridge->duration_ms != 0u))
        {
            /* The twelve anchors are endpoint-inclusive — the first and
             * last frame offsets, evenly spaced by the writer over
             * DEN_INDEX_SEEK_ANCHORS - 1 intervals, not twelve segments
             * with a thirteenth anchor nobody wrote. Segments are the
             * intervals between anchors. */
            uint32_t anchor = den_playback_udiv64(
                (uint64_t)target_ms * (DEN_INDEX_SEEK_ANCHORS - 1u),
                bridge->duration_ms);
            uint64_t a0 = 0u;
            uint64_t a1 = 0u;

            if (anchor >= DEN_INDEX_SEEK_ANCHORS)
                anchor = DEN_INDEX_SEEK_ANCHORS - 1u;
            if (den_library_bridge_seek_anchor(bridge->library, bridge->current,
                                               anchor, &a0)
                == DEN_INDEX_OK)
            {
                if (a0 < start_off)
                    a0 = start_off;
                byte_off = a0;
                if ((anchor + 1u < DEN_INDEX_SEEK_ANCHORS)
                    && (den_library_bridge_seek_anchor(bridge->library,
                                                       bridge->current,
                                                       anchor + 1u, &a1)
                        == DEN_INDEX_OK)
                    && (a1 > a0) && (a1 <= bridge->file_length))
                {
                    uint32_t seg_start = den_playback_udiv64(
                        (uint64_t)bridge->duration_ms * anchor,
                        (DEN_INDEX_SEEK_ANCHORS - 1u));
                    uint32_t seg_end = den_playback_udiv64(
                        (uint64_t)bridge->duration_ms * (anchor + 1u),
                        (DEN_INDEX_SEEK_ANCHORS - 1u));
                    uint32_t seg_len =
                        (seg_end > seg_start) ? (seg_end - seg_start) : 1u;
                    uint32_t into = (target_ms > seg_start)
                                        ? (target_ms - seg_start)
                                        : 0u;

                    byte_off = a0 + (uint64_t)den_playback_udiv64((a1 - a0) * into,
                                                        seg_len);
                }
                used_anchor = 1u;
            }
        }
        if (used_anchor == 0u)
        {
            span = bridge->file_length - start_off;
            byte_off = (bridge->duration_ms != 0u)
                           ? (start_off
                              + (uint64_t)den_playback_udiv64(span * (uint64_t)target_ms,
                                                    bridge->duration_ms))
                           : start_off;
        }
        if (den_mp3_seek_reset(&bridge->decoder.mp3, target_sample) != 0)
            return DEN_ERR_STATE;
        break;
    }
    default:
        return DEN_ERR_UNSUPPORTED;
    }

    bridge->i2s_inflight = 0u;
    bridge->pending_seek_ms = 0u;
    bridge->lyric_seek_waiting = 0u;
    bridge->seek_waiting_for_frame = wait_for_frame;
    if (byte_off > bridge->file_length)
        byte_off = bridge->file_length;
    bridge->file_offset = byte_off;
    bridge->window_len = 0u;
    bridge->window_pos = 0u;
    bridge->finished = 0u;
    bridge->i2s_out_pos = 0u;
    bridge->i2s_draining = 0u;
    bridge->i2s_batch_len = 0u;
    bridge->i2s_batch_accepted = 0u;
    bridge->i2s_batch_chunk_count = 0u;
    bridge->last_clock_valid = 0u;
    /* A seek flushes the prefetch ring and re-seeds segment 0 at the new
     * file position; bursts resume from there on the next passes. */
    den_playback_prefetch_flush(bridge);
    den_playback_prefetch_seed_segment(bridge, 0u, bridge->current,
                             (uint8_t)bridge->format, bridge->read,
                             bridge->read_context, bridge->file_length,
                             byte_off);
    bridge->prefetch_segment_count = 1u;
    bridge->gapless_tail_chunks = 0u;
    bridge->gapless_pending = 0u;
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    (void)den_audio_eq_reset(&bridge->eq);
    den_playback_audio_set_speed(bridge, 0u);
    bridge->speed_frame_fraction = 0u;
    /* The ring is empty but the transmitter may still hold the old
     * position's DMA halves: stop/start it so stale audio cannot play
     * into the new position. Only while actually sounding — a paused
     * seek leaves the (already stopped) transmitter alone. */
    if (bridge->running != 0u && bridge->audio_unmuted != 0u
        && den_playback_audio_i2s_ready(bridge) != 0u)
    {
        den_playback_audio_silence(bridge);
        den_playback_audio_begin(bridge);
        (void)den_playback_audio_service_transition(bridge);
    }
    bridge->ms_rem_acc = 0u;
    if (wait_for_frame)
    {
        /* FLAC lands on the next decoded frame, which only arrives once
         * playback resumes. While paused no frame will come, so mirror the
         * target into the model and the Now Playing clock now: the elapsed
         * time, the progress bar and repeated Next/Prev scrubs advance
         * smoothly, and the decode pull refines to the exact frame on
         * resume. A running seek keeps waiting for the landing frame. */
        if (bridge->running == 0u)
        {
            (void)den_model_playback_seek(&bridge->playback, target_ms);
            den_playback_nowplaying_update_clock(bridge);
        }
        return DEN_ERR_BUSY;
    }
    if (bridge->format == DEN_INDEX_FORMAT_ALAC ||
        bridge->format == DEN_INDEX_FORMAT_AAC)
        target_ms = den_playback_udiv64((uint64_t)actual * 1000u, rate);
    (void)den_model_playback_seek(&bridge->playback, target_ms);
    den_playback_nowplaying_update_clock(bridge);
    return DEN_OK;
}

void den_playback_bridge_scrub_step(den_playback_bridge *bridge,
                                    int32_t direction,
                                    uint32_t hold_elapsed_ms)
{
    uint32_t cur;
    uint32_t step;
    uint32_t target;

    if ((bridge == NULL) || (bridge->started == 0u))
        return;
    if (hold_elapsed_ms < 1500u)
        step = 2000u;
    else if (hold_elapsed_ms < 3500u)
        step = 5000u;
    else if (hold_elapsed_ms < 6000u)
        step = 15000u;
    else
        step = 30000u;

    cur = den_model_playback_elapsed(&bridge->playback);
    if (direction >= 0)
    {
        target = cur + step;
        if ((bridge->duration_ms != 0u) && (target > bridge->duration_ms))
            target = bridge->duration_ms;
    }
    else
    {
        target = (cur > step) ? (cur - step) : 0u;
    }
    if (bridge->app != NULL)
        bridge->app->ui_router.now_playing.scrub_active = 1u;
    (void)den_playback_bridge_seek_ms(bridge, target);
}

void den_playback_bridge_scrub_end(den_playback_bridge *bridge)
{
    if ((bridge != NULL) && (bridge->app != NULL))
        bridge->app->ui_router.now_playing.scrub_active = 0u;
}

void den_playback_bridge_note_lyric_scroll(den_playback_bridge *bridge)
{
    if (bridge != NULL)
        bridge->lyric_user_scrolled = 1u;
}

void den_playback_bridge_reset_lyric_scroll(den_playback_bridge *bridge)
{
    uint32_t act;
    uint32_t first;
    uint32_t max_first;

    if (bridge == NULL)
        return;
    bridge->lyric_user_scrolled = 0u;
    if ((bridge->app == NULL) || (bridge->library == NULL))
        return;
    bridge->app->ui_router.now_playing.lyric_browsing = 0u;
    act = bridge->app->ui_router.now_playing.lyric_active;
    first = (act < bridge->library->lyric_count && act > 1u) ? (act - 1u) : 0u;
    max_first = (bridge->library->lyric_count > DEN_UI_NP_LYRIC_ROWS)
                    ? (bridge->library->lyric_count - DEN_UI_NP_LYRIC_ROWS)
                    : 0u;
    if (first > max_first)
        first = max_first;
    bridge->app->ui_router.now_playing.lyric_first = first;
    bridge->lyric_last_active = act;
}

den_err den_playback_bridge_seek_lyric(den_playback_bridge *bridge,
                                       uint32_t lyric_index)
{
    uint32_t target_ms;
    den_err err;

    if ((bridge == NULL) || (bridge->library == NULL)
        || (lyric_index >= bridge->library->lyric_count))
        return DEN_ERR_ARGUMENT;
    if (!bridge->started || bridge->gapless_pending || bridge->preview ||
        bridge->current == DEN_MODEL_TRACK_NONE)
    {
        /* No stream to seek in: leave manual browsing rather than
         * stranding the Lyrics view on a refused seek. */
        den_playback_bridge_reset_lyric_scroll(bridge);
        return DEN_ERR_STATE;
    }

    target_ms = bridge->library->lyric_times_ms[lyric_index];
    err = den_playback_bridge_seek_ms(bridge, target_ms);
    if (err == DEN_ERR_STATE && !bridge->decoded_pcm)
    {
        /* A restored, paused stream has not parsed its header. Keep the
         * request (including timestamp zero) until the first decoded unit. */
        bridge->pending_seek_ms = target_ms;
        err = DEN_ERR_BUSY;
    }

    if (err == DEN_OK)
        den_playback_bridge_reset_lyric_scroll(bridge);
    else if (err == DEN_ERR_BUSY)
        bridge->lyric_seek_waiting = 1u;
    else
    {
        if (err == DEN_ERR_STATE)
        {
            /* A refused seek must not leave the Lyrics view stuck in
             * manual browsing: snap back to live follow cleanly. */
            den_playback_bridge_reset_lyric_scroll(bridge);
        }
        return err;
    }

    if (!bridge->running)
    {
        bridge->running = 1u;
        bridge->ui_playing = 1u;
        if (bridge->app != NULL)
            bridge->app->ui_router.now_playing.playing = 1u;
        den_playback_audio_begin(bridge);
    }
    return err;
}
