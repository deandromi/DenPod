/* den_playback_stream.c — the decode loop: the six decoders behind one
 * dispatch, the bounded step (feed one unit, pull one unit, publish one
 * chunk, or hand one chunk to the DMA — never two), the PCM ring drain and
 * DMA accounting, the scrobble record, the waveform tap, and the gapless
 * commit that waits for every old-rate frame to retire. */

#include "den_playback_stream.h"
#include "den_playback_bridge.h"
#include "den_playback_audio.h"
#include "den_playback_nowplaying.h"
#include "den_playback_prefetch.h"
#include "den_playback_track.h"
#include "den_playback_queue.h"
#include "den_playback_util.h"
#include "den_time.h"

/* --- the six decoders, behind one switch --------------------------------- */

void den_playback_stream_decoder_init(den_playback_bridge *b)
{
    den_playback_audio_set_speed(b, 0u);
    if (den_audio_ring_filled(&b->ring) == 0u)
        b->speed_frame_fraction = 0u;

    switch (b->format)
    {
    case DEN_INDEX_FORMAT_FLAC:
        den_flac_init(&b->decoder.flac);
        break;
    case DEN_INDEX_FORMAT_ALAC:
        den_alac_init(&b->decoder.alac);
        break;
    case DEN_INDEX_FORMAT_WAV:
        den_wav_init(&b->decoder.wav);
        break;
    case DEN_INDEX_FORMAT_AIFF:
        den_aiff_init(&b->decoder.aiff);
        break;
    case DEN_INDEX_FORMAT_MP3:
        den_mp3_init(&b->decoder.mp3);
        break;
    case DEN_INDEX_FORMAT_AAC:
        den_aac_init(&b->decoder.aac);
        break;
    default:
        break;
    }
}

int32_t den_playback_stream_decoder_feed(den_playback_bridge *b, const uint8_t *bytes,
                                         uint32_t len, uint32_t *consumed)
{
    switch (b->format)
    {
    case DEN_INDEX_FORMAT_FLAC:
        return den_flac_feed(&b->decoder.flac, bytes, len, consumed);
    case DEN_INDEX_FORMAT_ALAC:
        return den_alac_feed(&b->decoder.alac, bytes, len, consumed);
    case DEN_INDEX_FORMAT_WAV:
        return den_wav_feed(&b->decoder.wav, bytes, len, consumed);
    case DEN_INDEX_FORMAT_AIFF:
        return den_aiff_feed(&b->decoder.aiff, bytes, len, consumed);
    case DEN_INDEX_FORMAT_MP3:
        return den_mp3_feed(&b->decoder.mp3, bytes, len, consumed);
    case DEN_INDEX_FORMAT_AAC:
        return den_aac_feed(&b->decoder.aac, bytes, len, consumed);
    default:
        return DEN_DEC_REFUSED;
    }
}

void den_playback_stream_decoder_finish(den_playback_bridge *b)
{
    switch (b->format)
    {
    case DEN_INDEX_FORMAT_FLAC:
        den_flac_finish(&b->decoder.flac);
        break;
    case DEN_INDEX_FORMAT_ALAC:
        den_alac_finish(&b->decoder.alac);
        break;
    case DEN_INDEX_FORMAT_WAV:
        den_wav_finish(&b->decoder.wav);
        break;
    case DEN_INDEX_FORMAT_AIFF:
        den_aiff_finish(&b->decoder.aiff);
        break;
    case DEN_INDEX_FORMAT_MP3:
        den_mp3_finish(&b->decoder.mp3);
        break;
    case DEN_INDEX_FORMAT_AAC:
        den_aac_finish(&b->decoder.aac);
        break;
    default:
        break;
    }
}

int32_t den_playback_stream_decoder_pull(den_playback_bridge *b, int16_t *out,
                                         uint32_t max_pairs, uint32_t *pairs)
{
    switch (b->format)
    {
    case DEN_INDEX_FORMAT_FLAC:
        return den_flac_pull(&b->decoder.flac, out, max_pairs, pairs);
    case DEN_INDEX_FORMAT_ALAC:
        return den_alac_pull(&b->decoder.alac, out, max_pairs, pairs);
    case DEN_INDEX_FORMAT_WAV:
        return den_wav_pull(&b->decoder.wav, out, max_pairs, pairs);
    case DEN_INDEX_FORMAT_AIFF:
        return den_aiff_pull(&b->decoder.aiff, out, max_pairs, pairs);
    case DEN_INDEX_FORMAT_MP3:
        return den_mp3_pull(&b->decoder.mp3, out, max_pairs, pairs);
    case DEN_INDEX_FORMAT_AAC:
        return den_aac_pull(&b->decoder.aac, out, max_pairs, pairs);
    default:
        *pairs = 0u;
        return 0;
    }
}

/* The sample rate the decoder has learned so far. Every accepted decoder
 * declares it after its header, so this is an answer, not a guess; zero means
 * the header has not arrived yet. */

uint32_t den_playback_stream_decoder_rate(const den_playback_bridge *b)
{
    switch (b->format)
    {
    case DEN_INDEX_FORMAT_FLAC:
        return b->decoder.flac.sample_rate;
    case DEN_INDEX_FORMAT_ALAC:
        return b->decoder.alac.sample_rate;
    case DEN_INDEX_FORMAT_WAV:
        return b->decoder.wav.sample_rate;
    case DEN_INDEX_FORMAT_AIFF:
        return b->decoder.aiff.sample_rate;
    case DEN_INDEX_FORMAT_MP3:
        return b->decoder.mp3.sample_rate;
    case DEN_INDEX_FORMAT_AAC:
        return b->decoder.aac.sample_rate;
    default:
        return 0u;
    }
}

/* Commit a gapless transition only after every old-rate frame has left both
 * the assembled batch and the ring. In particular, pb_on_ring_pop can run in
 * the middle of a write's accounting; reclocking there would time the rest of
 * that write with the new rate and reset the model before its last old chunk. */

static void pb_gapless_commit(den_playback_bridge *b)
{
    uint32_t new_rate;

    if ((b->gapless_tail_chunks != 0u) || (b->gapless_pending == 0u))
        return;
    if ((b->i2s_batch_len != 0u) || (b->i2s_batch_accepted != 0u)
        || (b->i2s_batch_chunk_count != 0u)
        || (den_audio_ring_filled(&b->ring) != 0u))
        return;

    b->gapless_pending = 0u;
    b->ms_rem_acc = 0u;
    b->speed_frame_fraction = 0u;
    b->scrobble_played_ms = 0u;
    b->scrobble_logged = 0u;
    (void)den_model_playback_start(&b->playback);
    den_playback_nowplaying_publish_current(b);
    den_playback_nowplaying_load_lrc(b);
    den_playback_queue_sync_ui(b);
    den_playback_audio_resume_restore(b);
    new_rate = den_playback_stream_decoder_rate(b);
    if ((new_rate != 0u) && (new_rate != b->sample_rate)
        && (den_playback_audio_rate_supported(new_rate) != 0u))
    {
        b->sample_rate = new_rate;
        if (den_audio_eq_init(&b->eq, new_rate) == 1)
        {
            b->have_levels = 0u;
            den_playback_audio_sync_equaliser(b, 1u);
        }
        den_playback_audio_begin(b);
    }
}

static void pb_on_ring_pop(den_playback_bridge *b)
{
    if (b->gapless_tail_chunks > 0u)
    {
        b->gapless_tail_chunks--;
    }
}

/* --- §9.5's scrobble record ---------------------------------------------- */

/* One record per track, appended when the person has heard half of it or four
 * minutes of a longer one. The counter is the milliseconds that reached the
 * ring, so a seek is not a listen and a pause costs nothing; a podcast or an
 * audiobook is §6.8's resume instead, and a track shorter than 30 seconds is
 * not scrobbled at all. Everything is integer and the halving is a shift: a
 * runtime divide would be __aeabi_uidiv (§1.2). */

static void pb_maybe_scrobble(den_playback_bridge *b, uint32_t delta_ms)
{
    uint8_t trigger = 0u;

    if (b == NULL)
        return;
    if (b->scrobble_played_ms > (UINT32_MAX - delta_ms))
    {
        b->scrobble_played_ms = UINT32_MAX;
    }
    else
    {
        b->scrobble_played_ms += delta_ms;
    }

    if ((b->scrobble_logged != 0u) || (b->current_hash == 0u)
        || (b->current_spoken != 0u) || (b->app == NULL)
        || (b->app->prefs == NULL))
    {
        return;
    }
    if (b->duration_ms >= 30000u)
    {
        if ((b->scrobble_played_ms >= 240000u)
            || (b->scrobble_played_ms >= (b->duration_ms >> 1u)))
        {
            trigger = 1u;
        }
    }
    else if (b->duration_ms == 0u)
    {
        if (b->scrobble_played_ms >= 30000u)
        {
            trigger = 1u;
        }
    }
    if (trigger != 0u)
    {
        b->scrobble_logged = 1u;
        (void)den_prefs_log_scrobble(b->app->prefs, b->current_hash,
                                     b->scrobble_played_ms, b->duration_ms,
                                     0u);
    }
}

/* Older libraries have no profile. Use the PCM being consumed, not the
 * decoder head (which can already be in the next track). Never sample
 * a Needle Drop preview or invent data for intervals skipped by seeking. */

static void pb_waveform(den_playback_bridge *b, const int16_t *pcm, uint32_t pairs)
{
    den_ui_now_playing *np;
    uint32_t slot, peak = 0u, i;
    if (!b->app || b->preview || !b->duration_ms)
        return;
    np = &b->app->ui_router.now_playing;
    if (np->waveform_complete || np->progress_style != DEN_UI_NP_WAVEFORM)
        return;
    slot = den_playback_udiv64((uint64_t)den_model_playback_elapsed(&b->playback) * DEN_UI_NP_LEVELS,
                     b->duration_ms);
    if (slot >= DEN_UI_NP_LEVELS)
        return;
    for (i = 0; i < pairs * 2u; i++)
    {
        int32_t sample = pcm[i];
        uint32_t magnitude = (uint32_t)(sample < 0 ? -sample : sample);
        if (magnitude > peak)
            peak = magnitude;
    }
    peak = peak == 32768u ? 255u : peak >> 7;
    if (np->waveform[slot] < peak)
        np->waveform[slot] = (uint8_t)peak;
}

void den_playback_stream_consume(den_playback_bridge *b)
{
    uint32_t read_index;
    uint32_t rate;
    uint32_t ms;

    pb_gapless_commit(b);
    if (den_audio_ring_next_read(&b->ring, &read_index) != 1)
        return;
    rate = (b->sample_rate != 0u) ? b->sample_rate : 44100u;
    pb_waveform(b, b->chunks[read_index], b->chunk_pairs[read_index]);
    ms = den_playback_chunk_ms(&b->ms_rem_acc,
        den_playback_audio_media_frames(b, b->chunk_pairs[read_index],
                                       b->chunk_speed_level[read_index]), rate);
    den_model_playback_advance(&b->playback, ms);
    pb_maybe_scrobble(b, ms);
    (void)den_audio_ring_consume(&b->ring);
    pb_on_ring_pop(b);
    pb_gapless_commit(b);
}

static void pb_account_dma(den_playback_bridge *b, uint32_t accepted)
{
    uint32_t rate;
    uint32_t offset;
    uint32_t remaining;
    uint32_t i;

    rate = (b->sample_rate != 0u) ? b->sample_rate : 44100u;
    offset = 0u;
    while ((offset < accepted) && (b->i2s_batch_chunk_count > 0u))
    {
        uint32_t take = b->i2s_batch_pairs[0] - b->i2s_batch_accepted;
        uint32_t index = b->ring.read & b->ring.mask;
        uint32_t ms;

        if (take > (accepted - offset))
            take = accepted - offset;
        if (take == 0u)
            break; /* only possible if a caller corrupted the public batch state */

        /* Keep the same fractional clock across the original ring chunks. */
        pb_waveform(b, &b->i2s_batch[offset * 2u], take);
        ms = den_playback_chunk_ms(&b->ms_rem_acc,
            den_playback_audio_media_frames(b, take, b->chunk_speed_level[index]), rate);
        den_model_playback_advance(&b->playback, ms);
        pb_maybe_scrobble(b, ms);
        b->i2s_batch_accepted += take;
        offset += take;

        if (b->i2s_batch_accepted == b->i2s_batch_pairs[0])
        {
            /* Release a chunk once DMA has retired all its frames. */
            (void)den_audio_ring_consume(&b->ring);
            for (i = 1u; i < b->i2s_batch_chunk_count; ++i)
                b->i2s_batch_pairs[i - 1u] = b->i2s_batch_pairs[i];
            b->i2s_batch_chunk_count--;
            b->i2s_batch_accepted = 0u;
            pb_on_ring_pop(b);
        }
    }

    /* Retain the suffix for the next transfer, including a partial chunk. */
    remaining = b->i2s_batch_len - offset;
    for (i = 0u; i < (remaining * 2u); ++i)
        b->i2s_batch[i] = b->i2s_batch[offset * 2u + i];
    b->i2s_batch_len = remaining;
    if (b->i2s_batch_chunk_count == 0u)
    {
        b->i2s_batch_len = 0u;
        b->i2s_batch_accepted = 0u;
    }
}

void den_playback_stream_retire_dma(den_playback_bridge *b)
{
    uint32_t pairs = b->i2s_inflight;

    if (pairs == 0u || den_playback_audio_i2s_ready(b) == 0u)
        return;
    if (den_playback_audio_dma_busy(b))
        return;
    b->i2s_inflight = 0u;
    pb_account_dma(b, pairs);
}

/* Retain a batch until its transfer retires. Submit one half at a time:
 * den_i2s_write is the HAL's only pump, and a final queued half would
 * otherwise need another write to start. */

void den_playback_stream_drain_pcm(den_playback_bridge *b)
{
    uint32_t i;

    if (den_playback_audio_i2s_ready(b) == 0u)
        return;
    den_playback_stream_retire_dma(b);
    if (b->i2s_inflight != 0u)
        return;
    pb_gapless_commit(b);

    if (b->i2s_batch_len == 0u)
    {
        uint32_t total = 0u;

        /* Peek consecutive ring chunks without releasing them. The producer
         * must not overwrite a copied chunk while a partial write still owes
         * its frames, and gapless tail counts must include this batch. */
        b->i2s_batch_chunk_count = 0u;
        b->i2s_batch_accepted = 0u;
        while (total < DEN_I2S_HALF_FRAMES)
        {
            uint32_t index;
            uint32_t pairs;

            if ((b->i2s_batch_chunk_count >=
                 (uint32_t)(sizeof b->i2s_batch_pairs
                            / sizeof b->i2s_batch_pairs[0]))
                || (b->i2s_batch_chunk_count
                    >= den_audio_ring_filled(&b->ring)))
            {
                break;
            }
            index = (b->ring.read + b->i2s_batch_chunk_count) & b->ring.mask;
            pairs = b->chunk_pairs[index];
            if ((pairs == 0u) || ((total + pairs) > DEN_I2S_HALF_FRAMES))
                break;
            for (i = 0u; i < (pairs * 2u); ++i)
                b->i2s_batch[total * 2u + i] = b->chunks[index][i];
            b->i2s_batch_pairs[b->i2s_batch_chunk_count] = pairs;
            b->i2s_batch_chunk_count++;
            total += pairs;
        }
        b->i2s_batch_len = total;
        if (total == 0u)
            return;
    }

    b->i2s_inflight = den_playback_audio_write(b, b->i2s_batch, b->i2s_batch_len);
    den_playback_stream_retire_dma(b);
    pb_gapless_commit(b);
}

static void pb_publish_pcm(den_playback_bridge *b, uint32_t index, uint32_t pairs)
{
    b->chunk_pairs[index] = pairs;
    b->chunk_speed_level[index] = b->speed_level;
    (void)den_audio_ring_publish(&b->ring);
}

static int pb_flush_speed(den_playback_bridge *b, uint32_t index)
{
    uint32_t pairs;

    if (b->speed_level == 0u)
        return 0;
    pairs = den_audio_speed_finish(&b->speed, b->chunks[index], DEN_PLAYBACK_CHUNK_PAIRS);
    if (pairs == 0u)
        return 0;
    pb_publish_pcm(b, index, pairs);
    return 1;
}

/* One bounded step: hand a ready chunk to an idle DMA, publish a chunk, consume
 * a chunk, feed one unit, or read more of the file — never two of them. */

void den_playback_stream_step(den_playback_bridge *b)
{
    uint32_t index;
    uint32_t pairs = 0u;
    int32_t status;
    uint32_t consumed = 0u;
    uint32_t rate;
    uint32_t pull_limit = DEN_PLAYBACK_CHUNK_PAIRS;
    int16_t *pcm;
    uint8_t level;

    if ((b->started == 0u) || (b->running == 0u) || b->fade_out)
        return;

    /* One bounded prefetch read per pass, ahead of the decode step: the
     * burst runs alongside decoding and draining (even with a full PCM
     * ring), at most DEN_PLAYBACK_PREFETCH_CHUNK from storage, so the UI
     * pass that calls service never waits on a multi-megabyte burst. */
    den_playback_prefetch_step(b);

    /* Feed the DMA immediately whenever a ring chunk is waiting and at least
     * both ping-pong halves are empty / idle, so the first chunk reaches I2S
     * without waiting for the 256-chunk PCM ring to fill. */
    den_playback_stream_retire_dma(b);
    if ((den_playback_audio_i2s_ready(b) != 0u) && (den_audio_ring_filled(&b->ring) > 0u)
        && (b->i2s_inflight == 0u))
    {
        den_playback_stream_drain_pcm(b);
        return;
    }

    /* A full ring is the consumer's turn; an idle decoder is the producer's. */
    if (den_audio_ring_next_write(&b->ring, &index) == 0)
    {
        if (den_playback_audio_i2s_ready(b) != 0u)
            den_playback_stream_drain_pcm(b);
        else
            den_playback_stream_consume(b);
        return;
    }

    /* Every decoder names its rate while feed parses the header, before any
     * pull. Judge that rate before touching the write chunk: a deferred pull
     * would otherwise be overwritten by the next pass and silently drop the
     * beginning of the new track. */
    rate = den_playback_stream_decoder_rate(b);
    if ((b->gapless_tail_chunks == 0u) && (b->gapless_pending != 0u))
    {
        /* A zero rate is allowed: committing here lets the next pass parse the
         * header instead of waiting forever for a rate that is not known yet. */
        pb_gapless_commit(b);
    }
    if ((b->gapless_tail_chunks > 0u) || (b->gapless_pending != 0u))
    {
        /* Old-rate audio finishes before a new-rate pull or reclock. A bound
         * transmitter must be pumped explicitly to make that progress. */
        if (den_playback_audio_i2s_ready(b) != 0u)
            den_playback_stream_drain_pcm(b);
        else
            den_playback_stream_consume(b);
        return;
    }
    if ((rate != 0u) && (den_playback_audio_rate_supported(rate) == 0u))
    {
        /* An unsupported rate is a bad track, not playback at the wrong speed. */
        den_playback_track_on_failure(b, (uint16_t)b->format, 6u, b->current_hash);
        return;
    }
    if ((rate != 0u) && (rate != b->sample_rate))
    {
        if ((b->i2s_batch_len != 0u) || (b->i2s_batch_chunk_count != 0u)
            || (den_audio_ring_filled(&b->ring) != 0u))
        {
            /* Do not reclock in the middle of old-rate accounting. With no
             * transmitter, an assembled batch must wait for its output rather
             * than being consumed a second time through the ring. */
            if (den_playback_audio_i2s_ready(b) != 0u)
                den_playback_stream_drain_pcm(b);
            else if (b->i2s_batch_len == 0u)
                den_playback_stream_consume(b);
            return;
        }
        b->sample_rate = rate;
        b->ms_rem_acc = 0u;
        if (den_audio_eq_init(&b->eq, rate) == 1)
        {
            b->have_levels = 0u;
            den_playback_audio_sync_equaliser(b, 1u);
        }
        /* Re-clock while the transmitter is stopped, before the first chunk
         * at the new rate reaches its equaliser. */
        den_playback_audio_begin(b);
    }

    level = b->app != NULL && !b->preview
        ? den_ui_router_playback_speed(&b->app->ui_router) : 0u;
    if (level != b->speed_level)
    {
        if (pb_flush_speed(b, index))
            return;
        den_playback_audio_set_speed(b, level);
    }
    pcm = b->chunks[index];
    if (level != 0u)
    {
        pcm = b->speed_input;
        pull_limit = DEN_PLAYBACK_SPEED_INPUT_FRAMES;
    }

    /* Pull before feeding: a staged unit must be drained, and a feed while it
     * is staged is DEN_DEC_STAGED by the decoder's own contract. */
    status = den_playback_stream_decoder_pull(b, pcm, pull_limit, &pairs);
    if (status > 0)
    {
        rate = den_playback_stream_decoder_rate(b);
        b->decoded_pcm = 1u;
        b->consecutive_bad_tracks = 0u;
        if (!b->preview) den_playback_nowplaying_publish_quality(b, rate);
        if (b->seek_waiting_for_frame)
        {
            uint64_t sample = b->decoder.flac.frame_first_sample;
            b->seek_waiting_for_frame = 0u;
            (void)den_model_playback_seek(&b->playback,
                den_playback_udiv64(sample * 1000u, rate));
            den_playback_nowplaying_update_clock(b);
            if (b->lyric_seek_waiting)
            {
                b->lyric_seek_waiting = 0u;
                den_playback_bridge_reset_lyric_scroll(b);
            }
        }
        else if ((b->pending_seek_ms != 0u || b->lyric_seek_waiting)
                 && b->sample_rate != 0u)
        {
            uint8_t lyric = b->lyric_seek_waiting;
            den_err err = den_playback_bridge_seek_ms(b, b->pending_seek_ms);
            if (err == DEN_OK || err == DEN_ERR_BUSY)
            {
                if (lyric && err == DEN_OK)
                    den_playback_bridge_reset_lyric_scroll(b);
                b->lyric_seek_waiting = (uint8_t)(lyric && err == DEN_ERR_BUSY);
                return;
            }
        }

        (void)den_audio_eq_apply(&b->eq, pcm, pairs * 2u);
        if (level != 0u)
        {
            pairs = den_audio_speed_process(&b->speed, pcm, pairs,
                b->chunks[index], DEN_PLAYBACK_CHUNK_PAIRS, &consumed);
        }
        if (pairs != 0u)
            pb_publish_pcm(b, index, pairs);
        return;
    }

    if (b->finished != 0u)
    {
        if (b->finished == 1u)
        {
            uint32_t tail_consumed = 0u;
            int32_t tail_status =
                den_playback_stream_decoder_feed(b, &b->window[b->window_pos],
                                b->window_len - b->window_pos,
                                &tail_consumed);

            b->window_pos += tail_consumed;
            if (tail_status == DEN_DEC_DONE)
                b->finished = 2u;
            else if ((tail_status < 0 && tail_status != DEN_DEC_STAGED)
                     || (tail_status == DEN_DEC_MORE && tail_consumed == 0u))
                den_playback_track_on_failure(b, (uint16_t)b->format, 2u,
                                    b->current_hash);
            return;
        }
        if (pb_flush_speed(b, index))
            return;
        if (b->preview)
        {
            if (!den_audio_ring_filled(&b->ring)) den_playback_track_stop_stream(b, 0u);
            else if (den_playback_audio_i2s_ready(b)) den_playback_stream_drain_pcm(b);
            else den_playback_stream_consume(b);
            return;
        }
        if (den_playback_track_gapless_prepare_next(b) != 0)
            return;

        if (den_audio_ring_filled(&b->ring) == 0u)
        {
            if ((b->app != NULL)
                && (den_ui_router_sleep_mode(&b->app->ui_router)
                    == DEN_UI_SLEEP_ALBUM))
            {
                den_playback_queue_set_premiere(b, 0u);
                den_playback_track_stop_stream(b, 1u);
                b->app->ui_router.now_playing.playing = 0u;
                b->album_sleep_expired = 1u;
                return;
            }
            if (b->app && !b->current_spoken && b->current_album_id &&
                den_model_queue_count(&b->queue)==1u && den_playback_queue_repeat_for_run(b)==DEN_UI_NP_REPEAT_OFF)
            {
                b->app->ui_frame.motion.ended = 1u;
                b->app->ui_frame.motion.end_at = den_time_now();
            }
            den_playback_track_advance_to_next(b);
            if (b->rooms_enabled)
                den_playback_bridge_save_queue(b);
        }
        else if (den_playback_audio_i2s_ready(b) != 0u)
            den_playback_stream_drain_pcm(b);
        else
            den_playback_stream_consume(b);
        return;
    }

    if (b->window_pos >= b->window_len)
    {
        if (den_playback_prefetch_refill(b) == 0)
            return;
    }

    status = den_playback_stream_decoder_feed(b, &b->window[b->window_pos],
                             b->window_len - b->window_pos, &consumed);
    if (consumed > 0u)
        b->window_pos += consumed;

    if ((status < 0) && (status != DEN_DEC_STAGED))
    {
        /* Every negative status but STAGED is a statement about the stream:
         * den_decode.h's named refusals sit below the shared base and each
         * decoder returns its own, so comparing only against
         * DEN_DEC_REFUSED would let a named refusal (-2..-9) fall through
         * and spin on a window that never advances. STAGED is the caller's
         * bug and is never reached here, because this pulls before feeding. */
        den_playback_track_on_failure(b, (uint16_t)b->format, 2u, b->current_hash);
        return;
    }
    if (status == DEN_DEC_DONE)
    {
        /* DONE is the decoder's own end: the rest of the window is past
         * its declared end and is discarded, never fed again (only the
         * EOF-refill tail in the finished branch above is fed). */
        b->window_pos = b->window_len;
        b->finished = 2u;
        return;
    }
    if ((status == DEN_DEC_MORE) && (consumed == 0u))
    {
        if ((b->window_len - b->window_pos) == DEN_PLAYBACK_WINDOW_BYTES)
        {
            /* One unit larger than the whole window: refuse rather than spin. */
            den_playback_track_on_failure(b, (uint16_t)b->format, 3u, b->current_hash);
        }
        else
        {
            /* Compact remaining tail and fetch more bytes, or finish at EOF. */
            (void)den_playback_prefetch_refill(b);
        }
    }
}
