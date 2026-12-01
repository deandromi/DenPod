/* den_playback_bridge.c — see den_playback_bridge.h. */
#include "den_playback_bridge.h"

#include <stddef.h>

#include "den_library_bridge.h"
#include "den_model_playback.h"
#include "den_model_queue.h"

/* --- the divide the image does not have ---------------------------------
 *
 * `/` on a runtime divisor is `__aeabi_uidiv` under `-nostdlib`, and §1.2
 * refuses it. Two ratios need one (chunk milliseconds and a progress byte), so
 * the division is written here as the shift/subtract the helper would be. The
 * remainder is 64-bit so a shift cannot wrap; there is no multiply helper and
 * no call into libgcc.
 */
static uint32_t pb_udiv(uint32_t numerator, uint32_t denominator)
{
    uint32_t quotient = 0u;
    uint64_t remainder = 0u;
    int i;

    if (denominator == 0u)
        return 0u;
    for (i = 31; i >= 0; --i)
    {
        remainder = (remainder << 1) | (uint64_t)((numerator >> (uint32_t)i) & 1u);
        if (remainder >= (uint64_t)denominator)
        {
            remainder -= (uint64_t)denominator;
            quotient |= (1u << (uint32_t)i);
        }
    }
    return quotient;
}

static void pb_text(char *out, uint32_t capacity, const char *text)
{
    uint32_t i = 0u;

    if ((out == NULL) || (capacity == 0u))
        return;
    if (text != NULL)
    {
        while ((i + 1u < capacity) && (text[i] != '\0'))
        {
            out[i] = text[i];
            ++i;
        }
    }
    out[i] = '\0';
}

/* "m:ss" from milliseconds. Constant divisors; no helper. */
static void pb_time(char *out, uint32_t capacity, uint32_t ms)
{
    uint32_t minutes = ms / 60000u;
    uint32_t seconds = (ms / 1000u) % 60u;
    char digits[10];
    uint32_t count = 0u;
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    do
    {
        digits[count] = (char)('0' + (char)(minutes % 10u));
        ++count;
        minutes /= 10u;
    } while ((minutes != 0u) && (count < (uint32_t)sizeof digits));
    for (i = count; (i > 0u) && (at + 1u < capacity); ++at)
    {
        --i;
        out[at] = digits[i];
    }
    if (at + 3u < capacity)
    {
        out[at] = ':';
        out[at + 1u] = (char)('0' + (char)(seconds / 10u));
        out[at + 2u] = (char)('0' + (char)(seconds % 10u));
        at += 3u;
    }
    out[at] = '\0';
}

/* "n of m" — two small decimals and the word between them. */
static void pb_track_of(char *out, uint32_t capacity, uint32_t n, uint32_t m)
{
    char digits[10];
    uint32_t count = 0u;
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    do
    {
        digits[count] = (char)('0' + (char)(n % 10u));
        ++count;
        n /= 10u;
    } while ((n != 0u) && (count < (uint32_t)sizeof digits));
    for (i = count; (i > 0u) && (at + 1u < capacity); ++at)
    {
        --i;
        out[at] = digits[i];
    }
    if (at + 4u < capacity)
    {
        out[at] = ' ';
        out[at + 1u] = 'o';
        out[at + 2u] = 'f';
        out[at + 3u] = ' ';
        at += 4u;
    }
    count = 0u;
    do
    {
        digits[count] = (char)('0' + (char)(m % 10u));
        ++count;
        m /= 10u;
    } while ((m != 0u) && (count < (uint32_t)sizeof digits));
    for (i = count; (i > 0u) && (at + 1u < capacity); ++at)
    {
        --i;
        out[at] = digits[i];
    }
    out[at] = '\0';
}

/* --- the six decoders, behind one switch --------------------------------- */

static void pb_decoder_init(den_playback_bridge *b)
{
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

static int32_t pb_decoder_feed(den_playback_bridge *b, const uint8_t *bytes,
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

static void pb_decoder_finish(den_playback_bridge *b)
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

static int32_t pb_decoder_pull(den_playback_bridge *b, int16_t *out,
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
static uint32_t pb_decoder_rate(const den_playback_bridge *b)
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

/* --- the equaliser's curve ------------------------------------------------ */

static void pb_apply_levels(den_playback_bridge *b)
{
    uint32_t i;
    uint8_t any = 0u;

    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; ++i)
    {
        (void)den_audio_eq_set_band(&b->eq, i, b->eq_levels[i]);
        if (b->eq_levels[i] != 0)
            any = 1u;
    }
    (void)den_audio_eq_set_enabled(&b->eq, any);
    b->have_levels = 1u;
}

static void pb_sync_equaliser(den_playback_bridge *b)
{
    uint32_t i;
    uint8_t changed = 0u;

    if (b->app == NULL)
        return;
    for (i = 0u; i < DEN_AUDIO_EQ_BANDS; ++i)
    {
        int8_t level = b->app->ui_router.equalizer.levels_db[i];

        if ((b->have_levels == 0u) || (b->eq_levels[i] != level))
        {
            b->eq_levels[i] = level;
            changed = 1u;
        }
    }
    if (changed != 0u)
        pb_apply_levels(b);
}

/* --- Now Playing's live text --------------------------------------------- */

static void pb_set_metadata(den_playback_bridge *b)
{
    struct den_model_library_track_info info;
    uint32_t count;

    if ((b->app == NULL) || (b->library == NULL)
        || (b->current == DEN_MODEL_TRACK_NONE))
        return;
    if (den_library_bridge_track_info(b->library, b->current, &info) != 0)
        return;

    b->now_title[0] = '\0';
    b->now_artist[0] = '\0';
    b->now_album[0] = '\0';
    (void)den_model_library_title(&b->library->library, b->current,
                                  b->now_title, sizeof b->now_title);
    (void)den_model_library_artist_name(&b->library->library, b->current,
                                        b->now_artist, sizeof b->now_artist);
    (void)den_model_library_album_name(&b->library->library, b->current,
                                       b->now_album, sizeof b->now_album);
    pb_text(b->now_format, sizeof b->now_format, pb_format_name(b->format));
    pb_time(b->now_duration, sizeof b->now_duration, info.duration_ms);
    b->duration_ms = info.duration_ms;

    count = (uint32_t)den_model_queue_count(&b->queue);
    if (b->playing_number == 0u)
        b->playing_number = 1u;
    pb_track_of(b->now_track_of, sizeof b->now_track_of, b->playing_number,
                count);

    b->app->ui_router.now_playing.title = b->now_title;
    b->app->ui_router.now_playing.artist = b->now_artist;
    b->app->ui_router.now_playing.album = b->now_album;
    b->app->ui_router.now_playing.duration = b->now_duration;
    b->app->ui_router.now_playing.format = b->now_format;
    b->app->ui_router.now_playing.track_of = b->now_track_of;
    b->app->ui_router.now_playing.elapsed = b->now_elapsed;
    b->app->ui_router.now_playing.remaining = b->now_remaining;
    b->app->ui_router.now_playing.playing =
        (uint8_t)((b->running != 0u) ? 1u : 0u);
}

static void pb_update_clock(den_playback_bridge *b)
{
    uint32_t elapsed;
    uint32_t remaining;
    uint32_t progress;

    if ((b->app == NULL) || (b->current == DEN_MODEL_TRACK_NONE))
        return;
    elapsed = den_model_playback_elapsed(&b->playback);
    if ((b->duration_ms != 0u) && (elapsed > b->duration_ms))
        elapsed = b->duration_ms;
    remaining = (b->duration_ms > elapsed) ? (b->duration_ms - elapsed) : 0u;
    pb_time(b->now_elapsed, sizeof b->now_elapsed, elapsed);
    pb_time(b->now_remaining, sizeof b->now_remaining, remaining);
    progress = (b->duration_ms != 0u)
                   ? pb_udiv(elapsed * 255u, b->duration_ms)
                   : 0u;
    if (progress > 255u)
        progress = 255u;

    b->app->ui_router.now_playing.elapsed = b->now_elapsed;
    b->app->ui_router.now_playing.remaining = b->now_remaining;
    b->app->ui_router.now_playing.progress_255 = (uint8_t)progress;
}

/* --- starting and stopping a stream -------------------------------------- */

static int pb_refill(den_playback_bridge *b)
{
    size_t room;
    size_t want;
    int got;

    if (b->read == NULL)
        return 0;
    if (b->file_offset >= b->file_length)
    {
        if (b->finished == 0u)
        {
            pb_decoder_finish(b);
            b->finished = 1u;
        }
        return 0;
    }
    room = (size_t)(b->file_length - b->file_offset);
    want = (room < (size_t)DEN_PLAYBACK_WINDOW_BYTES) ? room
                                                      : (size_t)DEN_PLAYBACK_WINDOW_BYTES;
    got = b->read(b->read_context, b->file_offset, b->window, want);
    if (got != 0)
    {
        if (b->finished == 0u)
        {
            pb_decoder_finish(b);
            b->finished = 1u;
        }
        return 0;
    }
    b->file_offset += (uint64_t)want;
    b->window_len = (uint32_t)want;
    b->window_pos = 0u;
    return 1;
}

static void pb_advance_to_next(den_playback_bridge *b);

static void pb_play_current(den_playback_bridge *b)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;
    struct den_model_library_track_info info;
    den_library_read_fn read = NULL;
    void *context = NULL;
    uint64_t length = 0u;

    if ((b->library == NULL) || (den_model_queue_playing(&b->queue, &track) != 1))
    {
        den_playback_bridge_stop(b);
        return;
    }
    if (den_library_bridge_track_info(b->library, track, &info) != 0)
    {
        den_playback_bridge_stop(b);
        return;
    }
    if (den_library_bridge_track_source(b->library, track, &read, &context,
                                        &length) != 0)
    {
        /* A host suite has no filesystem behind the library; the queue and the
         * screen still work, and the gap is the reader's, not the model's. */
        den_playback_bridge_stop(b);
        return;
    }
    b->current = track;
    if (den_playback_bridge_play(b, info.format, read, context, length)
        != DEN_OK)
    {
        b->current = DEN_MODEL_TRACK_NONE;
        den_playback_bridge_stop(b);
    }
}

static void pb_advance_to_next(den_playback_bridge *b)
{
    if ((b->library != NULL) && (den_model_queue_advance(&b->queue) == 1)
        && (den_model_queue_count(&b->queue) != 0u))
    {
        if (b->playing_number != 0u)
            ++b->playing_number;
        den_model_playback_start(&b->playback);
        pb_play_current(b);
        return;
    }
    den_playback_bridge_stop(b);
    if (b->app != NULL)
        b->app->ui_router.now_playing.playing = 0u;
}

static void pb_consume(den_playback_bridge *b)
{
    uint32_t read_index;

    if (den_audio_ring_next_read(&b->ring, &read_index) != 1)
        return;
    {
        uint32_t rate = (b->sample_rate != 0u) ? b->sample_rate : 44100u;
        uint32_t ms = pb_udiv(b->chunk_pairs[read_index] * 1000u, rate);

        den_model_playback_advance(&b->playback, ms);
    }
    (void)den_audio_ring_consume(&b->ring);
}

/* One bounded step: publish a chunk, consume a chunk, feed one unit, or read
 * more of the file — never two of them. */
static void pb_step(den_playback_bridge *b)
{
    uint32_t index;
    uint32_t pairs = 0u;
    int32_t status;
    uint32_t consumed = 0u;
    uint32_t rate;

    if ((b->started == 0u) || (b->running == 0u))
        return;

    /* A full ring is the consumer's turn; an idle decoder is the producer's. */
    if (den_audio_ring_next_write(&b->ring, &index) == 0)
    {
        pb_consume(b);
        return;
    }

    /* Pull before feeding: a staged unit must be drained, and a feed while it
     * is staged is DEN_DEC_STAGED by the decoder's own contract. */
    status = pb_decoder_pull(b, b->chunks[index], DEN_PLAYBACK_CHUNK_PAIRS,
                             &pairs);
    if (status > 0)
    {
        uint32_t applied = den_audio_eq_apply(&b->eq, b->chunks[index],
                                              pairs * 2u);

        (void)applied;
        b->chunk_pairs[index] = pairs;
        b->chunk_done[index] = 1u;
        (void)den_audio_ring_publish(&b->ring);
        rate = pb_decoder_rate(b);
        if ((rate != 0u) && (rate != b->sample_rate)
            && ((rate == DEN_AUDIO_EQ_RATE_44100)
                || (rate == DEN_AUDIO_EQ_RATE_48000)))
        {
            b->sample_rate = rate;
            if (den_audio_eq_init(&b->eq, rate) == 1)
                pb_apply_levels(b);
        }
        return;
    }

    if (b->finished != 0u)
    {
        if (den_audio_ring_filled(&b->ring) == 0u)
            pb_advance_to_next(b);
        else
            pb_consume(b);
        return;
    }

    if (b->window_pos >= b->window_len)
    {
        if (pb_refill(b) == 0)
            return;
    }

    status = pb_decoder_feed(b, &b->window[b->window_pos],
                             b->window_len - b->window_pos, &consumed);
    if (consumed > 0u)
        b->window_pos += consumed;

    if (status == DEN_DEC_REFUSED)
    {
        b->refused = 1u;
        den_playback_bridge_stop(b);
        return;
    }
    if (status == DEN_DEC_DONE)
    {
        if (b->finished == 0u)
        {
            pb_decoder_finish(b);
            b->finished = 1u;
        }
        return;
    }
    if ((status == DEN_DEC_MORE)
        && ((b->window_len - b->window_pos) == DEN_PLAYBACK_WINDOW_BYTES))
    {
        /* One unit larger than the whole window: this stream declares a frame
         * this image did not size for. Refuse rather than spin on the same
         * bytes forever. */
        b->refused = 1u;
        den_playback_bridge_stop(b);
    }
}

/* --- the public surface -------------------------------------------------- */

void den_playback_bridge_init(den_playback_bridge *bridge, den_app *app)
{
    if (bridge == NULL)
        return;
    bridge->app = app;
    bridge->library = NULL;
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
    bridge->current = DEN_MODEL_TRACK_NONE;
    bridge->started = 0u;
    bridge->running = 0u;
    bridge->finished = 0u;
    bridge->ui_playing = 0u;
    bridge->have_levels = 0u;
    bridge->eq_ready = 0u;
    bridge->refused = 0u;

    (void)den_model_queue_init(&bridge->queue, bridge->slots,
                               (uint16_t)DEN_PLAYBACK_QUEUE_ROWS);
    (void)den_model_playback_init(&bridge->playback);
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    bridge->eq_ready = (uint8_t)den_audio_eq_init(&bridge->eq,
                                                  DEN_AUDIO_EQ_RATE_44100);
    pb_apply_levels(bridge);
}

void den_playback_bridge_bind_library(den_playback_bridge *bridge,
                                      struct den_library_bridge *library)
{
    if (bridge != NULL)
        bridge->library = library;
}

den_err den_playback_bridge_play(den_playback_bridge *bridge, uint8_t format,
                                 den_playback_read_fn read, void *context,
                                 uint64_t length)
{
    if ((bridge == NULL) || (read == NULL) || (length == 0u))
        return DEN_ERR_ARGUMENT;
    if ((format == DEN_INDEX_FORMAT_UNKNOWN) || (format > DEN_INDEX_FORMAT_AAC))
        return DEN_ERR_UNSUPPORTED;

    den_playback_bridge_stop(bridge);
    bridge->format = format;
    bridge->read = read;
    bridge->read_context = context;
    bridge->file_length = length;
    bridge->file_offset = 0u;
    bridge->window_len = 0u;
    bridge->window_pos = 0u;
    bridge->sample_rate = 0u;
    bridge->finished = 0u;
    bridge->refused = 0u;
    bridge->started = 1u;
    bridge->running = 1u;
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    pb_decoder_init(bridge);
    (void)den_model_playback_start(&bridge->playback);
    if (bridge->current != DEN_MODEL_TRACK_NONE)
        pb_set_metadata(bridge);
    return DEN_OK;
}

void den_playback_bridge_stop(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;
    bridge->started = 0u;
    bridge->running = 0u;
    bridge->finished = 0u;
    bridge->read = NULL;
    bridge->read_context = NULL;
    bridge->window_len = 0u;
    bridge->window_pos = 0u;
    (void)den_model_playback_stop(&bridge->playback);
}

void den_playback_bridge_select(den_playback_bridge *bridge,
                                uint32_t track_index)
{
    const den_model_track *refs;
    uint32_t count = 0u;

    if ((bridge == NULL) || (bridge->library == NULL))
        return;
    refs = den_library_bridge_album_tracks(bridge->library, &count);
    if ((refs == NULL) || (count == 0u) || (track_index >= count))
        return;
    if (den_model_queue_set(&bridge->queue, refs, (uint16_t)count) != 1)
        return;
    if (den_model_queue_play_from(&bridge->queue, (uint16_t)track_index) != 1)
        return;
    bridge->playing_number = track_index + 1u;
    den_model_track track = DEN_MODEL_TRACK_NONE;

    if (den_model_queue_playing(&bridge->queue, &track) == 1)
        bridge->current = track;
    pb_play_current(bridge);
    if (bridge->app != NULL)
        bridge->app->ui_router.now_playing.playing = 1u;
}

void den_playback_bridge_service(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;

    if (bridge->app != NULL)
    {
        uint8_t ui = (bridge->app->ui_router.now_playing.playing != 0u) ? 1u
                                                                       : 0u;

        if (ui != bridge->ui_playing)
        {
            bridge->ui_playing = ui;
            if (bridge->started != 0u)
                bridge->running = ui;
            if (ui == 0u)
            {
                (void)den_model_playback_stop(&bridge->playback);
            }
            else if (bridge->current != DEN_MODEL_TRACK_NONE)
            {
                (void)den_model_playback_start(&bridge->playback);
            }
        }
        pb_sync_equaliser(bridge);
    }

    pb_step(bridge);
    pb_update_clock(bridge);
}

void den_playback_bridge_next(den_playback_bridge *bridge)
{
    if ((bridge == NULL) || (den_model_queue_count(&bridge->queue) == 0u))
        return;
    pb_advance_to_next(bridge);
}

void den_playback_bridge_prev(den_playback_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->library == NULL))
        return;
    if (bridge->current == DEN_MODEL_TRACK_NONE)
        return;
    /* The queue keeps only what plays next (§4.5), so "previous" is the track
     * that is playing, from its beginning: §6.4's three-second rule is a seek,
     * and there is no earlier row to seek to. */
    pb_play_current(bridge);
}

uint32_t den_playback_bridge_elapsed(const den_playback_bridge *bridge)
{
    return den_model_playback_elapsed(&bridge->playback);
}
