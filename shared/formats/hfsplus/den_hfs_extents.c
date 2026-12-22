/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_hfs_extents.h"


static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/*
 * The overflow key: fork type, a pad byte, the file id, and the logical block
 * the record continues from. Ten bytes, compared as written.
 */
static void build_key(uint8_t *key, uint8_t fork_type, uint32_t file_id,
                      uint32_t start_block)
{
    key[0] = fork_type;
    key[1] = 0;
    key[2] = (uint8_t)(file_id >> 24);
    key[3] = (uint8_t)(file_id >> 16);
    key[4] = (uint8_t)(file_id >> 8);
    key[5] = (uint8_t)file_id;
    key[6] = (uint8_t)(start_block >> 24);
    key[7] = (uint8_t)(start_block >> 16);
    key[8] = (uint8_t)(start_block >> 8);
    key[9] = (uint8_t)start_block;
}

static int compare_extents_key(void *context, const uint8_t *search,
                               size_t search_length, const uint8_t *stored,
                               size_t stored_length)
{
    (void)context;
    size_t shorter = search_length < stored_length ? search_length
                                                   : stored_length;
    int order = 0;
    for (size_t i = 0; i < shorter; ++i) {
        if (search[i] != stored[i]) {
            order = search[i] < stored[i] ? -1 : 1;
            break;
        }
    }
    if (order != 0)
        return order;
    if (search_length == stored_length)
        return 0;
    return search_length < stored_length ? -1 : 1;
}

/* The overflow key is exactly ten bytes: fork type, pad, file id, block. */
static int validate_extents_key(const uint8_t *key, size_t key_length)
{
    (void)key;
    return key_length == 10u ? DEN_HFS_OK : DEN_HFS_ERR_FORMAT;
}

int den_hfs_extents_open(struct den_hfs_extents *extents,
                         const struct den_hfs_volume *volume, void *scratch,
                         size_t scratch_size)
{
    if (extents == NULL || volume == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    *extents = (struct den_hfs_extents){ 0 };
    extents->volume = volume;
    return den_hfs_btree_open(&extents->tree, volume, &volume->extents,
                              scratch, scratch_size);
}

/*
 * One pass over a fork's extents, in logical order: the eight that the record
 * carries, then each overflow record in turn. The cursor exists so that a read
 * spanning many blocks does not restart the walk per block.
 *
 * `overflow` holds the batch the walk is consuming; when a new batch is
 * fetched it still holds the batch before it, which is what the cross-batch
 * alias check reads. `fetches` counts the overflow records this walk has
 * fetched, against DEN_HFS_EXTENTS_FETCH_CAP.
 */
struct extent_cursor {
    const struct den_hfs_fork *fork;
    unsigned int inline_index;
    uint32_t overflow_start;   /* logical block the next record continues from */
    unsigned int overflow_index;
    struct den_hfs_extent overflow[DEN_HFS_EXTENT_COUNT];
    unsigned int overflow_count;
    uint32_t overflow_file_id;
    uint8_t overflow_fork_type;
    uint8_t overflow_loaded;
    uint32_t fetches;
};

/* Do two extents name the same physical blocks? */
static int extents_alias(const struct den_hfs_extent *a,
                         const struct den_hfs_extent *b)
{
    return a->start < (uint64_t)b->start + b->count &&
           b->start < (uint64_t)a->start + a->count;
}

static int cursor_fetch_overflow(struct den_hfs_extents *extents,
                                 struct extent_cursor *cursor)
{
    uint8_t key[10];
    struct den_hfs_btree_record record;
    struct den_hfs_extent batch[DEN_HFS_EXTENT_COUNT];
    unsigned int count = 0;

    /* The per-call work cap: a chain that needs more fetches than this in
     * one read is not a file the companion writes (§9.11), and walking it
     * would hold the one thread without bound. */
    if (cursor->fetches >= DEN_HFS_EXTENTS_FETCH_CAP)
        return DEN_HFS_ERR_FORMAT;
    ++cursor->fetches;

    build_key(key, cursor->overflow_fork_type, cursor->overflow_file_id,
              cursor->overflow_start);
    int rc = den_hfs_btree_find(&extents->tree, key, sizeof(key),
                                validate_extents_key, compare_extents_key, NULL,
                                &record);
    /*
     * The walk fetches only a record the fork claims to continue in: the
     * inline extents are exhausted and overflow_start is still below
     * fork->blocks, so the continuation must exist. Its absence — no record
     * at all, or only the next one up (rc == 0), which is a different link of
     * the chain — is the catalog and the extents tree disagreeing. That is a
     * malformed image (DEN_HFS_ERR_FORMAT), not an answer
     * (DEN_HFS_ERR_NOT_FOUND). A cable stays IO and a node that will not
     * parse stays FORMAT, as before.
     */
    if (rc == DEN_HFS_ERR_NOT_FOUND)
        return DEN_HFS_ERR_FORMAT;
    if (rc < 0)
        return rc;
    if (rc == 0)
        return DEN_HFS_ERR_FORMAT;
    if (record.key_length != sizeof(key) ||
        record.data_length < DEN_HFS_EXTENT_COUNT * 8u)
        return DEN_HFS_ERR_FORMAT;

    /*
     * Parse into a local batch so the previous batch — still in
     * cursor->overflow — survives the checks. A new extent may not alias the
     * fork's inline extents, an earlier extent in its own batch, or any
     * extent of the batch before it. The window is bounded to the adjacent
     * batch on purpose: a complete history is unbounded memory (§12.10), and
     * two batches apart is outside the window.
     */
    for (unsigned int i = 0; i < DEN_HFS_EXTENT_COUNT; ++i) {
        const uint8_t *at = record.data + i * 8u;
        batch[i].start = be32(at);
        batch[i].count = be32(at + 4);
        if (batch[i].count == 0)
            break;
        if (batch[i].start == 0 ||
            batch[i].start >= extents->volume->blocks ||
            batch[i].count > extents->volume->blocks - batch[i].start)
            return DEN_HFS_ERR_FORMAT;
        for (unsigned int j = 0; j < i; ++j) {
            if (extents_alias(&batch[i], &batch[j]))
                return DEN_HFS_ERR_FORMAT;
        }
        for (unsigned int j = 0; j < DEN_HFS_EXTENT_COUNT; ++j) {
            const struct den_hfs_extent *old = &cursor->fork->extents[j];
            if (old->count == 0)
                continue;
            if (extents_alias(&batch[i], old))
                return DEN_HFS_ERR_FORMAT;
        }
        for (unsigned int j = 0; j < cursor->overflow_count; ++j) {
            if (extents_alias(&batch[i], &cursor->overflow[j]))
                return DEN_HFS_ERR_FORMAT;
        }
        count = i + 1u;
    }
    if (count == 0)
        return DEN_HFS_ERR_FORMAT;

    {
        uint64_t next_start = cursor->overflow_start;
        for (unsigned int i = 0; i < count; ++i)
            next_start += batch[i].count;
        if (next_start > cursor->fork->blocks)
            return DEN_HFS_ERR_FORMAT;
        cursor->overflow_start = (uint32_t)next_start;
    }
    for (unsigned int i = 0; i < count; ++i)
        cursor->overflow[i] = batch[i];
    cursor->overflow_count = count;
    cursor->overflow_index = 0;
    cursor->overflow_loaded = 1;
    return DEN_HFS_OK;
}

/* Next extent with at least one block, or 0 at the end of the fork. */
static int cursor_next(struct den_hfs_extents *extents,
                       struct extent_cursor *cursor,
                       struct den_hfs_extent *out)
{
    for (;;) {
        if (cursor->inline_index < DEN_HFS_EXTENT_COUNT) {
            const struct den_hfs_extent *extent =
                &cursor->fork->extents[cursor->inline_index];
            ++cursor->inline_index;
            if (extent->count == 0)
                continue;
            *out = *extent;
            return 1;
        }

        if (cursor->overflow_loaded == 0) {
            int rc = cursor_fetch_overflow(extents, cursor);
            if (rc != DEN_HFS_OK)
                return rc;
        }
        if (cursor->overflow_index < cursor->overflow_count) {
            *out = cursor->overflow[cursor->overflow_index];
            ++cursor->overflow_index;
            return 1;
        }
        cursor->overflow_loaded = 0;
        if (cursor->overflow_start >= cursor->fork->blocks)
            return 0;
    }
}

int den_hfs_extents_read(struct den_hfs_extents *extents, uint32_t file_id,
                         uint8_t fork_type, const struct den_hfs_fork *fork,
                         uint64_t offset, void *buffer, size_t length)
{
    if (extents == NULL || fork == NULL ||
        (buffer == NULL && length != 0))
        return DEN_HFS_ERR_ARGUMENT;
    if (offset > fork->size || (uint64_t)length > fork->size - offset)
        return DEN_HFS_ERR_FORMAT;

    /* The inline-only case is the whole answer for almost every file, and it
     * must not pay for a cursor. */
    if (den_hfs_fork_inline_blocks(fork) == fork->blocks)
        return den_hfs_fork_read(extents->volume, fork, offset, buffer, length);

    const uint32_t block_size = extents->volume->block_size;
    uint64_t skip = offset;
    uint8_t *out = buffer;
    struct extent_cursor cursor;
    cursor = (struct extent_cursor){ 0 };
    cursor.fork = fork;
    cursor.overflow_file_id = file_id;
    cursor.overflow_fork_type = fork_type;
    /* The first overflow record continues where the eight inline extents end. */
    cursor.overflow_start = (uint32_t)den_hfs_fork_inline_blocks(fork);

    struct den_hfs_extent extent;
    int have = cursor_next(extents, &cursor, &extent);
    while (have > 0 && length != 0) {
        uint64_t extent_bytes = (uint64_t)extent.count * block_size;
        if (skip >= extent_bytes) {
            skip -= extent_bytes;
            have = cursor_next(extents, &cursor, &extent);
            continue;
        }

        size_t chunk = length;
        if (extent_bytes - skip < (uint64_t)chunk)
            chunk = (size_t)(extent_bytes - skip);
        int rc = den_hfs_volume_read(
            extents->volume, (uint64_t)extent.start * block_size + skip, out,
            chunk);
        if (rc != DEN_HFS_OK)
            return rc;
        out += chunk;
        length -= chunk;
        skip = 0;
        if (length != 0)
            have = cursor_next(extents, &cursor, &extent);
    }

    if (have < 0)
        return have;
    return length == 0 ? DEN_HFS_OK : DEN_HFS_ERR_FORMAT;
}
