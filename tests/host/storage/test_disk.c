/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The whole chain, on a drive that does not exist: ATA's state machine under
 * the disk adapter, the adapter under the HFS+ reader, and a real volume from
 * macOS at the top. The bytes are compared against the pattern make-images.sh
 * wrote, so a pass means every sector was fetched from the right place.
 *
 * This is §14.9's "fake-HAL integration pass" for the storage lane: the unit
 * suites prove each module, and this proves they answer each other.
 */
#include "den_disk.h"
#include "den_fake_ata.h"
#include "den_hfs_filesystem.h"
#include "den_state_log.h"

#include "test_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR_BYTES 512u

static uint8_t *image_bytes;
static size_t image_size;
static struct den_fake_ata fake;
static struct den_ata ata;
static struct den_ata_ident ident;
static struct den_disk disk;
static uint32_t yields;
static uint8_t scratch[DEN_HFS_SCRATCH_SIZE];
static uint8_t buffer[300000];
static uint8_t big_buffer[1572864];

static uint8_t pattern(size_t index)
{
    return (uint8_t)((index * 7u + 13u) & 0xffu);
}

static int content_matches(const uint8_t *bytes, size_t length)
{
    size_t i;

    for (i = 0; i < length; ++i) {
        if (bytes[i] != pattern(i))
            return 0;
    }
    return 1;
}

static void count_yield(void *context)
{
    (void)context;
    ++yields;
}

static int load_image(const char *directory)
{
    struct test_image_file image;
    char path[512];

    if (snprintf(path, sizeof(path), "%s/good.hfs", directory) < 0)
        return -1;
    if (test_image_open(&image, path) != 0)
        return -1;
    image_size = (size_t)image.size;
    image_bytes = (uint8_t *)malloc(image_size);
    if (image_bytes == NULL) {
        test_image_close(&image);
        return -1;
    }
    if (test_image_read(&image, 0, image_bytes, image_size) != 0) {
        test_image_close(&image);
        return -1;
    }
    test_image_close(&image);
    return 0;
}

/* A drive of `image_size` 512-byte sectors serving the image byte for byte. */
static void drive_over_image(void)
{
    den_lba_t sectors = (den_lba_t)(image_size / SECTOR_BYTES);

    den_fake_ata_init(&fake);
    den_fake_ata_set_drive(&fake, "DenPod test disk", "0001", "0.1", sectors, 1u);
    fake.disk = image_bytes;
    fake.disk_bytes = image_size;

    ata.port = den_fake_ata_port(&fake);
    ata.clock = den_fake_ata_clock;
    ata.clock_context = &fake;
    ata.limit_ms = DEN_ATA_ANSWER_MS;

    CHECK_EQ(den_ata_identify(&ata, &ident), DEN_ATA_OK);
    yields = 0;
    CHECK_EQ(den_disk_init(&disk, &ata, &ident, 0, image_size, count_yield, NULL),
             0);
}

static void test_reads_a_byte_range(void)
{
    const size_t offset = 1024u + 7u;
    const size_t length = 100u;
    size_t i;

    drive_over_image();
    CHECK_EQ(den_disk_read(&disk, offset, buffer, length), 0);
    for (i = 0; i < length; ++i)
        CHECK_EQ(buffer[i], image_bytes[offset + i]);
    CHECK(yields > 0u);
}

static void test_reads_across_a_sector_edge(void)
{
    const size_t offset = SECTOR_BYTES - 12u;
    const size_t length = 40u;
    size_t i;

    drive_over_image();
    CHECK_EQ(den_disk_read(&disk, offset, buffer, length), 0);
    for (i = 0; i < length; ++i)
        CHECK_EQ(buffer[i], image_bytes[offset + i]);
}

static void test_reads_more_than_one_command(void)
{
    const size_t length = 300000u; /* 586 sectors, so three commands of 256 */
    size_t i;

    drive_over_image();
    CHECK_EQ(den_disk_read(&disk, 0, buffer, length), 0);
    for (i = 0; i < length; ++i) {
        if (buffer[i] != image_bytes[i]) {
            test_note("first mismatch at %zu", i);
            break;
        }
    }
    CHECK_EQ(i, length);
    /* At least one yield per command, and one per sector moved. */
    CHECK(yields >= 586u);
}

static void test_refuses_outside_the_window(void)
{
    drive_over_image();
    CHECK_EQ(den_disk_read(&disk, image_size, buffer, 1u), -1);
    CHECK_EQ(den_disk_read(&disk, 0u, buffer, image_size + 1u), -1);
    CHECK_EQ(den_disk_read(&disk, image_size - 1u, buffer, 2u), -1);
    CHECK_EQ(den_disk_read(&disk, 0u, NULL, 1u), -1);

    /* A partition window inside the disk: readable inside, refused outside. */
    CHECK_EQ(den_disk_init(&disk, &ata, &ident, 4096u, 1024u, NULL, NULL), 0);
    CHECK_EQ(den_disk_read(&disk, 0u, buffer, 1024u), 0);
    CHECK_EQ(den_disk_read(&disk, 1024u, buffer, 1u), -1);
    CHECK_EQ(den_disk_read(&disk, 0u, buffer, 1025u), -1);
}

static void test_the_deadline_is_a_refusal(void)
{
    uint32_t start;

    drive_over_image();
    start = fake.clock_ms;
    fake.stall_data = 1u;

    CHECK_EQ(den_disk_read(&disk, 0u, buffer, 4u * SECTOR_BYTES), -1);
    CHECK(fake.clock_ms >= start + DEN_ATA_ANSWER_MS);
}

static void test_the_reader_mounts_through_the_disk(void)
{
    struct den_hfs_filesystem filesystem;
    struct den_hfs_entry entry;
    size_t done = 0;
    const char *path = "/Music/Album 01/01 - Café del Mar.flac";

    drive_over_image();
    CHECK_EQ(den_hfs_filesystem_mount(&filesystem, den_disk_read, &disk, 0,
                                      image_size, scratch, sizeof(scratch)),
             DEN_HFS_OK);
    CHECK_EQ(den_hfs_filesystem_lookup(&filesystem, path, &entry), DEN_HFS_OK);
    CHECK_EQ(entry.data.size, 40000u);
    CHECK_EQ(den_hfs_filesystem_read(&filesystem, path, 0, big_buffer, 40000u,
                                     &done),
             DEN_HFS_OK);
    CHECK_EQ(done, 40000u);
    CHECK(content_matches(big_buffer, 40000u) == 1);
    test_note("mounted through ATA: %s, %llu bytes, %u yields", path,
              (unsigned long long)entry.data.size, yields);
}

static void test_the_fragmented_file_through_the_disk(void)
{
    struct den_hfs_filesystem filesystem;
    struct den_hfs_entry entry;
    size_t done = 0;

    drive_over_image();
    CHECK_EQ(den_hfs_filesystem_mount(&filesystem, den_disk_read, &disk, 0,
                                      image_size, scratch, sizeof(scratch)),
             DEN_HFS_OK);
    CHECK_EQ(den_hfs_filesystem_lookup(&filesystem, "/Fragment/big.bin", &entry),
             DEN_HFS_OK);
    CHECK_EQ(entry.data.size, 1572864u);
    CHECK_EQ(den_hfs_filesystem_read(&filesystem, "/Fragment/big.bin", 0,
                                     big_buffer, 1572864u, &done),
             DEN_HFS_OK);
    CHECK_EQ(done, 1572864u);
    CHECK(content_matches(big_buffer, 1572864u) == 1);
    test_note("fragmented file through ATA: %llu bytes, %u yields",
              (unsigned long long)entry.data.size, yields);
}

/*
 * §9.5's sink: the state log over the disk adapter over the same ATA state
 * machine. The medium is a 64 MB RAM drive, so a write can be read back through
 * the drive and not only through the writer's memory.
 */
static uint8_t *state_disk;
static struct den_disk_state state_window;

static void state_drive(void)
{
    state_disk = (uint8_t *)calloc(1u, DEN_STATE_PARTITION_BYTES);
    if (state_disk == NULL) {
        CHECK(state_disk != NULL);
        return;
    }

    den_fake_ata_init(&fake);
    den_fake_ata_set_drive(&fake, "DenPod state", "0002", "0.1",
                           (den_lba_t)(DEN_STATE_PARTITION_BYTES / 512u), 1u);
    fake.disk = state_disk;
    fake.disk_bytes = DEN_STATE_PARTITION_BYTES;

    ata.port = den_fake_ata_port(&fake);
    ata.clock = den_fake_ata_clock;
    ata.clock_context = &fake;
    ata.limit_ms = DEN_ATA_ANSWER_MS;

    CHECK_EQ(den_ata_identify(&ata, &ident), DEN_ATA_OK);
    CHECK_EQ(den_disk_open_state(&state_window, &ata, &ident, 0,
                                 DEN_STATE_PARTITION_BYTES, count_yield, NULL),
             0);
    yields = 0;
}

static void state_drive_free(void)
{
    free(state_disk);
    state_disk = NULL;
}

struct state_visit_count {
    uint32_t records;
    uint16_t last_type;
    uint32_t last_key;
    uint32_t last_length;
};

static den_state_status count_record(void *context, uint16_t type,
                                     uint32_t key, const void *payload,
                                     uint32_t length)
{
    struct state_visit_count *count = context;
    (void)payload;
    ++count->records;
    count->last_type = type;
    count->last_key = key;
    count->last_length = length;
    return DEN_STATE_OK;
}

static int test_the_state_media_writes_through_ata(void)
{
    union den_state_index_slot index[64];
    struct den_state_log log;
    struct den_state_media media;
    uint8_t payload[5] = { 'h', 'e', 'l', 'l', 'o' };

    state_drive();
    if (state_disk == NULL)
        return 0;

    media = state_window.media;
    CHECK(den_state_log_format(&log, &media) == DEN_STATE_OK);
    /* The write path gave the yield loop its turns, one poll at a time. */
    CHECK(yields > 0u);
    /* The bank header is on the drive, not only in the log's struct. */
    CHECK(state_disk[0] == 'D' && state_disk[1] == 'N' &&
          state_disk[2] == 'B' && state_disk[3] == '1');
    CHECK(state_disk[DEN_STATE_BANK_BYTES] == 'D');
    CHECK(den_state_log_open(&log, &media, index, 64) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 7u, 42u, payload, sizeof(payload)) ==
          DEN_STATE_OK);

    /* A frame was written through ATA; the drive counted the bytes. */
    CHECK(fake.writes > 0u);
    CHECK(state_disk[DEN_STATE_HEADER_BYTES] == 'D' &&
          state_disk[DEN_STATE_HEADER_BYTES + 1u] == 'N' &&
          state_disk[DEN_STATE_HEADER_BYTES + 2u] == 'S' &&
          state_disk[DEN_STATE_HEADER_BYTES + 3u] == '1');

    /* Reopen from the medium and replay: the record comes back. */
    struct den_state_log again;
    struct state_visit_count count;
    uint8_t log_scratch[16];
    memset(&count, 0, sizeof(count));
    memset(log_scratch, 0, sizeof(log_scratch));
    CHECK(den_state_log_open(&again, &media, index, 64) == DEN_STATE_OK);
    CHECK(den_state_log_read(&again, log_scratch, sizeof(log_scratch),
                             count_record, &count) == DEN_STATE_OK);
    CHECK_EQ(count.records, 1);
    CHECK_EQ(count.last_type, 7);
    CHECK_EQ(count.last_key, 42);
    CHECK_EQ(count.last_length, sizeof(payload));

    state_drive_free();
    return 0;
}

static int test_compaction_through_the_state_window(void)
{
    union den_state_index_slot index[64];
    struct den_state_log log;
    struct den_state_media media;
    uint8_t payload[4] = { 1u, 2u, 3u, 4u };
    uint8_t log_scratch[64];

    state_drive();
    if (state_disk == NULL)
        return 0;

    media = state_window.media;
    memset(log_scratch, 0, sizeof(log_scratch));
    CHECK(den_state_log_format(&log, &media) == DEN_STATE_OK);
    CHECK(den_state_log_open(&log, &media, index, 64) == DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 1u, payload, sizeof(payload)) ==
          DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 1u, 1u, payload, sizeof(payload)) ==
          DEN_STATE_OK);
    CHECK(den_state_log_append(&log, 2u, 9u, payload, sizeof(payload)) ==
          DEN_STATE_OK);
    CHECK(den_state_log_compact(&log, log_scratch, sizeof(log_scratch)) ==
          DEN_STATE_OK);

    struct den_state_log again;
    struct state_visit_count count;
    memset(&count, 0, sizeof(count));
    CHECK(den_state_log_open(&again, &media, index, 64) == DEN_STATE_OK);
    CHECK(den_state_log_read(&again, log_scratch, sizeof(log_scratch),
                             count_record, &count) == DEN_STATE_OK);
    CHECK_EQ(count.records, 2); /* key 1's last record and key 9's */

    state_drive_free();
    return 0;
}

static int test_a_failed_state_write_is_io(void)
{
    union den_state_index_slot index[64];
    struct den_state_log log;
    struct den_state_media media;
    uint8_t payload[4] = { 0u, 0u, 0u, 0u };
    uint32_t used;

    state_drive();
    if (state_disk == NULL)
        return 0;

    media = state_window.media;
    CHECK(den_state_log_format(&log, &media) == DEN_STATE_OK);
    CHECK(den_state_log_open(&log, &media, index, 64) == DEN_STATE_OK);
    used = log.used;

    fake.error_status = 1u;
    CHECK(den_state_log_append(&log, 1u, 1u, payload, sizeof(payload)) ==
          DEN_STATE_IO);
    CHECK_EQ(log.used, used);
    fake.error_status = 0u;

    /* The window refuses what is outside the state partition. */
    CHECK(state_window.media.write(&state_window.disk,
                                   DEN_STATE_PARTITION_BYTES, "x", 1u) == -1);
    CHECK(state_window.media.read(&state_window.disk,
                                  DEN_STATE_PARTITION_BYTES, payload, 1u) ==
          -1);
    CHECK(state_window.media.flush(&state_window.disk) == 0);

    state_drive_free();
    return 0;
}

static int test_a_state_window_must_fit_the_drive(void)
{
    struct den_disk_state window;
    state_drive();
    if (state_disk == NULL)
        return 0;

    CHECK(den_disk_open_state(&window, &ata, &ident, DEN_STATE_PARTITION_BYTES,
                              DEN_STATE_PARTITION_BYTES, NULL, NULL) == -1);
    CHECK(den_disk_open_state(NULL, &ata, &ident, 0, 512u, NULL, NULL) == -1);
    CHECK(den_disk_open_state(&window, NULL, &ident, 0, 512u, NULL, NULL) ==
          -1);
    state_drive_free();
    return 0;
}

static void test_state_window_must_not_share_music_sectors(void)
{
    static const den_offset_t refused[][4] = {
        { 512u, 512u, 512u, 512u },
        { 0u, 513u, 512u, 512u },
        { 1024u, 512u, 512u, 513u },
        { 0u, 511u, 511u, 512u }, /* byte-adjacent, same ATA sector */
        { 513u, 1u, 512u, 1u },
        { 0u, 512u, 0u, DEN_STATE_PARTITION_BYTES },
        { 0u, 512u, 512u, UINT64_MAX },
        { UINT64_MAX, 512u, 512u, 512u },
        { 0u, 512u, 512u, 0u },
        { 0u, 0u, 512u, 512u },
    };
    struct den_disk_state window;

    state_drive();
    if (state_disk == NULL)
        return;
    CHECK_EQ(den_disk_open_state_protected(&window, &ata, &ident, 0u, 512u,
                                           512u, 512u, NULL, NULL), 0);
    CHECK(window.media.write != NULL);
    if (window.media.write == NULL) {
        state_drive_free();
        return;
    }

    /* An aligned boundary is safe even for a one-byte read-modify-write.
     * A log that copied the old callbacks must lose write access on refusal. */
    struct den_state_media previous = window.media;
    state_disk[512] = 0x5au;
    CHECK_EQ(previous.write(previous.context, 511u, "x", 1u), 1);
    CHECK_EQ(state_disk[511], 'x');
    CHECK_EQ(state_disk[512], 0x5au);
    uint32_t accesses = fake.accesses;

    for (size_t i = 0u; i < sizeof(refused) / sizeof(refused[0]); ++i) {
        CHECK_EQ(den_disk_open_state_protected(
                     &window, &ata, &ident, refused[i][0], refused[i][1],
                     refused[i][2], refused[i][3], NULL, NULL), -1);
        CHECK(window.media.write == NULL);
        CHECK_EQ(previous.write(previous.context, 0u, "x", 1u), -1);
        CHECK_EQ(previous.flush(previous.context), -1);
    }
    CHECK_EQ(fake.accesses, accesses);
    CHECK_EQ(state_disk[512], 0x5au);
    state_drive_free();
}

int main(int argc, char **argv)
{
    /* The suite's Makefile passes the directory; the root aggregate runs every
       binary with no arguments, so the default is the same path relative to the
       repository root. */
    const char *directory = argc > 1 ? argv[1] : "build/host-images";

    if (load_image(directory) != 0) {
        fprintf(stderr, "cannot load %s/good.hfs; run make images\n", directory);
        return 1;
    }

    test_reads_a_byte_range();
    test_reads_across_a_sector_edge();
    test_reads_more_than_one_command();
    test_refuses_outside_the_window();
    test_the_deadline_is_a_refusal();
    test_the_reader_mounts_through_the_disk();
    test_the_fragmented_file_through_the_disk();
    test_the_state_media_writes_through_ata();
    test_compaction_through_the_state_window();
    test_a_failed_state_write_is_io();
    test_a_state_window_must_fit_the_drive();
    test_state_window_must_not_share_music_sectors();

    free(image_bytes);
    return test_finish("hfsplus/disk");
}
