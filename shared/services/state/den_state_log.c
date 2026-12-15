/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The append-only state log. See den_state_log.h for the three promises and
 * for the clean-end rule that keeps a reused bank from replaying its previous
 * generation.
 *
 * Layout of one bank: a 20-byte header at offset 0, records from offset 512.
 * The header's `used` field is a hint refreshed by compaction; `open` never
 * trusts it, because a cut append leaves it stale by design and the scan is what
 * makes the promise true.
 */
#include "den_state_log.h"

#include <stddef.h>

#include "den_crc32c.h"

/*
 * The two magics are the four bytes the header names — "DNB1" and "DNS1" —
 * stored little-endian like every other field. The old constants were the same
 * four bytes in reading order (0x444e4231), which writes "1BND" to the medium:
 * the writer and the reader agreed with each other and neither agreed with the
 * documented format the companion will read on sync.
 */
#define DEN_BANK_MAGIC 0x31424e44u /* "DNB1" as bytes, little-endian */
#define DEN_FRAME_MAGIC 0x31534e44u /* "DNS1" as bytes */
#define DEN_BANK_VERSION 1u
#define DEN_HEADER_CRC_BYTES 16u
#define DEN_FRAME_HEADER_BYTES 20u
#define DEN_FRAME_TERMINATOR_BYTES 4u
#define DEN_FRAME_CRC_BYTES 16u
#define DEN_STREAM_CHUNK 128u

struct den_bank_header {
    uint32_t sequence;
    uint32_t used;
};

/*
 * What one frame read found. FRAME_END is not an error: it is the clean end of
 * the prefix, and scan, read and compact all treat it as "the log stops here".
 * FRAME_SHORT is the caller's buffer, FRAME_IO is the medium — three different
 * answers that the three loops below must not flatten into one.
 */
enum den_frame_status {
    DEN_FRAME_DATA = 0,
    DEN_FRAME_END = 1,
    DEN_FRAME_SHORT = 2,
    DEN_FRAME_IO = 3
};

static uint16_t den_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t den_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void den_put_le16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)(value >> 8);
}

static void den_put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)(value >> 24);
}

static den_state_status den_media_read(const struct den_state_media *media,
                                       uint64_t offset, void *buffer,
                                       uint32_t length)
{
    if (media->read(media->context, offset, buffer, length) != 0)
        return DEN_STATE_IO;
    return DEN_STATE_OK;
}

static den_state_status den_media_write(const struct den_state_media *media,
                                        uint64_t offset, const void *data,
                                        uint32_t length)
{
    int32_t written = media->write(media->context, offset, data, length);

    /* A short write is a power cut, and it is not retried (§9.5). */
    if (written < 0 || (uint32_t)written != length)
        return DEN_STATE_IO;
    return DEN_STATE_OK;
}

static uint64_t den_bank_offset(uint32_t bank, uint32_t inside)
{
    return (uint64_t)bank + (uint64_t)inside;
}

/*
 * The clean end: four zero bytes where the next frame's magic would be. Written
 * before the bytes that precede it are overwritten, so an interrupted append or
 * compaction can only shorten a prefix, never expose an older frame behind it.
 */
static den_state_status den_terminator_write(const struct den_state_media *media,
                                             uint32_t bank, uint32_t inside)
{
    static const uint8_t zeros[DEN_FRAME_TERMINATOR_BYTES] = { 0u };

    if (inside > DEN_STATE_BANK_BYTES - DEN_FRAME_TERMINATOR_BYTES)
        return DEN_STATE_PARAM;
    return den_media_write(media, den_bank_offset(bank, inside), zeros,
                           DEN_FRAME_TERMINATOR_BYTES);
}

static den_state_status den_header_read(const struct den_state_media *media,
                                        uint32_t bank,
                                        struct den_bank_header *out,
                                        uint8_t *valid)
{
    uint8_t header[DEN_BANK_HEADER_BYTES];
    den_state_status result;

    *valid = 0u;
    result = den_media_read(media, den_bank_offset(bank, 0u), header,
                            DEN_BANK_HEADER_BYTES);
    if (result != DEN_STATE_OK)
        return result;
    if (den_le32(header) != DEN_BANK_MAGIC)
        return DEN_STATE_OK;
    if (den_le16(header + 4u) != DEN_BANK_VERSION)
        return DEN_STATE_OK;
    if (den_le32(header + 16u) != den_crc32c(0u, header, DEN_HEADER_CRC_BYTES))
        return DEN_STATE_OK;

    out->sequence = den_le32(header + 8u);
    out->used = den_le32(header + 12u);
    if (out->used < DEN_STATE_HEADER_BYTES || out->used > DEN_STATE_BANK_BYTES)
        return DEN_STATE_OK;
    *valid = 1u;
    return DEN_STATE_OK;
}

static den_state_status den_header_write(const struct den_state_media *media,
                                         uint32_t bank,
                                         struct den_bank_header header)
{
    uint8_t bytes[DEN_BANK_HEADER_BYTES];
    size_t i;

    for (i = 0; i < sizeof(bytes); ++i)
        bytes[i] = 0;
    den_put_le32(bytes, DEN_BANK_MAGIC);
    den_put_le16(bytes + 4u, DEN_BANK_VERSION);
    den_put_le32(bytes + 8u, header.sequence);
    den_put_le32(bytes + 12u, header.used);
    den_put_le32(bytes + 16u, den_crc32c(0u, bytes, DEN_HEADER_CRC_BYTES));
    return den_media_write(media, den_bank_offset(bank, 0u), bytes,
                           (uint32_t)sizeof(bytes));
}

/*
 * Read one frame at `offset` into `header` and, when `payload` is not NULL,
 * into `payload`. The payload is streamed in chunks when the caller only wants
 * the CRC (scan), so no 1 KiB stack buffer is needed for a 32 MB walk.
 *
 * Returns FRAME_DATA with `length_out` set, FRAME_END when the prefix ends (a
 * zero terminator, a bad magic, a length the bank cannot hold, or a CRC that
 * fails), FRAME_SHORT when the caller's payload buffer cannot hold the record,
 * and FRAME_IO when the medium refused or answered short. The body is never
 * written past `payload_bytes`.
 */
static enum den_frame_status den_frame_read(const struct den_state_media *media,
                                            uint32_t bank, uint32_t offset,
                                            uint8_t *header, void *payload,
                                            uint32_t payload_bytes,
                                            uint32_t *length_out)
{
    uint8_t chunk[DEN_STREAM_CHUNK];
    uint32_t length;
    uint32_t crc;
    uint32_t remaining;
    uint32_t position;

    if (offset > DEN_STATE_BANK_BYTES - DEN_FRAME_HEADER_BYTES)
        return DEN_FRAME_END;
    if (den_media_read(media, den_bank_offset(bank, offset), header,
                       DEN_FRAME_HEADER_BYTES) != DEN_STATE_OK)
        return DEN_FRAME_IO;
    /* The clean end. A zero magic is not a frame, and it is why a reused bank
     * never reads its previous generation back in. */
    if (den_le32(header) == 0u)
        return DEN_FRAME_END;
    if (den_le32(header) != DEN_FRAME_MAGIC)
        return DEN_FRAME_END;
    length = den_le32(header + 12u);
    if (length > DEN_STATE_MAX_PAYLOAD)
        return DEN_FRAME_END;
    if (length > DEN_STATE_BANK_BYTES - offset - DEN_FRAME_HEADER_BYTES)
        return DEN_FRAME_END;
    if (payload != NULL && length > payload_bytes)
        return DEN_FRAME_SHORT;

    crc = den_crc32c(0u, header, DEN_FRAME_CRC_BYTES);
    remaining = length;
    position = offset + DEN_FRAME_HEADER_BYTES;
    while (remaining > 0u) {
        uint32_t take = remaining < DEN_STREAM_CHUNK ? remaining
                                                     : DEN_STREAM_CHUNK;
        uint8_t *destination =
            payload != NULL ? (uint8_t *)payload + (size_t)(length - remaining)
                            : chunk;
        if (den_media_read(media, den_bank_offset(bank, position), destination,
                           take) != DEN_STATE_OK)
            return DEN_FRAME_IO;
        crc = den_crc32c(crc, destination, take);
        position += take;
        remaining -= take;
    }
    if (crc != den_le32(header + 16u))
        return DEN_FRAME_END;
    *length_out = length;
    return DEN_FRAME_DATA;
}

/*
 * Walk the bank until the clean end or a record that fails its checks, and
 * report where the valid prefix ends. This is the function that makes a torn
 * tail harmless, and the zero terminator that makes a stale tail unreachable.
 */
static den_state_status den_scan(const struct den_state_media *media,
                                 uint32_t bank, uint32_t *used_out)
{
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    uint32_t offset = DEN_STATE_HEADER_BYTES;

    for (;;) {
        uint32_t length = 0u;
        enum den_frame_status frame =
            den_frame_read(media, bank, offset, header, NULL, 0u, &length);

        if (frame == DEN_FRAME_DATA) {
            offset += DEN_FRAME_HEADER_BYTES + length;
            continue;
        }
        if (frame == DEN_FRAME_IO)
            return DEN_STATE_IO;
        break; /* FRAME_END; FRAME_SHORT cannot happen without a buffer. */
    }
    *used_out = offset;
    return DEN_STATE_OK;
}

den_state_status den_state_log_format(struct den_state_log *log,
                                      const struct den_state_media *media)
{
    struct den_bank_header empty;
    den_state_status result;
    uint32_t bank;

    if (log == NULL)
        return DEN_STATE_PARAM;
    log->open = 0u; /* before any I/O: a failed format closes the handle */

    if (media == NULL || media->read == NULL || media->write == NULL ||
        media->flush == NULL)
        return DEN_STATE_PARAM;

    empty.sequence = 0u;
    empty.used = DEN_STATE_HEADER_BYTES;

    /*
     * The record areas first, the headers second. A cut between the two header
     * writes then leaves both old record areas already terminated, so whichever
     * header is still valid reads an empty prefix instead of the old log.
     */
    for (bank = 0u; bank < DEN_STATE_BANKS; ++bank) {
        result = den_terminator_write(media, bank * DEN_STATE_BANK_BYTES,
                                      DEN_STATE_HEADER_BYTES);
        if (result != DEN_STATE_OK)
            return result;
    }
    if (media->flush(media->context) != 0)
        return DEN_STATE_IO;

    for (bank = 0u; bank < DEN_STATE_BANKS; ++bank) {
        result = den_header_write(media, bank * DEN_STATE_BANK_BYTES, empty);
        if (result != DEN_STATE_OK)
            return result;
    }
    if (media->flush(media->context) != 0)
        return DEN_STATE_IO;

    log->media = *media;
    log->index = NULL;
    log->index_capacity = 0u;
    log->bank = 0u;
    log->used = DEN_STATE_HEADER_BYTES;
    log->sequence = 0u;
    log->open = 1u;
    return DEN_STATE_OK;
}

/* The largest power of two not above `slots`, and 0 when there are no slots. */
static uint32_t den_index_capacity(uint32_t slots)
{
    uint32_t capacity = 1u;

    if (slots == 0u)
        return 0u;
    while (capacity <= slots / 2u)
        capacity <<= 1u;
    return capacity;
}

den_state_status den_state_log_open(struct den_state_log *log,
                                    const struct den_state_media *media,
                                    union den_state_index_slot *index,
                                    uint32_t index_slots)
{
    struct den_bank_header header[DEN_STATE_BANKS];
    uint8_t valid[DEN_STATE_BANKS];
    den_state_status result;
    uint32_t bank;
    uint32_t chosen = DEN_STATE_BANKS;
    uint32_t used = 0u;

    if (log == NULL)
        return DEN_STATE_PARAM;
    log->open = 0u; /* before any I/O: a failed open leaves the old handle closed */

    if (media == NULL || media->read == NULL || media->write == NULL ||
        media->flush == NULL)
        return DEN_STATE_PARAM;

    for (bank = 0u; bank < DEN_STATE_BANKS; ++bank) {
        result = den_header_read(media, bank * DEN_STATE_BANK_BYTES,
                                 &header[bank], &valid[bank]);
        if (result != DEN_STATE_OK)
            return result;
        if (valid[bank] == 0u)
            continue;
        if (chosen == DEN_STATE_BANKS ||
            header[bank].sequence > header[chosen].sequence)
            chosen = bank;
    }
    if (chosen == DEN_STATE_BANKS)
        return DEN_STATE_CORRUPT;

    result = den_scan(media, chosen * DEN_STATE_BANK_BYTES, &used);
    if (result != DEN_STATE_OK)
        return result;

    log->media = *media;
    log->index = index;
    log->index_capacity = index == NULL ? 0u : den_index_capacity(index_slots);
    log->bank = chosen * DEN_STATE_BANK_BYTES;
    log->used = used;
    log->sequence = header[chosen].sequence;
    log->open = 1u;
    return DEN_STATE_OK;
}

den_state_status den_state_log_append(struct den_state_log *log, uint16_t type,
                                      uint32_t key, const void *payload,
                                      uint32_t length)
{
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    uint32_t crc;
    den_state_status result;
    uint32_t need;
    size_t i;

    if (log == NULL || log->open == 0u)
        return DEN_STATE_PARAM;
    if (length > DEN_STATE_MAX_PAYLOAD)
        return DEN_STATE_PARAM;
    if (payload == NULL && length > 0u)
        return DEN_STATE_PARAM;

    need = DEN_FRAME_HEADER_BYTES + length;
    if (log->used > DEN_STATE_BANK_BYTES ||
        need > DEN_STATE_BANK_BYTES - log->used)
        return DEN_STATE_FULL;

    /*
     * The clean end, written before the record it follows exists: if this write
     * is cut, the old terminator at `used` is still in place; if it succeeds,
     * the slot after the new record is zero before the record overwrites the
     * old terminator. A bank filled to its last byte needs none — the scan
     * stops at the bank's edge.
     *
     * The terminator is then flushed, before a single byte of the frame is
     * written. Program order alone does not order a write cache: without the
     * flush it may persist the frame's sectors and lose the separate
     * terminator sector, and a reused bank's stale frame at this offset would
     * then replay behind the new record, CRC and all. Once the flush returns,
     * the terminator is durable ahead of every frame write and no frame byte
     * overwrites it, so a cut leaves the old prefix or the prefix plus this
     * record, never a stale frame behind either. The ordering costs one flush
     * per append; what that costs in device latency is unmeasured here.
     */
    if (DEN_STATE_BANK_BYTES - log->used - need >= DEN_FRAME_TERMINATOR_BYTES) {
        result = den_terminator_write(&log->media, log->bank, log->used + need);
        if (result != DEN_STATE_OK)
            return result;
        if (log->media.flush(log->media.context) != 0)
            return DEN_STATE_IO;
    }

    for (i = 0; i < sizeof(header); ++i)
        header[i] = 0;
    den_put_le32(header, DEN_FRAME_MAGIC);
    den_put_le16(header + 4u, type);
    den_put_le32(header + 8u, key);
    den_put_le32(header + 12u, length);
    crc = den_crc32c(0u, header, DEN_FRAME_CRC_BYTES);
    if (length > 0u)
        crc = den_crc32c(crc, payload, length);
    den_put_le32(header + 16u, crc);

    result = den_media_write(&log->media,
                             den_bank_offset(log->bank, log->used), header,
                             (uint32_t)sizeof(header));
    if (result != DEN_STATE_OK)
        return result;
    if (length > 0u) {
        result = den_media_write(&log->media,
                                 den_bank_offset(log->bank,
                                                 log->used + DEN_FRAME_HEADER_BYTES),
                                 payload, length);
        if (result != DEN_STATE_OK)
            return result;
    }
    if (log->media.flush(log->media.context) != 0)
        return DEN_STATE_IO;

    log->used += need;
    return DEN_STATE_OK;
}

den_state_status den_state_log_read(struct den_state_log *log, void *scratch,
                                    uint32_t scratch_bytes,
                                    den_state_visit visit, void *context)
{
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    uint32_t offset = DEN_STATE_HEADER_BYTES;

    if (log == NULL || log->open == 0u || visit == NULL)
        return DEN_STATE_PARAM;
    if (scratch == NULL)
        return DEN_STATE_NO_SCRATCH;

    while (offset < log->used) {
        uint32_t length = 0u;
        enum den_frame_status frame =
            den_frame_read(&log->media, log->bank, offset, header, scratch,
                           scratch_bytes, &length);
        den_state_status visited;

        if (frame == DEN_FRAME_END)
            break;
        if (frame == DEN_FRAME_IO)
            return DEN_STATE_IO;
        if (frame == DEN_FRAME_SHORT)
            return DEN_STATE_NO_SCRATCH;

        visited = visit(context, den_le16(header + 4u), den_le32(header + 8u),
                        scratch, length);
        if (visited != DEN_STATE_OK)
            return visited;
        offset += DEN_FRAME_HEADER_BYTES + length;
    }
    return DEN_STATE_OK;
}

static uint32_t den_index_hash(uint16_t type, uint32_t key, uint32_t mask)
{
    uint32_t value = key ^ ((uint32_t)type << 24);

    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    return value & mask;
}

static union den_state_index_slot *den_index_slot(
    union den_state_index_slot *table, uint32_t capacity, uint32_t mask,
    uint16_t type, uint32_t key)
{
    uint32_t index = den_index_hash(type, key, mask);
    uint32_t probes = 0u;

    while (probes < capacity) {
        union den_state_index_slot *slot = &table[index];
        if (slot->entry.used == 0u ||
            (slot->entry.type == type && slot->entry.key == key))
            return slot;
        index = (index + 1u) & mask;
        ++probes;
    }
    return NULL;
}

/*
 * Two passes over the log: the first fills the live-set index, the second copies
 * the records the index points at, in log order, so replay after a compaction
 * sees the same sequence the old log would have given it.
 */
den_state_status den_state_log_compact(struct den_state_log *log, void *scratch,
                                       uint32_t scratch_bytes)
{
    union den_state_index_slot *table;
    uint32_t capacity;
    uint32_t mask;
    uint32_t target;
    uint32_t target_used = DEN_STATE_HEADER_BYTES;
    uint32_t offset;
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    uint8_t *payload = (uint8_t *)scratch;
    struct den_bank_header next;
    den_state_status result;
    uint32_t i;
    int pass;

    if (log == NULL || log->open == 0u)
        return DEN_STATE_PARAM;
    if (scratch == NULL)
        return DEN_STATE_NO_SCRATCH;
    capacity = log->index_capacity;
    if (log->index == NULL || capacity == 0u)
        return DEN_STATE_NO_ARENA;
    mask = capacity - 1u;
    table = log->index;
    for (i = 0; i < capacity; ++i) {
        table[i].entry.offset = 0u;
        table[i].entry.key = 0u;
        table[i].entry.type = 0u;
        table[i].entry.used = 0u;
    }

    target = log->bank == 0u ? DEN_STATE_BANK_BYTES : 0u;

    for (pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            /*
             * Invalidate whatever the target bank held, once the live set has
             * been sized and before a single frame is written. The first slot
             * becomes the clean end, so a compaction that is cut here cannot
             * leave the previous generation reachable behind the new one.
             */
            result = den_terminator_write(&log->media, target,
                                          DEN_STATE_HEADER_BYTES);
            if (result != DEN_STATE_OK)
                return result;
        }
        offset = DEN_STATE_HEADER_BYTES;
        for (;;) {
            uint32_t length = 0u;
            enum den_frame_status frame =
                den_frame_read(&log->media, log->bank, offset, header, payload,
                               scratch_bytes, &length);
            union den_state_index_slot *slot;

            if (frame == DEN_FRAME_END)
                break;
            if (frame == DEN_FRAME_IO)
                return DEN_STATE_IO;
            if (frame == DEN_FRAME_SHORT)
                return DEN_STATE_NO_SCRATCH;

            slot = den_index_slot(table, capacity, mask, den_le16(header + 4u),
                                  den_le32(header + 8u));
            if (slot == NULL)
                return DEN_STATE_NO_ARENA; /* nothing committed: the old bank stands */

            if (pass == 0) {
                slot->entry.offset = offset;
                slot->entry.key = den_le32(header + 8u);
                slot->entry.type = den_le16(header + 4u);
                slot->entry.used = 1u;
            } else if (slot->entry.offset == offset) {
                uint32_t need = DEN_FRAME_HEADER_BYTES + length;

                if (need > DEN_STATE_BANK_BYTES - target_used)
                    return DEN_STATE_FULL;
                /* The clean end after this frame, before the frame itself. */
                if (DEN_STATE_BANK_BYTES - target_used - need >=
                    DEN_FRAME_TERMINATOR_BYTES) {
                    result = den_terminator_write(&log->media, target,
                                                  target_used + need);
                    if (result != DEN_STATE_OK)
                        return result;
                }
                result = den_media_write(&log->media,
                                         den_bank_offset(target, target_used),
                                         header, DEN_FRAME_HEADER_BYTES);
                if (result != DEN_STATE_OK)
                    return result;
                if (length > 0u) {
                    result = den_media_write(
                        &log->media,
                        den_bank_offset(target,
                                        target_used + DEN_FRAME_HEADER_BYTES),
                        payload, length);
                    if (result != DEN_STATE_OK)
                        return result;
                }
                target_used += need;
            }
            offset += DEN_FRAME_HEADER_BYTES + length;
        }
    }

    /*
     * The frames are durable before the header that claims them: a cut between
     * these two writes leaves the old bank active, never a bank whose header
     * says `used` past records that did not reach the medium.
     */
    if (log->media.flush(log->media.context) != 0)
        return DEN_STATE_IO;

    /*
     * The commit: the new bank's header, flushed, and only then the old one
     * cleared. A cut before this line leaves the old log in place (§9.5).
     */
    /*
     * The sequence is compared as a plain u32, so a wrap would make the older
     * bank win. At one compaction a month that is 333 million years; if it ever
     * matters, the fix is a wider counter in a format version, not a comparison
     * nobody can reason about.
     */
    next.sequence = log->sequence + 1u;
    next.used = target_used;
    result = den_header_write(&log->media, target, next);
    if (result != DEN_STATE_OK)
        return result;
    if (log->media.flush(log->media.context) != 0)
        return DEN_STATE_IO;

    /*
     * Clearing the old header is housekeeping, not part of the commit: if it
     * fails, both banks are valid and the newer sequence still wins. So its
     * failure is not the caller's, and reporting it here would say "the
     * compaction failed" about a log that is already the new one.
     */
    {
        static const uint8_t zeros[DEN_BANK_HEADER_BYTES] = { 0u };

        (void)den_media_write(&log->media, den_bank_offset(log->bank, 0u),
                              zeros, DEN_BANK_HEADER_BYTES);
        (void)log->media.flush(log->media.context);
    }

    log->bank = target;
    log->used = target_used;
    log->sequence = next.sequence;
    return DEN_STATE_OK;
}

const char *den_state_strerror(den_state_status status)
{
    switch (status) {
    case DEN_STATE_OK:
        return "ok";
    case DEN_STATE_IO:
        return "the medium refused or answered short";
    case DEN_STATE_PARAM:
        return "impossible request";
    case DEN_STATE_FULL:
        return "the bank is full: compaction is due";
    case DEN_STATE_CORRUPT:
        return "neither bank header is valid";
    case DEN_STATE_NO_ARENA:
        return "the live-set index is too small";
    case DEN_STATE_NO_SCRATCH:
        return "the buffer cannot hold a record";
    }
    return "unknown";
}
