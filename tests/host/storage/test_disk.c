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

#include "test_support.h"

#include <stdio.h>
#include <stdlib.h>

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

    free(image_bytes);
    return test_finish("hfsplus/disk");
}
