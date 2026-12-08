/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * §14.8's crash cases on one composite disk: boot records, the 64 MB state
 * partition, and a real HFS+ music volume from macOS, all in one byte array.
 *
 * The other suites cut one medium at a time. This one puts the three media
 * §14.8 names beside each other and cuts power through each of them -- the
 * state log's append, its compaction, and the boot-state promotion -- while
 * the music volume is mounted and its catalog and files are read between
 * cuts. The point is not only that each log recovers (that is
 * test_powercut_state.c and test_powercut_matrix.c) but that nothing a crash
 * leaves behind ever reaches the volume next to it: after every scenario the
 * music region is compared byte for byte with what was loaded, and a write
 * aimed past the state partition is counted as an escape rather than clamped.
 *
 * run_fsck_crash.sh takes the per-case copies this writes (`<image>-after-
 * <case>.hfs`) and hands each to macOS's fsck_hfs: §14.9 asks for zero repairs
 * after each §14.8 case, and the volume's SHA-256 must still equal the source
 * image's before fsck is even allowed to look at it.
 *
 * The composite is laid out with the boot records where the format says they
 * are (sector DEN_RECORDS_SECTOR), the state partition immediately after them,
 * and the music volume last, so the offsets the record layer and the state log
 * compute are the ones they would compute on a device.
 */
#include "den_bootstate.h"
#include "den_hfs_filesystem.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_state_log.h"
#include "test_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR_BYTES DEN_SECTOR_BYTES
#define BOOT_WINDOW_SECTORS 8u
#define BOOT_BYTES ((DEN_RECORDS_SECTOR + BOOT_WINDOW_SECTORS) * SECTOR_BYTES)
#define STATE_BYTES DEN_STATE_PARTITION_BYTES
#define STATE_BASE BOOT_BYTES
#define MUSIC_BASE (STATE_BASE + STATE_BYTES)

#define INDEX_SLOTS 341u
#define PAYLOAD_MAX DEN_STATE_MAX_PAYLOAD
#define JOURNAL_MAX 512u
#define FILE_BUFFER 65536u

struct journal_write {
    uint64_t offset;
    uint32_t length;
    uint8_t old[PAYLOAD_MAX + 32u];
};

/*
 * The whole disk. A write may only land in the boot records or the state
 * partition; the music volume is read-only by construction, and `escaped`
 * counts any attempt to leave the state partition's end.
 *
 * Every write since the last checkpoint keeps the bytes it replaced, so a
 * sweep can return to the checkpoint by undoing its journal -- a 64 MB memcpy
 * per cut would make the sweep a timeout instead of a proof.
 */
struct composite {
    uint8_t *bytes;
    uint64_t size;
    uint64_t music_size;
    uint8_t *music_original;
    int64_t budget; /* -1 unlimited, else bytes of the next write allowed */
    int64_t written;
    struct journal_write journal[JOURNAL_MAX];
    uint32_t journal_count;
    uint32_t escaped;
};

static struct composite composite;
static struct boot_io {
    den_sector_io io;
    struct composite *composite;
} boot;

static union den_state_index_slot live_index[INDEX_SLOTS];
static uint8_t hfs_scratch[DEN_HFS_SCRATCH_SIZE];
static uint8_t file_buffer[FILE_BUFFER];

/* -------------------------------------------------------- the disk medium */

static void composite_checkpoint(void)
{
    composite.journal_count = 0u;
    composite.budget = -1;
    composite.written = 0;
}

static void composite_restore(void)
{
    uint32_t i;

    for (i = composite.journal_count; i > 0u; --i) {
        const struct journal_write *entry = &composite.journal[i - 1u];
        memcpy(composite.bytes + entry->offset, entry->old, entry->length);
    }
    composite_checkpoint();
}

static int32_t composite_write(struct composite *c, uint64_t offset,
                               const void *data, uint32_t length)
{
    uint32_t take = length;
    struct journal_write *entry;

    if (offset > c->size)
        return -1;
    if ((uint64_t)length > c->size - offset)
        return -1;
    if (offset >= MUSIC_BASE) {
        /* Nothing in the boot chain owns a byte of the music volume. */
        ++c->escaped;
        return -1;
    }
    if (c->budget >= 0) {
        if ((uint64_t)c->budget < (uint64_t)take)
            take = (uint32_t)c->budget;
        c->budget -= (int64_t)take;
    }
    if (take > 0u) {
        if (c->journal_count >= JOURNAL_MAX)
            return -1;
        entry = &c->journal[c->journal_count++];
        entry->offset = offset;
        entry->length = take;
        memcpy(entry->old, c->bytes + offset, take);
        memcpy(c->bytes + offset, data, take);
        c->written += (int64_t)take;
    }
    return (int32_t)take;
}

/* The state log's media over the state partition. */
static int32_t state_read(void *context, uint64_t offset, void *buffer,
                          uint32_t length)
{
    struct composite *c = (struct composite *)context;

    if (offset > (uint64_t)STATE_BYTES)
        return -1;
    if ((uint64_t)length > (uint64_t)STATE_BYTES - offset)
        return -1;
    memcpy(buffer, c->bytes + STATE_BASE + offset, length);
    return 0;
}

static int32_t state_write(void *context, uint64_t offset, const void *data,
                           uint32_t length)
{
    struct composite *c = (struct composite *)context;

    if (offset > (uint64_t)STATE_BYTES)
        return -1;
    if ((uint64_t)length > (uint64_t)STATE_BYTES - offset)
        return -1;
    return composite_write(c, (uint64_t)STATE_BASE + offset, data, length);
}

static int32_t state_flush(void *context)
{
    (void)context;
    return 0;
}

static struct den_state_media state_media(void)
{
    struct den_state_media media;

    media.context = &composite;
    media.read = state_read;
    media.write = state_write;
    media.flush = state_flush;
    return media;
}

/* The boot records' sector seam over the same disk. */
static int boot_window(uint64_t sector, uint32_t count, uint64_t *offset)
{
    uint64_t start;

    if (sector < (uint64_t)DEN_RECORDS_SECTOR)
        return 0;
    start = sector - (uint64_t)DEN_RECORDS_SECTOR;
    if (start + (uint64_t)count > (uint64_t)BOOT_WINDOW_SECTORS)
        return 0;
    *offset = (uint64_t)DEN_RECORDS_SECTOR * SECTOR_BYTES
              + start * (uint64_t)SECTOR_BYTES;
    return 1;
}

static den_refusal boot_read(den_sector_io *self, uint64_t sector,
                             uint32_t count, uint8_t *into)
{
    struct boot_io *b = (struct boot_io *)self;
    uint64_t offset;

    if (into == 0 || count == 0u)
        return DEN_REFUSE_ARGUMENT;
    if (boot_window(sector, count, &offset) == 0)
        return DEN_REFUSE_IO;
    memcpy(into, b->composite->bytes + offset,
           (size_t)count * (size_t)SECTOR_BYTES);
    return DEN_REFUSE_NONE;
}

static den_refusal boot_write(den_sector_io *self, uint64_t sector,
                              uint32_t count, const uint8_t *from)
{
    struct boot_io *b = (struct boot_io *)self;
    uint64_t offset;
    uint32_t total;
    int32_t written;

    if (from == 0 || count == 0u)
        return DEN_REFUSE_ARGUMENT;
    if (boot_window(sector, count, &offset) == 0)
        return DEN_REFUSE_IO;
    total = count * SECTOR_BYTES;
    written = composite_write(b->composite, offset, from, total);
    if (written < 0 || (uint32_t)written != total)
        return DEN_REFUSE_IO; /* a short write is the power cut */
    return DEN_REFUSE_NONE;
}

/* The music volume's read seam: read-only, and outside every write path.
 * den_hfs_volume_read already adds the volume's base to the offset, so this
 * seam takes the composite offset as given and only enforces that it is
 * inside the music region. */
static int music_read(void *context, uint64_t offset, void *buffer,
                      size_t length)
{
    struct composite *c = (struct composite *)context;

    if (offset < MUSIC_BASE)
        return -1;
    if (offset - MUSIC_BASE > c->music_size)
        return -1;
    if ((uint64_t)length > c->music_size - (offset - MUSIC_BASE))
        return -1;
    memcpy(buffer, c->bytes + offset, length);
    return 0;
}

/* ------------------------------------------------------------ the checks */

/* The pattern make-images.sh writes: byte i is (i * 7 + 13) & 0xff. */
static int music_check(const struct composite *c, const char *path,
                       const char *label)
{
    struct den_hfs_filesystem filesystem;
    struct den_hfs_file file;
    uint64_t offset;
    size_t done;

    (void)label;
    CHECK(den_hfs_filesystem_mount(&filesystem, music_read,
                                   (void *)c, MUSIC_BASE, c->music_size,
                                   hfs_scratch, sizeof(hfs_scratch)) ==
          DEN_HFS_OK);
    CHECK(den_hfs_filesystem_open_file(&filesystem, path, &file) == DEN_HFS_OK);
    CHECK(file.size <= (uint64_t)FILE_BUFFER);
    for (offset = 0u; offset < file.size; offset += (uint64_t)FILE_BUFFER) {
        uint64_t left = file.size - offset;
        size_t want = left < (uint64_t)FILE_BUFFER ? (size_t)left
                                                  : (size_t)FILE_BUFFER;
        size_t i;

        CHECK(den_hfs_file_read(&file, offset, file_buffer, want, &done) ==
              DEN_HFS_OK);
        CHECK(done == want);
        for (i = 0u; i < want; ++i)
            CHECK(file_buffer[i] ==
                  (uint8_t)(((offset + i) * 7u + 13u) & 0xffu));
    }
    return 0;
}

static uint8_t make_value_byte(uint32_t tag, uint32_t key, uint32_t round,
                               uint32_t i)
{
    return (uint8_t)((uint8_t)(tag << 4)
                     | (uint8_t)((key * 5u + round * 3u + i) & 0x0fu));
}

static void make_value(uint8_t *out, uint32_t length, uint32_t tag,
                       uint32_t key, uint32_t round)
{
    uint32_t i;

    for (i = 0u; i < length; ++i)
        out[i] = make_value_byte(tag, key, round, i);
}

/* Last record per key of whatever valid prefix a reopen found. */
#define SEEN_KEYS 16u
struct seen {
    uint8_t present[SEEN_KEYS];
    uint32_t length[SEEN_KEYS];
    uint8_t payload[SEEN_KEYS][PAYLOAD_MAX];
    uint32_t records;
};

static den_state_status seen_visit(void *context, uint16_t type, uint32_t key,
                                   const void *payload, uint32_t length)
{
    struct seen *seen = (struct seen *)context;

    (void)type;
    ++seen->records;
    if (key >= SEEN_KEYS || length > PAYLOAD_MAX)
        return DEN_STATE_PARAM;
    seen->present[key] = 1u;
    seen->length[key] = length;
    memcpy(seen->payload[key], payload, length);
    return DEN_STATE_OK;
}

static int seen_read(struct den_state_log *log, struct seen *seen,
                     uint8_t *scratch)
{
    memset(seen, 0, sizeof(*seen));
    CHECK(den_state_log_read(log, scratch, PAYLOAD_MAX, seen_visit, seen) ==
          DEN_STATE_OK);
    return 0;
}

static int seen_exact(const struct seen *seen, uint32_t key,
                      const uint8_t *value, uint32_t length)
{
    CHECK(seen->present[key] != 0u);
    CHECK(seen->length[key] == length);
    CHECK(memcmp(seen->payload[key], value, length) == 0);
    return 0;
}

static int seen_either(const struct seen *seen, uint32_t key,
                       const uint8_t *a, const uint8_t *b, uint32_t length)
{
    CHECK(seen->present[key] != 0u);
    CHECK(seen->length[key] == length);
    CHECK(memcmp(seen->payload[key], a, length) == 0 ||
          memcmp(seen->payload[key], b, length) == 0);
    return 0;
}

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

/* --------------------------------------------------------- the crash cases */

#define CRASH_PAYLOAD 600u
#define CRASH_KEYS 8u

/* §14.8 case 1, append: every byte of a multi-sector record, cut. */
static int crash_append(const char *music_path)
{
    struct den_state_media media = state_media();
    struct den_state_log log;
    uint8_t scratch[PAYLOAD_MAX];
    uint8_t baseline[4][PAYLOAD_MAX];
    uint8_t old_value[PAYLOAD_MAX];
    uint8_t new_value[PAYLOAD_MAX];
    struct seen seen;
    uint32_t key;
    uint32_t cut;
    uint32_t total;

    memset(composite.bytes + STATE_BASE, 0, STATE_BYTES);
    composite_checkpoint();
    CHECK(den_state_log_format(&log, &media) == DEN_STATE_OK);
    CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
          DEN_STATE_OK);
    for (key = 1u; key <= 3u; ++key) {
        make_value(baseline[key], CRASH_PAYLOAD, 1u, key, 0u);
        CHECK(den_state_log_append(&log, 1u, key, baseline[key],
                                   CRASH_PAYLOAD) == DEN_STATE_OK);
    }
    make_value(old_value, CRASH_PAYLOAD, 1u, 4u, 0u);
    CHECK(den_state_log_append(&log, 1u, 4u, old_value, CRASH_PAYLOAD) ==
          DEN_STATE_OK);
    composite_checkpoint();

    /* Size the sweep from a clean run. */
    make_value(new_value, CRASH_PAYLOAD, 2u, 4u, 0u);
    CHECK(den_state_log_append(&log, 1u, 4u, new_value, CRASH_PAYLOAD) ==
          DEN_STATE_OK);
    total = (uint32_t)composite.written;
    CHECK(total > SECTOR_BYTES);
    composite_restore();
    CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
          DEN_STATE_OK);

    for (cut = 0u; cut <= total; ++cut) {
        composite.budget = (int64_t)cut;
        (void)den_state_log_append(&log, 1u, 4u, new_value, CRASH_PAYLOAD);
        composite.budget = -1;

        CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
              DEN_STATE_OK);
        CHECK(seen_read(&log, &seen, scratch) == 0);
        for (key = 1u; key <= 3u; ++key)
            CHECK(seen_exact(&seen, key, baseline[key], CRASH_PAYLOAD) == 0);
        CHECK(seen_either(&seen, 4u, old_value, new_value, CRASH_PAYLOAD) == 0);

        if (cut % SECTOR_BYTES == 0u || cut == total)
            CHECK(music_check(&composite, music_path, "append") == 0);
        composite_restore();
        CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
              DEN_STATE_OK);
    }
    return 0;
}

/* §14.8 case 1, compaction: every byte of the rewrite, cut. */
static int crash_compaction(const char *music_path)
{
    struct den_state_media media = state_media();
    struct den_state_log log;
    uint8_t scratch[PAYLOAD_MAX];
    uint8_t latest[CRASH_KEYS + 1u][PAYLOAD_MAX];
    struct seen seen;
    uint32_t key;
    uint32_t cut;
    uint32_t total;

    memset(composite.bytes + STATE_BASE, 0, STATE_BYTES);
    composite_checkpoint();
    CHECK(den_state_log_format(&log, &media) == DEN_STATE_OK);
    CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
          DEN_STATE_OK);
    for (key = 1u; key <= CRASH_KEYS; ++key) {
        make_value(latest[key], 64u, 1u, key, 0u);
        CHECK(den_state_log_append(&log, 1u, key, latest[key], 64u) ==
              DEN_STATE_OK);
    }
    for (key = 1u; key <= CRASH_KEYS; ++key) {
        make_value(latest[key], 64u, 2u, key, 0u);
        CHECK(den_state_log_append(&log, 1u, key, latest[key], 64u) ==
              DEN_STATE_OK);
    }
    composite_checkpoint();

    CHECK(den_state_log_compact(&log, scratch, sizeof(scratch)) ==
          DEN_STATE_OK);
    total = (uint32_t)composite.written;
    CHECK(total > 0u);
    composite_restore();
    CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
          DEN_STATE_OK);

    for (cut = 0u; cut <= total; ++cut) {
        composite.budget = (int64_t)cut;
        (void)den_state_log_compact(&log, scratch, sizeof(scratch));
        composite.budget = -1;

        CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
              DEN_STATE_OK);
        CHECK(seen_read(&log, &seen, scratch) == 0);
        for (key = 1u; key <= CRASH_KEYS; ++key)
            CHECK(seen_exact(&seen, key, latest[key], 64u) == 0);
        if (cut % SECTOR_BYTES == 0u || cut == total)
            CHECK(music_check(&composite, music_path, "compaction") == 0);
        composite_restore();
        CHECK(den_state_log_open(&log, &media, live_index, INDEX_SLOTS) ==
              DEN_STATE_OK);
    }
    return 0;
}

/* §14.8 case 2: the promotion, every byte of the sector, cut. */
static int crash_promotion(const char *music_path)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;
    den_boot_choice choice;
    den_refusal err;
    uint32_t cut;

    memset(composite.bytes, 0, BOOT_BYTES);
    composite_checkpoint();
    memset(&state, 0, sizeof(state));
    memset(&cache, 0, sizeof(cache));
    CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
    CHECK(cache.loaded == 0u);

    memset(&next, 0, sizeof(next));
    next.active_slot = 1u;
    next.slot_state[0] = (uint16_t)DEN_SLOT_GOOD;
    next.slot_state[1] = (uint16_t)DEN_SLOT_TRYING;
    CHECK(den_state_write(&boot.io, &next, &state, &cache) == DEN_REFUSE_NONE);
    CHECK(den_state_write(&boot.io, &next, &state, &cache) == DEN_REFUSE_NONE);
    composite_checkpoint();

    for (cut = 0u; cut <= (uint32_t)SECTOR_BYTES; ++cut) {
        CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
        CHECK(cache.loaded == 1u);
        composite.budget = (int64_t)cut;
        err = den_bootstate_promote(&boot.io, &state, &cache, 1u);
        composite.budget = -1;
        (void)err; /* the cut is the expected answer */

        CHECK(den_state_read(&boot.io, &state, &cache) == DEN_REFUSE_NONE);
        CHECK(cache.loaded == 1u);
        CHECK(state_is_coherent(&state) == 1);
        CHECK(state.slot_state[0] == (uint16_t)DEN_SLOT_GOOD);
        err = den_bootstate_choose(&boot.io, &state, &cache, &choice);
        CHECK(err != DEN_REFUSE_NO_IMAGE);

        if (cut % SECTOR_BYTES == 0u)
            CHECK(music_check(&composite, music_path, "promotion") == 0);
        composite_restore();
    }
    return 0;
}

/* --------------------------------------------------- loading and reporting */

static int composite_build(const char *images, const char *name)
{
    struct test_image_file image;
    char path[1024];
    uint64_t music_size;

    if (snprintf(path, sizeof(path), "%s/%s", images, name) < 0)
        return 1;
    if (test_image_open(&image, path) != 0)
        return 1;
    music_size = image.size;
    composite.music_size = music_size;
    composite.size = MUSIC_BASE + music_size;
    composite.bytes = (uint8_t *)calloc(1u, (size_t)composite.size);
    composite.music_original = (uint8_t *)calloc(1u, (size_t)music_size);
    if (composite.bytes == NULL || composite.music_original == NULL) {
        test_image_close(&image);
        return 1;
    }
    if (test_image_read(&image, 0u, composite.bytes + MUSIC_BASE,
                        (size_t)music_size) != 0) {
        test_image_close(&image);
        return 1;
    }
    memcpy(composite.music_original, composite.bytes + MUSIC_BASE,
           (size_t)music_size);
    test_image_close(&image);
    composite.escaped = 0u;
    composite_checkpoint();
    return 0;
}

static void composite_destroy(void)
{
    free(composite.bytes);
    free(composite.music_original);
    composite.bytes = NULL;
    composite.music_original = NULL;
}

static int music_export(const char *work, const char *label,
                        const char *case_name)
{
    char path[1024];
    FILE *file;
    size_t image_bytes = (size_t)composite.music_size;

    if (snprintf(path, sizeof(path), "%s/%s-after-%s.hfs", work, label,
                 case_name) < 0)
        return 1;
    file = fopen(path, "wb");
    if (file == NULL) {
        perror(path);
        return 1;
    }
    if (fwrite(composite.bytes + MUSIC_BASE, 1u, image_bytes, file) !=
        image_bytes) {
        fclose(file);
        fprintf(stderr, "crash/fsck: short write to %s\n", path);
        return 1;
    }
    if (fclose(file) != 0)
        return 1;
    return 0;
}

static int run_image(const char *images, const char *work, const char *name,
                     const char *label, const char *music_path)
{
    CHECK(composite_build(images, name) == 0);
    if (composite.bytes == NULL)
        return 1;
    boot.io.read = boot_read;
    boot.io.write = boot_write;
    boot.io.sector_bytes = SECTOR_BYTES;
    boot.composite = &composite;

    CHECK(music_check(&composite, music_path, "pristine") == 0);

    CHECK(crash_append(music_path) == 0);
    CHECK(music_export(work, label, "append") == 0);
    CHECK(crash_compaction(music_path) == 0);
    CHECK(music_export(work, label, "compaction") == 0);
    CHECK(crash_promotion(music_path) == 0);
    CHECK(music_export(work, label, "promotion") == 0);

    /* Zero leakage: nothing wrote past the state partition, and the music
     * region is byte for byte what was loaded. */
    CHECK(composite.escaped == 0u);
    CHECK(memcmp(composite.bytes + MUSIC_BASE, composite.music_original,
                 (size_t)composite.music_size) == 0);

    composite_destroy();
    return 0;
}

int main(int argc, char **argv)
{
    const char *images = argc > 1 ? argv[1] : "build/host-images";
    const char *work = argc > 2 ? argv[2] : "build/host/storage/fsck-work";

    CHECK_EQ(run_image(images, work, "good.hfs", "good",
                       "/Music/Album 01/01 - Café del Mar.flac"), 0);
    CHECK_EQ(run_image(images, work, "good-journaled.hfs", "good-journaled",
                       "/Music/journaled.flac"), 0);
    return test_finish("crash/fsck");
}
