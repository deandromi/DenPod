/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The index reader of §9.9, with §12.13's two paths into one file and §11.9's
 * lazy seek region.
 *
 * The header is the format's contract (den_index.h). What this file adds is the
 * discipline: every offset off the disk is checked against the file length
 * before it is used, every read goes through one of exactly two functions, and
 * the bypass is counted separately so the suite can prove that opening a
 * 250,000-object index touches the header and the anchors and nothing else.
 *
 * The on-disk header, little-endian, of which the first 128 bytes are used:
 *
 *   0   u32 magic "DNIX"       32  u64 text offset
 *   4   u16 version            40  u64 orders offset
 *   6   u16 header bytes       48  u64 anchors offset
 *   8   u32 page bytes         56  u64 seek index offset
 *  12   u32 page shift         64  u64 seek data offset
 *  16   u32 record bytes       72  u32 seek entries
 *  20   u32 records            76  u32 flags
 *  24   u64 records offset     80  u64 records bytes
 *                              88  u64 text bytes
 *                              96  u64 orders bytes
 *                             104  u64 anchors bytes
 *                             112  u64 seek index bytes
 *                             120  u64 seek data bytes
 *
 * A record, 64 bytes: hash 8, four u32 text offsets, length, duration, track,
 * disc, year, format, bitrate, flags, two reserved, then the two grouping ids.
 */
#include "den_index.h"

#include "den_index_cache.h"

/*
 * No <string.h>: the pinned compiler is freestanding (§13.11) and has no libc
 * header to include, so the two helpers below are this module's own. They are
 * byte loops on purpose — ARMv5 faults on an unaligned word load, and the
 * offsets here are file offsets, not aligned addresses.
 */
static void clear_bytes(void *destination, size_t length)
{
    uint8_t *to = destination;
    for (size_t i = 0; i < length; ++i)
        to[i] = 0;
}

#define SEEK_ENTRY_BYTES 12u

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static int region_within(const struct den_index *index, uint64_t offset,
                         uint64_t bytes)
{
    if (offset > index->length)
        return 0;
    return bytes <= index->length - offset;
}

/* Two non-empty regions overlap when each starts before the other ends.
 * A zero-byte region overlaps nothing: an empty index parks its empty
 * regions at the file end, and that is not an overlap. Both regions have
 * already passed region_within, so neither end can wrap. */
static int regions_overlap(uint64_t first_offset, uint64_t first_bytes,
                           uint64_t second_offset, uint64_t second_bytes)
{
    if ((first_bytes == 0u) || (second_bytes == 0u))
        return 0;
    return first_offset < second_offset + second_bytes &&
           second_offset < first_offset + first_bytes;
}

int den_index_fetch(struct den_index *index, uint64_t offset, void *buffer,
                    size_t length)
{
    if (index == NULL || index->read == NULL ||
        (buffer == NULL && length != 0))
        return DEN_INDEX_ERR_ARGUMENT;
    if (!region_within(index, offset, length))
        return DEN_INDEX_ERR_RANGE;

    if (index->read(index->context, offset, buffer, length) != 0)
        return DEN_INDEX_ERR_IO;

    ++index->counters.reads;
    index->counters.bytes += length;
    return DEN_INDEX_OK;
}

int den_index_read_direct(struct den_index *index, uint64_t offset,
                          void *buffer, size_t length)
{
    int rc = den_index_fetch(index, offset, buffer, length);
    if (rc != DEN_INDEX_OK)
        return rc;

    ++index->counters.bypass_reads;
    index->counters.bypass_bytes += length;
    return DEN_INDEX_OK;
}

const struct den_index_counters *den_index_counters(const struct den_index *index)
{
    return index == NULL ? NULL : &index->counters;
}

static int parse_header(struct den_index *index, const uint8_t *header)
{
    if (le32(header) != DEN_INDEX_MAGIC)
        return DEN_INDEX_ERR_MAGIC;
    if (le16(header + 4) != DEN_INDEX_VERSION)
        return DEN_INDEX_ERR_VERSION;
    if (le16(header + 6) != DEN_INDEX_HEADER_BYTES ||
        le32(header + 8) != DEN_INDEX_PAGE_BYTES ||
        le32(header + 12) != DEN_INDEX_PAGE_SHIFT ||
        le32(header + 16) != DEN_INDEX_RECORD_BYTES)
        return DEN_INDEX_ERR_HEADER;

    index->header.records = le32(header + 20);
    index->header.records_offset = le64(header + 24);
    index->header.text_offset = le64(header + 32);
    index->header.orders_offset = le64(header + 40);
    index->header.anchors_offset = le64(header + 48);
    index->header.seek_index_offset = le64(header + 56);
    index->header.seek_data_offset = le64(header + 64);
    index->header.seek_entries = le32(header + 72);
    index->header.flags = le32(header + 76);
    index->header.records_bytes = le64(header + 80);
    index->header.text_bytes = le64(header + 88);
    index->header.orders_bytes = le64(header + 96);
    index->header.anchors_bytes = le64(header + 104);
    index->header.seek_index_bytes = le64(header + 112);
    index->header.seek_data_bytes = le64(header + 120);

    /* The claimed lengths have to agree with the counts they describe, or every
     * later bound is drawn from a number nobody checked. */
    if (index->header.records_bytes !=
        (uint64_t)index->header.records * DEN_INDEX_RECORD_BYTES)
        return DEN_INDEX_ERR_HEADER;
    if (index->header.orders_bytes !=
        (uint64_t)index->header.records * DEN_INDEX_ORDER_COUNT * 4u)
        return DEN_INDEX_ERR_HEADER;
    if (index->header.anchors_bytes != DEN_INDEX_ANCHOR_COUNT * 8u)
        return DEN_INDEX_ERR_HEADER;
    if (index->header.seek_index_bytes !=
        (uint64_t)index->header.seek_entries * SEEK_ENTRY_BYTES)
        return DEN_INDEX_ERR_HEADER;
    /*
     * One multiplication, no divide. `seek_entries` is 32 bits and the table
     * entry is 96 bytes (2^5 * 3), so the product is below 2^39 and cannot
     * overflow 64 bits; the equality is the same claim the old
     * `bytes / 96 == entries` made, and it costs no __aeabi_uldivmod (§13.9).
     */
    if ((uint64_t)index->header.seek_entries * DEN_INDEX_SEEK_TABLE_BYTES !=
        index->header.seek_data_bytes)
        return DEN_INDEX_ERR_HEADER;

    /*
     * The v1.1 directories (header bytes 128..231, all little-endian). With
     * the flag clear they are not parsed at all and stay zero, so a legacy
     * v1 file opens exactly as it did. With it set, each region's length
     * must agree with the count it describes before any bound is drawn.
     */
    index->header.artist_count = 0u;
    index->header.album_count = 0u;
    clear_bytes(index->header.format_counts, sizeof(index->header.format_counts));
    index->header.artist_dir_offset = 0u;
    index->header.artist_dir_bytes = 0u;
    index->header.album_dir_offset = 0u;
    index->header.album_dir_bytes = 0u;
    index->header.artist_albums_offset = 0u;
    index->header.artist_albums_bytes = 0u;
    index->header.hash_index_offset = 0u;
    index->header.hash_index_bytes = 0u;
    if ((index->header.flags & DEN_INDEX_HEADER_FLAG_DIRS) != 0u) {
        index->header.artist_count = le32(header + 128);
        index->header.album_count = le32(header + 132);
        for (unsigned int format = 0; format < 7u; ++format)
            index->header.format_counts[format] = le32(header + 136u + format * 4u);
        /* Byte 164 is reserved and ignored. */
        index->header.artist_dir_offset = le64(header + 168);
        index->header.artist_dir_bytes = le64(header + 176);
        index->header.album_dir_offset = le64(header + 184);
        index->header.album_dir_bytes = le64(header + 192);
        index->header.artist_albums_offset = le64(header + 200);
        index->header.artist_albums_bytes = le64(header + 208);
        index->header.hash_index_offset = le64(header + 216);
        index->header.hash_index_bytes = le64(header + 224);

        if (index->header.artist_dir_bytes !=
                (uint64_t)index->header.artist_count * DEN_INDEX_ARTIST_DIR_BYTES ||
            index->header.album_dir_bytes !=
                (uint64_t)index->header.album_count * DEN_INDEX_ALBUM_DIR_BYTES ||
            index->header.artist_albums_bytes !=
                (uint64_t)index->header.album_count * DEN_INDEX_ARTIST_ALBUM_BYTES ||
            index->header.hash_index_bytes !=
                (uint64_t)index->header.records * DEN_INDEX_HASH_ENTRY_BYTES)
            return DEN_INDEX_ERR_HEADER;
    }

    if (!region_within(index, index->header.records_offset,
                       index->header.records_bytes) ||
        !region_within(index, index->header.text_offset,
                       index->header.text_bytes) ||
        !region_within(index, index->header.orders_offset,
                       index->header.orders_bytes) ||
        !region_within(index, index->header.anchors_offset,
                       index->header.anchors_bytes) ||
        !region_within(index, index->header.seek_index_offset,
                       index->header.seek_index_bytes) ||
        !region_within(index, index->header.seek_data_offset,
                       index->header.seek_data_bytes) ||
        !region_within(index, index->header.artist_dir_offset,
                       index->header.artist_dir_bytes) ||
        !region_within(index, index->header.album_dir_offset,
                       index->header.album_dir_bytes) ||
        !region_within(index, index->header.artist_albums_offset,
                       index->header.artist_albums_bytes) ||
        !region_within(index, index->header.hash_index_offset,
                       index->header.hash_index_bytes))
        return DEN_INDEX_ERR_HEADER;

    /* Within the file is not enough: the header and the six regions are
     * distinct parts of one file, so no two non-empty ones may name the
     * same bytes. Zero-byte regions are skipped (regions_overlap). */
    {
        const uint64_t offsets[] = {
            0u,
            index->header.records_offset,
            index->header.text_offset,
            index->header.orders_offset,
            index->header.anchors_offset,
            index->header.seek_index_offset,
            index->header.seek_data_offset,
            index->header.artist_dir_offset,
            index->header.album_dir_offset,
            index->header.artist_albums_offset,
            index->header.hash_index_offset,
        };
        const uint64_t sizes[] = {
            DEN_INDEX_HEADER_BYTES,
            index->header.records_bytes,
            index->header.text_bytes,
            index->header.orders_bytes,
            index->header.anchors_bytes,
            index->header.seek_index_bytes,
            index->header.seek_data_bytes,
            index->header.artist_dir_bytes,
            index->header.album_dir_bytes,
            index->header.artist_albums_bytes,
            index->header.hash_index_bytes,
        };

        for (unsigned int first = 0;
             first < sizeof(offsets) / sizeof(offsets[0]); ++first) {
            for (unsigned int second = first + 1u;
                 second < sizeof(offsets) / sizeof(offsets[0]); ++second) {
                if (regions_overlap(offsets[first], sizes[first],
                                    offsets[second], sizes[second]))
                    return DEN_INDEX_ERR_HEADER;
            }
        }
    }

    return DEN_INDEX_OK;
}

int den_index_open(struct den_index *index, den_index_read_fn read,
                   void *context, uint64_t length)
{
    if (index == NULL || read == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    index->directory_cache = NULL;
    if (length < DEN_INDEX_HEADER_BYTES ||
        length > ((uint64_t)DEN_INDEX_TAG_EMPTY << DEN_INDEX_PAGE_SHIFT))
        return DEN_INDEX_ERR_HEADER;

    index->read = read;
    index->context = context;
    index->length = length;
    clear_bytes(&index->header, sizeof(index->header));
    clear_bytes(index->anchors, sizeof(index->anchors));
    clear_bytes(&index->counters, sizeof(index->counters));

    uint8_t header[DEN_INDEX_HEADER_BYTES];
    int rc = den_index_read_direct(index, 0, header, sizeof(header));
    if (rc != DEN_INDEX_OK)
        return rc;

    rc = parse_header(index, header);
    if (rc != DEN_INDEX_OK)
        return rc;

    /*
     * The second and last bypass read: the A-Z anchors. §12.13 names these two
     * as the exception, so they are one read of 27 entries and the rest of the
     * file is the cache's business.
     */
    uint8_t raw[DEN_INDEX_ANCHOR_COUNT * 8u];
    rc = den_index_read_direct(index, index->header.anchors_offset, raw,
                               sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;

    /*
     * §6.2's ladder resolves a letter through its anchor's first value, so the
     * A-Z first values must never go backwards: a malformed table would
     * otherwise hand the ladder a wrong entry silently instead of a named
     * refusal. The 27th bucket is everything that is not a letter; §6.2 sorts
     * it above the A and gives it no ladder letter, so only A-Z are held to
     * the order.
     *
     * Both checks run before a byte of the table is written into the reader,
     * so a refusal leaves the anchor table empty rather than half-decoded.
     */
    uint32_t previous_first = 0;
    for (unsigned int letter = 0; letter < DEN_INDEX_ANCHOR_COUNT; ++letter) {
        uint32_t first = le32(raw + letter * 8u);
        uint32_t count = le32(raw + letter * 8u + 4u);
        if (first > index->header.records ||
            count > index->header.records - first)
            return DEN_INDEX_ERR_HEADER;
        if (letter > 0u && letter < DEN_INDEX_ANCHOR_COUNT - 1u &&
            first < previous_first)
            return DEN_INDEX_ERR_HEADER;
        previous_first = first;
    }

    /*
     * Non-decreasing firsts still let two A-Z runs name the same records
     * (B starting inside A's run), so the non-empty A-Z intervals must also
     * be pairwise disjoint. The 27th bucket stays exempt, as above: it
     * carries no ladder order. Gaps between runs are not refused — an
     * anchor may sit inside its run rather than at its first record, and
     * the ladder resolves that (§6.2).
     */
    for (unsigned int first_letter = 0;
         first_letter < DEN_INDEX_ANCHOR_COUNT - 1u; ++first_letter) {
        uint32_t first_first = le32(raw + first_letter * 8u);
        uint32_t first_count = le32(raw + first_letter * 8u + 4u);
        if (first_count == 0u)
            continue;
        for (unsigned int second_letter = first_letter + 1u;
             second_letter < DEN_INDEX_ANCHOR_COUNT - 1u; ++second_letter) {
            uint32_t second_first = le32(raw + second_letter * 8u);
            uint32_t second_count = le32(raw + second_letter * 8u + 4u);
            if (second_count == 0u)
                continue;
            if (first_first <
                    (uint64_t)second_first + second_count &&
                second_first < (uint64_t)first_first + first_count)
                return DEN_INDEX_ERR_HEADER;
        }
    }

    for (unsigned int letter = 0; letter < DEN_INDEX_ANCHOR_COUNT; ++letter) {
        index->anchors[letter].first = le32(raw + letter * 8u);
        index->anchors[letter].count = le32(raw + letter * 8u + 4u);
    }

    return DEN_INDEX_OK;
}

void den_index_attach_cache(struct den_index *index,
                            struct den_index_cache *cache)
{
    index->directory_cache = cache;
}

int den_index_anchor(const struct den_index *index, unsigned int letter,
                     struct den_index_anchor *anchor)
{
    if (index == NULL || anchor == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (letter >= DEN_INDEX_ANCHOR_COUNT)
        return DEN_INDEX_ERR_RANGE;
    *anchor = index->anchors[letter];
    return DEN_INDEX_OK;
}

int den_index_record(struct den_index *index, struct den_index_cache *cache,
                     uint32_t number, struct den_index_record *record)
{
    if (index == NULL || cache == NULL || record == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (number >= index->header.records)
        return DEN_INDEX_ERR_NO_RECORD;

    uint8_t raw[DEN_INDEX_RECORD_BYTES];
    int rc = den_index_cache_read(
        cache, index,
        index->header.records_offset + (uint64_t)number * DEN_INDEX_RECORD_BYTES,
        raw, sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;

    /* Everything the format does not decode is zero, not whatever the file or
     * the caller's stack held: a field added to the struct later must not
     * inherit a byte from a reserved position (§13.7, §14.12). */
    clear_bytes(record, sizeof(*record));
    record->content_hash = le64(raw);
    record->path_offset = le32(raw + 8);
    record->artist_offset = le32(raw + 12);
    record->album_offset = le32(raw + 16);
    record->title_offset = le32(raw + 20);
    record->length_bytes = le32(raw + 24);
    record->duration_ms = le32(raw + 28);
    record->track = le16(raw + 32);
    record->disc = le16(raw + 34);
    record->year = le16(raw + 36);
    record->format = raw[38];
    record->bitrate = raw[39];
    record->flags = raw[40];
    record->album_id = le32(raw + 44);
    record->artist_id = le32(raw + 48);
    return DEN_INDEX_OK;
}

int den_index_order_position(struct den_index *index,
                             struct den_index_cache *cache,
                             unsigned int order, uint32_t position,
                             uint32_t *number)
{
    if (index == NULL || cache == NULL || number == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (order >= DEN_INDEX_ORDER_COUNT)
        return DEN_INDEX_ERR_RANGE;
    if (position >= index->header.records)
        return DEN_INDEX_ERR_NO_RECORD;

    uint64_t offset = index->header.orders_offset +
                      (uint64_t)order * index->header.records * 4u +
                      (uint64_t)position * 4u;
    uint8_t raw[4];
    int rc = den_index_cache_read(cache, index, offset, raw, sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;

    uint32_t value = le32(raw);
    if (value >= index->header.records)
        return DEN_INDEX_ERR_HEADER;
    *number = value;
    return DEN_INDEX_OK;
}

int den_index_text_length(struct den_index *index,
                          struct den_index_cache *cache, uint32_t offset,
                          size_t budget, size_t *length)
{
    uint8_t bytes[128];
    if (index == NULL || cache == NULL || length == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (budget == 0u)
        return DEN_INDEX_ERR_BUFFER;
    if ((uint64_t)offset >= index->header.text_bytes)
        return DEN_INDEX_ERR_RANGE;

    uint64_t base = index->header.text_offset + offset;
    uint64_t limit = index->header.text_bytes - offset;
    size_t used = 0u;
    while (used < budget && (uint64_t)used < limit) {
        uint64_t at = base + used;
        size_t chunk = DEN_INDEX_PAGE_BYTES -
                       (size_t)(at & (DEN_INDEX_PAGE_BYTES - 1u));
        if (chunk > sizeof bytes)
            chunk = sizeof bytes;
        if (chunk > budget - used)
            chunk = budget - used;
        if ((uint64_t)chunk > limit - used)
            chunk = (size_t)(limit - used);
        int rc = den_index_cache_read(cache, index, at, bytes, chunk);
        if (rc != DEN_INDEX_OK)
            return rc;
        for (size_t i = 0u; i < chunk; ++i) {
            if (bytes[i] == 0u) {
                *length = used + i;
                return DEN_INDEX_OK;
            }
        }
        used += chunk;
    }
    return used == budget ? DEN_INDEX_ERR_BUFFER : DEN_INDEX_ERR_HEADER;
}

static int read_text(struct den_index *index, struct den_index_cache *cache,
                     uint32_t offset, char *buffer, size_t capacity,
                     size_t scan_budget)
{
    size_t length;
    if (buffer == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    int rc = den_index_text_length(index, cache, offset, scan_budget, &length);
    if (rc != DEN_INDEX_OK)
        return rc;
    if (length >= capacity)
        return DEN_INDEX_ERR_BUFFER;

    uint64_t start = index->header.text_offset + offset;
    uint64_t last = start + length;
    /* Consecutive pages that fit in the cache use at most four ways per set.
     * The length scan has just touched every one of them, so the copy can
     * complete without a backing read and cannot fail partway through. */
    if ((last >> DEN_INDEX_PAGE_SHIFT) - (start >> DEN_INDEX_PAGE_SHIFT) >=
        cache->slots)
        return DEN_INDEX_ERR_BUFFER;
    return den_index_cache_read(cache, index, start, buffer, length + 1u);
}

int den_index_text(struct den_index *index, struct den_index_cache *cache,
                   uint32_t offset, char *buffer, size_t capacity)
{
    return read_text(index, cache, offset, buffer, capacity, capacity);
}

int den_index_text_complete(struct den_index *index,
                            struct den_index_cache *cache, uint32_t offset,
                            char *buffer, size_t capacity)
{
    return read_text(index, cache, offset, buffer, capacity, SIZE_MAX);
}

/*
 * One seek-index entry, by binary search through the cache. The entries are
 * sorted by record number, which the format requires so that a seek is a
 * search and not a scan of every track with a table.
 */
static int seek_entry(struct den_index *index, struct den_index_cache *cache,
                      uint32_t record, uint32_t *offset, uint16_t *anchors)
{
    uint32_t low = 0;
    uint32_t high = index->header.seek_entries;
    while (low < high) {
        uint32_t mid = low + ((high - low) >> 1u);
        uint8_t raw[SEEK_ENTRY_BYTES];
        int rc = den_index_cache_read(
            cache, index,
            index->header.seek_index_offset + (uint64_t)mid * SEEK_ENTRY_BYTES,
            raw, sizeof(raw));
        if (rc != DEN_INDEX_OK)
            return rc;

        uint32_t found = le32(raw);
        if (found == record) {
            *offset = le32(raw + 4);
            *anchors = le16(raw + 8);
            return DEN_INDEX_OK;
        }
        if (found < record)
            low = mid + 1u;
        else
            high = mid;
    }
    return DEN_INDEX_ERR_NO_SEEK_TABLE;
}

int den_index_seek_anchor(struct den_index *index,
                          struct den_index_cache *cache, uint32_t record,
                          unsigned int anchor, uint64_t *position)
{
    if (index == NULL || cache == NULL || position == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (anchor >= DEN_INDEX_SEEK_ANCHORS)
        return DEN_INDEX_ERR_RANGE;
    if (record >= index->header.records)
        return DEN_INDEX_ERR_NO_RECORD;
    if (index->header.seek_entries == 0)
        return DEN_INDEX_ERR_NO_SEEK_TABLE;

    uint32_t offset = 0;
    uint16_t anchors = 0;
    int rc = seek_entry(index, cache, record, &offset, &anchors);
    if (rc != DEN_INDEX_OK)
        return rc;

    /*
     * The entry's own claims, checked as one slot before any byte of the
     * table is read. The anchor count is §11.9's twelve: a zero or a larger
     * count is a malformed entry, not a track without a table. The whole
     * table the entry names must fit inside the seek-data region, not just
     * the one anchor asked for. And the record the entry belongs to must
     * carry the flag that says a table exists — an entry naming a record
     * without DEN_INDEX_FLAG_SEEK_TABLE is the two regions disagreeing,
     * which is a malformed file, not an answer.
     */
    if (anchors == 0u || anchors > DEN_INDEX_SEEK_ANCHORS)
        return DEN_INDEX_ERR_HEADER;
    if ((uint64_t)offset > index->header.seek_data_bytes ||
        (uint64_t)anchors * DEN_INDEX_SEEK_ANCHOR_BYTES >
            index->header.seek_data_bytes - (uint64_t)offset)
        return DEN_INDEX_ERR_HEADER;
    {
        struct den_index_record owner;
        rc = den_index_record(index, cache, record, &owner);
        if (rc != DEN_INDEX_OK)
            return rc;
        if ((owner.flags & DEN_INDEX_FLAG_SEEK_TABLE) == 0u)
            return DEN_INDEX_ERR_HEADER;
    }

    if (anchor >= anchors)
        return DEN_INDEX_ERR_NO_SEEK_TABLE;

    /* Inside the validated slot by construction: anchor < anchors, and the
     * whole slot was checked against the region above. */
    uint64_t at = index->header.seek_data_offset + (uint64_t)offset +
                  (uint64_t)anchor * DEN_INDEX_SEEK_ANCHOR_BYTES;
    uint8_t raw[DEN_INDEX_SEEK_ANCHOR_BYTES];
    rc = den_index_cache_read(cache, index, at, raw, sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;
    *position = le64(raw);
    return DEN_INDEX_OK;
}

int den_index_has_dirs(const struct den_index *index)
{
    if (index == NULL)
        return 0;
    return (index->header.flags & DEN_INDEX_HEADER_FLAG_DIRS) != 0u ? 1 : 0;
}

/*
 * Directory reads keep their original const signatures. Only the reader's
 * counters and the borrowed cache change as a result of a read.
 */
static int read_directory(const struct den_index *index, uint64_t offset,
                          void *buffer, size_t length)
{
    struct den_index *reader = (struct den_index *)index;

    if (reader->directory_cache != NULL)
        return den_index_cache_read(reader->directory_cache, reader, offset,
                                    buffer, length);
    return den_index_fetch(reader, offset, buffer, length);
}

static int read_artist_album_entry(const struct den_index *index, uint32_t pos,
                                   struct den_index_artist_album *out)
{
    uint8_t raw[DEN_INDEX_ARTIST_ALBUM_BYTES];
    int rc = read_directory(
        index,
        index->header.artist_albums_offset +
            (uint64_t)pos * DEN_INDEX_ARTIST_ALBUM_BYTES,
        raw, sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;
    out->artist_id = le32(raw);
    out->album_index = le32(raw + 4);
    return DEN_INDEX_OK;
}

int den_index_hash_read(const struct den_index *index, uint32_t first,
                        struct den_index_hash_entry *out, uint32_t count)
{
    uint8_t raw[DEN_INDEX_HASH_BATCH * DEN_INDEX_HASH_ENTRY_BYTES];
    if (index == NULL || out == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_index_has_dirs(index) == 0)
        return DEN_INDEX_ERR_UNSUPPORTED;
    if (count > DEN_INDEX_HASH_BATCH || first > index->header.records ||
        count > index->header.records - first)
        return DEN_INDEX_ERR_RANGE;
    if (count == 0u)
        return DEN_INDEX_OK;
    int rc = read_directory(
        index,
        index->header.hash_index_offset +
            (uint64_t)first * DEN_INDEX_HASH_ENTRY_BYTES,
        raw, (size_t)count * DEN_INDEX_HASH_ENTRY_BYTES);
    if (rc != DEN_INDEX_OK)
        return rc;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t *entry = raw + i * DEN_INDEX_HASH_ENTRY_BYTES;
        out[i].content_hash = le64(entry);
        out[i].record = le32(entry + 8);
    }
    return DEN_INDEX_OK;
}

/* Lower bound of `artist_id` in the artist_albums run starting at `first`. */
static int artist_albums_lower(const struct den_index *index,
                               uint32_t artist_id, uint32_t first,
                               uint32_t *out_pos)
{
    uint32_t low = first;
    uint32_t high = index->header.album_count;

    while (low < high) {
        uint32_t mid = low + ((high - low) >> 1u);
        struct den_index_artist_album entry;
        int rc = read_artist_album_entry(index, mid, &entry);
        if (rc != DEN_INDEX_OK)
            return rc;
        if (entry.artist_id < artist_id)
            low = mid + 1u;
        else
            high = mid;
    }
    *out_pos = low;
    return DEN_INDEX_OK;
}

/* Upper bound of `artist_id` in the artist_albums run starting at `first`. */
static int artist_albums_upper(const struct den_index *index,
                               uint32_t artist_id, uint32_t first,
                               uint32_t *out_pos)
{
    uint32_t low = first;
    uint32_t high = index->header.album_count;

    uint32_t remaining = high - first;
    for (uint32_t step = 1u; step <= remaining; step <<= 1u) {
        uint32_t pos = first + step - 1u;
        struct den_index_artist_album entry;
        int rc = read_artist_album_entry(index, pos, &entry);
        if (rc != DEN_INDEX_OK)
            return rc;
        if (entry.artist_id > artist_id) {
            high = pos;
            break;
        }
        low = pos + 1u;
        if (step > (remaining >> 1u))
            break;
    }

    while (low < high) {
        uint32_t mid = low + ((high - low) >> 1u);
        struct den_index_artist_album entry;
        int rc = read_artist_album_entry(index, mid, &entry);
        if (rc != DEN_INDEX_OK)
            return rc;
        if (entry.artist_id <= artist_id)
            low = mid + 1u;
        else
            high = mid;
    }
    *out_pos = low;
    return DEN_INDEX_OK;
}

int den_index_artist_dir_read(const struct den_index *index,
                              uint32_t artist_idx,
                              struct den_index_artist_dir *out)
{
    uint8_t raw[DEN_INDEX_ARTIST_DIR_BYTES];
    int rc;

    if (index == NULL || out == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_index_has_dirs(index) == 0)
        return DEN_INDEX_ERR_UNSUPPORTED;
    if (artist_idx >= index->header.artist_count)
        return DEN_INDEX_ERR_RANGE;
    rc = read_directory(
        index,
        index->header.artist_dir_offset +
            (uint64_t)artist_idx * DEN_INDEX_ARTIST_DIR_BYTES,
        raw, sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;
    out->first = le32(raw);
    out->tracks = le32(raw + 4);
    out->artist_id = le32(raw + 8);
    out->first_record = le32(raw + 12);
    return DEN_INDEX_OK;
}

int den_index_album_dir_read(const struct den_index *index, uint32_t album_idx,
                             struct den_index_album_dir *out)
{
    uint8_t raw[DEN_INDEX_ALBUM_DIR_BYTES];
    int rc;

    if (index == NULL || out == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_index_has_dirs(index) == 0)
        return DEN_INDEX_ERR_UNSUPPORTED;
    if (album_idx >= index->header.album_count)
        return DEN_INDEX_ERR_RANGE;
    rc = read_directory(
        index,
        index->header.album_dir_offset +
            (uint64_t)album_idx * DEN_INDEX_ALBUM_DIR_BYTES,
        raw, sizeof(raw));
    if (rc != DEN_INDEX_OK)
        return rc;
    out->first = le32(raw);
    out->tracks = le32(raw + 4);
    out->album_id = le32(raw + 8);
    out->artist_id = le32(raw + 12);
    out->first_record = le32(raw + 16);
    return DEN_INDEX_OK;
}

int den_index_artist_album_at(const struct den_index *index, uint32_t pos,
                              struct den_index_artist_album *out)
{
    if (index == NULL || out == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_index_has_dirs(index) == 0)
        return DEN_INDEX_ERR_UNSUPPORTED;
    if (pos >= index->header.album_count)
        return DEN_INDEX_ERR_RANGE;
    return read_artist_album_entry(index, pos, out);
}

int den_index_artist_albums_find(const struct den_index *index,
                                 uint32_t artist_id, uint32_t *out_first,
                                 uint32_t *out_count)
{
    uint32_t first = 0;
    uint32_t past = 0;
    int rc;

    if (index == NULL || out_first == NULL || out_count == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_index_has_dirs(index) == 0)
        return DEN_INDEX_ERR_UNSUPPORTED;
    rc = artist_albums_lower(index, artist_id, 0u, &first);
    if (rc != DEN_INDEX_OK)
        return rc;
    rc = artist_albums_upper(index, artist_id, first, &past);
    if (rc != DEN_INDEX_OK)
        return rc;
    *out_first = first;
    *out_count = past - first;
    if (past == first)
        return DEN_INDEX_ERR_RANGE;
    return DEN_INDEX_OK;
}

int den_index_hash_find(const struct den_index *index, uint64_t content_hash,
                        uint32_t *out_record)
{
    uint32_t low = 0;
    uint32_t high = index == NULL ? 0u : index->header.records;

    if (index == NULL || out_record == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    if (den_index_has_dirs(index) == 0)
        return DEN_INDEX_ERR_UNSUPPORTED;
    while (low < high) {
        uint32_t mid = low + ((high - low) >> 1u);
        struct den_index_hash_entry entry;
        int rc = den_index_hash_read(index, mid, &entry, 1u);
        if (rc != DEN_INDEX_OK)
            return rc;
        if (entry.content_hash == content_hash) {
            if (entry.record >= index->header.records)
                return DEN_INDEX_ERR_HEADER;
            *out_record = entry.record;
            return DEN_INDEX_OK;
        }
        if (entry.content_hash < content_hash)
            low = mid + 1u;
        else
            high = mid;
    }
    return DEN_INDEX_ERR_RANGE;
}

const char *den_index_strerror(int error)
{
    switch (error) {
    case DEN_INDEX_OK: return "ok";
    case DEN_INDEX_ERR_IO: return "I/O error";
    case DEN_INDEX_ERR_MAGIC: return "not a DenPod index";
    case DEN_INDEX_ERR_VERSION: return "index version not understood";
    case DEN_INDEX_ERR_HEADER: return "index header inconsistent";
    case DEN_INDEX_ERR_RANGE: return "offset outside the index";
    case DEN_INDEX_ERR_ARGUMENT: return "invalid argument";
    case DEN_INDEX_ERR_BUFFER: return "buffer too small";
    case DEN_INDEX_ERR_NO_RECORD: return "no such record";
    case DEN_INDEX_ERR_NO_SEEK_TABLE: return "no seek table for this track";
    case DEN_INDEX_ERR_UNSUPPORTED: return "index has no directory regions";
    default: return "unknown index error";
    }
}
