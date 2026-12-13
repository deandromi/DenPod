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
 * exposes them; both validating differently exposes the reading that found
 * music (or nothing, when both found different music); neither exposes
 * nothing. An entry past the drive disqualifies only itself. The nested
 * MBR, GPT and raw-HFS+ fallbacks are exercised through their helpers over
 * the same sparse disk.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_msc.h"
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

/* --- cases ---------------------------------------------------------------- */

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
 * only under the block reading. Both readings validate differently, but
 * only one found music — exposing that music window beats exposing
 * nothing, so the reading with music is chosen whole (and state, which
 * only the other reading saw, is not assembled in from it). */
static int case_split_validation_prefers_music(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    build_mbr(0u);
    plant_state_bank(STATE_START_SECTORS);
    plant_music_header(((uint64_t)MUSIC_START_SECTORS
                        << DEN_MSC_BLOCK_SHIFT)
                       + 2u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    CHECK_EQ(storage.have_music, 1u);
    CHECK_EQ(storage.have_state, 0u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 1);
    CHECK_EQ(base, ((uint64_t)MUSIC_START_SECTORS << DEN_MSC_BLOCK_SHIFT)
                       * SECTOR_BYTES);
    CHECK_EQ(length, ((uint64_t)MUSIC_COUNT_SECTORS << DEN_MSC_BLOCK_SHIFT)
                         * SECTOR_BYTES);
    CHECK_EQ(den_storage_state_window(&storage, &base, &length), 0);
    return 0;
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

/* A recognised entry naming a span past the drive disqualifies only that
 * entry: this table's music entry runs off the end (in sectors), so music
 * is not exposed — but the state entry of the same reading still
 * validates and is exposed, instead of the whole table being refused. */
static int case_past_the_drive_skips_only_that_entry(void)
{
    uint64_t base = 0u;
    uint64_t length = 0u;

    build_mbr(0u);
    plant_at_true_bases();
    /* Music entry (index 2): a count that runs off the drive. */
    put_le32(&mbr[446u + (2u * 16u) + 12u], DRIVE_SECTORS);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    CHECK_EQ(storage.have_music, 0u);
    CHECK_EQ(storage.have_state, 1u);
    CHECK_EQ(den_storage_music_window(&storage, &base, &length), 0);
    CHECK_EQ(den_storage_state_window(&storage, &base, &length), 1);
    CHECK_EQ(base, (uint64_t)STATE_START_SECTORS * SECTOR_BYTES);
    return 0;
}

/* An extra out-of-bounds 0xAF entry beside a good one must not poison the
 * reading: the good music and state windows are still exposed. */
static int case_oob_entry_beside_good_ones(void)
{
    uint8_t *entry = &mbr[446u + (3u * 16u)];

    build_mbr(0u);
    plant_at_true_bases();
    entry[4] = DEN_STORAGE_TYPE_HFS;
    put_le32(&entry[8], (uint32_t)DRIVE_SECTORS);
    put_le32(&entry[12], 100u);
    CHECK_EQ(den_storage_probe_mbr(&storage, mbr, &probe), 1);
    return check_layout_windows();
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
    put_le64(&header->bytes[16], 1u);    /* MyLBA */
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
        { "a table validating split prefers the music reading",
          case_split_validation_prefers_music },
        { "music alone chooses the reading, state stays closed",
          case_music_alone_chooses_the_reading },
        { "the alternate HFS+ header validates its reading",
          case_alternate_music_header_validates },
        { "a span past the drive skips only that entry",
          case_past_the_drive_skips_only_that_entry },
        { "an out-of-bounds entry beside good ones",
          case_oob_entry_beside_good_ones },
        { "a nested MBR reaches the music volume",
          case_nested_mbr_reaches_music },
        { "GPT behind a protective entry", case_gpt_behind_protective_entry },
        { "raw HFS+ at sector 0", case_raw_hfs_at_sector_zero }
    };

    return den_test_run("storage_mbr", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
