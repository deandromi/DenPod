/* LRC sidecar loading and timed-lyric scratch state. */
#ifndef DEN_LIBRARY_LYRICS_H_INCLUDED
#define DEN_LIBRARY_LYRICS_H_INCLUDED

#include "den_library_bridge.h"

/* Public LRC entry points implemented in den_library_lyrics.c. The umbrella
 * header retains the complete public API for existing callers. */
void den_library_bridge_set_lrc_reader(den_library_bridge *bridge,
                                       den_library_lrc_read_fn fn,
                                       void *context);
int den_library_bridge_parse_lrc(den_library_bridge *bridge, const char *data,
                                 size_t length);
int den_library_bridge_load_lrc(den_library_bridge *bridge,
                                den_model_track track);

#endif /* DEN_LIBRARY_LYRICS_H_INCLUDED */
