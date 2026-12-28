/* Podcast/audiobook discovery, grouping, progress, and detail windows. */
#ifndef DEN_LIBRARY_SPOKEN_H_INCLUDED
#define DEN_LIBRARY_SPOKEN_H_INCLUDED

#include "den_library_bridge.h"

uint8_t den_library_spoken_kind(const char *path);
int den_library_spoken_find_unsorted_start(den_library_bridge *b,
                                           uint32_t total,
                                           uint32_t *out_sorted_end);
void den_library_spoken_build(den_library_bridge *b);
void den_library_spoken_progress(den_library_bridge *b, uint8_t kind,
                                 uint32_t index);
void den_library_spoken_scan(den_library_bridge *b, uint8_t kind,
                             uint32_t index, uint64_t *out_duration,
                             uint64_t *out_elapsed);
void den_library_spoken_fill_podcast_window(den_library_bridge *b,
                                            uint32_t base);
void den_library_spoken_load_podcast(den_library_bridge *b, uint32_t index);
void den_library_spoken_fill_audiobook_window(den_library_bridge *b,
                                              uint32_t base);
void den_library_spoken_load_audiobook(den_library_bridge *b, uint32_t index);

#endif /* DEN_LIBRARY_SPOKEN_H_INCLUDED */
