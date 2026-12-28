/* Host suite: the power cut in §14.8 case 2, swept byte by byte.
 *
 * The promise this suite exists for is one sentence (§10.5): a cut during a state
 * write may lose the write, and it may not lose the previous state. The fake disk
 * in den_fake_disk.c proves that for a cut at half a sector; this suite proves it
 * for **every** byte offset 0..512, for both copies, on both writes that touch the
 * state: the promotion `trying -> good` and the start counter that is written
 * before the jump.
 *
 * The medium model differs from den_fake_disk's in one deliberate way. There, a cut
 * leaves the device off and every later write fails, because that is what losing
 * power is. Here the write in flight commits a byte budget and then refuses, and
 * the *next* boot has power again: it reads what survived and may write. That is
 * the question a sweep asks — what does the next boot find — and it is asked 513
 * times per write, once per possible cut offset.
 *
 * Every offset must leave den_state_read with a coherent state (§10.5) and
 * den_bootstate_choose with a slot it may launch. DEN_REFUSE_NO_IMAGE is the one
 * answer that would mean the cut destroyed the last readable image, and it must be
 * impossible here; the cases fail loudly with the offset that produced it.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "den_bootstate.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_test.h"

/* The record area of the boot partition, as a window. Every sector this suite
 * names — the header, both manifests and both state copies — is inside it; the
 * images at DEN_SEC_IMAGE0/1 are never touched by the state layer, so modelling
 * them would be eight megabytes of zeroes that prove nothing. Reads and writes
 * outside the window are refused, so a wrong sector is a failing case rather than
 * a silent zero page. */
#define WINDOW_BASE DEN_RECORDS_SECTOR
#define WINDOW_SECTORS 8u

#define STATE0_SECTOR (DEN_RECORDS_SECTOR + DEN_SEC_STATE0)
#define STATE1_SECTOR (DEN_RECORDS_SECTOR + DEN_SEC_STATE1)

/* A sector device with a byte budget on the write in flight. */
struct power_disk {
    den_sector_io io;
    uint32_t writes;
    uint64_t last_sector;
    uint32_t cut_at;        /* bytes of the armed write that reach the medium */
    uint8_t  cut_armed;
};

static uint8_t g_bytes[WINDOW_SECTORS * DEN_SECTOR_BYTES];
static uint8_t g_pristine[WINDOW_SECTORS * DEN_SECTOR_BYTES];
static struct power_disk g_disk;

/* Translate an absolute sector to an offset in the window, or say it is outside. */
static int window_offset(uint64_t sector, uint32_t count, size_t *out)
{
    uint64_t start;

    if (sector < (uint64_t)WINDOW_BASE) {
        return 0;
    }
    start = sector - (uint64_t)WINDOW_BASE;
    if ((start + (uint64_t)count) > (uint64_t)WINDOW_SECTORS) {
        return 0;
    }
    *out = (size_t)start * (size_t)DEN_SECTOR_BYTES;
    return 1;
}

static den_refusal power_read(den_sector_io *self, uint64_t sector, uint32_t count,
                              uint8_t *into)
{
    size_t offset;
    size_t i;

    (void)self;
    if ((into == 0) || (count == 0u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (window_offset(sector, count, &offset) == 0) {
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < (size_t)count * (size_t)DEN_SECTOR_BYTES; i++) {
        into[i] = g_bytes[offset + i];
    }
    return DEN_REFUSE_NONE;
}

static den_refusal power_write(den_sector_io *self, uint64_t sector, uint32_t count,
                               const uint8_t *from)
{
    struct power_disk *disk = (struct power_disk *)self;
    size_t offset;
    size_t i;
    size_t total;

    if ((from == 0) || (count == 0u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (window_offset(sector, count, &offset) == 0) {
        return DEN_REFUSE_IO;
    }
    disk->last_sector = sector;
    total = (size_t)count * (size_t)DEN_SECTOR_BYTES;

    if (disk->cut_armed != 0u) {
        /* The power went with `cut_at` bytes on the platter. Everything beyond the
         * budget keeps the previous content of the sector — old data, or the 0xFF
         * an erased device holds. The write reports the failure, because the
         * caller that launched it never learned it landed. */
        size_t budget = (size_t)disk->cut_at;

        for (i = 0u; (i < total) && (i < budget); i++) {
            g_bytes[offset + i] = from[i];
        }
        disk->writes += 1u;
        disk->cut_armed = 0u;   /* the next boot has power; reads and writes work */
        return DEN_REFUSE_IO;
    }

    for (i = 0u; i < total; i++) {
        g_bytes[offset + i] = from[i];
    }
    disk->writes += 1u;
    return DEN_REFUSE_NONE;
}

static void disk_blank(void)
{
    memset(g_bytes, 0, sizeof g_bytes);
    memset(&g_disk, 0, sizeof g_disk);
    g_disk.io.read = power_read;
    g_disk.io.write = power_write;
    g_disk.io.sector_bytes = DEN_SECTOR_BYTES;
}

static void arm_cut(uint32_t bytes)
{
    g_disk.cut_at = bytes;
    g_disk.cut_armed = 1u;
}

/* Rewind to the state `prepare` left, with power on and no cut armed. */
static void restore(void)
{
    memcpy(g_bytes, g_pristine, sizeof g_bytes);
    g_disk.writes = 0u;
    g_disk.last_sector = 0u;
    g_disk.cut_at = 0u;
    g_disk.cut_armed = 0u;
}

/* A complete boot partition: both manifests valid, and a state that says slot 0 is
 * good, slot 1 is trying with the full three starts available, and slot 1 is the
 * active one. `writes` state writes are performed so the newest copy alternates:
 * an odd count leaves copy 0 newest, an even count leaves copy 1 newest, and the
 * next den_state_write therefore targets a known copy (den_records.c:508). */
static int prepare(unsigned writes)
{
    den_manifest manifest;
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;
    den_refusal err;
    uint32_t slot;
    uint32_t i;

    disk_blank();

    for (slot = 0u; slot < 2u; slot++) {
        memset(&manifest, 0, sizeof manifest);
        manifest.format_version = (uint16_t)DEN_RECORD_FORMAT_VERSION;
        manifest.slot = (uint16_t)slot;
        manifest.board_id = 0x6u;
        manifest.load_address = 0x08000000u;
        manifest.image_length = 1024u;
        manifest.image_sector = den_slot_image_sector(slot);
        manifest.key_id = (uint16_t)1u;
        for (i = 0u; i < 32u; i++) {
            manifest.image_sha256[i] = (uint8_t)((slot * 32u) + i);
        }
        for (i = 0u; i < 64u; i++) {
            manifest.signature[i] = (uint8_t)(0xA0u + i);
        }
        if (den_manifest_write(&g_disk.io, &manifest) != DEN_REFUSE_NONE) {
            return 1;
        }
    }

    if (writes == 0u) {
        return 1;       /* every case needs a readable state */
    }

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    err = den_state_read(&g_disk.io, &state, &cache);
    if ((err != DEN_REFUSE_NONE) || (cache.loaded != 0u)) {
        return 1;
    }

    memset(&next, 0, sizeof next);
    next.active_slot = 1u;
    next.slot_state[0] = (uint16_t)DEN_SLOT_GOOD;
    next.slot_state[1] = (uint16_t)DEN_SLOT_TRYING;
    next.attempts[0] = 0u;
    next.attempts[1] = 0u;
    next.last_reason = 0u;

    for (i = 0u; i < writes; i++) {
        if (den_state_write(&g_disk.io, &next, &state, &cache) != DEN_REFUSE_NONE) {
            return 1;
        }
    }

    memcpy(g_pristine, g_bytes, sizeof g_bytes);
    return 0;
}

/* The coherence rules of den_records.c, re-stated here so the suite does not trust
 * the reader it is testing to say whether what it read is possible. */
static int test_state_coherent(const den_boot_state *state)
{
    uint32_t i;

    if (state->active_slot > 1u) {
        return 0;
    }
    for (i = 0u; i < 2u; i++) {
        if (state->slot_state[i] > (uint16_t)DEN_SLOT_FAILED) {
            return 0;
        }
        if (state->attempts[i] > (uint16_t)DEN_BOOT_ATTEMPTS_MAX) {
            return 0;
        }
    }
    return 1;
}

static int test_manifests_readable(void)
{
    den_manifest manifest;
    uint32_t slot;

    for (slot = 0u; slot < 2u; slot++) {
        memset(&manifest, 0, sizeof manifest);
        if (den_manifest_read(&g_disk.io, slot, &manifest) != DEN_REFUSE_NONE) {
            return 0;
        }
        if (manifest.slot != (uint16_t)slot) {
            return 0;
        }
    }
    return 1;
}

static void corrupt_sector(uint64_t sector, uint32_t at)
{
    size_t offset;

    if (window_offset(sector, 1u, &offset) != 0) {
        g_bytes[offset + (size_t)at] ^= 0xFFu;
    }
}

/* One state write, torn at a chosen offset, with the result the model owes: the
 * budget landed and the rest of the sector is the old content. The instrument is
 * checked before any sweep leans on it. */
static int case_cut_model(void)
{
    uint8_t a[DEN_SECTOR_BYTES];
    uint8_t b[DEN_SECTOR_BYTES];
    size_t offset;
    uint32_t i;

    disk_blank();
    CHECK_EQ(window_offset(STATE0_SECTOR, 1u, &offset), 1);
    memset(a, 0x11, sizeof a);
    memset(b, 0x22, sizeof b);

    CHECK_EQ(g_disk.io.write(&g_disk.io, STATE0_SECTOR, 1u, a), DEN_REFUSE_NONE);
    CHECK_EQ(g_bytes[offset], 0x11u);

    arm_cut(0u);
    CHECK_EQ(g_disk.io.write(&g_disk.io, STATE0_SECTOR, 1u, b), DEN_REFUSE_IO);
    for (i = 0u; i < DEN_SECTOR_BYTES; i++) {
        CHECK_EQ(g_bytes[offset + i], 0x11u);
    }

    arm_cut(256u);
    CHECK_EQ(g_disk.io.write(&g_disk.io, STATE0_SECTOR, 1u, b), DEN_REFUSE_IO);
    for (i = 0u; i < 256u; i++) {
        CHECK_EQ(g_bytes[offset + i], 0x22u);
    }
    for (i = 256u; i < DEN_SECTOR_BYTES; i++) {
        CHECK_EQ(g_bytes[offset + i], 0x11u);
    }

    arm_cut(DEN_SECTOR_BYTES);
    CHECK_EQ(g_disk.io.write(&g_disk.io, STATE0_SECTOR, 1u, b), DEN_REFUSE_IO);
    for (i = 0u; i < DEN_SECTOR_BYTES; i++) {
        CHECK_EQ(g_bytes[offset + i], 0x22u);
    }
    return 0;
}

/* §14.8 case 2, promotion. Slot 0 is good and slot 1 is trying; the firmware in
 * slot 1 promotes itself, and the power goes at every offset of the write. The
 * answer at the next boot must be a launchable slot, never NO_IMAGE, and the
 * surviving record must still pass its CRC and the coherence rules. */
static int promotion_sweep(unsigned established, uint8_t expected_newest,
                           uint64_t written_sector, const char *label)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;
    den_refusal err;
    uint32_t at;
    uint32_t saw_trying = 0u;
    uint32_t saw_good = 0u;

    CHECK_EQ(prepare(established), 0);
    CHECK_EQ(test_manifests_readable(), 1);

    for (at = 0u; at <= (uint32_t)DEN_SECTOR_BYTES; at++) {
        restore();

        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
        CHECK_EQ(cache.loaded, 1u);
        CHECK_EQ(cache.copy, expected_newest);
        CHECK_EQ(state.active_slot, 1u);
        CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
        CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_TRYING);
        CHECK_EQ(state.attempts[1], 0u);

        arm_cut(at);
        err = den_bootstate_promote(&g_disk.io, &state, &cache, 1u);
        if (err != DEN_REFUSE_IO) {
            fprintf(stderr, "  %s: promote returned %u at cut %u\n",
                    label, (unsigned)err, (unsigned)at);
        }
        CHECK_EQ(err, DEN_REFUSE_IO);
        CHECK_EQ(g_disk.writes, 1u);
        CHECK_EQ(g_disk.last_sector, written_sector);

        /* Power returns. This is the read the next boot performs. */
        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        err = den_state_read(&g_disk.io, &state, &cache);
        if (err != DEN_REFUSE_NONE) {
            fprintf(stderr, "  %s: state unreadable after cut %u (err %u)\n",
                    label, (unsigned)at, (unsigned)err);
        }
        CHECK_EQ(err, DEN_REFUSE_NONE);
        CHECK_EQ(cache.loaded, 1u);
        CHECK_EQ(test_state_coherent(&state), 1);
        CHECK(state.generation >= 1u);
        CHECK(state.active_slot <= 1u);
        /* A cut can lose the promotion or land it; it can never lose the slot
         * being promoted, which is the whole reason two copies exist. */
        CHECK((state.slot_state[1] == (uint16_t)DEN_SLOT_TRYING)
              || (state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD));
        if (state.slot_state[1] == (uint16_t)DEN_SLOT_GOOD) {
            saw_good += 1u;
        } else {
            saw_trying += 1u;
        }

        err = den_bootstate_choose(&g_disk.io, &state, &cache, &choice);
        if ((err != DEN_REFUSE_NONE) || (choice.slot > 1u)) {
            fprintf(stderr, "  %s: choose returned %u for slot %u at cut %u\n",
                    label, (unsigned)err, (unsigned)choice.slot, (unsigned)at);
        }
        CHECK_EQ(err, DEN_REFUSE_NONE);
        CHECK_EQ(choice.slot, 1u);

        /* The attempt recording that choose just performed must leave a state
         * that the boot after it can still read. */
        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
        CHECK_EQ(cache.loaded, 1u);
        CHECK_EQ(test_state_coherent(&state), 1);
    }
    /* The sweep covered every offset, and it saw both halves of the promise: the
     * promotion lost (slot 1 still trying) and the promotion landed (slot 1 good).
     * A loop that stopped early, or a model that always cut the same way, would
     * fail here rather than pass with nothing proved. */
    CHECK_EQ(at, (uint32_t)DEN_SECTOR_BYTES + 1u);
    CHECK(saw_trying > 0u);
    CHECK(saw_good > 0u);
    return 0;
}

/* §14.8 case 2 on the write that matters for three-strike safety: the counter is
 * written *before* the jump, so a cut during it must not turn three tries into
 * unlimited ones. The attempt cannot be recorded, so choose refuses to launch the
 * unproven slot (§10.5) and takes the good one instead.
 *
 * The harm avoided is exact: the interrupted write is the only record that this
 * start happened. den_records.c commits nothing on a refused write, so the
 * fallback is built from the state as it was, and it lands on the other — older,
 * valid — copy's sector. */
static int attempt_sweep(unsigned established, uint8_t expected_newest,
                         uint64_t written_sector, const char *label)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;
    den_refusal err;
    uint32_t at;

    CHECK_EQ(prepare(established), 0);

    for (at = 0u; at <= (uint32_t)DEN_SECTOR_BYTES; at++) {
        restore();

        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
        CHECK_EQ(cache.loaded, 1u);
        CHECK_EQ(cache.copy, expected_newest);
        CHECK_EQ(state.active_slot, 1u);
        CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_TRYING);
        CHECK_EQ(state.attempts[1], 0u);

        arm_cut(at);
        err = den_bootstate_choose(&g_disk.io, &state, &cache, &choice);
        if ((err != DEN_REFUSE_NONE) || (choice.slot != 0u)
            || (choice.avoided != DEN_REFUSE_STATE)) {
            fprintf(stderr,
                    "  %s: choose returned %u slot %u avoided %u at cut %u\n",
                    label, (unsigned)err, (unsigned)choice.slot,
                    (unsigned)choice.avoided, (unsigned)at);
        }
        /* The torn attempt, then the fallback write into the same copy. */
        CHECK_EQ(g_disk.writes, 2u);
        CHECK_EQ(g_disk.last_sector, written_sector);

        CHECK_EQ(err, DEN_REFUSE_NONE);
        CHECK_EQ(choice.slot, 0u);
        CHECK_EQ(choice.avoided, DEN_REFUSE_STATE);

        /* The state after the fallback: slot 0 active and good, still coherent,
         * with the unproven slot intact and no fourth attempt recorded. */
        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
        CHECK_EQ(cache.loaded, 1u);
        CHECK_EQ(test_state_coherent(&state), 1);
        CHECK_EQ(state.active_slot, 0u);
        CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
        CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_TRYING);

        /* And the boot after that one starts the good slot without a write. */
        {
            uint32_t before = g_disk.writes;

            memset(&state, 0, sizeof state);
            memset(&cache, 0, sizeof cache);
            CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
            CHECK_EQ(den_bootstate_choose(&g_disk.io, &state, &cache, &choice),
                     DEN_REFUSE_NONE);
            CHECK_EQ(choice.slot, 0u);
            CHECK_EQ(choice.avoided, DEN_REFUSE_NONE);
            CHECK_EQ(g_disk.writes, before);
        }
    }
    /* Every offset, not a prefix of them. */
    CHECK_EQ(at, (uint32_t)DEN_SECTOR_BYTES + 1u);
    return 0;
}

/* Three starts without a promotion. The counter is written before each jump, so
 * the three starts are choose calls 1, 2 and 3; call 4 finds it exhausted, marks
 * the slot failed and takes over slot 0 in the same pass (§10.5). */
static int case_three_strikes(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_choice choice;
    uint32_t writes;
    uint32_t i;

    CHECK_EQ(prepare(3u), 0);
    restore();

    for (i = 0u; i < 3u; i++) {
        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
        CHECK_EQ(cache.loaded, 1u);
        CHECK_EQ(state.active_slot, 1u);
        CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_TRYING);
        CHECK_EQ(state.attempts[1], i);

        CHECK_EQ(den_bootstate_choose(&g_disk.io, &state, &cache, &choice),
                 DEN_REFUSE_NONE);
        CHECK_EQ(choice.slot, 1u);
        CHECK_EQ(choice.avoided, DEN_REFUSE_NONE);

        memset(&state, 0, sizeof state);
        memset(&cache, 0, sizeof cache);
        CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
        CHECK_EQ(state.attempts[1], i + 1u);
        CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_TRYING);
    }

    /* Fourth power-on: the third start did not promote. */
    CHECK_EQ(den_bootstate_choose(&g_disk.io, &state, &cache, &choice),
             DEN_REFUSE_NONE);
    CHECK_EQ(choice.slot, 0u);
    CHECK_EQ(choice.avoided, DEN_REFUSE_NO_IMAGE);

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(test_state_coherent(&state), 1);
    CHECK_EQ(state.active_slot, 0u);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_FAILED);
    CHECK_EQ(state.attempts[1], (uint16_t)DEN_BOOT_ATTEMPTS_MAX);
    CHECK_EQ(state.last_reason, (uint32_t)DEN_REFUSE_NO_IMAGE);

    /* The fifth boot starts the good slot and writes nothing: an image that has
     * proven itself needs no write to be launched (den_bootstate.h). */
    writes = g_disk.writes;
    CHECK_EQ(den_bootstate_choose(&g_disk.io, &state, &cache, &choice),
             DEN_REFUSE_NONE);
    CHECK_EQ(choice.slot, 0u);
    CHECK_EQ(choice.avoided, DEN_REFUSE_NONE);
    CHECK_EQ(g_disk.writes, writes);
    return 0;
}

/* One copy torn mid-sector, the other intact. The highest valid copy wins, in both
 * directions: a broken newer copy falls back to the older generation, and a broken
 * older copy is simply not chosen. The byte flipped is at 300, past every field
 * except the CRC, so the check that refuses it can only be the CRC — a broken
 * magic would be a different refusal and a different bug. */
static int case_asymmetric_corruption(void)
{
    den_boot_state state;
    den_boot_state_cache cache;

    /* Newest copy (copy 1, generation 2) broken; copy 0 holds generation 1. */
    CHECK_EQ(prepare(2u), 0);
    restore();
    corrupt_sector(STATE1_SECTOR, 300u);
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(cache.loaded, 1u);
    CHECK_EQ(cache.copy, 0u);
    CHECK_EQ(state.generation, 1u);
    CHECK_EQ(test_state_coherent(&state), 1);

    /* Reverse: the older copy (copy 0, generation 1) broken; copy 1 holds 2. */
    CHECK_EQ(prepare(2u), 0);
    restore();
    corrupt_sector(STATE0_SECTOR, 300u);
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(cache.loaded, 1u);
    CHECK_EQ(cache.copy, 1u);
    CHECK_EQ(state.generation, 2u);
    CHECK_EQ(test_state_coherent(&state), 1);

    /* Both copies broken is not an unprovisioned device: the CRC refusal must
     * reach the caller instead of being reclassified as NO_IMAGE. */
    CHECK_EQ(prepare(2u), 0);
    restore();
    corrupt_sector(STATE0_SECTOR, 300u);
    corrupt_sector(STATE1_SECTOR, 300u);
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&g_disk.io, &state, &cache),
             DEN_REFUSE_RECORD_CRC);
    CHECK_EQ(cache.loaded, 0u);
    return 0;
}

/* The two copies a promotion can be told to write. prepare(3) leaves copy 0 newest,
 * so den_state_write targets copy 1; prepare(2) leaves copy 1 newest and targets
 * copy 0. Both branches of den_records.c:508 are therefore swept. */
static int case_promote_copy_b(void)
{
    return promotion_sweep(3u, 0u, STATE1_SECTOR, "promote/copy B");
}

static int case_promote_copy_a(void)
{
    return promotion_sweep(2u, 1u, STATE0_SECTOR, "promote/copy A");
}

static int case_attempt_copy_b(void)
{
    return attempt_sweep(3u, 0u, STATE1_SECTOR, "attempt/copy B");
}

static int case_attempt_copy_a(void)
{
    return attempt_sweep(2u, 1u, STATE0_SECTOR, "attempt/copy A");
}

/* B1 regression: when the first (active) slot is FAILED and the second slot's
 * consider() returns a real error — here a TRYING slot whose attempts are
 * exhausted and whose mark_failed write is cut — the specific error must
 * survive. The old code copied the second error only when avoided was NONE,
 * so a first-slot FAILED (which sets avoided to NO_IMAGE) collapsed the
 * second slot's DEN_REFUSE_IO into the terminal NO_IMAGE. */
static int case_second_slot_error_outranks_no_image(void)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;
    den_boot_choice choice;
    den_refusal err;
    den_manifest manifest;
    uint32_t slot;
    uint32_t i;

    disk_blank();

    /* Both manifests valid, so the refusal comes from the state layer. */
    for (slot = 0u; slot < 2u; slot++) {
        memset(&manifest, 0, sizeof manifest);
        manifest.format_version = (uint16_t)DEN_RECORD_FORMAT_VERSION;
        manifest.slot = (uint16_t)slot;
        manifest.board_id = 0x6u;
        manifest.load_address = 0x08000000u;
        manifest.image_length = 1024u;
        manifest.image_sector = den_slot_image_sector(slot);
        manifest.key_id = (uint16_t)1u;
        for (i = 0u; i < 32u; i++) {
            manifest.image_sha256[i] = (uint8_t)((slot * 32u) + i);
        }
        for (i = 0u; i < 64u; i++) {
            manifest.signature[i] = (uint8_t)(0xA0u + i);
        }
        CHECK_EQ(den_manifest_write(&g_disk.io, &manifest), DEN_REFUSE_NONE);
    }

    /* Write the state: active slot 0 is FAILED; slot 1 is TRYING with all
     * three attempts spent. */
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(cache.loaded, 0u);

    memset(&next, 0, sizeof next);
    next.active_slot = 0u;
    next.slot_state[0] = (uint16_t)DEN_SLOT_FAILED;
    next.slot_state[1] = (uint16_t)DEN_SLOT_TRYING;
    next.attempts[0] = 0u;
    next.attempts[1] = (uint16_t)DEN_BOOT_ATTEMPTS_MAX;
    next.last_reason = 0u;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache),
             DEN_REFUSE_NONE);

    /* Read it back to confirm the setup. */
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&g_disk.io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(cache.loaded, 1u);
    CHECK_EQ(state.active_slot, 0u);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_FAILED);
    CHECK_EQ(state.slot_state[1], (uint16_t)DEN_SLOT_TRYING);
    CHECK_EQ(state.attempts[1], (uint16_t)DEN_BOOT_ATTEMPTS_MAX);

    /* Cut the mark_failed write for slot 1. consider(slot 0) sees FAILED and
     * sets avoided=NO_IMAGE; consider(slot 1) sees TRYING with attempts
     * exhausted, calls mark_failed, and the torn write returns IO. */
    arm_cut(0u);
    err = den_bootstate_choose(&g_disk.io, &state, &cache, &choice);

    /* The specific error (IO from the torn write) must survive, not collapse
     * to the terminal NO_IMAGE. */
    CHECK_EQ(err, DEN_REFUSE_IO);
    return 0;
}

static const struct den_test_case cases[] = {
    {"cut model", case_cut_model},
    {"promotion sweep, copy B written", case_promote_copy_b},
    {"promotion sweep, copy A written", case_promote_copy_a},
    {"attempt sweep, copy B written", case_attempt_copy_b},
    {"attempt sweep, copy A written", case_attempt_copy_a},
    {"asymmetric copy corruption", case_asymmetric_corruption},
    {"three strikes roll back", case_three_strikes},
    {"second-slot error outranks NO_IMAGE",
     case_second_slot_error_outranks_no_image},
};

int main(void)
{
    return den_test_run("boot powercut", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
