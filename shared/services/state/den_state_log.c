/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The append-only state log. See den_state_log.h for the three promises.
 *
 * Layout of one bank: a 20-byte header at offset 0, records from offset 512.
 * The header's `used` field is a hint refreshed by compaction; `open` never
 * trusts it, because a cut append leaves it stale by design and the scan is what
 * makes the promise true.
 */
#include "den_state_log.h"

#include <stddef.h>

#include "den_crc32c.h"

#define DEN_BANK_MAGIC 0x444e4231u /* "DNB1" */
#define DEN_FRAME_MAGIC 0x444e5331u /* "DNS1" */
#define DEN_BANK_VERSION 1u
#define DEN_HEADER_CRC_BYTES 16u
#define DEN_FRAME_HEADER_BYTES 20u
#define DEN_FRAME_CRC_BYTES 16u
#define DEN_STREAM_CHUNK 128u

struct den_bank_header {
    uint32_t sequence;
    uint32_t used;
};

struct den_index_entry {
    uint32_t offset;
    uint32_t key;
    uint16_t type;
    uint16_t used;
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
                                       den_offset_t offset, void *buffer,
                                       uint32_t length)
{
    if (media->read(media->context, offset, buffer, length) != 0)
        return DEN_STATE_IO;
    return DEN_STATE_OK;
}

static den_state_status den_media_write(const struct den_state_media *media,
                                        den_offset_t offset, const void *data,
                                        uint32_t length)
{
    int32_t written = media->write(media->context, offset, data, length);

    /* A short write is a power cut, and it is not retried (§9.5). */
    if (written < 0 || (uint32_t)written != length)
        return DEN_STATE_IO;
    return DEN_STATE_OK;
}

static den_offset_t den_bank_offset(uint32_t bank, uint32_t inside)
{
    return (den_offset_t)bank + (den_offset_t)inside;
}

static den_state_status den_header_read(const struct den_state_media *media,
                                        uint32_t bank,
                                        struct den_bank_header *out,
                                        uint8_t *valid)
{
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    den_state_status result;

    *valid = 0u;
    result = den_media_read(media, den_bank_offset(bank, 0u), header,
                            DEN_FRAME_HEADER_BYTES);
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
    uint8_t bytes[DEN_FRAME_HEADER_BYTES];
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
 * Walk the bank until a record fails its checks, and report where the valid
 * prefix ends. This is the function that makes a torn tail harmless.
 */
static den_state_status den_scan(const struct den_state_media *media,
                                 uint32_t bank, uint32_t *used_out)
{
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    uint8_t chunk[DEN_STREAM_CHUNK];
    uint32_t offset = DEN_STATE_HEADER_BYTES;

    for (;;) {
        uint32_t length;
        uint32_t crc;
        uint32_t remaining;
        uint32_t position;
        den_state_status result;

        if (offset > DEN_STATE_BANK_BYTES - DEN_FRAME_HEADER_BYTES)
            break;
        result = den_media_read(media, den_bank_offset(bank, offset), header,
                                DEN_FRAME_HEADER_BYTES);
        if (result != DEN_STATE_OK)
            return result;
        if (den_le32(header) != DEN_FRAME_MAGIC)
            break;
        length = den_le32(header + 12u);
        if (length > DEN_STATE_MAX_PAYLOAD)
            break;
        if (length > DEN_STATE_BANK_BYTES - offset - DEN_FRAME_HEADER_BYTES)
            break;

        crc = den_crc32c(0u, header, DEN_FRAME_CRC_BYTES);
        remaining = length;
        position = offset + DEN_FRAME_HEADER_BYTES;
        while (remaining > 0u) {
            uint32_t take = remaining < DEN_STREAM_CHUNK ? remaining
                                                         : DEN_STREAM_CHUNK;
            result = den_media_read(media, den_bank_offset(bank, position),
                                     chunk, take);
            if (result != DEN_STATE_OK)
                return result;
            crc = den_crc32c(crc, chunk, take);
            position += take;
            remaining -= take;
        }
        if (crc != den_le32(header + 16u))
            break;
        offset += DEN_FRAME_HEADER_BYTES + length;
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

    if (log == NULL || media == NULL || media->read == NULL ||
        media->write == NULL || media->flush == NULL)
        return DEN_STATE_PARAM;

    empty.sequence = 0u;
    empty.used = DEN_STATE_HEADER_BYTES;
    for (bank = 0u; bank < DEN_STATE_BANKS; ++bank) {
        result = den_header_write(media, bank * DEN_STATE_BANK_BYTES, empty);
        if (result != DEN_STATE_OK)
            return result;
    }
    if (media->flush(media->context) != 0)
        return DEN_STATE_IO;

    log->media = *media;
    log->index = NULL;
    log->index_bytes = 0u;
    log->bank = 0u;
    log->used = DEN_STATE_HEADER_BYTES;
    log->sequence = 0u;
    log->open = 1u;
    return DEN_STATE_OK;
}

den_state_status den_state_log_open(struct den_state_log *log,
                                    const struct den_state_media *media,
                                    void *index, uint32_t index_bytes)
{
    struct den_bank_header header[DEN_STATE_BANKS];
    uint8_t valid[DEN_STATE_BANKS];
    den_state_status result;
    uint32_t bank;
    uint32_t chosen = DEN_STATE_BANKS;
    uint32_t used = 0u;

    if (log == NULL || media == NULL || media->read == NULL ||
        media->write == NULL || media->flush == NULL)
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
    log->index_bytes = index_bytes;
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
    if (log->used > DEN_STATE_BANK_BYTES || need > DEN_STATE_BANK_BYTES - log->used)
        return DEN_STATE_FULL;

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
    uint8_t *payload = (uint8_t *)scratch;
    uint32_t offset = DEN_STATE_HEADER_BYTES;

    if (log == NULL || log->open == 0u || visit == NULL)
        return DEN_STATE_PARAM;

    while (offset <= log->used - DEN_FRAME_HEADER_BYTES) {
        uint32_t length;
        uint32_t crc;
        den_state_status result;
        den_state_status visited;

        result = den_media_read(&log->media,
                                den_bank_offset(log->bank, offset), header,
                                DEN_FRAME_HEADER_BYTES);
        if (result != DEN_STATE_OK)
            return result;
        if (den_le32(header) != DEN_FRAME_MAGIC)
            break;
        length = den_le32(header + 12u);
        if (length > DEN_STATE_MAX_PAYLOAD)
            break;
        if (length > log->used - offset - DEN_FRAME_HEADER_BYTES)
            break;
        if (length > scratch_bytes || (length > 0u && payload == NULL))
            return DEN_STATE_NO_SCRATCH;

        if (length > 0u) {
            result = den_media_read(&log->media,
                                    den_bank_offset(log->bank,
                                                    offset + DEN_FRAME_HEADER_BYTES),
                                    payload, length);
            if (result != DEN_STATE_OK)
                return result;
        }
        crc = den_crc32c(0u, header, DEN_FRAME_CRC_BYTES);
        if (length > 0u)
            crc = den_crc32c(crc, payload, length);
        if (crc != den_le32(header + 16u))
            break;

        visited = visit(context, den_le16(header + 4u), den_le32(header + 8u),
                        payload, length);
        if (visited != DEN_STATE_OK)
            return visited;
        offset += DEN_FRAME_HEADER_BYTES + length;
    }
    return DEN_STATE_OK;
}

static uint32_t den_index_capacity(uint32_t index_bytes)
{
    uint32_t slots = index_bytes / (uint32_t)sizeof(struct den_index_entry);
    uint32_t capacity = 1u;

    while (capacity * 2u <= slots)
        capacity *= 2u;
    return slots == 0u ? 0u : capacity;
}

static uint32_t den_index_hash(uint16_t type, uint32_t key, uint32_t mask)
{
    uint32_t value = key ^ ((uint32_t)type << 24);

    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    return value & mask;
}

static struct den_index_entry *den_index_slot(struct den_index_entry *table,
                                              uint32_t capacity, uint16_t type,
                                              uint32_t key)
{
    uint32_t mask = capacity - 1u;
    uint32_t index = den_index_hash(type, key, mask);
    uint32_t probes = 0u;

    while (probes < capacity) {
        struct den_index_entry *entry = &table[index];
        if (entry->used == 0u || (entry->type == type && entry->key == key))
            return entry;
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
    struct den_index_entry *table;
    uint32_t capacity;
    uint32_t target;
    uint32_t target_used = DEN_STATE_HEADER_BYTES;
    uint32_t offset = DEN_STATE_HEADER_BYTES;
    uint8_t header[DEN_FRAME_HEADER_BYTES];
    uint8_t *payload = (uint8_t *)scratch;
    struct den_bank_header next;
    den_state_status result;
    uint32_t i;
    int pass;

    if (log == NULL || log->open == 0u)
        return DEN_STATE_PARAM;
    capacity = den_index_capacity(log->index_bytes);
    if (log->index == NULL || capacity == 0u)
        return DEN_STATE_NO_ARENA;
    table = (struct den_index_entry *)log->index;
    for (i = 0; i < capacity; ++i)
        table[i] = (struct den_index_entry){ 0 };

    target = log->bank == 0u ? DEN_STATE_BANK_BYTES : 0u;

    for (pass = 0; pass < 2; ++pass) {
        offset = DEN_STATE_HEADER_BYTES;
        while (offset <= log->used - DEN_FRAME_HEADER_BYTES) {
            uint32_t length;
            uint32_t crc;
            struct den_index_entry *entry;

            result = den_media_read(&log->media,
                                    den_bank_offset(log->bank, offset), header,
                                    DEN_FRAME_HEADER_BYTES);
            if (result != DEN_STATE_OK)
                return result;
            if (den_le32(header) != DEN_FRAME_MAGIC)
                break;
            length = den_le32(header + 12u);
            if (length > DEN_STATE_MAX_PAYLOAD)
                break;
            if (length > log->used - offset - DEN_FRAME_HEADER_BYTES)
                break;
            if (length > scratch_bytes || (length > 0u && payload == NULL))
                return DEN_STATE_NO_SCRATCH;

            if (length > 0u) {
                result = den_media_read(
                    &log->media,
                    den_bank_offset(log->bank, offset + DEN_FRAME_HEADER_BYTES),
                    payload, length);
                if (result != DEN_STATE_OK)
                    return result;
            }
            crc = den_crc32c(0u, header, DEN_FRAME_CRC_BYTES);
            if (length > 0u)
                crc = den_crc32c(crc, payload, length);
            if (crc != den_le32(header + 16u))
                break;

            entry = den_index_slot(table, capacity, den_le16(header + 4u),
                                   den_le32(header + 8u));
            if (entry == NULL)
                return DEN_STATE_NO_ARENA; /* nothing written: the old bank stands */

            if (pass == 0) {
                entry->offset = offset;
                entry->key = den_le32(header + 8u);
                entry->type = den_le16(header + 4u);
                entry->used = 1u;
            } else if (entry->offset == offset) {
                if (target_used > DEN_STATE_BANK_BYTES - DEN_FRAME_HEADER_BYTES -
                                      length)
                    return DEN_STATE_FULL;
                result = den_media_write(
                    &log->media, den_bank_offset(target, target_used), header,
                    DEN_FRAME_HEADER_BYTES);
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
                target_used += DEN_FRAME_HEADER_BYTES + length;
            }
            offset += DEN_FRAME_HEADER_BYTES + length;
        }
    }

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
        static const uint8_t zeros[DEN_FRAME_HEADER_BYTES] = { 0u };

        (void)den_media_write(&log->media, den_bank_offset(log->bank, 0u),
                              zeros, DEN_FRAME_HEADER_BYTES);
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
