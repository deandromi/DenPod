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
#include <stdlib.h>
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

    /* A thread's CNID is in the key. Its parent and name are in the body. */
    {
        const uint8_t key[6] = { 0x01u, 0x23u, 0x45u, 0x67u, 0u, 0u };
        uint8_t data[12] = { 0u, DEN_HFS_RECORD_FOLDER_THREAD, 0u, 0u,
                            0x89u, 0xabu, 0xcdu, 0xefu, 0u, 1u, 0u, 'M' };
        struct den_hfs_entry direct;

        CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                       data, sizeof(data), &direct), DEN_HFS_OK);
        CHECK_EQ(direct.kind, DEN_HFS_RECORD_FOLDER_THREAD);
        CHECK_EQ(direct.id, 0x01234567u);
        CHECK_EQ(direct.parent, 0x01234567u);
        CHECK_EQ(direct.thread_parent, 0x89abcdefu);
        CHECK_EQ(direct.is_directory, 1u);

        data[1] = DEN_HFS_RECORD_FILE_THREAD;
        CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                       data, sizeof(data), &direct), DEN_HFS_OK);
        CHECK_EQ(direct.id, 0x01234567u);
        CHECK_EQ(direct.thread_parent, 0x89abcdefu);
        CHECK_EQ(direct.is_directory, 0u);
        CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                      data, 11u, &direct), DEN_HFS_ERR_FORMAT);
        data[9] = 0u;
        CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                       data, 10u, &direct), DEN_HFS_OK);
        CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                      data, 9u, &direct), DEN_HFS_ERR_FORMAT);
        data[1] = DEN_HFS_RECORD_FOLDER;
        CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key, sizeof(key),
                                      data, 10u, &direct), DEN_HFS_ERR_FORMAT);
    }

    /* A record kind outside the catalog's four (folder, file, and the two
     * thread records) is refused, not decoded as an entry with no name and
     * no fork. The record is long enough for every kind's decode, so only
     * the kind check can refuse it. */
    {
        uint8_t key[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
        uint8_t data[248];
        struct den_hfs_entry direct;
        static const uint16_t unknown[] = { 0u, 5u, 6u, 0xFFFFu };

        key[3] = (uint8_t)DEN_HFS_ROOT_PARENT;
        memset(data, 0, sizeof(data));
        for (size_t i = 0; i < sizeof(unknown) / sizeof(unknown[0]); ++i) {
            data[0] = (uint8_t)(unknown[i] >> 8);
            data[1] = (uint8_t)unknown[i];
            CHECK_EQ(den_hfs_catalog_entry(&filesystem.volume, key,
                                           sizeof(key), data, sizeof(data),
                                           &direct),
                     DEN_HFS_ERR_FORMAT);
        }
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

    /* A self-linking leaf carrying only thread records must return FORMAT
     * rather than spinning indefinitely. */
    {
        struct test_memory_image mem = {0};
        mem.size = (size_t)image.size;
        mem.bytes = malloc(mem.size);
        CHECK(mem.bytes != NULL);
        if (mem.bytes != NULL) {
            CHECK_EQ(test_image_read(&image, 0, mem.bytes, mem.size), 0);
            struct den_hfs_filesystem mfs;
            CHECK_EQ(den_hfs_filesystem_mount(&mfs, test_memory_read, &mem, 0,
                                              mem.size, scratch,
                                              sizeof(scratch)),
                     DEN_HFS_OK);
            struct den_hfs_catalog_iter iter;
            rc = den_hfs_catalog_iterate(&mfs.catalog, DEN_HFS_ROOT_CNID,
                                         &iter, &entry);
            CHECK_EQ(rc, 1);
            uint32_t loop_node = iter.leaf.node;
            uint32_t block_bytes = 1u << mfs.volume.log2_block_size;
            uint64_t node_off =
                (uint64_t)mfs.volume.catalog.extents[0].start * block_bytes +
                (uint64_t)loop_node * mfs.catalog.tree.header.node_size;
            /* Point the leaf's fLink to itself. */
            mem.bytes[node_off + 0] = (uint8_t)(loop_node >> 24);
            mem.bytes[node_off + 1] = (uint8_t)(loop_node >> 16);
            mem.bytes[node_off + 2] = (uint8_t)(loop_node >> 8);
            mem.bytes[node_off + 3] = (uint8_t)loop_node;
            /* Rewrite records [iter.leaf.index .. recs - 1] under ROOT_CNID as
             * thread records and also mark records [0 .. recs - 1] as parent 2
             * thread records starting with empty name on record 0 so wrapping
             * back to index 0 stays in ROOT_CNID and keeps crossing fLink. */
            uint16_t recs = (uint16_t)(((uint16_t)mem.bytes[node_off + 10] << 8) |
                                       mem.bytes[node_off + 11]);
            for (uint16_t r = 0; r < recs; ++r) {
                uint64_t pt = node_off + mfs.catalog.tree.header.node_size -
                              2u * (uint64_t)(r + 1u);
                uint16_t roff = (uint16_t)(((uint16_t)mem.bytes[pt] << 8) |
                                           mem.bytes[pt + 1]);
                uint64_t rabs = node_off + roff;
                uint16_t klen = (uint16_t)(((uint16_t)mem.bytes[rabs] << 8) |
                                           mem.bytes[rabs + 1]);
                uint64_t dabs = rabs + 2u + klen;
                if ((klen & 1u) != 0u)
                    ++dabs;
                mem.bytes[rabs + 2] = 0u;
                mem.bytes[rabs + 3] = 0u;
                mem.bytes[rabs + 4] = 0u;
                mem.bytes[rabs + 5] = (uint8_t)DEN_HFS_ROOT_CNID;
                if (r == 0u) {
                    /* Make record 0 the thread key (2, "") with a 12-byte
                     * folder thread record right after the 6-byte key. */
                    mem.bytes[rabs + 0] = 0u;
                    mem.bytes[rabs + 1] = 6u;
                    mem.bytes[rabs + 6] = 0u;
                    mem.bytes[rabs + 7] = 0u;
                    memset(&mem.bytes[rabs + 8], 0, 12u);
                    mem.bytes[rabs + 9] = (uint8_t)DEN_HFS_RECORD_FOLDER_THREAD;
                } else {
                    mem.bytes[dabs + 0] = 0u;
                    mem.bytes[dabs + 1] = (uint8_t)DEN_HFS_RECORD_FOLDER_THREAD;
                }
            }
            CHECK_EQ(den_hfs_catalog_iterate(&mfs.catalog, DEN_HFS_ROOT_CNID,
                                             &iter, &entry),
                     DEN_HFS_ERR_FORMAT);
            free(mem.bytes);
        }
    }

    test_image_close(&image);
    return test_finish("hfsplus/catalog");
}
