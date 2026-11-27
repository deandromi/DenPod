/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_hfs_filesystem.h"

#include <string.h>

int den_hfs_filesystem_mount(struct den_hfs_filesystem *filesystem,
                             den_hfs_read_fn read, void *context, uint64_t base,
                             uint64_t length, void *scratch,
                             size_t scratch_size)
{
    if (filesystem == NULL || read == NULL || scratch == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    if (scratch_size < DEN_HFS_SCRATCH_SIZE)
        return DEN_HFS_ERR_BUFFER;

    memset(filesystem, 0, sizeof(*filesystem));

    int rc = den_hfs_volume_probe(&filesystem->volume, read, context, base,
                                  length);
    if (rc != DEN_HFS_OK)
        return rc;

    uint8_t *catalog_scratch = scratch;
    uint8_t *extents_scratch = catalog_scratch + DEN_HFS_MAX_NODE_SIZE;

    rc = den_hfs_catalog_open(&filesystem->catalog, &filesystem->volume,
                              catalog_scratch, DEN_HFS_MAX_NODE_SIZE);
    if (rc != DEN_HFS_OK)
        return rc;

    return den_hfs_extents_open(&filesystem->extents, &filesystem->volume,
                                extents_scratch, DEN_HFS_MAX_NODE_SIZE);
}

int den_hfs_filesystem_lookup(struct den_hfs_filesystem *filesystem,
                              const char *path, struct den_hfs_entry *entry)
{
    if (filesystem == NULL || path == NULL || entry == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    return den_hfs_catalog_lookup_path(&filesystem->catalog, path, entry);
}

int den_hfs_filesystem_read(struct den_hfs_filesystem *filesystem,
                            const char *path, uint64_t offset, void *buffer,
                            size_t length, size_t *done)
{
    if (filesystem == NULL || path == NULL ||
        (buffer == NULL && length != 0))
        return DEN_HFS_ERR_ARGUMENT;

    struct den_hfs_entry entry;
    int rc = den_hfs_filesystem_lookup(filesystem, path, &entry);
    if (rc != DEN_HFS_OK)
        return rc;
    if (entry.is_directory != 0)
        return DEN_HFS_ERR_IS_DIR;

    rc = den_hfs_extents_read(&filesystem->extents, entry.id,
                              DEN_HFS_FORK_DATA, &entry.data, offset, buffer,
                              length);
    if (rc != DEN_HFS_OK)
        return rc;
    if (done != NULL)
        *done = length;
    return DEN_HFS_OK;
}
