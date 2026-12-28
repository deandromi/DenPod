/* den_playback_nowplaying.c — Now Playing's live publication: the track's
 * text, cover, waveform and liner note, the signal-format label, the lyric
 * window, and the elapsed/remaining clock with its progress byte. */

#include "den_playback_nowplaying.h"
#include "den_playback_bridge.h"
#include "den_playback_util.h"
#include "den_playback_stream.h"
#include "den_library_bridge.h"

static const char *pb_format_name(uint32_t format)
{
    switch (format)
    {
    case DEN_INDEX_FORMAT_FLAC:
        return "FLAC";
    case DEN_INDEX_FORMAT_ALAC:
        return "ALAC";
    case DEN_INDEX_FORMAT_WAV:
        return "WAV";
    case DEN_INDEX_FORMAT_AIFF:
        return "AIFF";
    case DEN_INDEX_FORMAT_MP3:
        return "MP3";
    case DEN_INDEX_FORMAT_AAC:
        return "AAC";
    default:
        return "";
    }
}

/* Publish the decoder's own signal format once its header has arrived.
 * During gapless prefetch the decoder may already belong to the next song.
 * Longest label fits in DEN_PLAYBACK_TEXT_BYTES (64), including the NUL. */

void den_playback_nowplaying_publish_quality(den_playback_bridge *b, uint32_t rate)
{
    char *out = b->now_format;
    uint32_t at = 0u;
    uint32_t bits = 0u;
    const char *khz;

    if ((b->quality_ready != 0u) || (b->gapless_pending != 0u))
        return;
    switch (rate)
    {
    case 32000u: khz = "32 kHz"; break;
    case 44100u: khz = "44.1 kHz"; break;
    case 48000u: khz = "48 kHz"; break;
    default: return;
    }
    switch (b->format)
    {
    case DEN_INDEX_FORMAT_WAV: bits = b->decoder.wav.bps; break;
    case DEN_INDEX_FORMAT_AIFF: bits = b->decoder.aiff.bps; break;
    case DEN_INDEX_FORMAT_FLAC: bits = b->decoder.flac.bps; break;
    case DEN_INDEX_FORMAT_ALAC: bits = b->decoder.alac.bps; break;
    default: break;
    }
    den_playback_text(out, sizeof b->now_format, pb_format_name(b->format));
    while (out[at] != 0)
        at++;
    if (bits == 16u)
    {
        den_playback_text(out + at, sizeof b->now_format - at, "  16-bit");
    }
    else if ((b->now_bitrate != 0u) && ((b->format == DEN_INDEX_FORMAT_MP3)
             || (b->format == DEN_INDEX_FORMAT_AAC)))
    {
        uint32_t kbps = (uint32_t)b->now_bitrate * 8u;
        out[at++] = ' ';
        out[at++] = ' ';
        if (kbps >= 1000u)
            out[at++] = (char)('0' + kbps / 1000u);
        if (kbps >= 100u)
            out[at++] = (char)('0' + (kbps / 100u) % 10u);
        if (kbps >= 10u)
            out[at++] = (char)('0' + (kbps / 10u) % 10u);
        out[at++] = (char)('0' + kbps % 10u);
        den_playback_text(out + at, sizeof b->now_format - at, " kbps");
    }
    while (out[at] != 0)
        at++;
    out[at++] = ' ';
    out[at++] = ' ';
    den_playback_text(out + at, sizeof b->now_format - at, khz);
    b->quality_ready = 1u;
    if ((b->app != NULL)
        && (b->app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING))
        b->app->draw_pending = 1u;
}

void den_playback_nowplaying_load_lrc(den_playback_bridge *b)
{
    if ((b->app == NULL) || (b->library == NULL))
        return;
    b->lyric_user_scrolled = 0u;
    b->lyric_last_active = UINT32_MAX;
    b->app->ui_router.now_playing.lyric_browsing = 0u;
    b->app->ui_router.now_playing.lyric_selected = 0u;
    b->app->ui_router.now_playing.lyric_seek_pending = 0u;
    if ((b->current != DEN_MODEL_TRACK_NONE)
        && (den_library_bridge_load_lrc(b->library, b->current) == DEN_OK)
        && (b->library->lyric_count > 0u))
    {
        b->app->ui_router.now_playing.lyrics = b->library->lyric_ptrs;
        b->app->ui_router.now_playing.lyric_count = b->library->lyric_count;
        b->app->ui_router.now_playing.lyric_active = UINT32_MAX;
        b->app->ui_router.now_playing.lyric_first = 0u;
    }
    else
    {
        b->app->ui_router.now_playing.lyrics = NULL;
        b->app->ui_router.now_playing.lyric_count = 0u;
        b->app->ui_router.now_playing.lyric_active = 0u;
        b->app->ui_router.now_playing.lyric_first = 0u;
    }
}

/* --- Now Playing's live text --------------------------------------------- */

void den_playback_nowplaying_publish_current(den_playback_bridge *b)
{
    struct den_model_library_track_info info;
    uint32_t count;

    if ((b->app == NULL) || (b->library == NULL)
        || (b->current == DEN_MODEL_TRACK_NONE))
        return;
    if (den_library_bridge_track_info(b->library, b->current, &info) != 0)
    {
        den_ui_now_playing_set_liner_note(&b->app->ui_router.now_playing, NULL);
        return;
    }

    b->current_hash = info.content_hash;
    b->published_spoken = b->current_spoken;
    b->current_artist_id = info.artist_id;
    b->current_album_id = info.album_id;
    b->now_title[0] = '\0';
    b->now_artist[0] = '\0';
    b->now_album[0] = '\0';
    (void)den_library_bridge_display_title(b->library, b->current,
                                           b->now_title,
                                           (uint32_t)sizeof b->now_title);
    (void)den_library_bridge_display_artist_name(
        b->library, b->current, b->now_artist,
        (uint32_t)sizeof b->now_artist);
    (void)den_library_bridge_display_album_name(
        b->library, b->current, b->now_album,
        (uint32_t)sizeof b->now_album);
    b->now_bitrate = info.bitrate;
    b->quality_ready = 0u;
    den_playback_text(b->now_format, sizeof b->now_format, pb_format_name(b->format));
    den_playback_nowplaying_publish_quality(b, den_playback_stream_decoder_rate(b));
    den_playback_time(b->now_duration, sizeof b->now_duration, info.duration_ms);
    b->duration_ms = info.duration_ms;
    b->last_clock_valid = 0u; /* a new duration repaints the clock band */

    count = (uint32_t)den_model_queue_count(&b->queue);
    if (b->playing_number == 0u)
        b->playing_number = 1u;
    den_playback_track_of(b->now_track_of, sizeof b->now_track_of, b->playing_number,
                (count > 0u) ? (b->playing_number + count - 1u) : count);

    {
        den_ui_router *r = &b->app->ui_router;
        unsigned i;
        if (r->journey_count < 5u) ++r->journey_count;
        for (i=r->journey_count-1u; i>0u; --i)
            den_playback_text(r->journey[i], sizeof r->journey[i], r->journey[i-1]);
        den_playback_text(r->journey[0], sizeof r->journey[0], b->now_title);
    }
    ++b->app->ui_router.now_playing.revision;
    b->app->ui_router.now_playing.title = b->now_title;
    if (b->app->ui_router.now_playing.blind_revealed)
        b->app->draw_pending = 1u;
    b->app->ui_router.now_playing.blind_revealed = 0u;
    b->app->ui_router.now_playing.artist = b->now_artist;
    b->app->ui_router.now_playing.album = b->now_album;
    b->app->ui_router.now_playing.duration = b->now_duration;
    b->app->ui_router.now_playing.format = b->now_format;
    b->app->ui_router.now_playing.track_of = b->now_track_of;
    b->app->ui_router.now_playing.elapsed = b->now_elapsed;
    b->app->ui_router.now_playing.remaining = b->now_remaining;
    b->app->ui_router.now_playing.playing =
        (uint8_t)((b->running != 0u) ? 1u : 0u);

    /* §9.10: one 112x112 cover beside the music, named by the record's hash.
     * The bridge's cache answers NULL when the file is absent, so the screen's
     * palette fallback is the absent-cover state. */
    b->app->ui_router.now_playing.cover_112 =
        den_library_bridge_cover_112(b->library, info.content_hash);
    den_library_bridge_waveform(b->library, info.content_hash, &b->app->ui_router.now_playing);
    (void)den_library_bridge_load_similar(b->library, info.content_hash);
    den_ui_now_playing_set_liner_note(&b->app->ui_router.now_playing,
        den_library_bridge_load_liner_note(b->library, info.content_hash));
    den_playback_nowplaying_update_clock(b);
}

void den_playback_nowplaying_update_clock(den_playback_bridge *b)
{
    uint32_t elapsed;
    uint32_t remaining;
    uint32_t progress;
    uint32_t sec_start;

    if ((b->app == NULL) || (b->current == DEN_MODEL_TRACK_NONE))
        return;
    elapsed = den_model_playback_elapsed(&b->playback);
    if ((b->duration_ms != 0u) && (elapsed > b->duration_ms))
        elapsed = b->duration_ms;

    /* Displayed mm:ss strings change across a 1-second boundary of either
     * elapsed or remaining (e.g. an exact-second duration drops remaining from
     * 0:45 at 0 ms to 0:44 at 1..999 ms). Sub-second elapsed changes still
     * update progress_255 so the scrub bar moves promptly, while paused idle
     * (unchanged elapsed) executes zero divides. */
    if ((b->last_clock_valid != 0u) && (elapsed == b->last_clock_ms))
    {
        /* same ms: neither clock strings nor progress changed */
    }
    else
    {
        uint32_t prev_remaining =
            (b->duration_ms > b->last_clock_ms)
                ? (b->duration_ms - b->last_clock_ms)
                : 0u;

        remaining =
            (b->duration_ms > elapsed) ? (b->duration_ms - elapsed) : 0u;
        sec_start = b->last_clock_sec * 1000u;
        if ((b->last_clock_valid == 0u) || (elapsed < sec_start)
            || (elapsed >= (sec_start + 1000u))
            || (den_playback_udiv64(remaining, 1000u)
                != den_playback_udiv64(prev_remaining, 1000u)))
        {
            den_playback_time(b->now_elapsed, sizeof b->now_elapsed, elapsed);
            den_playback_time(b->now_remaining, sizeof b->now_remaining, remaining);
            b->app->ui_router.now_playing.elapsed = b->now_elapsed;
            b->app->ui_router.now_playing.remaining = b->now_remaining;
            b->last_clock_sec = den_playback_udiv64(elapsed, 1000u);
        }
        progress = (b->duration_ms != 0u)
                       ? den_playback_udiv64((uint64_t)elapsed * 255u, b->duration_ms)
                       : 0u;
        if (progress > 255u)
            progress = 255u;
        b->app->ui_router.now_playing.progress_255 = (uint8_t)progress;
        b->last_clock_ms = elapsed;
        b->last_clock_valid = 1u;
    }

    if ((b->library != NULL) && (b->library->lyric_count > 0u)
        && (b->app->ui_router.now_playing.lyrics == b->library->lyric_ptrs))
    {
        uint32_t act = UINT32_MAX;
        uint32_t i;

        for (i = 0u; i < b->library->lyric_count; ++i)
        {
            if (b->library->lyric_times_ms[i] <= elapsed)
                act = i;
            else
                break;
        }
        b->app->ui_router.now_playing.lyric_active = act;
        b->app->ui_router.now_playing.lyric_fraction = 0u;
        if (act != UINT32_MAX)
        {
            uint32_t start = b->library->lyric_times_ms[act];
            uint32_t end = act+1u < b->library->lyric_count ?
                b->library->lyric_times_ms[act+1u] : b->duration_ms;
            b->app->ui_router.now_playing.lyric_fraction = end > start && elapsed > start ?
                (uint16_t)(elapsed >= end ? 256u : den_playback_udiv64((uint64_t)(elapsed-start)*256u,end-start)) : 0u;
        }
        if ((b->lyric_user_scrolled == 0u) && (act != b->lyric_last_active))
        {
            uint32_t first = (act != UINT32_MAX && act > 1u) ? (act - 1u) : 0u;
            uint32_t max_first =
                (b->library->lyric_count > DEN_UI_NP_LYRIC_ROWS)
                    ? (b->library->lyric_count - DEN_UI_NP_LYRIC_ROWS)
                    : 0u;
            if (first > max_first)
                first = max_first;
            b->app->ui_router.now_playing.lyric_first = first;
        }
        b->lyric_last_active = act;
    }
}
