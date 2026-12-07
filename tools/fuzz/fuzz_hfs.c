/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_hfs.c — the HFS+ reader behind LLVMFuzzerTestOneInput.
 *
 * The input is both the disk and the query: a den_hfs_read_fn serves
 * data[..size] as a read-only volume (an out-of-range offset or length is a
 * refusal, never a read past the buffer), and the same bytes name the paths
 * and file ranges the reader is asked for.
 *
 * The volume header is probed first. When it parses, the catalog and extents
 * trees are opened through the public API and driven with bounded lookups,
 * a bounded directory walk and bounded file reads; when the whole filesystem
 * mounts, the fixed seed paths ("/", "/Music", "/Music/Album",
 * "/Music/Album/track.flac") are resolved too, so a mutation of a valid seed
 * keeps reaching the deep paths instead of only the header check.
 *
 * The Unicode helpers run on every input, whether or not it is a volume at
 * all: they are the layer the catalog's order depends on, and they take raw
 * bytes by contract.
 *
 * Every loop has a ceiling. A B-tree whose leaf chain points at itself is a
 * malformed image, not a reason to hang the fuzzer, and the iteration bound
 * is what turns the first into the second.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fuzz_common.h"
#include "den_hfs_filesystem.h"
#include "den_hfs_unicode.h"

#define FUZZ_READ_MAX 4096u
#define FUZZ_NAME_MAX 256u
#define FUZZ_LIST_MAX 64u

static uint8_t s_scratch[DEN_HFS_SCRATCH_SIZE];
static uint8_t s_read[FUZZ_READ_MAX];
static uint8_t s_units[512];
static uint8_t s_normalized[512];
static char s_text[DEN_HFS_NAME_UTF8_MAX];
static char s_name[FUZZ_NAME_MAX];
static char s_path[DEN_HFS_NAME_UTF8_MAX];

struct fuzz_disk
{
    const uint8_t *data;
    size_t size;
};

/* den_hfs_read_fn over the input: exact ranges only. */
static int disk_read(void *context, uint64_t offset, void *buffer,
                     size_t length)
{
    struct fuzz_disk *disk = (struct fuzz_disk *)context;
    uint8_t *out = (uint8_t *)buffer;
    size_t i;

    if (length == 0u)
    {
        return 0;
    }
    if (offset > (uint64_t)disk->size)
    {
        return -1;
    }
    if ((uint64_t)length > (uint64_t)disk->size - offset)
    {
        return -1;
    }
    for (i = 0u; i < length; ++i)
    {
        out[i] = disk->data[(size_t)offset + i];
    }
    return 0;
}

/* A NUL-terminated catalog name from the input. NUL bytes become 'a' so the
 * name is never empty and the reader is not only ever asked to refuse one. */
static const char *name_from(const uint8_t *data, size_t size, size_t start)
{
    size_t i = 0u;

    if (start >= size)
    {
        s_name[0] = 'a';
        s_name[1] = '\0';
        return s_name;
    }
    while ((start + i < size) && (i < FUZZ_NAME_MAX - 1u))
    {
        uint8_t byte = data[start + i];

        s_name[i] = (byte == 0u) ? 'a' : (char)byte;
        ++i;
    }
    s_name[i] = '\0';
    return s_name;
}

/* An absolute path from the input: the leading slash is the harness's, the
 * rest is the fuzz bytes, so slashes in the input make real nesting. */
static const char *path_from(const uint8_t *data, size_t size, size_t start)
{
    size_t i = 1u;

    s_path[0] = '/';
    while ((start + (i - 1u) < size) && (i < sizeof s_path - 1u))
    {
        uint8_t byte = data[start + (i - 1u)];

        s_path[i] = (byte == 0u) ? 'x' : (char)byte;
        ++i;
    }
    s_path[i] = '\0';
    return s_path;
}

/* The Unicode layer: decode, lossy decode, normalise, compare and encode,
 * every destination a fixed buffer and every source bounded by `size`. */
static void exercise_unicode(const uint8_t *data, size_t size)
{
    size_t units = size / 2u;
    size_t normalized = 0u;
    size_t half;

    if (units > 255u)
    {
        units = 255u;
    }
    (void)den_hfs_utf16be_to_utf8(data, units, s_text, sizeof s_text);
    (void)den_hfs_utf16be_to_utf8_escaped(data, units, s_text, sizeof s_text);
    (void)den_hfs_unicode_normalize_name(data, units, s_normalized,
                                        sizeof s_normalized, &normalized);
    if (normalized != 0u)
    {
        (void)den_hfs_utf16be_to_utf8(s_normalized, normalized, s_text,
                                     sizeof s_text);
    }

    half = units / 2u;
    (void)den_hfs_fast_unicode_compare(data, half, data + half * 2u,
                                      units - half);

    {
        size_t length = size;
        size_t encoded = 0u;

        if (length > 255u)
        {
            length = 255u;
        }
        (void)den_hfs_utf8_to_utf16be((const char *)data, length, s_units,
                                     sizeof s_units, &encoded);
    }
}

/* A bound file read at a fuzz-derived offset and length. */
static void read_file(const struct den_hfs_file *file, const uint8_t *data,
                      size_t size)
{
    uint64_t offset = 0u;
    size_t length = 0u;
    size_t done = 0u;

    if ((file->size == 0u) || (size < 12u))
    {
        return;
    }
    offset = (uint64_t)den_fuzz_le32(data + 8u) % (file->size + 1u);
    if (offset == file->size)
    {
        return;
    }
    length = den_fuzz_chunk(data[1], (size_t)(file->size - offset));
    if (length > sizeof s_read)
    {
        length = sizeof s_read;
    }
    (void)den_hfs_file_read(file, offset, s_read, length, &done);
    if ((done != 0u) && (done != length))
    {
        den_fuzz_violation("fuzz_hfs", "a successful read reported a short done");
    }
}

static void exercise_volume(const uint8_t *data, size_t size)
{
    struct fuzz_disk disk;
    struct den_hfs_volume volume;
    struct den_hfs_entry entry;
    size_t list_max;

    if (size < 2048u)
    {
        return;
    }
    disk.data = data;
    disk.size = size;
    if (den_hfs_volume_probe(&volume, disk_read, &disk, 0u, (uint64_t)size) !=
        DEN_HFS_OK)
    {
        return;
    }

    /* The volume seam itself, with a range that fits the read buffer. */
    (void)den_hfs_fork_read(&volume, &volume.catalog, 0u, s_read,
                           sizeof s_read);

    {
        struct den_hfs_catalog catalog;

        if (den_hfs_catalog_open(&catalog, &volume, s_scratch,
                                 DEN_HFS_MAX_NODE_SIZE) == DEN_HFS_OK)
        {
            (void)den_hfs_catalog_lookup(&catalog, DEN_HFS_ROOT_CNID,
                                        name_from(data, size, 1u), &entry);
            (void)den_hfs_catalog_lookup_path(&catalog, "/", &entry);
            (void)den_hfs_catalog_lookup_path(
                &catalog, path_from(data, size, size / 2u), &entry);

            {
                struct den_hfs_catalog_iter iter;
                int listed = den_hfs_catalog_iterate(
                    &catalog, DEN_HFS_ROOT_CNID, &iter, &entry);

                list_max = DEN_FUZZ_MAX_ITERS(size);
                if (list_max > FUZZ_LIST_MAX)
                {
                    list_max = FUZZ_LIST_MAX;
                }
                while ((listed == 1) && (list_max-- > 0u))
                {
                    listed = den_hfs_catalog_next(&catalog, &iter, &entry);
                }
            }
        }
    }

    {
        struct den_hfs_filesystem filesystem;

        if (den_hfs_filesystem_mount(&filesystem, disk_read, &disk, 0u,
                                    (uint64_t)size, s_scratch,
                                    sizeof s_scratch) == DEN_HFS_OK)
        {
            static const char *const paths[] = {
                "/", "/Music", "/Music/Album", "/Music/Album/track.flac"
            };
            size_t i;

            for (i = 0u; i < sizeof paths / sizeof paths[0]; ++i)
            {
                (void)den_hfs_filesystem_lookup(&filesystem, paths[i], &entry);
            }
            (void)den_hfs_filesystem_lookup(
                &filesystem, path_from(data, size, 0u), &entry);

            {
                struct den_hfs_file file;

                if (den_hfs_filesystem_open_file(
                        &filesystem, "/Music/Album/track.flac", &file) ==
                    DEN_HFS_OK)
                {
                    read_file(&file, data, size);
                }
                if (den_hfs_filesystem_open_file(
                        &filesystem, path_from(data, size, 0u), &file) ==
                    DEN_HFS_OK)
                {
                    read_file(&file, data, size);
                }
            }

            {
                size_t done = 0u;
                uint64_t offset = (size >= 8u)
                                      ? (uint64_t)den_fuzz_le32(data + 4u)
                                      : 0u;

                (void)den_hfs_filesystem_read(&filesystem, "/Music", offset,
                                              s_read, sizeof s_read, &done);
            }
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0u)
    {
        return 0;
    }
    exercise_unicode(data, size);
    exercise_volume(data, size);
    return 0;
}
