/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The catalog: find one name under one directory, or list a directory.
 *
 * §11.3 decides how a name is compared, and it decides it here rather than in
 * the caller: a name is decoded to UTF-16, decomposed to the form HFS+ stores,
 * and compared with Apple's FastUnicodeCompare over the generated table. A
 * reader that compared bytes would fail on exactly the libraries people have —
 * an accent typed composed on one Mac and stored decomposed by the filesystem.
 */
#ifndef DEN_HFS_CATALOG_H
#define DEN_HFS_CATALOG_H

#include "den_hfs_btree.h"
#include "den_hfs_volume.h"

#include <stddef.h>
#include <stdint.h>

#define DEN_HFS_NAME_UTF8_MAX 1024u
#define DEN_HFS_ROOT_CNID 2u
/* The root folder's own record is keyed on this parent id, not on itself. */
#define DEN_HFS_ROOT_PARENT 1u

/* Directory record types, as they appear in the catalog. */
#define DEN_HFS_RECORD_FOLDER 1u
#define DEN_HFS_RECORD_FILE 2u
#define DEN_HFS_RECORD_FOLDER_THREAD 3u
#define DEN_HFS_RECORD_FILE_THREAD 4u

struct den_hfs_entry {
    uint32_t id;
    /* The directory the record's key names. A thread record's own parent is
     * `thread_parent` instead: it is a record about a CNID, not an entry. */
    uint32_t parent;
    uint32_t thread_parent;
    uint16_t kind;
    uint16_t mode;
    uint16_t flags;
    uint32_t create_date;
    uint32_t content_modify_date;
    uint8_t is_directory;
    uint8_t name_escaped;
    struct den_hfs_fork data;
    struct den_hfs_fork resource;
    char name[DEN_HFS_NAME_UTF8_MAX];
};

struct den_hfs_catalog {
    struct den_hfs_btree tree;
};

struct den_hfs_catalog_iter {
    uint32_t parent;
    struct den_hfs_btree_iter leaf;
};

int den_hfs_catalog_open(struct den_hfs_catalog *catalog,
                         const struct den_hfs_volume *volume, void *scratch,
                         size_t scratch_size);

/*
 * Look up one name under one directory. `name` is UTF-8; it is encoded and
 * decomposed before the key is built, so composed input finds a decomposed
 * entry. A name that is not valid UTF-8, or that is empty, is refused.
 */
int den_hfs_catalog_lookup(struct den_hfs_catalog *catalog, uint32_t parent,
                           const char *name, struct den_hfs_entry *entry);

/* Absolute path from the root: "/Music/Album/track.flac". */
int den_hfs_catalog_lookup_path(struct den_hfs_catalog *catalog,
                                const char *path, struct den_hfs_entry *entry);

/* First entry of a directory: 1 with an entry, 0 when it is empty. */
int den_hfs_catalog_iterate(struct den_hfs_catalog *catalog, uint32_t parent,
                            struct den_hfs_catalog_iter *iter,
                            struct den_hfs_entry *entry);

/* Next entry of the same directory. 0 at the end. */
int den_hfs_catalog_next(struct den_hfs_catalog *catalog,
                         struct den_hfs_catalog_iter *iter,
                         struct den_hfs_entry *entry);

/* Decode one catalog record; exposed because §14.9 tests it directly. */
int den_hfs_catalog_entry(const struct den_hfs_volume *volume,
                          const uint8_t *key, size_t key_length,
                          const uint8_t *data, size_t data_length,
                          struct den_hfs_entry *entry);

#endif
