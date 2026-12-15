/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The state partition: an append-only log of records, each with a CRC-32C
 * (§9.5).
 *
 * Three promises, and every function below is written to keep them:
 *
 *  1. Every write is an append. Power lost halfway through one costs the last
 *     record and nothing else.
 *  2. Any prefix of the log is readable. A record whose CRC fails is discarded
 *     on read, and the scan stops there, so a torn tail is harmless.
 *  3. Compaction is idempotent: it rewrites the live set into the other bank and
 *     only then moves the bank's header. Interrupted, the old bank is still the
 *     one that wins.
 *
 * The clean end. A bank's valid prefix always ends with a zero terminator: four
 * zero bytes where the next frame's magic would be, because a frame's magic is
 * never zero. The terminator is written *before* the record it follows, so an
 * append can never leave a valid stale frame reachable behind it, and `format`
 * and `compact` establish it for a bank before that bank's header is written.
 * The scan stops at the first zero. Without this rule a bank reused by a second
 * compaction still held its previous generation past the new end, and a reopen
 * read those frames back as if they were live.
 *
 * An append also flushes the terminator before it writes the frame, because a
 * write cache owes program order nothing. Written first but flushed only with
 * the frame, the terminator's sector could be lost while the frame's sectors
 * persisted, and the stale frame at that offset would replay behind the new
 * record. Flushed first, the terminator is durable ahead of every frame byte
 * (and no frame byte overwrites it), so the written-before order is also the
 * durability order. The cost is one flush per append; its device latency is
 * unmeasured here and is not claimed.
 *
 * The live set is the last record for each (type, key) pair. This module does
 * not know what a record means — the model does — which is why compaction asks
 * only for memory and never for a schema.
 *
 * Memory: no allocation (§12.10). `read` streams payloads through the caller's
 * scratch buffer and `open` streams them through a 128-byte chunk to check the
 * CRC; `compact` needs an index of the live set, sized by the caller, and
 * refuses rather than guessing. The index is a typed array of slots, because a
 * void* cast to a 12-byte record is exactly how ARM926's unaligned-word fault
 * gets into a driver (§12.15).
 *
 * The layout, because the companion reads this partition on sync and a number
 * written down here is a compatibility promise that §9.5 already made:
 *
 *   partition 64 MB, two banks of 32 MB, the label `denpod-state` (§15.5)
 *   bank header 20 bytes (DEN_BANK_HEADER_BYTES) at bank + 0, little-endian:
 *     0 magic "DNB1" · 4 version u16 (=1) · 6 reserved
 *     8 sequence u32 · 12 used u32 (a hint; open scans) · 16 crc32c over 0..15
 *   record frame 20 bytes, then the payload, from bank + 512:
 *     0 magic "DNS1" · 4 type u16 · 6 flags u16 (zero)
 *     8 key u32 · 12 length u32 · 16 crc32c over 0..15 then the payload
 *   the clean end: four zero bytes where the next frame's magic would be
 *
 * All integers are little-endian, and the CRC is §9.5's CRC-32C.
 */
#ifndef DEN_STATE_LOG_H
#define DEN_STATE_LOG_H

#include <stdint.h>

/* The width is stated because this crosses an interface (§13.7). */
typedef uint8_t den_state_status;
enum {
    DEN_STATE_OK = 0,
    DEN_STATE_IO = 1,        /* the medium refused, or answered short */
    DEN_STATE_PARAM = 2,
    DEN_STATE_FULL = 3,      /* the active bank has no room: compaction is due */
    DEN_STATE_CORRUPT = 4,   /* neither bank header is valid */
    DEN_STATE_NO_ARENA = 5,  /* the index given to compact() is too small */
    DEN_STATE_NO_SCRATCH = 6 /* the buffer given to read() cannot hold a record */
};

/* §9.5: 64 MB, two banks, so a compaction has somewhere to write. */
#define DEN_STATE_PARTITION_BYTES (64u * 1024u * 1024u)
#define DEN_STATE_BANKS 2u
#define DEN_STATE_BANK_BYTES (DEN_STATE_PARTITION_BYTES / DEN_STATE_BANKS)
#define DEN_STATE_HEADER_BYTES 512u

/* The bank header, 20 bytes; named so it cannot be confused with a frame's 20. */
#define DEN_BANK_HEADER_BYTES 20u

/*
 * One slot of the live-set index `compact` builds. 12 bytes, 4-byte aligned.
 * The `entry` fields are the module's own; `align` is the member that makes the
 * union's alignment a uint32_t's, so the table can never be placed at an odd
 * address and a word access is always legal. The API takes this type, not a
 * void*, so no cast can strip the alignment (§12.15's typed-boundary rule).
 */
union den_state_index_slot {
    struct {
        uint32_t offset;
        uint32_t key;
        uint16_t type;
        uint16_t used;
    } entry;
    uint32_t align;
};

/*
 * A record is 16 to 30 bytes of state plus its key (§9.5), so this ceiling is
 * generous by an order of magnitude and still states the worst case a caller
 * can hand us (§12.10).
 */
#define DEN_STATE_MAX_PAYLOAD 1024u

/* Offsets are 64-bit (§9.8); this header depends on no other module's type. */
struct den_state_media {
    void *context;
    /* Read exactly `length` bytes at `offset`: 0 on success, negative on error. */
    int32_t (*read)(void *context, uint64_t offset, void *buffer,
                    uint32_t length);
    /* Returns the bytes written: `length`, or fewer after a power cut. */
    int32_t (*write)(void *context, uint64_t offset, const void *data,
                     uint32_t length);
    int32_t (*flush)(void *context);
};

struct den_state_log {
    struct den_state_media media;
    union den_state_index_slot *index; /* the live-set index, owned by caller */
    uint32_t index_capacity; /* power of two; 0 when there is no index */
    uint32_t bank;           /* 0 or DEN_STATE_BANK_BYTES: the active bank */
    uint32_t used;           /* end of the valid prefix, relative to the bank */
    uint32_t sequence;       /* the active bank's generation */
    uint8_t open;
};

/* Called once per record, in log order. Return DEN_STATE_OK to continue. */
typedef den_state_status (*den_state_visit)(void *context, uint16_t type,
                                            uint32_t key, const void *payload,
                                            uint32_t length);

/*
 * Write both bank headers at sequence 0 with an empty prefix. This is the only
 * function that writes a header without having appended to that bank, and it is
 * explicit because §9.4's rule is that nothing is written by surprise.
 *
 * It zeroes both banks' first frame slot (the clean end) before either header
 * is written, so a cut between the two header writes leaves no bank whose old
 * records are still reachable: whichever header wins reads an empty prefix.
 * A cut during the clear leaves the previous log in whatever state the two
 * clears reached and reports IO; format destroys by intent, so the caller
 * decides whether to run it again.
 */
den_state_status den_state_log_format(struct den_state_log *log,
                                      const struct den_state_media *media);

/*
 * Find the active bank and the end of its valid prefix. A partition that was
 * never formatted is DEN_STATE_CORRUPT rather than silently formatted here.
 *
 * `index` is `index_slots` slots the caller owns for the life of the log;
 * `compact` refuses with DEN_STATE_NO_ARENA when it is too small. A caller that
 * only appends and reads may pass NULL and 0. On failure `log->open` is 0
 * before the first byte is read, so an old handle never stays usable.
 */
den_state_status den_state_log_open(struct den_state_log *log,
                                    const struct den_state_media *media,
                                    union den_state_index_slot *index,
                                    uint32_t index_slots);

/*
 * Append one record. A short write leaves the tail invalid and `used` unmoved,
 * so the next append overwrites it; the log never grows a hole. The clean end
 * after the record is flushed before the frame is written (see above); a
 * failed flush there is DEN_STATE_IO with `used` unmoved and no frame byte
 * issued.
 */
den_state_status den_state_log_append(struct den_state_log *log, uint16_t type,
                                      uint32_t key, const void *payload,
                                      uint32_t length);

/* Stream every valid record of the active bank through `visit`, in order. */
den_state_status den_state_log_read(struct den_state_log *log, void *scratch,
                                    uint32_t scratch_bytes,
                                    den_state_visit visit, void *context);

/*
 * Rewrite the live set into the other bank and make it active. Idempotent, and
 * safe to interrupt: the frames are flushed before the target bank's header is
 * written, the header is flushed, and only then is the old header cleared. The
 * target's record area is terminated before a frame is written, so a partial
 * compaction can never be mistaken for a longer one.
 *
 * `scratch` must hold DEN_STATE_MAX_PAYLOAD bytes; `log->index` must hold the
 * live set, and a log whose index cannot is refused before anything is written.
 */
den_state_status den_state_log_compact(struct den_state_log *log, void *scratch,
                                       uint32_t scratch_bytes);

const char *den_state_strerror(den_state_status status);

#endif
