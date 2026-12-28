/* M3U parsing, disk streaming, and playlist detail windows. */
#ifndef DEN_LIBRARY_PLAYLISTS_H_INCLUDED
#define DEN_LIBRARY_PLAYLISTS_H_INCLUDED

#include "den_library_bridge.h"

void den_library_playlists_open_dir(den_library_bridge *b);
void den_library_playlists_fill_window(den_library_bridge *b, uint32_t base);
void den_library_playlists_load(den_library_bridge *b, uint32_t index);
uint32_t den_library_playlists_copy_range(den_library_bridge *b,
                                          uint32_t slot, uint32_t start,
                                          den_model_track *out,
                                          uint32_t max_count, uint64_t *next);

#endif /* DEN_LIBRARY_PLAYLISTS_H_INCLUDED */
