/* Host suite: the record wire layout, and the two writes that refuse.
 *
 * The offsets in den_records.h are a contract with the companion (§9.1, §7.3), so
 * the numbers are asserted here rather than trusted: a field that moves is a record
 * the other writer no longer produces. The signing block is checked against the same
 * table, because the companion signs exactly those bytes.
 *
 * The header and the state each have a write that must refuse what the read refuses.
 * A record this module would not read is not a record it should write, and the
 * refusal is the proof: a test that only reads back its own writer proves the writer
 * agrees with itself.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "den_records.h"
#include "den_test.h"

#define DISK_SECTORS (DEN_RECORDS_SECTOR + 300u)

struct ram_disk {
    den_sector_io io;           /* first member: see den_sector_io.h */
    uint8_t *bytes;
    uint32_t sectors;
    uint32_t writes;
    uint32_t fail_next;
};

static den_refusal ram_read(den_sector_io *self, uint64_t sector, uint32_t count,
                            uint8_t *into)
{
    struct ram_disk *disk = (struct ram_disk *)self;
    uint32_t i;

    if ((into == 0) || (count == 0u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if ((sector + count) > disk->sectors) {
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < count * DEN_SECTOR_BYTES; i++) {
        into[i] = disk->bytes[(sector * DEN_SECTOR_BYTES) + i];
    }
    return DEN_REFUSE_NONE;
}

static den_refusal ram_write(den_sector_io *self, uint64_t sector, uint32_t count,
                             const uint8_t *from)
{
    struct ram_disk *disk = (struct ram_disk *)self;
    uint32_t i;

    if ((from == 0) || (count == 0u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if ((sector + count) > disk->sectors) {
        return DEN_REFUSE_IO;
    }
    if (disk->fail_next != 0u) {
        disk->fail_next -= 1u;
        return DEN_REFUSE_IO;
    }
    for (i = 0u; i < count * DEN_SECTOR_BYTES; i++) {
        disk->bytes[(sector * DEN_SECTOR_BYTES) + i] = from[i];
    }
    disk->writes += 1u;
    return DEN_REFUSE_NONE;
}

static uint8_t g_bytes[DISK_SECTORS * DEN_SECTOR_BYTES];
static struct ram_disk g_disk;

static void disk_reset(void)
{
    memset(g_bytes, 0, sizeof g_bytes);
    memset(&g_disk, 0, sizeof g_disk);
    g_disk.io.read = ram_read;
    g_disk.io.write = ram_write;
    g_disk.io.sector_bytes = DEN_SECTOR_BYTES;
    g_disk.bytes = g_bytes;
    g_disk.sectors = DISK_SECTORS;
}

static uint16_t get_u16(const uint8_t *block, uint32_t at)
{
    return (uint16_t)((uint16_t)block[at] | ((uint16_t)block[at + 1u] << 8));
}

static uint32_t get_u32(const uint8_t *block, uint32_t at)
{
    return (uint32_t)get_u16(block, at) | ((uint32_t)get_u16(block, at + 2u) << 16);
}

static uint64_t get_u64(const uint8_t *block, uint32_t at)
{
    return (uint64_t)get_u32(block, at) | ((uint64_t)get_u32(block, at + 4u) << 32);
}

/* The table in den_records.h, value by value. If a number here and a number in the
 * header disagree, one of them is a record the other writer cannot read. */
static int case_wire_table(void)
{
    CHECK_EQ(DEN_SEC_HEADER, 0u);
    CHECK_EQ(DEN_SEC_MANIFEST0, 1u);
    CHECK_EQ(DEN_SEC_MANIFEST1, 2u);
    CHECK_EQ(DEN_SEC_STATE0, 3u);
    CHECK_EQ(DEN_SEC_STATE1, 4u);
    CHECK_EQ(DEN_SEC_IMAGE0, 256u);
    CHECK_EQ(DEN_SEC_IMAGE1, 16640u);

    CHECK_EQ(DEN_RECORD_MAGIC_AT, 0u);
    CHECK_EQ(DEN_RECORD_VERSION_AT, 8u);
    CHECK_EQ(DEN_RECORD_CRC_AT, 508u);

    CHECK_EQ(DEN_HEADER_BOARD_AT, 12u);
    CHECK_EQ(DEN_HEADER_FLAGS_AT, 16u);
    CHECK_EQ(DEN_HEADER_APPLE_CHECKSUM_AT, 20u);
    CHECK_EQ(DEN_HEADER_APPLE_SECTOR_AT, 24u);
    CHECK_EQ(DEN_HEADER_APPLE_BYTES_AT, 32u);
    CHECK_EQ(DEN_HEADER_CAPACITY_AT, 36u);

    CHECK_EQ(DEN_MANIFEST_SLOT_AT, 10u);
    CHECK_EQ(DEN_MANIFEST_BOARD_AT, 12u);
    CHECK_EQ(DEN_MANIFEST_LOAD_AT, 16u);
    CHECK_EQ(DEN_MANIFEST_LENGTH_AT, 20u);
    CHECK_EQ(DEN_MANIFEST_IMAGE_SECTOR_AT, 24u);
    CHECK_EQ(DEN_MANIFEST_KEY_ID_AT, 32u);
    CHECK_EQ(DEN_MANIFEST_SHA256_AT, 36u);
    CHECK_EQ(DEN_MANIFEST_SIGNATURE_AT, 68u);

    CHECK_EQ(DEN_STATE_GENERATION_AT, 12u);
    CHECK_EQ(DEN_STATE_ACTIVE_AT, 16u);
    CHECK_EQ(DEN_STATE_SLOT_STATE_AT, 20u);
    CHECK_EQ(DEN_STATE_ATTEMPTS_AT, 24u);
    CHECK_EQ(DEN_STATE_REASON_AT, 28u);
    return 0;
}

/* signing_bytes is built from the published table, so this checks the function and
 * the table in one place: every field where the table says, the signature and CRC
 * zero, and the padding between them zero. */
static int case_signing_bytes(void)
{
    den_manifest manifest;
    uint8_t block[DEN_SECTOR_BYTES];
    uint32_t i;

    memset(&manifest, 0, sizeof manifest);
    manifest.slot = 1u;
    manifest.board_id = 0xA1B2C3D4u;
    manifest.load_address = 0x08000000u;
    manifest.image_length = 0x00001234u;
    manifest.image_sector = 0x0000000123456789u;
    manifest.key_id = 0x64B1u;
    for (i = 0u; i < 32u; i++) {
        manifest.image_sha256[i] = (uint8_t)i;
    }
    for (i = 0u; i < 64u; i++) {
        manifest.signature[i] = 0xAAu;         /* must not reach the signing bytes */
    }
    manifest.crc32c = 0xDEADBEEFu;              /* nor may this */

    den_manifest_signing_bytes(&manifest, block);

    CHECK(memcmp(block, DEN_MANIFEST_MAGIC, 8u) == 0);
    CHECK_EQ(get_u16(block, DEN_RECORD_VERSION_AT), DEN_RECORD_FORMAT_VERSION);
    CHECK_EQ(get_u16(block, DEN_MANIFEST_SLOT_AT), 1u);
    CHECK_EQ(get_u32(block, DEN_MANIFEST_BOARD_AT), 0xA1B2C3D4u);
    CHECK_EQ(get_u32(block, DEN_MANIFEST_LOAD_AT), 0x08000000u);
    CHECK_EQ(get_u32(block, DEN_MANIFEST_LENGTH_AT), 0x00001234u);
    CHECK_EQ(get_u64(block, DEN_MANIFEST_IMAGE_SECTOR_AT), 0x0000000123456789u);
    CHECK_EQ(get_u16(block, DEN_MANIFEST_KEY_ID_AT), 0x64B1u);
    for (i = 0u; i < 32u; i++) {
        CHECK_EQ(block[DEN_MANIFEST_SHA256_AT + i], (uint8_t)i);
    }
    for (i = 0u; i < 64u; i++) {
        CHECK_EQ(block[DEN_MANIFEST_SIGNATURE_AT + i], 0u);
    }
    for (i = 0u; i < 4u; i++) {
        CHECK_EQ(block[DEN_RECORD_CRC_AT + i], 0u);
    }
    /* The padding after the signature is written as zero, not left as stack. */
    for (i = DEN_MANIFEST_SIGNATURE_AT + 64u; i < DEN_RECORD_CRC_AT; i++) {
        CHECK_EQ(block[i], 0u);
    }
    return 0;
}

/* A header for another slot size is refused by read; write must refuse to make one.
 * Before this was true, the two disagreed and the writer could produce a record its
 * own reader would reject. */
static int case_header_capacity(void)
{
    den_boot_header header;
    den_boot_header read_back;

    disk_reset();
    memset(&header, 0, sizeof header);
    header.format_version = DEN_RECORD_FORMAT_VERSION;
    header.board_id = 1u;

    header.image_capacity = 4096u;
    CHECK_EQ(den_header_write(&g_disk.io, &header), DEN_REFUSE_RANGE);
    CHECK_EQ(g_disk.writes, 0u);

    header.image_capacity = DEN_IMAGE_MAX_BYTES;
    CHECK_EQ(den_header_write(&g_disk.io, &header), DEN_REFUSE_NONE);
    CHECK_EQ(den_header_read(&g_disk.io, &read_back), DEN_REFUSE_NONE);
    CHECK_EQ(read_back.image_capacity, DEN_IMAGE_MAX_BYTES);
    CHECK_EQ(read_back.board_id, 1u);
    return 0;
}

/* The two copies alternate, and the newer wins. This is §14.8 case 2 at the record
 * layer: the previous state is always the one left untouched by the next write. */
static int case_state_two_copies(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_state next;
    den_boot_state read_back;
    den_boot_state_cache read_cache;

    disk_reset();
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);

    memset(&next, 0, sizeof next);
    next.slot_state[0] = (uint16_t)DEN_SLOT_TRYING;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.generation, 1u);
    CHECK_EQ(cache.copy, 0u);
    CHECK_EQ(cache.loaded, 1u);

    next = state;
    next.last_reason = (uint32_t)DEN_REFUSE_NO_IMAGE;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.generation, 2u);
    CHECK_EQ(cache.copy, 1u);

    CHECK_EQ(den_state_read(&g_disk.io, &read_back, &read_cache), DEN_REFUSE_NONE);
    CHECK_EQ(read_back.generation, 2u);
    CHECK_EQ(read_back.last_reason, (uint32_t)DEN_REFUSE_NO_IMAGE);
    CHECK_EQ(read_cache.copy, 1u);
    CHECK_EQ(read_cache.loaded, 1u);

    /* The older copy is still complete; losing the newer one falls back to it. */
    g_bytes[((DEN_RECORDS_SECTOR + DEN_SEC_STATE1) * DEN_SECTOR_BYTES) + 300u] ^= 0xFFu;
    CHECK_EQ(den_state_read(&g_disk.io, &read_back, &read_cache), DEN_REFUSE_NONE);
    CHECK_EQ(read_back.generation, 1u);
    CHECK_EQ(read_back.slot_state[0], (uint16_t)DEN_SLOT_TRYING);
    CHECK_EQ(read_cache.copy, 0u);
    return 0;
}

/* The blocker this wave fixes, at the writer: a failed write commits nothing, not
 * the state and not the cache. The retry is then a real write, not a short-circuit. */
static int case_state_failed_write_commits_nothing(void)
{
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_state next;
    den_boot_state before;
    den_boot_state_cache before_cache;
    den_boot_state read_back;
    den_boot_state_cache read_cache;

    disk_reset();
    memset(&state, 0, sizeof state);
    memset(&cache, 0, sizeof cache);

    memset(&next, 0, sizeof next);
    next.slot_state[0] = (uint16_t)DEN_SLOT_TRYING;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache), DEN_REFUSE_NONE);

    before = state;
    before_cache = cache;

    next = state;
    next.slot_state[0] = (uint16_t)DEN_SLOT_GOOD;   /* the promotion that fails */
    next.attempts[0] = 0u;
    g_disk.fail_next = 1u;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache), DEN_REFUSE_IO);
    CHECK_EQ(state.generation, before.generation);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_TRYING);
    CHECK_EQ(cache.copy, before_cache.copy);
    CHECK_EQ(cache.loaded, before_cache.loaded);

    /* The medium agrees: the state it holds is still trying. */
    CHECK_EQ(den_state_read(&g_disk.io, &read_back, &read_cache), DEN_REFUSE_NONE);
    CHECK_EQ(read_back.slot_state[0], (uint16_t)DEN_SLOT_TRYING);

    /* And the retry lands, because the in-memory state still says trying. */
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(state.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    CHECK_EQ(den_state_read(&g_disk.io, &read_back, &read_cache), DEN_REFUSE_NONE);
    CHECK_EQ(read_back.slot_state[0], (uint16_t)DEN_SLOT_GOOD);
    return 0;
}

/* A transport failure is not an empty device. §10.10 lets a disk that was read
 * and holds no record be treated as unprovisioned; an I/O error means the state
 * may be there and unreadable, so the boot must refuse instead of continuing
 * from a default (§10.5). Before this was true both copies' errors were
 * swallowed and den_state_read said NONE with loaded = 0. */
static int case_state_transport_error(void)
{
    den_boot_state out;
    den_boot_state_cache cache;

    disk_reset();
    memset(&out, 0, sizeof out);
    memset(&cache, 0, sizeof cache);

    /* Readable, no record: both copies fail magic validation. That is the
     * empty device, and it stays a successful read. */
    CHECK_EQ(den_state_read(&g_disk.io, &out, &cache), DEN_REFUSE_NONE);
    CHECK_EQ(cache.loaded, 0u);

    /* Nothing is readable: the transport's refusal, not an empty state. */
    g_disk.sectors = 0u;
    CHECK_EQ(den_state_read(&g_disk.io, &out, &cache), DEN_REFUSE_IO);
    CHECK_EQ(cache.loaded, 0u);
    return 0;
}

static int case_state_validation_errors_are_not_absence(void)
{
    den_boot_state state;
    den_boot_state next;
    den_boot_state out;
    den_boot_state_cache cache;
    uint8_t *copy0;
    uint8_t *copy1;

    disk_reset();
    memset(&state, 0, sizeof state);
    memset(&next, 0, sizeof next);
    memset(&out, 0, sizeof out);
    memset(&cache, 0, sizeof cache);
    next.slot_state[0] = (uint16_t)DEN_SLOT_TRYING;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache),
             DEN_REFUSE_NONE);
    next = state;
    CHECK_EQ(den_state_write(&g_disk.io, &next, &state, &cache),
             DEN_REFUSE_NONE);
    copy0 = &g_bytes[(DEN_RECORDS_SECTOR + DEN_SEC_STATE0) * DEN_SECTOR_BYTES];
    copy1 = &g_bytes[(DEN_RECORDS_SECTOR + DEN_SEC_STATE1) * DEN_SECTOR_BYTES];

    copy0[DEN_RECORD_VERSION_AT] = 2u;
    copy0[DEN_RECORD_VERSION_AT + 1u] = 0u;
    copy1[DEN_RECORD_VERSION_AT] = 2u;
    copy1[DEN_RECORD_VERSION_AT + 1u] = 0u;
    CHECK_EQ(den_state_read(&g_disk.io, &out, &cache), DEN_REFUSE_VERSION);
    CHECK_EQ(cache.loaded, 0u);

    copy0[DEN_RECORD_VERSION_AT] = 1u;
    copy1[DEN_RECORD_VERSION_AT] = 1u;
    copy0[100] ^= 0xffu;
    copy1[100] ^= 0xffu;
    CHECK_EQ(den_state_read(&g_disk.io, &out, &cache), DEN_REFUSE_RECORD_CRC);
    CHECK_EQ(cache.loaded, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"wire table", case_wire_table},
    {"signing bytes", case_signing_bytes},
    {"header capacity", case_header_capacity},
    {"state two copies", case_state_two_copies},
    {"failed state write commits nothing", case_state_failed_write_commits_nothing},
    {"state transport error", case_state_transport_error},
    {"state validation errors are not absence", case_state_validation_errors_are_not_absence},
};

int main(void)
{
    return den_test_run("records", cases,
                        (int)(sizeof(cases) / sizeof(cases[0])));
}
