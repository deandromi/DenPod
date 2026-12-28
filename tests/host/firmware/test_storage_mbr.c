/* SPDX-License-Identifier: GPL-2.0-or-later */
/* test_storage_mbr.c — the MBR unit choice in den_storage_probe_mbr.
 *
 * The table's words may be 512-byte sectors (diskutil, README Step 2) or
 * 4 KiB blocks (Apple's own tables, the QEMU runner's fixture). The probe
 * reads the table both ways and exposes windows only from the reading whose
 * partitions validate, so these cases build one layout twice — once per
 * unit — over a sparse disk and require the same two windows from both.
 * The validators here are fakes at the probe's seam: they check the same
 * signatures the production ones check (DNB1 at a state base, 'H+'/version
 * at a music base +1024 or at its alternate), in a sparse page map instead
 * of through ATA. The production validators themselves are proven by the
 * state-log and HFS+ suites and, end to end, by the QEMU boot on both unit
 * images (tools/qemu/den_ipod_qemu.py --mbr-units).
 *
 * The disambiguation rule under test (den_storage.h): exactly one reading
 * validating exposes its windows; both validating with the same windows
 * exposes them; both validating differently, or neither, exposes nothing.
 * An entry past the drive disqualifies its whole reading (§9.2). The nested
 * MBR, GPT and raw-HFS+ fallbacks are exercised through their helpers over
 * the same sparse disk. GPT cases name IDENTIFY's logical unit explicitly.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fake_i2c.h"
#include "den_bootstate.h"
#include "den_hw.h"
#include "den_msc.h"
#include "den_pmu.h"
#include "den_records.h"
#include "den_state_log.h"
#include "den_storage.h"
#include "den_test.h"

/* The true layout, in 512-byte sectors: §9.2's 128 MiB boot, 64 MiB state,
 * then a 16 MiB music volume. The drive is made larger than every
 * block-shifted span, so in the cases below the wrong reading FITS — only
 * validation, never the fit check alone, can be what chooses. */
#define SECTOR_BYTES 512u
#define BOOT_START_SECTORS 2048u
#define BOOT_COUNT_SECTORS (128u * 1024u * 1024u / SECTOR_BYTES)
#define STATE_START_SECTORS (BOOT_START_SECTORS + BOOT_COUNT_SECTORS)
#define STATE_COUNT_SECTORS (64u * 1024u * 1024u / SECTOR_BYTES)
#define MUSIC_START_SECTORS (STATE_START_SECTORS + STATE_COUNT_SECTORS)
#define MUSIC_COUNT_SECTORS (16u * 1024u * 1024u / SECTOR_BYTES)
#define DRIVE_SECTORS ((uint64_t)8u * 1024u * 1024u * 1024u / SECTOR_BYTES) /* 8 GiB */

/* --- a sparse disk: only the sectors a validator reads exist ------------- */

#define MAX_PAGES 24u

struct test_page {
    uint64_t sector;
    uint8_t bytes[SECTOR_BYTES];
};

static struct test_page pages[MAX_PAGES];
static uint32_t page_count;

static struct test_page *page_at(uint64_t sector, int create)
{
    uint32_t i;

    for (i = 0u; i < page_count; ++i) {
        if (pages[i].sector == sector)
            return &pages[i];
    }
    if ((create == 0) || (page_count >= MAX_PAGES))
        return NULL;
    memset(&pages[page_count], 0, sizeof pages[page_count]);
    pages[page_count].sector = sector;
    return &pages[page_count++];
}

static void plant_state_bank(uint64_t sector)
{
    struct test_page *page = page_at(sector, 1);

    /* den_state_log.h's bank header as its first bytes present them:
     * magic "DNB1", version 1 (little-endian u16 at +4). */
    page->bytes[0] = 'D';
    page->bytes[1] = 'N';
    page->bytes[2] = 'B';
    page->bytes[3] = '1';
    page->bytes[4] = 1u;
    page->bytes[5] = 0u;
}

static void plant_music_header(uint64_t header_sector)
{
    struct test_page *page = page_at(header_sector, 1);

    /* An HFS+ volume header as den_hfs_volume reads it: 'H+', version 4,
     * big-endian. */
    page->bytes[0] = 'H';
    page->bytes[1] = '+';
    page->bytes[2] = 0u;
    page->bytes[3] = 4u;
}

/* The signatures at the layout's true bases: a state bank at its start, a
 * music header at start + 2 sectors (+1024 bytes). The true bases are the
 * same whichever unit the table is encoded in — encoding is the fixture's
 * choice, bases on the disk are not. */
static void plant_at_true_bases(void)
{
    plant_state_bank(STATE_START_SECTORS);
    plant_music_header(MUSIC_START_SECTORS + 2u);
}

/* The signatures at the bases a sector-encoded table's BLOCK reading would
 * name: true bases shifted left by DEN_MSC_BLOCK_SHIFT sectors. Only the
 * ambiguity case plants these, so both readings find signatures. */
static void plant_at_block_reading_of_sector_table(void)
{
    plant_state_bank((uint64_t)STATE_START_SECTORS << DEN_MSC_BLOCK_SHIFT);
    plant_music_header(((uint64_t)MUSIC_START_SECTORS
                        << DEN_MSC_BLOCK_SHIFT)
                       + 2u);
}

/* --- the fake validators, at the probe's seam ---------------------------- */

static int fake_state_valid(void *context, uint64_t base_bytes,
                            uint64_t length_bytes)
{
    struct test_page *page;

    (void)context;
    if (length_bytes < (uint64_t)DEN_STATE_PARTITION_BYTES)
        return 0;
    page = page_at(base_bytes / SECTOR_BYTES, 0);
    return (page != NULL) && (memcmp(page->bytes, "DNB1", 4u) == 0)
        && (page->bytes[4] == 1u) && (page->bytes[5] == 0u);
}

static int fake_music_header_at(uint64_t sector)
{
    struct test_page *page = page_at(sector, 0);

    return (page != NULL) && (page->bytes[0] == 'H')
        && (page->bytes[1] == '+') && (page->bytes[2] == 0u)
        && (page->bytes[3] == 4u);
}

static int fake_music_valid(void *context, uint64_t base_bytes,
                            uint64_t length_bytes)
{
    uint64_t base_sector = base_bytes / SECTOR_BYTES;

    (void)context;
    if (length_bytes < 2048u)
        return 0;
    if (fake_music_header_at(base_sector + 2u) != 0)
        return 1;
    return fake_music_header_at(base_sector
                                + ((length_bytes - 1024u) / SECTOR_BYTES));
}

/* The helpers' sector seam over the sparse disk: an unplanted sector is a
 * read refusal, a planted one copies out whole. */
static int fake_read_sector(void *context, uint64_t sector, uint8_t *out512)
{
    struct test_page *page;

    (void)context;
    page = page_at(sector, 0);
    if (page == NULL)
        return 0;
    memcpy(out512, page->bytes, SECTOR_BYTES);
    return 1;
}


/* --- fixture plumbing ----------------------------------------------------- */

static den_storage storage;
static den_storage_probe_io probe;
static uint8_t mbr[SECTOR_BYTES];

static void put_le32(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value & 0xFFu);
    at[1] = (uint8_t)((value >> 8) & 0xFFu);
    at[2] = (uint8_t)((value >> 16) & 0xFFu);
    at[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void put_le64(uint8_t *at, uint64_t value)
{
    put_le32(at, (uint32_t)(value & 0xFFFFFFFFu));
    put_le32(at + 4, (uint32_t)(value >> 32));
}

/* One layout, encoded in one unit: `shift` 0 writes the words as 512-byte
 * sectors (diskutil), DEN_MSC_BLOCK_SHIFT as 4 KiB blocks (Apple). */
static void build_mbr(uint32_t shift)
{
    static const struct {
        uint8_t type;
        uint32_t start;
        uint32_t count;
    } layout[3] = {
        { 0x0Bu, BOOT_START_SECTORS, BOOT_COUNT_SECTORS },
        { DEN_STORAGE_TYPE_STATE, STATE_START_SECTORS, STATE_COUNT_SECTORS },
        { DEN_STORAGE_TYPE_HFS, MUSIC_START_SECTORS, MUSIC_COUNT_SECTORS }
    };
    uint32_t i;

    memset(mbr, 0, sizeof mbr);
    memset(&storage, 0, sizeof storage);
    memset(&pages, 0, sizeof pages);
    page_count = 0u;
    storage.ident.sectors = DRIVE_SECTORS;
    storage.ident.sector_bytes = SECTOR_BYTES;

    for (i = 0u; i < 3u; ++i) {
        uint8_t *entry = &mbr[446u + (i * 16u)];

        entry[4] = layout[i].type;
        put_le32(&entry[8], layout[i].start >> shift);
        put_le32(&entry[12], layout[i].count >> shift);
    }
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    probe.context = NULL;
    probe.state_valid = fake_state_valid;
    probe.music_valid = fake_music_valid;
}

static int check_layout_windows(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(storage.have_state, 1u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, (uint64_t)MUSIC_START_SECTORS * SECTOR_BYTES);
    CHECK_EQ(length, (uint64_t)MUSIC_COUNT_SECTORS * SECTOR_BYTES);
    CHECK_EQ(den_storage_state_window(&storage, &base, &length), 1);
    CHECK_EQ(base, (uint64_t)STATE_START_SECTORS * SECTOR_BYTES);
    CHECK_EQ(length, (uint64_t)DEN_STATE_PARTITION_BYTES);
    return 0;
}

static int check_no_windows(void)
{
    uint64_t base = 0xFFFFu;
    uint64_t length = 0xFFFFu;

    CHECK_EQ(storage.have_music, 0u);
    CHECK_EQ(storage.have_state, 0u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 0);
    CHECK_EQ(den_storage_state_window(&storage, &base, &length), 0);
    return 0;
}

/* --- a fake drive for sleep/wake: the ATA port, the controller registers,
 *     the PMU rail and the millisecond clock, all as counters --------------- */

#define FAKE_SECTOR 7u
#define FAKE_DRIVE_SECTORS 100000u
/* The ATA clock gate's PWRCON word and its bit 5 (DEN_ATA_6G_CLOCK_GATE),
 * as den_clock.c spells them: a set bit is the gate masked off. */
#define FAKE_PWRCON_ADDR 0x3C500048u
#define FAKE_ATA_GATE_BIT (1u << 5)
/* The PMU's AUTOLDO register (den_board_6g_ata_power's rail), reg 0x1B. */
#define FAKE_PMU_AUTOENA 0x1Bu

enum {
    FAKE_MODE_NONE = 0,
    FAKE_MODE_READ,
    FAKE_MODE_WRITE,
    FAKE_MODE_IDENTIFY,
    FAKE_MODE_FLUSH_ERROR
};

static uint8_t fake_disk[SECTOR_BYTES];
static uint8_t fake_ident[SECTOR_BYTES];
static uint8_t fake_records[6u][SECTOR_BYTES];
static uint8_t fake_flush_error;
static uint32_t fake_now_ms;
static uint32_t fake_yield_count;
static uint32_t fake_mmio_writes;
static uint32_t fake_standby_cmds;
static uint32_t fake_flush_cmds;
static uint32_t fake_identify_cmds;
static uint32_t fake_read_cmds;
static uint32_t fake_write_cmds;
static uint32_t fake_mode;
static uint32_t fake_pos;         /* bytes moved in the current transfer */
static uint32_t fake_total;       /* bytes the current transfer will move */
static uint32_t fake_sector_pos;  /* bytes moved inside the current sector */
static uint32_t fake_cur_sector;
static uint32_t fake_count_reg;
static uint32_t fake_lba0;
static uint32_t fake_lba1;
static uint32_t fake_lba2;
static uint32_t fake_lba3;

/* A millisecond clock that ticks on every read: the controller bring-up's
 * waited-out delays and the ATA limits both terminate against it. */
static uint32_t fake_clock_ms(void *context)
{
    uint32_t *now = (uint32_t *)context;

    *now += 1u;
    return *now;
}

static void fake_yield(void *context)
{
    uint32_t *count = (uint32_t *)context;

    *count += 1u;
}

/* The controller's register file, as power_up reads it: PIO_READY always
 * armed. Writes are counted, not stored — the sequence is the claim. */
static uint32_t fake_mmio_read(void *context, uint32_t address)
{
    (void)context;
    if (address == 0x38700078u) /* DEN_ATA_6G_PIO_READY */
        return 0x00000002u;     /* DEN_ATA_6G_READY_ARM */
    return 0u;
}

static void fake_mmio_write(void *context, uint32_t address, uint32_t value)
{
    (void)context;
    (void)address;
    (void)value;
    fake_mmio_writes += 1u;
}

static uint32_t fake_captured_sector(void)
{
    return fake_lba0 | (fake_lba1 << 8) | (fake_lba2 << 16)
           | ((fake_lba3 & 0x0Fu) << 24);
}

static uint8_t *fake_sector_data(uint32_t sector)
{
    if (sector == FAKE_SECTOR)
        return fake_disk;
    if ((sector >= DEN_RECORDS_SECTOR)
        && (sector < (DEN_RECORDS_SECTOR + 6u)))
    {
        return fake_records[sector - DEN_RECORDS_SECTOR];
    }
    return NULL;
}

static void fake_advance_sector(void)
{
    fake_pos += 1u;
    fake_sector_pos += 1u;
    if (fake_sector_pos >= SECTOR_BYTES)
    {
        fake_sector_pos = 0u;
        fake_cur_sector += 1u;
    }
}

static uint8_t fake_in8(void *context, enum den_ata_reg reg)
{
    (void)context;
    if (reg == DEN_ATA_REG_DATA)
    {
        uint8_t byte = 0xFFu;

        if (fake_mode == FAKE_MODE_IDENTIFY)
        {
            byte = (fake_pos < SECTOR_BYTES) ? fake_ident[fake_pos] : 0u;
            fake_advance_sector();
        }
        else if (fake_mode == FAKE_MODE_READ)
        {
            uint8_t *data = fake_sector_data(fake_cur_sector);

            if ((data != NULL) && (fake_sector_pos < SECTOR_BYTES))
                byte = data[fake_sector_pos];
            else
                byte = 0u;
            fake_advance_sector();
        }
        return byte;
    }
    if ((reg == DEN_ATA_REG_STATUS) || (reg == DEN_ATA_REG_ALT_STATUS))
    {
        /* den_ata reads its status byte from ALT_STATUS (the read that does
         * not clear a pending interrupt); RDY alone when idle or done,
         * RDY|DRQ while data is moving. ERR with RDY fails only the flush
         * completion, after the promotion's state write has already landed. */
        if (fake_mode == FAKE_MODE_FLUSH_ERROR)
            return 0x41u;
        if ((fake_mode == FAKE_MODE_READ)
            || (fake_mode == FAKE_MODE_WRITE)
            || (fake_mode == FAKE_MODE_IDENTIFY))
        {
            return (fake_pos < fake_total) ? 0x48u : 0x40u;
        }
        return 0x40u;
    }
    return 0u;
}

static void fake_out8(void *context, enum den_ata_reg reg, uint8_t value)
{
    (void)context;
    if (reg == DEN_ATA_REG_DATA)
    {
        if (fake_mode == FAKE_MODE_WRITE)
        {
            uint8_t *data = fake_sector_data(fake_cur_sector);

            if ((data != NULL) && (fake_sector_pos < SECTOR_BYTES))
                data[fake_sector_pos] = value;
            fake_advance_sector();
        }
        return;
    }
    if (reg == DEN_ATA_REG_COUNT)
        fake_count_reg = value;
    else if (reg == DEN_ATA_REG_LBA0)
        fake_lba0 = value;
    else if (reg == DEN_ATA_REG_LBA1)
        fake_lba1 = value;
    else if (reg == DEN_ATA_REG_LBA2)
        fake_lba2 = value;
    else if (reg == DEN_ATA_REG_LBA3)
        fake_lba3 = value;
    else if (reg == DEN_ATA_REG_STATUS)
    {
        uint32_t sectors = (fake_count_reg == 0u) ? 256u : fake_count_reg;

        fake_pos = 0u;
        fake_sector_pos = 0u;
        fake_cur_sector = fake_captured_sector();
        if (value == 0xECu) /* IDENTIFY DEVICE */
        {
            fake_mode = FAKE_MODE_IDENTIFY;
            fake_total = SECTOR_BYTES;
            fake_identify_cmds += 1u;
        }
        else if ((value == 0x20u) || (value == 0x24u)) /* READ SECTORS (EXT) */
        {
            fake_mode = FAKE_MODE_READ;
            fake_total = sectors * SECTOR_BYTES;
            fake_read_cmds += 1u;
        }
        else if ((value == 0x30u) || (value == 0x34u)) /* WRITE SECTORS (EXT) */
        {
            fake_mode = FAKE_MODE_WRITE;
            fake_total = sectors * SECTOR_BYTES;
            fake_write_cmds += 1u;
        }
        else if (value == 0xE0u) /* STANDBY IMMEDIATE */
        {
            fake_mode = FAKE_MODE_NONE;
            fake_total = 0u;
            fake_standby_cmds += 1u;
        }
        else if ((value == 0xE7u) || (value == 0xEAu)) /* FLUSH CACHE (EXT) */
        {
            fake_mode = (fake_flush_error != 0u) ? FAKE_MODE_FLUSH_ERROR
                                                 : FAKE_MODE_NONE;
            fake_total = 0u;
            fake_flush_cmds += 1u;
        }
        else
        {
            fake_mode = FAKE_MODE_NONE;
            fake_total = 0u;
        }
    }
}

static void fake_settle(void *context)
{
    (void)context;
}

static den_storage sleep_storage;
static den_pmu sleep_pmu;

static int setup_sleep_storage(void)
{
    uint32_t i;
    uint64_t base = 0u;
    uint64_t length = 0u;

    memset(&sleep_storage, 0, sizeof sleep_storage);
    memset(fake_disk, 0, sizeof fake_disk);
    memset(fake_ident, 0, sizeof fake_ident);
    memset(fake_records, 0, sizeof fake_records);
    fake_flush_error = 0u;
    fake_now_ms = 0u;
    fake_yield_count = 0u;
    fake_mmio_writes = 0u;
    fake_standby_cmds = 0u;
    fake_flush_cmds = 0u;
    fake_identify_cmds = 0u;
    fake_read_cmds = 0u;
    fake_write_cmds = 0u;
    fake_mode = FAKE_MODE_NONE;
    fake_pos = 0u;
    fake_total = 0u;
    fake_sector_pos = 0u;
    fake_cur_sector = 0u;
    fake_count_reg = 0u;
    fake_lba0 = 0u;
    fake_lba1 = 0u;
    fake_lba2 = 0u;
    fake_lba3 = 0u;
    for (i = 0u; i < SECTOR_BYTES; ++i)
    {
        fake_disk[i] = (uint8_t)i;
    }
    /* IDENTIFY data: word 60/61 = the sector count (little-endian words,
     * so one LE32 at byte 120), everything else zero — 512-byte sectors,
     * no LBA48, per den_ata_parse_identify's defaults. */
    put_le32(&fake_ident[120], FAKE_DRIVE_SECTORS);

    fp_i2c_reset();
    CHECK_EQ(den_pmu_init(&sleep_pmu), DEN_OK);
    fp_i2c_set_register(FAKE_PMU_AUTOENA, 1u);

    sleep_storage.pmu = &sleep_pmu;
    sleep_storage.clock_ms = fake_clock_ms;
    sleep_storage.clock_ctx = &fake_now_ms;
    sleep_storage.ata_dev.mmio.read32 = fake_mmio_read;
    sleep_storage.ata_dev.mmio.write32 = fake_mmio_write;
    sleep_storage.ata_dev.mmio.context = NULL;
    sleep_storage.ata.port.context = NULL;
    sleep_storage.ata.port.in8 = fake_in8;
    sleep_storage.ata.port.out8 = fake_out8;
    sleep_storage.ata.port.settle = fake_settle;
    sleep_storage.ata.clock = fake_clock_ms;
    sleep_storage.ata.clock_context = &fake_now_ms;
    sleep_storage.ata.limit_ms = DEN_ATA_ANSWER_MS;
    sleep_storage.ident.sectors = FAKE_DRIVE_SECTORS;
    sleep_storage.ident.sector_bytes = 512u;
    sleep_storage.ident.lba48 = 0u;
    sleep_storage.open = 1u;
    sleep_storage.ready = 1u;
    sleep_storage.powered = 1u;
    /* Windows worth preserving across a rail-cut wake. */
    sleep_storage.music_base = 0x112233445566ull;
    sleep_storage.music_length = 0x7788u;
    sleep_storage.state_base = 0x99AABBu;
    sleep_storage.state_length = 0xCCDDEEu;
    sleep_storage.have_music = 1u;
    sleep_storage.have_state = 1u;

    den_storage_set_yield(&sleep_storage, fake_yield, &fake_yield_count);

    /* The ATA gate enabled (bit clear) before each case. */
    den_hw_write32(FAKE_PWRCON_ADDR, 0u);

    CHECK_EQ(den_storage_music_window(&sleep_storage, &base, &length), 1);
    CHECK_EQ(base, 0x112233445566ull);
    return 0;
}

static int fake_record_index(uint64_t sector, uint32_t *index)
{
    if ((sector < DEN_RECORDS_SECTOR)
        || (sector >= (DEN_RECORDS_SECTOR + 6u)))
    {
        return 0;
    }
    *index = (uint32_t)(sector - DEN_RECORDS_SECTOR);
    return 1;
}

static den_refusal fake_record_read_io(den_sector_io *self, uint64_t sector,
                                       uint32_t count, uint8_t *into)
{
    uint32_t i;

    (void)self;
    if ((into == NULL) || (count == 0u))
        return DEN_REFUSE_ARGUMENT;
    for (i = 0u; i < count; ++i)
    {
        uint64_t at = sector + i;
        uint32_t index;

        if ((at < sector) || (fake_record_index(at, &index) == 0))
            return DEN_REFUSE_RANGE;
        memcpy(into + (i * SECTOR_BYTES), fake_records[index], SECTOR_BYTES);
    }
    return DEN_REFUSE_NONE;
}

static den_refusal fake_record_write_io(den_sector_io *self, uint64_t sector,
                                        uint32_t count, const uint8_t *from)
{
    uint32_t i;

    (void)self;
    if ((from == NULL) || (count == 0u))
        return DEN_REFUSE_ARGUMENT;
    for (i = 0u; i < count; ++i)
    {
        uint64_t at = sector + i;
        uint32_t index;

        if ((at < sector) || (fake_record_index(at, &index) == 0))
            return DEN_REFUSE_RANGE;
        memcpy(fake_records[index], from + (i * SECTOR_BYTES), SECTOR_BYTES);
    }
    return DEN_REFUSE_NONE;
}

static void fake_record_io_init(den_sector_io *io)
{
    memset(io, 0, sizeof *io);
    io->read = fake_record_read_io;
    io->write = fake_record_write_io;
    io->sector_bytes = SECTOR_BYTES;
}

static int setup_trying_promotion_storage(void)
{
    den_sector_io io;
    den_boot_header header;
    den_boot_state state;
    den_boot_state next;
    den_boot_state_cache cache;

    if (setup_sleep_storage() != 0)
        return 1;
    fake_record_io_init(&io);
    memset(&header, 0, sizeof header);
    header.format_version = DEN_RECORD_FORMAT_VERSION;
    header.board_id = 1u;
    header.image_capacity = DEN_IMAGE_MAX_BYTES;
    CHECK_EQ(den_header_write(&io, &header), DEN_REFUSE_NONE);

    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&io, &state, &cache), DEN_REFUSE_NONE);
    next = state;
    next.active_slot = 0u;
    next.slot_state[0] = (uint16_t)DEN_SLOT_TRYING;
    next.slot_state[1] = (uint16_t)DEN_SLOT_EMPTY;
    next.attempts[0] = 1u;
    next.attempts[1] = 0u;
    CHECK_EQ(den_state_write(&io, &next, &state, &cache), DEN_REFUSE_NONE);
    return 0;
}

/* --- cases ---------------------------------------------------------------- */

/* The fallback promotion writes TRYING -> GOOD before flushing. A flush ERR
 * must reach the caller rather than being void-cast into a false success. */
static int case_fallback_promotion_propagates_flush_failure(void)
{
    den_sector_io io;
    den_boot_state state;
    den_boot_state_cache cache;

    if (setup_trying_promotion_storage() != 0)
        return 1;
    fake_flush_error = 1u;
    CHECK_EQ(den_storage_promote_active(&sleep_storage), DEN_ERR_STATE);
    CHECK_EQ(fake_flush_cmds, 1u);
    CHECK(fake_write_cmds > 0u);

    /* The error is specifically the following flush, not a failed state
     * write: the promoted record is present when read back through the seam. */
    fake_record_io_init(&io);
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);
    CHECK_EQ(den_state_read(&io, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(state.attempts[0], 0u);
    return 0;
}

/* The diskutil table: words in 512-byte sectors. The block reading of this
 * table also fits the drive (the fixture drive is large on purpose) but its
 * bases carry no signatures, so validation alone must choose sectors. */
static int case_sector_units_reach_music_and_state(void)
{
    build_mbr(0u);
    plant_at_true_bases();
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    return check_layout_windows();
}

/* The Apple table: the same layout in 4 KiB blocks. The sector reading of
 * this table fits too and points into the boot partition's zeros — no
 * signatures — so validation alone must choose blocks. */
static int case_block_units_reach_music_and_state(void)
{
    build_mbr(DEN_MSC_BLOCK_SHIFT);
    plant_at_true_bases();
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    return check_layout_windows();
}

/* No signatures anywhere: neither reading validates, and the table is
 * refused exactly as an absent one is — no windows. */
static int case_invalid_table_is_refused(void)
{
    build_mbr(0u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    return check_no_windows();
}

/* Signatures at BOTH readings' bases: each reading validates, they
 * disagree, and the probe must not silently pick one. Fail-closed. */
static int case_ambiguous_table_is_refused(void)
{
    build_mbr(0u);
    plant_at_true_bases();
    plant_at_block_reading_of_sector_table();
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    return check_no_windows();
}

/* The split table: state validates only under the sector reading, music
 * only under the block reading. Different validating readings expose no
 * windows at all (§9.2); music on one side does not break the tie. */
static int case_split_validation_is_refused(void)
{
    build_mbr(0u);
    plant_state_bank(STATE_START_SECTORS);
    plant_music_header(((uint64_t)MUSIC_START_SECTORS
                        << DEN_MSC_BLOCK_SHIFT)
                       + 2u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    return check_no_windows();
}

/* One kind validating is enough to choose the reading; the other kind,
 * unvalidated, is simply not exposed. Music alone, in block units. */
static int case_music_alone_chooses_the_reading(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    build_mbr(DEN_MSC_BLOCK_SHIFT);
    plant_music_header(MUSIC_START_SECTORS + 2u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(storage.have_state, 0u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, (uint64_t)MUSIC_START_SECTORS * SECTOR_BYTES);
    CHECK_EQ(den_storage_state_window(&storage, &base, &length), 0);
    return 0;
}

/* The alternate HFS+ header: the primary at +1024 is scribbled away and
 * only the copy 1024 bytes from the candidate's end answers, which is the
 * fallback den_hfs_volume itself accepts. The reading must still choose. */
static int case_alternate_music_header_validates(void)
{
    build_mbr(0u);
    plant_state_bank(STATE_START_SECTORS);
    plant_music_header(MUSIC_START_SECTORS + MUSIC_COUNT_SECTORS - 2u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    return check_layout_windows();
}

/* A recognised entry naming a span past the drive disqualifies the whole
 * reading, including the state window that otherwise validates beside it. */
static int case_past_the_drive_disqualifies_the_reading(void)
{
    build_mbr(0u);
    plant_at_true_bases();
    /* Music entry (index 2): a count that runs off the drive. */
    put_le32(&mbr[446u + (2u * 16u) + 12u], DRIVE_SECTORS);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    return check_no_windows();
}

/* An extra out-of-bounds 0xAF entry beside good ones poisons the complete
 * reading too; validators cannot rescue only the entries that fit. */
static int case_oob_entry_beside_good_ones(void)
{
    uint8_t *entry = &mbr[446u + (3u * 16u)];

    build_mbr(0u);
    plant_at_true_bases();
    entry[4] = DEN_STORAGE_TYPE_HFS;
    put_le32(&entry[8], (uint32_t)DRIVE_SECTORS);
    put_le32(&entry[12], 100u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    return check_no_windows();
}

/* Exact-end is different from past-end: a partition whose last byte is the
 * drive's last byte remains admissible, while one more sector is refused. */
static int case_exact_drive_end_is_not_past_the_drive(void)
{
    uint8_t *entry = &mbr[446u + (2u * 16u)];

    build_mbr(0u);
    plant_at_true_bases();
    storage.ident.sectors = MUSIC_START_SECTORS + MUSIC_COUNT_SECTORS;
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(storage.have_state, 1u);

    build_mbr(0u);
    plant_at_true_bases();
    storage.ident.sectors = MUSIC_START_SECTORS + MUSIC_COUNT_SECTORS;
    entry = &mbr[446u + (2u * 16u)];
    put_le32(&entry[12], (uint32_t)MUSIC_COUNT_SECTORS + 1u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    return check_no_windows();
}

/* Nested MBR: the outer 0xAF entry points at a sector that is itself a
 * partition table; the inner 0xAF entry (relative to the outer start)
 * carries the HFS+ header. */
static int case_nested_mbr_reaches_music(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;
    uint8_t *entry;
    struct test_page *nested;

    build_mbr(0u);
    memset(mbr, 0, sizeof mbr);
    entry = &mbr[446u];
    entry[4] = DEN_STORAGE_TYPE_HFS;
    put_le32(&entry[8], 1000u);     /* outer start, sectors */
    put_le32(&entry[12], 400000u);  /* outer count */
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    nested = page_at(1000u, 1);
    memset(nested->bytes, 0, SECTOR_BYTES);
    nested->bytes[446u + 4u] = DEN_STORAGE_TYPE_HFS;
    put_le32(&nested->bytes[446u + 8u], 2000u);
    put_le32(&nested->bytes[446u + 12u], 32768u);
    nested->bytes[510] = 0x55u;
    nested->bytes[511] = 0xAAu;
    plant_music_header(3002u); /* (1000 + 2000) + 2 */

    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 0);
    CHECK_EQ(den_storage_probe_nested_mbr(&storage, mbr, &probe,
                                          fake_read_sector, NULL),
             1);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, 3000u * SECTOR_BYTES);
    CHECK_EQ(length, 32768u * SECTOR_BYTES);
    return 0;
}

/* A bad inner entry after a good one still disqualifies the nested reading:
 * the probe may not return the good window before it has checked the table. */
static int case_nested_oob_disqualifies_the_reading(void)
{
    uint8_t *entry;
    struct test_page *nested;

    build_mbr(0u);
    memset(mbr, 0, sizeof mbr);
    entry = &mbr[446u];
    entry[4] = DEN_STORAGE_TYPE_HFS;
    put_le32(&entry[8], 1000u);
    put_le32(&entry[12], 400000u);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    nested = page_at(1000u, 1);
    memset(nested->bytes, 0, SECTOR_BYTES);
    nested->bytes[446u + 4u] = DEN_STORAGE_TYPE_HFS;
    put_le32(&nested->bytes[446u + 8u], 2000u);
    put_le32(&nested->bytes[446u + 12u], 32768u);
    nested->bytes[462u + 4u] = 0x83u;
    put_le32(&nested->bytes[462u + 8u], (uint32_t)DRIVE_SECTORS);
    put_le32(&nested->bytes[462u + 12u], 100u);
    nested->bytes[510] = 0x55u;
    nested->bytes[511] = 0xAAu;
    plant_music_header(3002u);

    CHECK_EQ(den_storage_probe_nested_mbr(&storage, mbr, &probe,
                                          fake_read_sector, NULL),
             0);
    CHECK_EQ(check_no_windows(), 0);

    put_le32(&nested->bytes[462u + 12u], 0u);
    CHECK_EQ(den_storage_probe_nested_mbr(&storage, mbr, &probe,
                                          fake_read_sector, NULL), 1);
    mbr[462u + 4u] = 0x83u;
    put_le32(&mbr[462u + 8u], (uint32_t)DRIVE_SECTORS);
    put_le32(&mbr[462u + 12u], 1u);
    CHECK_EQ(den_storage_probe_nested_mbr(&storage, mbr, &probe,
                                          fake_read_sector, NULL), 0);
    return check_no_windows();
}

/* GPT behind a protective 0xEE entry: header at LBA 1 (512-byte units),
 * an unused zero-GUID slot, then Apple's HFS+ GUID entry. Without the
 * protective entry the same disk is not probed as GPT at all. */
static int case_gpt_behind_protective_entry(void)
{
    static const uint8_t hfs_guid[16] = {
        0x00u, 0x53u, 0x46u, 0x48u, 0x00u, 0x00u, 0xAAu, 0x11u,
        0xAAu, 0x11u, 0x00u, 0x30u, 0x65u, 0x43u, 0xECu, 0xACu
    };
    uint64_t base = 0u;
    uint64_t length = 0u;
    struct test_page *header;
    struct test_page *entries;

    build_mbr(0u);
    memset(mbr, 0, sizeof mbr);
    mbr[446u + 4u] = 0x0Bu; /* not protective yet */
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    header = page_at(1u, 1);
    memset(header->bytes, 0, SECTOR_BYTES);
    memcpy(header->bytes, "EFI PART", 8u);
    put_le32(&header->bytes[12], 92u);   /* header size */
    put_le32(&header->bytes[16], 0xA5A55A5Au); /* HeaderCRC32, not MyLBA */
    put_le64(&header->bytes[24], 1u);    /* MyLBA (UEFI offset 24) */
    put_le64(&header->bytes[72], 2u);    /* entries LBA */
    put_le32(&header->bytes[80], 4u);    /* entry count */
    put_le32(&header->bytes[84], 128u);  /* entry size */

    entries = page_at(2u, 1);
    memset(entries->bytes, 0, SECTOR_BYTES);
    /* Slot 0 stays zero-GUID; slot 1 is the HFS+ partition. */
    memcpy(&entries->bytes[128], hfs_guid, 16u);
    put_le64(&entries->bytes[128 + 32], 50000u);
    put_le64(&entries->bytes[128 + 40], 50000u + 32767u);
    plant_music_header(50002u);
    storage.ident.sectors = 50000u + 32768u; /* last LBA is exactly in range */

    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    mbr[446u + 4u] = 0xEEu; /* protective */
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             1);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, 50000u * SECTOR_BYTES);
    CHECK_EQ(length, 32768u * SECTOR_BYTES);

    /* One sector beyond that exact end is refused, as are overflowing LBAs
     * and an entry array whose logical byte range wraps or leaves the drive. */
    put_le64(&entries->bytes[128 + 40], storage.ident.sectors);
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    CHECK_EQ(storage.have_music, 0u);
    put_le64(&entries->bytes[128 + 40], UINT64_MAX);
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    put_le64(&entries->bytes[128 + 40], 50000u + 32767u);
    put_le64(&header->bytes[72], UINT64_MAX);
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    put_le64(&header->bytes[72], 2u);
    storage.ident.sectors = UINT64_MAX;
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    return check_no_windows();
}

/* Native 4Kn: logical LBA 1 is callback sector 8, but MyLBA still names 1.
 * Logical partition LBAs and the entry array convert explicitly to the
 * callback's 512-byte sectors. MyLBA 8 and unknown logical units are refused
 * rather than treated as an alternate header location or a guessed unit. */
static int case_gpt_native_4kn_uses_explicit_logical_units(void)
{
    static const uint8_t hfs_guid[16] = {
        0x00u, 0x53u, 0x46u, 0x48u, 0x00u, 0x00u, 0xAAu, 0x11u,
        0xAAu, 0x11u, 0x00u, 0x30u, 0x65u, 0x43u, 0xECu, 0xACu
    };
    uint64_t base = 0u;
    uint64_t length = 0u;
    struct test_page *header;
    struct test_page *entries;

    build_mbr(0u);
    memset(mbr, 0, sizeof mbr);
    mbr[446u + 4u] = 0xEEu;
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;
    storage.ident.sector_bytes = 4096u;
    storage.ident.sectors = DRIVE_SECTORS / 8u;

    header = page_at(8u, 1);
    memset(header->bytes, 0, SECTOR_BYTES);
    memcpy(header->bytes, "EFI PART", 8u);
    put_le32(&header->bytes[12], 92u);
    put_le32(&header->bytes[16], 0x5A5AA5A5u);
    put_le64(&header->bytes[24], 8u); /* wrong: MyLBA is logical, not physical */
    put_le64(&header->bytes[72], 2u); /* logical entries LBA -> sector 16 */
    put_le32(&header->bytes[80], 4u);
    put_le32(&header->bytes[84], 128u);

    entries = page_at(16u, 1);
    memset(entries->bytes, 0, SECTOR_BYTES);
    memcpy(&entries->bytes[128], hfs_guid, 16u);
    put_le64(&entries->bytes[128 + 32], 6250u);
    put_le64(&entries->bytes[128 + 40], 6250u + 4095u);
    plant_music_header(50002u); /* logical 6250 * 8 + 2 */

    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    storage.ident.sector_bytes = 1024u;
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    storage.ident.sector_bytes = 0u;
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);

    storage.ident.sector_bytes = 4096u;
    put_le64(&header->bytes[24], 1u);
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             1);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, 50000u * SECTOR_BYTES);
    CHECK_EQ(length, 32768u * SECTOR_BYTES);
    return 0;
}

/* A 248-byte entry is valid UEFI (>=128, multiple of eight), not a power of
 * two. Slot 2 starts at byte 496, so its 48-byte prefix crosses the 512-byte
 * callback boundary and must be assembled from sectors 2 and 3. */
static int case_gpt_entry_prefix_crosses_callback_sector(void)
{
    static const uint8_t hfs_guid[16] = {
        0x00u, 0x53u, 0x46u, 0x48u, 0x00u, 0x00u, 0xAAu, 0x11u,
        0xAAu, 0x11u, 0x00u, 0x30u, 0x65u, 0x43u, 0xECu, 0xACu
    };
    uint8_t entry[48];
    uint64_t base = 0u;
    uint64_t length = 0u;
    struct test_page *header;
    struct test_page *entries[2];
    uint32_t i;

    build_mbr(0u);
    memset(mbr, 0, sizeof mbr);
    mbr[446u + 4u] = 0xEEu;
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    header = page_at(1u, 1);
    memset(header->bytes, 0, SECTOR_BYTES);
    memcpy(header->bytes, "EFI PART", 8u);
    put_le32(&header->bytes[12], 92u);
    put_le64(&header->bytes[24], 1u);
    put_le64(&header->bytes[72], 2u);
    put_le32(&header->bytes[80], 4u);
    put_le32(&header->bytes[84], 248u);
    entries[0] = page_at(2u, 1);
    entries[1] = page_at(3u, 1);
    memset(entries[0]->bytes, 0, SECTOR_BYTES);
    memset(entries[1]->bytes, 0, SECTOR_BYTES);

    memset(entry, 0, sizeof entry);
    memcpy(entry, hfs_guid, 16u);
    put_le64(&entry[32], 50000u);
    put_le64(&entry[40], 50000u + 32767u);
    for (i = 0u; i < (uint32_t)sizeof entry; ++i)
    {
        uint32_t at = 496u + i;

        if (at < SECTOR_BYTES)
            entries[0]->bytes[at] = entry[i];
        else
            entries[1]->bytes[at - SECTOR_BYTES] = entry[i];
    }
    plant_music_header(50002u);

    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             1);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, 50000u * SECTOR_BYTES);
    CHECK_EQ(length, 32768u * SECTOR_BYTES);

    storage.have_music = 0u;
    put_le32(&header->bytes[84], 129u); /* not a multiple of eight */
    CHECK_EQ(den_storage_probe_gpt(&storage, mbr, &probe, fake_read_sector,
                                   NULL),
             0);
    return 0;
}

/* Raw HFS+ superfloppy: the header answers at sector 0 + 1024, so the
 * whole drive is the music window; absent that, nothing is exposed. */
static int case_raw_hfs_at_sector_zero(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    build_mbr(0u);
    CHECK_EQ(den_storage_probe_raw_hfs(&storage, &probe), 0);
    CHECK_EQ(storage.have_music, 0u);

    plant_music_header(2u);
    CHECK_EQ(den_storage_probe_raw_hfs(&storage, &probe), 1);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, 0u);
    CHECK_EQ(length, DRIVE_SECTORS * SECTOR_BYTES);
    page_at(2u, 0)->bytes[0] = 0u;
    CHECK_EQ(den_storage_probe_raw_hfs(&storage, &probe), 0);
    return check_no_windows();
}

static int case_final_windows_protect_music_sectors(void)
{
    build_mbr(0u);
    storage.have_music = 1u;
    storage.music_base = 8u * SECTOR_BYTES;
    storage.music_length = SECTOR_BYTES + 1u;
    storage.have_state = 1u;
    storage.state_base = 10u * SECTOR_BYTES;
    storage.state_length = SECTOR_BYTES;
    den_storage_validate_windows(&storage);
    CHECK_EQ(storage.have_state, 1u);

    storage.state_base = storage.music_base + storage.music_length;
    den_storage_validate_windows(&storage);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(storage.have_state, 0u);
    CHECK_EQ(storage.state_length, SECTOR_BYTES); /* still reserved for update */

    storage.have_state = 1u;
    storage.state_base = 10u * SECTOR_BYTES;
    storage.state_length = SECTOR_BYTES;
    storage.music_length = DRIVE_SECTORS * SECTOR_BYTES;
    den_storage_validate_windows(&storage);
    return check_no_windows();
}

static int case_sleep_cuts_rail_and_wake_restores(void)
{
    uint32_t yields_before;
    uint64_t base = 0u;
    uint64_t length = 0u;

    if (setup_sleep_storage() != 0)
        return 1;

    CHECK_EQ(den_storage_sleep(&sleep_storage, 1u), DEN_OK);
    CHECK_EQ(sleep_storage.disk_sleeping, 1u);
    CHECK_EQ(sleep_storage.rail_cut, 1u);
    CHECK_EQ(sleep_storage.sleep_count, 1u);
    /* Flushed first, then STANDBY IMMEDIATE reached the drive. */
    CHECK(fake_flush_cmds >= 1u);
    CHECK_EQ(fake_standby_cmds, 1u);
    /* The controller clock is gated and the rail is off. */
    CHECK((den_hw_read32(FAKE_PWRCON_ADDR) & FAKE_ATA_GATE_BIT) != 0u);
    CHECK_EQ(fp_i2c_register(FAKE_PMU_AUTOENA), 0u);

    /* Asleep is asleep: a second sleep changes nothing. */
    CHECK_EQ(den_storage_sleep(&sleep_storage, 1u), DEN_OK);
    CHECK_EQ(sleep_storage.sleep_count, 1u);
    CHECK_EQ(fake_standby_cmds, 1u);

    yields_before = fake_yield_count;
    CHECK_EQ(den_storage_wake(&sleep_storage), DEN_OK);
    CHECK_EQ(sleep_storage.disk_sleeping, 0u);
    CHECK_EQ(sleep_storage.rail_cut, 0u);
    CHECK_EQ(sleep_storage.wake_count, 1u);
    /* Rail back on, clock gate re-opened by the controller bring-up, and a
     * cut rail means the drive was re-identified. */
    CHECK_EQ(fp_i2c_register(FAKE_PMU_AUTOENA), 1u);
    CHECK_EQ(den_hw_read32(FAKE_PWRCON_ADDR) & FAKE_ATA_GATE_BIT, 0u);
    CHECK_EQ(fake_identify_cmds, 1u);
    /* The settle yielded between its slices, so audio kept its turns. */
    CHECK(fake_yield_count - yields_before >= DEN_STORAGE_RAIL_SETTLE_CHUNKS);
    /* The partition windows survived the round trip untouched. */
    CHECK_EQ(den_storage_music_window(&sleep_storage, &base, &length), 1);
    CHECK_EQ(base, 0x112233445566ull);
    CHECK_EQ(length, 0x7788u);
    CHECK_EQ(den_storage_state_window(&sleep_storage, &base, &length), 1);
    CHECK_EQ(base, 0x99AABBu);
    CHECK_EQ(length, 0xCCDDEEu);

    /* Awake is awake: a second wake is a no-op. */
    CHECK_EQ(den_storage_wake(&sleep_storage), DEN_OK);
    CHECK_EQ(sleep_storage.wake_count, 1u);
    return 0;
}

static int case_sleep_without_rail_wakes_on_flush(void)
{
    uint32_t flushes_before;

    if (setup_sleep_storage() != 0)
        return 1;

    CHECK_EQ(den_storage_sleep(&sleep_storage, 0u), DEN_OK);
    CHECK_EQ(sleep_storage.disk_sleeping, 1u);
    CHECK_EQ(sleep_storage.rail_cut, 0u);
    CHECK_EQ(fp_i2c_register(FAKE_PMU_AUTOENA), 1u); /* rail never cut */
    CHECK((den_hw_read32(FAKE_PWRCON_ADDR) & FAKE_ATA_GATE_BIT) != 0u);

    flushes_before = fake_flush_cmds;
    CHECK_EQ(den_storage_flush_media(&sleep_storage), DEN_OK);
    CHECK_EQ(sleep_storage.disk_sleeping, 0u);
    CHECK_EQ(sleep_storage.wake_count, 1u);
    CHECK(fake_flush_cmds > flushes_before);
    /* No rail was cut, so no re-identify was needed on the way back. */
    CHECK_EQ(fake_identify_cmds, 0u);
    CHECK_EQ(den_hw_read32(FAKE_PWRCON_ADDR) & FAKE_ATA_GATE_BIT, 0u);
    return 0;
}

static int case_read_write_wake_transparently(void)
{
    uint8_t buffer[SECTOR_BYTES];
    uint8_t written[SECTOR_BYTES];
    uint32_t yields_before;
    uint32_t i;

    if (setup_sleep_storage() != 0)
        return 1;

    /* Read: asleep, the call wakes the drive and serves the sector. */
    CHECK_EQ(den_storage_sleep(&sleep_storage, 0u), DEN_OK);
    memset(buffer, 0, sizeof buffer);
    yields_before = fake_yield_count;
    CHECK_EQ(den_storage_read(&sleep_storage, FAKE_SECTOR, 1u, buffer),
             DEN_OK);
    CHECK_EQ(sleep_storage.disk_sleeping, 0u);
    CHECK_EQ(sleep_storage.wake_count, 1u);
    for (i = 0u; i < SECTOR_BYTES; ++i)
    {
        CHECK_EQ(buffer[i], (uint8_t)i);
    }
    /* The yield ran between the transfer's polls. */
    CHECK(fake_yield_count > yields_before);

    /* Write: asleep again, the call wakes it and the bytes land. */
    for (i = 0u; i < SECTOR_BYTES; ++i)
    {
        written[i] = (uint8_t)(0xA5u ^ i);
    }
    CHECK_EQ(den_storage_sleep(&sleep_storage, 0u), DEN_OK);
    CHECK_EQ(sleep_storage.sleep_count, 2u);
    CHECK_EQ(den_storage_write(&sleep_storage, FAKE_SECTOR, 1u, written),
             DEN_OK);
    CHECK_EQ(sleep_storage.wake_count, 2u);
    CHECK_EQ(fake_write_cmds, 1u);

    memset(buffer, 0, sizeof buffer);
    CHECK_EQ(den_storage_read(&sleep_storage, FAKE_SECTOR, 1u, buffer),
             DEN_OK);
    for (i = 0u; i < SECTOR_BYTES; ++i)
    {
        CHECK_EQ(buffer[i], written[i]);
    }

    /* An out-of-range read is refused before any wake: still asleep. */
    CHECK_EQ(den_storage_sleep(&sleep_storage, 0u), DEN_OK);
    CHECK_EQ(den_storage_read(&sleep_storage, FAKE_DRIVE_SECTORS, 1u, buffer),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(sleep_storage.disk_sleeping, 1u);
    CHECK_EQ(sleep_storage.wake_count, 2u);
    return 0;
}

static int case_sleep_refusals_and_release(void)
{
    den_storage closed;

    if (setup_sleep_storage() != 0)
        return 1;

    CHECK_EQ(den_storage_sleep(NULL, 1u), DEN_ERR_ARGUMENT);
    CHECK_EQ(den_storage_wake(NULL), DEN_ERR_ARGUMENT);
    den_storage_set_yield(NULL, fake_yield, &fake_yield_count);

    memset(&closed, 0, sizeof closed);
    CHECK_EQ(den_storage_sleep(&closed, 0u), DEN_ERR_STATE);
    CHECK_EQ(den_storage_wake(&closed), DEN_ERR_STATE);

    /* Release while asleep does not wake the drive to say goodbye, cuts
     * the rail it owns, and zeroes the sleep state with the hardware. */
    CHECK_EQ(den_storage_sleep(&sleep_storage, 1u), DEN_OK);
    den_storage_release(&sleep_storage);
    CHECK_EQ(sleep_storage.open, 0u);
    CHECK_EQ(sleep_storage.disk_sleeping, 0u);
    CHECK_EQ(sleep_storage.rail_cut, 0u);
    CHECK_EQ(sleep_storage.sleep_count, 0u);
    CHECK_EQ(sleep_storage.wake_count, 0u);
    CHECK(sleep_storage.yield_fn == NULL);
    CHECK_EQ(fake_identify_cmds, 0u);
    CHECK_EQ(fp_i2c_register(FAKE_PMU_AUTOENA), 0u);
    return 0;
}

int main(void)
{
    static const struct den_test_case cases[] = {
        { "512-byte-sector units reach music and state",
          case_sector_units_reach_music_and_state },
        { "4 KiB-block units reach music and state",
          case_block_units_reach_music_and_state },
        { "an invalid table is refused",
          case_invalid_table_is_refused },
        { "a table validating under both readings is refused",
          case_ambiguous_table_is_refused },
        { "split validating readings are refused",
          case_split_validation_is_refused },
        { "music alone chooses the reading, state stays closed",
          case_music_alone_chooses_the_reading },
        { "the alternate HFS+ header validates its reading",
          case_alternate_music_header_validates },
        { "a span past the drive disqualifies the whole reading",
          case_past_the_drive_disqualifies_the_reading },
        { "an out-of-bounds entry beside good ones poisons the reading",
          case_oob_entry_beside_good_ones },
        { "exact drive end is accepted but one sector past is refused",
          case_exact_drive_end_is_not_past_the_drive },
        { "a nested MBR reaches the music volume",
          case_nested_mbr_reaches_music },
        { "a nested out-of-bounds entry poisons the whole reading",
          case_nested_oob_disqualifies_the_reading },
        { "GPT behind a protective entry and exact/overflow boundaries",
          case_gpt_behind_protective_entry },
        { "native-4Kn GPT uses explicit logical units",
          case_gpt_native_4kn_uses_explicit_logical_units },
        { "a GPT entry prefix crosses a callback sector",
          case_gpt_entry_prefix_crosses_callback_sector },
        { "final state and music windows occupy disjoint ATA sectors",
          case_final_windows_protect_music_sectors },
        { "raw HFS+ at sector 0 and failed reprobe", case_raw_hfs_at_sector_zero },
        { "fallback promotion returns a flush failure",
          case_fallback_promotion_propagates_flush_failure },
        { "sleep flushes, stands by, gates the clock and cuts the rail; wake restores",
          case_sleep_cuts_rail_and_wake_restores },
        { "a flush wakes a rail-kept sleep without re-identifying",
          case_sleep_without_rail_wakes_on_flush },
        { "read and write wake transparently and yield between polls",
          case_read_write_wake_transparently },
        { "sleep/wake refusals and release while asleep",
          case_sleep_refusals_and_release }
    };

    return den_test_run("storage_mbr", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
