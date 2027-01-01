/* den_playback_track.c — one track's lifecycle: starting and stopping a
 * stream, playing the queue's current row (with the failure budget and the
 * lookahead-segment adoption), the automatic advance, the gapless prepare
 * that stages the next track out of the prefetch ring, and the spoken-audio
 * path test. */

#include "den_playback_track.h"
#include "den_playback_bridge.h"
#include "den_playback_queue.h"
#include "den_playback_run.h"
#include "den_playback_audio.h"
#include "den_playback_nowplaying.h"
#include "den_playback_prefetch.h"
#include "den_playback_stream.h"
#include "den_library_bridge.h"
#include "den_model_queue.h"

static void pb_stop_stream_ex(den_playback_bridge *b,
                              uint8_t save_resume,
                              uint8_t flush_prefetch);

/* An automatic track end cannot advance while a row is carried: the model
 * refuses the advance and tells the caller to end the carry first. The
 * firmware ends it by dropping the row where it lands (§6.5's Centre: the
 * wheel moves already made stand), publishes the cleared UI flag, and
 * persists the queue, so the advance that follows is the ordinary one.
 * Manual gestures never reach this helper: Next and Prev are refused
 * mid-carry at the bridge surface, so Menu cancellation stays available. */

static void pb_drop_carry_at_track_end(den_playback_bridge *b)
{
    if (den_model_queue_carrying(&b->queue) == 0)
        return;
    (void)den_model_queue_carry_drop(&b->queue);
    if (b->app != NULL)
        b->app->ui_router.now_playing.queue_carrying = 0u;
    den_playback_bridge_save_queue(b);
}

/* Advance the queue (or wrap under Repeat All) without starting playback.
 * Returns 1 when a next track is staged at row 0, or 0 when playback stopped. */

static int pb_advance_queue_step(den_playback_bridge *b)
{
    den_ui_np_repeat rep = den_playback_queue_repeat_for_run(b);

    pb_drop_carry_at_track_end(b);
    den_model_track prev = b->current;
    uint32_t prev_num = b->playing_number;

    if ((b->library != NULL) && (den_model_queue_advance(&b->queue) == 1)
        && (den_model_queue_count(&b->queue) != 0u))
    {
        if (prev != DEN_MODEL_TRACK_NONE)
        {
            den_playback_queue_push_history(b, prev, prev_num);
            den_playback_audio_resume_save(b);
            b->current = DEN_MODEL_TRACK_NONE;
        }
        if (b->playing_number != 0u)
            ++b->playing_number;
        den_model_playback_start(&b->playback);
        return 1;
    }
    if ((b->library != NULL) && (rep == DEN_UI_NP_REPEAT_ALL)
        && (b->orig_count > 0u)
        && (den_model_queue_set(&b->queue, b->orig_slots, b->orig_count) == 1))
    {
        if (prev != DEN_MODEL_TRACK_NONE)
        {
            den_playback_queue_push_history(b, prev, prev_num);
            den_playback_audio_resume_save(b);
            b->current = DEN_MODEL_TRACK_NONE;
        }
        if (b->shuffle_seen != 0u)
        {
            den_playback_run_shuffle_slots(b, 0u, (uint32_t)den_model_queue_count(&b->queue));
        }
        b->playing_number = 1u;
        den_model_playback_start(&b->playback);
        return 1;
    }
    den_playback_queue_set_premiere(b, 0u);
    den_playback_track_stop_stream(b, 1u);
    den_playback_queue_sync_ui(b);
    if (b->app != NULL)
        b->app->ui_router.now_playing.playing = 0u;
    return 0;
}

static uint8_t pb_lower_ascii(char c)
{
    return (uint8_t)(((c >= 'A') && (c <= 'Z')) ? (c + ('a' - 'A')) : c);
}

static uint8_t pb_prefix_ci(const char *s, const char *prefix)
{
    uint32_t i = 0u;

    while (prefix[i] != '\0')
    {
        if (pb_lower_ascii(s[i]) != (uint8_t)prefix[i])
            return 0u;
        ++i;
    }
    return 1u;
}

uint8_t den_playback_track_is_spoken(den_playback_bridge *b, den_model_track track,
                                     uint8_t fallback)
{
    char path[512];
    const char *p;

    if ((b->library == NULL)
        || (den_model_library_path(&b->library->library, track, path,
                                   sizeof path)
            != DEN_MODEL_LIBRARY_OK))
    {
        return fallback;
    }
    p = (path[0] == '/') ? &path[1] : path;
    return (pb_prefix_ci(p, "podcasts/") || pb_prefix_ci(p, "audiobooks/"))
               ? 1u
               : 0u;
}

void den_playback_track_play_current(den_playback_bridge *b, uint8_t start_playing)
{
    for (;;)
    {
        den_model_track track = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;
        den_library_read_fn read = NULL;
        void *context = NULL;
        uint64_t length = 0u;
        uint8_t has_source;
        int32_t adopt_index = -1;

        if ((b->library == NULL)
            || (den_model_queue_playing(&b->queue, &track) != 1))
        {
            den_playback_track_stop_stream(b, 1u);
            return;
        }
        has_source = ((b->track_source != NULL)
                      || (b->library->has_filesystem != 0u))
                         ? 1u
                         : 0u;
        if (den_library_bridge_track_info(b->library, track, &info) != 0)
        {
            if (has_source != 0u)
            {
                if ((den_playback_prefetch_record_failure(b, 0u, 3u, (uint64_t)track) != 0)
                    && (pb_advance_queue_step(b) != 0))
                {
                    continue;
                }
                return;
            }
            den_playback_track_stop_stream(b, 1u);
            return;
        }
        if ((info.flags & DEN_INDEX_FLAG_UNPLAYABLE) != 0u)
        {
            if ((den_playback_prefetch_record_failure(b, (uint16_t)info.format, 5u,
                                         info.content_hash)
                 != 0)
                && (pb_advance_queue_step(b) != 0))
            {
                continue;
            }
            return;
        }
        /* A lookahead segment for exactly this track is already in the
         * ring (its source was resolved when the burst opened it): reuse
         * its bytes and its resolution instead of resolving again. The
         * transition then reads zero bytes from storage. */
        if ((b->prefetch_segment_count >= 2u)
            && (b->prefetch_segments[1].valid != 0u)
            && (b->prefetch_segments[1].track == track)
            && (b->prefetch_segments[1].format == info.format))
        {
            adopt_index = 1;
            read = b->prefetch_segments[1].read;
            context = b->prefetch_segments[1].read_context;
            length = b->prefetch_segments[1].file_len;
        }
        if ((adopt_index < 0)
            && (den_playback_prefetch_resolve_source(b, track, &read, &context, &length) != 0))
        {
            /* A host suite without an audio source keeps queue & screen intact. */
            if (has_source != 0u)
            {
                if ((den_playback_prefetch_record_failure(b, (uint16_t)info.format, 4u,
                                             info.content_hash)
                     != 0)
                    && (pb_advance_queue_step(b) != 0))
                {
                    continue;
                }
                return;
            }
            den_playback_track_stop_stream(b, 1u);
            return;
        }

        /* A different track begins: the one leaving keeps its position if it was
         * spoken audio (§6.8). */
        if ((b->current != DEN_MODEL_TRACK_NONE) && (b->current != track))
            den_playback_audio_resume_save(b);

        b->current = track;
        if (b->queue_mixed_spoken != 0u)
            b->current_spoken = den_playback_track_is_spoken(b, track, b->current_spoken);
        b->scrobble_played_ms = 0u;
        b->scrobble_logged = 0u;
        if (den_playback_track_start_stream(b, info.format, read, context, length, adopt_index,
                            start_playing)
            != DEN_OK)
        {
            if ((den_playback_prefetch_record_failure(b, (uint16_t)info.format, 1u,
                                         info.content_hash)
                 != 0)
                && (pb_advance_queue_step(b) != 0))
            {
                continue;
            }
            b->current = DEN_MODEL_TRACK_NONE;
            return;
        }
        den_playback_nowplaying_load_lrc(b);
        den_playback_queue_sync_ui(b);
        den_playback_audio_resume_restore(b);
        return;
    }
}

void den_playback_track_advance_to_next(den_playback_bridge *b)
{
    /* The intent is the sounding state at the moment of the advance,
     * captured explicitly: an automatic advance is sounding, and a
     * person's Next while paused stages the new track silently. */
    uint8_t start_playing = b->running;

    if (pb_advance_queue_step(b) != 0)
        den_playback_track_play_current(b, start_playing);
}

void den_playback_track_on_failure(den_playback_bridge *b, uint16_t code,
                                   uint32_t detail, uint64_t ctx)
{
    if (b->preview)
    {
        den_playback_track_stop_stream(b, 0u);
        b->app->ui_router.quiz[0].save.stage = DEN_QUIZ_ERROR;
        return;
    }
    if (den_playback_prefetch_record_failure(b, code, detail, ctx) != 0)
        den_playback_track_advance_to_next(b);
}

int den_playback_track_gapless_prepare_next(den_playback_bridge *b)
{
    den_ui_np_repeat rep = den_playback_queue_repeat_for_run(b);
    den_ui_root_sleep sleep_mode = DEN_UI_SLEEP_OFF;
    den_model_track next_track = DEN_MODEL_TRACK_NONE;
    struct den_model_library_track_info info;
    den_library_read_fn read = NULL;
    void *context = NULL;
    uint64_t length = 0u;
    uint32_t tail;
    uint8_t transition = 0u;
    uint8_t adopt_segment = 0u;

    if (b->library == NULL)
        return 0;
    /* Before the gapless decision: a natural end resolves a carry by
     * dropping it in place, after which Repeat One, Repeat All, the
     * ordinary next row and End-of-album sleep all decide as usual. */
    pb_drop_carry_at_track_end(b);

    if (b->app != NULL)
    {
        sleep_mode = den_ui_router_sleep_mode(&b->app->ui_router);
    }

    if (rep == DEN_UI_NP_REPEAT_ONE)
    {
        if (b->current == DEN_MODEL_TRACK_NONE)
            return 0;
        if (sleep_mode == DEN_UI_SLEEP_ALBUM)
            return 0;
        next_track = b->current;
        transition = 0u;
    }
    else if (den_model_queue_next(&b->queue, &next_track) == 1)
    {
        if (sleep_mode == DEN_UI_SLEEP_ALBUM)
        {
            struct den_model_library_track_info next_info;
            if ((den_library_bridge_track_info(b->library, next_track,
                                               &next_info)
                 == 0)
                && (next_info.album_id != b->current_album_id))
            {
                return 0;
            }
        }
        transition = 1u;
    }
    else if ((rep == DEN_UI_NP_REPEAT_ALL) && (b->orig_count > 0u)
             && (sleep_mode != DEN_UI_SLEEP_ALBUM))
    {
        if (b->shuffle_seen != 0u)
            return 0;
        next_track = b->orig_slots[0];
        transition = 2u;
    }
    else
    {
        return 0;
    }

    if (den_library_bridge_track_info(b->library, next_track, &info) != 0)
        return 0;
    if ((info.format == DEN_INDEX_FORMAT_UNKNOWN)
        || (info.format > DEN_INDEX_FORMAT_AAC)
        || ((info.flags & DEN_INDEX_FLAG_UNPLAYABLE) != 0u))
        return 0;
    /* The lookahead segment for this exact track, when the burst opened
     * one, carries both its bytes and its source resolution: adopting it
     * makes the transition read zero bytes from storage. */
    if ((transition != 0u) && (b->prefetch_segment_count >= 2u)
        && (b->prefetch_segments[1].valid != 0u)
        && (b->prefetch_segments[1].track == next_track)
        && (b->prefetch_segments[1].format == info.format))
    {
        adopt_segment = 1u;
        read = b->prefetch_segments[1].read;
        context = b->prefetch_segments[1].read_context;
        length = b->prefetch_segments[1].file_len;
    }
    else if (den_playback_prefetch_resolve_source(b, next_track, &read, &context, &length)
             != 0)
    {
        return 0;
    }
    if ((read == NULL) || (length == 0u))
        return 0;

    if (transition == 1u)
    {
        if (b->current != DEN_MODEL_TRACK_NONE)
            den_playback_queue_push_history(b, b->current, b->playing_number);
        (void)den_model_queue_advance(&b->queue);
        if (b->playing_number != 0u)
            ++b->playing_number;
    }
    else if (transition == 2u)
    {
        if (b->current != DEN_MODEL_TRACK_NONE)
            den_playback_queue_push_history(b, b->current, b->playing_number);
        if (den_model_queue_set(&b->queue, b->orig_slots, b->orig_count) != 1)
            return 0;
        b->playing_number = 1u;
    }

    if ((b->current != DEN_MODEL_TRACK_NONE) && (b->current != next_track))
        den_playback_audio_resume_save(b);

    tail = den_audio_ring_filled(&b->ring);
    b->current = next_track;
    if (b->queue_mixed_spoken != 0u)
    {
        b->current_spoken = den_playback_track_is_spoken(b, next_track,
                                               b->current_spoken);
    }
    b->format = info.format;
    b->read = read;
    b->read_context = context;
    b->file_length = length;
    b->file_offset = 0u;
    b->window_len = 0u;
    b->window_pos = 0u;
    b->finished = 0u;
    b->refused = 0u;
    /* The old tail still owns ms_rem_acc until its last frame is accounted.
     * The zero-tail branch and pb_gapless_commit reset it for the new track. */
    b->rg_scanned = 0u;
    den_audio_rg_init(&b->track_rg);
    den_playback_stream_decoder_init(b);

    if (adopt_segment != 0u)
    {
        /* Pop the finished track's segment; the lookahead segment (and
         * any behind it) stay in the ring as the new head. */
        den_playback_prefetch_pop_active(b);
    }
    else
    {
        den_playback_prefetch_flush(b);
        den_playback_prefetch_seed_segment(b, 0u, next_track, info.format, read,
                                 context, length, 0u);
        b->prefetch_segment_count = 1u;
    }

    if (tail == 0u)
    {
        b->gapless_tail_chunks = 0u;
        b->gapless_pending = 0u;
        b->ms_rem_acc = 0u;
        b->scrobble_played_ms = 0u;
        b->scrobble_logged = 0u;
        (void)den_model_playback_start(&b->playback);
        den_playback_nowplaying_publish_current(b);
        den_playback_nowplaying_load_lrc(b);
        den_playback_queue_sync_ui(b);
        den_playback_audio_resume_restore(b);
    }
    else
    {
        b->gapless_tail_chunks = tail;
        b->gapless_pending = 1u;
    }
    den_playback_bridge_save_queue(b);
    return 1;
}

/* `start_playing` is the caller's explicit intent (1 = sound now, 0 = stage
 * silently): a start never derives it from ambient UI state, and a silent
 * start never touches the output. */

/* --- starting and stopping a stream -------------------------------------- */

den_err den_playback_track_start_stream(den_playback_bridge *bridge, uint8_t format,
                                        den_playback_read_fn read, void *context,
                                        uint64_t length, int32_t adopt_index,
                                        uint8_t start_playing)
{
    uint8_t have_adopted = 0u;
    uint32_t pops;

    if ((bridge == NULL) || (read == NULL) || (length == 0u))
        return DEN_ERR_ARGUMENT;
    if ((format == DEN_INDEX_FORMAT_UNKNOWN) || (format > DEN_INDEX_FORMAT_AAC))
        return DEN_ERR_UNSUPPORTED;

    /* Adopting a lookahead segment: the stop below keeps the ring, and
     * the segments ahead of the adopted one are popped afterwards, so
     * the adopted segment's RAM bytes — and every segment behind it —
     * survive the track change. */
    if ((adopt_index >= 0)
        && ((uint32_t)adopt_index < bridge->prefetch_segment_count)
        && (bridge->prefetch_segments[adopt_index].valid != 0u))
    {
        have_adopted = 1u;
    }

    pb_stop_stream_ex(bridge, 0u, (have_adopted == 0u) ? 1u : 0u);
    if (have_adopted != 0u)
    {
        for (pops = 0u; pops < (uint32_t)adopt_index; ++pops)
            den_playback_prefetch_pop_active(bridge);
        bridge->prefetch_no_next = 0u;
        bridge->prefetch_filling = 0u;
    }
    bridge->format = format;
    bridge->read = read;
    bridge->read_context = context;
    bridge->file_length = length;
    bridge->file_offset = 0u;
    bridge->window_len = 0u;
    bridge->window_pos = 0u;
    bridge->sample_rate = 0u;
    bridge->ms_rem_acc = 0u;
    bridge->finished = 0u;
    bridge->refused = 0u;
    bridge->started = 1u;
    /* Set from the caller's intent before den_playback_nowplaying_publish_current mirrors it into
     * the UI's play bit, so a silent start never flips that bit, not even
     * momentarily. The mirror itself is re-read after the metadata below. */
    bridge->running = (start_playing != 0u) ? 1u : 0u;
    bridge->i2s_out_pos = 0u;
    bridge->i2s_draining = 0u;
    bridge->i2s_batch_len = 0u;
    bridge->i2s_batch_accepted = 0u;
    bridge->i2s_batch_chunk_count = 0u;
    bridge->last_clock_valid = 0u;
    bridge->last_clock_ms = 0u;
    bridge->last_clock_sec = 0u;
    if (have_adopted == 0u)
    {
        /* Fresh stream: seed segment 0 at the file start. The stop above
         * flushed any previous ring, as a queue jump must. */
        den_playback_prefetch_seed_segment(bridge, 0u, bridge->current, format, read,
                                 context, length, 0u);
        bridge->prefetch_segment_count = 1u;
        bridge->prefetch_no_next = 0u;
    }
    bridge->gapless_tail_chunks = 0u;
    bridge->gapless_pending = 0u;
    bridge->pending_seek_ms = 0u;
    bridge->scrobble_played_ms = 0u;
    bridge->scrobble_logged = 0u;
    bridge->rg_scanned = 0u;
    den_audio_rg_init(&bridge->track_rg);
    den_playback_audio_sync_equaliser(bridge, 1u);
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    bridge->quality_ready = 0u;
    bridge->now_bitrate = 0u;
    den_playback_stream_decoder_init(bridge);
    (void)den_model_playback_start(&bridge->playback);
    if (bridge->current != DEN_MODEL_TRACK_NONE)
        den_playback_nowplaying_publish_current(bridge);
    bridge->ui_playing = ((bridge->app != NULL)
                          && (bridge->app->ui_router.now_playing.playing != 0u))
                             ? 1u
                             : 0u;

    if (start_playing != 0u)
    {
        /* §11.2's last jump: a track begins at the default rate and is
         * re-clocked the moment its decoder's header names the real one
         * (den_playback_stream_step). A silent start never reaches the output at all: the
         * next Play edge in den_playback_bridge_service begins it. */
        den_playback_audio_begin(bridge);
    }
    else
    {
        den_playback_audio_silence(bridge);
    }
    return DEN_OK;
}

static void pb_stop_stream_ex(den_playback_bridge *b, uint8_t save_resume,
                              uint8_t flush_prefetch)
{
    den_playback_stream_retire_dma(b);
    b->i2s_inflight = 0u;
    /* A stop (including the stop inside a track change) is a flush
     * point for a debounced volume write. */
    den_playback_audio_volume_flush(b);
    if (save_resume != 0u)
        den_playback_audio_resume_save(b);
    b->started = 0u;
    b->running = 0u;
    b->ui_playing = 0u;
    b->finished = 0u;
    b->read = NULL;
    b->read_context = NULL;
    b->window_len = 0u;
    b->window_pos = 0u;
    b->i2s_out_pos = 0u;
    b->i2s_draining = 0u;
    b->gapless_tail_chunks = 0u;
    b->gapless_pending = 0u;
    b->pending_seek_ms = 0u;
    b->decoded_pcm = 0u;
    b->lyric_seek_waiting = 0u;
    b->seek_waiting_for_frame = 0u;
    b->ms_rem_acc = 0u;
    b->current_hash = 0u;
    b->scrobble_played_ms = 0u;
    b->scrobble_logged = 0u;
    b->i2s_batch_len = 0u;
    b->i2s_batch_accepted = 0u;
    b->i2s_batch_chunk_count = 0u;
    /* Stop flushes the prefetch ring (unless the caller is adopting a
     * lookahead segment out of it) and stamps the pause for the lazy
     * codec power-off; a start clears the stamp in den_playback_audio_begin. */
    if (flush_prefetch != 0u)
        den_playback_prefetch_flush(b);
    den_playback_audio_note_pause(b);
    (void)den_model_playback_stop(&b->playback);
    den_playback_audio_silence(b);
}

void den_playback_track_stop_stream(den_playback_bridge *b, uint8_t save_resume)
{
    pb_stop_stream_ex(b, save_resume, 1u);
    if (b->app != NULL)
    {
        /* The stopped track's lyrics must not stay published: the Lyrics
         * view would keep drawing another track's lines, and a lyric seek
         * would refuse against a stream that no longer exists. */
        b->app->ui_router.now_playing.lyrics = NULL;
        b->app->ui_router.now_playing.lyric_count = 0u;
        if (save_resume != 0u)
            den_ui_now_playing_set_liner_note(&b->app->ui_router.now_playing, NULL);
    }
}
