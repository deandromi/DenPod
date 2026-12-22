/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_promote.c — §10.5's promotion through the firmware's sector seam.
 *
 * The record layer is the boot chain's own (shared/services/state), and these
 * cases drive it through den_storage_promote_io and den_storage_promote_active_io
 * with an in-memory sector map: write a state, promote, read it back. The
 * drive's record lookup (base 0, the MBR entries, the shrouded boundaries) is
 * the bootloader's own list and the boot lane's suite covers that list; what
 * these cases add is that the firmware reaches the same seam, that a closed
 * drive is a refusal rather than a guess, and that the fallback for a boot
 * whose handoff page names no slot promotes the active TRYING slot only.
 *
 * The policy cases at the end are den_promote's: which promotion the page
 * facts choose, and that a promotion which does not land leaves §8.5's failure
 * record (read back through the real den_prefs over the suite's state media).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_block.h"
#include "den_bootstate.h"
#include "den_promote.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_storage.h"
#include "den_test.h"
#include "den_update.h"
#include "state_media.h"

#define TEST_SECTORS 16u
#define TEST_FIRST_SECTOR ((uint32_t)(DEN_RECORDS_SECTOR + DEN_SEC_STATE0))

struct test_io
{
    den_sector_io io;
    uint8_t sectors[TEST_SECTORS][DEN_SECTOR_BYTES];
    uint32_t writes;
    uint8_t timeout;
    uint8_t garbage;
};

static struct test_io media;

static int32_t test_sector_index(uint64_t sector)
{
    if ((sector < (uint64_t)TEST_FIRST_SECTOR)
        || (sector >= (uint64_t)(TEST_FIRST_SECTOR + TEST_SECTORS)))
        return -1;
    return (int32_t)(sector - (uint64_t)TEST_FIRST_SECTOR);
}

/* The first sector of the record area is the state copy 0; `sector_index`
 * refuses everything else, which is what makes a wrong base a failing case and
 * not a silent zero page. */
static den_refusal test_read(den_sector_io *self, uint64_t sector,
                             uint32_t count, uint8_t *into)
{
    struct test_io *m = (struct test_io *)self;
    uint32_t i;

    if ((m == NULL) || (into == NULL) || (count == 0u))
        return DEN_REFUSE_ARGUMENT;
    if (m->timeout != 0u)
        return DEN_REFUSE_TIMEOUT;
    for (i = 0u; i < count; ++i)
    {
        int32_t index = test_sector_index(sector + i);

        if (index < 0)
            return DEN_REFUSE_RANGE;
        if (m->garbage != 0u)
            memset(into + (i * DEN_SECTOR_BYTES), 0xA5, DEN_SECTOR_BYTES);
        else
            memcpy(into + (i * DEN_SECTOR_BYTES), m->sectors[index],
                   DEN_SECTOR_BYTES);
    }
    return DEN_REFUSE_NONE;
}

static den_refusal test_write(den_sector_io *self, uint64_t sector,
                              uint32_t count, const uint8_t *from)
{
    struct test_io *m = (struct test_io *)self;
    uint32_t i;

    if ((m == NULL) || (from == NULL) || (count == 0u))
        return DEN_REFUSE_ARGUMENT;
    if (m->timeout != 0u)
        return DEN_REFUSE_TIMEOUT;
    for (i = 0u; i < count; ++i)
    {
        int32_t index = test_sector_index(sector + i);

        if (index < 0)
            return DEN_REFUSE_RANGE;
        memcpy(m->sectors[index], from + (i * DEN_SECTOR_BYTES),
               DEN_SECTOR_BYTES);
    }
    m->writes++;
    return DEN_REFUSE_NONE;
}

static void fresh(void)
{
    memset(&media, 0, sizeof media);
    media.io.read = test_read;
    media.io.write = test_write;
    media.io.sector_bytes = DEN_SECTOR_BYTES;
}

/* A state with one slot trying, as the bootloader's choose leaves it before a
 * jump. */
static den_refusal write_state(uint32_t active, uint16_t s0, uint16_t s1,
                               uint16_t a0, uint16_t a1)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    if (den_state_read(&media.io, &state, &cache) != DEN_REFUSE_NONE)
        return DEN_REFUSE_IO;
    next = state;
    next.active_slot = active;
    next.slot_state[0] = s0;
    next.slot_state[1] = s1;
    next.attempts[0] = a0;
    next.attempts[1] = a1;
    return den_state_write(&media.io, &next, &state, &cache);
}

static den_refusal write_trying(uint32_t slot)
{
    uint16_t states[2] = { (uint16_t)DEN_SLOT_EMPTY, (uint16_t)DEN_SLOT_EMPTY };
    uint16_t attempts[2] = { 0u, 0u };

    states[slot] = (uint16_t)DEN_SLOT_TRYING;
    attempts[slot] = 1u;
    return write_state(slot, states[0], states[1], attempts[0], attempts[1]);
}

static int case_promote_marks_the_slot_good(void)
{
    den_boot_state state;
    den_boot_state_cache cache;

    den_promotion changed = DEN_PROMOTION_NONE;
    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    CHECK_EQ(den_storage_promote_io(&media.io, 0u, &changed), DEN_OK);

    CHECK_EQ(changed, DEN_PROMOTION_BOOT);
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(state.attempts[0], 0u); /* a promotion resets the count */
    CHECK_EQ(state.active_slot, 0u);

    /* A second promotion is a no-op and succeeds: the image may run its
     * self-test on every boot. */
    CHECK_EQ(den_storage_promote_io(&media.io, 0u, &changed), DEN_OK);
    CHECK_EQ(changed, DEN_PROMOTION_NONE);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);

    /* Slot 1 has no image: promoting it is the state's refusal, not a write. */
    {
        uint32_t writes = media.writes;

        CHECK_EQ(den_storage_promote_io(&media.io, 1u, NULL), DEN_ERR_STATE);
        CHECK_EQ(media.writes, writes);
    }
    CHECK_EQ(write_state(1u, DEN_SLOT_GOOD, DEN_SLOT_TRYING, 0u, 1u), DEN_REFUSE_NONE);
    CHECK_EQ(den_storage_promote_io(&media.io, 1u, &changed), DEN_OK);
    CHECK_EQ(changed, DEN_PROMOTION_UPDATE);
    CHECK_EQ(den_storage_promote_io(&media.io, 1u, &changed), DEN_OK);
    CHECK_EQ(changed, DEN_PROMOTION_NONE);
    return 0;
}

static int case_promote_does_not_invent_a_state(void)
{
    fresh();
    /* Neither copy validates: the record layer answers with the empty state and
     * cache.loaded 0, and den_bootstate_promote refuses rather than writing a
     * state nobody chose. */
    CHECK_EQ(den_storage_promote_io(&media.io, 0u, NULL), DEN_ERR_STATE);
    CHECK_EQ(media.writes, 0u);
    return 0;
}

static int case_promote_maps_refusals(void)
{
    den_sector_io bad = media.io;

    fresh();
    CHECK_EQ(den_storage_promote_io(NULL, 0u, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_promote_io(&bad, 2u, NULL), DEN_ERR_ARGUMENT);
    bad.sector_bytes = DEN_BLOCK_SECTOR_BYTES * 8u;
    CHECK_EQ(den_storage_promote_io(&bad, 0u, NULL), DEN_ERR_ARGUMENT);

    /* A bus that does not answer is the timeout, and it is the drive's
     * vocabulary mapped at this seam. */
    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    media.timeout = 1u;
    CHECK_EQ(den_storage_promote_io(&media.io, 0u, NULL), DEN_ERR_TIMEOUT);

    /* A header that is not one of ours leaves the state unreadable and the
     * promotion a state refusal. */
    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    media.garbage = 1u;
    CHECK_EQ(den_storage_promote_io(&media.io, 0u, NULL), DEN_ERR_STATE);

    /* The slot's own reader refuses a sector outside the record area — the
     * bound is the drive's, not the format's. */
    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    {
        uint8_t page[DEN_SECTOR_BYTES];

        CHECK_EQ(media.io.read(&media.io, 0u, 1u, page), DEN_REFUSE_RANGE);
        CHECK_EQ(media.io.read(&media.io, (uint64_t)TEST_FIRST_SECTOR, 1u,
                               page),
                 DEN_REFUSE_NONE);
    }
    return 0;
}

static int case_a_closed_drive_is_not_promoted(void)
{
    den_storage storage;

    memset(&storage, 0, sizeof storage);
    CHECK_EQ(den_storage_promote_slot(NULL, 0u, NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_promote_slot(&storage, 0u, NULL), DEN_ERR_STATE);

    storage.open = 1u;
    CHECK_EQ(den_storage_promote_slot(&storage, 0u, NULL), DEN_ERR_STATE);
    storage.ready = 1u;
    storage.ident.sectors = 0u; /* nowhere for a record to live */
    CHECK_EQ(den_storage_promote_slot(&storage, 0u, NULL), DEN_ERR_STATE);

    CHECK_EQ(den_storage_promote_active(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_promote_active(&storage), DEN_ERR_STATE);
    return 0;
}

/* --- the fallback: the state names the slot the page could not ------------ */

static int case_active_promotion_marks_the_trying_slot_good(void)
{
    den_boot_state state;
    den_boot_state_cache cache;

    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_OK);

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(state.attempts[0], 0u);

    /* The active slot is the one promoted, not slot 0 by habit: here slot 1
     * runs and slot 0 is the failed one it took over from. */
    fresh();
    CHECK_EQ(write_state(1u, (uint16_t)DEN_SLOT_FAILED,
                         (uint16_t)DEN_SLOT_TRYING, 3u, 1u), DEN_REFUSE_NONE);
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_OK);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_FAILED);
    CHECK_EQ(state.attempts[1], 0u);
    return 0;
}

static int case_active_promotion_of_good_is_a_no_op(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    uint32_t writes;

    fresh();
    CHECK_EQ(write_state(0u, (uint16_t)DEN_SLOT_GOOD, (uint16_t)DEN_SLOT_EMPTY,
                         0u, 0u), DEN_REFUSE_NONE);
    writes = media.writes;
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_OK);
    CHECK_EQ(media.writes, writes);

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    return 0;
}

static int case_failed_and_empty_are_not_resurrected(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    uint32_t writes;

    /* The bootloop's own state: slot 0 FAILED after three unrecorded promotions.
     * The fallback must not turn it GOOD wholesale. */
    fresh();
    CHECK_EQ(write_state(0u, (uint16_t)DEN_SLOT_FAILED, (uint16_t)DEN_SLOT_EMPTY,
                         3u, 0u), DEN_REFUSE_NONE);
    writes = media.writes;
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_ERR_STATE);
    CHECK_EQ(media.writes, writes);
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_FAILED);
    CHECK_EQ(state.attempts[0], 3u);

    /* An empty active slot is not filled either: there is no image to mark. */
    fresh();
    CHECK_EQ(write_state(0u, (uint16_t)DEN_SLOT_EMPTY, (uint16_t)DEN_SLOT_EMPTY,
                         0u, 0u), DEN_REFUSE_NONE);
    writes = media.writes;
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_ERR_STATE);
    CHECK_EQ(media.writes, writes);
    return 0;
}

static int case_active_promotion_refusals(void)
{
    den_sector_io bad;

    fresh();
    memset(&bad, 0, sizeof bad);
    CHECK_EQ(den_storage_promote_active_io(NULL), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_promote_active_io(&bad), DEN_ERR_ARGUMENT);
    bad = media.io;
    bad.sector_bytes = DEN_BLOCK_SECTOR_BYTES * 8u;
    CHECK_EQ(den_storage_promote_active_io(&bad), DEN_ERR_ARGUMENT);

    /* Neither copy validates: there is no state to promote from. */
    fresh();
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_ERR_STATE);

    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    media.timeout = 1u;
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_ERR_TIMEOUT);

    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    media.garbage = 1u;
    CHECK_EQ(den_storage_promote_active_io(&media.io), DEN_ERR_STATE);
    return 0;
}

/* --- the decision: page facts in, one promotion out ----------------------- */

struct promote_calls
{
    int slot_calls;
    uint32_t slot_arg;
    int active_calls;
    den_err slot_result;
    den_err active_result;
    int log_calls;
    uint16_t log_code;
    uint32_t log_detail;
    uint64_t log_context;
};

static struct promote_calls calls;

static den_err fake_promote_slot(void *context, uint32_t slot)
{
    struct promote_calls *c = (struct promote_calls *)context;

    ++c->slot_calls;
    c->slot_arg = slot;
    return c->slot_result;
}

static den_err fake_promote_active(void *context)
{
    struct promote_calls *c = (struct promote_calls *)context;

    ++c->active_calls;
    return c->active_result;
}

static void fake_log(void *context, uint16_t code, uint32_t detail,
                     uint64_t log_context)
{
    struct promote_calls *c = (struct promote_calls *)context;

    ++c->log_calls;
    c->log_code = code;
    c->log_detail = detail;
    c->log_context = log_context;
}

static void reset_calls(void)
{
    memset(&calls, 0, sizeof calls);
}

static den_promote_io fake_io(void)
{
    den_promote_io io;

    io.promote_context = &calls;
    io.log_context = &calls;
    io.promote_slot = fake_promote_slot;
    io.promote_active = fake_promote_active;
    io.log_failure = fake_log;
    return io;
}

static int case_the_page_chooses_the_promotion(void)
{
    den_promote_io io = fake_io();

    /* A page this build wrote: its slot, and nothing asked of the state. */
    reset_calls();
    den_promote_after_self_test(&io, 1u, 1u, 1u);
    CHECK_EQ(calls.slot_calls, 1);
    CHECK_EQ(calls.slot_arg, 1u);
    CHECK_EQ(calls.active_calls, 0);
    CHECK_EQ(calls.log_calls, 0);

    /* A page that decoded but denies verification: no promotion at all. */
    reset_calls();
    den_promote_after_self_test(&io, 1u, 0u, 0u);
    CHECK_EQ(calls.slot_calls, 0);
    CHECK_EQ(calls.active_calls, 0);
    CHECK_EQ(calls.log_calls, 0);

    /* No usable page (invalid or absent are the same fact here): the state. */
    reset_calls();
    den_promote_after_self_test(&io, 0u, 0u, 0u);
    CHECK_EQ(calls.slot_calls, 0);
    CHECK_EQ(calls.active_calls, 1);
    CHECK_EQ(calls.log_calls, 0);
    return 0;
}

static int case_a_failed_promotion_is_logged(void)
{
    den_promote_io io = fake_io();

    /* Page path: the error and the page facts are the record. */
    reset_calls();
    calls.slot_result = DEN_ERR_STATE;
    den_promote_after_self_test(&io, 1u, 1u, 1u);
    CHECK_EQ(calls.log_calls, 1);
    CHECK_EQ(calls.log_code, DEN_PROMOTE_FAILURE_CODE);
    CHECK_EQ(calls.log_detail, (uint32_t)DEN_ERR_STATE);
    CHECK_EQ(calls.log_context, (uint64_t)1u | ((uint64_t)1u << 8)
                                    | ((uint64_t)1u << 16));

    /* Fallback path: valid is 0, which is exactly the old bootloader fact. */
    reset_calls();
    calls.active_result = DEN_ERR_TIMEOUT;
    den_promote_after_self_test(&io, 0u, 0u, 0u);
    CHECK_EQ(calls.log_calls, 1);
    CHECK_EQ(calls.log_code, DEN_PROMOTE_FAILURE_CODE);
    CHECK_EQ(calls.log_detail, (uint32_t)DEN_ERR_TIMEOUT);
    CHECK_EQ(calls.log_context, 0u);

    /* A promotion that landed is not a failure. */
    reset_calls();
    den_promote_after_self_test(&io, 1u, 1u, 0u);
    CHECK_EQ(calls.log_calls, 0);
    return 0;
}

static int case_the_failure_record_is_readable(void)
{
    den_promote_io io = fake_io();
    den_prefs prefs;
    den_prefs_failure_record record;
    struct den_state_media handle = tsm_handle();

    if ((tsm_init() != 0) || (tsm_format() != 0))
        return 1;
    CHECK_EQ(den_prefs_open_media(&prefs, &handle), DEN_OK);

    /* The production logger, and the record read back through the real store:
     * the device's next diagnosis is this record, not a discarded return. */
    reset_calls();
    calls.active_result = DEN_ERR_STATE;
    io.log_context = &prefs;
    io.log_failure = den_promote_log_to_prefs;
    den_promote_after_self_test(&io, 0u, 0u, 0u);

    CHECK_EQ(den_prefs_load_last_failure(&prefs, &record), DEN_OK);
    CHECK_EQ(record.source, DEN_PREFS_FAIL_SRC_FIRMWARE);
    CHECK_EQ(record.code, DEN_PROMOTE_FAILURE_CODE);
    CHECK_EQ(record.detail, (uint32_t)DEN_ERR_STATE);
    CHECK_EQ(record.context, 0u);
    return 0;
}

static int case_failure_code_ranges_are_disjoint(void)
{
    uint32_t result;

    CHECK(DEN_PROMOTE_FAILURE_CODE >= DEN_PROMOTE_FAILURE_CODE_MIN);
    CHECK(DEN_PROMOTE_FAILURE_CODE <= DEN_PROMOTE_FAILURE_CODE_MAX);
    CHECK(DEN_UPDATE_FAILURE_CODE_MIN > DEN_PROMOTE_FAILURE_CODE_MAX);
    for (result = DEN_UPDATE_REFUSED_FORMAT;
         result <= DEN_UPDATE_REFUSED_IO; ++result)
    {
        uint16_t code = DEN_UPDATE_FAILURE_CODE(result);

        CHECK(code >= DEN_UPDATE_FAILURE_CODE_MIN);
        CHECK(code <= DEN_UPDATE_FAILURE_CODE_MAX);
        CHECK(code != DEN_PROMOTE_FAILURE_CODE);
    }
    CHECK_EQ(DEN_UPDATE_FAILURE_CODE(DEN_UPDATE_REFUSED_FORMAT),
             DEN_UPDATE_FAILURE_CODE_MIN);
    CHECK_EQ(DEN_UPDATE_FAILURE_CODE(DEN_UPDATE_REFUSED_IO),
             DEN_UPDATE_FAILURE_CODE_MIN
                 + (DEN_UPDATE_REFUSED_IO - DEN_UPDATE_REFUSED_FORMAT));
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "a promotion marks the slot good", case_promote_marks_the_slot_good },
        { "an unreadable state is not invented",
          case_promote_does_not_invent_a_state },
        { "the record layer's refusals are mapped",
          case_promote_maps_refusals },
        { "a closed drive is not promoted",
          case_a_closed_drive_is_not_promoted },
        { "the fallback promotes the active trying slot",
          case_active_promotion_marks_the_trying_slot_good },
        { "an already-good active slot is a no-op",
          case_active_promotion_of_good_is_a_no_op },
        { "a failed or empty slot is not resurrected",
          case_failed_and_empty_are_not_resurrected },
        { "the fallback's refusals are mapped",
          case_active_promotion_refusals },
        { "the page facts choose the promotion",
          case_the_page_chooses_the_promotion },
        { "a failed promotion is logged",
          case_a_failed_promotion_is_logged },
        { "the logged failure is readable from the store",
          case_the_failure_record_is_readable },
        { "promotion and update failure code ranges are disjoint",
          case_failure_code_ranges_are_disjoint }
    };

    return den_test_run("promote", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
