/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The B-tree walk: one descent, one binary search per level, one node buffer.
 *
 * Every length here comes off the disk, so every length is checked against the
 * node it was read from before it is used. A malformed image is one of §14.9's
 * cases, not an afterthought: the reader must say "no" rather than walk off a
 * node.
 */
#include "den_hfs_btree.h"


static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static int8_t node_kind(const uint8_t *node)
{
    return (int8_t)node[8];
}

static uint8_t node_height(const uint8_t *node)
{
    return node[9];
}

static uint16_t node_records(const uint8_t *node)
{
    return be16(node + 10);
}

static uint32_t node_next(const uint8_t *node)
{
    return be32(node);
}

/*
 * The offset table grows backwards from the end of the node: entry i is the
 * start of record i, and entry numRecords is where free space begins.
 */
static int record_offset(const struct den_hfs_btree *tree, uint16_t index,
                         uint16_t *out)
{
    uint16_t count = node_records(tree->node);
    if (index > count)
        return DEN_HFS_ERR_FORMAT;
    size_t at = tree->node_size - (size_t)(index + 1) * 2u;
    if (at + 2 > tree->node_size || at < 14)
        return DEN_HFS_ERR_FORMAT;
    uint16_t offset = be16(tree->node + at);
    if (offset < 14 || offset >= tree->node_size)
        return DEN_HFS_ERR_FORMAT;
    *out = offset;
    return DEN_HFS_OK;
}

static int record_at(struct den_hfs_btree *tree, uint16_t index,
                     struct den_hfs_btree_record *record)
{
    uint16_t start = 0;
    uint16_t end = 0;
    int rc = record_offset(tree, index, &start);
    if (rc != DEN_HFS_OK)
        return rc;
    rc = record_offset(tree, (uint16_t)(index + 1), &end);
    if (rc != DEN_HFS_OK)
        return rc;
    if (end < start || (size_t)(end - start) < 2u)
        return DEN_HFS_ERR_FORMAT;

    size_t available = (size_t)(end - start);
    const uint8_t *at = tree->node + start;
    size_t key_length = be16(at);
    if (key_length + 2u > available)
        return DEN_HFS_ERR_FORMAT;

    record->key = at + 2;
    record->key_length = key_length;
    record->node = tree->node_number;
    record->index = index;

    /* The data begins after the key, padded to an even boundary. */
    size_t data_at = 2u + key_length + (key_length & 1u);
    if (data_at > available) {
        record->data = at + available;
        record->data_length = 0;
        return DEN_HFS_OK;
    }
    record->data = at + data_at;
    record->data_length = available - data_at;
    return DEN_HFS_OK;
}

uint16_t den_hfs_btree_node_count(const struct den_hfs_btree *tree)
{
    if (tree == NULL || tree->node == NULL || tree->node_valid == 0)
        return 0;
    return node_records(tree->node);
}

int den_hfs_btree_node_read(struct den_hfs_btree *tree, uint32_t number)
{
    if (tree == NULL || tree->node == NULL || tree->volume == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    /* total_nodes is zero until the header node has been read, and reading the
     * header node is itself a node read — so the bound applies only after. */
    if (tree->header.total_nodes != 0 && number >= tree->header.total_nodes)
        return DEN_HFS_ERR_FORMAT;
    if (tree->node_valid != 0 && tree->node_number == number)
        return DEN_HFS_OK;

    uint64_t offset = (uint64_t)number * tree->node_size;
    if (offset > tree->fork.size ||
        (uint64_t)tree->node_size > tree->fork.size - offset)
        return DEN_HFS_ERR_FORMAT;

    /*
     * Nothing is the cached node until the node has described itself. The old
     * order set node_number/node_valid straight after the read and then refused
     * the counts, so a malformed node remained the cached node and the next
     * node_count() answered with its garbage — the state §12.15's fail-closed
     * rule exists to prevent.
     */
    tree->node_valid = 0;
    int rc = den_hfs_fork_read(tree->volume, &tree->fork, offset, tree->node,
                               tree->node_size);
    if (rc != DEN_HFS_OK)
        return rc;

    uint16_t count = node_records(tree->node);
    uint16_t height = node_height(tree->node);
    if (count > (tree->node_size - 14u) / 6u)
        return DEN_HFS_ERR_FORMAT;
    if (height > 16u)
        return DEN_HFS_ERR_FORMAT;

    tree->node_number = number;
    tree->node_valid = 1;
    return DEN_HFS_OK;
}

int den_hfs_btree_open(struct den_hfs_btree *tree,
                       const struct den_hfs_volume *volume,
                       const struct den_hfs_fork *fork, void *scratch,
                       size_t scratch_size)
{
    if (tree == NULL || volume == NULL || fork == NULL || scratch == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    /*
     * The header node is read at 512 bytes before its own node size can be
     * known, so a scratch buffer smaller than that is refused here — before the
     * read, not after it. The old check compared the declared node size with
     * the buffer after that first 512-byte read had already filled the caller's
     * shorter buffer, which the suite passed a 256-byte array into.
     */
    if (scratch_size < 512u)
        return DEN_HFS_ERR_BUFFER;
    if (den_hfs_fork_inline_blocks(fork) != fork->blocks)
        return DEN_HFS_ERR_UNSUPPORTED;

    *tree = (struct den_hfs_btree){ 0 };
    tree->volume = volume;
    tree->fork = *fork;
    tree->node = scratch;

    /*
     * The node size is the first thing that has to be believed, and it has to
     * be believed before the header node can be read — so it is read at 512
     * bytes and the header node is re-read once the size is known.
     */
    uint16_t node_size = 512;
    int rc = den_hfs_fork_read(volume, &tree->fork, 0, tree->node, node_size);
    if (rc != DEN_HFS_OK)
        return rc;
    if (node_kind(tree->node) != DEN_HFS_NODE_HEADER ||
        node_records(tree->node) < 1)
        return DEN_HFS_ERR_FORMAT;

    const uint8_t *header = tree->node + 14;
    node_size = be16(header + 18);
    if (node_size < 512u || node_size > DEN_HFS_MAX_NODE_SIZE ||
        (node_size & (uint16_t)(node_size - 1u)) != 0)
        return DEN_HFS_ERR_FORMAT;
    if ((size_t)node_size > scratch_size)
        return DEN_HFS_ERR_BUFFER;

    tree->node_size = node_size;
    tree->node_valid = 0;
    rc = den_hfs_btree_node_read(tree, 0);
    if (rc != DEN_HFS_OK)
        return rc;

    header = tree->node + 14;
    tree->header.depth = be16(header);
    tree->header.root_node = be32(header + 2);
    tree->header.leaf_records = be32(header + 6);
    tree->header.first_leaf_node = be32(header + 10);
    tree->header.last_leaf_node = be32(header + 14);
    tree->header.node_size = be16(header + 18);
    tree->header.max_key_length = be16(header + 20);
    tree->header.total_nodes = be32(header + 22);
    tree->header.free_nodes = be32(header + 26);
    tree->header.key_compare_type = header[37];
    tree->header.attributes = be32(header + 38);

    if (tree->header.total_nodes == 0)
        return DEN_HFS_ERR_FORMAT;
    /* An empty tree — the extents-overflow file of a volume with no fragmented
     * file — has no root and no records, and that is a valid state, not a
     * malformed node. Anything else without a root is broken. */
    if (tree->header.root_node == 0 &&
        tree->header.leaf_records != 0)
        return DEN_HFS_ERR_FORMAT;
    if (tree->header.root_node >= tree->header.total_nodes)
        return DEN_HFS_ERR_FORMAT;
    if (tree->header.depth > 16)
        return DEN_HFS_ERR_FORMAT;
    if ((uint64_t)tree->header.total_nodes * node_size > tree->fork.size)
        return DEN_HFS_ERR_FORMAT;
    return DEN_HFS_OK;
}

/*
 * A stored key is compared only once it has parsed. The comparator may return
 * any order for two well-formed keys, and 0 only when the two really are the
 * same record; "equal" is how find() reports a match, so a key the tree's own
 * order cannot parse never reaches it. That is why the shape is checked before
 * every compare and not inside the comparator.
 */
static int compare_stored(den_hfs_key_validate_fn validate,
                          den_hfs_key_compare_fn compare, void *context,
                          const uint8_t *search, size_t search_length,
                          const struct den_hfs_btree_record *record,
                          int *order)
{
    int rc = validate != NULL ? validate(record->key, record->key_length)
                              : DEN_HFS_OK;
    if (rc != DEN_HFS_OK)
        return rc;
    *order = compare(context, search, search_length, record->key,
                     record->key_length);
    return DEN_HFS_OK;
}

/*
 * Descend to the leaf that would hold `key`.
 *
 * In an index node the child is the last record whose key does not sort after
 * the search key; record 0 is the floor, because its key is the lowest in the
 * subtree. In a leaf the same rule gives the first record that is not smaller:
 * that is the record being looked for, or the one where it would be.
 */
static int descend(struct den_hfs_btree *tree, const uint8_t *key,
                   size_t key_length, den_hfs_key_validate_fn validate,
                   den_hfs_key_compare_fn compare, void *context,
                   struct den_hfs_btree_record *record)
{
    uint32_t node = tree->header.root_node;

    for (unsigned int level = 0; level <= 16u; ++level) {
        int rc = den_hfs_btree_node_read(tree, node);
        if (rc != DEN_HFS_OK)
            return rc;

        uint16_t count = node_records(tree->node);
        int8_t kind = node_kind(tree->node);
        if (kind != DEN_HFS_NODE_LEAF && kind != DEN_HFS_NODE_INDEX)
            return DEN_HFS_ERR_FORMAT;

        if (kind == DEN_HFS_NODE_LEAF) {
            if (count == 0)
                return DEN_HFS_ERR_NOT_FOUND;
            uint16_t low = 0;
            uint16_t high = count;
            while (low < high) {
                uint16_t mid = (uint16_t)(low + ((high - low) / 2));
                int order = 0;
                rc = record_at(tree, mid, record);
                if (rc != DEN_HFS_OK)
                    return rc;
                rc = compare_stored(validate, compare, context, key,
                                    key_length, record, &order);
                if (rc != DEN_HFS_OK)
                    return rc;
                if (order > 0)
                    low = (uint16_t)(mid + 1u);
                else
                    high = mid;
            }
            if (low >= count)
                return DEN_HFS_ERR_NOT_FOUND;
            rc = record_at(tree, low, record);
            if (rc != DEN_HFS_OK)
                return rc;
            {
                int order = 0;
                rc = compare_stored(validate, compare, context, key,
                                    key_length, record, &order);
                if (rc != DEN_HFS_OK)
                    return rc;
                return order == 0 ? 1 : 0;
            }
        }

        /* Index node: pick the last record at or below the search key. */
        if (count == 0)
            return DEN_HFS_ERR_FORMAT;
        uint16_t chosen = 0;
        for (uint16_t i = 0; i < count; ++i) {
            int order = 0;
            rc = record_at(tree, i, record);
            if (rc != DEN_HFS_OK)
                return rc;
            rc = compare_stored(validate, compare, context, key, key_length,
                                record, &order);
            if (rc != DEN_HFS_OK)
                return rc;
            if (order >= 0)
                chosen = i;
            else
                break;
        }
        rc = record_at(tree, chosen, record);
        if (rc != DEN_HFS_OK)
            return rc;
        if (record->data_length < 4u)
            return DEN_HFS_ERR_FORMAT;
        node = be32(record->data);
        if (node >= tree->header.total_nodes)
            return DEN_HFS_ERR_FORMAT;
    }

    return DEN_HFS_ERR_FORMAT;
}

int den_hfs_btree_find(struct den_hfs_btree *tree, const uint8_t *key,
                       size_t key_length, den_hfs_key_validate_fn validate,
                       den_hfs_key_compare_fn compare, void *context,
                       struct den_hfs_btree_record *record)
{
    if (tree == NULL || key == NULL || compare == NULL || record == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    int rc = validate != NULL ? validate(key, key_length) : DEN_HFS_OK;
    if (rc != DEN_HFS_OK)
        return rc;
    if (key_length > tree->header.max_key_length)
        return DEN_HFS_ERR_NOT_FOUND;
    if (tree->header.root_node == 0)
        return DEN_HFS_ERR_NOT_FOUND;
    return descend(tree, key, key_length, validate, compare, context, record);
}

int den_hfs_btree_first(struct den_hfs_btree *tree,
                        struct den_hfs_btree_iter *iter,
                        struct den_hfs_btree_record *record)
{
    if (tree == NULL || iter == NULL || record == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    if (tree->header.root_node == 0)
        return DEN_HFS_ERR_NOT_FOUND;

    uint32_t node = tree->header.first_leaf_node;
    if (node == 0)
        node = tree->header.root_node;

    for (unsigned int guard = 0; guard <= 16u; ++guard) {
        int rc = den_hfs_btree_node_read(tree, node);
        if (rc != DEN_HFS_OK)
            return rc;
        int8_t kind = node_kind(tree->node);
        if (kind == DEN_HFS_NODE_LEAF) {
            if (node_records(tree->node) == 0)
                return DEN_HFS_ERR_NOT_FOUND;
            iter->node = node;
            iter->index = 0;
            iter->hops = 0;
            return record_at(tree, 0, record);
        }
        if (kind != DEN_HFS_NODE_INDEX || node_records(tree->node) == 0)
            return DEN_HFS_ERR_FORMAT;
        struct den_hfs_btree_record child;
        rc = record_at(tree, 0, &child);
        if (rc != DEN_HFS_OK)
            return rc;
        if (child.data_length < 4u)
            return DEN_HFS_ERR_FORMAT;
        node = be32(child.data);
        if (node >= tree->header.total_nodes)
            return DEN_HFS_ERR_FORMAT;
    }
    return DEN_HFS_ERR_FORMAT;
}

int den_hfs_btree_next(struct den_hfs_btree *tree,
                       struct den_hfs_btree_iter *iter,
                       struct den_hfs_btree_record *record)
{
    if (tree == NULL || iter == NULL || record == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    for (unsigned int guard = 0; guard <= 64u; ++guard) {
        int rc = den_hfs_btree_node_read(tree, iter->node);
        if (rc != DEN_HFS_OK)
            return rc;

        uint16_t count = node_records(tree->node);
        if ((uint32_t)iter->index + 1u < count) {
            iter->index = (uint16_t)(iter->index + 1u);
            return record_at(tree, iter->index, record);
        }

        uint32_t next = node_next(tree->node);
        if (next == 0)
            return DEN_HFS_ERR_NOT_FOUND;
        if (next >= tree->header.total_nodes)
            return DEN_HFS_ERR_FORMAT;
        if (iter->hops >= tree->header.total_nodes)
            return DEN_HFS_ERR_FORMAT;
        iter->hops++;
        iter->node = next;
        iter->index = 0;
        /* The first record of the next leaf is the answer; the loop would
         * otherwise advance past it and lose one record per leaf. */
        rc = den_hfs_btree_node_read(tree, next);
        if (rc != DEN_HFS_OK)
            return rc;
        if (node_kind(tree->node) != DEN_HFS_NODE_LEAF ||
            node_records(tree->node) == 0)
            return DEN_HFS_ERR_FORMAT;
        return record_at(tree, 0, record);
    }
    return DEN_HFS_ERR_FORMAT;
}
