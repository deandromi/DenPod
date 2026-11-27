/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The HFS+ volume: one header, one read callback, and the forks it declares.
 *
 * §9.4 makes this device a reader only, so there is no writer here to share a
 * transaction type with. A volume is opened once, from a callback that reads
 * exact byte ranges at absolute offsets — the seam §12.17 leaves as the only
 * one, and the reason the whole reader runs on a Mac against an image file.
 *
 * Nothing in this header allocates. Every module that needs a buffer is given
 * one by its caller (§12.10), which is also why the B-tree node lives in the
 * caller's scratch and not in here.
 */
#ifndef DEN_HFS_VOLUME_H
#define DEN_HFS_VOLUME_H

#include <stddef.h>
#include <stdint.h>

/*
 * The reader's error vocabulary. `0` is success and every error is negative,
 * the same shape the previous tree used, so carried code keeps its meaning.
 */
enum den_hfs_error {
    DEN_HFS_OK = 0,
    DEN_HFS_ERR_IO = -1,
    DEN_HFS_ERR_NOT_HFS = -2,
    DEN_HFS_ERR_FORMAT = -3,
    DEN_HFS_ERR_UNSUPPORTED = -4,
    DEN_HFS_ERR_DIRTY = -5,
    DEN_HFS_ERR_ARGUMENT = -6,
    DEN_HFS_ERR_BUFFER = -7,
    DEN_HFS_ERR_NOT_FOUND = -8,
    DEN_HFS_ERR_NOT_DIR = -9,
    DEN_HFS_ERR_IS_DIR = -10,
    DEN_HFS_ERR_NAME_INVALID = -11
};

#define DEN_HFS_VOLUME_HEADER_OFFSET 1024u
#define DEN_HFS_VOLUME_HEADER_SIZE 512u
#define DEN_HFS_EXTENT_COUNT 8u
#define DEN_HFS_MAX_NODE_SIZE 8192u

struct den_hfs_extent {
    uint32_t start;
    uint32_t count;
};

struct den_hfs_fork {
    uint64_t size;
    uint32_t blocks;
    struct den_hfs_extent extents[DEN_HFS_EXTENT_COUNT];
};

/*
 * The callback reads exactly `length` bytes at `offset` from the start of the
 * device and returns zero on success. It never writes. A short read is a
 * failure, not a partial success: the reader has no way to tell a torn image
 * from a short device, and §14's malformed cases rely on that being an error.
 */
typedef int (*den_hfs_read_fn)(void *context, uint64_t offset, void *buffer,
                               size_t length);

struct den_hfs_volume {
    den_hfs_read_fn read;
    void *context;
    uint64_t base;
    uint64_t length;
    uint32_t block_size;
    uint32_t log2_block_size;
    uint32_t blocks;
    uint32_t free_blocks;
    uint32_t attributes;
    uint32_t write_count;
    uint32_t modify_date;
    struct den_hfs_fork allocation;
    struct den_hfs_fork extents;
    struct den_hfs_fork catalog;
    struct den_hfs_fork attributes_file;
    struct den_hfs_fork startup;
    uint64_t journal_offset;
    uint64_t journal_size;
    uint64_t journal_info_offset;
    uint64_t journal_info_size;
    uint8_t journaled;
    uint8_t journal_uninitialized;
    uint8_t journal_dirty;
    uint8_t recovery;
    /* Which header answered: 0 primary at 1024, 1 alternate at the end. */
    uint8_t alternate;
};

/*
 * Validate the primary volume header, falling back to the alternate copy at
 * (length - 1024) when the primary is unreadable or malformed — which is the
 * case §8's repair path actually produces. The journal is described, not
 * replayed: this is a reader, and `journal_dirty` is reported so the caller can
 * refuse (§9.12).
 */
int den_hfs_volume_probe(struct den_hfs_volume *volume, den_hfs_read_fn read,
                         void *context, uint64_t base, uint64_t length);

/* Parse an 80-byte fork record; checks every extent against the volume. */
int den_hfs_fork_parse(const struct den_hfs_volume *volume,
                       const struct den_hfs_fork *fork);

/* Read bytes from a volume header (as parsed) into a fork structure. */
int den_hfs_fork_decode(const struct den_hfs_volume *volume, const uint8_t *p,
                        struct den_hfs_fork *fork);

/*
 * Read a fork whose eight extents cover it. A fork with overflow is refused
 * with DEN_HFS_ERR_UNSUPPORTED here on purpose: den_hfs_extents_read() is the
 * only path that resolves overflow, so a silent shortcut cannot appear.
 */
int den_hfs_fork_read(const struct den_hfs_volume *volume,
                      const struct den_hfs_fork *fork, uint64_t offset,
                      void *buffer, size_t length);

/* Total blocks an inline fork covers; used to tell overflow from inline. */
uint64_t den_hfs_fork_inline_blocks(const struct den_hfs_fork *fork);

/* Byte range read relative to the volume start. */
int den_hfs_volume_read(const struct den_hfs_volume *volume, uint64_t offset,
                        void *buffer, size_t length);

const char *den_hfs_strerror(int error);

#endif
