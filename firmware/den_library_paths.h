/* Chunked index-path comparisons shared by spoken discovery and M3U lookup. */
#ifndef DEN_LIBRARY_PATHS_H_INCLUDED
#define DEN_LIBRARY_PATHS_H_INCLUDED

#include "den_library_bridge.h"

/* Comparison functions return 0 with a real comparison in *out_cmp, 1 when the
 * indexed path is too long for the bridge's 512-byte path contract, or -1 on
 * an index/read refusal. The caller decides whether an over-long path ends a
 * search or sends it through the documented linear fallback. */
int den_library_paths_compare(den_library_bridge *b, den_model_track track,
                              const char *wanted, int *out_cmp);
int den_library_paths_prefix(den_library_bridge *b, den_model_track track,
                             const char *prefix, int *out_cmp);
/* Copy at most capacity - 1 leading bytes and NUL-terminate them. This is a
 * snapshot for classification, not a truncated path for filesystem use; the
 * same 0/1/-1 path-length and read result convention applies. */
int den_library_paths_snapshot(den_library_bridge *b, den_model_track track,
                               char *out, uint32_t capacity);

#endif /* DEN_LIBRARY_PATHS_H_INCLUDED */
