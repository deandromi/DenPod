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
#include <stdlib.h>
#include <string.h>

#define NODE 8192u

static uint8_t scratch[NODE];

/* The catalog key's shape, repeated here like the order is: parent u32, unit
 * count u16, then exactly that many UTF-16BE units. */
static int key_valid(const uint8_t *key, size_t key_length)
{
    if (key == NULL || key_length < 6)
        return DEN_HFS_ERR_FORMAT;
    size_t units = (size_t)(((uint16_t)key[4] << 8) | key[5]);
    return units * 2u + 6u <= key_length ? DEN_HFS_OK : DEN_HFS_ERR_FORMAT;
}

static int key_order(void *context, const uint8_t *a, size_t a_length,
                     const uint8_t *b, size_t b_length)
{
    (void)context;
    (void)a_length;
    (void)b_length;
    /* The catalog order, repeated here so the test does not borrow the code it
     * is checking: parent id, then the name under the unicode comparison. */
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

/*
 * A node that will not describe itself must not become the cached node. The
 * old order wrote node_number/node_valid immediately after the read and then
 * refused the record count, so a follow-up node_count() answered with the
 * malformed node's count — a cached lie.
 */
static int test_a_malformed_node_is_not_cached(const char *directory)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/good.hfs", directory);
    struct test_image_file file;
    if (test_image_open(&file, path) != 0)
        return 1;

    struct test_memory_image memory;
    memory.size = (size_t)file.size;
    memory.bytes = (uint8_t *)malloc(memory.size);
    memory.reads = 0;
    if (memory.bytes == NULL || test_image_read(&file, 0, memory.bytes,
                                                memory.size) != 0) {
        free(memory.bytes);
        test_image_close(&file);
        return 1;
    }
    test_image_close(&file);

    struct den_hfs_volume volume;
    CHECK_EQ(den_hfs_volume_probe(&volume, test_memory_read, &memory, 0,
                                  memory.size), DEN_HFS_OK);

    struct den_hfs_btree tree;
    CHECK_EQ(den_hfs_btree_open(&tree, &volume, &volume.catalog, scratch,
                                sizeof(scratch)), DEN_HFS_OK);

    uint32_t node = tree.header.root_node;
    uint64_t node_offset = (uint64_t)node * tree.header.node_size;
    uint64_t first_extent = (uint64_t)tree.fork.extents[0].count *
                            volume.block_size;
    CHECK(node_offset < first_extent);
    if (node_offset >= first_extent) {
        free(memory.bytes);
        return 0;
    }
    size_t physical = (size_t)((uint64_t)tree.fork.extents[0].start *
                                   volume.block_size +
                               node_offset);
    /* The record count is the big-endian u16 at +10 of the node descriptor. */
    memory.bytes[physical + 10u] = 0xffu;
    memory.bytes[physical + 11u] = 0xffu;

    /* A fresh tree, so the corrupted node is not already cached. */
    struct den_hfs_btree again;
    CHECK_EQ(den_hfs_btree_open(&again, &volume, &volume.catalog, scratch,
                                sizeof(scratch)), DEN_HFS_OK);
    CHECK_EQ(den_hfs_btree_node_read(&again, node), DEN_HFS_ERR_FORMAT);
    CHECK_EQ(den_hfs_btree_node_count(&again), 0);

    free(memory.bytes);
    return 0;
}

struct poison_compare_state {
    int calls;
    int saw_malformed;
};

/* The old comparator's answer for a key it could not parse: "equal". It is
 * poison in this test: it marks the malformed key it was given and returns 0,
 * which would make find() report a match. */
static int poison_compare(void *context, const uint8_t *search,
                          size_t search_length, const uint8_t *stored,
                          size_t stored_length)
{
    struct poison_compare_state *state = context;
    ++state->calls;
    if (stored_length == 6u && stored[4] == 0x01u && stored[5] == 0x2cu) {
        state->saw_malformed = 1;
        return 0; /* the old comparator's answer for a key it could not parse */
    }
    return key_order(NULL, search, search_length, stored, stored_length);
}

/*
 * The stored key is checked before the comparator sees it. Without that, a key
 * whose unit count does not fit its length reaches a comparator that used to
 * answer 0 — "this is the record" — and find() returns it as a match.
 */
static int test_a_malformed_stored_key_never_compares_equal(
    const char *directory)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/good.hfs", directory);
    struct test_image_file file;
    if (test_image_open(&file, path) != 0)
        return 1;

    struct test_memory_image memory;
    memory.size = (size_t)file.size;
    memory.bytes = (uint8_t *)malloc(memory.size);
    memory.reads = 0;
    if (memory.bytes == NULL || test_image_read(&file, 0, memory.bytes,
                                                memory.size) != 0) {
        free(memory.bytes);
        test_image_close(&file);
        return 1;
    }
    test_image_close(&file);

    struct den_hfs_volume volume;
    CHECK_EQ(den_hfs_volume_probe(&volume, test_memory_read, &memory, 0,
                                  memory.size), DEN_HFS_OK);

    struct den_hfs_btree tree;
    CHECK_EQ(den_hfs_btree_open(&tree, &volume, &volume.catalog, scratch,
                                sizeof(scratch)), DEN_HFS_OK);

    struct den_hfs_btree_iter iter;
    struct den_hfs_btree_record first;
    CHECK_EQ(den_hfs_btree_first(&tree, &iter, &first), DEN_HFS_OK);

    uint64_t key_offset = (uint64_t)first.node * tree.header.node_size +
                          (uint64_t)(first.key - tree.node);
    uint64_t first_extent = (uint64_t)tree.fork.extents[0].count *
                            volume.block_size;
    CHECK(key_offset - 2u < first_extent);
    if (key_offset - 2u >= first_extent) {
        free(memory.bytes);
        return 0;
    }
    size_t physical = (size_t)((uint64_t)tree.fork.extents[0].start *
                                   volume.block_size +
                               key_offset);

    /* Key length 6 (accepted by record_at) and a unit count of 300 (not by
     * parse_key): malformed, but a shape the record walker still walks. */
    memory.bytes[physical - 2u] = 0x00u;
    memory.bytes[physical - 1u] = 0x06u;
    memory.bytes[physical + 4u] = 0x01u;
    memory.bytes[physical + 5u] = 0x2cu;

    /* An empty name under the root's parent sorts before the corrupted record,
     * so the descent ends on it. */
    const uint8_t key[6] = { 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u };
    struct poison_compare_state state;
    struct den_hfs_btree_record record;
    memset(&state, 0, sizeof(state));

    struct den_hfs_btree again;
    CHECK_EQ(den_hfs_btree_open(&again, &volume, &volume.catalog, scratch,
                                sizeof(scratch)), DEN_HFS_OK);
    int rc = den_hfs_btree_find(&again, key, sizeof(key), key_valid,
                                poison_compare, &state, &record);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    CHECK_EQ(state.saw_malformed, 0);

    free(memory.bytes);
    return 0;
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
        rc = den_hfs_btree_find(&tree, key, 6 + 10, key_valid, key_order,
                            NULL, &record);
        CHECK_EQ(rc, 1);
        CHECK_EQ(record.key_length, 6 + 10);

        key[5] = 4;
        key[8] = 'M';
        key[9] = 'u';
        key[10] = 's';
        key[11] = 'i';
        rc = den_hfs_btree_find(&tree, key, 6 + 8, key_valid, key_order,
                            NULL, &record);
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

    test_a_malformed_node_is_not_cached(argv[1]);
    test_a_malformed_stored_key_never_compares_equal(argv[1]);

    test_note("btree: %llu reads, %llu bytes for one full pass",
              (unsigned long long)image.reads,
              (unsigned long long)image.bytes);

    test_image_close(&image);
    return test_finish("hfsplus/btree");
}
