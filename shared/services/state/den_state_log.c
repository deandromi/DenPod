/* DenPod services — the append-only log of §9.5. See den_state_log.h. */
#include <stdint.h>

#include "den_crc32c.h"
#include "den_error.h"
#include "den_state_log.h"

#define DEN_STATE_KIND_MIN 1u
#define DEN_STATE_KIND_MAX 255u
#define DEN_LENGTH_BYTES 2u
#define DEN_SEQUENCE_BYTES 4u

/* Little-endian field access, written out rather than memcpy'd: §12.18 allows
 * the memory functions and this build links no libc at all, so the four bytes
 * are cheaper than a dependency. */
static void den_put_u16(uint8_t *at, uint16_t value)
{
    at[0] = (uint8_t)(value & 0xffu);
    at[1] = (uint8_t)((value >> 8) & 0xffu);
}

static uint16_t den_get_u16(const uint8_t *at)
{
    return (uint16_t)((uint16_t)at[0] | (uint16_t)((uint16_t)at[1] << 8));
}

static void den_put_u32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xffu);
    at[1] = (uint8_t)((value >> 8) & 0xffu);
    at[2] = (uint8_t)((value >> 16) & 0xffu);
    at[3] = (uint8_t)((value >> 24) & 0xffu);
}

static uint32_t den_get_u32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) | ((uint32_t)at[2] << 16) |
           ((uint32_t)at[3] << 24);
}

/* The checksum covers the length, the kind, the reserved byte and the
 * sequence, and then the payload: everything after the checksum itself, so a
 * flipped bit anywhere in the record is caught by the record. */
static uint32_t den_record_crc(const uint8_t *header, const uint8_t *payload,
                               uint32_t length)
{
    uint32_t stream = den_crc32c_begin();

    stream = den_crc32c_update(stream, header + 4u, DEN_STATE_HEADER_BYTES - 4u);
    stream = den_crc32c_update(stream, payload, length);
    return den_crc32c_end(stream);
}

den_error den_state_open(den_state *log, const den_state_io *io, void *medium)
{
    uint8_t header[DEN_STATE_HEADER_BYTES];
    uint32_t offset = 0u;
    uint32_t sequence = 1u;

    if (log == 0 || io == 0 || io->read == 0 || io->write == 0 ||
        io->capacity < DEN_STATE_HEADER_BYTES) {
        return DEN_ERR_ARGUMENT;
    }

    /* Walk the valid prefix once. A log without a corrupt record costs a
     * header read per record; §9.5 accepts that in exchange for never having
     * to trust a length field that was not checksummed. */
    while ((offset + DEN_STATE_HEADER_BYTES) <= io->capacity) {
        den_error rc = io->read(medium, offset, header, DEN_STATE_HEADER_BYTES);
        uint32_t length;
        uint32_t crc;
        uint32_t stream;

        if (rc != DEN_OK) {
            return rc;
        }

        length = (uint32_t)den_get_u16(header + 4u);
        crc = den_get_u32(header);
        if (length > DEN_STATE_PAYLOAD_MAX || header[6] < DEN_STATE_KIND_MIN ||
            header[7] != 0u) {
            break;
        }
        if (((offset + DEN_STATE_HEADER_BYTES) + length) > io->capacity) {
            break;
        }

        /* Checksumming in place would need the payload in memory; instead
         * fold it in through the same medium one chunk at a time. */
        stream = den_crc32c_update(den_crc32c_begin(), header + 4u,
                                   DEN_STATE_HEADER_BYTES - 4u);
        {
            uint8_t chunk[DEN_STATE_PAYLOAD_MAX];
            uint32_t done = 0u;
            while (done < length) {
                uint32_t step = length - done;
                if (step > sizeof(chunk)) {
                    step = (uint32_t)sizeof(chunk);
                }
                rc = io->read(medium, (offset + DEN_STATE_HEADER_BYTES) + done,
                              chunk, step);
                if (rc != DEN_OK) {
                    return rc;
                }
                stream = den_crc32c_update(stream, chunk, step);
                done += step;
            }
        }

        if (den_crc32c_end(stream) != crc) {
            break;
        }

        sequence = den_get_u32(header + 8u) + 1u;
        offset += DEN_STATE_HEADER_BYTES + length;
    }

    log->io = io;
    log->medium = medium;
    log->end = offset;
    log->sequence = sequence;
    return DEN_OK;
}

den_error den_state_append(den_state *log, uint8_t kind,
                           const uint8_t *payload, uint32_t length)
{
    uint8_t header[DEN_STATE_HEADER_BYTES];
    uint32_t needed;
    den_error rc;

    if (log == 0 || log->io == 0) {
        return DEN_ERR_ARGUMENT;
    }
    if ((uint32_t)kind < DEN_STATE_KIND_MIN || length > DEN_STATE_PAYLOAD_MAX) {
        return DEN_ERR_ARGUMENT;
    }
    if (length != 0u && payload == 0) {
        return DEN_ERR_ARGUMENT;
    }

    needed = DEN_STATE_HEADER_BYTES + length;
    if ((log->end + needed) > log->io->capacity) {
        return DEN_ERR_FULL;
    }

    den_put_u16(header + 4u, (uint16_t)length);
    header[6] = kind;
    header[7] = 0u;
    den_put_u32(header + 8u, log->sequence);
    den_put_u32(header, den_record_crc(header, payload, length));

    /* The header and the payload are two writes and the log is still valid
     * until the header lands: a payload written ahead of its header is
     * unreachable because nothing reads past `end`, and a header whose
     * payload did not land fails its checksum and ends the log one record
     * early. */
    if (length != 0u) {
        rc = log->io->write(log->medium, log->end + DEN_STATE_HEADER_BYTES,
                            payload, length);
        if (rc != DEN_OK) {
            return rc;
        }
    }
    rc = log->io->write(log->medium, log->end, header, DEN_STATE_HEADER_BYTES);
    if (rc != DEN_OK) {
        return rc;
    }

    log->end += needed;
    log->sequence += 1u;
    return DEN_OK;
}

den_error den_state_rewind(const den_state *log, den_state_iter *iter)
{
    if (log == 0 || iter == 0 || log->io == 0) {
        return DEN_ERR_ARGUMENT;
    }

    iter->io = log->io;
    iter->medium = log->medium;
    iter->offset = 0u;
    iter->end = log->end;
    return DEN_OK;
}

den_error den_state_next(den_state_iter *iter, den_state_record *record,
                         uint8_t *buffer, uint32_t buffer_size)
{
    uint8_t header[DEN_STATE_HEADER_BYTES];
    uint32_t length;
    den_error rc;

    if (iter == 0 || record == 0 || iter->io == 0) {
        return DEN_ERR_ARGUMENT;
    }
    if ((iter->offset + DEN_STATE_HEADER_BYTES) > iter->end) {
        return DEN_END;
    }

    rc = iter->io->read(iter->medium, iter->offset, header,
                        DEN_STATE_HEADER_BYTES);
    if (rc != DEN_OK) {
        return rc;
    }

    length = (uint32_t)den_get_u16(header + 4u);
    if (length > buffer_size) {
        return DEN_ERR_FULL;
    }
    if (length != 0u) {
        if (buffer == 0) {
            return DEN_ERR_ARGUMENT;
        }
        rc = iter->io->read(iter->medium,
                            iter->offset + DEN_STATE_HEADER_BYTES, buffer,
                            length);
        if (rc != DEN_OK) {
            return rc;
        }
    }

    record->kind = header[6];
    record->sequence = den_get_u32(header + 8u);
    record->payload = buffer;
    record->length = length;

    iter->offset += DEN_STATE_HEADER_BYTES + length;
    return DEN_OK;
}

uint32_t den_state_bytes(const den_state *log)
{
    if (log == 0) {
        return 0u;
    }
    return log->end;
}
