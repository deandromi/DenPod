/* DenPod services — the append-only log of §9.5, in its own partition, in its
 * own format, with a CRC-32C on every record.
 *
 * Why a log and not a file: §9.5 gives three reasons and they are the whole
 * design.
 *
 *   Every write is an append. Losing power halfway costs the last record.
 *   Any prefix of the log is readable, so a torn tail is harmless by
 *   construction: the record whose checksum fails is where the log ends.
 *   Compaction is idempotent, so being interrupted during one leaves the old
 *   log in place.
 *
 * What this module deliberately does not decide is what a record *means*.
 * §9.4 names the four kinds of thing the device keeps (history, positions,
 * the queue, the failure records of §8.5) and none of them has a layout yet;
 * inventing one here would put a schema in a module that is supposed to be a
 * format. So a record carries a caller-chosen kind and an opaque payload, and
 * the first real user comes with the first real record.
 *
 * Nor does it compact. Compaction (§9.5) is "rewrite the live set", and the
 * live set is "the newest record per key" — a rule that needs the record
 * vocabulary to exist first. Until then a full log refuses with DEN_ERR_FULL
 * rather than overwriting, because overwriting a record to make room is
 * exactly the loss the log exists to prevent.
 *
 * The medium is a pair of callbacks and a capacity. That is the §12.17 seam:
 * on a device they are the block layer, on a Mac they are a file, and this
 * module cannot tell the difference.
 *
 * On-medium layout, little endian, no padding, no version field:
 *
 *   0   u32   CRC-32C over bytes 4 .. 12+length
 *   4   u16   payload length, 0 .. DEN_STATE_PAYLOAD_MAX
 *   6   u8    kind, 1 .. 255
 *   7   u8    reserved, written 0 and required 0
 *   8   u32   sequence, increasing by one per record
 *   12  ..    payload
 *
 * There is no magic and no version at the head of the log on purpose: a magic
 * number is a field that can be wrong, and every record validates itself with
 * a checksum that covers its own length, kind and sequence. A log written by
 * a different version is a log whose records fail their check, which is the
 * same answer as a torn tail.
 */
#ifndef DEN_STATE_LOG_H
#define DEN_STATE_LOG_H

#include <stdint.h>

#include "den_error.h"

#define DEN_STATE_HEADER_BYTES 12u

/* Provisional, and labelled as such: §9.4 sizes an object at sixteen to
 * thirty bytes and §8.5's failure record is one sentence. A record larger
 * than this is a different design, not a bigger buffer. */
#define DEN_STATE_PAYLOAD_MAX 256u

/* The partition of §9.5. Not this module's business except as a comment. */
#define DEN_STATE_PARTITION_BYTES (64u * 1024u * 1024u)

/* Where the bytes are. `capacity` is what the log may use, in bytes. */
typedef struct den_state_io {
    den_error (*read)(void *medium, uint32_t offset, uint8_t *buffer,
                      uint32_t length);
    den_error (*write)(void *medium, uint32_t offset, const uint8_t *data,
                       uint32_t length);
    uint32_t capacity;
} den_state_io;

typedef struct den_state {
    const den_state_io *io;
    void *medium;
    uint32_t end;      /* the first byte after the last valid record */
    uint32_t sequence; /* what the next record will carry */
} den_state;

typedef struct den_state_record {
    uint8_t kind;
    uint32_t sequence;
    const uint8_t *payload; /* borrowed from the buffer the caller passed */
    uint32_t length;
} den_state_record;

typedef struct den_state_iter {
    const den_state_io *io;
    void *medium;
    uint32_t offset;
    uint32_t end;
} den_state_iter;

/* Read the log's valid prefix and remember where it ends.
 *
 * Returns DEN_OK even when the log ends in a torn or corrupt record, because
 * that is the normal state after a power cut (§9.5); the records before it
 * are intact and are what the caller came for. Returns DEN_ERR_ARGUMENT for a
 * null pointer or a medium without read and write, and whatever the medium
 * returned if it cannot be read at all.
 */
den_error den_state_open(den_state *log, const den_state_io *io,
                         void *medium);

/* Append one record. Returns DEN_OK, DEN_ERR_ARGUMENT for kind 0 or a payload
 * over DEN_STATE_PAYLOAD_MAX, DEN_ERR_FULL when the record does not fit, or
 * whatever the medium returned. On any failure `end` is unchanged: a record
 * that was not written is not part of the log.
 */
den_error den_state_append(den_state *log, uint8_t kind,
                           const uint8_t *payload, uint32_t length);

/* Start walking the log from its first record. */
den_error den_state_rewind(const den_state *log, den_state_iter *iter);

/* Read the next record into `record`, copying its payload into `buffer`.
 *
 * Returns DEN_OK with one record, DEN_END at the end of the log, DEN_ERR_FULL
 * if the payload does not fit `buffer_size` (and does not advance, so the
 * caller may retry with a larger buffer), or whatever the medium returned.
 */
den_error den_state_next(den_state_iter *iter, den_state_record *record,
                         uint8_t *buffer, uint32_t buffer_size);

/* How many bytes the valid prefix occupies. */
uint32_t den_state_bytes(const den_state *log);

#endif /* DEN_STATE_LOG_H */
