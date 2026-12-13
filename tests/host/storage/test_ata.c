/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The ATA protocol against a drive that does not exist: identification, a read
 * above the 2 TiB line, and the deadline of §10.9 as a refusal.
 *
 * The last of those is the point of the suite. A driver that waits longer on a
 * stuck bus is indistinguishable from a working one until the device freezes in
 * front of a person, and no test of the happy path can tell them apart.
 */
#include "den_ata.h"
#include "den_fake_ata.h"
#include "storage_test.h"

#include <stddef.h>
#include <string.h>

static struct den_fake_ata fake;
static struct den_ata ata;
static struct den_ata_ident ident;
static uint8_t buffer[128u * 1024u];

static void setup(void)
{
    den_fake_ata_init(&fake);
    ata.port = den_fake_ata_port(&fake);
    ata.clock = den_fake_ata_clock;
    ata.clock_context = &fake;
    ata.limit_ms = DEN_ATA_ANSWER_MS;
    ata.sleeping = 0u;
    ata.standby_count = 0u;
    ata.sleep_count = 0u;
    ata.power_since_us = 0u;
}

static void drive_4tb(void)
{
    setup();
    den_fake_ata_set_drive(&fake, "iPod Classic 160GB", "9C1234567890AB",
                           "1.03", DEN_BLOCK_4TB_SECTORS, 1u);
}

static int test_identify(void)
{
    drive_4tb();

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 1);
    CHECK_U64(ident.sectors, DEN_BLOCK_4TB_SECTORS);
    CHECK_U64(ident.sector_bytes, 512);
    CHECK_U64(ident.removable, 0);
    CHECK_STR(ident.model, "iPod Classic 160GB");
    CHECK_STR(ident.serial, "9C1234567890AB");
    CHECK_STR(ident.firmware, "1.03");
    return 0;
}

static int test_identify_no_drive(void)
{
    setup();
    fake.float_bus = 1u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_NO_DRIVE);
    return 0;
}

static int test_identify_refuses_atapi(void)
{
    drive_4tb();
    fake.atapi = 1u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_NO_DRIVE);
    return 0;
}

static int test_identify_deadline_is_refusal(void)
{
    drive_4tb();
    fake.busy_stuck = 1u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_TIMEOUT);
    /* Bounded, not merely stopped: it waited about the limit and no more. */
    CHECK(fake.clock_ms >= DEN_ATA_ANSWER_MS);
    CHECK(fake.clock_ms <= DEN_ATA_ANSWER_MS + 16u);
    return 0;
}

static int test_identify_error(void)
{
    drive_4tb();
    fake.error_status = 1u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_IO);
    return 0;
}

/*
 * The drive is still spinning up and holds BSY for four status reads. The
 * command register must not be written into that window: the drive ignores
 * it, and the two seconds that follow are spent waiting for an answer that
 * was never asked for.
 */
static int test_identify_waits_for_a_busy_drive(void)
{
    drive_4tb();
    fake.start_busy = 4u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(fake.start_busy, 0);
    CHECK_U64(fake.command_while_busy, 0);
    CHECK_STR(ident.model, "iPod Classic 160GB");
    return 0;
}

/*
 * A drive that has the 512 bytes ready but has not finished initialising
 * reports DRQ with RDY clear. ATA-8 and the donor's
 * ata_wait_for_start_of_transfer() wait for DRQ; waiting for RDY as well
 * turned a drive that was ready to answer into a two-second refusal.
 */
static int test_identify_takes_data_without_ready(void)
{
    drive_4tb();
    fake.no_ready_at_start = 1u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_STR(ident.model, "iPod Classic 160GB");
    return 0;
}

/*
 * Word 106 bits 15:14 == 01 and bit 12 set sends the logical sector size to
 * words 117/118, low word first, in 16-bit words. 256 words is 512 bytes and
 * the drive is an ordinary one; the old code read word 118 as the low half and
 * turned this into 65536, so a 512-byte drive was refused as a 4Kn one. The
 * 0x5000 report is ATA-8's; 0x1000 alone is a value ATA-8 has marked invalid.
 */
static int test_identify_reads_the_logical_sector_words(void)
{
    drive_4tb();
    den_fake_ata_set_word(&fake, 106u, 0x5000u);
    den_fake_ata_set_word(&fake, 117u, 256u);
    den_fake_ata_set_word(&fake, 118u, 0u);

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.sector_bytes, 512);
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_OK);
    return 0;
}

/*
 * The same report with 512 words is 1024 bytes: recorded as it is, and
 * refused by the transfer gate rather than read as two 512-byte sectors.
 */
static int test_identify_refuses_a_non_512_byte_sector(void)
{
    drive_4tb();
    den_fake_ata_set_word(&fake, 106u, 0x5000u);
    den_fake_ata_set_word(&fake, 117u, 512u);
    den_fake_ata_set_word(&fake, 118u, 0u);

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.sector_bytes, 1024);
    fake.accesses = 0;
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_UNSUPPORTED);
    CHECK_U64(fake.accesses, 0);
    return 0;
}

/*
 * Bit 12 alone is not enough: ATA-8 says bits 15:14 must be 01 as well, and a
 * report that fails that test does not describe its logical sector at all.
 */
static int test_identify_ignores_an_invalid_word_106(void)
{
    drive_4tb();
    den_fake_ata_set_word(&fake, 106u, 0x1000u);
    den_fake_ata_set_word(&fake, 117u, 4096u);

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.sector_bytes, 512);
    return 0;
}

/*
 * A report that declares a non-512-byte logical sector and then gives zero
 * words for it is malformed, not a 512-byte drive. Keeping 512 — the old
 * behaviour — invented the one number §9.8's arithmetic rests on, and the
 * drive would have been read as eight 512-byte sectors of a 4Kn one. Zero is
 * recorded instead, and every transfer gate refuses it before a register is
 * touched.
 */
static int test_identify_refuses_a_declared_zero_sector(void)
{
    struct den_ata_request request;

    drive_4tb();
    den_fake_ata_set_word(&fake, 106u, 0x5000u);
    den_fake_ata_set_word(&fake, 117u, 0u);
    den_fake_ata_set_word(&fake, 118u, 0u);

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.sector_bytes, 0);
    fake.accesses = 0;
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_UNSUPPORTED);
    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 1u, buffer) ==
          DEN_ATA_UNSUPPORTED);
    CHECK(den_ata_begin_flush(&request, &ata, &ident) == DEN_ATA_UNSUPPORTED);
    CHECK_U64(fake.accesses, 0);

    /* The same hole from the other side: words 117/118 hold 2^31, whose twice
     * is zero in 32 bits. A truncated count is a refusal too, not 512. */
    drive_4tb();
    den_fake_ata_set_word(&fake, 106u, 0x5000u);
    den_fake_ata_set_word(&fake, 117u, 0u);
    den_fake_ata_set_word(&fake, 118u, 0x8000u);

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.sector_bytes, 0);
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_UNSUPPORTED);

    /* Words 117/118 = 0x80000100: would wrap to 512 in 32 bits, must refuse. */
    den_fake_ata_set_word(&fake, 117u, 0x0100u);
    den_fake_ata_set_word(&fake, 118u, 0x8000u);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.sector_bytes, 0);
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_UNSUPPORTED);
    return 0;
}

/*
 * Word 83 bit 10 alone marks the 48-bit feature: some drives leave word 86
 * bit 10 (the enabled bit) clear while the 48-bit commands answer. The old
 * pair test made such a drive 28-bit and everything past 2 TiB unaddressable.
 */
static int test_lba48_needs_only_word_83(void)
{
    drive_4tb();
    den_fake_ata_set_word(&fake, 86u, 0u);

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 1);
    CHECK_U64(ident.sectors, DEN_BLOCK_4TB_SECTORS);
    CHECK(den_ata_read(&ata, &ident, 0x100000000ull, 1u, buffer) == DEN_ATA_OK);
    return 0;
}

/*
 * Word 83 bit 13 is FLUSH CACHE EXT, beside bit 10's 48-bit addressing; the
 * fake's 48-bit drive reports both. A drive that reports only bit 10 is still
 * 48-bit and still LBA48-addressed, and the 28-bit drive has neither bit.
 */
static int test_identify_reads_the_flush_ext_bit(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 1);
    CHECK_U64(ident.flush_ext, 1);

    den_fake_ata_set_word(&fake, 83u, 0x0400u);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 1);
    CHECK_U64(ident.flush_ext, 0);

    setup();
    den_fake_ata_set_28bit_drive(&fake, 1000ull);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 0);
    CHECK_U64(ident.flush_ext, 0);
    return 0;
}

/*
 * The pre-command BSY gate reads the command/status register (CSD) and
 * settles, as the donor's ata_wait_for_not_bsy does (storage_ata-6g.c:106-
 * 118); every other wait reads the alternate status register (DAD), which has
 * no side effect. The fake answers both with the same bits — as a drive does
 * — so only the count can tell the two apart, and the count is the point:
 * they are not interchangeable on the 6G's controller.
 */
static int test_identify_gates_on_csd_and_polls_dad(void)
{
    drive_4tb();
    fake.status_reads = 0u;
    fake.alt_status_reads = 0u;

    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    /* One !BSY check before the command register write. */
    CHECK_U64(fake.status_reads, 1);
    /* The floating-bus check, the signature gate, the data gate, the end. */
    CHECK_U64(fake.alt_status_reads, 4);
    return 0;
}

/*
 * A transfer never reads CSD: begin's readiness gate, the start gate, the
 * sector and the end gate all read DAD (storage_ata-6g.c:117-146). A command
 * register read there would acknowledge an interrupt that belongs to the
 * command in flight.
 */
static int test_transfer_polls_dad_only(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.status_reads = 0u;
    fake.alt_status_reads = 0u;

    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.status_reads, 0);
    CHECK_U64(fake.alt_status_reads, 4);
    return 0;
}

static int test_read_first_sectors(void)
{
    den_offset_t offset;
    unsigned int i;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_read(&ata, &ident, 0ull, 2u, buffer) == DEN_ATA_OK);
    for (i = 0; i < 1024u; ++i) {
        offset = (unsigned long)i;
        if (buffer[i] != den_fake_ata_pattern(offset)) {
            CHECK_U64(buffer[i], den_fake_ata_pattern(offset));
        }
    }
    CHECK_U64(fake.last_lba, 0);
    CHECK_U64(fake.last_count, 2);
    /* Below 2^28 the 48-bit drive is still addressed with READ SECTORS. */
    CHECK_U64(fake.last_command, 0x20u);
    return 0;
}

/* 512 bytes of padding so the read has somewhere to land past 2 TiB. */
static int test_read_above_two_tib(void)
{
    const den_lba_t sector = 0x100000000ull; /* exactly 2 TiB in 512-byte units */
    den_offset_t base = 0x20000000000ull;
    unsigned int i;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_read(&ata, &ident, sector, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_lba, sector);
    CHECK_U64(fake.last_command, 0x24u); /* past 2^28: READ SECTORS EXT */
    for (i = 0; i < 512u; ++i) {
        if (buffer[i] != den_fake_ata_pattern(base + (den_offset_t)i))
            CHECK_U64(buffer[i], den_fake_ata_pattern(base + (den_offset_t)i));
    }
    return 0;
}

/*
 * A 48-bit request for 256 sectors spends both count bytes: 0x01 in the high
 * half and 0x00 in the low. Sending 0x00 for the high half as well is 0x0000,
 * which ATA-6 reads as 65,536 sectors — a different command from the one the
 * caller asked for.
 */
static int test_read_256_sectors_above_2_tib(void)
{
    const den_lba_t sector = 0x100000000ull;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_read(&ata, &ident, sector, 256u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_count, 256);
    CHECK_U64(fake.last_lba, sector);
    CHECK_U64(fake.last_command, 0x24u);
    return 0;
}

static int test_read_crosses_the_32_bit_line(void)
{
    const den_lba_t sector = 0xffffffffull;
    unsigned int i;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_read(&ata, &ident, sector, 2u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_lba, sector);
    /* The end is past 2^28, so the whole transfer takes the 48-bit opcode. */
    CHECK_U64(fake.last_command, 0x24u);
    /* The second sector is the one a 32-bit LBA would have wrapped to zero. */
    for (i = 0; i < 512u; ++i) {
        den_offset_t offset = 0x20000000000ull + (den_offset_t)i;
        if (buffer[512u + i] != den_fake_ata_pattern(offset))
            CHECK_U64(buffer[512u + i], den_fake_ata_pattern(offset));
    }
    return 0;
}

static int test_read_lba48_register_order(void)
{
    const den_lba_t sector = 0x0102030405ull;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_read(&ata, &ident, sector, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_lba, sector);
    CHECK_U64(fake.last_command, 0x24u);
    return 0;
}

/*
 * The 28-bit line is a property of the whole range, not of its first sector: a
 * transfer that ends on the last 28-bit sector is still READ SECTORS, and the
 * same start one sector later is READ SECTORS EXT.
 */
static int test_read_crosses_the_28_bit_line(void)
{
    const den_lba_t last28 = 0x10000000ull - 1ull;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);

    CHECK(den_ata_read(&ata, &ident, last28 - 1ull, 2u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_lba, last28 - 1ull);
    CHECK_U64(fake.last_command, 0x20u);

    CHECK(den_ata_read(&ata, &ident, last28, 2u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_lba, last28);
    CHECK_U64(fake.last_command, 0x24u);
    return 0;
}

static int test_read_256_sectors(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    /* 256 is written into the task file as zero, and it is still 256. */
    CHECK(den_ata_read(&ata, &ident, 0ull, 256u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_count, 256);
    CHECK_U64(fake.last_lba, 0);
    /* A 256-sector run below 2^28 fits READ SECTORS, zeros and all. */
    CHECK_U64(fake.last_command, 0x20u);
    return 0;
}

static int test_read_outside_the_drive_touches_nothing(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.accesses = 0;

    CHECK(den_ata_read(&ata, &ident, DEN_BLOCK_4TB_SECTORS, 1u, buffer) ==
          DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    CHECK(den_ata_read(&ata, &ident, DEN_BLOCK_4TB_SECTORS - 1ull, 2u, buffer) ==
          DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    return 0;
}

static int test_read_param(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);

    CHECK(den_ata_read(&ata, &ident, 0ull, 0u, buffer) == DEN_ATA_PARAM);
    CHECK(den_ata_read(&ata, &ident, 0ull, 257u, buffer) == DEN_ATA_PARAM);
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, NULL) == DEN_ATA_PARAM);
    CHECK(den_ata_read(&ata, NULL, 0ull, 1u, buffer) == DEN_ATA_PARAM);
    return 0;
}

static int test_read_deadline_is_refusal(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.stall_data = 1u;

    CHECK(den_ata_read(&ata, &ident, 0ull, 2u, buffer) == DEN_ATA_TIMEOUT);
    return 0;
}

static int test_read_error(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.error_status = 1u;

    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_IO);
    return 0;
}

static int test_read_28_bit_drive_refuses_above_its_ceiling(void)
{
    setup();
    den_fake_ata_set_28bit_drive(&fake, 1000ull);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 0);
    CHECK_U64(ident.sectors, 1000);

    CHECK(den_ata_read(&ata, &ident, 500ull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_lba, 500);
    fake.accesses = 0;
    CHECK(den_ata_read(&ata, &ident, 0x10000000ull, 1u, buffer) == DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    return 0;
}

static int test_read_refuses_4kn(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    ident.sector_bytes = 4096u;

    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_UNSUPPORTED);
    return 0;
}

/* The drive is never asked to finish in one call: §12.12's machine, stepped. */
static int test_poll_moves_one_step_at_a_time(void)
{
    struct den_ata_request request;
    den_ata_status status;
    uint32_t polls = 0;
    unsigned int i;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 2u, buffer) == DEN_ATA_OK);
    CHECK_U64(request.count, 2);
    CHECK_U64(request.done, 0);

    do {
        status = den_ata_poll(&request, &ata);
        ++polls;
        CHECK(polls < 64u);
    } while (status == DEN_ATA_BUSY);

    CHECK(status == DEN_ATA_OK);
    CHECK(polls >= 3u); /* issued, one sector, confirmed — never one step */
    CHECK_U64(request.done, 2);
    for (i = 0; i < 1024u; ++i) {
        if (buffer[i] != den_fake_ata_pattern((den_offset_t)i))
            CHECK_U64(buffer[i], den_fake_ata_pattern((den_offset_t)i));
    }
    /* A finished request stays finished. */
    CHECK(den_ata_poll(&request, &ata) == DEN_ATA_OK);
    return 0;
}

static int test_poll_waits_rather_than_spinning(void)
{
    struct den_ata_request request;
    uint32_t start;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 1u, buffer) == DEN_ATA_OK);

    start = fake.clock_ms;
    fake.busy_stuck = 1u;
    /* The first poll says "come back", not "wait here". */
    CHECK(den_ata_poll(&request, &ata) == DEN_ATA_BUSY);
    CHECK(fake.clock_ms < start + DEN_ATA_ANSWER_MS);
    for (;;) {
        den_ata_status status = den_ata_poll(&request, &ata);
        if (status != DEN_ATA_BUSY) {
            CHECK(status == DEN_ATA_TIMEOUT);
            break;
        }
        /* Every BUSY is under the limit: nothing here waits past §10.9. */
        CHECK(fake.clock_ms < start + DEN_ATA_ANSWER_MS);
    }
    return 0;
}

static int test_begin_touches_nothing_outside_the_drive(void)
{
    struct den_ata_request request;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.accesses = 0;
    CHECK(den_ata_begin(&request, &ata, &ident, DEN_BLOCK_4TB_SECTORS, 1u, buffer) ==
          DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 0u, buffer) == DEN_ATA_PARAM);
    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 1u, NULL) == DEN_ATA_PARAM);
    CHECK(den_ata_begin(NULL, &ata, &ident, 0ull, 1u, buffer) == DEN_ATA_PARAM);
    return 0;
}

/*
 * begin writes the task file only to a ready drive. A drive that stays busy
 * past the limit is §10.9's refusal at begin, and no count or LBA byte has
 * reached it: the old begin wrote the whole task file into a drive that was
 * still spinning and then polled a command that was never accepted.
 */
static int test_begin_waits_for_a_ready_drive(void)
{
    struct den_ata_request request;
    uint32_t start;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.busy_stuck = 1u;
    fake.latch_count = 0u;
    start = fake.clock_ms;

    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 1u, buffer) ==
          DEN_ATA_TIMEOUT);
    CHECK_U64(fake.latch_count, 0);
    CHECK_U64(fake.phase, 0);
    /* And the request is not left in a state poll would take for in flight. */
    CHECK_U64(request.phase, 0);
    /* Bounded, not merely stopped: it waited about the limit and no more. */
    CHECK(fake.clock_ms >= start + DEN_ATA_ANSWER_MS);
    CHECK(fake.clock_ms <= start + DEN_ATA_ANSWER_MS + 16u);
    return 0;
}

static int test_identify_param(void)
{
    setup();
    ata.clock = NULL;
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_PARAM);
    setup();
    ata.limit_ms = 0u;
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_PARAM);
    setup();
    CHECK(den_ata_identify(&ata, NULL) == DEN_ATA_PARAM);
    return 0;
}

/*
 * A struct the caller never filled is a refused request, not a jump through a
 * null port. begin and poll used to dereference ata->clock/port without asking,
 * so this case was a crash rather than a PARAM.
 */
static int test_a_zeroed_struct_is_param(void)
{
    struct den_ata zero;
    struct den_ata_request request;
    struct den_ata_ident known;

    memset(&zero, 0, sizeof(zero));
    memset(&request, 0, sizeof(request));
    memset(&known, 0, sizeof(known));
    known.sectors = 1000ull;
    known.sector_bytes = 512u;

    CHECK(den_ata_identify(&zero, &ident) == DEN_ATA_PARAM);
    CHECK(den_ata_begin(&request, &zero, &known, 0ull, 1u, buffer) ==
          DEN_ATA_PARAM);
    CHECK(den_ata_begin_write(&request, &zero, &known, 0ull, 1u, buffer) ==
          DEN_ATA_PARAM);
    CHECK(den_ata_begin_flush(&request, &zero, &known) == DEN_ATA_PARAM);
    request.phase = 1u;
    request.start_ms = 0u;
    CHECK(den_ata_poll(&request, &zero) == DEN_ATA_PARAM);
    return 0;
}

/*
 * The drive said how many sectors it has; a begin past that ceiling cannot be
 * encoded in 48 bits and must be refused before a register is touched. The old
 * check only compared the request with ident->sectors, so an ident that itself
 * claimed more than LBA48 could reach the task file with its top bits dropped.
 */
static int test_begin_refuses_a_drive_past_lba48(void)
{
    struct den_ata_request request;

    drive_4tb();
    ident.sectors = DEN_BLOCK_LBA48_LIMIT + 1ull;
    fake.accesses = 0;

    /* The request itself is encodable; it is the drive's claim that is not. */
    CHECK(den_ata_begin(&request, &ata, &ident, 1000ull, 1u, buffer) ==
          DEN_ATA_PARAM);
    CHECK(den_ata_begin_write(&request, &ata, &ident, 1000ull, 1u, buffer) ==
          DEN_ATA_PARAM);
    /* And a request that crosses the ceiling is refused by the range. */
    CHECK(den_ata_begin(&request, &ata, &ident, DEN_BLOCK_LBA48_LIMIT - 1ull,
                        2u, buffer) == DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    return 0;
}

/*
 * The start-of-transfer gate: BSY clear and DRQ set, and nothing more. ATA-6
 * §3.2.9 defines the PIO data phase with that pair, and the donor's
 * ata_wait_for_start_of_transfer() (storage_ata-6g.c:135-150) asks for exactly
 * it. Requiring RDY as well refused conformant drives, CF cards and iFlash
 * adapters that hold RDY clear while DRQ is up, so a drive that reports DRQ
 * without RDY is read, not timed out.
 */
static int test_the_start_gate_wants_data_not_ready(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.no_ready_at_start = 1u;

    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_command, 0x20u);
    return 0;
}

/*
 * The end-of-transfer gate: after the last sector the drive must report ready
 * again (RDY set, DRQ clear), not merely "not busy". The old FINISH branch
 * checked ERR/DF and returned OK with RDY clear, which is the shutdown window
 * in which the next command must not be issued.
 */
static int test_the_end_gate_wants_ready_again(void)
{
    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.no_ready_at_end = 1u;

    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_TIMEOUT);
    CHECK(fake.clock_ms >= DEN_ATA_ANSWER_MS);
    return 0;
}

/* A drive that is still shutting down after the last byte is waited for. */
static int test_the_shutdown_after_the_last_sector_is_waited(void)
{
    struct den_ata_request request;
    den_ata_status status;
    uint32_t polls = 0;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_begin(&request, &ata, &ident, 0ull, 1u, buffer) ==
          DEN_ATA_OK);
    fake.shutdown_busy = 3u;
    do {
        status = den_ata_poll(&request, &ata);
        ++polls;
        CHECK(polls < 64u);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK(fake.shutdown_busy == 0u);
    CHECK(polls >= 4u); /* issued, gated, sector, three shutdowns, done */
    return 0;
}

static int test_write_moves_the_bytes_the_other_way(void)
{
    static uint8_t disk[4u * 512u];
    struct den_ata_request request;
    den_ata_status status;
    unsigned int i;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    memset(disk, 0, sizeof(disk));
    fake.disk = disk;
    fake.disk_bytes = sizeof(disk);
    for (i = 0; i < 512u; ++i)
        buffer[i] = (uint8_t)(i * 3u + 1u);

    CHECK(den_ata_begin_write(&request, &ata, &ident, 1ull, 1u, buffer) ==
          DEN_ATA_OK);
    CHECK_U64(request.write, 1);
    CHECK_U64(fake.last_lba, 1);
    CHECK_U64(fake.last_count, 1);
    CHECK_U64(fake.last_command, 0x30u); /* below 2^28: WRITE SECTORS */
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK_U64(request.done, 1);
    CHECK_U64(fake.writes, 512);
    for (i = 0; i < 512u; ++i) {
        if (disk[512u + i] != buffer[i])
            CHECK_U64(disk[512u + i], buffer[i]);
    }
    /* And the same bytes come back through the read path of the same drive. */
    memset(buffer, 0, 512u);
    CHECK(den_ata_read(&ata, &ident, 1ull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(buffer[0], 1);
    CHECK_U64(buffer[511], (511u * 3u + 1u) & 0xffu);
    return 0;
}

static int test_write_refuses_outside_the_drive(void)
{
    struct den_ata_request request;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.accesses = 0;
    CHECK(den_ata_begin_write(&request, &ata, &ident, DEN_BLOCK_4TB_SECTORS,
                              1u, buffer) == DEN_ATA_PARAM);
    CHECK(den_ata_begin_write(&request, &ata, &ident, 0ull, 0u, buffer) ==
          DEN_ATA_PARAM);
    CHECK(den_ata_begin_write(&request, &ata, &ident, 0ull, 1u, NULL) ==
          DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    return 0;
}

static int test_write_deadline_and_error(void)
{
    struct den_ata_request request;
    den_ata_status status;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_begin_write(&request, &ata, &ident, 0ull, 1u, buffer) ==
          DEN_ATA_OK);
    /* The drive stops answering once the command is out; begin's readiness
     * gate is already behind it, exactly as in the poll case above. */
    fake.busy_stuck = 1u;
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_TIMEOUT);

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.error_status = 1u;
    CHECK(den_ata_begin_write(&request, &ata, &ident, 0ull, 1u, buffer) ==
          DEN_ATA_OK);
    CHECK(den_ata_poll(&request, &ata) == DEN_ATA_IO);
    return 0;
}

static int test_flush_asks_the_drive(void)
{
    struct den_ata_request request;
    den_ata_status status;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    fake.flushes = 0u;
    CHECK(den_ata_begin_flush(&request, &ata, &ident) == DEN_ATA_OK);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK_U64(fake.flushes, 1);
    CHECK_U64(fake.last_command, 0xeau);
    CHECK_U64(request.phase, 4u);
    return 0;
}

/*
 * A flush names no sector: the device/head register is written zero, not the
 * 0x40 a 48-bit read leaves there (DVR=0, storage_ata-6g.c:1107).
 */
static int test_flush_zeroes_the_device_register(void)
{
    struct den_ata_request request;
    den_ata_status status;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_read(&ata, &ident, 0x100000000ull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.regs[DEN_ATA_REG_LBA3] & 0x40u, 0x40u);

    CHECK(den_ata_begin_flush(&request, &ata, &ident) == DEN_ATA_OK);
    CHECK_U64(fake.regs[DEN_ATA_REG_LBA3], 0);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    return 0;
}

/*
 * FLUSH CACHE EXT is for a drive that reports it. The same 48-bit drive with
 * word 83 bit 13 clear gets 0xE7, which flushes the same cache; a drive that
 * never implemented 0xEA answers it with ERR.
 */
static int test_flush_uses_e7_without_flush_ext(void)
{
    struct den_ata_request request;
    den_ata_status status;

    drive_4tb();
    den_fake_ata_set_word(&fake, 83u, 0x0400u);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 1);
    CHECK_U64(ident.flush_ext, 0);
    fake.flushes = 0u;

    CHECK(den_ata_begin_flush(&request, &ata, &ident) == DEN_ATA_OK);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK_U64(fake.flushes, 1);
    CHECK_U64(fake.last_command, 0xe7u);
    return 0;
}

static int test_flush_uses_e7_on_a_28_bit_drive(void)
{
    struct den_ata_request request;
    den_ata_status status;

    setup();
    den_fake_ata_set_28bit_drive(&fake, 1000ull);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 0);
    fake.flushes = 0u;

    CHECK(den_ata_begin_flush(&request, &ata, &ident) == DEN_ATA_OK);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK_U64(fake.flushes, 1);
    CHECK_U64(fake.last_command, 0xe7u);
    return 0;
}

static int test_read_28_bit_drive_refuses_crossing_28_bit_line(void)
{
    struct den_ata_request request;

    setup();
    den_fake_ata_set_28bit_drive(&fake, 0x10000000ull);
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ident.lba48, 0);
    CHECK_U64(ident.sectors, 0x10000000ull);

    /* Last single sector below 2^28 succeeds on LBA28. */
    CHECK(den_ata_read(&ata, &ident, 0x0fffffffull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(fake.last_command, 0x20u);

    /* Multi-sector request starting below 2^28 but crossing 2^28 is refused
     * even if a bad ident claims sectors > DEN_ATA_LBA28_LIMIT without LBA48. */
    ident.sectors = 0x10000001ull;
    fake.accesses = 0u;
    CHECK(den_ata_begin(&request, &ata, &ident, 0x0fffffffull, 2u, buffer)
          == DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_PARAM);
    CHECK_U64(fake.accesses, 0);
    return 0;
}

static int test_standby_and_sleep(void)
{
    struct den_ata_request request;
    den_ata_status status;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);

    /* One-shot standby: bounded poll to completion, state and count set. */
    CHECK(den_ata_begin_standby(&ata, 1000ull) == DEN_OK);
    CHECK_U64(ata.sleeping, 1);
    CHECK_U64(ata.standby_count, 1);
    CHECK_U64(ata.power_since_us, 1000);
    CHECK_U64(fake.last_command, 0xe0u);
    CHECK_U64(fake.standbys, 1);

    /* The next read wakes transparently: sleeping clears as it is issued. */
    CHECK(den_ata_read(&ata, &ident, 0ull, 1u, buffer) == DEN_ATA_OK);
    CHECK_U64(ata.sleeping, 0);

    /* One-shot sleep, then a flush wakes. */
    CHECK(den_ata_begin_sleep(&ata, 2000ull) == DEN_OK);
    CHECK_U64(ata.sleeping, 1);
    CHECK_U64(ata.sleep_count, 1);
    CHECK_U64(fake.last_command, 0xe6u);
    CHECK_U64(fake.sleeps, 1);
    CHECK(den_ata_begin_flush(&request, &ata, &ident) == DEN_ATA_OK);
    CHECK_U64(ata.sleeping, 0);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);

    /* The request-driven forms complete through poll, counter per command. */
    CHECK(den_ata_begin_standby_request(&request, &ata, &ident) ==
          DEN_ATA_OK);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK_U64(ata.sleeping, 1);
    CHECK_U64(ata.standby_count, 2);

    CHECK(den_ata_begin_sleep_request(&request, &ata, &ident) == DEN_ATA_OK);
    do {
        status = den_ata_poll(&request, &ata);
    } while (status == DEN_ATA_BUSY);
    CHECK(status == DEN_ATA_OK);
    CHECK_U64(ata.sleeping, 1);
    CHECK_U64(ata.sleep_count, 2);

    /* A write wakes too. */
    CHECK(den_ata_begin_write(&request, &ata, &ident, 0ull, 1u, buffer) ==
          DEN_ATA_OK);
    CHECK_U64(ata.sleeping, 0);
    return 0;
}

static int test_power_refusals(void)
{
    struct den_ata_request request;
    struct den_ata zero;

    drive_4tb();
    CHECK(den_ata_identify(&ata, &ident) == DEN_ATA_OK);
    CHECK(den_ata_begin_standby(NULL, 0ull) == DEN_ERR_ARGUMENT);
    CHECK(den_ata_begin_sleep(NULL, 0ull) == DEN_ERR_ARGUMENT);
    memset(&zero, 0, sizeof(zero));
    CHECK(den_ata_begin_standby(&zero, 0ull) == DEN_ERR_ARGUMENT);
    CHECK(den_ata_begin_sleep_request(&request, &zero, &ident) ==
          DEN_ATA_PARAM);
    CHECK(den_ata_begin_standby_request(NULL, &ata, &ident) == DEN_ATA_PARAM);

    /* A drive that never becomes ready: §10.9's refusal, no state change. */
    fake.busy_stuck = 1u;
    CHECK(den_ata_begin_sleep(&ata, 0ull) == DEN_ERR_TIMEOUT);
    CHECK_U64(ata.sleeping, 0);
    CHECK_U64(ata.sleep_count, 0);
    return 0;
}

int main(void)
{
    static const struct storage_case cases[] = {
        { "identify", test_identify },
        { "identify: no drive", test_identify_no_drive },
        { "identify: atapi", test_identify_refuses_atapi },
        { "identify: deadline is a refusal", test_identify_deadline_is_refusal },
        { "identify: drive error", test_identify_error },
        { "identify: waits for a busy drive",
          test_identify_waits_for_a_busy_drive },
        { "identify: data without ready",
          test_identify_takes_data_without_ready },
        { "identify: the logical sector words",
          test_identify_reads_the_logical_sector_words },
        { "identify: a non-512-byte sector is refused",
          test_identify_refuses_a_non_512_byte_sector },
        { "identify: an invalid word 106 is ignored",
          test_identify_ignores_an_invalid_word_106 },
        { "identify: a declared zero sector is refused",
          test_identify_refuses_a_declared_zero_sector },
        { "identify: lba48 needs only word 83", test_lba48_needs_only_word_83 },
        { "identify: word 83 bit 13 is flush ext",
          test_identify_reads_the_flush_ext_bit },
        { "identify: the pre-command gate reads CSD, the polls DAD",
          test_identify_gates_on_csd_and_polls_dad },
        { "identify: parameters", test_identify_param },
        { "read: first sectors", test_read_first_sectors },
        { "read: above 2 TiB", test_read_above_two_tib },
        { "read: 256 sectors above 2 TiB", test_read_256_sectors_above_2_tib },
        { "read: crossing the 32-bit line", test_read_crosses_the_32_bit_line },
        { "read: lba48 register order", test_read_lba48_register_order },
        { "read: crosses the 28-bit line", test_read_crosses_the_28_bit_line },
        { "read: 256 sectors", test_read_256_sectors },
        { "read: outside the drive", test_read_outside_the_drive_touches_nothing },
        { "read: parameters", test_read_param },
        { "read: deadline is a refusal", test_read_deadline_is_refusal },
        { "read: drive error", test_read_error },
        { "read: 28-bit ceiling", test_read_28_bit_drive_refuses_above_its_ceiling },
        { "read: 4Kn refused", test_read_refuses_4kn },
        { "poll: one step at a time", test_poll_moves_one_step_at_a_time },
        { "poll: waits rather than spinning", test_poll_waits_rather_than_spinning },
        { "begin: outside the drive", test_begin_touches_nothing_outside_the_drive },
        { "begin: waits for a ready drive", test_begin_waits_for_a_ready_drive },
        { "a zeroed struct is a refused request", test_a_zeroed_struct_is_param },
        { "begin: a drive past the LBA48 ceiling is refused",
          test_begin_refuses_a_drive_past_lba48 },
        { "transfer: the start gate wants data, not ready",
          test_the_start_gate_wants_data_not_ready },
        { "transfer: the end gate wants ready again",
          test_the_end_gate_wants_ready_again },
        { "transfer: the shutdown after the last sector is waited",
          test_the_shutdown_after_the_last_sector_is_waited },
        { "transfer: polls DAD only", test_transfer_polls_dad_only },
        { "write: the bytes move the other way",
          test_write_moves_the_bytes_the_other_way },
        { "write: outside the drive touches nothing",
          test_write_refuses_outside_the_drive },
        { "write: deadline and drive error", test_write_deadline_and_error },
        { "flush: the drive is asked", test_flush_asks_the_drive },
        { "flush: the device register is zero",
          test_flush_zeroes_the_device_register },
        { "flush: 0xE7 when word 83 bit 13 is clear",
          test_flush_uses_e7_without_flush_ext },
        { "flush: 0xE7 on a 28-bit drive",
          test_flush_uses_e7_on_a_28_bit_drive },
        { "read: 28-bit drive refuses crossing 28-bit line",
          test_read_28_bit_drive_refuses_crossing_28_bit_line },
        { "power: standby and sleep, wake on next command",
          test_standby_and_sleep },
        { "power: refusals are named", test_power_refusals },
    };
    return storage_run("ata", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
