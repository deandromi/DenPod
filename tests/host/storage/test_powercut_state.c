/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * An exhaustive power-cut sweep for the state log (DenPod.md §14.8 case 1).
 *
 * `test_state_log.c` cuts the medium at a handful of remembered offsets. This
 * suite does not remember them: it replays the whole byte budget of an append
 * and of a compaction, one byte at a time, and reopens the log from the image
 * each cut leaves behind.
 *
 * The medium is the same byte array with a write budget that suite uses: a
 * budget that runs out mid-write is exactly what a pulled cable looks like to a
 * driver — a short write, not an error — and the state log's three promises in
 * den_state_log.h are claims about every such cut, not about the ones a test
 * happened to pick.
 *
 * The three cases:
 *   1. append: every byte of a two-frame append, from 0 to the last byte. At
 *      every cut the prior records must be byte-exact, the frame being written
 *      must be either wholly old or wholly new, and the log must be writable
 *      again afterwards.
 *   2. compaction: every byte of a compaction — the target's clean end, each
 *      copied frame, the sequence bump, the old header's clear. The pre-cut
 *      live set may never lose a record, and the log must survive two further
 *      append/compact cycles.
 *   3. a torn CRC: single-bit corruption at every byte and bit of every valid
 *      frame, and of a deliberately torn tail. The scan must stop before the
 *      damage and return the valid prefix unchanged.
 */
#include "den_state_log.h"
#include "storage_test.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PAYLOAD_LEN 2u
#define FRAME_HEADER_BYTES 20u
#define FRAME_BYTES (FRAME_HEADER_BYTES + PAYLOAD_LEN)
#define TERMINATOR_BYTES 4u
#define APPEND_BYTES (TERMINATOR_BYTES + FRAME_BYTES)
#define SCRATCH 64u
/* 341 slots, which open() rounds down to a 256-slot table. */
#define INDEX_SLOTS 341u
#define KEY_MAX 512u

struct test_media {
    uint8_t *bytes;
    uint32_t size;
    int64_t budget; /* -1 unlimited, else bytes allowed before the cut */
    int64_t written; /* bytes actually accepted, so a sweep can size itself */
    uint32_t writes;
    uint32_t flushes;
};

struct live_map {
    uint8_t present[KEY_MAX];
    uint32_t length[KEY_MAX];
    uint8_t payload[KEY_MAX][PAYLOAD_LEN];
    uint32_t records; /* every record visited, duplicates included */
    uint32_t others;  /* records whose key would not fit the map */
};

static struct test_media media;
static struct den_state_log log;
static union den_state_index_slot live_index[INDEX_SLOTS];
static uint8_t scratch[SCRATCH];
static struct live_map live;
static uint8_t *snapshot;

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
    m->written += (int64_t)take;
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
    media.written = 0;
    media.writes = 0;
    media.flushes = 0;
}

/* Put the medium back to a saved image, as if the reboot found that disk. */
static void media_load(void)
{
    memcpy(media.bytes, snapshot, media.size);
    media.budget = -1;
    media.written = 0;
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

static den_state_status map_visit(void *context, uint16_t type, uint32_t key,
                                  const void *payload, uint32_t length)
{
    struct live_map *map = (struct live_map *)context;

    (void)type;
    if (length > PAYLOAD_LEN)
        return DEN_STATE_PARAM;
    ++map->records;
    if (key >= KEY_MAX) {
        ++map->others;
        return DEN_STATE_OK;
    }
    map->present[key] = 1u;
    map->length[key] = length;
    if (length > 0u)
        memcpy(map->payload[key], payload, length);
    return DEN_STATE_OK;
}

/* Read the active bank and keep the last record for each key. */
static den_state_status read_map(void)
{
    memset(&live, 0, sizeof(live));
    return den_state_log_read(&log, scratch, sizeof(scratch), map_visit, &live);
}

static uint32_t map_present_count(const struct live_map *map)
{
    uint32_t count = 0u;
    uint32_t key;

    for (key = 0u; key < KEY_MAX; ++key) {
        if (map->present[key] != 0u)
            ++count;
    }
    return count;
}

static int check_value(const struct live_map *map, uint32_t key,
                       const uint8_t *expected, uint32_t length)
{
    CHECK(map->present[key] != 0u);
    CHECK_U64(map->length[key], length);
    CHECK(memcmp(map->payload[key], expected, length) == 0);
    return 0;
}

/* A value fixed by the sweep, so a cut cannot hide behind the same bytes. */
static void live_value(uint32_t key, uint32_t round, uint8_t out[PAYLOAD_LEN])
{
    out[0] = (uint8_t)('a' + (key - 1u));
    out[1] = (uint8_t)('0' + (round % 10u));
}

static void flip_bit(uint32_t offset, uint32_t bit)
{
    uint8_t mask = (uint8_t)(1u << bit);

    media.bytes[offset] = (uint8_t)(media.bytes[offset] ^ mask);
}

/* ------------------------------------------------------ the append sweep */

/*
 * The live set before the append: keys 1..6. The append intends to replace key 2
 * and add key 7. At a cut, key 2 is the old value or the new one and nothing
 * else; keys 1, 3, 4, 5, 6 are untouched; key 7 is wholly absent or wholly
 * present. A half-written payload is the failure this rejects.
 */
static int check_append_cut(const struct live_map *map,
                            const uint8_t pre[][PAYLOAD_LEN],
                            const uint8_t *over2, const uint8_t *new7,
                            uint32_t *key7_present)
{
    uint32_t key;
    uint32_t present = 0u;

    CHECK_U64(map->others, 0u);
    for (key = 1u; key <= 6u; ++key) {
        if (key == 2u)
            continue;
        CHECK(check_value(map, key, pre[key], PAYLOAD_LEN) == 0);
        ++present;
    }

    /* The record under the cut: exactly one of the two whole payloads. */
    CHECK(map->present[2] != 0u);
    CHECK_U64(map->length[2], PAYLOAD_LEN);
    CHECK(memcmp(map->payload[2], pre[2], PAYLOAD_LEN) == 0 ||
          memcmp(map->payload[2], over2, PAYLOAD_LEN) == 0);
    ++present;

    *key7_present = map->present[7] != 0u ? 1u : 0u;
    if (*key7_present != 0u) {
        CHECK(check_value(map, 7u, new7, PAYLOAD_LEN) == 0);
        ++present;
    }
    CHECK_U64(map_present_count(map), present);
    return 0;
}

/*
 * After recovery the log is appended to again: key 2 is overwritten, key 8 is
 * new. Whatever the cut left (a torn tail included) must be overwritten cleanly.
 */
static int check_after_recovery(const struct live_map *map,
                                const uint8_t pre[][PAYLOAD_LEN],
                                const uint8_t *over2b, const uint8_t *new7,
                                const uint8_t *new8, uint32_t key7_was_present)
{
    uint32_t key;
    uint32_t present = 0u;

    CHECK_U64(map->others, 0u);
    for (key = 1u; key <= 6u; ++key) {
        if (key == 2u)
            continue;
        CHECK(check_value(map, key, pre[key], PAYLOAD_LEN) == 0);
        ++present;
    }
    CHECK(check_value(map, 2u, over2b, PAYLOAD_LEN) == 0);
    ++present;
    if (key7_was_present != 0u) {
        CHECK(check_value(map, 7u, new7, PAYLOAD_LEN) == 0);
        ++present;
    } else {
        CHECK(map->present[7] == 0u);
    }
    CHECK(check_value(map, 8u, new8, PAYLOAD_LEN) == 0);
    ++present;
    CHECK_U64(map_present_count(map), present);
    return 0;
}

static int test_append_powercut_sweep(void)
{
    static const uint8_t over2[PAYLOAD_LEN] = { 'N', '2' };
    static const uint8_t new7[PAYLOAD_LEN] = { 'N', '7' };
    static const uint8_t over2b[PAYLOAD_LEN] = { 'Z', '2' };
    static const uint8_t new8[PAYLOAD_LEN] = { 'E', '8' };
    uint8_t pre[7][PAYLOAD_LEN];
    uint32_t key;
    uint32_t total;
    uint32_t cut;

    CHECK(formatted_log() == 0);
    for (key = 1u; key <= 6u; ++key) {
        pre[key][0] = (uint8_t)('b' + key);
        pre[key][1] = (uint8_t)('1' + key);
        CHECK(den_state_log_append(&log, 1u, key, pre[key], PAYLOAD_LEN) ==
              DEN_STATE_OK);
    }
    CHECK_U64(log.used, DEN_STATE_HEADER_BYTES + 6u * FRAME_BYTES);
    memcpy(snapshot, media.bytes, media.size);

    /* Size the sweep from a clean run, not from a remembered constant. */
    media.budget = -1;
    media.written = 0;
    CHECK(den_state_log_append(&log, 1u, 2u, over2, PAYLOAD_LEN) ==
          DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 7u, new7, PAYLOAD_LEN) == DEN_STATE_OK);
    total = (uint32_t)media.written;
    CHECK_U64(total, 2u * APPEND_BYTES);

    for (cut = 0u; cut <= total; ++cut) {
        uint32_t key7_present = 0u;

        media_load();
        CHECK(reopen() == 0);
        media.budget = (int64_t)cut;
        media.written = 0;
        /* The return is the cut: half the offsets report IO by design. */
        (void)den_state_log_append(&log, 1u, 2u, over2, PAYLOAD_LEN);
        (void)den_state_log_append(&log, 1u, 7u, new7, PAYLOAD_LEN);
        media.budget = -1;

        CHECK(reopen() == 0);
        CHECK(read_map() == DEN_STATE_OK);
        CHECK(check_append_cut(&live, pre, over2, new7, &key7_present) == 0);

        /* Writable again: an overwrite and a new key, both clean. */
        CHECK(den_state_log_append(&log, 1u, 2u, over2b, PAYLOAD_LEN) ==
              DEN_STATE_OK);
        CHECK(den_state_log_append(&log, 1u, 8u, new8, PAYLOAD_LEN) ==
              DEN_STATE_OK);
        CHECK(reopen() == 0);
        CHECK(read_map() == DEN_STATE_OK);
        CHECK(check_after_recovery(&live, pre, over2b, new7, new8,
                                  key7_present) == 0);
    }
    return 0;
}

/* -------------------------------------------------- the compaction sweep */

/* Fill bank 0 with six rounds of ten keys, so the live set is ten records. */
static int fill_six_rounds(void)
{
    uint32_t round;
    uint32_t key;
    uint8_t value[PAYLOAD_LEN];

    for (round = 0u; round < 6u; ++round) {
        for (key = 1u; key <= 10u; ++key) {
            live_value(key, round, value);
            CHECK(den_state_log_append(&log, 1u, key, value, PAYLOAD_LEN) ==
                  DEN_STATE_OK);
        }
    }
    return 0;
}

/* The live set after the fill, plus any records a later cycle appended. */
static int check_live(const struct live_map *map, uint32_t total)
{
    uint8_t expect[PAYLOAD_LEN];
    uint32_t key;

    CHECK_U64(map->others, 0u);
    for (key = 1u; key <= 10u && key <= total; ++key) {
        live_value(key, 5u, expect);
        CHECK(check_value(map, key, expect, PAYLOAD_LEN) == 0);
    }
    for (key = 11u; key <= total; ++key) {
        live_value(key, key - 5u, expect);
        CHECK(check_value(map, key, expect, PAYLOAD_LEN) == 0);
    }
    CHECK_U64(map_present_count(map), total);
    return 0;
}

static int test_compaction_powercut_sweep(void)
{
    uint8_t value[PAYLOAD_LEN];
    uint32_t total;
    uint32_t cut;

    CHECK(formatted_log() == 0);
    CHECK(fill_six_rounds() == 0);
    CHECK_U64(log.bank, 0u);
    CHECK_U64(log.used, DEN_STATE_HEADER_BYTES + 60u * FRAME_BYTES);
    memcpy(snapshot, media.bytes, media.size);

    /* Measure one complete compaction, then replay it byte by byte. */
    media.budget = -1;
    media.written = 0;
    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) == DEN_STATE_OK);
    total = (uint32_t)media.written;
    CHECK(total > 0u);

    for (cut = 0u; cut <= total; ++cut) {
        media_load();
        CHECK(reopen() == 0);
        media.budget = (int64_t)cut;
        media.written = 0;
        /* Every offset before the commit reports IO; that is the cut. */
        (void)den_state_log_compact(&log, scratch, sizeof(scratch));
        media.budget = -1;

        /*
         * The pre-cut live set is never lost: the old bank still wins until the
         * new header is whole, and from then the new bank holds the same ten
         * records. A torn target is unreachable behind its clean end.
         */
        CHECK(reopen() == 0);
        CHECK(read_map() == DEN_STATE_OK);
        CHECK(check_live(&live, 10u) == 0);

        /* Still a log: append and compact twice, flipping the active bank. */
        live_value(11u, 6u, value);
        CHECK(den_state_log_append(&log, 1u, 11u, value, PAYLOAD_LEN) ==
              DEN_STATE_OK);
        CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) ==
              DEN_STATE_OK);
        live_value(12u, 7u, value);
        CHECK(den_state_log_append(&log, 1u, 12u, value, PAYLOAD_LEN) ==
              DEN_STATE_OK);
        CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) ==
              DEN_STATE_OK);

        CHECK(reopen() == 0);
        CHECK(read_map() == DEN_STATE_OK);
        CHECK(check_live(&live, 12u) == 0);
    }
    return 0;
}

/* ----------------------------------------- the torn CRC / bit-flip sweep */

/*
 * A single flipped bit in a frame's first sixteen header bytes, its payload or
 * its CRC makes the frame unreadable — the CRC distance is one, so no single
 * input bit can leave it unchanged. The scan must stop before the damaged frame
 * and return the records in front of it, never a repaired or truncated one.
 */
static int check_prefix(const struct live_map *map,
                        const uint8_t payload[][PAYLOAD_LEN], uint32_t count)
{
    uint32_t key;

    CHECK_U64(map->others, 0u);
    for (key = 1u; key <= count; ++key)
        CHECK(check_value(map, key, payload[key], PAYLOAD_LEN) == 0);
    CHECK_U64(map_present_count(map), count);
    return 0;
}

static int test_torn_crc_bitflip_sweep(void)
{
    uint8_t payload[5][PAYLOAD_LEN];
    uint8_t torn[10];
    uint32_t key;
    uint32_t record;
    uint32_t byte;
    uint32_t bit;
    uint32_t offset;
    uint32_t torn_start;

    CHECK(formatted_log() == 0);
    for (key = 1u; key <= 4u; ++key) {
        payload[key][0] = (uint8_t)('a' + key);
        payload[key][1] = (uint8_t)('0' + key);
        CHECK(den_state_log_append(&log, 1u, key, payload[key], PAYLOAD_LEN) ==
              DEN_STATE_OK);
    }
    CHECK_U64(log.used, DEN_STATE_HEADER_BYTES + 4u * FRAME_BYTES);

    /* Every bit of every byte of each whole frame. */
    for (record = 0u; record < 4u; ++record) {
        uint32_t base = DEN_STATE_HEADER_BYTES + record * FRAME_BYTES;

        for (byte = 0u; byte < FRAME_BYTES; ++byte) {
            for (bit = 0u; bit < 8u; ++bit) {
                offset = base + byte;
                flip_bit(offset, bit);
                CHECK(reopen() == 0);
                CHECK(read_map() == DEN_STATE_OK);
                CHECK_U64(live.records, record);
                CHECK(check_prefix(&live, payload, record) == 0);
                flip_bit(offset, bit); /* put the byte back, read-only reopen */
            }
        }
    }

    /* The last reopen saw the last damaged frame; open over the restored image
     * so the torn append starts at the real end of the prefix. */
    CHECK(reopen() == 0);
    CHECK_U64(log.used, DEN_STATE_HEADER_BYTES + 4u * FRAME_BYTES);

    /* Now a genuinely torn tail: clean end, whole header, half the payload. */
    for (key = 0u; key < 10u; ++key)
        torn[key] = (uint8_t)('A' + key);
    media.budget = (int64_t)(TERMINATOR_BYTES + FRAME_HEADER_BYTES + 5u);
    CHECK(den_state_log_append(&log, 1u, 5u, torn, 10u) == DEN_STATE_IO);
    media.budget = -1;

    /*
     * The torn frame's 30 bytes plus its clean end: flipping any one of them
     * must leave the four whole records in front and no fifth record behind.
     */
    torn_start = DEN_STATE_HEADER_BYTES + 4u * FRAME_BYTES;
    for (byte = 0u; byte < FRAME_HEADER_BYTES + 10u + TERMINATOR_BYTES; ++byte) {
        for (bit = 0u; bit < 8u; ++bit) {
            offset = torn_start + byte;
            flip_bit(offset, bit);
            CHECK(reopen() == 0);
            CHECK(read_map() == DEN_STATE_OK);
            CHECK_U64(live.records, 4u);
            CHECK(check_prefix(&live, payload, 4u) == 0);
            flip_bit(offset, bit);
        }
    }
    return 0;
}

int main(void)
{
    static const struct storage_case cases[] = {
        { "append power-cut sweep", test_append_powercut_sweep },
        { "compaction power-cut sweep", test_compaction_powercut_sweep },
        { "torn crc bit-flip sweep", test_torn_crc_bitflip_sweep },
    };
    int result;

    media.size = DEN_STATE_PARTITION_BYTES;
    media.bytes = (uint8_t *)calloc(1u, (size_t)media.size);
    snapshot = (uint8_t *)calloc(1u, (size_t)media.size);
    if (media.bytes == NULL || snapshot == NULL) {
        fprintf(stderr, "power-cut state: cannot allocate the partition\n");
        free(media.bytes);
        free(snapshot);
        return 1;
    }
    result = storage_run("power-cut state", cases,
                         (int)(sizeof(cases) / sizeof(cases[0])));
    free(media.bytes);
    free(snapshot);
    return result;
}
