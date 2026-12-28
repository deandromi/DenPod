/* One Perfect Hour construction and batch content-hash resolution. */
#ifndef DEN_LIBRARY_DURATION_H_INCLUDED
#define DEN_LIBRARY_DURATION_H_INCLUDED

#include "den_library_bridge.h"

/* These public entry points are implemented here; the umbrella header keeps
 * the complete public API in one place for existing callers. */
den_err den_library_bridge_build_duration(den_library_bridge *bridge,
    uint16_t target_minutes, den_model_track *tracks, uint32_t capacity,
    uint32_t *out_total_ms, uint32_t *out_count);
den_err den_library_bridge_resolve_hashes(den_library_bridge *bridge,
                                          const uint64_t *hashes,
                                          uint16_t count,
                                          den_model_track *out_tracks);
den_model_track den_library_bridge_find_by_hash(den_library_bridge *bridge,
                                                uint64_t content_hash);
int den_library_bridge_seek_anchor(den_library_bridge *bridge,
                                   den_model_track track, unsigned int anchor,
                                   uint64_t *out_offset);

#endif /* DEN_LIBRARY_DURATION_H_INCLUDED */
