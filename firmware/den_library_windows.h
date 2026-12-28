/* Album/artist collection and detail window construction. */
#ifndef DEN_LIBRARY_WINDOWS_H_INCLUDED
#define DEN_LIBRARY_WINDOWS_H_INCLUDED

#include "den_library_bridge.h"

void den_library_windows_build(den_library_bridge *b);
void den_library_windows_fill_album_window(den_library_bridge *b,
                                           uint32_t base);
void den_library_windows_fill_artist_window(den_library_bridge *b,
                                            uint32_t base);
void den_library_windows_fill_album_tracks_window(den_library_bridge *b,
                                                  uint32_t base);
void den_library_windows_load_album(den_library_bridge *b, uint32_t index);
void den_library_windows_fill_artist_albums_window(den_library_bridge *b,
                                                   uint32_t base);
void den_library_windows_load_artist(den_library_bridge *b, uint32_t index);
int den_library_windows_fill_one_cover(den_library_bridge *b,
                                       const den_rgb565 **slot,
                                       uint64_t content_hash);
uint8_t den_library_windows_artist_row_global(den_library_bridge *b,
                                              uint32_t row,
                                              uint32_t *out_global);

#endif /* DEN_LIBRARY_WINDOWS_H_INCLUDED */
