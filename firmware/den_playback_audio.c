/* den_playback_audio.c — the output path: codec and I2S begin/silence,
 * the volume knob and its debounced persistence, the atomic ReplayGain/EQ
 * curve sync, the spoken-audio resume record, the lazy codec power-off, and
 * the Wave 4A power hooks (bind, charge hold, the disk-sleep and CPU-boost
 * answers, the DMA-only pump). */

#include "den_playback_audio.h"
#include "den_playback_bridge.h"
#include "den_playback_prefetch.h"
#include "den_playback_stream.h"
#include "den_playback_track.h"
#include "den_playback_util.h"
#include "den_hw.h"
#include "den_regs_s5l8702.h"
#include "den_time.h"

#define PB_FADE_ONE 32768u

/* The volume limit level's ceiling on the 0..255 knob, one entry per level
 * (0=Off, 1=80%, 2=60%, 3=70%, 4=85%, 5=90%): floor(percent * 255 / 100)
 * keeps the knob at or below the cap. Shared by the codec write and the
 * knob clamp in den_playback_audio_service_volume. */
static const uint8_t pb_volume_ceiling[DEN_PREFS_VOLUME_LIMIT_LEVELS] =
    { 255u, 204u, 153u, 178u, 216u, 229u };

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

void den_playback_audio_sync_equaliser(den_playback_bridge *b, uint8_t force)
{
    den_ui_router *router;
    den_ui_rg_mode mode;
    const int8_t *levels;
    uint8_t preset;
    uint8_t custom;
    uint8_t rg_enabled = 0u;
    int32_t q29 = DEN_AUDIO_RG_UNITY_Q29;
    int changed;
    den_audio_eq next;

    if (b->eq_ready == 0u || b->app == NULL)
        return;

    router = &b->app->ui_router;
    preset = den_ui_router_eq_preset(router);
    if (preset >= 7u)
        preset = 0u;
    custom = den_ui_router_is_eq_custom(router);
    levels = (custom != 0u ||
              (b->eq_custom_seen == 0u && b->eq_preset_seen == preset))
        ? router->equalizer.levels_db : pb_preset_curves[preset];
    mode = den_ui_router_replaygain(router);
    if (mode == DEN_UI_RG_TRACK || mode == DEN_UI_RG_ALBUM)
    {
        if (b->track_rg.has_album && (mode == DEN_UI_RG_ALBUM || !b->track_rg.has_track))
        {
            q29 = b->track_rg.album_q29;
            rg_enabled = 1u;
        }
        else if (b->track_rg.has_track)
        {
            q29 = b->track_rg.track_q29;
            rg_enabled = 1u;
        }
    }

    changed = force || !b->have_levels || b->eq_preset_seen != preset ||
        b->eq_custom_seen != custom || b->rg_mode_seen != (uint8_t)mode ||
        b->eq.replaygain_on != rg_enabled || b->eq.replaygain_q29 != q29;
    for (uint32_t i = 0u; i < DEN_AUDIO_EQ_BANDS; ++i)
        if (b->eq_levels[i] != levels[i])
            changed = 1;
    if (!changed)
        return;

    /* Stage the complete curve and gain, so either both fit the headroom
     * budget or the previously committed settings stay in effect. */
    next = b->eq;
    if ((next.replaygain_on && !den_audio_eq_set_replaygain(&next, 0, 0u))
        || !den_audio_eq_set_curve(&next, levels)
        || (rg_enabled && !den_audio_eq_set_replaygain(&next, q29, 1u))
        || !den_audio_eq_set_enabled(&next, (uint8_t)(next.bands_active || rg_enabled)))
        return;

    b->eq = next;
    b->eq_preset_seen = preset;
    b->eq_custom_seen = custom;
    b->rg_mode_seen = (uint8_t)mode;
    b->have_levels = 1u;
    for (uint32_t i = 0u; i < DEN_AUDIO_EQ_BANDS; ++i)
    {
        b->eq_levels[i] = levels[i];
        if (custom == 0u)
            router->equalizer.levels_db[i] = levels[i];
    }
}

/* --- §11.2's last jump: the codec and the I2S ---------------------------- */

static uint8_t pb_codec_ready(const den_playback_bridge *b)
{
    return ((b->codec != NULL) && (b->codec->initialised != 0u)) ? 1u : 0u;
}

uint8_t den_playback_audio_i2s_ready(const den_playback_bridge *b)
{
    return ((b->i2s != NULL) && (b->i2s->initialised != 0u)) ? 1u : 0u;
}

/* §11.5's three playable rates: 44.1 and 48 kHz native, and 32 kHz via the
 * codec's 48 kHz setting with an 8 MHz MCLK. Every other rate is refused. */

uint8_t den_playback_audio_rate_supported(uint32_t rate)
{
    return ((rate == DEN_AUDIO_EQ_RATE_44100)
            || (rate == DEN_AUDIO_EQ_RATE_48000)
            || (rate == DEN_AUDIO_EQ_RATE_32000))
               ? 1u
               : 0u;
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
    limit = den_ui_router_volume_limit_level(&b->app->ui_router);
    if (limit >= DEN_PREFS_VOLUME_LIMIT_LEVELS)
        limit = 0u;
    if ((force == 0u) && (vol == b->last_vol_255)
        && (limit == b->last_vol_limit))
    {
        return;
    }
    b->last_vol_255 = vol;
    b->last_vol_limit = limit;
    if (pb_codec_ready(b) != 0u)
    {
        uint8_t capped = vol < pb_volume_ceiling[limit] ? vol : pb_volume_ceiling[limit];
        (void)den_codec_set_volume(b->codec, capped, 0u);
    }
}

/* Start the output for a track, and again after a pause. The order is
 * den_codec.h's: mute, stop the transmitter, change the rate while it is
 * stopped, start, set the volume, unmute (§11.10: the master mute is the
 * pause). A NULL or uninitialised half is skipped, so a suite with no codec
 * still drives the ring. */

void den_playback_audio_begin(den_playback_bridge *b)
{
    uint32_t rate;

    if (b->fade_out != 0u)
    {
        b->audio_start_pending = 1u;
        return;
    }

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
    if (den_playback_audio_rate_supported(rate) == 0u)
        rate = DEN_AUDIO_EQ_RATE_44100;

    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_mute(b->codec, 1u);
    if (den_playback_audio_i2s_ready(b) != 0u)
        (void)den_i2s_stop(b->i2s);
    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_rate(b->codec, rate);
    if (den_playback_audio_i2s_ready(b) != 0u)
        (void)den_i2s_set_rate(b->i2s, rate);
    if (den_playback_audio_i2s_ready(b) != 0u)
        (void)den_i2s_start(b->i2s);
    pb_audio_volume(b, 1u);
    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_mute(b->codec, 0u);

    b->audio_unmuted =
        ((pb_codec_ready(b) != 0u) || (den_playback_audio_i2s_ready(b) != 0u)) ? 1u : 0u;
    b->fade_in_gain = 0u;
    b->last_sample_valid = 0u;
}

void den_playback_audio_cut(den_playback_bridge *b)
{
    /* An interrupted half remains at the front of the batch for resume. */
    b->i2s_inflight = 0u;
    b->fade_out = 0u;
    b->fade_in_gain = PB_FADE_ONE;
    b->fade_resume_pending = 0u;
    b->audio_start_pending = 0u;
    b->last_sample_valid = 0u;
    if (pb_codec_ready(b) != 0u)
        (void)den_codec_set_mute(b->codec, 1u);
    if (den_playback_audio_i2s_ready(b) != 0u)
        (void)den_i2s_stop(b->i2s);
    b->audio_unmuted = 0u;
}

static uint32_t pb_fade_step(uint32_t rate)
{
    /* 1,024 increments at 32 kHz, 1,561 at 44.1 or 48 kHz. */
    return rate == DEN_AUDIO_EQ_RATE_32000 ? 32u : 21u;
}

void den_playback_audio_silence(den_playback_bridge *b)
{
    b->audio_start_pending = 0u;
    b->fade_resume_pending = 0u;
    if (b->fade_out != 0u)
        return;
    if (!b->audio_unmuted || !b->last_sample_valid ||
        !den_playback_audio_i2s_ready(b) || !b->i2s->running)
    {
        den_playback_audio_cut(b);
        return;
    }
    b->fade_out = 1u;
    b->fade_out_step = pb_fade_step(b->i2s->sample_rate_hz);
    b->fade_out_sent = 0u;
    /* Allow the largest existing DMA half and the ramp to finish at 32 kHz. */
    b->fade_deadline = den_time_add_us(den_time_now(), 250000u);
}

uint8_t den_playback_audio_dma_busy(const den_playback_bridge *b)
{
    /* Match den_i2s.c's PL080 channel 2 ACTIVE check. The HAL owns all
     * writes and recycles the completed half on the next submission. */
    const uint32_t dmac_active = 1u << 17u;

    if (b->i2s_active_fn != NULL)
        return b->i2s_active_fn(b->i2s);
    return (uint8_t)(b->i2s->active != UINT8_MAX &&
                     (den_hw_read32(DEN_DMAC0_CH2_CONFIG) & dmac_active) != 0u);
}

static uint32_t pb_write(den_playback_bridge *b, const int16_t *pcm, uint32_t pairs)
{
    uint32_t accepted = b->i2s_write_fn != NULL
        ? b->i2s_write_fn(b->i2s, pcm, pairs) : den_i2s_write(b->i2s, pcm, pairs);
    return accepted <= pairs ? accepted : pairs;
}

static int16_t pb_scale(int16_t sample, uint32_t gain)
{
    return (int16_t)(((int32_t)sample * (int32_t)gain) >> 15);
}

uint32_t den_playback_audio_write(den_playback_bridge *b,
                                  const int16_t *pcm, uint32_t pairs)
{
    uint32_t gain = b->fade_in_gain;
    uint32_t step = pb_fade_step(b->i2s->sample_rate_hz);
    uint32_t accepted;

    if (gain < PB_FADE_ONE)
    {
        /* Keep the raw batch intact so a partial DMA write can be retried
         * using precisely the envelope phase at its unaccepted suffix. */
        if (pairs > DEN_PLAYBACK_FADE_FRAMES)
            pairs = DEN_PLAYBACK_FADE_FRAMES;
        for (uint32_t i = 0u; i < pairs; ++i)
        {
            uint32_t at = gain + i * step;
            if (at > PB_FADE_ONE)
                at = PB_FADE_ONE;
            b->fade_pcm[i * 2u] = pb_scale(pcm[i * 2u], at);
            b->fade_pcm[i * 2u + 1u] = pb_scale(pcm[i * 2u + 1u], at);
        }
        pcm = b->fade_pcm;
    }
    accepted = pb_write(b, pcm, pairs);
    if (accepted != 0u)
    {
        uint32_t next = gain + accepted * step;
        b->fade_in_gain = next < PB_FADE_ONE ? next : PB_FADE_ONE;
        b->last_sample[0] = pcm[(accepted - 1u) * 2u];
        b->last_sample[1] = pcm[(accepted - 1u) * 2u + 1u];
        b->last_sample_valid = 1u;
    }
    return accepted;
}

uint8_t den_playback_audio_service_transition(den_playback_bridge *b)
{
    uint32_t pairs = 0u;
    uint8_t start;

    if (!b->fade_out)
        return 0u;

    den_playback_stream_retire_dma(b);
    if (!den_time_reached(den_time_now(), b->fade_deadline))
    {
        uint32_t step = b->fade_out_step;

        if (den_playback_audio_dma_busy(b))
            return 1u;
        if (b->fade_out_sent == 0u || (b->fade_out_sent - 1u) * step < PB_FADE_ONE)
        {
            /* The normal DMA prefix has drained. Ramp its last stereo value
             * to zero without consuming PCM or advancing the track clock. */
            for (uint32_t i = b->fade_out_sent; i < DEN_PLAYBACK_FADE_FRAMES; ++i)
            {
                uint32_t drop = i * step;
                uint32_t gain = drop < PB_FADE_ONE ? PB_FADE_ONE - drop : 0u;
                b->fade_pcm[pairs * 2u] = pb_scale(b->last_sample[0], gain);
                b->fade_pcm[pairs * 2u + 1u] = pb_scale(b->last_sample[1], gain);
                ++pairs;
                if (gain == 0u)
                    break;
            }
            b->fade_out_sent += pb_write(b, b->fade_pcm, pairs);
            /* The zero frame can retire immediately on a synchronous output. */
            if (b->fade_out_sent == 0u || (b->fade_out_sent - 1u) * step < PB_FADE_ONE ||
                den_playback_audio_dma_busy(b))
                return 1u;
        }
    }
    start = b->audio_start_pending;
    if (b->fade_resume_pending)
        den_playback_audio_resume_save(b);
    den_playback_audio_cut(b);
    if (start)
        den_playback_audio_begin(b);
    return 0u;
}

void den_playback_audio_set_speed(den_playback_bridge *b, uint8_t level)
{
    b->speed_level = level;
    den_audio_speed_init(&b->speed, level);
}

uint32_t den_playback_audio_media_frames(den_playback_bridge *b,
                                         uint32_t frames, uint8_t level)
{
    uint32_t source;

    if (level == 0u)
        return frames;
    source = b->speed_frame_fraction + frames * den_audio_speed_step(level);
    b->speed_frame_fraction = source & (DEN_AUDIO_SPEED_UNITY - 1u);
    return source >> 16;
}

/* Stamp the moment playback stopped being `running`. The first stamp
 * wins until a start clears it: a stop inside a track change is followed
 * at once by den_playback_audio_begin, which clears the stamp again. */

void den_playback_audio_note_pause(den_playback_bridge *b)
{
    if (b->pause_since_valid == 0u)
    {
        b->pause_since_ms = den_playback_now_ms();
        b->pause_since_valid = 1u;
    }
}

/* Lazy codec power-off: with a PMU bound, 5 s after the transition away
 * from playing the codec (LDO4, MCLK, output stage) is powered down.
 * Unsigned subtraction is wrap-safe across the millisecond clock. */

void den_playback_audio_power_service(den_playback_bridge *b)
{
    if ((b->codec == NULL) || (b->pmu == NULL)
        || (b->codec_powered_down != 0u) || (b->running != 0u) || b->fade_out)
        return;
    if (b->pause_since_valid == 0u)
    {
        den_playback_audio_note_pause(b);
        return;
    }
    if ((uint32_t)(den_playback_now_ms() - b->pause_since_ms) >= 5000u)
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

void den_playback_audio_resume_save(den_playback_bridge *b)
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

void den_playback_audio_resume_restore(den_playback_bridge *b)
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

void den_playback_audio_volume_flush(den_playback_bridge *b)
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

void den_playback_audio_service_volume(den_playback_bridge *b)
{
    uint8_t vol;
    uint8_t limit;
    uint8_t visible;

    if (b->app == NULL)
        return;
    vol = b->app->ui_router.now_playing.volume_255;
    limit = den_ui_router_volume_limit_level(&b->app->ui_router);
    if (limit >= DEN_PREFS_VOLUME_LIMIT_LEVELS)
        limit = 0u;
    visible = b->app->ui_router.now_playing.volume_visible;

    /* Mirror active volume ceiling and playback speed into Now Playing so
     * the wheel clamp, volume-bar tick, speed badge, and vinyl pitch slider
     * stay truthful whenever Settings or a companion import changes them. */
    {
        uint8_t ceiling = (limit == 0u) ? 0u : pb_volume_ceiling[limit];
        uint8_t speed = den_ui_router_playback_speed(&b->app->ui_router);
        if ((b->app->ui_router.now_playing.volume_ceiling != ceiling)
            || (b->app->ui_router.now_playing.playback_speed != speed))
        {
            b->app->ui_router.now_playing.volume_ceiling = ceiling;
            b->app->ui_router.now_playing.playback_speed = speed;
            ++b->app->ui_router.now_playing.revision;
            if (b->app->ui_router.active == DEN_UI_SCREEN_NOW_PLAYING)
                b->app->draw_pending = 1u;
        }
    }

    /* The ceiling pulls the knob down with it: the knob and the bar must
     * never claim a volume above the cap the codec actually plays at
     * (100% on the knob while capped at 60%). The clamped knob is a real
     * change, so it takes the same debounced persist as a wheel turn. */
    if (vol > pb_volume_ceiling[limit])
    {
        vol = pb_volume_ceiling[limit];
        b->app->ui_router.now_playing.volume_255 = vol;
        b->volume_dirty = 1u;
        b->volume_dirty_since_us = den_time_now();
    }

    /* A quiet second after the last detent writes the knob once, not
     * once per click (each append is a state-log write on the audio
     * path). Pause, stop and track change flush sooner, below. */
    if ((b->volume_dirty != 0u)
        && (den_time_since(b->volume_dirty_since_us) >= 1000000u))
    {
        den_playback_audio_volume_flush(b);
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
        den_playback_track_stop_stream(bridge, 1u);
    }
    den_playback_audio_cut(bridge);
    bridge->codec = codec;
    bridge->i2s = i2s;
    bridge->codec_powered_down = 0u;
    bridge->pause_since_valid = 0u;
    bridge->i2s_out_pos = 0u;
    bridge->i2s_draining = 0u;
    bridge->last_vol_255 = 0u;
    bridge->last_vol_limit = 0u;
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
    den_playback_audio_cut(bridge);
    den_playback_audio_note_pause(bridge);
    if (pb_codec_ready(bridge) != 0u
        && den_codec_power_off(bridge->codec) == DEN_OK)
        bridge->codec_powered_down = 1u;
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
    if (den_playback_prefetch_all_eof(bridge) != 0u)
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
    if (den_playback_bridge_is_playing(bridge) == 0u || bridge->fade_out)
        return;
    /* Already-decoded PCM only: no storage read is started here, which is
     * what makes this safe as a den_disk_yield_fn during HDD spin-up. */
    if (den_playback_audio_i2s_ready(bridge) != 0u)
        den_playback_stream_drain_pcm(bridge);
    else
        den_playback_stream_consume(bridge);
}
