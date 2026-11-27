/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The three readers as one thing a caller can hold: volume, catalog, extents.
 *
 * This is the entry point the layer above uses (§12.2: formats take I/O from
 * services, and here I/O is the single callback). It exists so that the two
 * B-tree node buffers are named once, in one place, instead of being threaded
 * through a caller that only wanted a file.
 */
#ifndef DEN_HFS_FILESYSTEM_H
#define DEN_HFS_FILESYSTEM_H

#include "den_hfs_catalog.h"
#include "den_hfs_extents.h"
#include "den_hfs_volume.h"

#include <stddef.h>
#include <stdint.h>

struct den_hfs_filesystem {
    struct den_hfs_volume volume;
    struct den_hfs_catalog catalog;
    struct den_hfs_extents extents;
};

/*
 * Two node buffers: the catalog's and the extents tree's. Nothing else is
 * allocated, and the caller owns the memory (§12.10).
 */
#define DEN_HFS_SCRATCH_SIZE (2u * DEN_HFS_MAX_NODE_SIZE)

/*
 * Mount: probe the volume header and open both trees. The volume is accepted
 * when it is readable, even with a dirty journal — `volume.journal_dirty` says
 * so and refusing is the caller's decision (§9.12). A volume whose header is
 * unreadable from both copies is not accepted at all.
 */
int den_hfs_filesystem_mount(struct den_hfs_filesystem *filesystem,
                             den_hfs_read_fn read, void *context, uint64_t base,
                             uint64_t length, void *scratch,
                             size_t scratch_size);

int den_hfs_filesystem_lookup(struct den_hfs_filesystem *filesystem,
                              const char *path, struct den_hfs_entry *entry);

/* Read `length` bytes at `offset` of the file at `path`. */
int den_hfs_filesystem_read(struct den_hfs_filesystem *filesystem,
                            const char *path, uint64_t offset, void *buffer,
                            size_t length, size_t *done);

#endif
