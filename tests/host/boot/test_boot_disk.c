/* Host suite: the boot disk's sector seam, over the real ATA protocol.
 *
 * `den_boot_disk` is the only place the boot chain names a disk, and the thing
 * worth asserting is the seam: whole sectors in, whole sectors out, and a
 * refusal that says which failure it was. The port below is a model of the
 * 16-bit PIO controller the image talks to — identify, read and write, the
 * task-file latch and the status bits — so `den_ata.c` runs its real state
 * machine, not a stub of it.
 *
 * What this cannot say is that a 6G drive answers the same way (§14.5): the
 * device port, the power sequence and the controller's endianness bit are the
 * image's and are tested by putting it on a device.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "den_boot_disk.h"
#include "den_test.h"

#define FAKE_SECTOR_BYTES 512u
#define FAKE_IDENTIFY_BYTES 512u
#define FAKE_DISK_SECTORS 600u

typedef struct fake_ata
{
    uint8_t *disk;
    uint32_t sectors;
    uint8_t identify[FAKE_IDENTIFY_BYTES];

    uint8_t latch[16];
    uint32_t latches;
    uint8_t reg[16];

    uint64_t lba;
    uint32_t offset;
    uint32_t remaining;
    uint8_t phase;      /* 0 idle, 1 identify, 2 read, 3 write */
    uint8_t no_drive;
    uint8_t atapi;
    uint8_t lba48;
    uint32_t flushes;
    uint8_t flush_command;  /* the last opcode the flushes counted */
    uint8_t flush_error;    /* the next flush answers with ERR */
    uint8_t flush_stall;    /* the next flush never drops BSY */
    uint8_t flush_failed;   /* the flush in flight is refusing */
    uint8_t flush_stalled;  /* the flush in flight is stuck */
} fake_ata;

static void put16(uint8_t *bytes, unsigned int word_index, uint16_t value)
{
    bytes[word_index * 2u] = (uint8_t)(value & 0xffu);
    bytes[(word_index * 2u) + 1u] = (uint8_t)(value >> 8);
}

/* ATA strings are stored with each word's two bytes swapped. */
static void put_string(uint8_t *bytes, unsigned int first_word,
                       const char *text)
{
    unsigned int i;

    for (i = 0u; text[i] != '\0'; i += 2u)
    {
        uint8_t low = (uint8_t)text[i];
        uint8_t high = (text[i + 1u] != '\0') ? (uint8_t)text[i + 1u] : (uint8_t)0u;

        bytes[((first_word * 2u) + i)] = high;
        bytes[((first_word * 2u) + i) + 1u] = low;
    }
}

static void fake_identify_build(fake_ata *fake, uint8_t lba48,
                                uint16_t sector_bytes)
{
    memset(fake->identify, 0, sizeof fake->identify);
    fake->identify[0] = 0x00u;                  /* not removable */
    put16(fake->identify, 60u, (uint16_t)(FAKE_DISK_SECTORS & 0xffffu));
    put16(fake->identify, 61u, 0u);
    if (lba48 != 0u)
    {
        put16(fake->identify, 83u, (uint16_t)(1u << 10));
        put16(fake->identify, 86u, (uint16_t)(1u << 10));
        put16(fake->identify, 100u, (uint16_t)(FAKE_DISK_SECTORS & 0xffffu));
        put16(fake->identify, 101u, 0u);
    }
    if (sector_bytes != (uint16_t)FAKE_SECTOR_BYTES)
    {
        /* ATA-8: word 106 bits 14 and 12 mark a non-512-byte logical sector,
         * and words 117/118 give its size in 16-bit words, 117 low — the
         * donor's `ata_init` arithmetic (storage_ata-6g.c). */
        put16(fake->identify, 106u, 0x5000u);
        put16(fake->identify, 117u, (uint16_t)(sector_bytes / 2u));
        put16(fake->identify, 118u, 0u);
    }
    put_string(fake->identify, 27u, "DenPod fake disk");
    put_string(fake->identify, 10u, "FAKE0001");
    put_string(fake->identify, 23u, "0001");
}

static uint8_t fake_in8(void *context, enum den_ata_reg reg)
{
    fake_ata *fake = (fake_ata *)context;
    uint8_t value;

    if (fake->no_drive != 0u)
    {
        return 0u;
    }

    switch (reg)
    {
        case DEN_ATA_REG_DATA:
            if (fake->phase == 1u)
            {
                value = fake->identify[fake->offset];
            }
            else if (fake->phase == 2u)
            {
                value = fake->disk[(fake->lba * FAKE_SECTOR_BYTES) + fake->offset];
            }
            else
            {
                return 0xffu;
            }
            fake->offset++;
            if (fake->remaining > 0u)
            {
                fake->remaining--;
            }
            if (fake->remaining == 0u)
            {
                fake->phase = 0u;
            }
            return value;

        case DEN_ATA_REG_STATUS:
        case DEN_ATA_REG_ALT_STATUS:
            /* A flush in flight can refuse or never finish; both are states a
             * real drive reports after the command byte, not before it. */
            if (fake->flush_stalled != 0u)
            {
                return 0x80u;               /* BSY, forever */
            }
            if (fake->flush_failed != 0u)
            {
                return 0x41u;               /* DRDY | ERR */
            }
            if (fake->phase == 0u)
            {
                return 0x40u;               /* DRDY */
            }
            return 0x48u;                   /* DRDY | DRQ */

        case DEN_ATA_REG_LBA1:
            return (fake->atapi != 0u) ? 0x14u : 0u;
        case DEN_ATA_REG_LBA2:
            return (fake->atapi != 0u) ? 0xebu : 0u;

        case DEN_ATA_REG_ERROR:
            return 0u;

        default:
            return fake->reg[reg];
    }
}

/* The two command families this suite issues: READ SECTORS and WRITE SECTORS,
 * 28-bit or 48-bit, plus IDENTIFY. The latch is the task file as the protocol
 * wrote it, so the values read back are the caller's own. */
static void fake_command(fake_ata *fake, uint8_t command)
{
    uint32_t count = 0u;
    uint64_t lba = 0u;

    fake->offset = 0u;

    if (command == 0xecu)
    {
        fake->phase = 1u;
        fake->remaining = FAKE_IDENTIFY_BYTES;
        fake->latches = 0u;
        return;
    }

    if ((command == 0x20u) || (command == 0x24u) || (command == 0x30u)
        || (command == 0x34u))
    {
        if (fake->latches >= 10u)           /* LBA48: high halves, then low */
        {
            uint32_t base = fake->latches - 9u;

            count = (uint32_t)fake->latch[base + 5u]
                    | ((uint32_t)fake->latch[base] << 8);
            lba = (uint64_t)fake->latch[base + 6u]
                  | ((uint64_t)fake->latch[base + 7u] << 8)
                  | ((uint64_t)fake->latch[base + 8u] << 16)
                  | ((uint64_t)fake->latch[base + 1u] << 24)
                  | ((uint64_t)fake->latch[base + 2u] << 32)
                  | ((uint64_t)fake->latch[base + 3u] << 40);
        }
        else if (fake->latches >= 6u)       /* LBA28: one task-file write */
        {
            uint32_t base = fake->latches - 5u;

            count = (uint32_t)fake->latch[base];
            lba = (uint64_t)fake->latch[base + 1u]
                  | ((uint64_t)fake->latch[base + 2u] << 8)
                  | ((uint64_t)fake->latch[base + 3u] << 16)
                  | ((uint64_t)(fake->latch[base + 4u] & 0x0fu) << 24);
        }
        if (count == 0u)
        {
            count = 256u;                   /* the task file encodes 256 as 0 */
        }
        fake->lba = lba;
        fake->remaining = count * FAKE_SECTOR_BYTES;
        fake->phase = (command == 0x30u || command == 0x34u) ? 3u : 2u;
        fake->latches = 0u;
        return;
    }

    if ((command == 0xe7u) || (command == 0xeau))
    {
        fake->phase = 0u;
        fake->remaining = 0u;
        fake->flushes++;
        fake->flush_command = command;
        fake->flush_failed = fake->flush_error;
        fake->flush_stalled = fake->flush_stall;
    }
    fake->latches = 0u;
}

static void fake_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    fake_ata *fake = (fake_ata *)context;

    switch (reg)
    {
        case DEN_ATA_REG_DATA:
            if (fake->phase == 3u)
            {
                fake->disk[(fake->lba * FAKE_SECTOR_BYTES) + fake->offset] = value;
                fake->offset++;
                if (fake->remaining > 0u)
                {
                    fake->remaining--;
                }
                if (fake->remaining == 0u)
                {
                    fake->phase = 0u;
                }
            }
            return;

        case DEN_ATA_REG_STATUS:
            fake_command(fake, value);
            return;

        case DEN_ATA_REG_COUNT:
        case DEN_ATA_REG_LBA0:
        case DEN_ATA_REG_LBA1:
        case DEN_ATA_REG_LBA2:
        case DEN_ATA_REG_LBA3:
            fake->reg[reg] = value;
            if (fake->latches < 16u)
            {
                fake->latch[fake->latches] = value;
                fake->latches++;
            }
            return;

        case DEN_ATA_REG_ERROR:
        case DEN_ATA_REG_ALT_STATUS:
        default:
            fake->reg[reg] = value;
            return;
    }
}

static struct den_ata_port fake_port(fake_ata *fake)
{
    struct den_ata_port port;

    port.context = fake;
    port.in8 = fake_in8;
    port.out8 = fake_out8;
    port.settle = NULL;
    return port;
}

static uint32_t fake_ms;

static uint32_t fake_clock(void *context)
{
    /* A clock that moves, so §10.9's limit is a real bound in the suite too: a
     * port that never reaches the state the protocol wants becomes a refusal
     * after DEN_ATA_ANSWER_MS, not a test that hangs. */
    (void)context;
    fake_ms++;
    return fake_ms;
}

static void fake_reset(fake_ata *fake, uint8_t *disk, uint8_t lba48,
                       uint16_t sector_bytes)
{
    memset(fake, 0, sizeof *fake);
    fake->disk = disk;
    fake->sectors = FAKE_DISK_SECTORS;
    fake->lba48 = lba48;
    fake_ms = 0u;
    fake_identify_build(fake, lba48, sector_bytes);
}

/* A pattern that differs by sector and by position, so a skipped sector or a
 * half-written one is visible rather than equal to zero. */
static void fill_pattern(uint8_t *disk)
{
    uint32_t i;

    for (i = 0u; i < FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES; i++)
    {
        disk[i] = (uint8_t)((i * 37u) + (i >> 9));
    }
}

static int case_bind(void)
{
    static fake_ata fake;
    static uint8_t disk[FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES];
    den_boot_disk boot_disk;

    fill_pattern(disk);
    fake_reset(&fake, disk, 0u, 512u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.ready, 1u);
    CHECK_EQ(boot_disk.io.sector_bytes, 512u);
    CHECK_EQ(boot_disk.ident.sector_bytes, 512u);
    CHECK_EQ(boot_disk.ident.lba48, 0u);
    CHECK_EQ(boot_disk.ident.sectors, FAKE_DISK_SECTORS);
    CHECK_STR(boot_disk.ident.model, "DenPod fake disk");
    CHECK_STR(boot_disk.ident.serial, "FAKE0001");
    return 0;
}

static int case_read(void)
{
    static fake_ata fake;
    static uint8_t disk[FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES];
    uint8_t sector[FAKE_SECTOR_BYTES];
    den_boot_disk boot_disk;

    fill_pattern(disk);
    fake_reset(&fake, disk, 0u, 512u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.io.read(&boot_disk.io, 5u, 1u, sector), DEN_REFUSE_NONE);
    CHECK(memcmp(sector, &disk[5u * FAKE_SECTOR_BYTES],
                 FAKE_SECTOR_BYTES) == 0);
    /* A read has nothing to make durable. */
    CHECK_EQ(fake.flushes, 0u);
    return 0;
}

static int case_write(void)
{
    static fake_ata fake;
    static uint8_t disk[FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES];
    uint8_t source[FAKE_SECTOR_BYTES];
    uint8_t read_back[FAKE_SECTOR_BYTES];
    den_boot_disk boot_disk;
    uint32_t i;

    fill_pattern(disk);
    fake_reset(&fake, disk, 0u, 512u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);

    for (i = 0u; i < FAKE_SECTOR_BYTES; i++)
    {
        source[i] = (uint8_t)(0xa5u ^ (uint8_t)i);
    }
    CHECK_EQ(boot_disk.io.write(&boot_disk.io, 9u, 1u, source),
             DEN_REFUSE_NONE);
    CHECK(memcmp(&disk[9u * FAKE_SECTOR_BYTES], source, FAKE_SECTOR_BYTES) == 0);
    /* A write is not durable until the drive's cache is flushed: one write,
     * one FLUSH CACHE, and the 28-bit opcode on a 28-bit transfer. */
    CHECK_EQ(fake.flushes, 1u);
    CHECK_EQ(fake.flush_command, 0xe7u);

    CHECK_EQ(boot_disk.io.read(&boot_disk.io, 9u, 1u, read_back),
             DEN_REFUSE_NONE);
    CHECK(memcmp(read_back, source, FAKE_SECTOR_BYTES) == 0);
    CHECK_EQ(fake.flushes, 1u);
    return 0;
}

/* D1: the write seam ends in a cache flush, and every way that flush can fail
 * is the write's refusal rather than a quiet "it is probably on the platter". */
static int case_write_flush(void)
{
    static fake_ata fake;
    static uint8_t disk[FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES];
    uint8_t source[FAKE_SECTOR_BYTES];
    den_boot_disk boot_disk;
    uint32_t i;

    for (i = 0u; i < FAKE_SECTOR_BYTES; i++)
    {
        source[i] = (uint8_t)(0x5au ^ (uint8_t)i);
    }
    fill_pattern(disk);

    /* An LBA48 drive below the 28-bit line writes with 0x30, but its flush is
     * FLUSH CACHE EXT (0xEA): the opcode follows the drive, not the sector. */
    fake_reset(&fake, disk, 1u, 512u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.io.write(&boot_disk.io, 7u, 1u, source),
             DEN_REFUSE_NONE);
    CHECK_EQ(fake.flushes, 1u);
    CHECK_EQ(fake.flush_command, 0xeau);

    /* The drive reports ERR for the flush: the bytes were written, but the
     * write is refused because the cache was not committed. */
    fake_reset(&fake, disk, 0u, 512u);
    fake.flush_error = 1u;
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.io.write(&boot_disk.io, 11u, 1u, source),
             DEN_REFUSE_IO);
    CHECK_EQ(fake.flushes, 1u);
    CHECK(memcmp(&disk[11u * FAKE_SECTOR_BYTES], source, FAKE_SECTOR_BYTES) == 0);

    /* The drive never finishes the flush: §10.9's deadline is the refusal,
     * not a longer wait. */
    fake_reset(&fake, disk, 0u, 512u);
    fake.flush_stall = 1u;
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.io.write(&boot_disk.io, 13u, 1u, source),
             DEN_REFUSE_TIMEOUT);
    CHECK_EQ(fake.flushes, 1u);
    return 0;
}

/* One den_sector_io call may name more sectors than one ATA command, so the
 * adapter chunks. A 300-sector read crosses that boundary, and a pattern that
 * came back shifted would not match at the second chunk. */
static int case_chunked_read(void)
{
    static fake_ata fake;
    static uint8_t disk[FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES];
    uint8_t *buffer = (uint8_t *)malloc(300u * FAKE_SECTOR_BYTES);
    den_boot_disk boot_disk;

    CHECK(buffer != NULL);
    fill_pattern(disk);
    fake_reset(&fake, disk, 1u, 512u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.ident.lba48, 1u);
    CHECK_EQ(boot_disk.io.read(&boot_disk.io, 2u, 300u, buffer),
             DEN_REFUSE_NONE);
    CHECK(memcmp(buffer, &disk[2u * FAKE_SECTOR_BYTES],
                 300u * FAKE_SECTOR_BYTES) == 0);
    free(buffer);
    return 0;
}

static int case_refusals(void)
{
    static fake_ata fake;
    static uint8_t disk[FAKE_DISK_SECTORS * FAKE_SECTOR_BYTES];
    uint8_t sector[FAKE_SECTOR_BYTES];
    den_boot_disk boot_disk;

    fill_pattern(disk);

    /* Nothing answers on the bus: the identify status is zero, which is what a
     * floating bus reads as, and the bind says so instead of arming a disk. */
    fake_reset(&fake, disk, 0u, 512u);
    fake.no_drive = 1u;
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_ERR_STATE);
    CHECK_EQ(boot_disk.ready, 0u);

    /* An ATAPI signature is not our drive either. */
    fake_reset(&fake, disk, 0u, 512u);
    fake.atapi = 1u;
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_ERR_STATE);

    /* A 4Kn drive moves every number in §9.8; refused, not reinterpreted. */
    fake_reset(&fake, disk, 0u, 4096u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_ERR_UNSUPPORTED);

    /* The seam's own argument checks, before any register is touched. */
    fake_reset(&fake, disk, 0u, 512u);
    CHECK_EQ(den_boot_disk_bind(&boot_disk, fake_port(&fake), fake_clock, NULL),
             DEN_OK);
    CHECK_EQ(boot_disk.io.read(&boot_disk.io, 0u, 0u, sector),
             DEN_REFUSE_ARGUMENT);
    CHECK_EQ(boot_disk.io.read(&boot_disk.io, 0u, 1u, NULL),
             DEN_REFUSE_ARGUMENT);
    CHECK_EQ(boot_disk.io.write(&boot_disk.io, 0u, 0u, sector),
             DEN_REFUSE_ARGUMENT);
    /* Past the end of the drive: the protocol's range check is a refusal. */
    CHECK_EQ(boot_disk.io.read(&boot_disk.io, FAKE_DISK_SECTORS - 1u, 2u,
                               sector),
             DEN_REFUSE_ARGUMENT);

    {
        struct den_ata_port bad;

        bad.context = NULL;
        bad.in8 = NULL;
        bad.out8 = NULL;
        bad.settle = NULL;
        CHECK_EQ(den_boot_disk_bind(&boot_disk, bad, fake_clock, NULL),
                 DEN_ERR_ARGUMENT);
        CHECK_EQ(den_boot_disk_bind(NULL, fake_port(&fake), fake_clock, NULL),
                 DEN_ERR_ARGUMENT);
    }
    return 0;
}

static const struct den_test_case cases[] =
{
    { "bind and identify", case_bind },
    { "read one sector", case_read },
    { "write one sector", case_write },
    { "write flushes and propagates flush failures", case_write_flush },
    { "chunked read", case_chunked_read },
    { "refusals", case_refusals }
};

int main(void)
{
    return den_test_run("boot disk", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
