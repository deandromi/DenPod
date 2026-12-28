/* den_playback_prefetch.h — the prefetch ring and feed window's contract
 * with its siblings. */

#ifndef DEN_PLAYBACK_PREFETCH_H_INCLUDED
#define DEN_PLAYBACK_PREFETCH_H_INCLUDED

#include "den_playback_bridge.h"

/* Inside the playback family: what this module gives its siblings. */

int den_playback_prefetch_refill(den_playback_bridge *b);

int den_playback_prefetch_resolve_source(den_playback_bridge *b, den_model_track track,
                                         den_playback_read_fn *out_read,
                                         void **out_ctx, uint64_t *out_len);

void den_playback_prefetch_flush(den_playback_bridge *b);

void den_playback_prefetch_seed_segment(den_playback_bridge *b, uint32_t index,
                                        den_model_track track, uint8_t format,
                                        den_playback_read_fn read, void *context,
                                        uint64_t length, uint64_t base_offset);

void den_playback_prefetch_pop_active(den_playback_bridge *b);

uint8_t den_playback_prefetch_all_eof(const den_playback_bridge *b);

void den_playback_prefetch_step(den_playback_bridge *b);

int den_playback_prefetch_record_failure(den_playback_bridge *b, uint16_t code,
                                         uint32_t detail, uint64_t ctx);

#endif /* DEN_PLAYBACK_PREFETCH_H_INCLUDED */
