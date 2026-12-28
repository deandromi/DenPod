/* den_playback_stream.h — the decode loop's contract with its siblings. */

#ifndef DEN_PLAYBACK_STREAM_H_INCLUDED
#define DEN_PLAYBACK_STREAM_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

void den_playback_stream_decoder_init(den_playback_bridge *b);

int32_t den_playback_stream_decoder_feed(den_playback_bridge *b, const uint8_t *bytes,
                                         uint32_t len, uint32_t *consumed);

void den_playback_stream_decoder_finish(den_playback_bridge *b);

int32_t den_playback_stream_decoder_pull(den_playback_bridge *b, int16_t *out,
                                         uint32_t max_pairs, uint32_t *pairs);

uint32_t den_playback_stream_decoder_rate(const den_playback_bridge *b);

void den_playback_stream_consume(den_playback_bridge *b);

void den_playback_stream_retire_dma(den_playback_bridge *b);

void den_playback_stream_drain_pcm(den_playback_bridge *b);

void den_playback_stream_step(den_playback_bridge *b);

#endif /* DEN_PLAYBACK_STREAM_H_INCLUDED */
