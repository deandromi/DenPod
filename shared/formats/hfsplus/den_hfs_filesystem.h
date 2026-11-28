/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The three readers as one thing a caller can hold: volume, catalog, extents.
 *
 * This is the entry point the layer above uses (§12.2: formats take I/O from
 * services, and here I/O is the single callback). It exists so that the two
 * B-tree node buffers are named once, in one place, instead of being threaded
 * through a caller that only wanted a file.
 *
 * A path is looked up once. `den_hfs_filesystem_open_file` resolves the path to
 * a CNID and keeps the fork record; every later read is the extents tree and
 * the volume, with no catalog descent. That is what §9.9's index needs: at
 * 4 KiB a page, a 16 MB index is 4,000 catalog lookups if each read starts with
 * a path, and one if the file is bound first.
 */
#ifndef DEN_HFS_FILESYSTEM_H
#define DEN_HFS_FILESYSTEM_H

#include "den_hfs_catalog.h"
#include "den_hfs_extents.h"
#include "den_hfs_volume.h"
#include "den_index.h" /* den_index_read_fn: the adapter below is one */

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
 * A file bound to a mounted filesystem: the catalog record was read once at
 * open, and reads no longer touch it. `extents` is borrowed from the
 * filesystem, so the file is valid only while that filesystem is mounted and
 * is not mounted again over the same storage.
 */
struct den_hfs_file {
    uint32_t id;          /* the CNID the catalog returned */
    struct den_hfs_fork data;
    uint64_t size;        /* the data fork's size, repeated for the caller */
    struct den_hfs_extents *extents;
};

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

/* Resolve `path` once and bind it. A directory is refused with IS_DIR. */
int den_hfs_filesystem_open_file(struct den_hfs_filesystem *filesystem,
                                 const char *path, struct den_hfs_file *file);

/* Read `length` bytes at `offset` of a bound file. */
int den_hfs_file_read(const struct den_hfs_file *file, uint64_t offset,
                      void *buffer, size_t length, size_t *done);

/*
 * den_index_read_fn over a bound file: pass `&file` as the index's context.
 * This is the adapter that keeps §12.13's page cache from costing a catalog
 * descent per page; the two error vocabularies meet here as 0/negative, which
 * is what the index's callback contract asks for. The prototype is written out
 * rather than through the typedef so this header needs no function-pointer
 * declaration; the suite passes it to den_index_open(), where the compiler
 * checks it against den_index_read_fn.
 */
int den_hfs_index_read(void *context, uint64_t offset, void *buffer,
                       size_t length);

/* Read `length` bytes at `offset` of the file at `path` (open, read, forget). */
int den_hfs_filesystem_read(struct den_hfs_filesystem *filesystem,
                            const char *path, uint64_t offset, void *buffer,
                            size_t length, size_t *done);

#endif
