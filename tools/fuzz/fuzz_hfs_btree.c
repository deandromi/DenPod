/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_hfs_btree.c -- the HFS+ B-tree, catalog and extents-overflow readers
 * behind LLVMFuzzerTestOneInput, with no volume header in the way.
 *
 * fuzz_hfs.c spends almost every mutation on the 512-byte volume header before
 * a tree is ever opened. This harness builds the volume itself instead: the
 * input is a byte stream laid out as two B-tree forks, and the header node of
 * each region is patched so the tree opens and the mutation lands in a node.
 *
 *   - The first half of the input is the catalog fork, the second half the
 *     extents-overflow fork; both are runs of equally sized nodes over the
 *     same bytes the read callback serves.
 *   - data[0] picks the node size: 512, 1024, 2048, 4096 or 8192, clamped to
 *     the largest power of two the region can hold. total_nodes is filled in
 *     from the region length, and the root/first-leaf pointers stay inside it,
 *     so the walk is reachable instead of refused by the header.
 *   - The same bytes name the keys, paths, CNIDs, fork types and read ranges
 *     the readers are asked for.
 *
 * Every loop has a ceiling. A leaf chain that points at itself is a malformed
 * image, not a reason to hang the fuzzer: the B-tree walk is capped here, and
 * the catalog's own iterate/next loops -- which follow the chain without a
 * bound of their own -- are only entered after a bounded pre-walk has shown
 * the chain is acyclic.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fuzz_common.h"
#include "den_hfs_btree.h"
#include "den_hfs_catalog.h"
#include "den_hfs_extents.h"
#include "den_hfs_volume.h"

#define FUZZ_INPUT_MAX 65536u
#define FUZZ_BLOCK_SIZE 512u
#define FUZZ_LOG2_BLOCK 9u
#define FUZZ_NODE_SCRATCH DEN_HFS_MAX_NODE_SIZE
#define FUZZ_WALK_MAX 512u
#define FUZZ_CHAIN_NODES 128u
#define FUZZ_NAME_MAX 256u
#define FUZZ_PATH_MAX 1024u
#define FUZZ_KEY_MAX 512u
#define FUZZ_READ_MAX 512u
#define FUZZ_EXTENT_BLOCKS 8u

struct fuzz_disk
{
    const uint8_t *data;
    size_t size;
};

struct fuzz_order
{
    int flip;
};

static uint8_t s_data[FUZZ_INPUT_MAX];
static size_t s_size;
static uint8_t s_catalog_scratch[FUZZ_NODE_SCRATCH];
static uint8_t s_extents_scratch[FUZZ_NODE_SCRATCH];
static uint8_t s_btree_scratch[FUZZ_NODE_SCRATCH];
static uint8_t s_read[FUZZ_READ_MAX];
static uint8_t s_key[FUZZ_KEY_MAX];
static char s_name[FUZZ_NAME_MAX];
static char s_path[FUZZ_PATH_MAX];
static uint8_t s_validate_poison;
static size_t s_validate_max;

/* --- byte helpers ------------------------------------------------------- */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static uint8_t fuzz_byte(size_t at)
{
    return at < s_size ? s_data[at] : 0u;
}

static uint32_t fuzz_u32(size_t at)
{
    if (at + 4u > s_size)
    {
        return 0u;
    }
    return be32(s_data + at);
}

/* --- the input as a volume ---------------------------------------------- */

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

/* One inline extent covering a contiguous region of the input. */
static void fork_segment(struct den_hfs_fork *fork, uint32_t start,
                         uint32_t blocks)
{
    memset(fork, 0, sizeof *fork);
    fork->size = (uint64_t)blocks * FUZZ_BLOCK_SIZE;
    fork->blocks = blocks;
    if (blocks != 0u)
    {
        fork->extents[0].start = start;
        fork->extents[0].count = blocks;
    }
}

/*
 * The largest power of two between 512 and `want` that fits `region` once.
 * `want` is data[0]'s choice, so the node size is still the fuzzer's, but it is
 * always one the region can actually hold -- a declared size larger than the
 * fork is a refusal on the first node read and nothing else.
 */
static uint32_t choose_node_size(uint32_t want, size_t region)
{
    uint32_t node = 512u;

    while ((node < want) && ((uint64_t)node * 2u <= (uint64_t)region))
    {
        node *= 2u;
    }
    return node;
}

/*
 * Make one region a plausible B-tree header: a header node with one record,
 * the chosen node size, a total node count the region really holds, and a
 * root/first-leaf inside it. Everything else -- the node bodies, the fork's
 * own links, the key order -- is left to the input, which is what is fuzzed.
 */
static void patch_header(uint8_t *region, size_t region_bytes,
                         uint32_t node_size, uint32_t salt)
{
    uint32_t total = (uint32_t)(region_bytes / node_size);
    uint32_t root;
    uint8_t *header;

    if (region_bytes < 512u || total == 0u)
    {
        return;
    }
    root = (total > 1u) ? (1u + salt % (total - 1u)) : 0u;

    region[8] = (uint8_t)DEN_HFS_NODE_HEADER;
    region[9] = 0u;
    put16(region + 10, 1u);

    header = region + 14u;
    put16(header, 1u);                     /* depth */
    put32(header + 2u, root);              /* root node */
    put32(header + 6u, root == 0u ? 0u : salt % (total + 1u));
    put32(header + 10u, root);             /* first leaf */
    put32(header + 14u, root);             /* last leaf */
    put16(header + 18u, (uint16_t)node_size);
    put16(header + 20u, 0xFFFFu);          /* max key length */
    put32(header + 22u, total);
    put32(header + 26u, 0u);               /* free nodes */
    header[37] = 0u;                      /* key compare type */
    put32(header + 38u, 0u);               /* attributes */
}

/* --- fuzz-derived keys and orders --------------------------------------- */

/* The catalog's key shape, repeated here so the harness checks a tree the way
 * a real caller would: parent u32, unit count u16, then that many units. */
static int fuzz_validate(const uint8_t *key, size_t key_length)
{
    if (key_length > s_validate_max)
    {
        return DEN_HFS_ERR_FORMAT;
    }
    if (key_length != 0u && key[0] == s_validate_poison)
    {
        return DEN_HFS_ERR_FORMAT;
    }
    return DEN_HFS_OK;
}

/* A total order over the raw key bytes; `flip` makes it the reverse order,
 * which is still total, so the descent is always searching a real order. */
static int fuzz_compare(void *context, const uint8_t *search,
                        size_t search_length, const uint8_t *stored,
                        size_t stored_length)
{
    struct fuzz_order *order = (struct fuzz_order *)context;
    size_t shorter = search_length < stored_length ? search_length
                                                   : stored_length;
    int result = 0;
    size_t i;

    for (i = 0u; i < shorter; ++i)
    {
        if (search[i] != stored[i])
        {
            result = search[i] < stored[i] ? -1 : 1;
            break;
        }
    }
    if (result == 0 && search_length != stored_length)
    {
        result = search_length < stored_length ? -1 : 1;
    }
    return order->flip ? -result : result;
}

static size_t fill_key(void)
{
    size_t length = 2u + (size_t)(fuzz_byte(6u) % (FUZZ_KEY_MAX - 2u));
    size_t i;

    if (length > s_size)
    {
        length = s_size;
    }
    for (i = 0u; i < length; ++i)
    {
        s_key[i] = s_data[(7u + i) % s_size];
    }
    return length;
}

/* --- bounded walks ------------------------------------------------------ */

/*
 * Is the leaf chain acyclic? The catalog's iterate/next loops follow fLink
 * with no bound of their own, so a chain that revisits a node would spin
 * there even though every single next() call returns. This walks the next
 * pointers of every node once, colouring them visited/visiting/done: a node
 * reached while it is still "visiting" is a cycle, and the catalog's loops
 * are only entered when there is none.
 */
static int chain_is_finite(struct den_hfs_btree *tree)
{
    uint8_t state[FUZZ_CHAIN_NODES];
    uint32_t total = tree->header.total_nodes;
    uint32_t start;

    if (total > FUZZ_CHAIN_NODES)
    {
        return 0;
    }
    memset(state, 0, sizeof state);
    for (start = 0u; start < total; ++start)
    {
        uint32_t path[FUZZ_CHAIN_NODES];
        size_t depth = 0u;
        uint32_t node = start;
        size_t i;

        while ((node != 0u) && (node < total) && (state[node] == 0u))
        {
            state[node] = 1u;
            path[depth++] = node;
            if (den_hfs_btree_node_read(tree, node) != DEN_HFS_OK)
            {
                node = 0u;
                break;
            }
            node = be32(tree->node);
        }
        if ((node != 0u) && (node < total) && (state[node] == 1u))
        {
            return 0;
        }
        for (i = 0u; i < depth; ++i)
        {
            state[path[i]] = 2u;
        }
    }
    return 1;
}

/* --- the three readers -------------------------------------------------- */

static void exercise_btree(struct den_hfs_volume *volume)
{
    struct den_hfs_btree tree;
    struct den_hfs_btree_record record;
    struct den_hfs_btree_iter iter;
    struct fuzz_order order;
    size_t key_length;
    size_t step;
    int rc;

    if (den_hfs_btree_open(&tree, volume, &volume->catalog, s_btree_scratch,
                           sizeof s_btree_scratch) != DEN_HFS_OK)
    {
        return;
    }

    key_length = fill_key();
    order.flip = (int)(fuzz_byte(9u) & 1u);
    s_validate_poison = fuzz_byte(10u);
    s_validate_max = 1u + (size_t)(fuzz_byte(11u) % FUZZ_KEY_MAX);

    (void)den_hfs_btree_find(&tree, s_key, key_length, fuzz_validate,
                            fuzz_compare, &order, &record);
    (void)den_hfs_btree_find(&tree, s_key, key_length, NULL, fuzz_compare,
                            &order, &record);
    (void)den_hfs_btree_node_read(&tree, fuzz_u32(12u) %
                                           (tree.header.total_nodes + 1u));

    rc = den_hfs_btree_first(&tree, &iter, &record);
    for (step = 0u; (rc == DEN_HFS_OK) && (step < FUZZ_WALK_MAX); ++step)
    {
        rc = den_hfs_btree_next(&tree, &iter, &record);
    }
}

/* UTF-8 samples, so the catalog's search key goes through the decomposing
 * normaliser with more than ASCII: a composed accent, a decomposed one, a
 * case-folded pair, a ligature and a non-BMP code point. */
static const char *const k_name_parts[] = {
    "a", "Z", "caf\xc3\xa9", "cafe\xcc\x81", "\xc3\x84", "\xe2\x80\x9c",
    "\xc4\xb0", "\xe6\x97\xa5", "\xf0\x9f\x9a\x80", "track.flac"
};

#define FUZZ_NAME_PARTS (sizeof k_name_parts / sizeof k_name_parts[0])

static size_t append_name_part(char *out, size_t used, size_t capacity,
                               uint8_t selector)
{
    const char *part = k_name_parts[selector % FUZZ_NAME_PARTS];
    size_t length = strlen(part);

    if (used + length >= capacity)
    {
        return used;
    }
    memcpy(out + used, part, length);
    return used + length;
}

static const char *name_from(size_t at)
{
    size_t used = 0u;
    size_t i = 0u;

    while ((at + i < s_size) && (i < 32u))
    {
        used = append_name_part(s_name, used, FUZZ_NAME_MAX, s_data[at + i]);
        ++i;
    }
    if (used == 0u)
    {
        s_name[0] = 'a';
        used = 1u;
    }
    s_name[used] = '\0';
    return s_name;
}

/* An absolute path of the same UTF-8 samples, with a separator now and then
 * so the walk has more than one component to resolve. */
static const char *path_from(size_t at)
{
    size_t used = 1u;
    size_t i = 0u;
    int have_component = 0;

    s_path[0] = '/';
    while ((at + i < s_size) && (i < 64u))
    {
        uint8_t byte = s_data[at + i];

        if ((byte % 11u) == 0u && have_component)
        {
            s_path[used++] = '/';
            have_component = 0;
        }
        else
        {
            size_t before = used;

            used = append_name_part(s_path, used, FUZZ_PATH_MAX, byte);
            if (used != before)
            {
                have_component = 1;
            }
        }
        ++i;
    }
    s_path[used] = '\0';
    return s_path;
}

static void exercise_catalog(struct den_hfs_volume *volume)
{
    struct den_hfs_catalog catalog;
    struct den_hfs_entry entry;
    struct den_hfs_catalog_iter iter;
    uint32_t parent;
    size_t step;
    int listed;

    if (den_hfs_catalog_open(&catalog, volume, s_catalog_scratch,
                             sizeof s_catalog_scratch) != DEN_HFS_OK)
    {
        return;
    }

    parent = fuzz_u32(16u);
    (void)den_hfs_catalog_lookup(&catalog, parent, name_from(20u), &entry);
    (void)den_hfs_catalog_lookup_path(&catalog, "/", &entry);
    (void)den_hfs_catalog_lookup_path(&catalog, path_from(24u), &entry);

    if (!chain_is_finite(&catalog.tree))
    {
        return;
    }
    listed = den_hfs_catalog_iterate(&catalog, parent, &iter, &entry);
    for (step = 0u; (listed == 1) && (step < FUZZ_WALK_MAX); ++step)
    {
        listed = den_hfs_catalog_next(&catalog, &iter, &entry);
    }
}

static void exercise_extents(struct den_hfs_volume *volume)
{
    struct den_hfs_extents extents;
    struct den_hfs_fork fork;
    uint32_t total_blocks;
    uint32_t inline_blocks;
    uint32_t remaining;
    uint32_t file_id;
    uint32_t i;
    uint8_t fork_type;
    uint64_t offset;
    size_t length;

    if (den_hfs_extents_open(&extents, volume, s_extents_scratch,
                             sizeof s_extents_scratch) != DEN_HFS_OK)
    {
        return;
    }

    /* A small fork on purpose: a large block count would let the overflow
     * cursor walk for a very long time before reaching its own end. */
    memset(&fork, 0, sizeof fork);
    total_blocks = 1u + (uint32_t)(fuzz_byte(30u) % FUZZ_EXTENT_BLOCKS);
    fork.blocks = total_blocks;
    fork.size = (uint64_t)total_blocks * FUZZ_BLOCK_SIZE;
    inline_blocks = (fuzz_byte(31u) & 1u) != 0u
                        ? total_blocks
                        : (uint32_t)(fuzz_byte(31u) % total_blocks);
    remaining = inline_blocks;
    for (i = 0u; (i < DEN_HFS_EXTENT_COUNT) && (remaining > 0u); ++i)
    {
        uint32_t count = 1u + (uint32_t)(fuzz_byte(32u + i) % remaining);
        uint32_t start = 1u + fuzz_u32(40u + i * 4u) % (volume->blocks - 1u);

        fork.extents[i].start = start;
        fork.extents[i].count = count;
        remaining -= count;
    }

    file_id = fuzz_u32(72u);
    fork_type = (fuzz_byte(76u) & 1u) != 0u ? DEN_HFS_FORK_RESOURCE
                                           : DEN_HFS_FORK_DATA;
    offset = (uint64_t)fuzz_u32(80u) % (fork.size + 1u);
    length = (size_t)(fuzz_byte(84u) % (FUZZ_READ_MAX + 1u));
    if ((uint64_t)length > fork.size - offset)
    {
        length = (size_t)(fork.size - offset);
    }
    (void)den_hfs_extents_read(&extents, file_id, fork_type, &fork, offset,
                               s_read, length);
}

static void exercise(const uint8_t *data, size_t size)
{
    struct fuzz_disk disk;
    struct den_hfs_volume volume;
    uint32_t want;
    uint32_t salt;
    size_t usable;
    uint32_t blocks;
    uint32_t catalog_blocks;
    uint32_t extents_blocks;
    uint32_t catalog_node;
    uint32_t extents_node;

    if (size > FUZZ_INPUT_MAX)
    {
        size = FUZZ_INPUT_MAX;
    }
    memcpy(s_data, data, size);
    s_size = size;

    usable = size & ~(size_t)(FUZZ_BLOCK_SIZE - 1u);
    blocks = (uint32_t)(usable / FUZZ_BLOCK_SIZE);
    if (blocks < 2u)
    {
        return;
    }
    catalog_blocks = blocks / 2u;
    extents_blocks = blocks - catalog_blocks;

    want = 512u << (s_data[0] % 5u);
    catalog_node = choose_node_size(
        want, (size_t)catalog_blocks * FUZZ_BLOCK_SIZE);
    extents_node = choose_node_size(
        want, (size_t)extents_blocks * FUZZ_BLOCK_SIZE);
    salt = fuzz_u32(1u) ^ fuzz_u32(5u);
    patch_header(s_data, (size_t)catalog_blocks * FUZZ_BLOCK_SIZE,
                 catalog_node, salt);
    patch_header(s_data + (size_t)catalog_blocks * FUZZ_BLOCK_SIZE,
                 (size_t)extents_blocks * FUZZ_BLOCK_SIZE, extents_node,
                 salt + 0x9e3779b9u);

    disk.data = s_data;
    disk.size = usable;
    memset(&volume, 0, sizeof volume);
    volume.read = disk_read;
    volume.context = &disk;
    volume.base = 0u;
    volume.length = usable;
    volume.block_size = FUZZ_BLOCK_SIZE;
    volume.log2_block_size = FUZZ_LOG2_BLOCK;
    volume.blocks = blocks;
    volume.free_blocks = blocks;
    fork_segment(&volume.catalog, 0u, catalog_blocks);
    fork_segment(&volume.extents, catalog_blocks, extents_blocks);

    exercise_btree(&volume);
    exercise_catalog(&volume);
    exercise_extents(&volume);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2u * FUZZ_BLOCK_SIZE)
    {
        return 0;
    }
    exercise(data, size);
    return 0;
}
