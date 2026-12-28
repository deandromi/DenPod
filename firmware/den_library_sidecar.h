/* Sidecar readers, cover caches, and offline DNA/Mood Compass parsing. */
#ifndef DEN_LIBRARY_SIDECAR_H_INCLUDED
#define DEN_LIBRARY_SIDECAR_H_INCLUDED

#include "den_library_bridge.h"

const den_rgb565 *den_library_sidecar_cover68(den_library_bridge *b,
                                              uint64_t hash);
int den_library_sidecar_hfs_cover_read(void *context, const char *path,
                                       void *buffer, size_t capacity,
                                       size_t *out_size);

#endif /* DEN_LIBRARY_SIDECAR_H_INCLUDED */
