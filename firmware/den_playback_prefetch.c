/* den_playback_prefetch.c — the compressed prefetch ring and the decoder's
 * feed window: source resolution, the ring's segment queue (flush, seed,
 * pop, open-next, read-tail, maybe-fill, step), the window refill that hands
 * RAM bytes to the decoder, and the track-failure budget. Disk bursts fill
 * the ring ahead of the decoder so a whole burst plays while the HDD sleeps. */

#include "den_playback_prefetch.h"
#include "den_playback_bridge.h"
#include "den_playback_queue.h"
#include "den_playback_audio.h"
#include "den_playback_stream.h"
#include "den_library_bridge.h"
#include "den_model_queue.h"

static void pb_prefetch_maybe_fill(den_playback_bridge *b);

/* Adapter from the bridge's byte-range reader to den_audio_rg's bounded
 * metadata scan: the scan reads headers and small tag bodies only, never
 * through the streaming window or the prefetch bookkeeping. */

static int pb_rg_read(void *context, uint64_t offset, void *buffer,
                      uint32_t length)
{
    den_playback_bridge *b = (den_playback_bridge *)context;

    if ((b == NULL) || (b->read == NULL))
        return -1;
    return b->read(b->read_context, offset, buffer, (size_t)length);
}

/* Compact unread tail bytes to the start of `window` and fill the remaining
 * room from the reader. Called both when `window_pos >= window_len` and when
 * a decoder asks for `DEN_DEC_MORE` with 0 consumed on a straddling unit. */

int den_playback_prefetch_refill(den_playback_bridge *b)
{
    size_t keep = 0u;
    size_t space;
    size_t room;
    size_t want;
    uint32_t i;
    den_playback_prefetch_segment *seg;
    uint32_t avail;
    uint32_t at;
    uint32_t first;

    if (b->read == NULL)
        return 0;
    if (b->window_pos < b->window_len)
    {
        keep = (size_t)(b->window_len - b->window_pos);
        if ((keep > 0u) && (b->window_pos > 0u))
        {
            for (i = 0u; i < (uint32_t)keep; ++i)
                b->window[i] = b->window[b->window_pos + i];
        }
    }
    b->window_len = (uint32_t)keep;
    b->window_pos = 0u;

    /* The decoder window is filled from the RAM prefetch ring (segment 0),
     * never from storage: den_playback_prefetch_step bursts disk bytes into the
     * ring ahead of the decoder, and this copy is the only hand-off. A
     * segment that has not been seeded yet (a stream started before the
     * ring existed, or one seeded mid-file by a seek) is created here
     * from the bridge's own stream description. */
    pb_prefetch_maybe_fill(b);
    if ((b->prefetch_segment_count == 0u) || (b->prefetch_segments[0].valid == 0u))
    {
        if (b->finished != 0u)
            return 0;
        /* Seed segment 0 at the current window position (see the seek
         * seeding in den_playback_bridge_seek_ms for the same shape). */
        seg = &b->prefetch_segments[0];
        seg->valid = 1u;
        seg->eof = 0u;
        seg->format = (uint8_t)b->format;
        seg->reserved = 0u;
        seg->track = b->current;
        seg->file_len = b->file_length;
        seg->file_filled = b->file_offset;
        seg->ring_start = b->prefetch_write_pos;
        seg->ring_bytes = 0u;
        seg->read_cursor = 0u;
        seg->base_offset = b->file_offset;
        seg->read = b->read;
        seg->read_context = b->read_context;
        b->prefetch_segment_count = 1u;
        b->prefetch_filling = 1u;
    }
    seg = &b->prefetch_segments[0];

    avail = seg->ring_bytes - seg->read_cursor;
    if (avail == 0u)
    {
        if (seg->eof == 0u)
        {
            /* Nothing buffered yet: burst one bounded chunk (the same
             * single read den_playback_stream_step performs per pass), then copy. A read
             * error marks the segment EOF inside the burst, which is the
             * finish below — the retry budget lives in the burst, so a
             * persistent failure is attempted three times in total. */
            den_playback_prefetch_step(b);
            avail = seg->ring_bytes - seg->read_cursor;
        }
        if (avail == 0u)
        {
            if ((seg->eof != 0u) && (b->finished == 0u))
            {
                den_playback_stream_decoder_finish(b);
                b->finished = 1u;
            }
            return 0;
        }
    }

    /* At/beyond the file end the ring is exhausted: finish (the EOF tail
     * already in the window is fed by den_playback_stream_step's finished branch). */
    space = (size_t)DEN_PLAYBACK_WINDOW_BYTES - keep;
    if (space == 0u)
        return 0;
    room = avail;
    want = (room < space) ? room : space;
    if (want == 0u)
        return 0;

    at = (seg->ring_start + seg->read_cursor) & DEN_PLAYBACK_PREFETCH_MASK;
    first = DEN_PLAYBACK_PREFETCH_BYTES - at;
    if (first > want)
        first = (uint32_t)want;
    for (i = 0u; i < first; ++i)
        b->window[keep + i] = b->prefetch_ring[at + i];
    if (want > first)
    {
        uint32_t rest = (uint32_t)want - first;

        for (i = 0u; i < rest; ++i)
            b->window[keep + first + i] = b->prefetch_ring[i];
    }
    seg->read_cursor += (uint32_t)want;
    if (b->prefetch_buffered_bytes >= (uint32_t)want)
        b->prefetch_buffered_bytes -= (uint32_t)want;
    else
        b->prefetch_buffered_bytes = 0u;
    if ((seg->base_offset == 0u) && (b->file_offset == 0u) && (keep == 0u))
    {
        den_audio_rg_scan_header(b->window, (uint32_t)want, &b->track_rg);
        if ((b->read != NULL)
            && (den_audio_rg_header_needs_more(b->window, (uint32_t)want)
                != 0))
        {
            (void)den_audio_rg_scan_stream(&b->track_rg, pb_rg_read, b,
                                           b->file_length,
                                           DEN_AUDIO_RG_SCAN_LIMIT_BYTES,
                                           b->rg_scratch,
                                           (uint32_t)sizeof b->rg_scratch);
        }
        b->rg_scanned = 1u;
        den_playback_audio_sync_equaliser(b, 1u);
    }
    b->file_offset += (uint64_t)want;
    b->window_len = (uint32_t)(keep + want);
    b->window_pos = 0u;
    return 1;
}

int den_playback_prefetch_resolve_source(den_playback_bridge *b, den_model_track track,
                                         den_playback_read_fn *out_read,
                                         void **out_ctx, uint64_t *out_len)
{
    if ((b->track_source != NULL)
        && (b->track_source(b->track_source_context, track, out_read, out_ctx,
                            out_len)
            == 0))
    {
        return 0;
    }
    return den_library_bridge_track_source(b->library, track, out_read, out_ctx,
                                           out_len);
}

/* --- the 32 MiB compressed prefetch ring -----------------------------------
 *
 * Disk bursts fill the ring ahead of the decoder: one bounded read of at
 * most DEN_PLAYBACK_PREFETCH_CHUNK per den_playback_stream_step pass for the tail segment,
 * opening the next queued track's segment the moment the tail reaches
 * EOF — without waiting for the decoder to finish the current track. A
 * burst ends at the high watermark (28 MiB) or when every queued track is
 * buffered to EOF; it resumes when the buffered bytes fall below the low
 * watermark (4 MiB). Seek, queue jump, stop and error flush the ring;
 * a gapless transition pops the finished segment and plays straight out
 * of the next segment's RAM bytes. */

void den_playback_prefetch_flush(den_playback_bridge *b)
{
    uint32_t i;

    for (i = 0u; i < DEN_PLAYBACK_PREFETCH_SEGMENTS; ++i)
    {
        b->prefetch_segments[i].valid = 0u;
        b->prefetch_segments[i].eof = 0u;
        b->prefetch_segments[i].ring_bytes = 0u;
        b->prefetch_segments[i].read_cursor = 0u;
    }
    b->prefetch_segment_count = 0u;
    b->prefetch_buffered_bytes = 0u;
    b->prefetch_write_pos = 0u;
    b->prefetch_filling = 0u;
    b->prefetch_no_next = 0u;
}

void den_playback_prefetch_seed_segment(den_playback_bridge *b, uint32_t index,
                                        den_model_track track, uint8_t format,
                                        den_playback_read_fn read, void *context,
                                        uint64_t length, uint64_t base_offset)
{
    den_playback_prefetch_segment *seg = &b->prefetch_segments[index];

    seg->valid = 1u;
    seg->eof = (length <= base_offset) ? 1u : 0u;
    seg->format = format;
    seg->reserved = 0u;
    seg->track = track;
    seg->file_len = length;
    seg->file_filled = base_offset;
    seg->ring_start = b->prefetch_write_pos;
    seg->ring_bytes = 0u;
    seg->read_cursor = 0u;
    seg->base_offset = base_offset;
    seg->read = read;
    seg->read_context = context;
}

/* Segment 0 is finished with: drop it and shift the lookahead segments
 * down. The new segment 0 keeps its ring bytes, read cursor and write
 * position; only the dead head segment's unconsumed tail leaves the
 * buffered count. */

void den_playback_prefetch_pop_active(den_playback_bridge *b)
{
    uint32_t i;
    uint32_t dead;

    if (b->prefetch_segment_count == 0u)
        return;
    dead = b->prefetch_segments[0].ring_bytes
        - b->prefetch_segments[0].read_cursor;
    if (b->prefetch_buffered_bytes >= dead)
        b->prefetch_buffered_bytes -= dead;
    else
        b->prefetch_buffered_bytes = 0u;
    for (i = 1u; i < b->prefetch_segment_count; ++i)
        b->prefetch_segments[i - 1u] = b->prefetch_segments[i];
    b->prefetch_segment_count--;
    b->prefetch_segments[b->prefetch_segment_count].valid = 0u;
    b->prefetch_no_next = 0u;
}

uint8_t den_playback_prefetch_all_eof(const den_playback_bridge *b)
{
    if ((b->prefetch_segment_count == 0u) || (b->prefetch_no_next == 0u))
        return 0u;
    return (b->prefetch_segments[b->prefetch_segment_count - 1u].eof != 0u)
               ? 1u
               : 0u;
}

/* Open the segment after the tail, in the same burst. Resolves the next
 * queue track (or the Repeat All wrap) through track_info plus the same
 * source resolution playback itself uses. Sets `prefetch_no_next` when
 * there is nothing (more) to open, so the attempt is not retried every
 * pass. Returns 1 when a segment was opened. */

static int pb_prefetch_open_next(den_playback_bridge *b)
{
    den_ui_np_repeat rep = DEN_UI_NP_REPEAT_OFF;
    den_model_track next_track = DEN_MODEL_TRACK_NONE;
    struct den_model_library_track_info info;
    den_library_read_fn read = NULL;
    void *context = NULL;
    uint64_t length = 0u;
    uint8_t format = (uint8_t)b->format;

    if (b->preview) { b->prefetch_no_next = 1u; return 0; }
    if (b->prefetch_segment_count >= DEN_PLAYBACK_PREFETCH_SEGMENTS)
        return 0;
    rep = den_playback_queue_repeat_for_run(b);
    if (rep == DEN_UI_NP_REPEAT_ONE)
    {
        /* The loop re-seeds the same file at its transition; no second
         * copy is opened into the ring. */
        b->prefetch_no_next = 1u;
        return 0;
    }
    /* Segments are in queue order (segment 0 is queue row 0), so the
     * track after the tail segment is model row `segment_count` — not
     * merely den_model_queue_next (row 1), which would re-open the same
     * second track as segment after segment. */
    if (den_model_queue_row(&b->queue, b->prefetch_segment_count,
                            &next_track)
        != 1)
    {
        if ((rep == DEN_UI_NP_REPEAT_ALL) && (b->orig_count > 0u)
            && (b->shuffle_seen == 0u)
            && (b->prefetch_segment_count >= den_model_queue_count(&b->queue)))
        {
            next_track = b->orig_slots[0];
        }
        else
        {
            b->prefetch_no_next = 1u;
            return 0;
        }
    }
    if (b->library != NULL)
    {
        if (den_library_bridge_track_info(b->library, next_track, &info) != 0)
        {
            b->prefetch_no_next = 1u;
            return 0;
        }
        if ((info.format == DEN_INDEX_FORMAT_UNKNOWN)
            || (info.format > DEN_INDEX_FORMAT_AAC)
            || ((info.flags & DEN_INDEX_FLAG_UNPLAYABLE) != 0u))
        {
            b->prefetch_no_next = 1u;
            return 0;
        }
        format = info.format;
        if ((b->app != NULL)
            && (den_ui_router_sleep_mode(&b->app->ui_router)
                == DEN_UI_SLEEP_ALBUM)
            && (info.album_id != b->current_album_id))
        {
            b->prefetch_no_next = 1u;
            return 0;
        }
    }
    if ((den_playback_prefetch_resolve_source(b, next_track, &read, &context, &length) != 0)
        || (read == NULL) || (length == 0u))
    {
        b->prefetch_no_next = 1u;
        return 0;
    }
    b->prefetch_segment_count++;
    den_playback_prefetch_seed_segment(b, b->prefetch_segment_count - 1u, next_track,
                             format, read, context, length, 0u);
    return 1;
}

/* One bounded disk read for the tail segment, wrapping cleanly at the
 * ring end. A transient error retries the same range twice more (three
 * attempts, the refill budget this file has always had); a persistent
 * one marks the segment EOF so the decoder finishes instead of spinning. */

static int pb_prefetch_read_tail(den_playback_bridge *b)
{
    den_playback_prefetch_segment *seg;
    uint64_t room;
    uint32_t want;
    uint32_t first;
    uint32_t at;
    int got = -1;
    uint32_t attempt;

    if (b->prefetch_segment_count == 0u)
        return 0;
    seg = &b->prefetch_segments[b->prefetch_segment_count - 1u];
    if ((seg->valid == 0u) || (seg->eof != 0u) || (seg->read == NULL))
        return 0;
    if (seg->file_filled >= seg->file_len)
    {
        seg->eof = 1u;
        return 0;
    }
    if (b->prefetch_buffered_bytes >= DEN_PLAYBACK_PREFETCH_BYTES)
        return 0;
    room = seg->file_len - seg->file_filled;
    if (room > (uint64_t)DEN_PLAYBACK_PREFETCH_CHUNK)
        room = (uint64_t)DEN_PLAYBACK_PREFETCH_CHUNK;
    if (room > (uint64_t)(DEN_PLAYBACK_PREFETCH_BYTES
                          - b->prefetch_buffered_bytes))
    {
        room = (uint64_t)(DEN_PLAYBACK_PREFETCH_BYTES
                          - b->prefetch_buffered_bytes);
    }
    want = (uint32_t)room;
    if (want == 0u)
        return 0;

    at = b->prefetch_write_pos;
    first = DEN_PLAYBACK_PREFETCH_BYTES - at;
    if (first > want)
        first = want;
    for (attempt = 0u; attempt < 3u; ++attempt)
    {
        got = seg->read(seg->read_context, seg->file_filled,
                        &b->prefetch_ring[at], (size_t)first);
        if ((got == 0) && (want > first))
        {
            got = seg->read(seg->read_context, seg->file_filled + first,
                            &b->prefetch_ring[0], (size_t)(want - first));
        }
        if (got == 0)
            break;
    }
    if (got != 0)
    {
        seg->eof = 1u;
        return 0;
    }
    b->prefetch_reads++;
    seg->file_filled += (uint64_t)want;
    seg->ring_bytes += want;
    b->prefetch_buffered_bytes += want;
    b->prefetch_write_pos = (at + want) & DEN_PLAYBACK_PREFETCH_MASK;
    if (seg->file_filled >= seg->file_len)
        seg->eof = 1u;
    return 1;
}

static void pb_prefetch_maybe_fill(den_playback_bridge *b)
{
    den_playback_prefetch_segment *tail;

    if (b->started == 0u)
    {
        b->prefetch_filling = 0u;
        return;
    }
    if (b->prefetch_segment_count == 0u)
    {
        if (b->read == NULL)
            return;
        den_playback_prefetch_seed_segment(b, 0u, b->current, (uint8_t)b->format,
                                 b->read, b->read_context, b->file_length,
                                 b->file_offset);
        b->prefetch_segment_count = 1u;
        b->prefetch_no_next = 0u;
    }
    if (b->prefetch_filling != 0u)
        return;
    if (b->prefetch_buffered_bytes >= DEN_PLAYBACK_PREFETCH_LOW)
        return;
    tail = &b->prefetch_segments[b->prefetch_segment_count - 1u];
    if ((tail->eof != 0u) && (b->prefetch_no_next != 0u))
        return; /* everything queued is already in the ring */
    if ((tail->eof != 0u)
        && (b->prefetch_segment_count >= DEN_PLAYBACK_PREFETCH_SEGMENTS))
        return; /* wait for a transition to pop a segment */
    b->prefetch_filling = 1u;
}

void den_playback_prefetch_step(den_playback_bridge *b)
{
    den_playback_prefetch_segment *tail;

    if (b->started == 0u)
    {
        b->prefetch_filling = 0u;
        return;
    }
    pb_prefetch_maybe_fill(b);
    if (b->prefetch_filling == 0u)
        return;
    if (b->prefetch_segment_count == 0u)
    {
        b->prefetch_filling = 0u;
        return;
    }
    if (b->prefetch_buffered_bytes >= DEN_PLAYBACK_PREFETCH_HIGH)
    {
        b->prefetch_filling = 0u;
        b->prefetch_bursts++;
        return;
    }

    tail = &b->prefetch_segments[b->prefetch_segment_count - 1u];
    if (tail->eof != 0u)
    {
        if (pb_prefetch_open_next(b) == 0)
        {
            b->prefetch_filling = 0u;
            b->prefetch_bursts++;
            return;
        }
        /* a new tail was opened in this burst: read it below */
    }
    (void)pb_prefetch_read_tail(b);

    if (b->prefetch_buffered_bytes >= DEN_PLAYBACK_PREFETCH_HIGH)
    {
        b->prefetch_filling = 0u;
        b->prefetch_bursts++;
        return;
    }
    tail = &b->prefetch_segments[b->prefetch_segment_count - 1u];
    if (tail->eof != 0u)
    {
        if ((b->prefetch_segment_count < DEN_PLAYBACK_PREFETCH_SEGMENTS)
            && (pb_prefetch_open_next(b) == 0))
        {
            b->prefetch_filling = 0u;
            b->prefetch_bursts++;
        }
        else if (b->prefetch_segment_count >= DEN_PLAYBACK_PREFETCH_SEGMENTS)
        {
            b->prefetch_filling = 0u;
            b->prefetch_bursts++;
        }
        /* else a next segment opened: filling continues next pass */
    }
}

/* Log one track failure and return 1 when the queue still has an untried
 * track to advance to, or 0 when playback should stop and refuse.
 *
 * The budget is the run's length, not the rows left: every advance shrinks
 * `count`, so comparing the failures against it stopped a run of N bad tracks
 * after about N/2 of them. Under Repeat All the run wraps and `orig_count` is
 * its length; under Off and One nothing wraps, but the whole arena is still
 * the honest ceiling and the `count > 1u` test is what refuses to advance
 * past the last row. When nothing is left, the failure is refused and the
 * bridge stops with the UI's play bit cleared. */

int den_playback_prefetch_record_failure(den_playback_bridge *b, uint16_t code,
                                         uint32_t detail, uint64_t ctx)
{
    uint32_t count = den_model_queue_count(&b->queue);
    den_ui_np_repeat rep = den_playback_queue_repeat_for_run(b);

    if ((b->app != NULL) && (b->app->prefs != NULL))
    {
        (void)den_prefs_log_failure(b->app->prefs, DEN_PREFS_FAIL_SRC_FIRMWARE,
                                    code, detail, ctx);
    }
    b->consecutive_bad_tracks++;
    if (rep == DEN_UI_NP_REPEAT_ALL)
    {
        uint32_t limit = (b->orig_count > count) ? b->orig_count : count;

        if (limit > DEN_PLAYBACK_QUEUE_ROWS)
            limit = DEN_PLAYBACK_QUEUE_ROWS;
        if ((b->library != NULL) && ((count > 1u) || (b->orig_count > 1u))
            && (b->consecutive_bad_tracks < limit))
        {
            return 1;
        }
    }
    else if ((b->library != NULL) && (count > 1u)
             && (b->consecutive_bad_tracks < DEN_PLAYBACK_QUEUE_ROWS))
    {
        return 1;
    }
    b->refused = 1u;
    den_playback_bridge_stop(b);
    if (b->app != NULL)
        b->app->ui_router.now_playing.playing = 0u;
    b->consecutive_bad_tracks = 0u;
    return 0;
}
