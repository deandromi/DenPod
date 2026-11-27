/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The B-tree itself: the walk visits every leaf record exactly once, in order,
 * and the header's count agrees with what the walk finds. If these hold on a
 * tree macOS wrote, the descent in den_hfs_btree.c is searching the same order
 * the tree was built in.
 */
#include "den_hfs_btree.h"
#include "den_hfs_catalog.h"
#include "den_hfs_unicode.h"
#include "den_hfs_filesystem.h"

#include "test_support.h"

#include <stdio.h>
#include <string.h>

#define NODE 8192u

static uint8_t scratch[NODE];

static int key_order(void *context, const uint8_t *a, size_t a_length,
                     const uint8_t *b, size_t b_length)
{
    (void)context;
    /* The catalog order, repeated here so the test does not borrow the code it
     * is checking: parent id, then the name under the unicode comparison. */
    if (a_length < 6 || b_length < 6)
        return 0;
    uint32_t a_parent = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) |
                        ((uint32_t)a[2] << 8) | a[3];
    uint32_t b_parent = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
                        ((uint32_t)b[2] << 8) | b[3];
    if (a_parent != b_parent)
        return a_parent < b_parent ? -1 : 1;
    size_t a_units = (size_t)(((uint16_t)a[4] << 8) | a[5]);
    size_t b_units = (size_t)(((uint16_t)b[4] << 8) | b[5]);
    int order = den_hfs_fast_unicode_compare(a + 6, a_units, b + 6, b_units);
    if (order != 0)
        return order;
    if (a_units == b_units)
        return 0;
    return a_units < b_units ? -1 : 1;
}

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

    struct den_hfs_volume volume;
    CHECK_EQ(den_hfs_volume_probe(&volume, test_image_read, &image, 0,
                                  image.size),
             DEN_HFS_OK);

    struct den_hfs_btree tree;
    CHECK_EQ(den_hfs_btree_open(&tree, &volume, &volume.catalog, scratch,
                                sizeof(scratch)),
             DEN_HFS_OK);

    test_note("catalog tree: depth=%u nodes=%u leaves=%u leaf records=%u "
              "node size=%u max key=%u",
              tree.header.depth, tree.header.total_nodes,
              tree.header.leaf_records == 0 ? 0u : 1u,
              tree.header.leaf_records, tree.header.node_size,
              tree.header.max_key_length);

    CHECK(tree.header.node_size >= 512);
    CHECK(tree.header.node_size <= 8192);
    CHECK_EQ(tree.header.node_size, volume.block_size);
    CHECK(tree.header.total_nodes > 0);
    CHECK(tree.header.leaf_records > 0);
    CHECK((uint64_t)tree.header.total_nodes * tree.header.node_size <=
          volume.catalog.size);
    CHECK(tree.header.depth >= 1);

    /* Walk every leaf record: count it, check the order, and check that each
     * key is the size the node says it is. */
    struct den_hfs_btree_iter iter;
    struct den_hfs_btree_record record;
    uint32_t count = 0;
    int order_ok = 1;
    uint8_t previous[516];
    size_t previous_length = 0;
    uint32_t first_leaf = 0;
    uint32_t last_leaf = 0;

    int rc = den_hfs_btree_first(&tree, &iter, &record);
    CHECK_EQ(rc, DEN_HFS_OK);
    if (rc == DEN_HFS_OK) {
        first_leaf = iter.node;
        while (rc == DEN_HFS_OK) {
            if (record.key_length > 512)
                order_ok = 0;
            if (previous_length != 0 &&
                key_order(NULL, previous, previous_length, record.key,
                          record.key_length) >= 0)
                order_ok = 0;
            memcpy(previous, record.key, record.key_length);
            previous_length = record.key_length;
            last_leaf = record.node;
            ++count;
            rc = den_hfs_btree_next(&tree, &iter, &record);
        }
    }
    CHECK_EQ(rc, DEN_HFS_ERR_NOT_FOUND);
    CHECK(order_ok == 1);
    CHECK_EQ(count, tree.header.leaf_records);
    CHECK_EQ(first_leaf, tree.header.first_leaf_node);
    CHECK_EQ(last_leaf, tree.header.last_leaf_node);

    /* A descent for a name that is in the tree finds it; a descent for a name
     * that sorts between two entries finds the one above it, which is what a
     * range scan needs. */
    {
        uint8_t key[6 + 10];
        key[0] = 0;
        key[1] = 0;
        key[2] = 0;
        key[3] = DEN_HFS_ROOT_CNID;
        key[4] = 0;
        key[5] = 5;
        for (unsigned int i = 0; i < 5; ++i) {
            key[6 + i * 2] = 0;
            key[7 + i * 2] = (uint8_t)"Music"[i];
        }
        rc = den_hfs_btree_find(&tree, key, 6 + 10, key_order, NULL, &record);
        CHECK_EQ(rc, 1);
        CHECK_EQ(record.key_length, 6 + 10);

        key[5] = 4;
        key[8] = 'M';
        key[9] = 'u';
        key[10] = 's';
        key[11] = 'i';
        rc = den_hfs_btree_find(&tree, key, 6 + 8, key_order, NULL, &record);
        CHECK_EQ(rc, 0);
        CHECK(record.key_length >= 6);
    }

    /* An 8 KiB node request into a 512-byte node tree is a refusal in
     * den_hfs_btree_open, not a read past the buffer. */
    {
        uint8_t small[256];
        struct den_hfs_btree other;
        CHECK_EQ(den_hfs_btree_open(&other, &volume, &volume.catalog, small,
                                    sizeof(small)),
                 DEN_HFS_ERR_BUFFER);
    }

    test_note("btree: %llu reads, %llu bytes for one full pass",
              (unsigned long long)image.reads,
              (unsigned long long)image.bytes);

    test_image_close(&image);
    return test_finish("hfsplus/btree");
}
