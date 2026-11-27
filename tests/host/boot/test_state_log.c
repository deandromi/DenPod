/* Host suite: the append-only log of §9.5.
 *
 * The medium is a byte array with a write budget. A budget that runs out
 * mid-write is a short write, which is what a cut cable looks like to a driver,
 * and it is not the same event as a write that reports an error — §9.5's
 * promise is about the first, so the first is what the two cut cases use and
 * the second gets one case of its own.
 *
 * The geometry is the real one: 64 MB, two banks of 32 MB. A scaled-down bank
 * would mean constants that live in den_state_log.h, which is not this lane's
 * file; the choice here is the partition the design names or a lie about it.
 * It is allocated once at start and released at the end rather than carried as
 * 64 MB of .bss, so a machine that cannot give the memory says so.
 *
 * §14.8 case 1 names two places a cut can land: inside an append, and inside a
 * compaction. The append is the one the boot lane's records perform, so it is
 * the one carried here; the compaction cases belong to the storage lane's
 * suite, which owns shared/services/state/, and a second copy of them would
 * drift the first time one copy was corrected.
 *
 * The three promises are §9.5's: an append costs only the last record when it
 * is cut, any prefix is readable, and a record whose CRC fails is where the
 * log ends.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "den_crc32c.h"
#include "den_state_log.h"
#include "den_test.h"

/* A record's frame header; a record costs this plus its payload. */
#define FRAME_BYTES 20u
#define SEEN_MAX 64u
#define PAYLOAD_MAX 8u
#define SCRATCH_BYTES 128u
#define INDEX_BYTES 4096u

struct ram_medium {
    uint8_t *bytes;
    uint32_t size;
    int64_t budget; /* -1 unlimited, else bytes allowed before the cut */
    uint32_t writes;
    uint32_t flushes;
    int fail_reads;
    int fail_writes;
};

struct seen_record {
    uint16_t type;
    uint32_t key;
    uint32_t length;
    uint8_t payload[PAYLOAD_MAX];
};

struct seen {
    uint32_t count;
    struct seen_record records[SEEN_MAX];
};

static struct ram_medium ram;
static struct den_state_log log;
static uint8_t live_index[INDEX_BYTES];
static uint8_t scratch[SCRATCH_BYTES];

static int32_t ram_read(void *context, den_offset_t offset, void *buffer,
                        uint32_t length)
{
    struct ram_medium *m = (struct ram_medium *)context;

    if (m->fail_reads)
        return -1;
    if (offset > (den_offset_t)m->size)
        return -1;
    if ((den_offset_t)length > (den_offset_t)m->size - offset)
        return -1;
    memcpy(buffer, m->bytes + offset, length);
    return 0;
}

static int32_t ram_write(void *context, den_offset_t offset, const void *data,
                         uint32_t length)
{
    struct ram_medium *m = (struct ram_medium *)context;
    uint32_t take = length;

    if (m->fail_writes)
        return -1;
    if (offset > (den_offset_t)m->size)
        return -1;
    if ((den_offset_t)length > (den_offset_t)m->size - offset)
        return -1;
    if (m->budget >= 0) {
        if ((uint64_t)m->budget < (uint64_t)take)
            take = (uint32_t)m->budget;
        m->budget -= (int64_t)take;
    }
    memcpy(m->bytes + offset, data, take);
    ++m->writes;
    return (int32_t)take;
}

static int32_t ram_flush(void *context)
{
    struct ram_medium *m = (struct ram_medium *)context;

    ++m->flushes;
    return 0;
}

static struct den_state_media media_handle(void)
{
    struct den_state_media handle;

    handle.context = &ram;
    handle.read = ram_read;
    handle.write = ram_write;
    handle.flush = ram_flush;
    return handle;
}

static void ram_reset(void)
{
    memset(ram.bytes, 0, ram.size);
    ram.budget = -1;
    ram.writes = 0u;
    ram.flushes = 0u;
    ram.fail_reads = 0;
    ram.fail_writes = 0;
}

static int formatted_log(void)
{
    struct den_state_media handle = media_handle();

    ram_reset();
    CHECK(den_state_log_format(&log, &handle) == DEN_STATE_OK);
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_BYTES) ==
          DEN_STATE_OK);
    CHECK_EQ(log.used, DEN_STATE_HEADER_BYTES);
    return 0;
}

/* The same bytes and the same call the boot would make after a power cut. */
static int reopen(void)
{
    struct den_state_media handle = media_handle();

    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_BYTES) ==
          DEN_STATE_OK);
    return 0;
}

static den_state_status collect_visit(void *context, uint16_t type,
                                      uint32_t key, const void *payload,
                                      uint32_t length)
{
    struct seen *seen = (struct seen *)context;
    struct seen_record *record;

    if (seen->count >= SEEN_MAX || length > PAYLOAD_MAX)
        return DEN_STATE_PARAM;
    record = &seen->records[seen->count];
    record->type = type;
    record->key = key;
    record->length = length;
    if (length > 0u)
        memcpy(record->payload, payload, length);
    ++seen->count;
    return DEN_STATE_OK;
}

static uint32_t read_all(struct seen *seen)
{
    memset(seen, 0, sizeof(*seen));
    if (den_state_log_read(&log, scratch, sizeof(scratch), collect_visit,
                           seen) != DEN_STATE_OK)
        return 0xffffffffu;
    return seen->count;
}

static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)(value >> 24);
}

static int case_empty_log(void)
{
    struct seen seen;

    CHECK(formatted_log() == 0);
    CHECK_EQ(read_all(&seen), 0u);
    return 0;
}

static int case_append_and_walk(void)
{
    static const uint8_t first[] = {1u, 2u, 3u};
    static const uint8_t second[] = {0xdeu, 0xadu};
    struct seen seen;
    uint32_t flushes;

    CHECK(formatted_log() == 0);
    flushes = ram.flushes;
    CHECK(den_state_log_append(&log, 7u, 0x11u, first,
                               (uint32_t)sizeof(first)) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 9u, 0x22u, NULL, 0u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 8u, 0x33u, second,
                               (uint32_t)sizeof(second)) == DEN_STATE_OK);

    /* Each record costs its 20-byte frame and its payload, from the 512-byte
     * header (§9.5's layout). */
    CHECK_EQ(log.used,
             DEN_STATE_HEADER_BYTES + (3u * FRAME_BYTES) + 3u + 0u + 2u);

    /* An append that returned OK reached the medium: this is the half of
     * §9.5's promise that a cut cannot take back, and it is a flush per
     * record, not at some later moment. */
    CHECK(ram.flushes >= flushes + 3u);

    CHECK_EQ(read_all(&seen), 3u);
    CHECK_EQ(seen.records[0].type, 7u);
    CHECK_EQ(seen.records[0].key, 0x11u);
    CHECK_EQ(seen.records[0].length, 3u);
    CHECK(seen.records[0].payload[0] == 1u &&
          seen.records[0].payload[2] == 3u);
    CHECK_EQ(seen.records[1].type, 9u);
    CHECK_EQ(seen.records[1].length, 0u);
    CHECK_EQ(seen.records[2].type, 8u);
    CHECK_EQ(seen.records[2].payload[0], 0xdeu);
    CHECK_EQ(seen.records[2].payload[1], 0xadu);
    return 0;
}

static int case_reopen_finds_the_prefix(void)
{
    struct seen seen;
    uint32_t used;

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 5u, "a", 1u) == DEN_STATE_OK);
    used = log.used;

    CHECK(reopen() == 0);
    CHECK_EQ(log.used, used);
    CHECK(den_state_log_append(&log, 1u, 6u, "b", 1u) == DEN_STATE_OK);

    CHECK_EQ(read_all(&seen), 2u);
    CHECK_EQ(seen.records[0].key, 5u);
    CHECK_EQ(seen.records[1].key, 6u);
    return 0;
}

static int case_bad_crc_ends_the_prefix(void)
{
    struct seen seen;
    uint32_t second;

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "aaaa", 4u) == DEN_STATE_OK);
    second = log.used;
    CHECK(den_state_log_append(&log, 1u, 2u, "bbbb", 4u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 3u, "cccc", 4u) == DEN_STATE_OK);

    /* One bit of the second record's payload is wrong: the scan stops before
     * it, and the record after it becomes unreachable rather than trusted. */
    ram.bytes[second + FRAME_BYTES + 1u] ^= 0x01u;

    CHECK(reopen() == 0);
    CHECK_EQ(log.used, second);
    CHECK_EQ(read_all(&seen), 1u);
    return 0;
}

static int case_bad_frame_ends_the_prefix(void)
{
    struct seen seen;
    uint32_t second;
    uint32_t crc;

    /* A length over DEN_STATE_MAX_PAYLOAD, with a CRC that agrees, so the
     * length is the only thing wrong: the scan must refuse on it instead of
     * reading past the bank at a length it believed. */
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);
    second = log.used;
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_OK);

    put_le32(ram.bytes + second + 12u, DEN_STATE_MAX_PAYLOAD + 1u);
    crc = den_crc32c(0u, ram.bytes + second, 16u);
    put_le32(ram.bytes + second + 16u, crc);

    CHECK(reopen() == 0);
    CHECK_EQ(log.used, second);
    CHECK_EQ(read_all(&seen), 1u);

    /* And a frame that does not start with its magic is where the log ends. */
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);
    second = log.used;
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_OK);
    ram.bytes[second] = 0x00u;

    CHECK(reopen() == 0);
    CHECK_EQ(log.used, second);
    CHECK_EQ(read_all(&seen), 1u);
    return 0;
}

static int case_cut_during_an_append(void)
{
    static const uint8_t payload[] = {1u, 2u, 3u, 4u};
    struct seen seen;
    uint32_t used;

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, payload, 1u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 2u, payload, 1u) == DEN_STATE_OK);
    used = log.used;

    /* The cut lands inside the third record's frame header: the write is
     * short, the append reports IO, and the log's end does not move. */
    ram.budget = 9;
    CHECK(den_state_log_append(&log, 1u, 3u, payload, 1u) == DEN_STATE_IO);
    ram.budget = -1;
    CHECK_EQ(log.used, used);

    /* A reboot sees two records and no hole. */
    CHECK(reopen() == 0);
    CHECK_EQ(log.used, used);
    CHECK_EQ(read_all(&seen), 2u);

    /* The torn tail is overwritten by the next append, not appended after. */
    CHECK(den_state_log_append(&log, 1u, 3u, payload, 1u) == DEN_STATE_OK);
    CHECK(reopen() == 0);
    CHECK_EQ(read_all(&seen), 3u);

    /* The same cut with the header already down, inside the payload. */
    used = log.used;
    ram.budget = FRAME_BYTES + 2u;
    CHECK(den_state_log_append(&log, 1u, 4u, payload,
                               (uint32_t)sizeof(payload)) == DEN_STATE_IO);
    ram.budget = -1;
    CHECK_EQ(log.used, used);
    CHECK(reopen() == 0);
    CHECK_EQ(read_all(&seen), 3u);
    return 0;
}

static int case_full_bank_refuses_without_writing(void)
{
    /* White box, deliberately: filling 32 MB through this API would take a
     * million appends to prove one comparison. */
    CHECK(formatted_log() == 0);
    log.used = DEN_STATE_BANK_BYTES - 8u;
    ram.writes = 0u;

    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_FULL);
    CHECK_EQ(ram.writes, 0u);
    return 0;
}

static int case_arguments_and_limits(void)
{
    static uint8_t big[DEN_STATE_MAX_PAYLOAD + 1u];
    struct den_state_media handle = media_handle();
    struct seen seen;

    /* A partition that was never formatted is corrupt, not silently
     * formatted where a caller might not have meant to. */
    ram_reset();
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_BYTES) ==
          DEN_STATE_CORRUPT);

    CHECK(den_state_log_format(NULL, &handle) == DEN_STATE_PARAM);
    CHECK(den_state_log_format(&log, NULL) == DEN_STATE_PARAM);

    CHECK(formatted_log() == 0);
    memset(big, 0, sizeof(big));
    CHECK(den_state_log_append(&log, 1u, 1u, NULL, 1u) == DEN_STATE_PARAM);
    CHECK(den_state_log_append(&log, 1u, 1u, big, (uint32_t)sizeof(big)) ==
          DEN_STATE_PARAM);
    CHECK_EQ(log.used, DEN_STATE_HEADER_BYTES);

    CHECK(den_state_log_append(&log, 1u, 1u, big, 8u) == DEN_STATE_OK);

    /* A scratch one byte too small refuses, and visits nothing. */
    memset(&seen, 0, sizeof(seen));
    CHECK(den_state_log_read(&log, scratch, 7u, collect_visit, &seen) ==
          DEN_STATE_NO_SCRATCH);
    CHECK_EQ(seen.count, 0u);
    CHECK_EQ(read_all(&seen), 1u);
    return 0;
}

static int case_medium_failure(void)
{
    static const uint8_t payload[] = {1u};
    struct den_state_media handle = media_handle();
    uint32_t used;

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, payload, 1u) == DEN_STATE_OK);
    used = log.used;

    /* A write that reports an error leaves the log where it was: a record that
     * was not written is not part of the log. */
    ram.fail_writes = 1;
    CHECK(den_state_log_append(&log, 1u, 2u, payload, 1u) == DEN_STATE_IO);
    ram.fail_writes = 0;
    CHECK_EQ(log.used, used);

    /* A read that reports an error is reported, not smoothed over. */
    ram.fail_reads = 1;
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_BYTES) ==
          DEN_STATE_IO);
    ram.fail_reads = 0;
    return 0;
}

static const struct den_test_case cases[] = {
    {"empty log", case_empty_log},
    {"append and walk", case_append_and_walk},
    {"reopen finds the prefix", case_reopen_finds_the_prefix},
    {"bad crc ends the prefix", case_bad_crc_ends_the_prefix},
    {"bad frame ends the prefix", case_bad_frame_ends_the_prefix},
    {"cut during an append", case_cut_during_an_append},
    {"full bank refuses without writing",
     case_full_bank_refuses_without_writing},
    {"arguments and limits", case_arguments_and_limits},
    {"medium failure", case_medium_failure},
};

int main(void)
{
    int result;

    ram.size = DEN_STATE_PARTITION_BYTES;
    ram.bytes = (uint8_t *)calloc(1u, (size_t)ram.size);
    if (ram.bytes == NULL) {
        fprintf(stderr, "state_log: cannot allocate the 64 MB partition\n");
        return 1;
    }
    result = den_test_run("state_log", cases,
                          (int)(sizeof(cases) / sizeof(cases[0])));
    free(ram.bytes);
    return result;
}
