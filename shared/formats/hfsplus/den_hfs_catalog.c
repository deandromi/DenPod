/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "den_hfs_catalog.h"

#include "den_hfs_unicode.h"

#include <string.h>

#define CATALOG_KEY_MIN 6u
/*
 * Offsets inside a catalog record. A file record is 248 bytes and a folder
 * record 88: permissions are 16 bytes, Macintosh userInfo 16, and the extended
 * Finder info is 16 as well — the 32-byte block is the *volume* header's finder
 * info, not a catalog record's, which is the mistake that reads a fork out of
 * the middle of a name.
 */
#define FILE_RECORD_DATA_FORK 88u
#define FILE_RECORD_RESOURCE_FORK 168u

struct catalog_key {
    uint32_t parent;
    uint16_t units;
    const uint8_t *name; /* UTF-16BE, `units` code units */
};

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static int parse_key(const uint8_t *key, size_t key_length,
                     struct catalog_key *out)
{
    if (key == NULL || key_length < CATALOG_KEY_MIN)
        return DEN_HFS_ERR_FORMAT;
    out->parent = be32(key);
    out->units = be16(key + 4);
    if ((size_t)out->units * 2u + CATALOG_KEY_MIN > key_length)
        return DEN_HFS_ERR_FORMAT;
    out->name = key + CATALOG_KEY_MIN;
    return DEN_HFS_OK;
}

/*
 * The catalog's order (§11.3): parent id, then the name under
 * FastUnicodeCompare, then the shorter name first when that calls them equal.
 * The last clause makes the order total, which is what a binary search needs.
 */
static int compare_catalog_key(void *context, const uint8_t *search,
                               size_t search_length, const uint8_t *stored,
                               size_t stored_length)
{
    (void)context;
    struct catalog_key a;
    struct catalog_key b;

    if (parse_key(search, search_length, &a) != DEN_HFS_OK ||
        parse_key(stored, stored_length, &b) != DEN_HFS_OK)
        return 0;

    if (a.parent != b.parent)
        return a.parent < b.parent ? -1 : 1;

    int order = den_hfs_fast_unicode_compare(a.name, a.units, b.name, b.units);
    if (order != 0)
        return order;
    if (a.units == b.units)
        return 0;
    return a.units < b.units ? -1 : 1;
}

int den_hfs_catalog_open(struct den_hfs_catalog *catalog,
                         const struct den_hfs_volume *volume, void *scratch,
                         size_t scratch_size)
{
    if (catalog == NULL || volume == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    memset(catalog, 0, sizeof(*catalog));
    return den_hfs_btree_open(&catalog->tree, volume, &volume->catalog, scratch,
                              scratch_size);
}

int den_hfs_catalog_entry(const struct den_hfs_volume *volume,
                          const uint8_t *key, size_t key_length,
                          const uint8_t *data, size_t data_length,
                          struct den_hfs_entry *entry)
{
    if (volume == NULL || key == NULL || data == NULL || entry == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    struct catalog_key parsed;
    int rc = parse_key(key, key_length, &parsed);
    if (rc != DEN_HFS_OK)
        return rc;
    if (data_length < 10u)
        return DEN_HFS_ERR_FORMAT;

    memset(entry, 0, sizeof(*entry));
    entry->kind = be16(data);
    entry->flags = be16(data + 2);
    entry->parent = parsed.parent;
    entry->id = be32(data + 8);
    if (data_length >= 20u) {
        entry->create_date = be32(data + 12);
        entry->content_modify_date = be32(data + 16);
    }

    if (entry->kind == DEN_HFS_RECORD_FOLDER ||
        entry->kind == DEN_HFS_RECORD_FILE) {
        rc = den_hfs_utf16be_to_utf8_escaped(parsed.name, parsed.units,
                                             entry->name, sizeof(entry->name));
        if (rc != DEN_HFS_OK)
            return rc;
        /* A name the escaping path had to rewrite is marked, so a caller can
         * say so instead of pretending it read the on-disk name. */
        entry->name_escaped = (uint8_t)(
            den_hfs_utf16be_to_utf8(parsed.name, parsed.units, entry->name,
                                    sizeof(entry->name)) != DEN_HFS_OK);
    }

    if (entry->kind == DEN_HFS_RECORD_FOLDER) {
        entry->is_directory = 1;
        if (data_length < 88u)
            return DEN_HFS_ERR_FORMAT;
        entry->mode = be16(data + 42);
        return DEN_HFS_OK;
    }

    if (entry->kind == DEN_HFS_RECORD_FILE) {
        if (data_length < FILE_RECORD_RESOURCE_FORK + 80u)
            return DEN_HFS_ERR_FORMAT;
        entry->mode = be16(data + 42);
        rc = den_hfs_fork_decode(volume, data + FILE_RECORD_DATA_FORK,
                                 &entry->data);
        if (rc != DEN_HFS_OK)
            return rc;
        return den_hfs_fork_decode(volume, data + FILE_RECORD_RESOURCE_FORK,
                                   &entry->resource);
    }

    /* A thread record carries the parent of its CNID at data + 4, which is the
     * one thing a CNID needs and the catalog cannot otherwise answer. */
    if (entry->kind == DEN_HFS_RECORD_FOLDER_THREAD ||
        entry->kind == DEN_HFS_RECORD_FILE_THREAD) {
        entry->thread_parent = be32(data + 4);
        entry->is_directory =
            (uint8_t)(entry->kind == DEN_HFS_RECORD_FOLDER_THREAD);
    }
    return DEN_HFS_OK;
}

static int build_key(uint8_t *key, size_t capacity, uint32_t parent,
                     const uint8_t *units, size_t unit_count,
                     size_t *key_length)
{
    if (unit_count > 255u || CATALOG_KEY_MIN + unit_count * 2u > capacity)
        return DEN_HFS_ERR_NAME_INVALID;

    key[0] = (uint8_t)(parent >> 24);
    key[1] = (uint8_t)(parent >> 16);
    key[2] = (uint8_t)(parent >> 8);
    key[3] = (uint8_t)parent;
    key[4] = (uint8_t)(unit_count >> 8);
    key[5] = (uint8_t)unit_count;
    if (unit_count != 0)
        memcpy(key + CATALOG_KEY_MIN, units, unit_count * 2u);
    *key_length = CATALOG_KEY_MIN + unit_count * 2u;
    return DEN_HFS_OK;
}

/*
 * A UTF-8 name to the units the catalog stores: UTF-16BE, decomposed the way
 * macOS decomposes before writing the key. Comparing anything else is the bug
 * §11.3 exists to prevent.
 */
static int name_units(const char *name, uint8_t *units, size_t capacity,
                      size_t *unit_count)
{
    uint16_t raw[256];
    size_t raw_units = 0;

    size_t length = strlen(name);
    if (length == 0 || length > DEN_HFS_NAME_UTF8_MAX)
        return DEN_HFS_ERR_NAME_INVALID;

    int rc = den_hfs_utf8_to_utf16be(name, length, (uint8_t *)raw, sizeof(raw),
                                     &raw_units);
    if (rc != DEN_HFS_OK)
        return rc;

    return den_hfs_unicode_normalize_name((const uint8_t *)raw, raw_units,
                                          units, capacity, unit_count);
}

int den_hfs_catalog_lookup(struct den_hfs_catalog *catalog, uint32_t parent,
                           const char *name, struct den_hfs_entry *entry)
{
    if (catalog == NULL || name == NULL || entry == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    uint8_t units[512];
    size_t unit_count = 0;
    int rc = name_units(name, units, sizeof(units), &unit_count);
    if (rc != DEN_HFS_OK)
        return rc;

    uint8_t key[CATALOG_KEY_MIN + 512];
    size_t key_length = 0;
    rc = build_key(key, sizeof(key), parent, units, unit_count, &key_length);
    if (rc != DEN_HFS_OK)
        return rc;

    struct den_hfs_btree_record record;
    rc = den_hfs_btree_find(&catalog->tree, key, key_length,
                            compare_catalog_key, NULL, &record);
    if (rc < 0)
        return rc;
    if (rc == 0)
        return DEN_HFS_ERR_NOT_FOUND;

    return den_hfs_catalog_entry(catalog->tree.volume, record.key,
                                 record.key_length, record.data,
                                 record.data_length, entry);
}

int den_hfs_catalog_lookup_path(struct den_hfs_catalog *catalog,
                                const char *path, struct den_hfs_entry *entry)
{
    if (catalog == NULL || path == NULL || entry == NULL)
        return DEN_HFS_ERR_ARGUMENT;
    if (path[0] != '/')
        return DEN_HFS_ERR_ARGUMENT;

    uint32_t parent = DEN_HFS_ROOT_CNID;
    const char *at = path + 1;

    if (*at == '\0') {
        /*
         * The root folder's record is keyed on parent id 1 and *the volume's
         * name*, which the catalog does not otherwise repeat — so it is taken as
         * the first record of the catalog and checked to be the folder whose
         * CNID is 2, rather than by guessing a key.
         */
        struct den_hfs_btree_iter iter;
        struct den_hfs_btree_record record;
        int rc = den_hfs_btree_first(&catalog->tree, &iter, &record);
        if (rc != DEN_HFS_OK)
            return rc;
        rc = den_hfs_catalog_entry(catalog->tree.volume, record.key,
                                   record.key_length, record.data,
                                   record.data_length, entry);
        if (rc != DEN_HFS_OK)
            return rc;
        if (entry->id != DEN_HFS_ROOT_CNID ||
            entry->kind != DEN_HFS_RECORD_FOLDER)
            return DEN_HFS_ERR_FORMAT;
        return DEN_HFS_OK;
    }

    while (*at != '\0') {
        const char *slash = strchr(at, '/');
        size_t length = slash == NULL ? strlen(at) : (size_t)(slash - at);
        if (length == 0 || length >= DEN_HFS_NAME_UTF8_MAX)
            return DEN_HFS_ERR_NAME_INVALID;

        char component[DEN_HFS_NAME_UTF8_MAX];
        memcpy(component, at, length);
        component[length] = '\0';

        int rc = den_hfs_catalog_lookup(catalog, parent, component, entry);
        if (rc != DEN_HFS_OK)
            return rc;

        if (slash == NULL)
            return DEN_HFS_OK;
        if (entry->is_directory == 0)
            return DEN_HFS_ERR_NOT_DIR;
        parent = entry->id;
        at = slash + 1;
    }

    return DEN_HFS_OK;
}

/*
 * Position at the first record of a directory. The empty name sorts before
 * every real name under the same parent, so it is the lower bound of the
 * directory's range — no scan, one descent.
 */
int den_hfs_catalog_iterate(struct den_hfs_catalog *catalog, uint32_t parent,
                            struct den_hfs_catalog_iter *iter,
                            struct den_hfs_entry *entry)
{
    if (catalog == NULL || iter == NULL || entry == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    uint8_t key[CATALOG_KEY_MIN];
    size_t key_length = 0;
    int rc = build_key(key, sizeof(key), parent, NULL, 0, &key_length);
    if (rc != DEN_HFS_OK)
        return rc;

    struct den_hfs_btree_record record;
    rc = den_hfs_btree_find(&catalog->tree, key, key_length,
                            compare_catalog_key, NULL, &record);
    if (rc < 0)
        return rc;

    iter->parent = parent;
    iter->leaf.node = record.node;
    iter->leaf.index = record.index;

    /*
     * The lowest key in a directory's range is the directory's own thread
     * record, keyed (CNID, empty name) — a record about the directory, not an
     * entry in it. It sorts first because HFS+ forbids a child named "".
     * den_hfs_catalog_next() skips the same record type for the same reason.
     */
    for (;;) {
        rc = den_hfs_catalog_entry(catalog->tree.volume, record.key,
                                   record.key_length, record.data,
                                   record.data_length, entry);
        if (rc != DEN_HFS_OK)
            return rc;
        if (entry->parent != parent)
            return 0;
        if (entry->kind == DEN_HFS_RECORD_FOLDER ||
            entry->kind == DEN_HFS_RECORD_FILE)
            return 1;
        rc = den_hfs_btree_next(&catalog->tree, &iter->leaf, &record);
        if (rc != DEN_HFS_OK)
            return rc == DEN_HFS_ERR_NOT_FOUND ? 0 : rc;
    }
}

int den_hfs_catalog_next(struct den_hfs_catalog *catalog,
                         struct den_hfs_catalog_iter *iter,
                         struct den_hfs_entry *entry)
{
    if (catalog == NULL || iter == NULL || entry == NULL)
        return DEN_HFS_ERR_ARGUMENT;

    struct den_hfs_btree_record record;
    int rc = den_hfs_btree_next(&catalog->tree, &iter->leaf, &record);
    if (rc != DEN_HFS_OK)
        return rc == DEN_HFS_ERR_NOT_FOUND ? 0 : rc;

    for (;;) {
        rc = den_hfs_catalog_entry(catalog->tree.volume, record.key,
                                   record.key_length, record.data,
                                   record.data_length, entry);
        if (rc != DEN_HFS_OK)
            return rc;
        if (entry->parent != iter->parent)
            return 0;
        if (entry->kind == DEN_HFS_RECORD_FOLDER ||
            entry->kind == DEN_HFS_RECORD_FILE)
            return 1;
        rc = den_hfs_btree_next(&catalog->tree, &iter->leaf, &record);
        if (rc != DEN_HFS_OK)
            return rc == DEN_HFS_ERR_NOT_FOUND ? 0 : rc;
    }
}
