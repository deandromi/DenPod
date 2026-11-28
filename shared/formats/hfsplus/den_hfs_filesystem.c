/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_hfs_filesystem.h"


int den_hfs_filesystem_mount(struct den_hfs_filesystem *filesystem,
                             den_hfs_read_fn read, void *context, uint64_t base,
                             uint64_t length, void *scratch,
                             size_t scratch_size)
{
    if (filesystem == NULL || read == NULL || scratch == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    if (scratch_size < DEN_HFS_SCRATCH_SIZE)
        return DEN_HFS_ERR_BUFFER;

    *filesystem = (struct den_hfs_filesystem){ 0 };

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

int den_hfs_filesystem_open_file(struct den_hfs_filesystem *filesystem,
                                 const char *path, struct den_hfs_file *file)
{
    if (filesystem == NULL || path == NULL || file == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    struct den_hfs_entry entry;
    int rc = den_hfs_filesystem_lookup(filesystem, path, &entry);
    if (rc != DEN_HFS_OK)
        return rc;
    if (entry.is_directory != 0)
        return DEN_HFS_ERR_IS_DIR;

    *file = (struct den_hfs_file){ 0 };
    file->id = entry.id;
    file->data = entry.data;
    file->size = entry.data.size;
    file->extents = &filesystem->extents;
    return DEN_HFS_OK;
}

int den_hfs_file_read(const struct den_hfs_file *file, uint64_t offset,
                      void *buffer, size_t length, size_t *done)
{
    if (file == NULL || file->extents == NULL ||
        (buffer == NULL && length != 0))
        return DEN_HFS_ERR_ARGUMENT;

    int rc = den_hfs_extents_read(file->extents, file->id, DEN_HFS_FORK_DATA,
                                  &file->data, offset, buffer, length);
    if (rc != DEN_HFS_OK)
        return rc;
    if (done != NULL)
        *done = length;
    return DEN_HFS_OK;
}

int den_hfs_index_read(void *context, uint64_t offset, void *buffer,
                       size_t length)
{
    return den_hfs_file_read((const struct den_hfs_file *)context, offset,
                             buffer, length, NULL);
}

int den_hfs_filesystem_read(struct den_hfs_filesystem *filesystem,
                            const char *path, uint64_t offset, void *buffer,
                            size_t length, size_t *done)
{
    if (filesystem == NULL || path == NULL ||
        (buffer == NULL && length != 0))
        return DEN_HFS_ERR_ARGUMENT;

    struct den_hfs_file file;
    int rc = den_hfs_filesystem_open_file(filesystem, path, &file);
    if (rc != DEN_HFS_OK)
        return rc;
    return den_hfs_file_read(&file, offset, buffer, length, done);
}
