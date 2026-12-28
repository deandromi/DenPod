/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The index file of §9.9, as one header both ends include.
 *
 * §9.9 decides what the file contains — a fixed record per track, the string
 * tables, the artist and album groupings, the precomputed sort orders and the
 * A-Z anchors of §6.2 — and deliberately not how it is encoded. The encoding is
 * here, and it is this header rather than a document, because the companion
 * (which writes it) and the device (which reads it) must agree on one thing and
 * §3.1.2 says a contract has one owner. `shared/formats/index/` is the storage
 * lane's.
 *
 * Three decisions worth naming, because they are not free:
 *
 *  - **Little-endian.** The only writer is the companion and the only reader is
 *    an ARM core; a portable format would buy nothing and cost a byte-swap in
 *    every record access on the one machine that matters.
 *
 *  - **No checksum.** §9.9 does not ask for one and §3.1.2 forbids a second
 *    caller of `den_crc32c`; the file is written once by the
 *    companion and the volume's own journal is what protects it (§9.3).
 *
 *  - **Everything is an offset, nothing is a pointer and nothing is aligned
 *    beyond its own field.** The device reads this through a 4 KiB page cache
 *    (§12.13), so a record access is one page read at most: a 64-byte record is
 *    always inside one page, and the reader checks that before it reads.
 */
#ifndef DEN_INDEX_H
#define DEN_INDEX_H

#include <stddef.h>
#include <stdint.h>

#define DEN_INDEX_MAGIC 0x58494e44u /* "DNIX" read as little-endian bytes */
#define DEN_INDEX_VERSION 1u
#define DEN_INDEX_HEADER_BYTES 512u
#define DEN_INDEX_PAGE_BYTES 4096u
#define DEN_INDEX_PAGE_SHIFT 12u
#define DEN_INDEX_RECORD_BYTES 64u

/* §6.2's ladder: A-Z and one bucket for everything that is not a letter. */
#define DEN_INDEX_ANCHOR_COUNT 27u

/*
 * The orders the companion precomputes. Every order is a permutation of the
 * records, so the device never sorts and never compares two names while
 * drawing — it reads an array (§9.9: "the device's job is to find an offset and
 * draw").
 */
#define DEN_INDEX_ORDER_ARTIST 0u
#define DEN_INDEX_ORDER_ALBUM 1u
#define DEN_INDEX_ORDER_TITLE 2u
#define DEN_INDEX_ORDER_PATH 3u
#define DEN_INDEX_ORDER_COUNT 4u

/* What a track is, for §11.3's decoder list and §7.7's conversion decision. */
#define DEN_INDEX_FORMAT_UNKNOWN 0u
#define DEN_INDEX_FORMAT_FLAC 1u
#define DEN_INDEX_FORMAT_ALAC 2u
#define DEN_INDEX_FORMAT_WAV 3u
#define DEN_INDEX_FORMAT_AIFF 4u
#define DEN_INDEX_FORMAT_MP3 5u
#define DEN_INDEX_FORMAT_AAC 6u

/* Bit 0: §11.3 says the device must never attempt this file. */
#define DEN_INDEX_FLAG_UNPLAYABLE 0x01u
/* Bit 1: Unknown//Unsorted. An ordinary entry that sorts last everywhere. */
#define DEN_INDEX_FLAG_UNSORTED 0x02u
/* Bit 2: a sparse seek table exists for this track (§11.9). */
#define DEN_INDEX_FLAG_SEEK_TABLE 0x04u

/* Header bit 0 of `flags`: the v1.1 directory regions are present. A legacy
 * v1 file clears it and opens with zeroed directory fields. */
#define DEN_INDEX_HEADER_FLAG_DIRS 0x00000001u

/* Header bit 2 of `flags`: at least one track carries a sparse seek table
 * (§11.9). This is a header flag, distinct from the record flag
 * DEN_INDEX_FLAG_SEEK_TABLE above even though it carries the same bit value:
 * the companion already emits 0x04 here when seek_entries > 0, and this
 * constant names that bit so both ends spell it the same way. The reader does
 * not validate the flag's membership yet; that remains an owner contract
 * decision. */
#define DEN_INDEX_HEADER_FLAG_SEEK_TABLES 0x00000004u

#define DEN_INDEX_ARTIST_DIR_BYTES 16u
#define DEN_INDEX_ALBUM_DIR_BYTES 24u
#define DEN_INDEX_ARTIST_ALBUM_BYTES 8u
#define DEN_INDEX_HASH_ENTRY_BYTES 16u

/* §11.9: twelve anchors per track, eight bytes each. */
#define DEN_INDEX_SEEK_ANCHORS 12u
#define DEN_INDEX_SEEK_ANCHOR_BYTES 8u
#define DEN_INDEX_SEEK_TABLE_BYTES \
    (DEN_INDEX_SEEK_ANCHORS * DEN_INDEX_SEEK_ANCHOR_BYTES)

/*
 * The header, decoded. The on-disk field order is in den_index.c's
 * build_header/parse_header; this struct is what a caller may look at.
 */
struct den_index_header {
    uint32_t records;
    uint64_t records_offset;
    uint64_t records_bytes;
    uint64_t text_offset;
    uint64_t text_bytes;
    uint64_t orders_offset;
    uint64_t orders_bytes;
    uint64_t anchors_offset;
    uint64_t anchors_bytes;
    uint64_t seek_index_offset;
    uint64_t seek_index_bytes;
    uint64_t seek_data_offset;
    uint64_t seek_data_bytes;
    uint32_t seek_entries;
    uint32_t flags;
    /* The v1.1 directories (header bytes 128..231); zero without the flag. */
    uint32_t artist_count;
    uint32_t album_count;
    uint32_t format_counts[7];
    uint64_t artist_dir_offset, artist_dir_bytes;
    uint64_t album_dir_offset, album_dir_bytes;
    uint64_t artist_albums_offset, artist_albums_bytes;
    uint64_t hash_index_offset, hash_index_bytes;
};

/* One record, decoded. The order of the fields is the on-disk order. */
struct den_index_record {
    uint64_t content_hash;
    uint32_t path_offset;
    uint32_t artist_offset;
    uint32_t album_offset;
    uint32_t title_offset;
    uint32_t length_bytes;
    uint32_t duration_ms;
    uint16_t track;
    uint16_t disc;
    uint16_t year;
    uint8_t format;
    uint8_t bitrate; /* in 8 kbit/s units, so 320 kbit/s is 40 */
    uint8_t flags;
    uint8_t reserved;
    uint32_t album_id;
    uint32_t artist_id;
};

/* The v1.1 directory entries, decoded. Field order is the on-disk order. */
struct den_index_artist_dir {
    uint32_t first;
    uint32_t tracks;
    uint32_t artist_id;
    uint32_t first_record;
};

struct den_index_album_dir {
    uint32_t first;
    uint32_t tracks;
    uint32_t album_id;
    uint32_t artist_id;
    uint32_t first_record;
};

struct den_index_artist_album {
    uint32_t artist_id;
    uint32_t album_index;
};

struct den_index_hash_entry {
    uint64_t content_hash;
    uint32_t record;
};

/* One A-Z anchor: where its run starts in the artist order, and how long it is. */
struct den_index_anchor {
    uint32_t first;
    uint32_t count;
};

/*
 * The file's bytes, as a byte-range callback — the same seam the HFS+ reader
 * takes (§12.17), so the index reader does not know a filesystem exists and the
 * suite needs no volume to run on.
 */
typedef int (*den_index_read_fn)(void *context, uint64_t offset, void *buffer,
                                 size_t length);

/* §14.10: a performance number needs a counter behind it. The bypass is the
 * path that must stay small, so it is the one counted here; the cache counts
 * its own hits and misses (den_index_cache.h). */
struct den_index_counters {
    uint64_t reads;          /* every byte the file gave up, either path */
    uint64_t bytes;
    uint64_t bypass_reads;   /* the subset that skipped the cache (§12.13) */
    uint64_t bypass_bytes;
};

/* The caller-owned page cache of §12.13, defined in den_index_cache.h. */
struct den_index_cache;

struct den_index {
    den_index_read_fn read;
    void *context;
    uint64_t length;
    struct den_index_header header;
    struct den_index_anchor anchors[DEN_INDEX_ANCHOR_COUNT];
    struct den_index_counters counters;
    struct den_index_cache *directory_cache;
};

/*
 * Open: read the header, check it, and read the anchor table through the bypass
 * path. Nothing else is read — no record, no order, no seek table — so the cost
 * of opening is the 512-byte header plus the anchor table, whatever the size of
 * the file (§12.13, §10.9). No scratch is needed: the header is parsed field by
 * field and the anchors are kept decoded in the struct.
 */
int den_index_open(struct den_index *index, den_index_read_fn read,
                   void *context, uint64_t length);

/* Borrow an initialized cache for v1.1 directory and hash reads. The caller
 * supplies pages for this file only and keeps the cache alive while attached.
 * NULL detaches it. A new open starts with no cache attached. */
void den_index_attach_cache(struct den_index *index,
                            struct den_index_cache *cache);

/*
 * The bypass of §12.13: exact byte ranges, straight to the callback, no cache.
 * This is the documented exception — the boot path's header and anchors — and
 * it is counted separately so the suite can hold it to two reads.
 */
int den_index_read_direct(struct den_index *index, uint64_t offset,
                          void *buffer, size_t length);

/*
 * The counted read a page fill uses. It is the same callback with the same
 * bounds check, and it is what den_index_read_direct() is built on; the page
 * cache calls this one, because a page fill is not a bypass and must not be
 * counted as one.
 */
int den_index_fetch(struct den_index *index, uint64_t offset, void *buffer,
                    size_t length);

/* Anchors: 27 entries, read through the bypass at open. */
int den_index_anchor(const struct den_index *index, unsigned int letter,
                     struct den_index_anchor *anchor);

/* Record `number` in file order, through the page cache. */
int den_index_record(struct den_index *index, struct den_index_cache *cache,
                     uint32_t number, struct den_index_record *record);

/* Record number at position `position` of `order`, through the page cache. */
int den_index_order_position(struct den_index *index,
                             struct den_index_cache *cache,
                             unsigned int order, uint32_t position,
                             uint32_t *number);

/* Find a NUL in at most budget bytes, counting the terminator against the
 * budget. Return BUFFER on budget exhaustion, HEADER on earlier pool
 * exhaustion, or RANGE when offset is outside the pool. Length excludes NUL. */
int den_index_text_length(struct den_index *index,
                          struct den_index_cache *cache, uint32_t offset,
                          size_t budget, size_t *length);

/*
 * A string from the text table. `capacity` includes the terminator; a string
 * is refused with BUFFER if the terminator does not fit in the output or
 * if the field spans more pages than the cache has slots. The resident
 * byte limit is slots * DEN_INDEX_PAGE_BYTES minus the field's offset within
 * its first page, including the terminator. Every refusal leaves the output
 * untouched.
 */
int den_index_text(struct den_index *index, struct den_index_cache *cache,
                   uint32_t offset, char *buffer, size_t capacity);

/* As above, but validate the complete field before classifying a small
 * output buffer. This preserves format and I/O errors past its capacity. */
int den_index_text_complete(struct den_index *index,
                            struct den_index_cache *cache, uint32_t offset,
                            char *buffer, size_t capacity);

/*
 * The lazy seek table of §11.9. den_index_open never reads the region; the
 * first call to den_index_seek_anchor does, and the same call returns the
 * anchor asked for. A track without a table is refused with
 * DEN_INDEX_ERR_NO_SEEK_TABLE, which is an answer, not a failure. An entry
 * that is malformed — an anchor count outside 1...DEN_INDEX_SEEK_ANCHORS, a
 * table that does not fit inside the seek-data region, or a record that does
 * not carry DEN_INDEX_FLAG_SEEK_TABLE — is refused with DEN_INDEX_ERR_HEADER.
 */
int den_index_seek_anchor(struct den_index *index,
                          struct den_index_cache *cache, uint32_t record,
                          unsigned int anchor, uint64_t *position);

/*
 * The v1.1 directories. den_index_open never reads them; each call reads its
 * entry (or, for the finds, O(log n) entries) through the attached cache,
 * falling back to counted file reads when no cache is attached.
 * Without DEN_INDEX_HEADER_FLAG_DIRS every reader refuses with
 * DEN_INDEX_ERR_UNSUPPORTED and has_dirs is 0; an index past the directory
 * is DEN_INDEX_ERR_RANGE. A find that misses is DEN_INDEX_ERR_RANGE with
 * the outputs reporting the empty result (artist_albums_find sets
 * *out_first to the insertion point and *out_count to 0).
 */
int den_index_has_dirs(const struct den_index *index);
int den_index_artist_dir_read(const struct den_index *index,
                              uint32_t artist_idx,
                              struct den_index_artist_dir *out);
int den_index_album_dir_read(const struct den_index *index,
                             uint32_t album_idx,
                             struct den_index_album_dir *out);
int den_index_artist_album_at(const struct den_index *index, uint32_t pos,
                              struct den_index_artist_album *out);
int den_index_artist_albums_find(const struct den_index *index,
                                 uint32_t artist_id, uint32_t *out_first,
                                 uint32_t *out_count);
/* Sequential windows share the hash probes' cache. */
#define DEN_INDEX_HASH_BATCH 256u
int den_index_hash_read(const struct den_index *index, uint32_t first,
                        struct den_index_hash_entry *out, uint32_t count);
int den_index_hash_find(const struct den_index *index, uint64_t content_hash,
                        uint32_t *out_record);

const struct den_index_counters *den_index_counters(const struct den_index *index);

/* Errors, as §13.14 asks: the subset a caller can actually see. */
enum den_index_error {
    DEN_INDEX_OK = 0,
    DEN_INDEX_ERR_IO = -1,
    DEN_INDEX_ERR_MAGIC = -2,
    DEN_INDEX_ERR_VERSION = -3,
    DEN_INDEX_ERR_HEADER = -4,
    DEN_INDEX_ERR_RANGE = -5,
    DEN_INDEX_ERR_ARGUMENT = -6,
    DEN_INDEX_ERR_BUFFER = -7,
    DEN_INDEX_ERR_NO_RECORD = -8,
    DEN_INDEX_ERR_NO_SEEK_TABLE = -9,
    DEN_INDEX_ERR_UNSUPPORTED = -10
};

const char *den_index_strerror(int error);

#endif
