/* den_playback_audio.h — the output path's contract with its siblings. */

#ifndef DEN_PLAYBACK_AUDIO_H_INCLUDED
#define DEN_PLAYBACK_AUDIO_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

void den_playback_audio_sync_equaliser(den_playback_bridge *b, uint8_t force);

uint8_t den_playback_audio_i2s_ready(const den_playback_bridge *b);

uint8_t den_playback_audio_rate_supported(uint32_t rate);

void den_playback_audio_begin(den_playback_bridge *b);

void den_playback_audio_silence(den_playback_bridge *b);
void den_playback_audio_cut(den_playback_bridge *b);
uint8_t den_playback_audio_dma_busy(const den_playback_bridge *b);
uint8_t den_playback_audio_service_transition(den_playback_bridge *b);
uint32_t den_playback_audio_write(den_playback_bridge *b,
                                  const int16_t *pcm, uint32_t pairs);

void den_playback_audio_set_speed(den_playback_bridge *b, uint8_t level);
uint32_t den_playback_audio_media_frames(den_playback_bridge *b,
                                         uint32_t frames, uint8_t level);

void den_playback_audio_note_pause(den_playback_bridge *b);

void den_playback_audio_power_service(den_playback_bridge *b);

void den_playback_audio_resume_save(den_playback_bridge *b);

void den_playback_audio_resume_restore(den_playback_bridge *b);

void den_playback_audio_volume_flush(den_playback_bridge *b);

void den_playback_audio_service_volume(den_playback_bridge *b);

/* Public entry points defined in den_playback_audio.c;
 * the whole program sees them through den_playback_bridge.h. */

void den_playback_bridge_bind_audio(den_playback_bridge *bridge,
                                    den_codec *codec, den_i2s *i2s);

void den_playback_bridge_charge_hold(den_playback_bridge *bridge);

void den_playback_bridge_bind_pmu(den_playback_bridge *bridge, den_pmu *pmu);

uint8_t den_playback_bridge_is_playing(const den_playback_bridge *bridge);

uint8_t den_playback_bridge_disk_can_sleep(const den_playback_bridge *bridge);

uint8_t den_playback_bridge_needs_cpu_boost(const den_playback_bridge *bridge);

void den_playback_bridge_service_dma_only(void *context);

#endif /* DEN_PLAYBACK_AUDIO_H_INCLUDED */
