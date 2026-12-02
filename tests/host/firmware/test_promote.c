/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_promote.c — §10.5's promotion through the firmware's sector seam.
 *
 * The record layer is the boot chain's own (shared/services/state), and this
 * case drives it through den_storage_promote_io with an in-memory sector map:
 * write a state with slot 0 trying, promote it, read it back good. The drive's
 * record lookup (base 0, the MBR entries, the shrouded boundaries) is the
 * bootloader's own list and the boot lane's suite covers that list; what this
 * case adds is that the firmware reaches the same seam and that a closed drive
 * is a refusal rather than a guess.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_block.h"
#include "den_bootstate.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_storage.h"
#include "den_test.h"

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
static den_refusal write_trying(uint32_t slot)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    if (den_state_read(&media.io, &state, &cache) != DEN_REFUSE_NONE)
        return DEN_REFUSE_IO;
    next = state;
    next.active_slot = slot;
    next.slot_state[slot] = (uint16_t)DEN_SLOT_TRYING;
    next.attempts[slot] = 1u;
    return den_state_write(&media.io, &next, &state, &cache);
}

static int case_promote_marks_the_slot_good(void)
{
    den_boot_state state;
    den_boot_state_cache cache;

    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    CHECK_EQ(den_storage_promote_io(&media.io, 0u), DEN_OK);

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(state.attempts[0], 0u); /* a promotion resets the count */
    CHECK_EQ(state.active_slot, 0u);

    /* A second promotion is a no-op and succeeds: the image may run its
     * self-test on every boot. */
    CHECK_EQ(den_storage_promote_io(&media.io, 0u), DEN_OK);
    CHECK_EQ(den_state_read(&media.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);

    /* Slot 1 has no image: promoting it is the state's refusal, not a write. */
    {
        uint32_t writes = media.writes;

        CHECK_EQ(den_storage_promote_io(&media.io, 1u), DEN_ERR_STATE);
        CHECK_EQ(media.writes, writes);
    }
    return 0;
}

static int case_promote_does_not_invent_a_state(void)
{
    fresh();
    /* Neither copy validates: the record layer answers with the empty state and
     * cache.loaded 0, and den_bootstate_promote refuses rather than writing a
     * state nobody chose. */
    CHECK_EQ(den_storage_promote_io(&media.io, 0u), DEN_ERR_STATE);
    CHECK_EQ(media.writes, 0u);
    return 0;
}

static int case_promote_maps_refusals(void)
{
    den_sector_io bad = media.io;

    fresh();
    CHECK_EQ(den_storage_promote_io(NULL, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_promote_io(&bad, 2u), DEN_ERR_ARGUMENT);
    bad.sector_bytes = DEN_BLOCK_SECTOR_BYTES * 8u;
    CHECK_EQ(den_storage_promote_io(&bad, 0u), DEN_ERR_ARGUMENT);

    /* A bus that does not answer is the timeout, and it is the drive's
     * vocabulary mapped at this seam. */
    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    media.timeout = 1u;
    CHECK_EQ(den_storage_promote_io(&media.io, 0u), DEN_ERR_TIMEOUT);

    /* A header that is not one of ours leaves the state unreadable and the
     * promotion a state refusal. */
    fresh();
    CHECK_EQ(write_trying(0u), DEN_REFUSE_NONE);
    media.garbage = 1u;
    CHECK_EQ(den_storage_promote_io(&media.io, 0u), DEN_ERR_STATE);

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
    CHECK_EQ(den_storage_promote_slot(NULL, 0u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_promote_slot(&storage, 0u), DEN_ERR_STATE);

    storage.open = 1u;
    CHECK_EQ(den_storage_promote_slot(&storage, 0u), DEN_ERR_STATE);
    storage.ready = 1u;
    storage.ident.sectors = 0u; /* nowhere for a record to live */
    CHECK_EQ(den_storage_promote_slot(&storage, 0u), DEN_ERR_STATE);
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
          case_a_closed_drive_is_not_promoted }
    };

    return den_test_run("promote", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
