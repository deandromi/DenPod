/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A fork read through the extents-overflow tree.
 *
 * A file record holds eight extents. Past that, the fork continues in the
 * volume's extents-overflow B-tree, keyed by (fork type, file id, the logical
 * block the continuation starts at) — so the reader cannot resolve a fork
 * position without walking the tree, and cannot walk that tree without a fork
 * read. The metadata forks are therefore required to be inline at open
 * (den_hfs_volume.c), which breaks the cycle once instead of at every call.
 *
 * §9.9's index file is the case that matters here: a file of several hundred
 * megabytes on a volume with 4 KiB blocks is a few thousand extents past the
 * eighth.
 */
#ifndef DEN_HFS_EXTENTS_H
#define DEN_HFS_EXTENTS_H

#include "den_hfs_btree.h"
#include "den_hfs_volume.h"

#include <stddef.h>
#include <stdint.h>

#define DEN_HFS_FORK_DATA 0u
#define DEN_HFS_FORK_RESOURCE 0xffu

/*
 * The most extents-overflow records one read may fetch. The largest file this
 * reader walks is §9.9's index — "a few thousand extents past the eighth" in
 * this header's opening comment — and the companion writes albums contiguously
 * (§9.11), so a walk that needs more fetches than this in a single call is not
 * a file the writer produces: it is an image that would keep the one thread
 * (§12.11) busy all the way to fork->blocks. The cap is per call (the walk's
 * cursor is rebuilt for every read) and exceeding it is DEN_HFS_ERR_FORMAT. It
 * is a policy bound, not a measured limit: a legitimately fragmented file that
 * needs more is refused, and raising the constant is a one-line owner decision.
 */
#define DEN_HFS_EXTENTS_FETCH_CAP 4096u

struct den_hfs_extents {
    struct den_hfs_btree tree;
    const struct den_hfs_volume *volume;
};

/* Open the overflow tree. `scratch` holds one B-tree node and must outlive it. */
int den_hfs_extents_open(struct den_hfs_extents *extents,
                         const struct den_hfs_volume *volume, void *scratch,
                         size_t scratch_size);

/*
 * Read `length` bytes at `offset` from a fork. `file_id` is the catalog id the
 * fork belongs to; `fork_type` is DEN_HFS_FORK_DATA or DEN_HFS_FORK_RESOURCE.
 * A fork that is fully inline never touches the tree, which is the common case
 * and the reason this is one call and not two.
 */
int den_hfs_extents_read(struct den_hfs_extents *extents, uint32_t file_id,
                         uint8_t fork_type, const struct den_hfs_fork *fork,
                         uint64_t offset, void *buffer, size_t length);

#endif
