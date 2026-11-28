/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The HFS+ B-tree, read only.
 *
 * §9.9 and §11.3 both end up here: the catalog, the extents overflow file and
 * the attributes file are one node format with three key orders. So the walk is
 * generic and the *order* is a callback — the catalog supplies §11.3's
 * FastUnicodeCompare over the carried table, the extents file supplies the
 * four-field numeric order.
 *
 * One node is cached in the caller's scratch. Not two: a descent re-reads each
 * level, and on a spinning disk that is sequential enough to be free, while a
 * second 8 KiB buffer in the caller's arena is not (§12.10).
 */
#ifndef DEN_HFS_BTREE_H
#define DEN_HFS_BTREE_H

#include "den_hfs_volume.h"

#include <stddef.h>
#include <stdint.h>

/* Node kinds, as they appear in BTNodeDescriptor.kind. */
#define DEN_HFS_NODE_LEAF ((int8_t)-1)
#define DEN_HFS_NODE_INDEX ((int8_t)0)
#define DEN_HFS_NODE_HEADER ((int8_t)1)
#define DEN_HFS_NODE_MAP ((int8_t)2)

#define DEN_HFS_BTREE_HEADER_MAX 106u

struct den_hfs_btree_header {
    uint16_t depth;
    uint32_t root_node;
    uint32_t leaf_records;
    uint32_t first_leaf_node;
    uint32_t last_leaf_node;
    uint16_t node_size;
    uint16_t max_key_length;
    uint32_t total_nodes;
    uint32_t free_nodes;
    uint32_t attributes;
    uint8_t key_compare_type;
};

/*
 * A record borrowed from the node buffer. Both pointers are valid until the
 * next call that touches this tree; a caller that keeps anything copies it.
 */
struct den_hfs_btree_record {
    const uint8_t *key;
    size_t key_length;
    const uint8_t *data;
    size_t data_length;
    uint32_t node;
    uint16_t index;
};

/*
 * Is this key well formed? Called before any compare, on the search key once
 * and on every stored key it is compared with. A comparator that cannot parse
 * a key must never answer "equal": "equal" is how a walk reports a record it
 * understands, and a malformed key is a refusal (§14.9's malformed cases), not
 * a match. Return DEN_HFS_OK or the error the find should return.
 */
typedef int (*den_hfs_key_validate_fn)(const uint8_t *key, size_t key_length);

/*
 * Order of one tree. `search` is the key being looked for, `stored` the key on
 * disk; the result is negative when the search key sorts first. Both lengths
 * exclude the on-disk key-length field.
 */
typedef int (*den_hfs_key_compare_fn)(void *context, const uint8_t *search,
                                      size_t search_length,
                                      const uint8_t *stored,
                                      size_t stored_length);

struct den_hfs_btree {
    const struct den_hfs_volume *volume;
    struct den_hfs_fork fork;
    uint8_t *node;
    uint32_t node_size;
    uint32_t node_number;
    uint8_t node_valid;
    struct den_hfs_btree_header header;
};

struct den_hfs_btree_iter {
    uint32_t node;
    uint16_t index;
};

/*
 * Open a tree whose fork is fully inline. `scratch` must hold at least one
 * node and must outlive the tree.
 */
int den_hfs_btree_open(struct den_hfs_btree *tree,
                       const struct den_hfs_volume *volume,
                       const struct den_hfs_fork *fork, void *scratch,
                       size_t scratch_size);

/*
 * Find the first record that does not sort before `key`. Returns 1 and fills
 * `record` when the order says equal, 0 when the record is the next one up
 * (still filled, so a caller can iterate from here), or a negative error.
 *
 * `validate` may be NULL, and then no shape is checked. `compare` is never
 * called with a key `validate` refused, and is never called at all when the
 * search key itself is refused.
 */
int den_hfs_btree_find(struct den_hfs_btree *tree, const uint8_t *key,
                       size_t key_length, den_hfs_key_validate_fn validate,
                       den_hfs_key_compare_fn compare, void *context,
                       struct den_hfs_btree_record *record);

/* First record of the first leaf, for a full pass. */
int den_hfs_btree_first(struct den_hfs_btree *tree,
                        struct den_hfs_btree_iter *iter,
                        struct den_hfs_btree_record *record);

/* Next record in key order, following the leaf chain. 0 at the end. */
int den_hfs_btree_next(struct den_hfs_btree *tree,
                       struct den_hfs_btree_iter *iter,
                       struct den_hfs_btree_record *record);

/* Exposed for the tests: read node `number` and describe it. */
int den_hfs_btree_node_read(struct den_hfs_btree *tree, uint32_t number);
uint16_t den_hfs_btree_node_count(const struct den_hfs_btree *tree);

#endif
