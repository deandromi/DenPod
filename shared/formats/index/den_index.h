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
 *  - **No checksum.** §9.9 does not ask for one and §3.1.2 forbids a third
 *    caller of the disputed `den_crc32c`; the file is written once by the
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

/*
 * The reader. All memory is the caller's: the anchors are decoded into the
 * struct at open, and everything else is read through the cache or the bypass.
 */
struct den_index {
    den_index_read_fn read;
    void *context;
    uint64_t length;
    struct den_index_header header;
    struct den_index_anchor anchors[DEN_INDEX_ANCHOR_COUNT];
    struct den_index_counters counters;
    /* Opened on the first seek and not before (§11.9). */
    uint8_t seek_open;
};

/* The page cache of §12.13, in den_index_cache.h; forward-declared here so the
 * reader can name it without including the other header twice. */
struct den_index_cache;

/*
 * Open: read the header, check it, and read the anchor table through the bypass
 * path. Nothing else is read — no record, no order, no seek table — so the cost
 * of opening is the 512-byte header plus the anchor table, whatever the size of
 * the file (§12.13, §10.9). No scratch is needed: the header is parsed field by
 * field and the anchors are kept decoded in the struct.
 */
int den_index_open(struct den_index *index, den_index_read_fn read,
                   void *context, uint64_t length);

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

/*
 * A string from the text table. `capacity` includes the terminator; a string
 * longer than the buffer is refused rather than truncated, because a truncated
 * path is a different file.
 */
int den_index_text(struct den_index *index, struct den_index_cache *cache,
                   uint32_t offset, char *buffer, size_t capacity);

/*
 * The lazy seek table of §11.9. den_index_open never reads the region; the
 * first call to den_index_seek_anchor does, and the same call returns the
 * anchor asked for. A track without a table is refused with
 * DEN_INDEX_ERR_NO_SEEK_TABLE, which is an answer, not a failure.
 */
int den_index_seek_anchor(struct den_index *index,
                          struct den_index_cache *cache, uint32_t record,
                          unsigned int anchor, uint64_t *position);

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
    DEN_INDEX_ERR_NO_SEEK_TABLE = -9
};

const char *den_index_strerror(int error);

#endif
