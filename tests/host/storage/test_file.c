/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * File contents out of a real volume: a small file, a file in the catalog at
 * 40,000 bytes, and the fragmented one that only the extents-overflow tree can
 * resolve. The bytes are checked against the pattern make-images.sh wrote, so a
 * pass means every block was read from the right place and not that a read
 * returned success.
 */
#include "den_hfs_extents.h"
#include "den_hfs_filesystem.h"
#include "den_index.h"

#include "test_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t scratch[DEN_HFS_SCRATCH_SIZE];
static uint8_t buffer[1572864 + 4096];

static uint8_t pattern(size_t index)
{
    return (uint8_t)((index * 7u + 13u) & 0xffu);
}

static int content_matches(const uint8_t *bytes, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] != pattern(i))
            return 0;
    }
    return 1;
}

/*
 * A file bound once, and the index behind it. §9.9's index is read in 4 KiB
 * pages; if every page starts with a path, a 16 MB index is 4,000 catalog
 * descents before the page is even read. The bound file makes it one, and this
 * counts the volume's callbacks to show the difference rather than asserting
 * the API shape.
 */
static void test_a_bound_file_costs_one_catalog_descent(
    struct den_hfs_filesystem *filesystem, struct test_image_file *image)
{
    const char *path = "/Fragment/big.bin";
    const size_t page = DEN_INDEX_PAGE_BYTES;
    const size_t pages = 24u;
    struct den_hfs_file file;
    uint64_t before;
    uint64_t bound_reads;
    uint64_t open_reads;
    size_t i;

    int rc = den_hfs_filesystem_open_file(filesystem, path, &file);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(file.size, 1572864u);
    CHECK_EQ(file.data.size, file.size);
    CHECK(file.extents == &filesystem->extents);

    before = image->reads;
    for (i = 0; i < pages; ++i) {
        uint64_t offset = (uint64_t)i * page;
        rc = den_hfs_index_read(&file, offset, buffer, page);
        CHECK_EQ(rc, DEN_HFS_OK);
        for (size_t j = 0; j < page; ++j) {
            if (buffer[j] != pattern((size_t)offset + j)) {
                CHECK_EQ(buffer[j], pattern((size_t)offset + j));
                break;
            }
        }
    }
    bound_reads = image->reads - before;

    before = image->reads;
    for (i = 0; i < pages; ++i) {
        size_t done = 0;
        rc = den_hfs_filesystem_read(filesystem, path, (uint64_t)i * page,
                                     buffer, page, &done);
        CHECK_EQ(rc, DEN_HFS_OK);
        CHECK_EQ(done, page);
    }
    open_reads = image->reads - before;

    /*
     * The bound path never looks a path up again: each page is one fork read,
     * or two when the page straddles an extent boundary — and never a catalog
     * descent. The open+read path pays that descent per page: at least the two
     * nodes of depth 2 plus the page itself.
     */
    test_note("bound file: %llu reads for %zu pages; open+read: %llu reads",
              (unsigned long long)bound_reads, pages,
              (unsigned long long)open_reads);
    CHECK(bound_reads >= pages);
    CHECK(bound_reads <= 2u * pages);
    CHECK(open_reads >= 3u * pages);
    CHECK(bound_reads < open_reads);

    /*
     * The adapter is den_index_read_fn: the compiler checks the signature where
     * den_index_open takes it, and the index's first bypass read arrives at the
     * bound file. This file is not an index, so the answer is the magic.
     */
    struct den_index reader;
    rc = den_index_open(&reader, den_hfs_index_read, &file, file.size);
    CHECK_EQ(rc, DEN_INDEX_ERR_MAGIC);
    const struct den_index_counters *counters = den_index_counters(&reader);
    CHECK(counters != NULL);
    CHECK_EQ(counters->bypass_reads, 1);
    CHECK_EQ(counters->bypass_bytes, DEN_INDEX_HEADER_BYTES);
}

/*
 * A read that fails is an I/O error all the way up. The extents tree's node is
 * the failing read, so the fork cursor's find is the call that carries it; the
 * old code turned every negative rc into FORMAT, which is the answer for a bad
 * image and the wrong answer for a bad cable.
 */
struct failing_image {
    struct test_image_file *image;
    uint64_t fail_at;
    int armed;
};

static int failing_image_read(void *context, uint64_t offset, void *buffer_in,
                              size_t length)
{
    struct failing_image *failing = context;
    if (failing->armed != 0 && offset == failing->fail_at)
        return -1;
    return test_image_read(failing->image, offset, buffer_in, length);
}

static void test_a_failed_extent_read_is_io(struct test_image_file *image)
{
    static uint8_t scratch2[DEN_HFS_SCRATCH_SIZE];
    struct failing_image failing;
    struct den_hfs_filesystem second;
    size_t done = 0;

    failing.image = image;
    failing.fail_at = 0;
    failing.armed = 0;

    int rc = den_hfs_filesystem_mount(&second, failing_image_read, &failing, 0,
                                      image->size, scratch2, sizeof(scratch2));
    CHECK_EQ(rc, DEN_HFS_OK);
    if (rc != DEN_HFS_OK)
        return;

    /* The overflow tree's root node, by the fork's own mapping. */
    const struct den_hfs_btree *tree = &second.extents.tree;
    uint64_t logical =
        (uint64_t)tree->header.root_node * tree->header.node_size;
    uint64_t first_extent_bytes =
        (uint64_t)tree->fork.extents[0].count * second.volume.block_size;
    CHECK(logical < first_extent_bytes);
    failing.fail_at = (uint64_t)tree->fork.extents[0].start *
                          second.volume.block_size +
                      logical;
    failing.armed = 1;

    rc = den_hfs_filesystem_read(&second, "/Fragment/big.bin", 0, buffer,
                                 1572864u, &done);
    CHECK_EQ(rc, DEN_HFS_ERR_IO);
    failing.armed = 0;
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void write_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

/*
 * An overflow extent aliasing an inline extent, or an earlier extent in
 * its own batch, is a malformed image (DEN_HFS_ERR_FORMAT), never a read
 * from the aliased blocks. The first overflow record of big.bin is found
 * by walking the extents tree, scribbled on an in-memory copy, and the
 * mutated extent is shrunk to one block so only the overlap can refuse
 * the read. Each mutation is read through a fresh mount, so no cached
 * tree node can hide it.
 */
static void test_overlapping_overflow_extents(const char *directory)
{
    static uint8_t overflow_scratch[DEN_HFS_SCRATCH_SIZE];
    char path[1024];
    struct test_image_file image;
    struct test_memory_image memory;
    struct den_hfs_filesystem filesystem;
    struct den_hfs_entry entry;
    struct den_hfs_btree_iter iter;
    struct den_hfs_btree_record record;
    uint8_t *pristine;
    uint64_t inline_blocks;
    uint64_t inline_bytes;
    uint64_t logical;
    uint64_t first_extent_bytes;
    size_t physical;
    uint32_t inline_start;
    uint32_t overflow0_start;
    uint32_t overflow0_count;
    uint32_t overflow1_count;
    size_t done = 0;
    int rc;

    snprintf(path, sizeof(path), "%s/good.hfs", directory);
    if (test_image_open(&image, path) != 0)
        return;
    memory.size = (size_t)image.size;
    memory.bytes = (uint8_t *)malloc(memory.size);
    memory.reads = 0;
    if (memory.bytes == NULL ||
        test_image_read(&image, 0, memory.bytes, memory.size) != 0) {
        free(memory.bytes);
        test_image_close(&image);
        return;
    }
    test_image_close(&image);

    pristine = (uint8_t *)malloc(memory.size);
    if (pristine == NULL) {
        test_note("overflow overlap: pristine copy allocation failed");
        free(memory.bytes);
        return;
    }
    memcpy(pristine, memory.bytes, memory.size);

    rc = den_hfs_filesystem_mount(&filesystem, test_memory_read, &memory, 0,
                                  memory.size, overflow_scratch,
                                  sizeof(overflow_scratch));
    CHECK_EQ(rc, DEN_HFS_OK);
    if (rc != DEN_HFS_OK) {
        free(pristine);
        free(memory.bytes);
        return;
    }
    rc = den_hfs_filesystem_lookup(&filesystem, "/Fragment/big.bin", &entry);
    CHECK_EQ(rc, DEN_HFS_OK);
    inline_blocks = den_hfs_fork_inline_blocks(&entry.data);
    CHECK(entry.data.blocks > inline_blocks);
    inline_bytes = inline_blocks * filesystem.volume.block_size;
    inline_start = entry.data.extents[0].start;
    CHECK(entry.data.extents[0].count > 0);

    /* The control read at the first overflow byte must succeed. */
    rc = den_hfs_filesystem_read(&filesystem, "/Fragment/big.bin",
                                  inline_bytes, buffer, 4096u, &done);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(done, 4096u);

    /* Walk the extents tree to the record that continues this fork. */
    rc = den_hfs_btree_first(&filesystem.extents.tree, &iter, &record);
    while (rc == DEN_HFS_OK &&
           !(record.key_length == 10u && record.key[0] == 0u &&
             read_be32(record.key + 2) == entry.id &&
             read_be32(record.key + 6) == (uint32_t)inline_blocks))
        rc = den_hfs_btree_next(&filesystem.extents.tree, &iter, &record);
    CHECK_EQ(rc, DEN_HFS_OK);
    if (rc != DEN_HFS_OK) {
        free(pristine);
        free(memory.bytes);
        return;
    }
    CHECK(record.data_length >= 16u);
    logical = (uint64_t)record.node * filesystem.extents.tree.header.node_size +
              (uint64_t)(record.data - filesystem.extents.tree.node);
    first_extent_bytes =
        (uint64_t)filesystem.extents.tree.fork.extents[0].count *
        filesystem.volume.block_size;
    CHECK(logical < first_extent_bytes);
    if (logical >= first_extent_bytes) {
        free(pristine);
        free(memory.bytes);
        return;
    }
    physical = (size_t)((uint64_t)filesystem.extents.tree.fork.extents[0].start *
                            filesystem.volume.block_size +
                        logical);
    overflow0_start = read_be32(memory.bytes + physical);
    overflow0_count = read_be32(memory.bytes + physical + 4u);
    overflow1_count = read_be32(memory.bytes + physical + 12u);
    CHECK(overflow0_start > 0u);
    CHECK(overflow0_count > 0u);

    /* Aliasing the first inline extent. */
    memcpy(memory.bytes, pristine, memory.size);
    write_be32(memory.bytes + physical, inline_start);
    write_be32(memory.bytes + physical + 4u, 1u);
    rc = den_hfs_filesystem_mount(&filesystem, test_memory_read, &memory, 0,
                                  memory.size, overflow_scratch,
                                  sizeof(overflow_scratch));
    CHECK_EQ(rc, DEN_HFS_OK);
    rc = den_hfs_filesystem_read(&filesystem, "/Fragment/big.bin",
                                  inline_bytes, buffer, 4096u, &done);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);

    /* Aliasing the earlier extent in the same overflow batch. */
    if (overflow1_count > 0u) {
        memcpy(memory.bytes, pristine, memory.size);
        write_be32(memory.bytes + physical + 8u, overflow0_start);
        write_be32(memory.bytes + physical + 12u, 1u);
        rc = den_hfs_filesystem_mount(&filesystem, test_memory_read, &memory,
                                      0, memory.size, overflow_scratch,
                                      sizeof(overflow_scratch));
        CHECK_EQ(rc, DEN_HFS_OK);
        rc = den_hfs_filesystem_read(&filesystem, "/Fragment/big.bin",
                                      inline_bytes, buffer, 4096u, &done);
        CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    } else {
        test_note("overflow overlap: first batch carries one extent, "
                  "intra-batch case not exercised");
    }

    free(pristine);
    free(memory.bytes);
}

/* --- a synthetic extents-overflow tree -----------------------------------
 *
 * The fixture's fragmented file carries one overflow batch, which cannot
 * exercise a second batch, a long chain, or the fetch cap. These cases build
 * the extents tree themselves — a header node, an index root when the chain
 * needs more than one leaf, and the leaves — so the walk under test is driven
 * by records the test chose rather than by where macOS happened to fragment a
 * file. The volume is hand-built too: only the extents fork and the block
 * count are real, which is all den_hfs_extents_open() and the walk read. Bytes
 * outside the tree answer with their physical block number, so a read proves
 * which blocks it landed on.
 */

#define SYN_NODE 8192u
#define SYN_BLOCK 4096u
#define SYN_TREE_BLOCK 40960u
#define SYN_VOLUME_BLOCKS 65536u
#define SYN_FILE_ID 120u
#define SYN_LEAF_RECORD_BYTES 76u /* 2 length + 10 key + 64 data */

/* One overflow record: the logical start block (its key) and its extents. */
struct chain_record {
    uint32_t start;
    struct den_hfs_extent extents[DEN_HFS_EXTENT_COUNT];
};

struct synthetic_volume {
    struct den_hfs_volume volume;
    struct den_hfs_extents extents;
    uint8_t *tree; /* nodes * SYN_NODE bytes, node 0 first */
    uint32_t nodes;
    uint8_t scratch[SYN_NODE];
    uint64_t reads;
};

static void write_be16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static int synthetic_read(void *context, uint64_t offset, void *into,
                          size_t length)
{
    struct synthetic_volume *syn = context;
    uint8_t *out = into;
    uint64_t tree_at = (uint64_t)SYN_TREE_BLOCK * SYN_BLOCK;
    uint64_t tree_bytes = (uint64_t)syn->nodes * SYN_NODE;

    ++syn->reads;
    for (size_t i = 0; i < length; ++i) {
        uint64_t at = offset + (uint64_t)i;
        if (at >= tree_at && at < tree_at + tree_bytes)
            out[i] = syn->tree[at - tree_at];
        else
            out[i] = (uint8_t)((at / SYN_BLOCK) & 0xFFu);
    }
    return 0;
}

static void syn_descriptor(uint8_t *node, uint32_t flink, uint32_t blink,
                           int8_t kind, uint8_t height, uint16_t records)
{
    write_be32(node + 0, flink);
    write_be32(node + 4, blink);
    node[8] = (uint8_t)kind;
    node[9] = height;
    write_be16(node + 10, records);
    write_be16(node + 12, 0u);
}

/* Record i starts at the offset in entry i; entry `records` is free space. */
static void syn_offset_entry(uint8_t *node, uint16_t index, uint16_t offset)
{
    write_be16(node + SYN_NODE - 2u * (uint32_t)(index + 1u), offset);
}

static void syn_key(uint8_t *key, uint32_t start)
{
    key[0] = DEN_HFS_FORK_DATA;
    key[1] = 0u;
    write_be32(key + 2, SYN_FILE_ID);
    write_be32(key + 6, start);
}

static void syn_leaf(uint8_t *node, uint32_t flink, uint32_t blink,
                     const struct chain_record *records, uint32_t first,
                     uint32_t count)
{
    uint16_t at = 14u;

    syn_descriptor(node, flink, blink, DEN_HFS_NODE_LEAF, 1u,
                   (uint16_t)count);
    for (uint32_t i = 0; i < count; ++i) {
        const struct chain_record *rec = &records[first + i];
        syn_offset_entry(node, (uint16_t)i, at);
        write_be16(node + at, 10u);
        syn_key(node + at + 2u, rec->start);
        for (uint32_t e = 0; e < DEN_HFS_EXTENT_COUNT; ++e) {
            write_be32(node + at + 12u + e * 8u, rec->extents[e].start);
            write_be32(node + at + 16u + e * 8u, rec->extents[e].count);
        }
        at = (uint16_t)(at + SYN_LEAF_RECORD_BYTES);
    }
    syn_offset_entry(node, (uint16_t)count, at);
}

static void syn_index(uint8_t *node, const struct chain_record *records,
                      uint32_t per_leaf, uint32_t leaves, uint32_t first_leaf)
{
    uint16_t at = 14u;

    syn_descriptor(node, 0u, 0u, DEN_HFS_NODE_INDEX, 2u, (uint16_t)leaves);
    for (uint32_t i = 0; i < leaves; ++i) {
        syn_offset_entry(node, (uint16_t)i, at);
        write_be16(node + at, 10u);
        syn_key(node + at + 2u, records[i * per_leaf].start);
        write_be32(node + at + 12u, first_leaf + i);
        at = (uint16_t)(at + 16u);
    }
    syn_offset_entry(node, (uint16_t)leaves, at);
}

static void syn_header(uint8_t *node, uint32_t root, uint32_t leaf_records,
                       uint32_t first_leaf, uint32_t last_leaf,
                       uint32_t total_nodes, uint16_t depth)
{
    syn_descriptor(node, 0u, 0u, DEN_HFS_NODE_HEADER, 0u, 1u);
    /* One dummy record so the offset table is consistent; no walk parses the
     * header node's records. */
    syn_offset_entry(node, 0u, 14u);
    syn_offset_entry(node, 1u, 30u);
    write_be16(node + 14, depth);
    write_be32(node + 16, root);
    write_be32(node + 20, leaf_records);
    write_be32(node + 24, first_leaf);
    write_be32(node + 28, last_leaf);
    write_be16(node + 32, SYN_NODE);
    write_be16(node + 34, 10u); /* max key length */
    write_be32(node + 36, total_nodes);
    write_be32(node + 40, 0u);  /* free nodes */
    node[51] = 0u;              /* key compare type */
    write_be32(node + 52, 0u);  /* attributes */
}

/*
 * Build the tree for `records`, sorted by start. Node 0 is the header; a
 * single leaf is its own root, otherwise node 1 is the index root and the
 * leaves follow. Returns 0 and fills `syn`, or -1 when the shape does not fit
 * one index node (the tests size themselves to fit).
 */
static int syn_build(struct synthetic_volume *syn,
                     const struct chain_record *records, uint32_t count)
{
    const uint32_t per_leaf =
        (SYN_NODE - 14u - 2u) / (SYN_LEAF_RECORD_BYTES + 2u);
    const uint32_t per_index = (SYN_NODE - 14u - 2u) / 18u;
    uint32_t leaves = count == 0u ? 0u : (count + per_leaf - 1u) / per_leaf;
    uint32_t root;
    uint32_t first_leaf;

    if (leaves > per_index)
        return -1;
    if (leaves == 0u) {
        syn->nodes = 1u;
        root = 0u;
        first_leaf = 0u;
    } else if (leaves == 1u) {
        syn->nodes = 2u;
        root = 1u;
        first_leaf = 1u;
    } else {
        syn->nodes = 2u + leaves;
        root = 1u;
        first_leaf = 2u;
    }

    syn->tree = calloc(syn->nodes, SYN_NODE);
    if (syn->tree == NULL)
        return -1;

    syn_header(syn->tree, root, count, first_leaf,
               leaves == 0u ? 0u : first_leaf + leaves - 1u, syn->nodes,
               leaves > 1u ? 2u : 1u);
    for (uint32_t leaf = 0; leaf < leaves; ++leaf) {
        uint32_t first = leaf * per_leaf;
        uint32_t leaf_count = count - first;
        uint32_t node_number = first_leaf + leaf;
        if (leaf_count > per_leaf)
            leaf_count = per_leaf;
        syn_leaf(syn->tree + (size_t)node_number * SYN_NODE,
                 leaf + 1u < leaves ? node_number + 1u : 0u,
                 leaf > 0u ? node_number - 1u : 0u, records, first,
                 leaf_count);
    }
    if (leaves > 1u)
        syn_index(syn->tree + SYN_NODE, records, per_leaf, leaves,
                  first_leaf);
    return 0;
}

static int syn_open(struct synthetic_volume *syn,
                    const struct chain_record *records, uint32_t count)
{
    memset(syn, 0, sizeof(*syn));
    if (syn_build(syn, records, count) != 0)
        return -1;

    syn->volume.read = synthetic_read;
    syn->volume.context = syn;
    syn->volume.base = 0u;
    syn->volume.block_size = SYN_BLOCK;
    syn->volume.log2_block_size = 12u;
    syn->volume.blocks = SYN_VOLUME_BLOCKS;
    syn->volume.length = (uint64_t)SYN_VOLUME_BLOCKS * SYN_BLOCK;

    /* The extents fork: the whole tree, inline, at SYN_TREE_BLOCK. */
    syn->volume.extents.size = (uint64_t)syn->nodes * SYN_NODE;
    syn->volume.extents.blocks =
        (uint32_t)(syn->volume.extents.size / SYN_BLOCK);
    syn->volume.extents.extents[0].start = SYN_TREE_BLOCK;
    syn->volume.extents.extents[0].count = syn->volume.extents.blocks;

    if (den_hfs_extents_open(&syn->extents, &syn->volume, syn->scratch,
                             sizeof(syn->scratch)) != DEN_HFS_OK) {
        free(syn->tree);
        syn->tree = NULL;
        return -1;
    }
    return 0;
}

/* The file under test: eight one-block inline extents at physical 100..107. */
static void syn_file_fork(struct den_hfs_fork *fork, uint32_t blocks)
{
    memset(fork, 0, sizeof(*fork));
    fork->blocks = blocks;
    fork->size = (uint64_t)blocks * SYN_BLOCK;
    for (uint32_t i = 0; i < DEN_HFS_EXTENT_COUNT; ++i) {
        fork->extents[i].start = 100u + i;
        fork->extents[i].count = 1u;
    }
}

/*
 * A second overflow batch that aliases the first is a malformed image, not a
 * second reading of the same blocks: the reader would hand back the first
 * batch's bytes for the second batch's logical range. The walk keeps the
 * previous batch in the cursor exactly so this check can exist. The control
 * pair — the same shape on disjoint blocks — reads through and lands on the
 * blocks it names.
 */
static void test_cross_batch_extent_alias(void)
{
    struct synthetic_volume syn;
    struct chain_record records[2];
    struct den_hfs_fork fork;
    static uint8_t block[SYN_BLOCK];
    int rc;

    memset(records, 0, sizeof(records));
    records[0].start = 8u;
    records[0].extents[0].start = 200u;
    records[0].extents[0].count = 8u;
    records[1].start = 16u;
    records[1].extents[0].start = 200u; /* aliases the first batch */
    records[1].extents[0].count = 8u;

    CHECK_EQ(syn_open(&syn, records, 2u), 0);
    if (syn.tree == NULL)
        return;
    syn_file_fork(&fork, 24u);
    rc = den_hfs_extents_read(&syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA,
                              &fork, 16u * SYN_BLOCK, block, SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    free(syn.tree);

    /* Control: the same two batches on disjoint blocks read through. */
    records[1].extents[0].start = 300u;
    CHECK_EQ(syn_open(&syn, records, 2u), 0);
    if (syn.tree == NULL)
        return;
    syn_file_fork(&fork, 24u);
    memset(block, 0, sizeof(block));
    rc = den_hfs_extents_read(&syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA,
                              &fork, 16u * SYN_BLOCK, block, SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(block[0], (uint8_t)(300u & 0xFFu));
    CHECK_EQ(block[SYN_BLOCK - 1u], (uint8_t)(300u & 0xFFu));
    free(syn.tree);
}

/*
 * A near-end read on a chain of one-block overflow records walks every batch
 * before it — across a leaf boundary, well under the fetch cap — and still
 * lands on the last block's own bytes.
 */
static void test_near_end_one_block_chain(void)
{
    struct synthetic_volume syn;
    struct chain_record records[150];
    struct den_hfs_fork fork;
    static uint8_t block[SYN_BLOCK];
    int rc;

    memset(records, 0, sizeof(records));
    for (uint32_t i = 0; i < 150u; ++i) {
        records[i].start = 8u + i;
        records[i].extents[0].start = 500u + i;
        records[i].extents[0].count = 1u;
    }

    CHECK_EQ(syn_open(&syn, records, 150u), 0);
    if (syn.tree == NULL)
        return;
    syn_file_fork(&fork, 158u);

    /* The last block: logical 157, physical 649. */
    memset(block, 0, sizeof(block));
    rc = den_hfs_extents_read(&syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA,
                              &fork, 157u * SYN_BLOCK, block, SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(block[0], (uint8_t)(649u & 0xFFu));
    CHECK_EQ(block[SYN_BLOCK - 1u], (uint8_t)(649u & 0xFFu));
    free(syn.tree);
}

/*
 * A chain longer than the fetch cap refuses the read instead of walking it.
 * The read at logical block 8 + CAP needs CAP + 1 fetches; the walk stops at
 * the cap (the callback count proves it did not run on), and the read one
 * block earlier — exactly CAP fetches — still lands.
 */
static void test_overflow_fetch_cap(void)
{
    struct synthetic_volume syn;
    struct den_hfs_fork fork;
    static uint8_t block[SYN_BLOCK];
    uint32_t count = 2u * DEN_HFS_EXTENTS_FETCH_CAP;
    struct chain_record *records;
    int rc;

    records = calloc(count, sizeof(*records));
    CHECK(records != NULL);
    if (records == NULL)
        return;
    for (uint32_t i = 0; i < count; ++i) {
        records[i].start = 8u + i;
        records[i].extents[0].start = 500u + i;
        records[i].extents[0].count = 1u;
    }

    CHECK_EQ(syn_open(&syn, records, count), 0);
    if (syn.tree == NULL) {
        free(records);
        return;
    }
    syn_file_fork(&fork, 8u + count);

    syn.reads = 0u;
    rc = den_hfs_extents_read(
        &syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA, &fork,
        (uint64_t)(8u + DEN_HFS_EXTENTS_FETCH_CAP) * SYN_BLOCK, block,
        SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    /* The counter was reset after open, so this is the read's own work: two
     * node reads per fetch (index root, then leaf), and the walk stopped at
     * the cap rather than running on to the chain's end. */
    CHECK(syn.reads >= 2u * DEN_HFS_EXTENTS_FETCH_CAP);
    CHECK(syn.reads <= 2u * DEN_HFS_EXTENTS_FETCH_CAP + 16u);

    /* The boundary itself: exactly CAP fetches still lands. */
    memset(block, 0, sizeof(block));
    rc = den_hfs_extents_read(
        &syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA, &fork,
        (uint64_t)(8u + DEN_HFS_EXTENTS_FETCH_CAP - 1u) * SYN_BLOCK, block,
        SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(block[0],
             (uint8_t)((500u + DEN_HFS_EXTENTS_FETCH_CAP - 1u) & 0xFFu));

    free(syn.tree);
    free(records);
}

/*
 * A fork that claims blocks its chain does not provide is a malformed image:
 * the missing continuation is FORMAT, not NOT_FOUND. Three shapes: the key
 * past every record, a gap where only a later link exists (find's "next one
 * up"), and an empty tree under a fork that claims overflow blocks.
 */
static void test_missing_overflow_continuation_is_format(void)
{
    struct synthetic_volume syn;
    struct chain_record records[93];
    struct den_hfs_fork fork;
    static uint8_t block[SYN_BLOCK];
    int rc;

    memset(records, 0, sizeof(records));
    for (uint32_t i = 0; i < 92u; ++i) {
        records[i].start = 8u + i;
        records[i].extents[0].start = 500u + i;
        records[i].extents[0].count = 1u;
    }

    /* (a) The chain stops at logical 99; the fork claims 200 blocks. */
    CHECK_EQ(syn_open(&syn, records, 92u), 0);
    if (syn.tree == NULL)
        return;
    syn_file_fork(&fork, 200u);
    rc = den_hfs_extents_read(&syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA,
                              &fork, 150u * SYN_BLOCK, block, SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    free(syn.tree);

    /* (b) A later link exists (start 500) but the exact continuation does
     * not: find answers the next record up, which is still FORMAT. */
    records[92].start = 500u;
    records[92].extents[0].start = 900u;
    records[92].extents[0].count = 1u;
    CHECK_EQ(syn_open(&syn, records, 93u), 0);
    if (syn.tree == NULL)
        return;
    syn_file_fork(&fork, 200u);
    rc = den_hfs_extents_read(&syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA,
                              &fork, 150u * SYN_BLOCK, block, SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    free(syn.tree);

    /* (c) An empty tree under a fork that claims overflow blocks. */
    CHECK_EQ(syn_open(&syn, records, 0u), 0);
    if (syn.tree == NULL)
        return;
    syn_file_fork(&fork, 200u);
    rc = den_hfs_extents_read(&syn.extents, SYN_FILE_ID, DEN_HFS_FORK_DATA,
                              &fork, 8u * SYN_BLOCK, block, SYN_BLOCK);
    CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    free(syn.tree);
}

static void read_and_check(struct den_hfs_filesystem *filesystem,
                           const char *path, size_t expected_size)
{
    struct den_hfs_entry entry;
    int rc = den_hfs_filesystem_lookup(filesystem, path, &entry);
    if (rc != DEN_HFS_OK) {
        test_note("%s: lookup %d (%s)", path, rc, den_hfs_strerror(rc));
        CHECK_EQ(rc, DEN_HFS_OK);
        return;
    }
    CHECK_EQ(entry.data.size, expected_size);

    memset(buffer, 0, expected_size);
    size_t done = 0;
    rc = den_hfs_filesystem_read(filesystem, path, 0, buffer, expected_size,
                                 &done);
    CHECK_EQ(rc, DEN_HFS_OK);
    CHECK_EQ(done, expected_size);
    if (rc != DEN_HFS_OK)
        return;

    if (content_matches(buffer, expected_size) == 0) {
        size_t at = 0;
        while (at < expected_size && buffer[at] == pattern(at))
            ++at;
        test_note("%s: first wrong byte at %zu", path, at);
    }
    CHECK(content_matches(buffer, expected_size) == 1);

    uint64_t inline_blocks = den_hfs_fork_inline_blocks(&entry.data);
    test_note("%s: %llu bytes, %u blocks, %llu inline, %s", path,
              (unsigned long long)entry.data.size, entry.data.blocks,
              (unsigned long long)inline_blocks,
              inline_blocks == entry.data.blocks ? "no overflow"
                                                 : "extents overflow");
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

    struct den_hfs_filesystem filesystem;
    int rc = den_hfs_filesystem_mount(&filesystem, test_image_read, &image, 0,
                                      image.size, scratch, sizeof(scratch));
    CHECK_EQ(rc, DEN_HFS_OK);
    if (rc != DEN_HFS_OK)
        return test_finish("hfsplus/file");

    read_and_check(&filesystem, "/Music/Album 01/02 - Apr\u00e8s.flac", 12345);
    read_and_check(&filesystem, "/Music/Album 01/01 - Caf\u00e9 del Mar.flac",
                   40000);
    read_and_check(&filesystem, "/Music/Album 02/01 - Second.flac", 70000);

    /* The addressed one: a read at an offset inside the file, of a length that
     * starts and ends mid-extent. */
    {
        struct den_hfs_entry entry;
        rc = den_hfs_filesystem_lookup(&filesystem, "/Music/Album 02/01 - Second.flac",
                                       &entry);
        CHECK_EQ(rc, DEN_HFS_OK);
        memset(buffer, 0, 5000);
        size_t done = 0;
        rc = den_hfs_filesystem_read(&filesystem,
                                     "/Music/Album 02/01 - Second.flac", 30000,
                                     buffer, 5000, &done);
        CHECK_EQ(rc, DEN_HFS_OK);
        int ok = 1;
        for (size_t i = 0; i < 5000; ++i) {
            if (buffer[i] != pattern(30000 + i))
                ok = 0;
        }
        CHECK(ok == 1);
        /* Past the end of the file is a format error, not a short read. */
        rc = den_hfs_filesystem_read(&filesystem,
                                     "/Music/Album 02/01 - Second.flac", 69999,
                                     buffer, 100, &done);
        CHECK_EQ(rc, DEN_HFS_ERR_FORMAT);
    }

    /* The fragmented file. Its whole point is that the eight inline extents do
     * not cover it, so the read has to go through the overflow tree. */
    {
        struct den_hfs_entry entry;
        rc = den_hfs_filesystem_lookup(&filesystem, "/Fragment/big.bin", &entry);
        CHECK_EQ(rc, DEN_HFS_OK);
        uint64_t inline_blocks = den_hfs_fork_inline_blocks(&entry.data);
        CHECK(entry.data.blocks > inline_blocks);
        CHECK(inline_blocks > 0);
        test_note("big.bin: %u blocks, %llu inline, so the overflow tree has %u",
                  entry.data.blocks, (unsigned long long)inline_blocks,
                  entry.data.blocks - (uint32_t)inline_blocks);
    }
    read_and_check(&filesystem, "/Fragment/big.bin", 1572864);

    /* The text file, so the string is compared and not only the pattern. */
    {
        memset(buffer, 0, 64);
        size_t done = 0;
        rc = den_hfs_filesystem_read(&filesystem, "/Notes/today.txt", 0, buffer,
                                     44, &done);
        CHECK_EQ(rc, DEN_HFS_OK);
        CHECK(strncmp((const char *)buffer,
                      "the quick brown fox jumps over the lazy dog", 43) == 0);
    }

    /* A directory is not a file. */
    {
        size_t done = 0;
        rc = den_hfs_filesystem_read(&filesystem, "/Music/Album 01", 0, buffer,
                                     16, &done);
        CHECK_EQ(rc, DEN_HFS_ERR_IS_DIR);
    }

    test_a_bound_file_costs_one_catalog_descent(&filesystem, &image);
    test_a_failed_extent_read_is_io(&image);
    test_overlapping_overflow_extents(argv[1]);
    test_cross_batch_extent_alias();
    test_near_end_one_block_chain();
    test_overflow_fetch_cap();
    test_missing_overflow_continuation_is_format();

    test_note("file: %llu reads, %llu bytes through the callback",
              (unsigned long long)image.reads,
              (unsigned long long)image.bytes);

    test_image_close(&image);
    return test_finish("hfsplus/file");
}
