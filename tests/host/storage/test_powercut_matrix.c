/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The exhaustive §14.8 matrix, the cases test_powercut_state.c does not cover.
 *
 * That suite cuts one two-frame append, one compaction and every bit of every
 * frame's CRC. This one adds the four shapes the crash matrix needs to be
 * believed:
 *
 *   1. multi-sector payloads. 600 bytes and DEN_STATE_MAX_PAYLOAD (1024) cross
 *      the 512-byte sector line, so a cut lands inside a payload that is longer
 *      than the medium's own write unit, not only inside a 22-byte frame. Every
 *      byte of the append is cut, and after every cut the log is appended to
 *      again: a torn tail that cannot be overwritten is a log that never heals.
 *
 *   2. a bank reused by a second compaction. Bank 0 is filled (generation 1),
 *      compacted into bank 1 (generation 2), updated, and compacted *back* into
 *      bank 0 while bank 0 still holds CRC-valid generation-1 frames. The clean
 *      end is the only thing that makes those frames unreachable; a cut that
 *      exposed one would resurrect a deleted record. Every visited record is
 *      checked against the live set, so a ghost is a failure, not a number.
 *
 *   3. a failed flush. The write reaches the medium but the flush says the
 *      cache did not make it durable; the two possible outcomes (the bytes are
 *      gone, or they landed anyway) must both reopen to a CRC-intact prefix.
 *      A targeted subset of that model persists an append's frame sectors
 *      while losing its terminator sector, over a reused bank whose former
 *      generation holds a CRC-valid frame exactly at the append's end: the
 *      reopen may show the old prefix or the prefix plus the new record,
 *      never the stale frame.
 *
 *   4. the boot state's two writes, swept at every byte of both copies, over
 *      three backgrounds (zeroed, erased 0xFF, and an older valid copy). The
 *      proven slot may never be lost and choose() may never answer
 *      DEN_REFUSE_NO_IMAGE.
 *
 * The medium is a byte array with a write budget, exactly as in
 * test_powercut_state.c: a budget that runs out mid-write is what a pulled
 * cable looks like to a driver, a short write rather than an error. A restore
 * undoes the journal of writes a pass performed, in reverse, because a 64 MB
 * memcpy (or even a 32 MB one, once compaction clears the far header) per cut
 * would turn a proof into a timeout.
 */
#include "den_bootstate.h"
#include "den_crc32c.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_state_log.h"
#include "storage_test.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PAYLOAD_MAX DEN_STATE_MAX_PAYLOAD
#define KEY_MAX 32u
#define INDEX_SLOTS 341u
#define SCRATCH PAYLOAD_MAX
#define JOURNAL_MAX 128u
#define ALLOWED_MAX 40u
#define FLUSH_DROP_NONE 0xffffffffu

/* ------------------------------------------------------------ the medium */

struct journal_write {
    uint32_t offset;
    uint32_t length;
    uint8_t old[PAYLOAD_MAX + 32u];
};

/*
 * Every write since the last checkpoint is kept with the bytes it replaced.
 * `flush_mark` is the first entry a successful flush has not made durable, so
 * a flush that fails can either drop that tail (the cache lost it) or keep it
 * (it reached the platter anyway) and both are modelled.
 */
struct test_media {
    uint8_t *bytes;
    uint32_t size;
    int64_t budget; /* -1 unlimited, else bytes allowed before the cut */
    int64_t written; /* bytes actually accepted, so a sweep can size itself */
    uint32_t writes;
    uint32_t flushes;
    uint32_t flush_calls;
    uint32_t fail_flush_at; /* 1-based flush call that fails; 0 never */
    int flush_loses; /* 1: unflushed writes are gone; 2: every unflushed write
                        persists except `flush_drop_entry`; 0: they landed */
    uint32_t flush_drop_entry; /* journal entry a mode-2 loss drops */
    struct journal_write journal[JOURNAL_MAX];
    uint32_t journal_count;
    uint32_t flush_mark;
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
    struct journal_write *entry;

    if (offset > (uint64_t)m->size)
        return -1;
    if ((uint64_t)length > (uint64_t)m->size - offset)
        return -1;
    if (m->budget >= 0) {
        if ((uint64_t)m->budget < (uint64_t)take)
            take = (uint32_t)m->budget;
        m->budget -= (int64_t)take;
    }
    if (take > 0u) {
        if (m->journal_count >= JOURNAL_MAX)
            return -1;
        entry = &m->journal[m->journal_count++];
        entry->offset = (uint32_t)offset;
        entry->length = take;
        memcpy(entry->old, m->bytes + offset, take);
        memcpy(m->bytes + offset, data, take);
        m->written += (int64_t)take;
        ++m->writes;
    }
    return (int32_t)take;
}

static void media_drop(uint32_t from)
{
    uint32_t i;

    for (i = media.journal_count; i > from; --i) {
        const struct journal_write *entry = &media.journal[i - 1u];
        memcpy(media.bytes + entry->offset, entry->old, entry->length);
    }
    media.journal_count = from;
    if (media.flush_mark > from)
        media.flush_mark = from;
}

/*
 * Lose one journal entry and keep the rest: a volatile write cache that
 * persisted every sector it was handed except one. An entry below
 * `flush_mark` has already been made durable by a successful flush, so a
 * power cut cannot lose it and this drop is a no-op for such an entry --
 * that refusal is the ordering the append now relies on.
 */
static void media_drop_entry(uint32_t entry_index)
{
    const struct journal_write *entry;

    if (entry_index < media.flush_mark || entry_index >= media.journal_count)
        return;
    entry = &media.journal[entry_index];
    memcpy(media.bytes + entry->offset, entry->old, entry->length);
}

static int32_t media_flush(void *context)
{
    struct test_media *m = (struct test_media *)context;

    ++m->flushes;
    ++m->flush_calls;
    if (m->fail_flush_at != 0u && m->flush_calls == m->fail_flush_at) {
        if (m->flush_loses == 1) {
            media_drop(m->flush_mark);
        } else {
            if (m->flush_loses == 2)
                media_drop_entry(m->flush_drop_entry);
            m->flush_mark = m->journal_count;
        }
        return -1;
    }
    m->flush_mark = m->journal_count;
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

/* Forget the undo record: the state on the medium is the new baseline. */
static void media_checkpoint(void)
{
    media.journal_count = 0u;
    media.flush_mark = 0u;
    media.budget = -1;
    media.written = 0;
    media.writes = 0;
    media.flushes = 0;
    media.flush_calls = 0;
    media.fail_flush_at = 0u;
    media.flush_drop_entry = FLUSH_DROP_NONE;
}

/* Undo every write since the checkpoint, newest first. */
static void media_restore(void)
{
    media_drop(0u);
    media_checkpoint();
}

static void media_blank(void)
{
    memset(media.bytes, 0, media.size);
    media_checkpoint();
}

/* ------------------------------------------------------ the log's helpers */

static int formatted_log(void)
{
    struct den_state_media handle = media_handle();

    media_blank();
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

static den_state_status append(uint32_t key, const void *payload,
                               uint32_t length)
{
    return den_state_log_append(&log, 1u, key, payload, length);
}

static den_state_status compact(void)
{
    return den_state_log_compact(&log, scratch, sizeof(scratch));
}

/* A value fixed by key, round, length and generation tag, so a cut cannot hide
 * behind the same bytes and a ghost is a different value, not a repeat. */
static void make_value(uint8_t *out, uint32_t length, uint8_t tag, uint32_t key,
                       uint32_t round)
{
    uint32_t i;

    for (i = 0u; i < length; ++i) {
        out[i] = (uint8_t)((uint8_t)(tag << 4)
                           | (uint8_t)((key * 5u + round * 3u + i) & 0x0fu));
    }
}

/* ------------------------------------------------- the allowed-record set */

struct allowed_record {
    uint32_t key;
    uint32_t length;
    uint8_t value[PAYLOAD_MAX];
};

struct allowed_set {
    uint32_t count;
    uint32_t overflow;
    struct allowed_record records[ALLOWED_MAX];
};

struct live_map {
    uint8_t present[KEY_MAX];
    uint32_t length[KEY_MAX];
    uint8_t payload[KEY_MAX][PAYLOAD_MAX];
    uint32_t records;
    uint32_t others;
};

struct watcher {
    const struct allowed_set *allowed;
    struct live_map map;
    uint32_t unexpected;
};

static void allowed_clear(struct allowed_set *set)
{
    set->count = 0u;
    set->overflow = 0u;
}

static void allowed_add(struct allowed_set *set, uint32_t key,
                        const void *value, uint32_t length)
{
    struct allowed_record *record;

    if (set->count >= ALLOWED_MAX || length > PAYLOAD_MAX) {
        set->overflow = 1u;
        return;
    }
    record = &set->records[set->count++];
    record->key = key;
    record->length = length;
    if (length > 0u)
        memcpy(record->value, value, length);
}

static den_state_status watch_visit(void *context, uint16_t type, uint32_t key,
                                    const void *payload, uint32_t length)
{
    struct watcher *watcher = (struct watcher *)context;
    const struct allowed_record *record;
    uint32_t i;
    int found = 0;

    (void)type;
    ++watcher->map.records;
    for (i = 0u; i < watcher->allowed->count; ++i) {
        record = &watcher->allowed->records[i];
        if (record->key == key && record->length == length &&
            memcmp(record->value, payload, length) == 0) {
            found = 1;
            break;
        }
    }
    if (found == 0) {
        ++watcher->unexpected;
        return DEN_STATE_PARAM; /* stop: these bytes belong to no live value */
    }
    if (key < KEY_MAX && length <= PAYLOAD_MAX) {
        watcher->map.present[key] = 1u;
        watcher->map.length[key] = length;
        memcpy(watcher->map.payload[key], payload, length);
    } else {
        ++watcher->map.others;
    }
    return DEN_STATE_OK;
}

/* Replay every valid record and refuse one that is not in `allowed`. */
static int watch_read(struct watcher *watcher, const struct allowed_set *allowed)
{
    memset(watcher, 0, sizeof(*watcher));
    watcher->allowed = allowed;
    CHECK_U64(allowed->overflow, 0u);
    CHECK(den_state_log_read(&log, scratch, sizeof(scratch), watch_visit,
                             watcher) == DEN_STATE_OK);
    CHECK_U64(watcher->unexpected, 0u);
    return 0;
}

static int check_exact(const struct live_map *map, uint32_t key,
                       const void *value, uint32_t length)
{
    CHECK(map->present[key] != 0u);
    CHECK_U64(map->length[key], length);
    CHECK(memcmp(map->payload[key], value, length) == 0);
    return 0;
}

static int check_either(const struct live_map *map, uint32_t key,
                        const void *a, uint32_t a_length, const void *b,
                        uint32_t b_length)
{
    CHECK(map->present[key] != 0u);
    CHECK((map->length[key] == a_length &&
           memcmp(map->payload[key], a, a_length) == 0) ||
          (map->length[key] == b_length &&
           memcmp(map->payload[key], b, b_length) == 0));
    return 0;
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

/* ------------------------------------- 1. multi-sector payload append cuts */

static int case_multisector_append(void)
{
    static const uint32_t lengths[2] = { 600u, DEN_STATE_MAX_PAYLOAD };
    uint8_t baseline[5][PAYLOAD_MAX];
    uint8_t old_value[PAYLOAD_MAX];
    uint8_t new_value[PAYLOAD_MAX];
    uint8_t recovery[PAYLOAD_MAX];
    struct allowed_set allowed;
    struct watcher watcher;
    uint32_t round;
    uint32_t key;
    uint32_t cut;
    uint32_t total;
    const uint32_t swept_key = 5u;

    for (round = 0u; round < 2u; ++round) {
        const uint32_t length = lengths[round];

        CHECK(formatted_log() == 0);
        for (key = 1u; key <= 4u; ++key) {
            make_value(baseline[key], 32u, 1u, key, 0u);
            CHECK(append(key, baseline[key], 32u) == DEN_STATE_OK);
        }
        /* The key under the cut already holds a record: the prefix can only
         * be shortened, so after every cut it is the old or the new value. */
        make_value(old_value, length, 1u, swept_key, round);
        CHECK(append(swept_key, old_value, length) == DEN_STATE_OK);
        make_value(new_value, length, 2u, swept_key, round);
        media_checkpoint();

        /* Size the sweep from a clean run, not from a remembered constant. */
        media.budget = -1;
        media.written = 0;
        CHECK(append(swept_key, new_value, length) == DEN_STATE_OK);
        total = (uint32_t)media.written;
        /* the clean end, the 20-byte header, the payload */
        CHECK_U64(total, 4u + 20u + length);
        media_restore();
        CHECK(reopen() == 0);

        for (cut = 0u; cut <= total; ++cut) {
            media_restore();
            CHECK(reopen() == 0);
            media.budget = (int64_t)cut;
            (void)append(swept_key, new_value, length); /* the cut is the result */
            media.budget = -1;

            CHECK(reopen() == 0);
            allowed_clear(&allowed);
            for (key = 1u; key <= 4u; ++key)
                allowed_add(&allowed, key, baseline[key], 32u);
            allowed_add(&allowed, swept_key, old_value, length);
            allowed_add(&allowed, swept_key, new_value, length);
            CHECK(watch_read(&watcher, &allowed) == 0);
            for (key = 1u; key <= 4u; ++key)
                CHECK(check_exact(&watcher.map, key, baseline[key], 32u) == 0);
            CHECK(check_either(&watcher.map, swept_key, old_value, length,
                               new_value, length) == 0);
            CHECK_U64(watcher.map.others, 0u);
            CHECK_U64(map_present_count(&watcher.map), 5u);

            /* Writable again: the torn tail is overwritten, then exact. */
            make_value(recovery, 48u, 3u, 6u, cut);
            CHECK(append(6u, recovery, 48u) == DEN_STATE_OK);
            CHECK(reopen() == 0);
            allowed_add(&allowed, 6u, recovery, 48u);
            CHECK(watch_read(&watcher, &allowed) == 0);
            CHECK(check_exact(&watcher.map, 6u, recovery, 48u) == 0);
            CHECK_U64(map_present_count(&watcher.map), 6u);
        }
    }
    return 0;
}

/* --------------------------- 2. a bank reused by a second compaction */

#define REUSE_KEYS 11u

static int case_reused_bank(void)
{
    uint8_t gen1[REUSE_KEYS + 2u][PAYLOAD_MAX];
    uint8_t gen2[REUSE_KEYS + 2u][PAYLOAD_MAX];
    uint8_t gen3[PAYLOAD_MAX];
    struct allowed_set allowed;
    struct watcher watcher;
    uint32_t key;
    uint32_t cut;
    uint32_t total;

    CHECK(formatted_log() == 0);
    for (key = 1u; key <= 10u; ++key) {
        make_value(gen1[key], 64u, 1u, key, 0u);
        CHECK(append(key, gen1[key], 64u) == DEN_STATE_OK);
    }
    CHECK_U64(log.bank, 0u);

    /* Generation 2: the live set moves into bank 1. */
    CHECK(compact() == DEN_STATE_OK);
    CHECK_U64(log.bank, DEN_STATE_BANK_BYTES);
    for (key = 1u; key <= 10u; ++key) {
        make_value(gen2[key], 64u, 2u, key, 0u);
        CHECK(append(key, gen2[key], 64u) == DEN_STATE_OK);
    }
    make_value(gen2[11], 64u, 2u, 11u, 0u);
    CHECK(append(11u, gen2[11], 64u) == DEN_STATE_OK);

    /* The premise of this case: bank 0 still holds generation 1's frames,
     * CRC-valid and reachable if the clean end were not written first. */
    CHECK(memcmp(media.bytes + DEN_STATE_HEADER_BYTES, "DNS1", 4u) == 0);
    CHECK(memcmp(media.bytes + DEN_STATE_HEADER_BYTES + 20u, gen1[1], 64u) == 0);

    media_checkpoint();
    media.budget = -1;
    media.written = 0;
    CHECK(compact() == DEN_STATE_OK); /* back into bank 0, over generation 1 */
    total = (uint32_t)media.written;
    CHECK(total > 0u);
    media_restore();
    CHECK(reopen() == 0);

    /* Sweep the compaction that overwrites the dirty bank. */
    for (cut = 0u; cut <= total; ++cut) {
        media_restore();
        CHECK(reopen() == 0);
        media.budget = (int64_t)cut;
        (void)compact();
        media.budget = -1;

        CHECK(reopen() == 0);
        allowed_clear(&allowed);
        /*
         * Until the commit lands the source bank is still active, and its
         * valid prefix is generation 1's frames followed by generation 2's:
         * that history is legitimate. Once the target wins, only the live
         * generation 2 set may be visible -- a generation 1 frame there is a
         * resurrected record and the watcher refuses it.
         */
        if (log.bank != 0u) {
            for (key = 1u; key <= 10u; ++key)
                allowed_add(&allowed, key, gen1[key], 64u);
        }
        for (key = 1u; key <= REUSE_KEYS; ++key)
            allowed_add(&allowed, key, gen2[key], 64u);
        CHECK(watch_read(&watcher, &allowed) == 0);
        for (key = 1u; key <= REUSE_KEYS; ++key)
            CHECK(check_exact(&watcher.map, key, gen2[key], 64u) == 0);
        CHECK_U64(map_present_count(&watcher.map), REUSE_KEYS);

        /* The reopened log is writable, and the new record is not a ghost. */
        make_value(gen3, 64u, 3u, 12u, cut);
        CHECK(append(12u, gen3, 64u) == DEN_STATE_OK);
        CHECK(reopen() == 0);
        allowed_add(&allowed, 12u, gen3, 64u);
        CHECK(watch_read(&watcher, &allowed) == 0);
        CHECK(check_exact(&watcher.map, 12u, gen3, 64u) == 0);
        CHECK_U64(map_present_count(&watcher.map), REUSE_KEYS + 1u);
    }

    /* And an append cut on the reused bank, once the second compaction is
     * whole: bank 0 is active and generation 1 still sits beyond its end. */
    media_restore();
    CHECK(reopen() == 0);
    CHECK(compact() == DEN_STATE_OK);
    CHECK_U64(log.bank, 0u);
    make_value(gen3, 64u, 3u, 12u, 0u);
    media_checkpoint();
    media.budget = -1;
    media.written = 0;
    CHECK(append(12u, gen3, 64u) == DEN_STATE_OK);
    total = (uint32_t)media.written;
    media_restore();
    CHECK(reopen() == 0);
    for (cut = 0u; cut <= total; ++cut) {
        media_restore();
        CHECK(reopen() == 0);
        media.budget = (int64_t)cut;
        (void)append(12u, gen3, 64u);
        media.budget = -1;

        CHECK(reopen() == 0);
        allowed_clear(&allowed);
        for (key = 1u; key <= REUSE_KEYS; ++key)
            allowed_add(&allowed, key, gen2[key], 64u);
        allowed_add(&allowed, 12u, gen3, 64u);
        CHECK(watch_read(&watcher, &allowed) == 0);
        for (key = 1u; key <= REUSE_KEYS; ++key)
            CHECK(check_exact(&watcher.map, key, gen2[key], 64u) == 0);
        if (watcher.map.present[12] != 0u)
            CHECK(check_exact(&watcher.map, 12u, gen3, 64u) == 0);
    }
    return 0;
}

/* ----------------- 2b. an append whose sectors persist out of order ----- */

#define REORDER_KEYS 11u
#define REORDER_GEN1_LEN 64u
#define REORDER_GEN2_LEN 32u
#define REORDER_NEW_LEN 248u

/*
 * The geometry is the whole case, so it is stated before the code. Generation
 * 1 fills bank 0 with eleven 84-byte frames; its eleventh frame starts at
 * 512 + 10*84 = 1352. Generation 2's live set is eleven 52-byte frames, and
 * compacting it back into bank 0 leaves its valid prefix ending at
 * 512 + 11*52 = 1084, with generation 1's frame still intact at 1352.
 * Appending one 268-byte frame (248 bytes of payload) at 1084 ends exactly
 * at 1352: the append's clean end is written over the stale frame's magic.
 *
 * The byte-budget sweeps above cannot reach this shape, because they model a
 * cut as a prefix of the writes. A write cache is not a prefix: it may
 * persist the frame's sectors and lose the separate terminator sector. The
 * targeted loss below (`flush_loses == 2`, entry 0, the append's first
 * write) is that cache. Before the terminator was flushed ahead of the
 * frame, the reopen read the new record and then the stale generation-1
 * frame behind it, CRC and all. After it, entry 0 is already durable when
 * the frame's flush fails, the drop is a no-op, and the reopen shows the
 * prefix or the prefix plus the new record -- never the stale frame.
 */
static int case_append_reorder_stale_frame(void)
{
    uint8_t gen1[REORDER_KEYS + 2u][PAYLOAD_MAX];
    uint8_t gen2[REORDER_KEYS + 2u][PAYLOAD_MAX];
    uint8_t new_value[PAYLOAD_MAX];
    uint8_t recovery[PAYLOAD_MAX];
    struct allowed_set allowed;
    struct watcher watcher;
    uint32_t key;
    uint32_t flush_total;
    uint32_t expected_records;
    const uint32_t stale_offset = DEN_STATE_HEADER_BYTES +
                                  (REORDER_KEYS - 1u) *
                                      (20u + REORDER_GEN1_LEN);
    const uint32_t reused_used = DEN_STATE_HEADER_BYTES +
                                 REORDER_KEYS * (20u + REORDER_GEN2_LEN);

    CHECK(formatted_log() == 0);
    for (key = 1u; key <= REORDER_KEYS; ++key) {
        make_value(gen1[key], REORDER_GEN1_LEN, 1u, key, 0u);
        CHECK(append(key, gen1[key], REORDER_GEN1_LEN) == DEN_STATE_OK);
    }
    CHECK_U64(log.bank, 0u);
    CHECK(compact() == DEN_STATE_OK); /* generation 1's live set into bank 1 */
    media_checkpoint(); /* the journal is undo only; the medium stands */
    for (key = 1u; key <= REORDER_KEYS; ++key) {
        make_value(gen2[key], REORDER_GEN2_LEN, 2u, key, 0u);
        CHECK(append(key, gen2[key], REORDER_GEN2_LEN) == DEN_STATE_OK);
    }
    media_checkpoint();
    CHECK(compact() == DEN_STATE_OK); /* the live set back over generation 1 */
    CHECK_U64(log.bank, 0u);
    CHECK_U64(log.used, reused_used);
    /* The premise: a stale, CRC-valid generation-1 frame sits exactly where
     * the next append's clean end will be written. */
    CHECK(memcmp(media.bytes + stale_offset, "DNS1", 4u) == 0);
    CHECK(memcmp(media.bytes + stale_offset + 20u, gen1[REORDER_KEYS],
                 REORDER_GEN1_LEN) == 0);

    media_checkpoint();
    make_value(new_value, REORDER_NEW_LEN, 3u, REORDER_KEYS + 1u, 0u);
    /* A clean append sizes the sweep and pins the journal's shape: the clean
     * end first, then the frame header, then the payload. */
    CHECK(append(REORDER_KEYS + 1u, new_value, REORDER_NEW_LEN) ==
          DEN_STATE_OK);
    flush_total = media.flush_calls;
    CHECK(flush_total >= 1u);
    CHECK_U64(media.journal_count, 3u);
    CHECK_U64(media.journal[0].offset, reused_used + 20u + REORDER_NEW_LEN);
    CHECK_U64(media.journal[0].length, 4u);
    media_restore();
    CHECK(reopen() == 0);

    /* The cut lands on the append's last flush: every unflushed write
     * persists except entry 0, the terminator. */
    media.fail_flush_at = flush_total;
    media.flush_loses = 2;
    media.flush_drop_entry = 0u;
    CHECK(append(REORDER_KEYS + 1u, new_value, REORDER_NEW_LEN) ==
          DEN_STATE_IO);
    media.fail_flush_at = 0u;
    media.flush_loses = 0;
    media.flush_drop_entry = FLUSH_DROP_NONE;

    CHECK(reopen() == 0);
    allowed_clear(&allowed);
    for (key = 1u; key <= REORDER_KEYS; ++key)
        allowed_add(&allowed, key, gen2[key], REORDER_GEN2_LEN);
    allowed_add(&allowed, REORDER_KEYS + 1u, new_value, REORDER_NEW_LEN);
    /* The watcher refuses any record outside `allowed`, generation 1's
     * stale frame included: that refusal is the failure this case exists
     * to produce on the old write order. */
    CHECK(watch_read(&watcher, &allowed) == 0);
    for (key = 1u; key <= REORDER_KEYS; ++key)
        CHECK(check_exact(&watcher.map, key, gen2[key], REORDER_GEN2_LEN) ==
              0);
    expected_records = REORDER_KEYS;
    if (watcher.map.present[REORDER_KEYS + 1u] != 0u) {
        CHECK(check_exact(&watcher.map, REORDER_KEYS + 1u, new_value,
                          REORDER_NEW_LEN) == 0);
        ++expected_records;
    }
    CHECK_U64(watcher.map.records, expected_records);
    CHECK_U64(map_present_count(&watcher.map), expected_records);
    CHECK_U64(watcher.map.others, 0u);

    /* Still writable: the next append overwrites whatever the cut left. */
    make_value(recovery, 48u, 4u, REORDER_KEYS + 2u, 0u);
    CHECK(append(REORDER_KEYS + 2u, recovery, 48u) == DEN_STATE_OK);
    CHECK(reopen() == 0);
    allowed_add(&allowed, REORDER_KEYS + 2u, recovery, 48u);
    CHECK(watch_read(&watcher, &allowed) == 0);
    CHECK(check_exact(&watcher.map, REORDER_KEYS + 2u, recovery, 48u) == 0);
    CHECK_U64(watcher.map.records, expected_records + 1u);
    CHECK_U64(map_present_count(&watcher.map), expected_records + 1u);
    return 0;
}

/* ---------------------------------------- 3. a flush that fails mid-write */

static int append_flush_sweep(void)
{
    uint8_t baseline[4][PAYLOAD_MAX];
    uint8_t value[PAYLOAD_MAX];
    uint8_t recovery[PAYLOAD_MAX];
    struct allowed_set allowed;
    struct watcher watcher;
    uint32_t key;
    uint32_t mode;
    uint32_t fail_at;
    uint32_t flush_total;

    CHECK(formatted_log() == 0);
    for (key = 1u; key <= 3u; ++key) {
        make_value(baseline[key], 32u, 1u, key, 0u);
        CHECK(append(key, baseline[key], 32u) == DEN_STATE_OK);
    }
    media_checkpoint();

    make_value(value, 400u, 2u, 4u, 0u);
    /* Count an append's flushes from a clean run, as the compaction sweep
     * below counts its own. Two is the contract now: the clean end is
     * flushed before the frame is written, then the frame is flushed. The
     * second flush is the price of that ordering; its device latency is
     * not claimed here. */
    CHECK(append(4u, value, 400u) == DEN_STATE_OK);
    flush_total = media.flush_calls;
    CHECK_U64(flush_total, 2u);
    media_restore();
    CHECK(reopen() == 0);

    for (fail_at = 1u; fail_at <= flush_total; ++fail_at) {
        for (mode = 0u; mode < 2u; ++mode) {
            media_restore();
            CHECK(reopen() == 0);
            media.fail_flush_at = fail_at;
            media.flush_loses = (mode == 0u) ? 1 : 0;
            CHECK(append(4u, value, 400u) == DEN_STATE_IO);
            media.fail_flush_at = 0u;

            /* No restore: this is the medium the power cut left. */
            CHECK(reopen() == 0);
            allowed_clear(&allowed);
            for (key = 1u; key <= 3u; ++key)
                allowed_add(&allowed, key, baseline[key], 32u);
            allowed_add(&allowed, 4u, value, 400u);
            CHECK(watch_read(&watcher, &allowed) == 0);
            for (key = 1u; key <= 3u; ++key)
                CHECK(check_exact(&watcher.map, key, baseline[key], 32u) ==
                      0);
            if (fail_at == flush_total && mode == 1u) {
                /* The frame's flush failed but its writes landed anyway. */
                CHECK(check_exact(&watcher.map, 4u, value, 400u) == 0);
            } else {
                /* The first flush failed, so the frame was never issued,
                 * or the frame flush lost the unflushed frame: absent. */
                CHECK(watcher.map.present[4] == 0u);
            }

            make_value(recovery, 48u, 3u, 5u, mode);
            CHECK(append(5u, recovery, 48u) == DEN_STATE_OK);
            CHECK(reopen() == 0);
            allowed_add(&allowed, 5u, recovery, 48u);
            CHECK(watch_read(&watcher, &allowed) == 0);
            CHECK(check_exact(&watcher.map, 5u, recovery, 48u) == 0);
        }
    }
    return 0;
}

static int compaction_flush_sweep(void)
{
    uint8_t latest[6][PAYLOAD_MAX];
    uint8_t recovery[PAYLOAD_MAX];
    struct allowed_set allowed;
    struct watcher watcher;
    uint32_t key;
    uint32_t mode;
    uint32_t fail_at;
    uint32_t flush_total;

    CHECK(formatted_log() == 0);
    for (key = 1u; key <= 4u; ++key) {
        make_value(latest[key], 64u, 2u, key, 1u);
        CHECK(append(key, latest[key], 64u) == DEN_STATE_OK);
    }
    media_checkpoint();

    /* Count the flushes a whole compaction performs. */
    CHECK(compact() == DEN_STATE_OK);
    flush_total = media.flush_calls;
    CHECK(flush_total >= 3u); /* frames, header, old header */
    media_restore();
    CHECK(reopen() == 0);

    for (fail_at = 1u; fail_at <= flush_total; ++fail_at) {
        for (mode = 0u; mode < 2u; ++mode) {
            media_restore();
            CHECK(reopen() == 0);
            media.fail_flush_at = fail_at;
            media.flush_loses = (mode == 0u) ? 1 : 0;
            /* The last flush is housekeeping, so its failure is not reported. */
            (void)compact();
            media.fail_flush_at = 0u;

            CHECK(reopen() == 0);
            allowed_clear(&allowed);
            for (key = 1u; key <= 4u; ++key)
                allowed_add(&allowed, key, latest[key], 64u);
            CHECK(watch_read(&watcher, &allowed) == 0);
            for (key = 1u; key <= 4u; ++key)
                CHECK(check_exact(&watcher.map, key, latest[key], 64u) == 0);
            CHECK_U64(map_present_count(&watcher.map), 4u);

            make_value(recovery, 48u, 3u, 5u, fail_at);
            CHECK(append(5u, recovery, 48u) == DEN_STATE_OK);
            CHECK(reopen() == 0);
            allowed_add(&allowed, 5u, recovery, 48u);
            CHECK(watch_read(&watcher, &allowed) == 0);
            CHECK(check_exact(&watcher.map, 5u, recovery, 48u) == 0);
        }
    }
    return 0;
}

static int case_flush_failure(void)
{
    CHECK(append_flush_sweep() == 0);
    CHECK(compaction_flush_sweep() == 0);
    return 0;
}

/* ------------------------------------- 4. the boot state, every byte, both
 *                                          copies, three backgrounds          */

#define WINDOW_BASE DEN_RECORDS_SECTOR
#define WINDOW_SECTORS 8u
#define WINDOW_BYTES (WINDOW_SECTORS * DEN_SECTOR_BYTES)

struct boot_disk {
    den_sector_io io;
    uint32_t cut_at;
    uint8_t cut_armed;
    uint32_t fail_after;  /* writes to let through before fail_writes applies */
    uint32_t fail_writes; /* upcoming writes refused, landing nothing */
    uint32_t writes;
    uint64_t last_sector;
    uint32_t dirty_lo;
    uint32_t dirty_hi;
};

static uint8_t boot_bytes[WINDOW_BYTES];
static uint8_t boot_snapshot[WINDOW_BYTES];
static struct boot_disk boot;

static int boot_window(uint64_t sector, uint32_t count, uint32_t *offset)
{
    uint64_t start;

    if (sector < (uint64_t)WINDOW_BASE)
        return 0;
    start = sector - (uint64_t)WINDOW_BASE;
    if (start + (uint64_t)count > (uint64_t)WINDOW_SECTORS)
        return 0;
    *offset = (uint32_t)start * DEN_SECTOR_BYTES;
    return 1;
}

static void boot_track(uint32_t offset, uint32_t length)
{
    if (length == 0u)
        return;
    if (offset < boot.dirty_lo)
        boot.dirty_lo = offset;
    if (offset + length > boot.dirty_hi)
        boot.dirty_hi = offset + length;
}

static den_refusal boot_read(den_sector_io *self, uint64_t sector,
                             uint32_t count, uint8_t *into)
{
    uint32_t offset;

    (void)self;
    if (into == 0 || count == 0u)
        return DEN_REFUSE_ARGUMENT;
    if (boot_window(sector, count, &offset) == 0)
        return DEN_REFUSE_IO;
    memcpy(into, boot_bytes + offset, (size_t)count * DEN_SECTOR_BYTES);
    return DEN_REFUSE_NONE;
}

static den_refusal boot_write(den_sector_io *self, uint64_t sector,
                              uint32_t count, const uint8_t *from)
{
    struct boot_disk *disk = (struct boot_disk *)self;
    uint32_t offset;
    uint32_t total;
    uint32_t i;

    if (from == 0 || count == 0u)
        return DEN_REFUSE_ARGUMENT;
    if (boot_window(sector, count, &offset) == 0)
        return DEN_REFUSE_IO;
    total = count * DEN_SECTOR_BYTES;
    disk->last_sector = sector;
    ++disk->writes;
    if (disk->fail_after != 0u) {
        --disk->fail_after;
    } else if (disk->fail_writes != 0u) {
        --disk->fail_writes;
        return DEN_REFUSE_IO; /* refused write: nothing lands, newest intact */
    }
    if (disk->cut_armed != 0u) {
        uint32_t budget = disk->cut_at;
        uint32_t landed = (budget < total) ? budget : total;

        for (i = 0u; i < landed; ++i)
            boot_bytes[offset + i] = from[i];
        boot_track(offset, landed);
        disk->cut_armed = 0u; /* the next boot has power */
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < total; ++i)
        boot_bytes[offset + i] = from[i];
    boot_track(offset, total);
    return DEN_REFUSE_NONE;
}

static void boot_checkpoint(void)
{
    boot.cut_at = 0u;
    boot.cut_armed = 0u;
    boot.fail_after = 0u;
    boot.fail_writes = 0u;
    boot.writes = 0u;
    boot.last_sector = 0u;
    boot.dirty_lo = WINDOW_BYTES;
    boot.dirty_hi = 0u;
}

static void boot_restore(void)
{
    uint32_t lo = boot.dirty_lo;
    uint32_t hi = boot.dirty_hi;

    if (hi > lo)
        memcpy(boot_bytes + lo, boot_snapshot + lo, (size_t)(hi - lo));
    boot_checkpoint();
}

static void boot_arm(uint32_t bytes)
{
    boot.cut_at = bytes;
    boot.cut_armed = 1u;
}

/* 0: the target copy is zeroed, 1: erased to 0xFF, 2: it holds an older
 * valid generation. In all three the newest copy is intact, which is the
 * state a power cut may never change. */
static int boot_prepare(uint32_t writes, int background)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;
    uint8_t saved[DEN_SECTOR_BYTES];
    uint32_t i;
    uint32_t target;
    uint32_t target_offset;

    memset(boot_bytes, 0, sizeof(boot_bytes));
    boot_checkpoint();
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 0u);

    memset(&next, 0, sizeof(next));
    next.active_slot = 1u;
    next.slot_state[0] = (uint16_t)DEN_SLOT_GOOD;
    next.slot_state[1] = (uint16_t)DEN_SLOT_TRYING;
    for (i = 0u; i < writes; ++i) {
        CHECK(den_state_write(&boot.io, &next, &state, &cache) ==
              DEN_REFUSE_NONE);
        if (i == 0u) /* the first write went to copy 0, generation 1 */
            memcpy(saved, boot_bytes + (size_t)DEN_SEC_STATE0 * DEN_SECTOR_BYTES,
                   DEN_SECTOR_BYTES);
    }

    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 1u);
    target = (cache.copy == 0u) ? 1u : 0u;
    target_offset = (DEN_SEC_STATE0 + target) * DEN_SECTOR_BYTES;
    if (background == 1)
        memset(boot_bytes + target_offset, 0xFF, DEN_SECTOR_BYTES);
    else if (background == 2)
        memcpy(boot_bytes + target_offset, saved, DEN_SECTOR_BYTES);
    else
        memset(boot_bytes + target_offset, 0x00, DEN_SECTOR_BYTES);

    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 1u);
    CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_GOOD);

    memcpy(boot_snapshot, boot_bytes, sizeof(boot_bytes));
    boot_checkpoint();
    return 0;
}

/* den_records.c's coherence rules, restated so the suite does not trust the
 * reader it is testing. */
static int state_is_coherent(const den_boot_state *state)
{
    uint32_t i;

    if (state->active_slot > 1u)
        return 0;
    for (i = 0u; i < 2u; ++i) {
        if (state->slot_state[i] > (uint16_t)DEN_SLOT_FAILED)
            return 0;
        if (state->attempts[i] > (uint16_t)DEN_BOOT_ATTEMPTS_MAX)
            return 0;
    }
    return 1;
}

/* operation 0: promotion trying -> good; 1: the start counter. */
static int bootstate_sweep(uint32_t writes, int background, int operation,
                           const char *label)
{
    uint32_t at;

    CHECK(boot_prepare(writes, background) == 0);
    for (at = 0u; at <= (uint32_t)DEN_SECTOR_BYTES; ++at) {
        den_boot_state state;
        den_boot_state_cache cache;
        den_boot_choice choice;
        den_refusal err;

        boot_restore();
        memset(&state, 0, sizeof(state));
        memset(&cache, 0, sizeof(cache));
        CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
        CHECK_U64(cache.loaded, 1u);

        boot_arm(at);
        if (operation == 0)
            err = den_bootstate_promote(&boot.io, &state, &cache, 1u);
        else
            err = den_bootstate_choose(&boot.io, &state, &cache, &choice);
        (void)err; /* the cut is the expected answer */

        /* Power returns: the next boot reads what survived. */
        memset(&state, 0, sizeof(state));
        memset(&cache, 0, sizeof(cache));
        err = den_state_read(&boot.io, &state, &cache);
        if (err != DEN_REFUSE_NONE) {
            fprintf(stderr, "  %s: state unreadable at cut %u (err %u)\n",
                    label, (unsigned)at, (unsigned)err);
        }
        CHECK(err == DEN_REFUSE_NONE);
        CHECK_U64(cache.loaded, 1u);
        CHECK(state_is_coherent(&state) == 1);
        /* The proven slot is in the newest copy, which a cut never targets. */
        CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_GOOD);

        err = den_bootstate_choose(&boot.io, &state, &cache, &choice);
        if (err == DEN_REFUSE_NO_IMAGE) {
            fprintf(stderr, "  %s: no image at cut %u\n", label,
                    (unsigned)at);
        }
        CHECK(err != DEN_REFUSE_NO_IMAGE);
    }
    return 0;
}

#define BACKGROUNDS 3

static int case_bootstate_cuts(void)
{
    static const char *const backgrounds[BACKGROUNDS] = { "zero", "erased",
                                                          "stale" };
    int background;
    int operation;

    for (background = 0; background < BACKGROUNDS; ++background) {
        for (operation = 0; operation < 2; ++operation) {
            /* writes 3 leaves copy 0 newest, so the next write is copy 1;
             * writes 2 leaves copy 1 newest, so the next write is copy 0. */
            CHECK(bootstate_sweep(3u, background, operation,
                                  backgrounds[background]) == 0);
            CHECK(bootstate_sweep(2u, background, operation,
                                  backgrounds[background]) == 0);
        }
    }
    return 0;
}

static int case_bootstate_second_slot_error(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;

    /* Empty partition: active_slot 0 is EMPTY, slot 1 is TRYING with 0
     * attempts and io == NULL so recording the attempt fails with
     * DEN_REFUSE_STATE. That specific error from slot 1 must not be masked by
     * NO_IMAGE. */
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    state.active_slot = 0u;
    state.slot_state[0] = (uint16_t)DEN_SLOT_EMPTY;
    state.slot_state[1] = (uint16_t)DEN_SLOT_TRYING;
    state.attempts[1] = 0u;
    cache.loaded = 1u;
    CHECK(den_bootstate_choose(NULL, &state, &cache, &choice) ==
          DEN_REFUSE_STATE);
    return 0;
}

/* Seeds the boot window with one explicit state and reads it back, so the
 * GOOD-fallback cases below start from a persisted record, not a hand-built
 * struct. Leaves boot.fail_* cleared, for the case to arm. */
static int boot_seed(uint32_t active, uint16_t slot0, uint16_t attempts0,
                     uint16_t slot1, uint16_t attempts1)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;

    memset(boot_bytes, 0, sizeof(boot_bytes));
    boot_checkpoint();
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 0u);

    memset(&next, 0, sizeof(next));
    next.active_slot = active;
    next.slot_state[0] = slot0;
    next.attempts[0] = attempts0;
    next.slot_state[1] = slot1;
    next.attempts[1] = attempts1;
    CHECK(den_state_write(&boot.io, &next, &state, &cache) == DEN_REFUSE_NONE);
    return 0;
}

static int boot_reread(den_boot_state *state, den_boot_state_cache *cache)
{
    memset(state, 0, sizeof(*state));
    memset(cache, 0, sizeof(*cache));
    CHECK(den_state_read(&boot.io, state, cache) == DEN_REFUSE_NONE);
    CHECK_U64(cache->loaded, 1u);
    CHECK(state_is_coherent(state) == 1);
    return 0;
}

/* Absent medium (io == NULL): neither an already-failed active slot nor an
 * unrecordable TRYING attempt may veto a GOOD spare. The active-slot
 * takeover cannot land either; the spare is chosen anyway. */
static int case_bootstate_good_fallback_absent(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;

    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    state.active_slot = 0u;
    state.slot_state[0] = (uint16_t)DEN_SLOT_FAILED;
    state.slot_state[1] = (uint16_t)DEN_SLOT_GOOD;
    cache.loaded = 1u;
    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(NULL, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(choice.avoided == DEN_REFUSE_NO_IMAGE);
    CHECK_U64(state.active_slot, 0u); /* nothing landed, nothing committed */

    /* TRYING active slot whose attempt cannot be recorded (io absent):
     * still not launched itself, but the GOOD spare is. */
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    state.active_slot = 0u;
    state.slot_state[0] = (uint16_t)DEN_SLOT_TRYING;
    state.attempts[0] = 0u;
    state.slot_state[1] = (uint16_t)DEN_SLOT_GOOD;
    cache.loaded = 1u;
    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(NULL, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(choice.avoided == DEN_REFUSE_STATE);
    CHECK_U64(state.attempts[0], 0u); /* attempt not invented in memory */
    return 0;
}

/* Persistent write failure on a real medium: FAILED active slot, GOOD
 * spare, every write refused. The spare is chosen, the newest persisted
 * copy is byte-for-byte the state that was seeded, and once writes work
 * again the takeover lands on the next choose. */
static int case_bootstate_good_fallback_persistent(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;
    uint8_t newest_before[DEN_SECTOR_BYTES];
    uint32_t writes_before;

    CHECK(boot_seed(0u, (uint16_t)DEN_SLOT_FAILED, 0u,
                    (uint16_t)DEN_SLOT_GOOD, 0u) == 0);
    CHECK(boot_reread(&state, &cache) == 0);
    memcpy(newest_before,
           boot_bytes + ((size_t)DEN_SEC_STATE0 + cache.copy) *
               DEN_SECTOR_BYTES,
           DEN_SECTOR_BYTES);

    boot.fail_writes = 8u;
    writes_before = boot.writes;
    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(&boot.io, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(choice.avoided == DEN_REFUSE_NO_IMAGE);
    CHECK_U64(boot.writes, writes_before + 1u); /* takeover was attempted */
    CHECK(memcmp(newest_before,
                 boot_bytes + ((size_t)DEN_SEC_STATE0 + cache.copy) *
                     DEN_SECTOR_BYTES,
                 DEN_SECTOR_BYTES) == 0);

    boot.fail_writes = 0u;
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK_U64(state.active_slot, 0u); /* takeover never landed */
    CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_FAILED);
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);

    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(&boot.io, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK_U64(state.active_slot, 1u); /* now the takeover is recorded */
    return 0;
}

/* Transient failure, aimed at the second write: the exhausted TRYING active
 * slot is marked FAILED (that write lands), then the takeover write to the
 * GOOD spare fails once. The spare is still chosen; the marking survives,
 * the switch does not, until writes work again. */
static int case_bootstate_good_fallback_transient(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;

    CHECK(boot_seed(0u, (uint16_t)DEN_SLOT_TRYING,
                    (uint16_t)DEN_BOOT_ATTEMPTS_MAX,
                    (uint16_t)DEN_SLOT_GOOD, 0u) == 0);
    CHECK(boot_reread(&state, &cache) == 0);

    boot.fail_after = 1u;  /* let mark_failed land */
    boot.fail_writes = 1u; /* refuse the takeover write once */
    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(&boot.io, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(choice.avoided == DEN_REFUSE_NO_IMAGE);

    boot.fail_writes = 0u;
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK_U64(state.active_slot, 0u); /* failed takeover left no trace */
    CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_FAILED);
    CHECK_U64(state.attempts[0], DEN_BOOT_ATTEMPTS_MAX);
    CHECK_U64(state.last_reason, DEN_REFUSE_NO_IMAGE);
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);

    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(&boot.io, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK_U64(state.active_slot, 1u);
    return 0;
}

/* Persistent failure with an unrecordable TRYING active slot on a real
 * medium: the attempt stays unrecorded (no unlimited tries are invented),
 * and the GOOD spare is chosen even though its takeover also refuses. */
static int case_bootstate_good_fallback_trying_unrecordable(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;

    CHECK(boot_seed(0u, (uint16_t)DEN_SLOT_TRYING, 0u,
                    (uint16_t)DEN_SLOT_GOOD, 0u) == 0);
    CHECK(boot_reread(&state, &cache) == 0);

    boot.fail_writes = 8u;
    memset(&choice, 0, sizeof(choice));
    CHECK(den_bootstate_choose(&boot.io, &state, &cache, &choice) ==
          DEN_REFUSE_NONE);
    CHECK_U64(choice.slot, 1u);
    CHECK(choice.avoided == DEN_REFUSE_STATE);

    boot.fail_writes = 0u;
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK_U64(state.active_slot, 0u);
    CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_TRYING);
    CHECK_U64(state.attempts[0], 0u); /* refused write committed nothing */
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);
    return 0;
}

/* The handoff case on the promote side of den_bootstate.h's asymmetry: the
 * bootloader chose a verified GOOD spare, its best-effort takeover of
 * active_slot did not land, and the firmware now running from that spare
 * promotes it. The slot needs no write, so the active_slot guard — which
 * protects the write a promotion would make — must not answer STATE for it.
 * Every slot that does need the write keeps the guard. */
static int case_bootstate_promote_good_spare(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    uint32_t writes_before;

    /* active_slot still names slot 0; the GOOD spare is slot 1. */
    CHECK(boot_seed(0u, (uint16_t)DEN_SLOT_FAILED, 0u,
                    (uint16_t)DEN_SLOT_GOOD, 0u) == 0);
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK_U64(state.active_slot, 0u);
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);

    writes_before = boot.writes;
    CHECK(den_bootstate_promote(&boot.io, &state, &cache, 1u) ==
          DEN_REFUSE_NONE);
    CHECK_U64(boot.writes, writes_before); /* no write, so nothing to fail */
    CHECK_U64(state.active_slot, 0u);      /* nothing committed in memory */
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);

    /* The same answer with no medium at all: the path performs no I/O. */
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    state.active_slot = 0u;
    state.slot_state[0] = (uint16_t)DEN_SLOT_FAILED;
    state.slot_state[1] = (uint16_t)DEN_SLOT_GOOD;
    cache.loaded = 1u;
    CHECK(den_bootstate_promote(NULL, &state, &cache, 1u) == DEN_REFUSE_NONE);

    /* The guard keeps a slot that needs the write: a TRYING spare the state
     * does not name as active is still refused… */
    CHECK(boot_seed(0u, (uint16_t)DEN_SLOT_FAILED, 0u,
                    (uint16_t)DEN_SLOT_TRYING, 0u) == 0);
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK(den_bootstate_promote(&boot.io, &state, &cache, 1u) ==
          DEN_REFUSE_STATE);

    /* …and the active TRYING slot still promotes through the write. */
    CHECK(boot_seed(1u, (uint16_t)DEN_SLOT_FAILED, 0u,
                    (uint16_t)DEN_SLOT_TRYING, 0u) == 0);
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK(den_bootstate_promote(&boot.io, &state, &cache, 1u) ==
          DEN_REFUSE_NONE);
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);
    CHECK(boot_reread(&state, &cache) == 0);
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD);
    CHECK_U64(state.active_slot, 1u);
    return 0;
}

/* den_state_read's refusal precedence, §10.10: only two absent magics prove
 * an unprovisioned device. A readable record with another format version or
 * a torn payload is not absence — the specific VERSION / RECORD_CRC refusal
 * must survive, because the empty state it would otherwise collapse into is
 * what den_bootstate_choose() answers NO_IMAGE for. Transport failures keep
 * their own policy: they are returned before any record-level refusal. */

struct fail_one_sector {
    den_sector_io io;
    uint64_t fail_sector;
    int armed;
};

static den_refusal fail_one_read(den_sector_io *self, uint64_t sector,
                                 uint32_t count, uint8_t *into)
{
    struct fail_one_sector *failing = (struct fail_one_sector *)self;
    if (failing->armed != 0 && sector == failing->fail_sector)
        return DEN_REFUSE_IO;
    return boot_read(self, sector, count, into);
}

static den_refusal fail_one_write(den_sector_io *self, uint64_t sector,
                                  uint32_t count, const uint8_t *from)
{
    (void)self;
    (void)sector;
    (void)count;
    (void)from;
    return DEN_REFUSE_IO;
}

/* Both state copies valid: copy 0 at generation 1, copy 1 at generation 2. */
static int state_seed_pair(void)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;

    memset(boot_bytes, 0, sizeof(boot_bytes));
    boot_checkpoint();
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 0u);

    memset(&next, 0, sizeof(next));
    next.slot_state[0] = (uint16_t)DEN_SLOT_GOOD;
    next.slot_state[1] = (uint16_t)DEN_SLOT_TRYING;
    CHECK(den_state_write(&boot.io, &next, &state, &cache) == DEN_REFUSE_NONE);
    next.slot_state[1] = (uint16_t)DEN_SLOT_GOOD;
    CHECK(den_state_write(&boot.io, &next, &state, &cache) == DEN_REFUSE_NONE);
    return 0;
}

static uint8_t *state_copy_at(uint32_t copy)
{
    return boot_bytes + (size_t)(DEN_SEC_STATE0 + copy) * DEN_SECTOR_BYTES;
}

/* Break a copy's validation at a chosen layer: 0 magic, 1 version, 2 CRC.
 * The version check runs before the CRC, and a one-byte burst always changes
 * the CRC-32C, so each layer fails for its own reason and no other. */
static void state_copy_break(uint32_t copy, int layer)
{
    uint8_t *sector = state_copy_at(copy);

    if (layer == 0)
        memset(sector, 0, DEN_SECTOR_BYTES);
    else if (layer == 1)
        sector[DEN_RECORD_VERSION_AT] ^= 0xFFu;
    else
        sector[DEN_STATE_GENERATION_AT] ^= 0xFFu;
}

static int case_state_read_refusal_precedence(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    struct fail_one_sector failing;
    den_refusal err;

    /* Both copies unreadable at the same layer: the specific refusal. */
    CHECK(state_seed_pair() == 0);
    state_copy_break(0u, 1);
    state_copy_break(1u, 1);
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_VERSION);
    CHECK_U64(cache.loaded, 0u);

    CHECK(state_seed_pair() == 0);
    state_copy_break(0u, 2);
    state_copy_break(1u, 2);
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_RECORD_CRC);
    CHECK_U64(cache.loaded, 0u);

    /* One absent magic does not mask the other copy's specific refusal. */
    CHECK(state_seed_pair() == 0);
    state_copy_break(0u, 0);
    state_copy_break(1u, 1);
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_VERSION);

    CHECK(state_seed_pair() == 0);
    state_copy_break(0u, 0);
    state_copy_break(1u, 2);
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_RECORD_CRC);

    /* Two specific refusals: the version answer is the one returned. */
    CHECK(state_seed_pair() == 0);
    state_copy_break(0u, 1);
    state_copy_break(1u, 2);
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_VERSION);

    /* Two absent magics are the one unprovisioned answer: empty, not an
     * error. */
    CHECK(state_seed_pair() == 0);
    state_copy_break(0u, 0);
    state_copy_break(1u, 0);
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 0u);
    CHECK_U64(state.generation, 0u);
    CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_EMPTY);
    CHECK(state.slot_state[1] == (uint16_t)DEN_SLOT_EMPTY);

    /* Transport keeps its policy: an IO failure is returned before any
     * record-level refusal, whichever copy it came from. */
    CHECK(state_seed_pair() == 0);
    state_copy_break(1u, 1); /* copy 1 answers VERSION */
    memset(&failing, 0, sizeof(failing));
    failing.io.read = fail_one_read;
    failing.io.write = fail_one_write;
    failing.io.sector_bytes = DEN_SECTOR_BYTES;
    failing.fail_sector = (uint64_t)DEN_RECORDS_SECTOR + DEN_SEC_STATE0;
    failing.armed = 1;
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&failing.io, &state, &cache);
    CHECK(err == DEN_REFUSE_IO);
    CHECK_U64(cache.loaded, 0u);

    /* One valid copy is enough: the redundancy answers NONE, and the broken
     * copy's refusal does not veto it. */
    CHECK(state_seed_pair() == 0);
    state_copy_break(1u, 1);
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    err = den_state_read(&boot.io, &state, &cache);
    CHECK(err == DEN_REFUSE_NONE);
    CHECK_U64(cache.loaded, 1u);
    CHECK_U64(cache.copy, 0u); /* copy 0, generation 1, is the valid one */
    CHECK_U64(state.generation, 1u);
    return 0;
}

int main(void)
{
    static const struct storage_case cases[] = {
        { "multi-sector append cut sweep", case_multisector_append },
        { "reused bank compaction cut sweep", case_reused_bank },
        { "append cache reorder stale frame",
          case_append_reorder_stale_frame },
        { "flush failure cut sweep", case_flush_failure },
        { "boot state sector-offset cut sweep", case_bootstate_cuts },
        { "boot state preserves second slot error",
          case_bootstate_second_slot_error },
        { "good spare chosen with absent io",
          case_bootstate_good_fallback_absent },
        { "good spare chosen under persistent write failure",
          case_bootstate_good_fallback_persistent },
        { "good spare chosen when takeover fails transiently",
          case_bootstate_good_fallback_transient },
        { "good spare chosen when trying attempt unrecordable",
          case_bootstate_good_fallback_trying_unrecordable },
        { "good spare promoted after unlanded takeover",
          case_bootstate_promote_good_spare },
        { "state read keeps specific refusals ahead of empty",
          case_state_read_refusal_precedence },
    };
    int result;

    media.size = DEN_STATE_PARTITION_BYTES;
    media.bytes = (uint8_t *)calloc(1u, (size_t)media.size);
    if (media.bytes == NULL) {
        fprintf(stderr, "power-cut matrix: cannot allocate the partition\n");
        return 1;
    }
    media_checkpoint();

    boot.io.read = boot_read;
    boot.io.write = boot_write;
    boot.io.sector_bytes = DEN_SECTOR_BYTES;
    boot_checkpoint();

    result = storage_run("power-cut matrix", cases,
                         (int)(sizeof(cases) / sizeof(cases[0])));
    free(media.bytes);
    return result;
}
