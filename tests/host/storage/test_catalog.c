/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The catalog against the tree macOS wrote: a path, a name that was typed
 * composed and stored decomposed, a directory listing in catalog order, and the
 * refusals.
 */
#include "den_hfs_catalog.h"
#include "den_hfs_filesystem.h"
#include "den_hfs_unicode.h"

#include "test_support.h"

#include <stdio.h>
#include <string.h>

static uint8_t scratch[DEN_HFS_SCRATCH_SIZE];

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <image directory>\n", argv[0]);
        return 2;
    }

    char path[1024];
    snprintf(path, sizeof(path), "%s/good.hfs", argv[1]);

    struct test_image_file image;
    if (test_image_open(&image, path) != 0)
        return 2;

    struct den_hfs_filesystem filesystem;
    int rc = den_hfs_filesystem_mount(&filesystem, test_image_read, &image, 0,
                                      image.size, scratch, sizeof(scratch));
    CHECK_EQ(rc, DEN_HFS_OK);
    if (rc != DEN_HFS_OK)
        return test_finish("hfsplus/catalog");

    struct den_hfs_entry entry;

    /* The root, by path. */
    rc = den_hfs_filesystem_lookup(&filesystem, "/", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(entry.id, DEN_HFS_ROOT_CNID);
    CHECK(entry.is_directory == 1);
    /* The root's own record is keyed on the volume name, which is where the
     * root gets its display name from. */
    test_note("root is called '%s'", entry.name);
    CHECK(strcmp(entry.name, "DenPodTest") == 0);

    /* A directory two levels down, and one whose name has a space in it. */
    rc = den_hfs_filesystem_lookup(&filesystem, "/Music/Album 01", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK(entry.is_directory == 1);
    CHECK(entry.id > DEN_HFS_ROOT_CNID);

    /* A composed name, typed here, against the decomposed name on the disk. */
    rc = den_hfs_filesystem_lookup(
        &filesystem, "/Music/Album 01/01 - Caf\u00e9 del Mar.flac", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(entry.is_directory, 0);
    CHECK_EQ(entry.kind, DEN_HFS_RECORD_FILE);
    CHECK_EQ(entry.data.size, 40000);
    CHECK(entry.create_date != 0);
    CHECK(entry.content_modify_date != 0);

    /* The same file, found through a decomposed name typed by hand: the two
     * spellings are one catalog key (§11.3). */
    rc = den_hfs_filesystem_lookup(
        &filesystem, "/Music/Album 01/01 - Cafe\u0301 del Mar.flac", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(entry.data.size, 40000);

    /* A name that only differs in case is the same name to this filesystem. */
    rc = den_hfs_filesystem_lookup(&filesystem,
                                   "/music/album 01/02 - apr\u00e8s.flac", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(entry.data.size, 12345);

    /* Missing, and not a directory. */
    rc = den_hfs_filesystem_lookup(&filesystem, "/Music/Album 01/nothing.flac",
                                   &entry);
    CHECK_EQ(rc, DEN_HFS_ERR_NOT_FOUND);
    rc = den_hfs_filesystem_lookup(&filesystem, "/Notes/today.txt/inside",
                                   &entry);
    CHECK_EQ(rc, DEN_HFS_ERR_NOT_DIR);
    rc = den_hfs_filesystem_lookup(&filesystem, "relative/path", &entry);
    CHECK_EQ(rc, DEN_HFS_ERR_ARGUMENT);

    /* The listing of a directory the image put two things in, in the catalog's
     * own order — the order §9.9's precomputed sort orders must agree with. */
    {
        uint32_t music = 0;
        struct den_hfs_catalog_iter iter;
        struct den_hfs_entry listed;
        int count = 0;
        int order_ok = 1;
        uint8_t previous[256];
        size_t previous_units = 0;

        rc = den_hfs_filesystem_lookup(&filesystem, "/Music", &entry);
        CHECK_EQ(rc, DEN_HFS_OK);
        music = entry.id;

        rc = den_hfs_catalog_iterate(&filesystem.catalog, music, &iter,
                                     &listed);
        CHECK_EQ(rc, 1);
        while (rc == 1) {
            ++count;
            char name[256];
            snprintf(name, sizeof(name), "%s", listed.name);
            size_t units = 0;
            uint8_t encoded[512];
            size_t length = strlen(name);
            if (den_hfs_utf8_to_utf16be(name, length, encoded, sizeof(encoded),
                                        &units) == DEN_HFS_OK) {
                if (previous_units != 0 &&
                    den_hfs_fast_unicode_compare(previous, previous_units,
                                                 encoded, units) > 0)
                    order_ok = 0;
                memcpy(previous, encoded, units * 2u);
                previous_units = units;
            }
            rc = den_hfs_catalog_next(&filesystem.catalog, &iter, &listed);
        }
        CHECK_EQ(rc, 0);
        CHECK_EQ(count, 2); /* Album 01, Album 02 */
        CHECK(order_ok == 1);

        /* The root has whatever macOS put there as well as the four the image
         * made, so the check is that ours are among them and that a thread
         * record is not. */
        rc = den_hfs_catalog_iterate(&filesystem.catalog, DEN_HFS_ROOT_CNID,
                                     &iter, &listed);
        CHECK_EQ(rc, 1);
        int saw_music = 0;
        int saw_thread = 0;
        while (rc == 1) {
            if (strcmp(listed.name, "Music") == 0)
                saw_music = 1;
            if (listed.kind != DEN_HFS_RECORD_FOLDER &&
                listed.kind != DEN_HFS_RECORD_FILE)
                saw_thread = 1;
            rc = den_hfs_catalog_next(&filesystem.catalog, &iter, &listed);
        }
        CHECK_EQ(rc, 0);
        CHECK_EQ(saw_music, 1);
        CHECK_EQ(saw_thread, 0);
    }

    /* A record shorter than its own CNID is refused before the id is read.
     * The boundary is 12 bytes (kind, flags, valence, id); the old check said
     * 10 and read the id from two bytes past the record it was given. */
    {
        uint8_t key[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
        uint8_t data[12];
        struct den_hfs_entry direct;

        key[3] = (uint8_t)DEN_HFS_ROOT_PARENT;
        memset(data, 0, sizeof(data));
        data[1] = (uint8_t)DEN_HFS_RECORD_FOLDER_THREAD;

        int direct_rc = den_hfs_catalog_entry(&filesystem.volume, key,
                                              sizeof(key), data, 10u, &direct);
        CHECK_EQ(direct_rc, DEN_HFS_ERR_FORMAT);
        direct_rc = den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                          data, 12u, &direct);
        CHECK_EQ(direct_rc, DEN_HFS_OK);
        CHECK_EQ(direct.kind, DEN_HFS_RECORD_FOLDER_THREAD);
        CHECK_EQ(direct.thread_parent, 0);
    }

    /* An empty directory reports no entries, not an error. */
    {
        uint32_t empty = 0;
        rc = den_hfs_filesystem_lookup(&filesystem, "/Empty", &entry);
        CHECK_EQ(rc, DEN_HFS_OK);
        empty = entry.id;
        struct den_hfs_catalog_iter iter;
        rc = den_hfs_catalog_iterate(&filesystem.catalog, empty, &iter, &entry);
        CHECK_EQ(rc, 0);
    }

    /* The second album, whose name sorts by a non-ASCII letter. */
    rc = den_hfs_filesystem_lookup(
        &filesystem, "/Music/Album 02/02 - \u00c5ngstr\u00f6m.flac", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(entry.data.size, 5000);

    test_note("catalog: %llu reads, %llu bytes for six lookups and one listing",
              (unsigned long long)image.reads,
              (unsigned long long)image.bytes);

    test_image_close(&image);
    return test_finish("hfsplus/catalog");
}
