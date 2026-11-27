/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The state log, including the two power cuts §14.8 case 1 names: one during an
 * append, one during a compaction.
 *
 * The medium is a byte array with a write budget. A budget that runs out
 * mid-write is exactly what a cut cable looks like to a driver — a short write,
 * not an error — and that is the case the design claims is harmless.
 */
#include "den_crc32c.h"
#include "den_state_log.h"
#include "storage_test.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SEEN_MAX 256u
#define PAYLOAD_MAX 8u
/* a record frame is 20 header bytes plus a two-byte payload in this suite */
#define FRAME_BYTES 22u
#define SCRATCH 128u
#define INDEX_BYTES 4096u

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

struct test_media {
    uint8_t *bytes;
    uint32_t size;
    int64_t budget; /* -1 unlimited, else bytes allowed before the cut */
    uint32_t writes;
    uint32_t flushes;
};

static struct test_media media;
static struct den_state_log log;
static uint8_t live_index[INDEX_BYTES];
static uint8_t scratch[SCRATCH];

static int32_t media_read(void *context, den_offset_t offset, void *buffer,
                          uint32_t length)
{
    struct test_media *m = (struct test_media *)context;

    if (offset > (den_offset_t)m->size)
        return -1;
    if ((den_offset_t)length > (den_offset_t)m->size - offset)
        return -1;
    memcpy(buffer, m->bytes + offset, length);
    return 0;
}

static int32_t media_write(void *context, den_offset_t offset, const void *data,
                           uint32_t length)
{
    struct test_media *m = (struct test_media *)context;
    uint32_t take = length;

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

static int32_t media_flush(void *context)
{
    struct test_media *m = (struct test_media *)context;

    ++m->flushes;
    return 0;
}

static struct den_state_media media_handle(void)
{
    struct den_state_media handle;

    handle.context = &media;
    handle.read = media_read;
    handle.write = media_write;
    handle.flush = media_flush;
    return handle;
}

static void media_reset(void)
{
    memset(media.bytes, 0, media.size);
    media.budget = -1;
    media.writes = 0;
    media.flushes = 0;
}

static int formatted_log(void)
{
    struct den_state_media handle = media_handle();

    media_reset();
    CHECK(den_state_log_format(&log, &handle) == DEN_STATE_OK);
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_BYTES) == DEN_STATE_OK);
    return 0;
}

static int reopen(void)
{
    struct den_state_media handle = media_handle();

    return den_state_log_open(&log, &handle, live_index, INDEX_BYTES) == DEN_STATE_OK
               ? 0
               : 1;
}

static den_state_status collect_visit(void *context, uint16_t type, uint32_t key,
                                      const void *payload, uint32_t length)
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

static uint32_t count_records(void)
{
    struct seen seen;
    struct den_state_log *current = &log;

    memset(&seen, 0, sizeof(seen));
    if (den_state_log_read(current, scratch, sizeof(scratch), collect_visit,
                          &seen) != DEN_STATE_OK)
        return 0xffffffffu;
    return seen.count;
}

/* ---------------------------------------------------------------- checksum */

static int test_crc32c_vectors(void)
{
    CHECK_U64(den_crc32c(0u, "", 0), 0u);
    CHECK_U64(den_crc32c(0u, "123456789", 9u), 0xe3069283u);
    /* The seed form is the same checksum as one call over the whole buffer. */
    CHECK_U64(den_crc32c(den_crc32c(0u, "12345", 5u), "6789", 4u), den_crc32c(0u, "123456789", 9u));
    return 0;
}

/* ------------------------------------------------------------------ layout */

static int test_open_unformatted_is_corrupt(void)
{
    struct den_state_media handle = media_handle();

    media_reset();
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_BYTES) ==
          DEN_STATE_CORRUPT);
    return 0;
}

static int test_format_is_empty(void)
{
    CHECK(formatted_log() == 0);
    CHECK_U64(count_records(), 0);
    return 0;
}

static int test_append_and_read_back(void)
{
    static const char first[] = "one";
    static const char second[] = "two";

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 10u, first, 3u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 2u, 10u, second, 3u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 11u, NULL, 0u) == DEN_STATE_OK);

    {
        struct seen seen;

        memset(&seen, 0, sizeof(seen));
        CHECK(den_state_log_read(&log, scratch, sizeof(scratch), collect_visit,
                                &seen) == DEN_STATE_OK);
        CHECK_U64(seen.count, 3);
        CHECK_U64(seen.records[0].type, 1);
        CHECK_U64(seen.records[0].key, 10);
        CHECK_U64(seen.records[0].length, 3);
        CHECK(memcmp(seen.records[0].payload, first, 3) == 0);
        CHECK_U64(seen.records[1].type, 2);
        CHECK(memcmp(seen.records[1].payload, second, 3) == 0);
        CHECK_U64(seen.records[2].length, 0);
    }
    return 0;
}

static int test_reopen_finds_the_prefix(void)
{
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 3u, "c", 1u) == DEN_STATE_OK);
    CHECK(reopen() == 0);
    CHECK_U64(count_records(), 3);
    return 0;
}

/* -------------------------------------------------- §14.8 case 1: the append */

static int test_cut_during_an_append(void)
{
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_OK);

    /* The cut lands inside the third record's header. */
    media.budget = 9;
    CHECK(den_state_log_append(&log, 1u, 3u, "c", 1u) == DEN_STATE_IO);
    media.budget = -1;

    /* The old log is what a reboot sees: two records, not a hole. */
    CHECK(reopen() == 0);
    CHECK_U64(count_records(), 2);

    /* And the torn tail is simply overwritten by the next append. */
    CHECK(den_state_log_append(&log, 1u, 3u, "c", 1u) == DEN_STATE_OK);
    CHECK(reopen() == 0);
    CHECK_U64(count_records(), 3);
    return 0;
}

static int test_cut_inside_a_payload(void)
{
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);

    /* Header and two of four payload bytes reach the medium. */
    media.budget = 20 + 2;
    CHECK(den_state_log_append(&log, 1u, 2u, "bcde", 4u) == DEN_STATE_IO);
    media.budget = -1;

    CHECK(reopen() == 0);
    CHECK_U64(count_records(), 1);
    return 0;
}

static int test_bad_crc_ends_the_prefix(void)
{
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "aaaa", 4u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 2u, "bbbb", 4u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 3u, "cccc", 4u) == DEN_STATE_OK);

    /* One byte of the second record's payload is wrong: the scan stops before
       it, and the records after it become unreachable rather than trusted. */
    media.bytes[DEN_STATE_HEADER_BYTES + 24u + 20u + 1u] ^= 0xffu;

    CHECK(reopen() == 0);
    CHECK_U64(count_records(), 1);
    return 0;
}

static int test_full_bank_refuses_without_writing(void)
{
    CHECK(formatted_log() == 0);
    /* White box, and deliberately so: filling 32 MB through this API would take
       a million appends to prove one comparison. */
    log.used = DEN_STATE_BANK_BYTES - 8u;
    media.writes = 0;

    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_FULL);
    CHECK_U64(media.writes, 0);
    return 0;
}

static int test_append_parameters(void)
{
    static uint8_t big[DEN_STATE_MAX_PAYLOAD + 1u];

    CHECK(formatted_log() == 0);
    memset(big, 0, sizeof(big));
    CHECK(den_state_log_append(&log, 1u, 1u, NULL, 1u) == DEN_STATE_PARAM);
    CHECK(den_state_log_append(&log, 1u, 1u, big, sizeof(big)) ==
          DEN_STATE_PARAM);
    return 0;
}

static int test_read_needs_a_big_enough_scratch(void)
{
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "abcdefgh", 8u) == DEN_STATE_OK);

    {
        struct seen seen;

        memset(&seen, 0, sizeof(seen));
        CHECK(den_state_log_read(&log, scratch, 4u, collect_visit, &seen) ==
              DEN_STATE_NO_SCRATCH);
        CHECK_U64(seen.count, 0);
    }
    return 0;
}

/* ------------------------------------------------ §14.8 case 1: compaction */

static int fill_ten_keys(uint32_t rounds)
{
    uint32_t round;
    uint32_t key;
    char payload[4];

    for (round = 0; round < rounds; ++round) {
        for (key = 0; key < 10u; ++key) {
            payload[0] = (char)('a' + key);
            payload[1] = (char)('0' + (round % 10u));
            CHECK(den_state_log_append(&log, 1u, key, payload, 2u) ==
                  DEN_STATE_OK);
        }
    }
    return 0;
}

static int check_live_set(uint32_t rounds)
{
    struct seen seen;
    uint32_t i;
    uint32_t seen_keys = 0;
    uint32_t mask = 0;

    memset(&seen, 0, sizeof(seen));
    CHECK(den_state_log_read(&log, scratch, sizeof(scratch), collect_visit,
                            &seen) == DEN_STATE_OK);
    CHECK_U64(seen.count, 10);
    for (i = 0; i < seen.count; ++i) {
        const struct seen_record *record = &seen.records[i];
        CHECK(record->key < 10u);
        CHECK_U64(record->length, 2);
        CHECK_U64(record->payload[0], (uint8_t)('a' + record->key));
        CHECK_U64(record->payload[1], (uint8_t)('0' + ((rounds - 1u) % 10u)));
        mask |= 1u << record->key;
        ++seen_keys;
    }
    CHECK_U64(seen_keys, 10);
    CHECK_U64(mask, 0x3ffu); /* every key present exactly once, or the mask lies */
    return 0;
}

static int test_compact_keeps_the_live_set(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(10u) == 0);
    CHECK_U64(count_records(), 100);

    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    CHECK_U64(log.bank, DEN_STATE_BANK_BYTES);
    CHECK_U64(log.sequence, 1);

    /* The old bank's header is gone, so a stale generation cannot win. */
    CHECK(reopen() == 0);
    CHECK_U64(log.bank, DEN_STATE_BANK_BYTES);
    CHECK(check_live_set(10u) == 0);
    return 0;
}

static int test_compact_is_idempotent(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(6u) == 0);

    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    CHECK(check_live_set(6u) == 0);

    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    CHECK_U64(log.bank, 0u);
    CHECK_U64(log.sequence, 2);
    CHECK(check_live_set(6u) == 0);
    return 0;
}

static int test_cut_during_compaction(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(4u) == 0);

    /* Room for the frames of one key, then the cable is pulled. */
    media.budget = FRAME_BYTES;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_IO);
    media.budget = -1;

    /* The old bank is still the log: none of its 40 records was touched. */
    CHECK(reopen() == 0);
    CHECK_U64(log.bank, 0u);
    CHECK_U64(count_records(), 40);
    return 0;
}

static int test_cut_at_the_commit(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(3u) == 0);

    /* All ten frames land, and the new bank's header is torn. */
    media.budget = 10u * FRAME_BYTES + 4u;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_IO);
    media.budget = -1;

    CHECK(reopen() == 0);
    CHECK_U64(log.bank, 0u);
    CHECK_U64(count_records(), 30);
    return 0;
}

static int test_append_after_compaction(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(2u) == 0);
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 2u, 99u, "x", 1u) == DEN_STATE_OK);

    CHECK(reopen() == 0);
    CHECK_U64(count_records(), 11);
    return 0;
}

static int test_compact_without_an_index(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(2u) == 0);
    media.writes = 0;

    log.index = NULL;
    log.index_bytes = 0u;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) ==
          DEN_STATE_NO_ARENA);
    CHECK_U64(media.writes, 0);

    log.index = live_index;
    log.index_bytes = INDEX_BYTES;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    return 0;
}

int main(void)
{
    static const struct storage_case cases[] = {
        { "crc32c vectors", test_crc32c_vectors },
        { "open unformatted is corrupt", test_open_unformatted_is_corrupt },
        { "format is empty", test_format_is_empty },
        { "append and read back", test_append_and_read_back },
        { "reopen finds the prefix", test_reopen_finds_the_prefix },
        { "cut during an append", test_cut_during_an_append },
        { "cut inside a payload", test_cut_inside_a_payload },
        { "bad crc ends the prefix", test_bad_crc_ends_the_prefix },
        { "full bank refuses without writing", test_full_bank_refuses_without_writing },
        { "append parameters", test_append_parameters },
        { "read needs a big enough scratch", test_read_needs_a_big_enough_scratch },
        { "compact keeps the live set", test_compact_keeps_the_live_set },
        { "compact is idempotent", test_compact_is_idempotent },
        { "cut during compaction", test_cut_during_compaction },
        { "cut at the commit", test_cut_at_the_commit },
        { "append after compaction", test_append_after_compaction },
        { "compact without an index", test_compact_without_an_index },
    };
    int result;

    media.size = DEN_STATE_PARTITION_BYTES;
    media.bytes = (uint8_t *)calloc(1u, (size_t)media.size);
    if (media.bytes == NULL) {
        fprintf(stderr, "state log: cannot allocate the partition\n");
        return 1;
    }
    result = storage_run("state log", cases,
                          (int)(sizeof(cases) / sizeof(cases[0])));
    free(media.bytes);
    return result;
}
