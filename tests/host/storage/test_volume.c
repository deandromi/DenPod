/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The volume header, on the images macOS made and on the ones it would never
 * make. Every case below is a file from make-images.sh, so the control and the
 * mutation differ by the bytes the name says.
 */
#include "den_hfs_filesystem.h"
#include "den_hfs_volume.h"

#include "test_support.h"

#include <stdio.h>
#include <string.h>

static uint8_t scratch[DEN_HFS_SCRATCH_SIZE];

static int probe(const char *directory, const char *name,
                 struct den_hfs_volume *volume, struct test_image_file *image)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (test_image_open(image, path) != 0)
        return -1;
    return den_hfs_volume_probe(volume, test_image_read, image, 0, image->size);
}

static void expect_error(const char *directory, const char *name, int expected,
                         const char *what)
{
    struct den_hfs_volume volume;
    struct test_image_file image;
    int rc = probe(directory, name, &volume, &image);
    if (rc != expected)
        test_note("%s: %s returned %d (%s), expected %d", name, what, rc,
                  den_hfs_strerror(rc), expected);
    CHECK_EQ(rc, expected);
    test_image_close(&image);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <image directory>\n", argv[0]);
        return 2;
    }
    const char *directory = argv[1];

    /* ------------------------------------------------------------------ good */
    {
        struct den_hfs_volume volume;
        struct test_image_file image;
        CHECK_EQ(probe(directory, "good.hfs", &volume, &image), DEN_HFS_OK);
        CHECK_EQ(volume.block_size, 4096);
        CHECK_EQ(volume.log2_block_size, 12);
        CHECK(volume.blocks > 0);
        CHECK(volume.free_blocks <= volume.blocks);
        CHECK_EQ(volume.alternate, 0);

        /* The catalog and extents forks are the two this reader cannot work
         * without, and both must be inline (den_hfs_volume.c enforces it). */
        CHECK(volume.catalog.size > 0);
        CHECK(volume.catalog.blocks > 0);
        CHECK_EQ(den_hfs_fork_inline_blocks(&volume.catalog),
                 volume.catalog.blocks);
        CHECK(volume.extents.size > 0);
        CHECK_EQ(den_hfs_fork_inline_blocks(&volume.extents),
                 volume.extents.blocks);

        /* The volume itself is read only through this window. */
        CHECK_EQ(volume.length, (uint64_t)volume.blocks * volume.block_size);

        /* §9.3 keeps the journal on; hdiutil's HFS+ volume is journaled. */
        test_note("good.hfs: block=%u blocks=%u free=%u journaled=%u dirty=%u "
                  "uninitialised=%u modify=%u",
                  volume.block_size, volume.blocks, volume.free_blocks,
                  volume.journaled, volume.journal_dirty,
                  volume.journal_uninitialized, volume.modify_date);
        CHECK_EQ(volume.journal_dirty, 0);

        /* Reading the volume header twice must not need the disk twice: the
         * probe is one window, not a scan. */
        CHECK(image.reads <= 8);

        /* A short read past the end is a refusal, not a partial answer. */
        uint8_t byte = 0;
        CHECK_EQ(den_hfs_volume_read(&volume, volume.length, &byte, 1),
                 DEN_HFS_ERR_FORMAT);
        CHECK_EQ(den_hfs_volume_read(&volume, 0, NULL, 1),
                 DEN_HFS_ERR_ARGUMENT);
        test_image_close(&image);
    }

    /* ---------------------------------------------------------- alternate */
    {
        struct den_hfs_volume volume;
        struct test_image_file image;
        CHECK_EQ(probe(directory, "alternate-header.hfs", &volume, &image),
                 DEN_HFS_OK);
        CHECK_EQ(volume.alternate, 1);
        CHECK_EQ(volume.block_size, 4096);
        test_image_close(&image);
    }

    /* ------------------------------------------------------------ refusals */
    expect_error(directory, "bad-signature.hfs", DEN_HFS_ERR_NOT_HFS,
                 "neither header is an HFS+ header");
    expect_error(directory, "hfsx.hfs", DEN_HFS_ERR_UNSUPPORTED,
                 "a case-sensitive volume is refused by name");
    expect_error(directory, "truncated.hfs", DEN_HFS_ERR_ARGUMENT,
                 "shorter than two volume headers");

    /* A catalog whose header node is scribbled opens as a volume and fails as
     * a filesystem: the header is not the tree. */
    {
        struct den_hfs_volume volume;
        struct test_image_file image;
        CHECK_EQ(probe(directory, "bad-catalog.hfs", &volume, &image),
                 DEN_HFS_OK);
        CHECK(volume.catalog.size > 0);

        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", directory, "bad-catalog.hfs");
        struct den_hfs_filesystem filesystem;
        int rc = den_hfs_filesystem_mount(&filesystem, test_image_read, &image,
                                         0, image.size, scratch,
                                         sizeof(scratch));
        if (rc == DEN_HFS_OK)
            test_note("bad-catalog.hfs mounted; catalog header was readable");
        CHECK(rc != DEN_HFS_OK);
        test_image_close(&image);
    }

    /* ------------------------------------------------------------ journals */
    {
        struct den_hfs_volume volume;
        struct test_image_file image;
        CHECK_EQ(probe(directory, "good-journaled.hfs", &volume, &image),
                 DEN_HFS_OK);
        test_note("good-journaled.hfs: journaled=%u dirty=%u size=%llu",
                  volume.journaled, volume.journal_dirty,
                  (unsigned long long)volume.journal_size);
        CHECK_EQ(volume.journaled, 1);
        CHECK(volume.journal_size > 0);
        CHECK_EQ(volume.journal_dirty, 0);
        test_image_close(&image);
    }
    {
        struct den_hfs_volume volume;
        struct test_image_file image;
        CHECK_EQ(probe(directory, "dirty-journal.hfs", &volume, &image),
                 DEN_HFS_OK);
        CHECK_EQ(volume.journaled, 1);
        CHECK_EQ(volume.journal_dirty, 1);
        test_image_close(&image);
    }
    {
        struct den_hfs_volume volume;
        struct test_image_file image;
        CHECK_EQ(probe(directory, "uninitialised-journal.hfs", &volume, &image),
                 DEN_HFS_OK);
        CHECK_EQ(volume.journal_uninitialized, 1);
        CHECK_EQ(volume.journal_dirty, 0);
        test_image_close(&image);
    }

    /* -------------------------------------------------- an in-memory image */
    {
        uint8_t bytes[2048];
        memset(bytes, 0, sizeof(bytes));
        struct test_memory_image image = { bytes, sizeof(bytes), 0 };
        struct den_hfs_volume volume;
        CHECK_EQ(den_hfs_volume_probe(&volume, test_memory_read, &image, 0,
                                      sizeof(bytes)),
                 DEN_HFS_ERR_NOT_HFS);
        CHECK_EQ(den_hfs_volume_probe(&volume, test_memory_read, &image, 0,
                                      1000),
                 DEN_HFS_ERR_ARGUMENT);
        CHECK_EQ(den_hfs_volume_probe(&volume, NULL, &image, 0, 4096),
                 DEN_HFS_ERR_ARGUMENT);
    }

    return test_finish("hfsplus/volume");
}
