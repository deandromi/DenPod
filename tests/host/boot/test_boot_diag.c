/* Host suite: the step-4 probe, over a sector device that can lie.
 *
 * The probe exists for one refusal — the decision with no state — and everything
 * it reports is a claim about what is on the disk. So the model below is a
 * sector device that answers by address, can refuse, and can answer the *same*
 * address twice with different bytes: an unstable read is the fault the
 * identical flag is for, and a model that could only answer one way could not
 * produce it.
 *
 * What this cannot say is that a 6G answers the same way (§14.5): the reads are
 * the seam's and the addresses are the record layer's, and the drive behind them
 * is a device's.
 */
#include <stdint.h>
#include <string.h>

#include "den_boot_diag.h"
#include "den_records.h"
#include "den_test.h"

/* The probe reads single sectors, and its model holds the eight sectors a case
 * needs by address. A real drive has 0x20000 of them; the scan's point is that
 * only the named sectors are ever non-zero. */
#define TEST_SLOTS 8u

typedef struct test_disk
{
    den_sector_io io;
    uint64_t at[TEST_SLOTS];
    uint8_t sectors[TEST_SLOTS][DEN_SECTOR_BYTES];
    uint8_t reads_of[TEST_SLOTS];
    uint8_t count;
    uint64_t base;              /* translated io adds this to every address */
    uint8_t fail;               /* every read refuses */
    uint8_t differ_second;      /* the second read of a sector differs by a byte */
} test_disk;

static den_refusal test_write(den_sector_io *self, uint64_t sector,
                              uint32_t count, const uint8_t *from)
{
    (void)self;
    (void)sector;
    (void)count;
    (void)from;
    return DEN_REFUSE_STATE;
}

static uint8_t *test_sector(test_disk *disk, uint64_t sector)
{
    uint8_t k;

    for (k = 0u; k < disk->count; k++)
    {
        if (disk->at[k] == sector)
        {
            return disk->sectors[k];
        }
    }
    if (disk->count >= (uint8_t)TEST_SLOTS)
    {
        return NULL;
    }
    k = disk->count;
    disk->at[k] = sector;
    disk->count++;
    return disk->sectors[k];
}

static den_refusal test_read(den_sector_io *self, uint64_t sector,
                             uint32_t count, uint8_t *into)
{
    test_disk *disk = (test_disk *)self;
    uint32_t i;
    uint8_t k;

    if ((into == NULL) || (count != 1u))
    {
        return DEN_REFUSE_ARGUMENT;
    }
    if (disk->fail != 0u)
    {
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < DEN_SECTOR_BYTES; i++)
    {
        into[i] = 0u;
    }
    sector += disk->base;
    for (k = 0u; k < disk->count; k++)
    {
        if (disk->at[k] == sector)
        {
            memcpy(into, disk->sectors[k], DEN_SECTOR_BYTES);
            disk->reads_of[k]++;
            if ((disk->differ_second != 0u) && (disk->reads_of[k] >= 2u))
            {
                into[100] = (uint8_t)(into[100] ^ 0xffu);
            }
            break;
        }
    }
    return DEN_REFUSE_NONE;
}

static den_refusal test_raw_read(void *context, uint64_t sector,
                                 uint32_t count, uint8_t *into)
{
    test_disk *disk = (test_disk *)context;

    return test_read(&disk->io, sector, count, into);
}

static void test_reset(test_disk *disk)
{
    memset(disk, 0, sizeof *disk);
    disk->io.read = test_read;
    disk->io.write = test_write;
    disk->io.sector_bytes = DEN_SECTOR_BYTES;
}

/* A sector whose first bytes are `magic`, which is all the probe compares. */
static void test_magic(test_disk *disk, uint64_t sector, const char *magic)
{
    uint8_t *bytes = test_sector(disk, sector);
    uint32_t i;

    if (bytes == NULL)
    {
        return;                 /* the case above would fail on its own checks */
    }
    for (i = 0u; magic[i] != '\0'; i++)
    {
        bytes[i] = (uint8_t)magic[i];
    }
}

static void test_byte(test_disk *disk, uint64_t sector, uint32_t offset,
                      uint8_t value)
{
    uint8_t *bytes = test_sector(disk, sector);

    if (bytes != NULL)
    {
        bytes[offset] = value;
    }
}

/* An untouched drive: every read answers 512 zeroes. The record area read
 * "succeeds" and is not ours, which is the state a partition that was never
 * written is in, and the band is distinguishable from a dead port (which is
 * `case_refused`). */
static int case_blank(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    den_boot_diag_probe(&disk.io, 600u, &report);

    CHECK_EQ(report.mbr_sig, 0u);
    CHECK_EQ(report.hdr_ok, 1u);
    CHECK_EQ(report.hdr_magic, 0u);
    CHECK_EQ(report.st0_identical, 1u);
    CHECK_EQ(report.st0_nonzero, 0u);
    CHECK_EQ(report.st0_magic, 0u);
    CHECK_EQ(report.st0_swapped, 0u);
    CHECK_EQ(report.found_0800, 0u);
    CHECK_EQ(report.found_near, 0u);

    /* Bit 3 is the only flag a blank drive sets, plus the sentinel. */
    CHECK_EQ(report.diag, 0x09u);

    /* The grid's bottom row is the sector count, 600 = 0x00000258. */
    CHECK_EQ(report.rows[7][0], 0x02u);
    CHECK_EQ(report.rows[7][1], 0x58u);
    CHECK_EQ(report.rows[6][0], 0x00u);
    CHECK_EQ(report.rows[6][1], 0x00u);
    return 0;
}

/* The drive a healthy record area sits on: an MBR signature at LBA 0, the
 * header and state magic where the record layer puts them. Every bit is set
 * except the two scan bits, which is what says this probe is not merely a
 * different way of reporting the same three answers. */
static int case_healthy(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    test_byte(&disk, 0u, 0u, 0x11u);
    test_byte(&disk, 0u, 1u, 0x22u);
    test_byte(&disk, 0u, DEN_SECTOR_BYTES - 2u, 0x55u);
    test_byte(&disk, 0u, DEN_SECTOR_BYTES - 1u, 0xaau);
    test_magic(&disk, DEN_RECORDS_SECTOR, DEN_HEADER_MAGIC);
    test_magic(&disk, DEN_RECORDS_SECTOR + DEN_SEC_STATE0, DEN_STATE_MAGIC);

    den_boot_diag_probe(&disk.io, 0x12345678u, &report);

    CHECK_EQ(report.mbr_sig, 1u);
    CHECK_EQ(report.hdr_ok, 1u);
    CHECK_EQ(report.hdr_magic, 1u);
    CHECK_EQ(report.st0_identical, 1u);
    CHECK_EQ(report.st0_nonzero, 1u);
    CHECK_EQ(report.st0_magic, 1u);
    CHECK_EQ(report.st0_swapped, 0u);
    CHECK_EQ(report.found_0800, 0u);
    CHECK_EQ(report.found_near, 0u);
    CHECK_EQ(report.diag, 0x4fu);

    /* The grid is the bytes, in the order the picture shows them. */
    CHECK_EQ(report.lba0[0], 0x11u);
    CHECK_EQ(report.lba0[1], 0x22u);
    CHECK_EQ(report.lba0[2], 0x55u);
    CHECK_EQ(report.lba0[3], 0xaau);
    CHECK_EQ(report.rows[0][0], 0x11u);
    CHECK_EQ(report.rows[0][1], 0x22u);
    CHECK_EQ(report.rows[1][0], 0x55u);
    CHECK_EQ(report.rows[1][1], 0xaau);
    CHECK_EQ(report.hdr[0], 0x44u);         /* 'D' */
    CHECK_EQ(report.hdr[1], 0x45u);         /* 'E' */
    CHECK_EQ(report.rows[2][0], 0x44u);
    CHECK_EQ(report.rows[2][1], 0x45u);
    CHECK_EQ(report.rows[4][0], 0x44u);
    CHECK_EQ(report.rows[4][1], 0x45u);
    CHECK_EQ(report.rows[5][0], (uint8_t)'N');
    CHECK_EQ(report.rows[5][1], (uint8_t)'P');
    /* 0x12345678, most significant bytes first. */
    CHECK_EQ(report.rows[6][0], 0x12u);
    CHECK_EQ(report.rows[6][1], 0x34u);
    CHECK_EQ(report.rows[7][0], 0x56u);
    CHECK_EQ(report.rows[7][1], 0x78u);
    CHECK_EQ(report.sectors_clamped, 0u);
    return 0;
}

/* A record written by a build that counted 4 KiB sectors: the magic is at
 * 0x0800 and the band has to say so, because "not found" and "found one unit
 * away" are different repairs. */
static int case_four_k_unit(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    test_magic(&disk, 0x0800u, DEN_HEADER_MAGIC);
    den_boot_diag_probe(&disk.io, 600u, &report);

    CHECK_EQ(report.hdr_magic, 0u);
    CHECK_EQ(report.found_0800, 1u);
    CHECK_EQ(report.found_near, 0u);
    /* Bit 5, bit 3 (the blank state0 reads identically), the sentinel. */
    CHECK_EQ(report.diag, 0x29u);
    return 0;
}

/* The near set: the eight sectors either side of the record area, and the two
 * further LBAs. Each is a separate disk, so the assertion is which sector
 * answered. */
static int case_near(void)
{
    static const uint64_t near_sectors[] = {
        0x3ff8u, 0x3fffu, 0x4001u, 0x4008u, 0x7e00u, 0x20000u
    };
    uint32_t i;

    for (i = 0u; i < (uint32_t)(sizeof near_sectors / sizeof near_sectors[0]);
         i++)
    {
        test_disk disk;
        den_boot_diag_report report;

        test_reset(&disk);
        test_magic(&disk, near_sectors[i], DEN_HEADER_MAGIC);
        den_boot_diag_probe(&disk.io, 600u, &report);

        CHECK_EQ(report.found_near, 1u);
        CHECK_EQ(report.found_0800, 0u);
        CHECK_EQ(report.hdr_magic, 0u);
        CHECK_EQ(report.diag, 0x19u);
    }

    /* The record area's own sector is the header read, not a near hit: a probe
     * that lit both would make a healthy disk look like a misplaced one. */
    {
        test_disk disk;
        den_boot_diag_report report;

        test_reset(&disk);
        test_magic(&disk, DEN_RECORDS_SECTOR, DEN_HEADER_MAGIC);
        den_boot_diag_probe(&disk.io, 600u, &report);
        CHECK_EQ(report.hdr_magic, 1u);
        CHECK_EQ(report.found_near, 0u);
    }
    return 0;
}

/* A state sector that begins with the bytes of its own magic, swapped: the read
 * is a byte-order away from valid, and that is not the same fault as a blank
 * one. */
static int case_swapped(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    test_magic(&disk, DEN_RECORDS_SECTOR + DEN_SEC_STATE0, "EDPN");
    den_boot_diag_probe(&disk.io, 600u, &report);

    CHECK_EQ(report.st0_magic, 0u);
    CHECK_EQ(report.st0_swapped, 1u);
    CHECK_EQ(report.st0_nonzero, 1u);
    CHECK_EQ(report.st0_identical, 1u);
    CHECK_EQ(report.st0[0], (uint8_t)'E');
    /* Bit 3 (identical), bit 1 (non-zero), the sentinel. */
    CHECK_EQ(report.diag, 0x0bu);
    return 0;
}

/* The same address read twice with different bytes. The first read is the one
 * the other flags describe — a probe that re-captured the second would turn a
 * valid magic into a different answer on the grid than in the band. */
static int case_unstable(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    test_magic(&disk, DEN_RECORDS_SECTOR + DEN_SEC_STATE0, DEN_STATE_MAGIC);
    disk.differ_second = 1u;
    den_boot_diag_probe(&disk.io, 600u, &report);

    CHECK_EQ(report.st0_identical, 0u);
    CHECK_EQ(report.st0_magic, 1u);
    CHECK_EQ(report.st0[0], (uint8_t)'D');
    CHECK_EQ(report.rows[4][0], (uint8_t)'D');
    /* Bit 6 is clear (no header), bit 3 is clear (unstable), bit 1 is set. */
    CHECK_EQ(report.diag, 0x03u);
    return 0;
}

/* A port that refuses every read: no flag can be set from a sector that was
 * never read, and the band is the sentinel alone — which no other case can
 * produce, because a read that succeeds at least reports its own stability. */
static int case_refused(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    disk.fail = 1u;
    den_boot_diag_probe(&disk.io, 600u, &report);

    CHECK_EQ(report.mbr_sig, 0u);
    CHECK_EQ(report.hdr_ok, 0u);
    CHECK_EQ(report.hdr_magic, 0u);
    CHECK_EQ(report.st0_identical, 0u);
    CHECK_EQ(report.st0_nonzero, 0u);
    CHECK_EQ(report.found_0800, 0u);
    CHECK_EQ(report.found_near, 0u);
    CHECK_EQ(report.diag, 0x01u);
    /* The one row that is not read from the disk still carries the capacity. */
    CHECK_EQ(report.rows[7][1], 0x58u);
    return 0;
}

static int case_raw_lba0_and_large_capacity(void)
{
    test_disk translated;
    test_disk physical;
    den_boot_diag_report report;

    test_reset(&translated);
    test_reset(&physical);
    translated.base = 0x2000u;
    test_byte(&translated, 0x2000u, 0u, 0x11u);
    test_byte(&translated, 0x2000u, 1u, 0x22u);
    test_byte(&physical, 0u, 0u, 0x33u);
    test_byte(&physical, 0u, 1u, 0x44u);
    test_byte(&physical, 0u, DEN_SECTOR_BYTES - 2u, 0x55u);
    test_byte(&physical, 0u, DEN_SECTOR_BYTES - 1u, 0xaau);

    den_boot_diag_probe_raw(&translated.io, test_raw_read, &physical,
                            600u, &report);
    CHECK_EQ(report.lba0[0], 0x33u);
    CHECK_EQ(report.lba0[1], 0x44u);
    CHECK_EQ(report.lba0[2], 0x55u);
    CHECK_EQ(report.lba0[3], 0xaau);
    CHECK_EQ(report.mbr_sig, 1u);

    den_boot_diag_probe(&physical.io, ((den_lba_t)1u << 32) + 0x78u,
                        &report);
    CHECK_EQ(report.sectors_clamped, 1u);
    CHECK_EQ(report.rows[6][0], 0xffu);
    CHECK_EQ(report.rows[6][1], 0xffu);
    CHECK_EQ(report.rows[7][0], 0xffu);
    CHECK_EQ(report.rows[7][1], 0xffu);
    return 0;
}

/* A NULL report and a NULL disk are ignored rather than dereferenced: this runs
 * on the way to a refusal, where a crash is the one result that would hide the
 * evidence. */
static int case_nulls(void)
{
    test_disk disk;
    den_boot_diag_report report;

    test_reset(&disk);
    memset(&report, 0, sizeof report);
    report.diag = 0x5au;
    den_boot_diag_probe(NULL, 600u, &report);
    den_boot_diag_probe(&disk.io, 600u, NULL);
    disk.io.read = NULL;
    den_boot_diag_probe(&disk.io, 600u, &report);
    /* A refused argument leaves the report exactly as the caller had it, so a
     * caller that ignores this cannot read a half-filled report as findings. */
    CHECK_EQ(report.diag, 0x5au);
    return 0;
}

static const struct den_test_case cases[] =
{
    { "blank drive", case_blank },
    { "healthy record area", case_healthy },
    { "4 KiB unit record area", case_four_k_unit },
    { "near sectors", case_near },
    { "byte-swapped state magic", case_swapped },
    { "unstable second read", case_unstable },
    { "refused reads", case_refused },
    { "raw LBA0 and large capacity", case_raw_lba0_and_large_capacity },
    { "NULL arguments", case_nulls }
};

int main(void)
{
    return den_test_run("boot diag", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
