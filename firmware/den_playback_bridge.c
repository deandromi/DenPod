/* den_playback_bridge.c — see den_playback_bridge.h. */
#include "den_playback_bridge.h"

#include <stddef.h>

#include "den_library_bridge.h"
#include "den_model_playback.h"
#include "den_model_queue.h"
#include "den_prefs.h"
#include "den_time.h"

/* --- the divide the image does not have ---------------------------------
 *
 * `/` on a runtime divisor is `__aeabi_uidiv` under `-nostdlib`, and §1.2
 * refuses it. Two ratios need one (chunk milliseconds and a progress byte), so
 * the division is written here as the shift/subtract the helper would be. The
 * remainder is 64-bit so a shift cannot wrap; there is no multiply helper and
 * no call into libgcc.
 */
static uint32_t pb_udiv64(uint64_t numerator, uint32_t denominator)
{
    uint64_t quotient = 0u;
    uint64_t remainder = 0u;
    uint32_t i;

    if (denominator == 0u)
        return 0u;
    for (i = 0u; i < 64u; ++i)
    {
        remainder = (remainder << 1) | (numerator >> 63);
        numerator <<= 1;
        quotient <<= 1;
        if (remainder >= (uint64_t)denominator)
        {
            remainder -= (uint64_t)denominator;
            quotient |= 1u;
        }
    }
    return (quotient > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)quotient;
}

/* One chunk's milliseconds with the fractional carry kept: pairs * 1000 /
 * rate truncates, so the remainder (`ms_rem_acc`, always < rate) is added
 * to the next chunk instead of lost. The division is pb_udiv64, the same
 * shift/subtract helper the file already uses — a runtime `/` here would
 * be __aeabi_uidiv in the -nostdlib image (§1.2). */
static uint32_t pb_chunk_ms(den_playback_bridge *b, uint32_t pairs,
                            uint32_t rate)
{
    uint64_t total;
    uint32_t ms;

    if (rate == 0u)
        return 0u;
    total = (uint64_t)b->ms_rem_acc + ((uint64_t)pairs * 1000u);
    ms = pb_udiv64(total, rate);
    b->ms_rem_acc = (uint32_t)(total - ((uint64_t)ms * (uint64_t)rate));
    return ms;
}

/* Wall clock in milliseconds, through the file's own divide (a runtime `/`
 * would be __aeabi_uidiv in the -nostdlib image). */
static uint32_t pb_now_ms(void)
{
    return pb_udiv64((uint64_t)(uint32_t)den_time_now(), 1000u);
}

static int pb_resolve_track_source(den_playback_bridge *b, den_model_track track,
                                   den_playback_read_fn *out_read,
                                   void **out_ctx, uint64_t *out_len);
static void pb_stop_stream(den_playback_bridge *b, uint8_t save_resume);
static void pb_prefetch_flush(den_playback_bridge *b);
static void pb_prefetch_maybe_fill(den_playback_bridge *b);
static void pb_prefetch_step(den_playback_bridge *b);
static den_err pb_save_room(den_playback_bridge *b);

static void pb_set_premiere(den_playback_bridge *b, uint8_t active)
{
    if (b->app != NULL && b->app->ui_router.now_playing.premiere_mode != active)
    {
        b->app->ui_router.now_playing.premiere_mode = active;
        ++b->app->ui_router.now_playing.revision;
        b->app->draw_pending = 1u;
    }
}

static uint8_t pb_is_premiere(const den_playback_bridge *b)
{
    return b->app != NULL ? b->app->ui_router.now_playing.premiere_mode : 0u;
}

static den_ui_np_repeat pb_repeat_for_run(const den_playback_bridge *b)
{
    return (b->app == NULL || pb_is_premiere(b)) ? DEN_UI_NP_REPEAT_OFF :
           den_ui_router_repeat(&b->app->ui_router);
}
/* `start_playing` is the caller's explicit intent (1 = sound now, 0 = stage
 * silently): a start never derives it from ambient UI state, and a silent
 * start never touches the output. */
static den_err pb_start_stream(den_playback_bridge *b, uint8_t format,
                               den_playback_read_fn read, void *context,
                               uint64_t length, int32_t adopt_index,
                               uint8_t start_playing);
static void pb_stop_stream_ex(den_playback_bridge *b, uint8_t save_resume,
                              uint8_t flush_prefetch);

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

/* Publish the decoder's own signal format once its header has arrived.
 * During gapless prefetch the decoder may already belong to the next song.
 * Longest label fits in DEN_PLAYBACK_TEXT_BYTES (64), including the NUL. */
static void pb_publish_quality(den_playback_bridge *b, uint32_t rate)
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
    pb_text(out, sizeof b->now_format, pb_format_name(b->format));
    while (out[at] != 0)
        at++;
    if (bits == 16u)
    {
        pb_text(out + at, sizeof b->now_format - at, "  16-bit");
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
        pb_text(out + at, sizeof b->now_format - at, " kbps");
    }
    while (out[at] != 0)
        at++;
    out[at++] = ' ';
    out[at++] = ' ';
    pb_text(out + at, sizeof b->now_format - at, khz);
    b->quality_ready = 1u;
    if ((b->app != NULL)
        && (b->app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING))
        b->app->draw_pending = 1u;
}

/* --- the equaliser's curve ------------------------------------------------ */

/* §4.4's seven presets, as the five gains §11.11's five bands take. Index 0 is
 * Off and index 1 is Flat, so both are a flat curve; the other five are the
 * product's, and the table is the one place they live (the screen mirrors it
 * through `equalizer.levels_db`, and a fader edit overwrites the mirror without
 * destroying the preset's name). Every curve is inside the engine's 19.08 dB
 * headroom cap by inspection: the largest sum of boosts is 11 dB. */
static const int8_t pb_preset_curves[7][DEN_AUDIO_EQ_BANDS] =
{
    { 0, 0, 0, 0, 0 },   /* Off */
    { 0, 0, 0, 0, 0 },   /* Flat */
    { 3, 2, 0, 1, 2 },   /* Warm */
    { 4, 2, -1, 2, 3 },  /* Rock */
    { 3, 1, 0, 1, 3 },   /* Jazz */
    { 2, 1, 0, 1, 2 },   /* Classical */
    { 0, -1, 2, 3, 2 }   /* Vocal */
};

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

static void pb_shuffle_slots(den_playback_bridge *b, uint32_t first,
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
        char digits[12];
        uint32_t n = 0u;
        uint32_t i;

        do
        {
            digits[n++] = (char)('0' + (char)(val % 10u));
            val /= 10u;
        } while ((val > 0u) && (n < (uint32_t)sizeof digits));

        for (i = 0u; (i < n) && ((i + 1u) < capacity); ++i)
            out[i] = digits[n - 1u - i];
        out[i] = '\0';
    }
}

static void pb_sync_queue_ui(den_playback_bridge *b)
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
                pb_time(b->ui_queue_durs[i],
                        (uint32_t)sizeof b->ui_queue_durs[i],
                        info.duration_ms);
            }
        }
        b->ui_queue_items[i].number = b->ui_queue_nums[i];
        b->ui_queue_items[i].title = b->ui_queue_titles[i];
        b->ui_queue_items[i].duration = b->ui_queue_durs[i];
    }

    {
        char digits[10];
        uint32_t n = upcoming;
        uint32_t count = 0u;
        uint32_t at = 0u;
        uint32_t k;
        const char *suf = (upcoming == 1u) ? " track" : " tracks";

        do
        {
            digits[count] = (char)('0' + (char)(n % 10u));
            ++count;
            n /= 10u;
        } while ((n != 0u) && (count < (uint32_t)sizeof digits));
        for (k = count;
             (k > 0u) && (at + 1u < (uint32_t)sizeof b->ui_queue_count_text);
             ++at)
        {
            --k;
            b->ui_queue_count_text[at] = digits[k];
        }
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

static void pb_push_history(den_playback_bridge *b, den_model_track track,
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

static void pb_load_track_lrc(den_playback_bridge *b)
{
    if ((b->app == NULL) || (b->library == NULL))
        return;
    b->lyric_user_scrolled = 0u;
    b->lyric_last_active = 0u;
    b->app->ui_router.now_playing.lyric_browsing = 0u;
    b->app->ui_router.now_playing.lyric_selected = 0u;
    b->app->ui_router.now_playing.lyric_seek_pending = 0u;
    if ((b->current != DEN_MODEL_TRACK_NONE)
        && (den_library_bridge_load_lrc(b->library, b->current) == DEN_OK)
        && (b->library->lyric_count > 0u))
    {
        b->app->ui_router.now_playing.lyrics = b->library->lyric_ptrs;
        b->app->ui_router.now_playing.lyric_count = b->library->lyric_count;
        b->app->ui_router.now_playing.lyric_active = 0u;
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

static void pb_sync_replaygain(den_playback_bridge *b, uint8_t force)
{
    den_ui_rg_mode mode = DEN_UI_RG_OFF;
    int32_t q29 = DEN_AUDIO_RG_UNITY_Q29;
    uint8_t enabled = 0u;

    if (b->eq_ready == 0u)
        return;
    if (b->app != NULL)
        mode = den_ui_router_replaygain(&b->app->ui_router);

    if (mode == DEN_UI_RG_TRACK)
    {
        if (b->track_rg.has_track != 0u)
        {
            q29 = b->track_rg.track_q29;
            enabled = 1u;
        }
        else if (b->track_rg.has_album != 0u)
        {
            q29 = b->track_rg.album_q29;
            enabled = 1u;
        }
    }
    else if (mode == DEN_UI_RG_ALBUM)
    {
        if (b->track_rg.has_album != 0u)
        {
            q29 = b->track_rg.album_q29;
            enabled = 1u;
        }
        else if (b->track_rg.has_track != 0u)
        {
            q29 = b->track_rg.track_q29;
            enabled = 1u;
        }
    }

    if ((force != 0u) || ((uint8_t)mode != b->rg_mode_seen))
    {
        b->rg_mode_seen = (uint8_t)mode;
        if (den_audio_eq_set_replaygain(&b->eq, q29, enabled) == 1)
        {
            if (enabled != 0u)
                (void)den_audio_eq_set_enabled(&b->eq, 1u);
        }
    }
}

static void pb_sync_equaliser(den_playback_bridge *b)
{
    uint32_t i;
    uint8_t changed = 0u;
    uint8_t custom;

    if (b->app == NULL)
        return;

    custom = den_ui_router_is_eq_custom(&b->app->ui_router);
    if (custom != 0u)
    {
        b->eq_custom_seen = 1u;
    }
    else
    {
        uint8_t preset = den_ui_router_eq_preset(&b->app->ui_router);

        if (preset >= 7u)
            preset = 0u;
        if ((b->eq_custom_seen != 0u) || (b->have_levels == 0u)
            || (preset != b->eq_preset_seen))
        {
            b->eq_custom_seen = 0u;
            b->eq_preset_seen = preset;
            for (i = 0u; i < DEN_AUDIO_EQ_BANDS; ++i)
            {
                int8_t level = pb_preset_curves[preset][i];

                if ((b->have_levels == 0u)
                    || (b->app->ui_router.equalizer.levels_db[i] != level))
                {
                    b->app->ui_router.equalizer.levels_db[i] = level;
                    b->eq_levels[i] = level;
                    changed = 1u;
                }
            }
        }
    }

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
    {
        pb_apply_levels(b);
        if (b->rg_scanned != 0u)
            pb_sync_replaygain(b, 1u);
    }
}

/* Match visible occurrences once each. Repeated tracks must not all
 * travel from the first instance. No references survive the queue edit. */
static void pb_visible_rows(den_playback_bridge *b,den_model_track rows[4])
{
    for (unsigned i=0;i<4;i++)
    {
        rows[i]=DEN_MODEL_TRACK_NONE;
        (void)den_model_queue_row(&b->queue,b->app->ui_router.now_playing.queue_first+i+1u,&rows[i]);
    }
}

static void pb_row_motion(den_playback_bridge *b,den_model_track before[4])
{
    den_model_track after[4];
    den_ui_motion *m=&b->app->ui_frame.motion;
    pb_visible_rows(b,after);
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

static void pb_sync_shuffle(den_playback_bridge *b)
{
    uint8_t shuf;
    uint32_t count;

    if (b->app == NULL)
        return;
    if (pb_is_premiere(b))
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
    pb_visible_rows(b,before);
    if (shuf != 0u)
    {
        if (b->rng_state == 0u)
            b->rng_state = (uint32_t)den_time_now() ^ (uint32_t)b->current_hash;
        pb_shuffle_slots(b, 1u, count);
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
    pb_sync_queue_ui(b);
    pb_row_motion(b,before);
}

/* --- Now Playing's live text --------------------------------------------- */

static void pb_update_clock(den_playback_bridge *b);

static void pb_publish_current(den_playback_bridge *b)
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
    pb_text(b->now_format, sizeof b->now_format, pb_format_name(b->format));
    pb_publish_quality(b, pb_decoder_rate(b));
    pb_time(b->now_duration, sizeof b->now_duration, info.duration_ms);
    b->duration_ms = info.duration_ms;
    b->last_clock_valid = 0u; /* a new duration repaints the clock band */

    count = (uint32_t)den_model_queue_count(&b->queue);
    if (b->playing_number == 0u)
        b->playing_number = 1u;
    pb_track_of(b->now_track_of, sizeof b->now_track_of, b->playing_number,
                (count > 0u) ? (b->playing_number + count - 1u) : count);

    {
        den_ui_router *r = &b->app->ui_router;
        unsigned i;
        if (r->journey_count < 5u) ++r->journey_count;
        for (i=r->journey_count-1u; i>0u; --i)
            pb_text(r->journey[i], sizeof r->journey[i], r->journey[i-1]);
        pb_text(r->journey[0], sizeof r->journey[0], b->now_title);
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
    pb_update_clock(b);
}

static void pb_update_clock(den_playback_bridge *b)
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
            || (pb_udiv64(remaining, 1000u)
                != pb_udiv64(prev_remaining, 1000u)))
        {
            pb_time(b->now_elapsed, sizeof b->now_elapsed, elapsed);
            pb_time(b->now_remaining, sizeof b->now_remaining, remaining);
            b->app->ui_router.now_playing.elapsed = b->now_elapsed;
            b->app->ui_router.now_playing.remaining = b->now_remaining;
            b->last_clock_sec = pb_udiv64(elapsed, 1000u);
        }
        progress = (b->duration_ms != 0u)
                       ? pb_udiv64((uint64_t)elapsed * 255u, b->duration_ms)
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
        uint32_t act = 0u;
        uint32_t i;

        for (i = 0u; i < b->library->lyric_count; ++i)
        {
            if (b->library->lyric_times_ms[i] <= elapsed)
                act = i;
            else
                break;
        }
        b->app->ui_router.now_playing.lyric_active = act;
        {
            uint32_t start = b->library->lyric_times_ms[act];
            uint32_t end = act+1u < b->library->lyric_count ?
                b->library->lyric_times_ms[act+1u] : b->duration_ms;
            b->app->ui_router.now_playing.lyric_fraction = end > start && elapsed > start ?
                (uint16_t)(elapsed >= end ? 256u : pb_udiv64((uint64_t)(elapsed-start)*256u,end-start)) : 0u;
        }
        if ((b->lyric_user_scrolled == 0u) && (act != b->lyric_last_active))
        {
            uint32_t first = (act > 1u) ? (act - 1u) : 0u;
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

/* --- §11.2's last jump: the codec and the I2S ---------------------------- */

static uint8_t pb_codec_ready(const den_playback_bridge *b)
{
    return ((b->codec != NULL) && (b->codec->initialised != 0u)) ? 1u : 0u;
}

static uint8_t pb_i2s_ready(const den_playback_bridge *b)
{
    return ((b->i2s != NULL) && (b->i2s->initialised != 0u)) ? 1u : 0u;
}

/* §11.5's three playable rates: 44.1 and 48 kHz native, and 32 kHz via the
 * codec's 48 kHz setting with an 8 MHz MCLK. Every other rate is refused. */
static uint8_t pb_rate_supported(uint32_t rate)
{
    return ((rate == DEN_AUDIO_EQ_RATE_44100)
            || (rate == DEN_AUDIO_EQ_RATE_48000)
            || (rate == DEN_AUDIO_EQ_RATE_32000))
               ? 1u
               : 0u;
}

void den_playback_bridge_set_sleep_timer_minutes(den_playback_bridge *bridge,
                                                 uint8_t minutes)
{
    /* The device root now owns the single sleep timer; the bridge keeps only
     * the album-end expiry flag. This stays as a source-compatible no-op for
     * the settings import. */
    (void)bridge;
    (void)minutes;
}

/* Write the person's volume and the ceiling to the codec, or remember them for
 * the next start when the codec is not up. The I2S has no volume: §11.10's
 * ladder is the analog stage and nothing else. */
static void pb_audio_volume(den_playback_bridge *b, uint8_t force)
{
    uint8_t vol;
    uint8_t limit;

    if (b->app == NULL)
        return;
    vol = b->app->ui_router.now_playing.volume_255;
    limit = den_ui_router_volume_limit(&b->app->ui_router);
    if ((force == 0u) && (vol == b->last_vol_255)
        && (limit == b->last_vol_limit))
    {
        return;
    }
    b->last_vol_255 = vol;
    b->last_vol_limit = limit;
    if (pb_codec_ready(b) != 0u)
    {
        (void)den_codec_set_volume(b->codec, vol, limit);
    }
}

/* Start the output for a track, and again after a pause. The order is
 * den_codec.h's: mute, stop the transmitter, change the rate while it is
 * stopped, start, set the volume, unmute (§11.10: the master mute is the
 * pause). A NULL or uninitialised half is skipped, so a suite with no codec
 * still drives the ring. */
static void pb_audio_begin(den_playback_bridge *b)
{
    uint32_t rate;

    /* Lazy power-off recovery: a codec powered down after 5 s idle comes
     * back through its own init, which leaves the master mute engaged —
     * the unmute below is still the only step from silence to sound. */
    if (b->codec_powered_down != 0u)
    {
        if ((b->codec != NULL) && (b->pmu != NULL))
            (void)den_codec_init(b->codec, b->pmu);
        b->codec_powered_down = 0u;
    }
    b->pause_since_valid = 0u;

    if (b->app == NULL)
        return;
    rate = (b->sample_rate != 0u) ? b->sample_rate : DEN_AUDIO_EQ_RATE_44100;
    if (pb_rate_supported(rate) == 0u)
        rate = DEN_AUDIO_EQ_RATE_44100;

    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_mute(b->codec, 1u);
    if (pb_i2s_ready(b) != 0u)
        (void)den_i2s_stop(b->i2s);
    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_rate(b->codec, rate);
    if (pb_i2s_ready(b) != 0u)
        (void)den_i2s_set_rate(b->i2s, rate);
    if (pb_i2s_ready(b) != 0u)
        (void)den_i2s_start(b->i2s);
    pb_audio_volume(b, 1u);
    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_mute(b->codec, 0u);

    b->audio_unmuted =
        ((pb_codec_ready(b) != 0u) || (pb_i2s_ready(b) != 0u)) ? 1u : 0u;
}

static void pb_audio_silence(den_playback_bridge *b)
{
    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_mute(b->codec, 1u);
    if (pb_i2s_ready(b) != 0u)
        (void)den_i2s_stop(b->i2s);
    b->audio_unmuted = 0u;
}

/* Stamp the moment playback stopped being `running`. The first stamp
 * wins until a start clears it: a stop inside a track change is followed
 * at once by pb_audio_begin, which clears the stamp again. */
static void pb_note_pause(den_playback_bridge *b)
{
    if (b->pause_since_valid == 0u)
    {
        b->pause_since_ms = pb_now_ms();
        b->pause_since_valid = 1u;
    }
}

/* Lazy codec power-off: with a PMU bound, 5 s after the transition away
 * from playing the codec (LDO4, MCLK, output stage) is powered down.
 * Unsigned subtraction is wrap-safe across the millisecond clock. */
static void pb_codec_power_service(den_playback_bridge *b)
{
    if ((b->codec == NULL) || (b->pmu == NULL)
        || (b->codec_powered_down != 0u) || (b->running != 0u))
        return;
    if (b->pause_since_valid == 0u)
    {
        pb_note_pause(b);
        return;
    }
    if ((uint32_t)(pb_now_ms() - b->pause_since_ms) >= 5000u)
    {
        (void)den_codec_power_off(b->codec);
        b->codec_powered_down = 1u;
        b->audio_unmuted = 0u;
    }
}

/* --- §6.8's resume, for spoken audio ------------------------------------- */

/* Only a podcast episode or an audiobook chapter is remembered. A position is
 * the model's elapsed, clamped to the track's own length, and the record is the
 * one den_prefs.h owns; the bridge keeps no copy of it. */
static void pb_resume_save(den_playback_bridge *b)
{
    uint32_t elapsed;

    if ((b->current_spoken == 0u) || (b->current == DEN_MODEL_TRACK_NONE)
        || (b->current_hash == 0u))
        return;
    if ((b->app == NULL) || (b->app->prefs == NULL))
        return;
    elapsed = den_model_playback_elapsed(&b->playback);
    if ((b->duration_ms != 0u) && (elapsed > b->duration_ms))
        elapsed = b->duration_ms;
    (void)den_prefs_save_resume(b->app->prefs, b->current_hash, elapsed);
}

static void pb_resume_restore(den_playback_bridge *b)
{
    uint32_t elapsed = 0u;

    if ((b->current_spoken == 0u) || (b->current_hash == 0u))
        return;
    if ((b->app == NULL) || (b->app->prefs == NULL))
        return;
    if (den_prefs_load_resume(b->app->prefs, b->current_hash, &elapsed)
        != DEN_OK)
        return;
    if ((b->duration_ms != 0u) && (elapsed > b->duration_ms))
        elapsed = b->duration_ms;
    (void)den_model_playback_seek(&b->playback, elapsed);
    if ((b->started != 0u) && (elapsed > 0u))
        b->pending_seek_ms = elapsed;
}

/* --- §4.4's transient volume bar ----------------------------------------- */

/* Write a debounced volume change to the state log, once. Updating
 * `volume_saved` here keeps den_app_poll's pass from writing a
 * duplicate record for the same change. A refused append leaves the change
 * dirty and moves the retry window forward, so neither the marker nor the
 * dirty bit can hide a volume that never reached the log. */
static void pb_volume_flush(den_playback_bridge *b)
{
    uint8_t vol;

    if ((b->volume_dirty == 0u) || (b->app == NULL))
        return;
    vol = b->app->ui_router.now_playing.volume_255;
    if (vol == b->app->volume_saved)
    {
        b->volume_dirty = 0u;
        return;
    }
    if (b->app->prefs == NULL)
    {
        b->app->volume_saved = vol;
        b->volume_dirty = 0u;
        return;
    }
    if (den_prefs_save_volume(b->app->prefs, vol) == DEN_OK)
    {
        b->app->volume_saved = vol;
        b->volume_dirty = 0u;
    }
    else
    {
        b->app->prefs_faults++;
        b->volume_dirty_since_us = den_time_now();
    }
}

static void pb_service_volume(den_playback_bridge *b)
{
    uint8_t vol;
    uint8_t limit;
    uint8_t visible;

    if (b->app == NULL)
        return;
    vol = b->app->ui_router.now_playing.volume_255;
    limit = den_ui_router_volume_limit(&b->app->ui_router);
    visible = b->app->ui_router.now_playing.volume_visible;

    /* A quiet second after the last detent writes the knob once, not
     * once per click (each append is a state-log write on the audio
     * path). Pause, stop and track change flush sooner, below. */
    if ((b->volume_dirty != 0u)
        && (den_time_since(b->volume_dirty_since_us) >= 1000000u))
    {
        pb_volume_flush(b);
    }

    if ((vol != b->last_vol_255) || (limit != b->last_vol_limit))
    {
        if (b->audio_unmuted != 0u)
            pb_audio_volume(b, 0u);
        else
        {
            b->last_vol_255 = vol;
            b->last_vol_limit = limit;
        }
        /* A wheel turn is the only thing that moves the knob, and a turn
         * shows the bar: mark it dirty for the debounced write above.
         * den_app_poll's own persist stands down while dirty. */
        if (visible != 0u)
        {
            b->volume_dirty = 1u;
            b->volume_dirty_since_us = den_time_now();
        }
        b->vol_overlay_until_us = den_time_add_us(den_time_now(), 2000000u);
    }

    if (visible != 0u)
    {
        if (b->vol_visible_seen == 0u)
        {
            b->vol_visible_seen = 1u;
            b->vol_overlay_until_us = den_time_add_us(den_time_now(), 2000000u);
        }
        if ((b->vol_overlay_until_us != 0u)
            && (den_time_reached(den_time_now(), b->vol_overlay_until_us) != 0))
        {
            b->app->ui_router.now_playing.volume_visible = 0u;
            b->vol_visible_seen = 0u;
            b->vol_overlay_until_us = 0u;
            if ((b->app->ui_frame.fb != NULL)
                && (den_ui_router_draw(&b->app->ui_frame, &b->app->ui_router)
                    == DEN_OK))
            {
                b->app->ui_dirty = 1u;
            }
        }
    }
    else
    {
        b->vol_visible_seen = 0u;
    }
}

static void pb_stop_stream(den_playback_bridge *b, uint8_t save_resume);

/* --- starting and stopping a stream -------------------------------------- */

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
static int pb_refill(den_playback_bridge *b)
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
     * never from storage: pb_prefetch_step bursts disk bytes into the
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
             * single read pb_step performs per pass), then copy. A read
             * error marks the segment EOF inside the burst, which is the
             * finish below — the retry budget lives in the burst, so a
             * persistent failure is attempted three times in total. */
            pb_prefetch_step(b);
            avail = seg->ring_bytes - seg->read_cursor;
        }
        if (avail == 0u)
        {
            if ((seg->eof != 0u) && (b->finished == 0u))
            {
                pb_decoder_finish(b);
                b->finished = 1u;
            }
            return 0;
        }
    }

    /* At/beyond the file end the ring is exhausted: finish (the EOF tail
     * already in the window is fed by pb_step's finished branch). */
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
        pb_sync_replaygain(b, 1u);
    }
    b->file_offset += (uint64_t)want;
    b->window_len = (uint32_t)(keep + want);
    b->window_pos = 0u;
    return 1;
}

static int pb_resolve_track_source(den_playback_bridge *b, den_model_track track,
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
 * most DEN_PLAYBACK_PREFETCH_CHUNK per pb_step pass for the tail segment,
 * opening the next queued track's segment the moment the tail reaches
 * EOF — without waiting for the decoder to finish the current track. A
 * burst ends at the high watermark (28 MiB) or when every queued track is
 * buffered to EOF; it resumes when the buffered bytes fall below the low
 * watermark (4 MiB). Seek, queue jump, stop and error flush the ring;
 * a gapless transition pops the finished segment and plays straight out
 * of the next segment's RAM bytes. */

static void pb_prefetch_flush(den_playback_bridge *b)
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

static void pb_prefetch_seed_segment(den_playback_bridge *b, uint32_t index,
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
static void pb_prefetch_pop_active(den_playback_bridge *b)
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

static uint8_t pb_prefetch_all_eof(const den_playback_bridge *b)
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
    rep = pb_repeat_for_run(b);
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
    if ((pb_resolve_track_source(b, next_track, &read, &context, &length) != 0)
        || (read == NULL) || (length == 0u))
    {
        b->prefetch_no_next = 1u;
        return 0;
    }
    b->prefetch_segment_count++;
    pb_prefetch_seed_segment(b, b->prefetch_segment_count - 1u, next_track,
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
        pb_prefetch_seed_segment(b, 0u, b->current, (uint8_t)b->format,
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

static void pb_prefetch_step(den_playback_bridge *b)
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

static void pb_stop_stream(den_playback_bridge *b, uint8_t save_resume);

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
static int pb_record_track_failure(den_playback_bridge *b, uint16_t code,
                                   uint32_t detail, uint64_t ctx)
{
    uint32_t count = den_model_queue_count(&b->queue);
    den_ui_np_repeat rep = pb_repeat_for_run(b);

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
    den_ui_np_repeat rep = pb_repeat_for_run(b);

    pb_drop_carry_at_track_end(b);
    den_model_track prev = b->current;
    uint32_t prev_num = b->playing_number;

    if ((b->library != NULL) && (den_model_queue_advance(&b->queue) == 1)
        && (den_model_queue_count(&b->queue) != 0u))
    {
        if (prev != DEN_MODEL_TRACK_NONE)
        {
            pb_push_history(b, prev, prev_num);
            pb_resume_save(b);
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
            pb_push_history(b, prev, prev_num);
            pb_resume_save(b);
            b->current = DEN_MODEL_TRACK_NONE;
        }
        if (b->shuffle_seen != 0u)
        {
            pb_shuffle_slots(b, 0u, (uint32_t)den_model_queue_count(&b->queue));
        }
        b->playing_number = 1u;
        den_model_playback_start(&b->playback);
        return 1;
    }
    pb_set_premiere(b, 0u);
    pb_stop_stream(b, 1u);
    pb_sync_queue_ui(b);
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

static uint8_t pb_is_spoken_track(den_playback_bridge *b, den_model_track track,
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

static void pb_play_current(den_playback_bridge *b, uint8_t start_playing)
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
            pb_stop_stream(b, 1u);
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
                if ((pb_record_track_failure(b, 0u, 3u, (uint64_t)track) != 0)
                    && (pb_advance_queue_step(b) != 0))
                {
                    continue;
                }
                return;
            }
            pb_stop_stream(b, 1u);
            return;
        }
        if ((info.flags & DEN_INDEX_FLAG_UNPLAYABLE) != 0u)
        {
            if ((pb_record_track_failure(b, (uint16_t)info.format, 5u,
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
            && (pb_resolve_track_source(b, track, &read, &context, &length) != 0))
        {
            /* A host suite without an audio source keeps queue & screen intact. */
            if (has_source != 0u)
            {
                if ((pb_record_track_failure(b, (uint16_t)info.format, 4u,
                                             info.content_hash)
                     != 0)
                    && (pb_advance_queue_step(b) != 0))
                {
                    continue;
                }
                return;
            }
            pb_stop_stream(b, 1u);
            return;
        }

        /* A different track begins: the one leaving keeps its position if it was
         * spoken audio (§6.8). */
        if ((b->current != DEN_MODEL_TRACK_NONE) && (b->current != track))
            pb_resume_save(b);

        b->current = track;
        if (b->queue_mixed_spoken != 0u)
            b->current_spoken = pb_is_spoken_track(b, track, b->current_spoken);
        b->scrobble_played_ms = 0u;
        b->scrobble_logged = 0u;
        if (pb_start_stream(b, info.format, read, context, length, adopt_index,
                            start_playing)
            != DEN_OK)
        {
            if ((pb_record_track_failure(b, (uint16_t)info.format, 1u,
                                         info.content_hash)
                 != 0)
                && (pb_advance_queue_step(b) != 0))
            {
                continue;
            }
            b->current = DEN_MODEL_TRACK_NONE;
            return;
        }
        pb_load_track_lrc(b);
        pb_sync_queue_ui(b);
        pb_resume_restore(b);
        return;
    }
}

static void pb_advance_to_next(den_playback_bridge *b)
{
    /* The intent is the sounding state at the moment of the advance,
     * captured explicitly: an automatic advance is sounding, and a
     * person's Next while paused stages the new track silently. */
    uint8_t start_playing = b->running;

    if (pb_advance_queue_step(b) != 0)
        pb_play_current(b, start_playing);
}

static void pb_on_track_failure(den_playback_bridge *b, uint16_t code,
                                uint32_t detail, uint64_t ctx)
{
    if (b->preview)
    {
        pb_stop_stream(b, 0u);
        b->app->ui_router.quiz[0].save.stage = DEN_QUIZ_ERROR;
        return;
    }
    if (pb_record_track_failure(b, code, detail, ctx) != 0)
        pb_advance_to_next(b);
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
    b->scrobble_played_ms = 0u;
    b->scrobble_logged = 0u;
    (void)den_model_playback_start(&b->playback);
    pb_publish_current(b);
    pb_load_track_lrc(b);
    pb_sync_queue_ui(b);
    pb_resume_restore(b);
    new_rate = pb_decoder_rate(b);
    if ((new_rate != 0u) && (new_rate != b->sample_rate)
        && (pb_rate_supported(new_rate) != 0u))
    {
        b->sample_rate = new_rate;
        if (den_audio_eq_init(&b->eq, new_rate) == 1)
        {
            pb_apply_levels(b);
            pb_sync_replaygain(b, 1u);
        }
        pb_audio_begin(b);
    }
}

static void pb_on_ring_pop(den_playback_bridge *b)
{
    if (b->gapless_tail_chunks > 0u)
    {
        b->gapless_tail_chunks--;
        if (b->gapless_tail_chunks == 0u)
        {
            pb_gapless_commit(b);
        }
    }
}

static int pb_gapless_prepare_next(den_playback_bridge *b)
{
    den_ui_np_repeat rep = pb_repeat_for_run(b);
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
    else if (pb_resolve_track_source(b, next_track, &read, &context, &length)
             != 0)
    {
        return 0;
    }
    if ((read == NULL) || (length == 0u))
        return 0;

    if (transition == 1u)
    {
        if (b->current != DEN_MODEL_TRACK_NONE)
            pb_push_history(b, b->current, b->playing_number);
        (void)den_model_queue_advance(&b->queue);
        if (b->playing_number != 0u)
            ++b->playing_number;
    }
    else if (transition == 2u)
    {
        if (b->current != DEN_MODEL_TRACK_NONE)
            pb_push_history(b, b->current, b->playing_number);
        if (den_model_queue_set(&b->queue, b->orig_slots, b->orig_count) != 1)
            return 0;
        b->playing_number = 1u;
    }

    if ((b->current != DEN_MODEL_TRACK_NONE) && (b->current != next_track))
        pb_resume_save(b);

    tail = den_audio_ring_filled(&b->ring);
    b->current = next_track;
    if (b->queue_mixed_spoken != 0u)
    {
        b->current_spoken = pb_is_spoken_track(b, next_track,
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
    pb_decoder_init(b);

    if (adopt_segment != 0u)
    {
        /* Pop the finished track's segment; the lookahead segment (and
         * any behind it) stay in the ring as the new head. */
        pb_prefetch_pop_active(b);
    }
    else
    {
        pb_prefetch_flush(b);
        pb_prefetch_seed_segment(b, 0u, next_track, info.format, read,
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
        pb_publish_current(b);
        pb_load_track_lrc(b);
        pb_sync_queue_ui(b);
        pb_resume_restore(b);
    }
    else
    {
        b->gapless_tail_chunks = tail;
        b->gapless_pending = 1u;
    }
    den_playback_bridge_save_queue(b);
    return 1;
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
    slot = pb_udiv64((uint64_t)den_model_playback_elapsed(&b->playback) * DEN_UI_NP_LEVELS,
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

static void pb_consume(den_playback_bridge *b)
{
    uint32_t read_index;
    uint32_t rate;
    uint32_t ms;

    pb_gapless_commit(b);
    if (den_audio_ring_next_read(&b->ring, &read_index) != 1)
        return;
    rate = (b->sample_rate != 0u) ? b->sample_rate : 44100u;
    pb_waveform(b, b->chunks[read_index], b->chunk_pairs[read_index]);
    ms = pb_chunk_ms(b, b->chunk_pairs[read_index], rate);
    den_model_playback_advance(&b->playback, ms);
    pb_maybe_scrobble(b, ms);
    (void)den_audio_ring_consume(&b->ring);
    pb_on_ring_pop(b);
}

/* The same consumption, through the DMA. Up to DEN_I2S_HALF_FRAMES
 * (4,096 frames = four consecutive 1,024-pair chunks) are peeked into one
 * batch and handed to den_i2s_write in a single call, filling a DMA half
 * exactly. Every accepted segment advances the clock, fractional carry,
 * waveform and scrobbling once, in ring order. The original ring chunk is
 * released only after its whole extent is accepted. A short write keeps
 * only the unaccepted suffix at the batch head; nothing is re-read and no
 * frame is handed over or accounted twice. */
static void pb_drain_pcm(den_playback_bridge *b)
{
    uint32_t rate;
    uint32_t accepted;
    uint32_t requested;
    uint32_t offset;
    uint32_t remaining;
    uint32_t i;

    if (pb_i2s_ready(b) == 0u)
        return;
    /* Also covers dma-only callers when the tail became empty on an earlier
     * pass. The commit itself refuses while any batch or ring audio remains. */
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

    /* The retained batch always starts with the unaccepted suffix. */
    requested = b->i2s_batch_len;
    if (b->i2s_write_fn != NULL)
    {
        accepted = b->i2s_write_fn(b->i2s, b->i2s_batch, requested);
    }
    else
    {
        accepted = den_i2s_write(b->i2s, b->i2s_batch, requested);
    }
    if (accepted == 0u)
        return; /* back-pressure: the batch goes on the next pass */
    if (accepted > requested)
        accepted = requested; /* defensive bound; the HAL never does this */

    rate = (b->sample_rate != 0u) ? b->sample_rate : 44100u;
    offset = 0u;
    while ((offset < accepted) && (b->i2s_batch_chunk_count > 0u))
    {
        uint32_t take = b->i2s_batch_pairs[0] - b->i2s_batch_accepted;
        uint32_t ms;

        if (take > (accepted - offset))
            take = accepted - offset;
        if (take == 0u)
            break; /* only possible if a caller corrupted the public batch state */

        /* Every accepted segment reaches every accounting consumer once. The
         * fractional carry spans segments and original chunk boundaries. */
        pb_waveform(b, &b->i2s_batch[offset * 2u], take);
        ms = pb_chunk_ms(b, take, rate);
        den_model_playback_advance(&b->playback, ms);
        pb_maybe_scrobble(b, ms);
        b->i2s_batch_accepted += take;
        offset += take;

        if (b->i2s_batch_accepted == b->i2s_batch_pairs[0])
        {
            /* Release and pop only after the whole original chunk—not merely
             * its currently retained suffix—has been accepted and accounted. */
            (void)den_audio_ring_consume(&b->ring);
            for (i = 1u; i < b->i2s_batch_chunk_count; ++i)
                b->i2s_batch_pairs[i - 1u] = b->i2s_batch_pairs[i];
            b->i2s_batch_chunk_count--;
            b->i2s_batch_accepted = 0u;
            pb_on_ring_pop(b);
        }
    }

    /* accepted == offset for every valid batch. Keep only the suffix that the
     * transmitter has not accepted, including after an exact chunk boundary. */
    remaining = b->i2s_batch_len - offset;
    for (i = 0u; i < (remaining * 2u); ++i)
        b->i2s_batch[i] = b->i2s_batch[offset * 2u + i];
    b->i2s_batch_len = remaining;
    if (b->i2s_batch_chunk_count == 0u)
    {
        b->i2s_batch_len = 0u;
        b->i2s_batch_accepted = 0u;
    }
    pb_gapless_commit(b);
}

/* The pre-256-chunk name, kept as the drain's internal caller spelling in
 * pb_step's older branches. */
static void pb_drain_i2s(den_playback_bridge *b)
{
    pb_drain_pcm(b);
}

/* One bounded step: hand a ready chunk to an idle DMA, publish a chunk, consume
 * a chunk, feed one unit, or read more of the file — never two of them. */
static void pb_step(den_playback_bridge *b)
{
    uint32_t index;
    uint32_t pairs = 0u;
    int32_t status;
    uint32_t consumed = 0u;
    uint32_t rate;

    if ((b->started == 0u) || (b->running == 0u))
        return;

    /* One bounded prefetch read per pass, ahead of the decode step: the
     * burst runs alongside decoding and draining (even with a full PCM
     * ring), at most DEN_PLAYBACK_PREFETCH_CHUNK from storage, so the UI
     * pass that calls service never waits on a multi-megabyte burst. */
    pb_prefetch_step(b);

    /* Feed the DMA immediately whenever a ring chunk is waiting and at least
     * both ping-pong halves are empty / idle, so the first chunk reaches I2S
     * without waiting for the 256-chunk PCM ring to fill. */
    if ((pb_i2s_ready(b) != 0u) && (den_audio_ring_filled(&b->ring) > 0u)
        && ((b->i2s->active == 0xFFu)
            || ((b->i2s->ready[0] == 0u) && (b->i2s->ready[1] == 0u))))
    {
        pb_drain_i2s(b);
        return;
    }

    /* A full ring is the consumer's turn; an idle decoder is the producer's. */
    if (den_audio_ring_next_write(&b->ring, &index) == 0)
    {
        if (pb_i2s_ready(b) != 0u)
            pb_drain_i2s(b);
        else
            pb_consume(b);
        return;
    }

    /* Every decoder names its rate while feed parses the header, before any
     * pull. Judge that rate before touching the write chunk: a deferred pull
     * would otherwise be overwritten by the next pass and silently drop the
     * beginning of the new track. */
    rate = pb_decoder_rate(b);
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
        if (pb_i2s_ready(b) != 0u)
            pb_drain_pcm(b);
        else
            pb_consume(b);
        return;
    }
    if ((rate != 0u) && (pb_rate_supported(rate) == 0u))
    {
        /* An unsupported rate is a bad track, not playback at the wrong speed. */
        pb_on_track_failure(b, (uint16_t)b->format, 6u, b->current_hash);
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
            if (pb_i2s_ready(b) != 0u)
                pb_drain_pcm(b);
            else if (b->i2s_batch_len == 0u)
                pb_consume(b);
            return;
        }
        b->sample_rate = rate;
        b->ms_rem_acc = 0u;
        if (den_audio_eq_init(&b->eq, rate) == 1)
        {
            pb_apply_levels(b);
            pb_sync_replaygain(b, 1u);
        }
        /* Re-clock while the transmitter is stopped, before the first chunk
         * at the new rate reaches its equaliser. */
        pb_audio_begin(b);
    }

    /* Pull before feeding: a staged unit must be drained, and a feed while it
     * is staged is DEN_DEC_STAGED by the decoder's own contract. */
    status = pb_decoder_pull(b, b->chunks[index], DEN_PLAYBACK_CHUNK_PAIRS,
                             &pairs);
    if (status > 0)
    {
        uint32_t applied;

        rate = pb_decoder_rate(b);
        b->consecutive_bad_tracks = 0u;
        if (!b->preview) pb_publish_quality(b, rate);
        if ((b->pending_seek_ms != 0u) && (b->sample_rate != 0u))
        {
            uint32_t resume_ms = b->pending_seek_ms;
            b->pending_seek_ms = 0u;
            (void)den_playback_bridge_seek_ms(b, resume_ms);
            return;
        }

        applied = den_audio_eq_apply(&b->eq, b->chunks[index], pairs * 2u);
        (void)applied;
        b->chunk_pairs[index] = pairs;
        (void)den_audio_ring_publish(&b->ring);
        return;
    }

    if (b->finished != 0u)
    {
        /* The EOF refill can finish with a straddling tail still in the
         * window (the last frame's bytes, compacted to the front). Feed
         * that remainder once — feed-after-finish is legal (den_decode.h)
         * and is how the final frame reaches the decoder — then drop
         * what it did not take. The DONE path below discards its
         * remainder instead, so only an EOF tail is ever fed here. */
        if (b->window_pos < b->window_len)
        {
            uint32_t tail_consumed = 0u;
            int32_t tail_status =
                pb_decoder_feed(b, &b->window[b->window_pos],
                                b->window_len - b->window_pos,
                                &tail_consumed);

            (void)tail_consumed;
            b->window_pos = b->window_len;
            if ((tail_status < 0) && (tail_status != DEN_DEC_STAGED))
            {
                pb_on_track_failure(b, (uint16_t)b->format, 2u,
                                    b->current_hash);
            }
            return;
        }
        if (b->preview)
        {
            if (!den_audio_ring_filled(&b->ring)) pb_stop_stream(b, 0u);
            else if (pb_i2s_ready(b)) pb_drain_i2s(b);
            else pb_consume(b);
            return;
        }
        if (pb_gapless_prepare_next(b) != 0)
            return;

        if (den_audio_ring_filled(&b->ring) == 0u)
        {
            if ((b->app != NULL)
                && (den_ui_router_sleep_mode(&b->app->ui_router)
                    == DEN_UI_SLEEP_ALBUM))
            {
                pb_set_premiere(b, 0u);
                pb_stop_stream(b, 1u);
                b->app->ui_router.now_playing.playing = 0u;
                b->album_sleep_expired = 1u;
                return;
            }
            if (b->app && !b->current_spoken && b->current_album_id &&
                den_model_queue_count(&b->queue)==1u && pb_repeat_for_run(b)==DEN_UI_NP_REPEAT_OFF)
            {
                b->app->ui_frame.motion.ended = 1u;
                b->app->ui_frame.motion.end_at = den_time_now();
            }
            pb_advance_to_next(b);
            if (b->rooms_enabled)
                den_playback_bridge_save_queue(b);
        }
        else if (pb_i2s_ready(b) != 0u)
            pb_drain_i2s(b);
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

    if ((status < 0) && (status != DEN_DEC_STAGED))
    {
        /* Every negative status but STAGED is a statement about the stream:
         * den_decode.h's named refusals sit below the shared base and each
         * decoder returns its own, so comparing only against
         * DEN_DEC_REFUSED would let a named refusal (-2..-9) fall through
         * and spin on a window that never advances. STAGED is the caller's
         * bug and is never reached here, because this pulls before feeding. */
        pb_on_track_failure(b, (uint16_t)b->format, 2u, b->current_hash);
        return;
    }
    if (status == DEN_DEC_DONE)
    {
        /* DONE is the decoder's own end: the rest of the window is past
         * its declared end and is discarded, never fed again (only the
         * EOF-refill tail in the finished branch above is fed). */
        b->window_pos = b->window_len;
        if (b->finished == 0u)
        {
            pb_decoder_finish(b);
            b->finished = 1u;
        }
        return;
    }
    if ((status == DEN_DEC_MORE) && (consumed == 0u))
    {
        if ((b->window_len - b->window_pos) == DEN_PLAYBACK_WINDOW_BYTES)
        {
            /* One unit larger than the whole window: refuse rather than spin. */
            pb_on_track_failure(b, (uint16_t)b->format, 3u, b->current_hash);
        }
        else
        {
            /* Compact remaining tail and fetch more bytes, or finish at EOF. */
            (void)pb_refill(b);
        }
    }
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
    bridge->pmu = NULL;
    bridge->codec_powered_down = 0u;
    bridge->pause_since_valid = 0u;
    bridge->pause_since_ms = 0u;
    bridge->last_clock_ms = 0u;
    bridge->last_clock_sec = 0u;
    bridge->last_clock_valid = 0u;
    bridge->prefetch_bursts = 0u;
    bridge->prefetch_reads = 0u;
    pb_prefetch_flush(bridge);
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
    bridge->gapless_tail_chunks = 0u;
    bridge->gapless_pending = 0u;
    bridge->lyric_user_scrolled = 0u;
    bridge->eq_custom_seen = 0u;
    bridge->album_sleep_expired = 0u;
    bridge->lyric_last_active = 0u;
    bridge->orig_count = 0u;
    bridge->shuffle_seen = 0u;
    bridge->rooms_enabled = 0u;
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
    bridge->audio_unmuted = 0u;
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
    pb_apply_levels(bridge);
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

void den_playback_bridge_bind_audio(den_playback_bridge *bridge,
                                    den_codec *codec, den_i2s *i2s)
{
    uint8_t output_changed;
    uint8_t batch_active;

    if (bridge == NULL)
        return;
    output_changed = ((bridge->codec != codec)
                      || (bridge->i2s != i2s)) ? 1u : 0u;
    batch_active = ((bridge->i2s_batch_len != 0u)
                    || (bridge->i2s_batch_accepted != 0u)
                    || (bridge->i2s_batch_chunk_count != 0u)) ? 1u : 0u;
    /* A different output is silence until the next start: the old one may be
     * mid-chunk, and a chunk's position belongs to the ring that was feeding
     * it. With a retained partial batch, continuing through the no-output ring
     * consumer would account the published head a second time and later release
     * the wrong chunk. Stop at this existing contract boundary instead; the
     * queue and settings survive, and the next start clears ring and batch. */
    if ((output_changed != 0u) && (bridge->started != 0u)
        && (batch_active != 0u))
    {
        pb_stop_stream(bridge, 1u);
    }
    else
    {
        pb_audio_silence(bridge);
    }
    bridge->codec = codec;
    bridge->i2s = i2s;
    bridge->codec_powered_down = 0u;
    bridge->pause_since_valid = 0u;
    bridge->i2s_out_pos = 0u;
    bridge->i2s_draining = 0u;
    bridge->last_vol_255 = 0u;
    bridge->last_vol_limit = 0u;
}

static den_err pb_start_stream(den_playback_bridge *bridge, uint8_t format,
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
            pb_prefetch_pop_active(bridge);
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
    /* Set from the caller's intent before pb_publish_current mirrors it into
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
        pb_prefetch_seed_segment(bridge, 0u, bridge->current, format, read,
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
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    bridge->quality_ready = 0u;
    bridge->now_bitrate = 0u;
    pb_decoder_init(bridge);
    (void)den_model_playback_start(&bridge->playback);
    if (bridge->current != DEN_MODEL_TRACK_NONE)
        pb_publish_current(bridge);
    bridge->ui_playing = ((bridge->app != NULL)
                          && (bridge->app->ui_router.now_playing.playing != 0u))
                             ? 1u
                             : 0u;

    if (start_playing != 0u)
    {
        /* §11.2's last jump: a track begins at the default rate and is
         * re-clocked the moment its decoder's header names the real one
         * (pb_step). A silent start never reaches the output at all: the
         * next Play edge in den_playback_bridge_service begins it. */
        pb_audio_begin(bridge);
    }
    else
    {
        pb_audio_silence(bridge);
    }
    return DEN_OK;
}

den_err den_playback_bridge_play(den_playback_bridge *bridge, uint8_t format,
                                 den_playback_read_fn read, void *context,
                                 uint64_t length)
{
    /* A direct play is an explicit sounding start, as it always was. */
    den_err err = pb_start_stream(bridge, format, read, context, length, -1, 1u);
    if (err == DEN_OK)
        pb_set_premiere(bridge, 0u);
    return err;
}

static void pb_stop_stream_ex(den_playback_bridge *b, uint8_t save_resume,
                              uint8_t flush_prefetch)
{
    /* A stop (including the stop inside a track change) is a flush
     * point for a debounced volume write. */
    pb_volume_flush(b);
    if (save_resume != 0u)
        pb_resume_save(b);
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
    b->ms_rem_acc = 0u;
    b->current_hash = 0u;
    b->scrobble_played_ms = 0u;
    b->scrobble_logged = 0u;
    b->i2s_batch_len = 0u;
    b->i2s_batch_accepted = 0u;
    b->i2s_batch_chunk_count = 0u;
    /* Stop flushes the prefetch ring (unless the caller is adopting a
     * lookahead segment out of it) and stamps the pause for the lazy
     * codec power-off; a start clears the stamp in pb_audio_begin. */
    if (flush_prefetch != 0u)
        pb_prefetch_flush(b);
    pb_note_pause(b);
    (void)den_model_playback_stop(&b->playback);
    pb_audio_silence(b);
}

static void pb_stop_stream(den_playback_bridge *b, uint8_t save_resume)
{
    pb_stop_stream_ex(b, save_resume, 1u);
    if (save_resume != 0u && b->app != NULL)
        den_ui_now_playing_set_liner_note(&b->app->ui_router.now_playing, NULL);
}

void den_playback_bridge_stop(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;
    pb_set_premiere(bridge, 0u);
    if (bridge->preview)
    {
        bridge->preview = 0u;
        bridge->current = bridge->saved_track;
        bridge->app->ui_router.quiz[0].playing = 0u;
        pb_stop_stream(bridge, 0u);
    }
    else pb_stop_stream(bridge, 1u);
    bridge->consecutive_bad_tracks = 0u;
    if (bridge->app != NULL)
        bridge->app->ui_router.now_playing.playing = 0u;
}

void den_playback_bridge_charge_hold(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;

    if (bridge->preview != 0u)
        den_playback_bridge_stop(bridge);
    bridge->running = 0u;
    bridge->ui_playing = 0u;
    bridge->prefetch_filling = 0u;
    if (bridge->app != NULL)
    {
        bridge->app->ui_router.now_playing.playing = 0u;
        bridge->app->ui_router.now_playing.scrub_active = 0u;
    }
    pb_audio_silence(bridge);
    pb_note_pause(bridge);
    if (pb_codec_ready(bridge) != 0u
        && den_codec_power_off(bridge->codec) == DEN_OK)
        bridge->codec_powered_down = 1u;
}

/* Start the run already copied into `orig_slots`. When the selected list
 * fits the 8,192-row arena `orig_slots` holds the whole list and
 * `queue_offset` is the chosen track's index in it, so Repeat All wraps to
 * the list's first track; the queue itself is set from the chosen track on,
 * which is what keeps a selection past the arena playing at row 0 with up
 * to 8,192 upcoming tracks behind it — never clamped to row 127. A list
 * past the arena keeps the windowed copy and an offset of 0. `track_index`
 * is the chosen track's index in the full list, kept for the "n of m"
 * number (and the shuffle seed). Mood runs preserve their ranked order when
 * first queued, even with smart shuffle enabled. */
static void pb_start_selected_run(den_playback_bridge *bridge,
                                  uint32_t track_index, uint32_t queue_offset,
                                  uint8_t spoken, uint8_t premiere,
                                  uint8_t preserve_order)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;

    if ((bridge == NULL) || (bridge->orig_count == 0u)
        || (queue_offset >= bridge->orig_count))
        return;
    if (bridge->current != DEN_MODEL_TRACK_NONE)
        pb_resume_save(bridge);
    bridge->history_count = 0u;
    bridge->consecutive_bad_tracks = 0u;
    bridge->album_sleep_expired = 0u;

    if (den_model_queue_set(&bridge->queue,
                            bridge->orig_slots + queue_offset,
                            bridge->orig_count - queue_offset)
        != 1)
        return;
    pb_set_premiere(bridge, premiere);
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
            pb_shuffle_slots(bridge, 1u, c);
        }
    }
    else
    {
        bridge->shuffle_seen = 0u;
    }

    if (den_model_queue_playing(&bridge->queue, &track) == 1)
        bridge->current = track;
    pb_sync_queue_ui(bridge);
    /* Choosing from a list is §6.4's "play the selection": explicit intent
     * to sound, even when the previous track was paused. */
    pb_play_current(bridge, 1u);
    den_playback_bridge_save_queue(bridge);
    if (bridge->app != NULL)
    {
        uint8_t active = (bridge->started != 0u) ? 1u : 0u;
        bridge->app->ui_router.now_playing.playing = active;
        bridge->ui_playing = active;
    }
}

static void pb_select_run(den_playback_bridge *bridge,
                          const den_model_track *refs, uint32_t count,
                          uint32_t track_index, uint8_t spoken)
{
    uint32_t copy_start;
    uint32_t cap;
    uint32_t i;

    if ((bridge == NULL) || (refs == NULL) || (count == 0u)
        || (track_index >= count))
        return;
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
    for (i = 0u; i < cap; ++i)
        bridge->orig_slots[i] = refs[copy_start + i];
    bridge->orig_count = cap;
    /* The queue starts at the chosen track: its offset within orig_slots
     * is track_index past the copy start (the index itself for a full
     * copy, zero for the windowed one). */
    pb_start_selected_run(bridge, track_index, track_index - copy_start,
                          spoken, 0u, 0u);
}

/* Contract C (Wave 3A): the loaded list's count and a copy out of it. A
 * list that fits the arena is copied whole from index 0 (Repeat All then
 * wraps to its first track, and the queue starts at `track_index` via the
 * offset pb_start_selected_run applies); a longer list keeps the windowed
 * copy from `track_index`, so the chosen track is row 0 however long the
 * list is. */
#define PB_SELECT_ALBUM 0u
#define PB_SELECT_PLAYLIST 1u
#define PB_SELECT_PODCAST 2u
#define PB_SELECT_AUDIOBOOK 3u

static den_err pb_select_library_run(den_playback_bridge *bridge, uint32_t kind,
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
    case PB_SELECT_ALBUM:
        count = den_library_bridge_album_track_count(bridge->library);
        break;
    case PB_SELECT_PLAYLIST:
        count = den_library_bridge_playlist_track_count(bridge->library);
        break;
    case PB_SELECT_PODCAST:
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
    case PB_SELECT_ALBUM:
        copied = den_library_bridge_copy_album_tracks(bridge->library,
                                                      copy_start,
                                                      bridge->orig_slots, cap);
        break;
    case PB_SELECT_PLAYLIST:
        copied = den_library_bridge_copy_playlist_tracks(bridge->library,
                                                         copy_start,
                                                         bridge->orig_slots,
                                                         cap);
        break;
    case PB_SELECT_PODCAST:
        copied = den_library_bridge_copy_podcast_tracks(bridge->library,
                                                        copy_start,
                                                        bridge->orig_slots,
                                                        cap);
        break;
    default:
        copied = den_library_bridge_copy_audiobook_tracks(bridge->library,
                                                          copy_start,
                                                          bridge->orig_slots,
                                                          cap);
        break;
    }
    if (copied == 0u)
        return DEN_ERR_STATE;
    bridge->orig_count = copied;
    /* The queue starts at the chosen track: its offset within orig_slots
     * is track_index past the copy start (the index itself for a full
     * copy, zero for the windowed one). */
    pb_start_selected_run(bridge, track_index, track_index - copy_start,
                          spoken, premiere, 0u);
    return DEN_OK;
}

void den_playback_bridge_select(den_playback_bridge *bridge,
                                uint32_t track_index)
{
    (void)pb_select_library_run(bridge, PB_SELECT_ALBUM, track_index, 0u, 0u);
}

den_err den_playback_bridge_start_premiere(den_playback_bridge *bridge)
{
    if (bridge == NULL || bridge->app == NULL)
        return DEN_ERR_ARGUMENT;
    den_err err = pb_select_library_run(bridge, PB_SELECT_ALBUM, 0u, 0u, 1u);
    if (err == DEN_OK && !bridge->started)
    {
        pb_set_premiere(bridge, 0u);
        err = DEN_ERR_STATE;
    }
    return err;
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

    for (uint32_t i = 0u; i < *out_count; ++i)
        bridge->orig_slots[i] = s_pb_queue_rebuild[i];
    bridge->orig_count = *out_count;
    pb_start_selected_run(bridge, 0u, 0u, 0u, 0u, 0u);
    return bridge->started ? DEN_OK : DEN_ERR_STATE;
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

    for (uint16_t i = 0u; i < count; ++i)
        bridge->orig_slots[i] = tracks[i];
    bridge->orig_count = count;
    pb_start_selected_run(bridge, 0u, 0u, 0u, 0u, 1u);
    return bridge->started ? DEN_OK : DEN_ERR_STATE;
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

void den_playback_bridge_select_playlist(den_playback_bridge *bridge,
                                         uint32_t track_index)
{
    (void)pb_select_library_run(bridge, PB_SELECT_PLAYLIST, track_index, 0u, 0u);
}

void den_playback_bridge_select_podcast(den_playback_bridge *bridge,
                                        uint32_t track_index)
{
    (void)pb_select_library_run(bridge, PB_SELECT_PODCAST, track_index, 1u, 0u);
}

void den_playback_bridge_select_audiobook(den_playback_bridge *bridge,
                                          uint32_t track_index)
{
    (void)pb_select_library_run(bridge, PB_SELECT_AUDIOBOOK, track_index, 1u, 0u);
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
        pb_is_spoken_track(b, track, 0u) ||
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
        den_library_bridge_resolve_hashes(b->library, s->hash, s->count, tracks);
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
static int pb_quiz_service(den_playback_bridge *b)
{
    den_ui_router *r = &b->app->ui_router;
    den_ui_music_game *q = &r->quiz[0];
    int needle = r->active == DEN_UI_SCREEN_NEEDLE;
    if (!needle && b->preview)
    {
        pb_stop_stream(b, 0u);
        b->preview = q->playing = 0u;
        b->current = b->saved_track;
        if (b->saved_started && den_model_queue_count(&b->queue))
        {
            pb_play_current(b, b->saved_running);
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
            pb_stop_stream(b, 0u);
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
        pb_stop_stream(b, 0u);
        b->current = DEN_MODEL_TRACK_NONE;
        q->request = q->playing = 0u;
        if (track == DEN_MODEL_TRACK_NONE ||
            den_library_bridge_track_info(b->library, track, &info) != 0 ||
            pb_resolve_track_source(b, track, &read, &ctx, &length) != 0 ||
            pb_start_stream(b, info.format, read, ctx, length, -1, 1u) != DEN_OK)
            q->save.stage = DEN_QUIZ_ERROR;
        else
            q->playing = 1u;
        b->app->draw_pending = 1u;
    }
    if (!b->preview)
        return 0;
    pb_codec_power_service(b);
    if (q->playing)
    {
        pb_step(b);
        if (!b->started || den_model_playback_elapsed(&b->playback) >= 5000u)
        {
            if (b->started)
                pb_stop_stream(b, 0u);
            q->playing = 0u;
            b->app->draw_pending = 1u;
        }
    }
    return 1;
}

void den_playback_bridge_service(den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return;

    if (bridge->app != NULL)
    {
        if (pb_quiz_service(bridge)) return;
        uint8_t ui = (bridge->app->ui_router.now_playing.playing != 0u) ? 1u
                                                                       : 0u;

        /* The volume is mirrored before the play/pause edge: a start calls
         * pb_audio_begin, which writes the knob, and a change serviced after
         * that would look like no change at all and lose the store append. */
        pb_sync_equaliser(bridge);
        pb_sync_replaygain(bridge, 0u);
        pb_sync_shuffle(bridge);
        (void)den_model_playback_set_repeat(
            &bridge->playback,
            pb_model_repeat(pb_repeat_for_run(bridge)));
        pb_service_volume(bridge);

        if (ui != bridge->ui_playing)
        {
            bridge->ui_playing = ui;
            if (bridge->started != 0u)
                bridge->running = ui;
            if (ui == 0u)
            {
                /* Pausing flushes a debounced volume write at once. */
                pb_volume_flush(bridge);
                /* §6.8: a spoken track's position is written when the person
                 * pauses it, not only when it ends. Pausing keeps the clock's
                 * elapsed_ms intact so resuming continues mid-track. */
                pb_resume_save(bridge);
                if (bridge->started == 0u)
                    (void)den_model_playback_stop(&bridge->playback);
                pb_audio_silence(bridge);
                /* The pause the lazy codec power-off counts from, and a
                 * paused burst stops reading: the HDD may sleep on the
                 * buffered bytes while the person is paused. */
                pb_note_pause(bridge);
                bridge->prefetch_filling = 0u;
            }
            else if (bridge->current != DEN_MODEL_TRACK_NONE)
            {
                if (bridge->started != 0u)
                {
                    pb_audio_begin(bridge);
                }
                else
                {
                    /* The Play edge itself is the intent to sound. */
                    pb_play_current(bridge, 1u);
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

    pb_codec_power_service(bridge);
    pb_step(bridge);
    pb_update_clock(bridge);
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
    pb_advance_to_next(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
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
            pb_sync_queue_ui(bridge);
            pb_play_current(bridge, was_running);
            den_playback_bridge_save_queue(bridge);
            return 1;
        }
    }
    pb_play_current(bridge, was_running);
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
    uint32_t actual = 0u;

    if ((bridge == NULL) || (bridge->started == 0u))
        return DEN_ERR_STATE;
    bridge->pending_seek_ms = 0u;
    if ((bridge->duration_ms != 0u) && (target_ms > bridge->duration_ms))
        target_ms = bridge->duration_ms;
    rate = (bridge->sample_rate != 0u) ? bridge->sample_rate : 44100u;
    target_sample = pb_udiv64((uint64_t)target_ms * (uint64_t)rate, 1000u);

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
                    ? (uint64_t)pb_udiv64(span * (uint64_t)target_ms,
                                          bridge->duration_ms)
                    : 0u;
            if (den_aac_seek_reset_adts(&bridge->decoder.aac, target_sample)
                != 0)
                return DEN_ERR_STATE;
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
                          + (uint64_t)pb_udiv64(span * (uint64_t)target_ms,
                                                bridge->duration_ms))
                       : start_off;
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
            uint32_t anchor = pb_udiv64(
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
                    uint32_t seg_start = pb_udiv64(
                        (uint64_t)bridge->duration_ms * anchor,
                        (DEN_INDEX_SEEK_ANCHORS - 1u));
                    uint32_t seg_end = pb_udiv64(
                        (uint64_t)bridge->duration_ms * (anchor + 1u),
                        (DEN_INDEX_SEEK_ANCHORS - 1u));
                    uint32_t seg_len =
                        (seg_end > seg_start) ? (seg_end - seg_start) : 1u;
                    uint32_t into = (target_ms > seg_start)
                                        ? (target_ms - seg_start)
                                        : 0u;

                    byte_off = a0 + (uint64_t)pb_udiv64((a1 - a0) * into,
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
                              + (uint64_t)pb_udiv64(span * (uint64_t)target_ms,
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
    pb_prefetch_flush(bridge);
    pb_prefetch_seed_segment(bridge, 0u, bridge->current,
                             (uint8_t)bridge->format, bridge->read,
                             bridge->read_context, bridge->file_length,
                             byte_off);
    bridge->prefetch_segment_count = 1u;
    bridge->gapless_tail_chunks = 0u;
    bridge->gapless_pending = 0u;
    (void)den_audio_ring_init(&bridge->ring, DEN_PLAYBACK_RING_CHUNKS);
    (void)den_audio_eq_reset(&bridge->eq);
    /* The ring is empty but the transmitter may still hold the old
     * position's DMA halves: stop/start it so stale audio cannot play
     * into the new position. Only while actually sounding — a paused
     * seek leaves the (already stopped) transmitter alone. */
    if ((bridge->audio_unmuted != 0u) && (pb_i2s_ready(bridge) != 0u))
    {
        (void)den_i2s_stop(bridge->i2s);
        (void)den_i2s_start(bridge->i2s);
    }
    bridge->ms_rem_acc = 0u;
    (void)den_model_playback_seek(&bridge->playback, target_ms);
    pb_update_clock(bridge);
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
    pb_visible_rows(bridge,before);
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
    pb_sync_queue_ui(bridge);
    pb_row_motion(bridge,before);
    return 1;
}

int den_playback_bridge_queue_drop(den_playback_bridge *bridge)
{
    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    if (den_model_queue_carry_drop(&bridge->queue) != 1)
        return 0;
    bridge->app->ui_router.now_playing.queue_carrying = 0u;
    pb_sync_queue_ui(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
}

int den_playback_bridge_queue_cancel(den_playback_bridge *bridge)
{
    uint32_t origin;

    if ((bridge == NULL) || (bridge->app == NULL))
        return 0;
    den_model_track before[4];
    pb_visible_rows(bridge,before);
    origin = bridge->queue.origin;
    if (den_model_queue_carry_cancel(&bridge->queue) != 1)
        return 0;
    bridge->app->ui_router.now_playing.queue_carrying = 0u;
    if (origin > 0u)
        bridge->app->ui_router.now_playing.queue_selected = origin - 1u;
    pb_sync_queue_ui(bridge);
    pb_row_motion(bridge,before);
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
    pb_sync_queue_ui(bridge);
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
        pb_push_history(bridge, bridge->current, bridge->playing_number);
    if (den_model_queue_play_from(&bridge->queue, model_row) != 1)
        return 0;
    bridge->playing_number += model_row;
    bridge->app->ui_router.now_playing.queue_carrying = 0u;
    bridge->app->ui_router.now_playing.queue_selected = 0u;
    bridge->app->ui_router.now_playing.queue_first = 0u;
    if (den_model_queue_playing(&bridge->queue, &trk) == 1)
        bridge->current = trk;
    (void)den_model_playback_start(&bridge->playback);
    pb_sync_queue_ui(bridge);
    /* §6.4's Centre in the queue is "play from here": explicit sounding
     * intent, even from paused. */
    pb_play_current(bridge, 1u);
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
        pb_select_run(bridge, arr, 1u, 0u, spoken);
        return 1;
    }
    if (den_model_queue_append(&bridge->queue, track) != 1)
        return 0;
    pb_set_premiere(bridge, 0u);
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
    pb_sync_queue_ui(bridge);
    den_playback_bridge_save_queue(bridge);
    return 1;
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

static void pb_apply_room(den_playback_bridge *b, uint8_t room_id,
                          const den_prefs_room_record *room)
{
    den_model_track *resolved = s_pb_restore_resolved;
    den_ui_router *router = &b->app->ui_router;
    den_ui_now_playing *np = &router->now_playing;
    uint32_t start = room->cursor;
    uint32_t cursor = 0u;
    uint32_t count = 0u;
    uint32_t elapsed = room->elapsed_ms;
    uint8_t blind_mode = np->blind_mode;
    uint8_t layout = np->layout;
    uint8_t progress_style = np->progress_style;
    uint8_t show_format = np->show_format;
    den_ui_room_state room_override = np->room_override;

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
    router->listening.room_active = room_id;
    uint32_t revision = np->revision;
    den_ui_now_playing_init(np);
    np->revision = revision + 1u;
    np->blind_mode = blind_mode;
    np->layout = layout;
    np->progress_style = progress_style;
    np->show_format = show_format;
    np->room_override = room_override;
    den_ui_router_set_similar(router, NULL, 0u);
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
                pb_push_history(b, resolved[i], i + 1u);
        }
        b->orig_count = count;
        b->playing_number = cursor + 1u;
        b->queue_mixed_spoken = 1u;
        pb_play_current(b, 0u);
        if (b->started)
        {
            if (b->current != resolved[cursor])
                elapsed = 0u;
            if (b->duration_ms != 0u && elapsed > b->duration_ms)
                elapsed = b->duration_ms;
            (void)den_model_playback_seek(&b->playback, elapsed);
            b->pending_seek_ms = elapsed;
            pb_update_clock(b);
        }
    }
    pb_sync_queue_ui(b);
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
    if (room_id == bridge->app->ui_router.listening.room_active)
        return DEN_OK;

    den_prefs *prefs = bridge->app->prefs;
    den_err err = pb_load_room(bridge, room_id);
    if (err == DEN_OK)
        err = pb_save_room(bridge);
    if (err == DEN_OK)
        err = den_prefs_save_active_room(prefs, room_id);
    if (err != DEN_OK)
        return err;

    pb_apply_room(bridge, room_id, &s_pb_room_restore);
    bridge->rooms_enabled = 1u;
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

    /* Clear first, before any early return: after a USB reclaim the index
     * may be a different file than the one these track ids came from, and
     * a stale id pointing into the new index is a wrong song (or a track
     * past its end), never a queue worth keeping. Every refusal below
     * therefore restores to the empty queue, not to the previous sync's. */
    bridge->queue.carrying = 0u;
    bridge->queue.carried = 0u;
    bridge->queue.origin = 0u;
    (void)den_model_queue_clear(&bridge->queue);
    for (i = 0u; i < DEN_PLAYBACK_QUEUE_ROWS; ++i)
    {
        bridge->slots[i] = DEN_MODEL_TRACK_NONE;
        bridge->orig_slots[i] = DEN_MODEL_TRACK_NONE;
    }
    bridge->orig_count = 0u;
    bridge->current = DEN_MODEL_TRACK_NONE;
    bridge->history_count = 0u;
    bridge->playing_number = 0u;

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
        return;
    }
    bridge->app->ui_router.listening.room_active = 0u;
    pb_set_premiere(bridge, 0u);
    if (den_prefs_load_queue(bridge->app->prefs, rec) != DEN_OK)
        return;
    if (rec->count == 0u)
        return;
    if (rec->count > DEN_PLAYBACK_QUEUE_ROWS)
        rec->count = (uint16_t)DEN_PLAYBACK_QUEUE_ROWS;
    saved_elapsed = rec->elapsed_ms;

    (void)den_library_bridge_resolve_hashes(bridge->library, rec->hashes,
                                             rec->count, resolved);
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
    bridge->current_spoken = pb_is_spoken_track(bridge, resolved[0], 0u);
    bridge->queue_mixed_spoken = 1u;
    pb_sync_queue_ui(bridge);
    /* Restored silent: the start itself carries paused intent, so the
     * output is never begun and the play bit never flips on the way. */
    pb_play_current(bridge, 0u);
    /* Restored paused (pause stamp for the codec's lazy power-off). */
    pb_note_pause(bridge);
    if (saved_elapsed > 0u)
    {
        (void)den_model_playback_seek(&bridge->playback, saved_elapsed);
        bridge->pending_seek_ms = saved_elapsed;
        /* pb_play_current already tried the dedicated spoken resume. The
         * queue position is only its fallback: USB stop can append a newer
         * resume after the queue was saved, so apply that record last. Read
         * the model back as well so a newer zero position clears the pending
         * queue seek instead of leaving it armed for the next service pass. */
        pb_resume_restore(bridge);
        bridge->pending_seek_ms =
            den_model_playback_elapsed(&bridge->playback);
    }
    /* Restored paused so rebooting never blasts audio unexpectedly. */
    bridge->running = 0u;
    bridge->app->ui_router.now_playing.playing = 0u;
    bridge->ui_playing = 0u;
    pb_audio_silence(bridge);
    pb_update_clock(bridge);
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
    first = (act > 1u) ? (act - 1u) : 0u;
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
    uint32_t first;
    uint32_t max_first;
    den_err err = DEN_OK;

    if ((bridge == NULL) || (bridge->library == NULL)
        || (lyric_index >= bridge->library->lyric_count))
    {
        return DEN_ERR_ARGUMENT;
    }

    target_ms = bridge->library->lyric_times_ms[lyric_index];
    bridge->lyric_user_scrolled = 0u;
    bridge->lyric_last_active = lyric_index;

    if (bridge->app != NULL)
    {
        bridge->app->ui_router.now_playing.lyric_browsing = 0u;
        bridge->app->ui_router.now_playing.lyric_seek_pending = 0u;
        bridge->app->ui_router.now_playing.lyric_active = lyric_index;
        bridge->app->ui_router.now_playing.lyric_selected = lyric_index;
        first = (lyric_index > 1u) ? (lyric_index - 1u) : 0u;
        max_first = (bridge->library->lyric_count > DEN_UI_NP_LYRIC_ROWS)
                        ? (bridge->library->lyric_count - DEN_UI_NP_LYRIC_ROWS)
                        : 0u;
        if (first > max_first)
            first = max_first;
        bridge->app->ui_router.now_playing.lyric_first = first;
    }

    if (bridge->current != DEN_MODEL_TRACK_NONE)
    {
        if (bridge->started != 0u)
        {
            err = den_playback_bridge_seek_ms(bridge, target_ms);
            if (err == DEN_ERR_STATE)
            {
                (void)den_model_playback_seek(&bridge->playback, target_ms);
                bridge->pending_seek_ms = target_ms;
                err = DEN_OK;
            }
            if (bridge->running == 0u)
            {
                bridge->running = 1u;
                bridge->ui_playing = 1u;
                if (bridge->app != NULL)
                    bridge->app->ui_router.now_playing.playing = 1u;
                pb_audio_begin(bridge);
            }
        }
        else
        {
            pb_play_current(bridge, 1u);
            if (bridge->started != 0u)
            {
                bridge->running = 1u;
                bridge->ui_playing = 1u;
                if (bridge->app != NULL)
                    bridge->app->ui_router.now_playing.playing = 1u;
                err = den_playback_bridge_seek_ms(bridge, target_ms);
                if (err == DEN_ERR_STATE)
                {
                    (void)den_model_playback_seek(&bridge->playback, target_ms);
                    bridge->pending_seek_ms = target_ms;
                    err = DEN_OK;
                }
            }
            else
            {
                (void)den_model_playback_seek(&bridge->playback, target_ms);
                bridge->pending_seek_ms = target_ms;
            }
        }
    }

    pb_update_clock(bridge);
    return err;
}

int den_playback_bridge_play_similar(den_playback_bridge *bridge,
                                     uint8_t start_index)
{
    uint8_t count = 0u;
    const den_model_track *tracks;
    uint32_t i;
    uint32_t idx;

    if ((bridge == NULL) || (bridge->library == NULL))
        return 0;
    tracks = den_library_bridge_similar_tracks(bridge->library, &count);
    if ((tracks == NULL) || (count == 0u))
        return 0;
    idx = (start_index < count) ? (uint32_t)start_index : 0u;
    for (i = 0u; i < (uint32_t)count; ++i)
        bridge->orig_slots[i] = tracks[i];
    bridge->orig_count = (uint32_t)count;
    pb_start_selected_run(bridge, idx, idx, 0u, 0u, 0u);
    return 1;
}

/* --- Contract D: Wave 4A power hooks -------------------------------------- */

void den_playback_bridge_bind_pmu(den_playback_bridge *bridge, den_pmu *pmu)
{
    if (bridge != NULL)
        bridge->pmu = pmu;
}

uint8_t den_playback_bridge_is_playing(const den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return 0u;
    return ((bridge->started != 0u) && (bridge->running != 0u)
            && (bridge->refused == 0u))
               ? 1u
               : 0u;
}

uint8_t den_playback_bridge_disk_can_sleep(const den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return 0u;
    if (den_playback_bridge_is_playing(bridge) == 0u)
        return 1u;
    if (pb_prefetch_all_eof(bridge) != 0u)
        return 1u;
    if ((bridge->prefetch_filling == 0u)
        && (bridge->prefetch_buffered_bytes >= DEN_PLAYBACK_PREFETCH_LOW))
        return 1u;
    return 0u;
}

uint8_t den_playback_bridge_needs_cpu_boost(const den_playback_bridge *bridge)
{
    if (bridge == NULL)
        return 0u;
    if ((bridge->prefetch_filling != 0u) && (den_playback_bridge_is_playing(bridge) != 0u))
        return 1u;
    if ((bridge->started != 0u) && (bridge->running != 0u)
        && (bridge->refused == 0u)
        && (den_audio_ring_filled(&bridge->ring)
            < (DEN_PLAYBACK_RING_CHUNKS >> 1u)))
    {
        return 1u;
    }
    return 0u;
}

void den_playback_bridge_service_dma_only(void *context)
{
    den_playback_bridge *bridge = (den_playback_bridge *)context;

    if (bridge == NULL)
        return;
    if (den_playback_bridge_is_playing(bridge) == 0u)
        return;
    /* Already-decoded PCM only: no storage read is started here, which is
     * what makes this safe as a den_disk_yield_fn during HDD spin-up. */
    if (pb_i2s_ready(bridge) != 0u)
        pb_drain_pcm(bridge);
    else
        pb_consume(bridge);
}
