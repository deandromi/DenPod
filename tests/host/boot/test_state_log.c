/* Host suite: the append-only log of §9.5.
 *
 * The medium is a byte array with the two callbacks den_state_log.h asks for:
 * the §12.17 seam, used the only way it can be until there is a block layer.
 * The three properties §9.5 claims are the three interesting cases here — an
 * append that loses power costs the last record, any prefix of the log is
 * readable, and a record whose checksum fails is where the log ends.
 */
#include <stdint.h>
#include <string.h>

#include "den_error.h"
#include "den_state_log.h"
#include "den_test.h"

#define RAM_BYTES 512u
#define NEVER (-1)

typedef struct ram_medium {
    uint8_t bytes[RAM_BYTES];
    uint32_t capacity;
    uint32_t reads;
    uint32_t writes;
    int32_t fail_read_at;
    int32_t fail_write_at;
} ram_medium;

static den_error ram_read(void *medium, uint32_t offset, uint8_t *buffer,
                          uint32_t length)
{
    ram_medium *ram = medium;

    ++ram->reads;
    if (ram->fail_read_at != NEVER && offset >= (uint32_t)ram->fail_read_at) {
        return DEN_ERR_IO;
    }
    if ((offset + length) > ram->capacity) {
        return DEN_ERR_IO;
    }
    memcpy(buffer, ram->bytes + offset, length);
    return DEN_OK;
}

static den_error ram_write(void *medium, uint32_t offset, const uint8_t *data,
                           uint32_t length)
{
    ram_medium *ram = medium;

    ++ram->writes;
    if (ram->fail_write_at != NEVER && offset >= (uint32_t)ram->fail_write_at) {
        return DEN_ERR_IO;
    }
    if ((offset + length) > ram->capacity) {
        return DEN_ERR_IO;
    }
    memcpy(ram->bytes + offset, data, length);
    return DEN_OK;
}

static const den_state_io ram_io = {ram_read, ram_write, RAM_BYTES};

static void ram_reset(ram_medium *ram, uint32_t capacity)
{
    memset(ram, 0, sizeof(*ram));
    ram->capacity = capacity;
    ram->fail_read_at = NEVER;
    ram->fail_write_at = NEVER;
}

static int case_empty_log(void)
{
    ram_medium ram;
    den_state log;
    den_state_iter iter;
    den_state_record record;
    uint8_t buffer[DEN_STATE_PAYLOAD_MAX];

    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), 0u);
    CHECK_EQ(den_state_rewind(&log, &iter), DEN_OK);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_END);
    return 0;
}

static int case_append_and_walk(void)
{
    static const uint8_t first[] = {1u, 2u, 3u};
    static const uint8_t second[] = {0xdeu, 0xadu};
    ram_medium ram;
    den_state log;
    den_state_iter iter;
    den_state_record record;
    uint8_t buffer[DEN_STATE_PAYLOAD_MAX];
    uint32_t seen = 0u;

    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 7u, first, sizeof(first)), DEN_OK);
    CHECK_EQ(den_state_append(&log, 9u, 0, 0u), DEN_OK);
    CHECK_EQ(den_state_append(&log, 8u, second, sizeof(second)), DEN_OK);
    CHECK_EQ(den_state_bytes(&log),
             (3u * DEN_STATE_HEADER_BYTES) + 3u + 0u + 2u);

    CHECK_EQ(den_state_rewind(&log, &iter), DEN_OK);
    for (;;) {
        den_error rc = den_state_next(&iter, &record, buffer, sizeof(buffer));
        if (rc == DEN_END) {
            break;
        }
        CHECK_EQ(rc, DEN_OK);
        if (rc != DEN_OK) {
            return 1;
        }
        if (seen == 0u) {
            CHECK_EQ(record.kind, 7u);
            CHECK_EQ(record.sequence, 1u);
            CHECK_EQ(record.length, 3u);
            CHECK(record.payload[0] == 1u && record.payload[2] == 3u);
        } else if (seen == 1u) {
            CHECK_EQ(record.kind, 9u);
            CHECK_EQ(record.sequence, 2u);
            CHECK_EQ(record.length, 0u);
        } else {
            CHECK_EQ(record.kind, 8u);
            CHECK_EQ(record.sequence, 3u);
            CHECK_EQ(record.length, 2u);
            CHECK(record.payload[0] == 0xdeu && record.payload[1] == 0xadu);
        }
        ++seen;
    }
    CHECK_EQ(seen, 3u);
    return 0;
}

static int case_reopen_continues(void)
{
    static const uint8_t payload[] = {42u};
    ram_medium ram;
    den_state log;
    den_state_iter iter;
    den_state_record record;
    uint8_t buffer[DEN_STATE_PAYLOAD_MAX];
    uint32_t bytes;

    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 1u, payload, 1u), DEN_OK);
    bytes = den_state_bytes(&log);

    /* The same bytes and a new den_state: this is a power cycle. */
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), bytes);
    CHECK_EQ(den_state_append(&log, 1u, payload, 1u), DEN_OK);

    CHECK_EQ(den_state_rewind(&log, &iter), DEN_OK);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_OK);
    CHECK_EQ(record.sequence, 1u);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_OK);
    CHECK_EQ(record.sequence, 2u);
    return 0;
}

static int case_corrupt_payload_ends_the_log(void)
{
    static const uint8_t payload[] = {5u, 6u, 7u, 8u};
    ram_medium ram;
    den_state log;
    den_state_iter iter;
    den_state_record record;
    uint8_t buffer[DEN_STATE_PAYLOAD_MAX];
    uint32_t bytes;

    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 3u, payload, sizeof(payload)), DEN_OK);
    bytes = den_state_bytes(&log);
    CHECK_EQ(den_state_append(&log, 3u, payload, sizeof(payload)), DEN_OK);

    /* One flipped bit in the second record's payload. */
    ram.bytes[bytes + DEN_STATE_HEADER_BYTES + 1u] ^= 0x01u;

    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), bytes);
    CHECK_EQ(den_state_rewind(&log, &iter), DEN_OK);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_OK);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_END);
    return 0;
}

static int case_bad_header_fields_end_the_log(void)
{
    static const uint8_t payload[] = {1u, 2u};
    ram_medium ram;
    den_state log;
    uint32_t bytes;

    /* A reserved byte that is not zero. */
    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 4u, payload, sizeof(payload)), DEN_OK);
    bytes = den_state_bytes(&log);
    ram.bytes[7] = 1u;
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), 0u);

    /* A length over DEN_STATE_PAYLOAD_MAX. */
    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 4u, payload, sizeof(payload)), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), bytes);
    ram.bytes[4] = 0xffu;
    ram.bytes[5] = 0xffu;
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), 0u);
    return 0;
}

static int case_torn_tail_and_full(void)
{
    static const uint8_t payload[] = {9u, 9u, 9u, 9u, 9u, 9u};
    const den_state_io small_io = {ram_read, ram_write, 32u};
    const den_state_io cut_io = {ram_read, ram_write, 14u};
    ram_medium ram;
    den_state log;
    den_state_iter iter;
    den_state_record record;
    uint8_t buffer[DEN_STATE_PAYLOAD_MAX];

    /* A 32-byte medium: one 18-byte record fits, a second does not, and the
     * refusal leaves the log where it was. */
    ram_reset(&ram, 32u);
    CHECK_EQ(den_state_open(&log, &small_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 2u, payload, 6u), DEN_OK);
    CHECK_EQ(den_state_append(&log, 2u, payload, 6u), DEN_ERR_FULL);
    CHECK_EQ(den_state_bytes(&log), 18u);

    CHECK_EQ(den_state_rewind(&log, &iter), DEN_OK);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_OK);
    CHECK_EQ(den_state_next(&iter, &record, buffer, sizeof(buffer)), DEN_END);

    /* The same bytes with a capacity that ends inside the record: the header
     * is there and the payload is not, which is the power cut §9.5 is written
     * for. */
    CHECK_EQ(den_state_open(&log, &cut_io, &ram), DEN_OK);
    CHECK_EQ(den_state_bytes(&log), 0u);
    return 0;
}

static int case_arguments_and_limits(void)
{
    static uint8_t big[DEN_STATE_PAYLOAD_MAX + 1u];
    ram_medium ram;
    den_state log;
    den_state_iter iter;
    den_state_record record;
    uint8_t buffer[DEN_STATE_PAYLOAD_MAX];

    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(0, &ram_io, &ram), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_state_open(&log, 0, &ram), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);

    CHECK_EQ(den_state_append(&log, 0u, 0, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_state_append(&log, 1u, 0, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_state_append(&log, 1u, big, sizeof(big)), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_state_bytes(&log), 0u);

    CHECK_EQ(den_state_append(&log, 1u, big, 8u), DEN_OK);
    CHECK_EQ(den_state_rewind(&log, &iter), DEN_OK);

    /* A buffer one byte too small refuses and does not advance. */
    CHECK_EQ(den_state_next(&iter, &record, buffer, 7u), DEN_ERR_FULL);
    CHECK_EQ(den_state_next(&iter, &record, buffer, 8u), DEN_OK);
    CHECK_EQ(record.length, 8u);
    return 0;
}

static int case_medium_failure(void)
{
    static const uint8_t payload[] = {1u};
    ram_medium ram;
    den_state log;
    uint32_t bytes;

    ram_reset(&ram, RAM_BYTES);
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_OK);
    CHECK_EQ(den_state_append(&log, 1u, payload, 1u), DEN_OK);
    bytes = den_state_bytes(&log);

    /* A write that fails leaves the log where it was: a record that was not
     * written is not part of the log. */
    ram.fail_write_at = (int32_t)bytes;
    CHECK_EQ(den_state_append(&log, 1u, payload, 1u), DEN_ERR_IO);
    CHECK_EQ(den_state_bytes(&log), bytes);

    /* A read that fails is reported, not smoothed over. */
    ram.fail_write_at = NEVER;
    ram.fail_read_at = 0;
    CHECK_EQ(den_state_open(&log, &ram_io, &ram), DEN_ERR_IO);
    return 0;
}

static const struct den_test_case cases[] = {
    {"empty log", case_empty_log},
    {"append and walk", case_append_and_walk},
    {"reopen continues", case_reopen_continues},
    {"corrupt payload ends the log", case_corrupt_payload_ends_the_log},
    {"bad header fields end the log", case_bad_header_fields_end_the_log},
    {"torn tail, and a full log", case_torn_tail_and_full},
    {"arguments and limits", case_arguments_and_limits},
    {"medium failure", case_medium_failure},
};

int main(void)
{
    return den_test_run("state_log", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
