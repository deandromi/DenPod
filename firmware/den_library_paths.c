#include "den_library_paths.h"

#include <stddef.h>

#define DEN_LIBRARY_PATH_CAPACITY 512u
#define DEN_LIBRARY_PATH_CHUNK 64u

/* A cursor owns only one small chunk. The full path is measured through the
 * index's existing bounded scanner, so an over-long path keeps the same
 * refusal as den_model_library_path without requiring a 512-byte stack array
 * in every binary-search iteration. */
struct den_library_path_cursor
{
    den_library_bridge *b;
    uint64_t base;
    uint32_t length;
    uint32_t position;
    uint32_t chunk_position;
    uint32_t chunk_length;
    uint8_t bytes[DEN_LIBRARY_PATH_CHUNK];
};

static int path_open(den_library_bridge *b, den_model_track track,
                     struct den_library_path_cursor *cursor)
{
    struct den_index_record record;
    uint32_t number = 0u;
    size_t length = 0u;
    int rc;

    if (b == NULL || cursor == NULL)
        return -1;
    rc = den_model_library_number(&b->library, track, &number);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return -1;
    if (den_index_record(&b->index, &b->cache, number, &record) != DEN_INDEX_OK)
        return -1;
    rc = den_index_text_length(&b->index, &b->cache, record.path_offset,
                               (size_t)-1, &length);
    if (rc != DEN_INDEX_OK)
        return -1;
    if (length >= (size_t)DEN_LIBRARY_PATH_CAPACITY)
        return 1;

    cursor->b = b;
    cursor->base = b->index.header.text_offset + (uint64_t)record.path_offset;
    if (((cursor->base + (uint64_t)length) >> DEN_INDEX_PAGE_SHIFT)
        - (cursor->base >> DEN_INDEX_PAGE_SHIFT) >= b->cache.slots)
        return 1;
    cursor->length = (uint32_t)length;
    cursor->position = 0u;
    cursor->chunk_position = 0u;
    cursor->chunk_length = 0u;
    return 0;
}

/* Return 1 with the next byte, 0 at the measured end, or -1 on a read error. */
static int path_next(struct den_library_path_cursor *cursor, char *out)
{
    if (cursor->position >= cursor->length)
        return 0;
    if (cursor->chunk_position >= cursor->chunk_length)
    {
        uint32_t remaining = cursor->length - cursor->position;
        uint32_t count = remaining < DEN_LIBRARY_PATH_CHUNK
                             ? remaining : DEN_LIBRARY_PATH_CHUNK;

        if (den_index_cache_read(&cursor->b->cache, &cursor->b->index,
                                 cursor->base + (uint64_t)cursor->position,
                                 cursor->bytes, (size_t)count) != DEN_INDEX_OK)
            return -1;
        cursor->chunk_position = 0u;
        cursor->chunk_length = count;
    }
    *out = (char)cursor->bytes[cursor->chunk_position++];
    cursor->position++;
    return 1;
}

static unsigned char path_fold(char c, uint8_t slashes)
{
    char normalized = (slashes != 0u && c == '\\') ? '/' : c;

    return (unsigned char)den_library_text_lower(normalized);
}

/* Full M3U comparison: one optional leading slash is ignored on each side,
 * backslashes are slashes, and ASCII case is folded. */
int den_library_paths_compare(den_library_bridge *b, den_model_track track,
                              const char *wanted, int *out_cmp)
{
    struct den_library_path_cursor cursor;
    const char *right = wanted;
    uint8_t first = 1u;
    int rc;

    if (wanted == NULL || out_cmp == NULL)
        return -1;
    rc = path_open(b, track, &cursor);
    if (rc != 0)
        return rc;
    if (*right == '/')
        ++right;

    for (;;)
    {
        char left = '\0';
        unsigned char a;
        unsigned char bbyte;

        rc = path_next(&cursor, &left);
        if (rc < 0)
            return -1;
        if (rc == 0)
        {
            bbyte = path_fold(*right, 1u);
            *out_cmp = (bbyte == 0u) ? 0 : -1;
            return 0;
        }
        if (first != 0u)
        {
            first = 0u;
            if (left == '/')
                continue;
        }
        a = path_fold(left, 1u);
        bbyte = path_fold(*right, 1u);
        if (a != bbyte)
        {
            *out_cmp = (a < bbyte) ? -1 : 1;
            return 0;
        }
        ++right;
    }
}

/* Raw prefix comparison for ORDER_PATH: unlike M3U comparison, this keeps the
 * leading slash and does not treat backslashes as slashes. */
int den_library_paths_prefix(den_library_bridge *b, den_model_track track,
                             const char *prefix, int *out_cmp)
{
    struct den_library_path_cursor cursor;
    int rc;

    if (prefix == NULL || out_cmp == NULL)
        return -1;
    rc = path_open(b, track, &cursor);
    if (rc != 0)
        return rc;

    while (*prefix != '\0')
    {
        char left = '\0';
        unsigned char a;
        unsigned char bbyte = (unsigned char)*prefix;

        rc = path_next(&cursor, &left);
        if (rc < 0)
            return -1;
        if (rc == 0)
            left = '\0';
        a = path_fold(left, 0u);
        if (a != bbyte)
        {
            *out_cmp = (a < bbyte) ? -1 : 1;
            return 0;
        }
        ++prefix;
    }
    *out_cmp = 0;
    return 0;
}

int den_library_paths_snapshot(den_library_bridge *b, den_model_track track,
                               char *out, uint32_t capacity)
{
    struct den_library_path_cursor cursor;
    uint32_t at = 0u;
    int rc;

    if (out == NULL || capacity == 0u)
        return -1;
    rc = path_open(b, track, &cursor);
    if (rc != 0)
        return rc;
    while (at + 1u < capacity)
    {
        char c = '\0';

        rc = path_next(&cursor, &c);
        if (rc < 0)
            return -1;
        if (rc == 0)
            break;
        out[at++] = c;
    }
    out[at] = '\0';
    return 0;
}
