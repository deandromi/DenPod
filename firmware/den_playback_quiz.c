/* den_playback_quiz.c — the Needle Drop and Timeline quizzes: dealing
 * candidates one per service pass, and borrowing the one decoder for a
 * five-second preview while the queue stays intact (one stream, §12.18). */

#include "den_playback_quiz.h"
#include "den_playback_bridge.h"
#include "den_playback_track.h"
#include "den_playback_prefetch.h"
#include "den_playback_audio.h"
#include "den_playback_stream.h"
#include "den_library_bridge.h"
#include "den_time.h"

static int pb_quiz_same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return *a == *b;
}

static int pb_quiz_track(den_playback_bridge *b, den_ui_music_game *q, den_model_track track,
                         unsigned i)
{
    den_quiz_save *s = &q->save;
    struct den_model_library_track_info info;
    unsigned j;
    if (track == DEN_MODEL_TRACK_NONE ||
        den_library_bridge_track_info(b->library, track, &info) != 0 || !info.content_hash ||
        den_playback_track_is_spoken(b, track, 0u) ||
        (s->timeline ? (!info.year || info.year > 9999u)
                     : (info.duration_ms < 5000u || !info.format ||
                        info.format > DEN_INDEX_FORMAT_AAC)))
        return 0;
    if (den_library_bridge_display_title(b->library, track, q->title[i],
                                         sizeof q->title[i]) != 0 ||
        !q->title[i][0])
        return 0;
    q->artist[i][0] = 0;
    (void)den_library_bridge_display_artist_name(b->library, track, q->artist[i],
                                                 sizeof q->artist[i]);
    for (j = 0; j < i; j++)
        if (info.content_hash == s->hash[j] || (pb_quiz_same(q->title[i], q->title[j]) &&
                                                pb_quiz_same(q->artist[i], q->artist[j])))
            return 0;
    s->hash[i] = info.content_hash;
    q->year[i] = info.year;
    return 1;
}

static uint32_t pb_quiz_random(den_ui_music_game *q, uint32_t n)
{
    return (uint32_t)(((uint64_t)den_ui_game_rng_next(&q->rng) * n) >> 32);
}

/* Read one candidate per service pass. Small libraries get a complete
 * circular walk. Sample across large ones to avoid album-sized runs. */

static void pb_quiz_load(den_playback_bridge *b, den_ui_music_game *q)
{
    den_quiz_save *s = &q->save;
    uint32_t total = den_library_bridge_track_count(b->library);
    unsigned i;
    if (q->restoring)
    {
        den_model_track tracks[4];
        if (den_library_bridge_resolve_hashes(b->library, s->hash, s->count,
                                             tracks) != DEN_OK)
            den_ui_music_reset(q, s->timeline, 1);
        else
            for (i = 0; i < s->count; i++)
                if (!pb_quiz_track(b, q, tracks[i], i))
                {
                    den_ui_music_reset(q, s->timeline, 1);
                    break;
                }
        q->restoring = 0u;
        b->app->draw_pending = 1u;
    }
    if (s->stage == DEN_QUIZ_IDLE)
    {
        den_ui_game_rng_seed(&q->rng, q->rng.state ^ (uint32_t)den_time_now());
        q->first = pb_quiz_random(q, total);
        q->scanned = 0u;
        s->stage = DEN_QUIZ_LOADING;
    }
    if (s->stage != DEN_QUIZ_LOADING)
        return;
    if (q->scanned < total && q->scanned < 256u && s->count < 4u)
    {
        den_model_track track;
        uint32_t index = total > 256u ? pb_quiz_random(q, total) : q->first;
        if (++q->first >= total)
            q->first = 0u;
        q->scanned++;
        if (den_model_library_reference(&b->library->library, index, &track) ==
                DEN_MODEL_LIBRARY_OK &&
            pb_quiz_track(b, q, track, s->count))
        {
            /* Keep one slot free for a different year. */
            if (!(s->timeline && s->count == 3u && q->year[0] == q->year[1] &&
                  q->year[0] == q->year[2] && q->year[0] == q->year[3]))
                s->count++;
        }
        return;
    }
    b->app->draw_pending = 1u;
    for (i = 1; i < s->count && q->year[i] == q->year[0]; i++)
    {
    }
    if (s->count < 2u || (s->timeline && i == s->count))
    {
        s->stage = DEN_QUIZ_EMPTY;
        s->count = 0u;
        return;
    }
    /* Shuffle the visible choices too, even for an index sorted by year. */
    for (i = s->count; i > 1u; i--)
    {
        unsigned j = pb_quiz_random(q, i), k;
        uint64_t hash = s->hash[j];
        uint16_t year = q->year[j];
        s->hash[j] = s->hash[i - 1];
        s->hash[i - 1] = hash;
        q->year[j] = q->year[i - 1];
        q->year[i - 1] = year;
        for (k = 0; k < sizeof q->title[0]; k++)
        {
            char tmp = q->title[j][k];
            q->title[j][k] = q->title[i - 1][k];
            q->title[i - 1][k] = tmp;
        }
        for (k = 0; k < sizeof q->artist[0]; k++)
        {
            char tmp = q->artist[j][k];
            q->artist[j][k] = q->artist[i - 1][k];
            q->artist[i - 1][k] = tmp;
        }
        j = pb_quiz_random(q, i);
        {
            uint8_t tmp = s->order[j];
            s->order[j] = s->order[i - 1];
            s->order[i - 1] = tmp;
        }
    }
    s->stage = DEN_QUIZ_READY;
    den_ui_music_reset(q, s->timeline, 0);
}

/* Borrow the one decoder. Never enqueue, advance, scrobble or publish
 * metadata for a clip. Reopen the original stream on leaving the game. */

int den_playback_quiz_service(den_playback_bridge *b)
{
    den_ui_router *r = &b->app->ui_router;
    den_ui_music_game *q = &r->quiz[0];
    int needle = r->active == DEN_UI_SCREEN_NEEDLE;
    if (!needle && b->preview)
    {
        den_playback_track_stop_stream(b, 0u);
        b->preview = q->playing = 0u;
        b->current = b->saved_track;
        if (b->saved_started && den_model_queue_count(&b->queue))
        {
            den_playback_track_play_current(b, b->saved_running);
            if (b->current == b->saved_track && b->started)
            {
                b->pending_seek_ms = b->saved_ms;
                (void)den_model_playback_seek(&b->playback, b->saved_ms);
                b->scrobble_played_ms = b->saved_listened;
                b->scrobble_logged = b->saved_logged;
            }
        }
    }
    if (r->active == DEN_UI_SCREEN_TIMELINE && !r->game_options)
        pb_quiz_load(b, &r->quiz[1]);
    if (!needle)
        return 0;
    if (!r->game_options)
        pb_quiz_load(b, q);
    if (r->game_options || q->save.stage != DEN_QUIZ_READY)
    {
        if (b->preview && b->started)
            den_playback_track_stop_stream(b, 0u);
        q->playing = 0u;
    }
    else if (q->request || !b->preview)
    {
        den_model_track track =
            den_library_bridge_find_by_hash(b->library, q->save.hash[q->save.answer]);
        struct den_model_library_track_info info;
        den_playback_read_fn read = NULL;
        void *ctx = NULL;
        uint64_t length = 0u;
        if (!b->preview)
        {
            b->saved_track = b->current;
            b->saved_started = b->started;
            b->saved_running = b->running;
            b->saved_ms = den_model_playback_elapsed(&b->playback);
            b->saved_listened = b->scrobble_played_ms;
            b->saved_logged = b->scrobble_logged;
            b->preview = 1u;
        }
        den_playback_track_stop_stream(b, 0u);
        b->current = DEN_MODEL_TRACK_NONE;
        q->request = q->playing = 0u;
        if (track == DEN_MODEL_TRACK_NONE ||
            den_library_bridge_track_info(b->library, track, &info) != 0 ||
            den_playback_prefetch_resolve_source(b, track, &read, &ctx, &length) != 0 ||
            den_playback_track_start_stream(b, info.format, read, ctx, length, -1, 1u) != DEN_OK)
            q->save.stage = DEN_QUIZ_ERROR;
        else
            q->playing = 1u;
        b->app->draw_pending = 1u;
    }
    if (!b->preview)
        return 0;
    den_playback_audio_power_service(b);
    if (q->playing)
    {
        den_playback_stream_step(b);
        if (!b->started || den_model_playback_elapsed(&b->playback) >= 5000u)
        {
            if (b->started)
                den_playback_track_stop_stream(b, 0u);
            q->playing = 0u;
            b->app->draw_pending = 1u;
        }
    }
    return 1;
}
