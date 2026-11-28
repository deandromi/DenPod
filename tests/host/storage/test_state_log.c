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

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SEEN_MAX 256u
#define PAYLOAD_MAX 8u
/* a record frame is 20 header bytes plus a two-byte payload in this suite */
#define FRAME_BYTES 22u
#define SCRATCH 128u
/* 4096 bytes of arena is 341 slots, and compact rounds that to 256. */
#define INDEX_SLOTS 341u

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
static union den_state_index_slot live_index[INDEX_SLOTS];
static uint8_t scratch[SCRATCH];

static int32_t media_read(void *context, uint64_t offset, void *buffer,
                          uint32_t length)
{
    struct test_media *m = (struct test_media *)context;

    if (offset > (uint64_t)m->size)
        return -1;
    if ((uint64_t)length > (uint64_t)m->size - offset)
        return -1;
    memcpy(buffer, m->bytes + offset, length);
    return 0;
}

static int32_t media_write(void *context, uint64_t offset, const void *data,
                           uint32_t length)
{
    struct test_media *m = (struct test_media *)context;
    uint32_t take = length;

    if (offset > (uint64_t)m->size)
        return -1;
    if ((uint64_t)length > (uint64_t)m->size - offset)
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
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_SLOTS) ==
          DEN_STATE_OK);
    return 0;
}

static int reopen(void)
{
    struct den_state_media handle = media_handle();

    return den_state_log_open(&log, &handle, live_index, INDEX_SLOTS) ==
                   DEN_STATE_OK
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
    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_SLOTS) ==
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

    /* The clean-end write lands, the frame header lands, and two of the four
     * payload bytes reach the medium before the cable is pulled. */
    media.budget = 4 + 20 + 2;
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

    /*
     * The bank the second compaction wrote into is the one that held the first
     * compaction's records. Reopening from the medium must see the live set and
     * not the generation that was there before: before the clean-end rule this
     * was exactly the case that read stale frames back in.
     */
    CHECK(reopen() == 0);
    CHECK_U64(log.bank, 0u);
    CHECK_U64(log.sequence, 2);
    CHECK(check_live_set(6u) == 0);
    return 0;
}

static int test_cut_during_compaction(void)
{
    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(4u) == 0);

    /* Room for the target's opening clean end and part of one frame, then the
     * cable is pulled. */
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

    /*
     * Every copied frame is preceded by its four-byte clean end; all ten land,
     * then four bytes of the new bank's header and the cable is pulled.
     */
    media.budget = 4u + 10u * (4u + FRAME_BYTES) + 4u;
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
    log.index_capacity = 0u;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) ==
          DEN_STATE_NO_ARENA);
    CHECK_U64(media.writes, 0);

    log.index = live_index;
    log.index_capacity = 256u; /* what open computed for 341 slots */
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    return 0;
}

/*
 * An index that is present but too small. The live-set pass is complete before
 * the target bank is touched, so the refusal costs no write and the old log is
 * still the one that reads back.
 */
static int test_compact_with_a_full_index_refuses(void)
{
    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 3u, "c", 1u) == DEN_STATE_OK);

    log.index_capacity = 2u; /* two slots, three live keys */
    media.writes = 0;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) ==
          DEN_STATE_NO_ARENA);
    CHECK_U64(media.writes, 0u);
    CHECK_U64(count_records(), 3u);
    return 0;
}

/* ------------------------------------------------------- the clean end */

/*
 * Format is the one call allowed to destroy a bank without appending to it, and
 * it must destroy both. A live log here has already compacted, so bank 1 holds
 * records with valid CRCs; after a format the reopen must find none of them.
 */
static int test_format_over_a_live_bank_leaves_nothing(void)
{
    struct den_state_media handle = media_handle();

    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(2u) == 0);
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    CHECK_U64(log.bank, DEN_STATE_BANK_BYTES);
    CHECK_U64(count_records(), 10);

    CHECK(den_state_log_format(&log, &handle) == DEN_STATE_OK);

    CHECK(reopen() == 0);
    CHECK_U64(log.bank, 0u);
    CHECK_U64(log.sequence, 0u);
    CHECK_U64(count_records(), 0u);
    return 0;
}

/*
 * A cut exactly between format's two header writes. Both record areas have been
 * cleared by then, so bank 1's old header — the higher sequence, and therefore
 * the one open chooses — still cannot produce a record. The old bank may win the
 * header comparison; its contents may not win.
 */
static int test_format_cut_between_the_headers(void)
{
    struct den_state_media handle = media_handle();

    CHECK(formatted_log() == 0);
    CHECK(fill_ten_keys(2u) == 0);
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    CHECK_U64(log.bank, DEN_STATE_BANK_BYTES);
    CHECK_U64(log.sequence, 1u);

    /* Two 4-byte clean ends, a flush, then only the first bank's header. */
    media.budget = 2u * 4u + DEN_BANK_HEADER_BYTES;
    CHECK(den_state_log_format(&log, &handle) == DEN_STATE_IO);
    media.budget = -1;
    CHECK_U64(log.open, 0u);

    CHECK(reopen() == 0);
    CHECK_U64(log.bank, DEN_STATE_BANK_BYTES);
    CHECK_U64(log.sequence, 1u);
    CHECK_U64(count_records(), 0u);
    return 0;
}

/* ------------------------------------------------------------ fail-closed */

static int test_a_failed_open_closes_the_log(void)
{
    struct den_state_media handle = media_handle();

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);

    /* Neither header can be believed, so open refuses. */
    memset(media.bytes, 0, DEN_BANK_HEADER_BYTES);
    memset(media.bytes + DEN_STATE_BANK_BYTES, 0, DEN_BANK_HEADER_BYTES);
    media.writes = 0;

    CHECK(den_state_log_open(&log, &handle, live_index, INDEX_SLOTS) ==
          DEN_STATE_CORRUPT);
    CHECK_U64(log.open, 0u);

    /* The old handle must not still append into the medium it failed to open. */
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_PARAM);
    CHECK_U64(media.writes, 0u);
    return 0;
}

static int test_a_failed_format_closes_the_log(void)
{
    struct den_state_media handle = media_handle();

    CHECK(formatted_log() == 0);
    CHECK(den_state_log_append(&log, 1u, 1u, "a", 1u) == DEN_STATE_OK);

    /* Not one byte of the clean end can be written. */
    media.budget = 0;
    CHECK(den_state_log_format(&log, &handle) == DEN_STATE_IO);
    media.budget = -1;
    CHECK_U64(log.open, 0u);

    media.writes = 0;
    CHECK(den_state_log_append(&log, 1u, 2u, "b", 1u) == DEN_STATE_PARAM);
    CHECK_U64(media.writes, 0u);
    return 0;
}

/* ---------------------------------------------------- the typed index arena */

/*
 * The slot is exactly the 12 bytes the frame fields need, and the union's
 * alignment is a uint32_t's. That is what makes a word access into the table
 * legal on ARM926; a void* API let a byte array be cast to this shape, and the
 * fault arrived on the device rather than here.
 */
static int test_index_slot_layout(void)
{
    struct probe {
        uint8_t before;
        union den_state_index_slot slot;
    };

    CHECK_U64(sizeof(union den_state_index_slot), 12u);
    CHECK_U64(offsetof(union den_state_index_slot, entry.offset), 0u);
    CHECK_U64(offsetof(union den_state_index_slot, entry.key), 4u);
    CHECK_U64(offsetof(union den_state_index_slot, entry.type), 8u);
    CHECK_U64(offsetof(union den_state_index_slot, entry.used), 10u);
    CHECK_U64(offsetof(struct probe, slot), 4u);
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
        { "compact with a full index refuses",
          test_compact_with_a_full_index_refuses },
        { "format over a live bank leaves nothing",
          test_format_over_a_live_bank_leaves_nothing },
        { "format cut between the headers", test_format_cut_between_the_headers },
        { "a failed open closes the log", test_a_failed_open_closes_the_log },
        { "a failed format closes the log", test_a_failed_format_closes_the_log },
        { "the index slot is 12 aligned bytes", test_index_slot_layout },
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
