/* SPDX-License-Identifier: GPL-2.0-or-later */
/* qemu_arm926_smoke.c — bare-metal ARM926EJ-S verification under SCTLR.A = 1.
 *
 * Exercises compiled ARMv5TE device modules directly on QEMU versatilepb with
 * zero libc, zero libgcc helpers, and strict alignment checking enabled.
 * Note: per DenPod.md §14.5 this remains `tested`, never `run`.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "qemu_support.h"
#include "qemu_audio_streams.h"
#include "qemu_boot_records.h"

#include "den_aac.h"
#include "den_aiff.h"
#include "den_alac.h"
#include "den_ata.h"
#include "den_audio_eq.h"
#include "den_audio_fixed.h"
#include "den_audio_rg.h"
#include "den_audio_ring.h"
#include "den_block.h"
#include "den_board.h"
#include "den_boot_flow.h"
#include "den_boot_info.h"
#include "den_boot_key.h"
#include "den_boot_mem.h"
#include "den_bootstate.h"
#include "den_crc32c.h"
#include "den_disk.h"
#include "den_ed25519.h"
#include "den_flac.h"
#include "den_hfs_btree.h"
#include "den_hfs_catalog.h"
#include "den_hfs_extents.h"
#include "den_hfs_filesystem.h"
#include "den_hfs_unicode.h"
#include "den_hfs_volume.h"
#include "den_index.h"
#include "den_index_cache.h"
#include "den_mmu.h"
#include "den_model_library.h"
#include "den_model_playback.h"
#include "den_model_queue.h"
#include "den_mp3.h"
#include "den_msc.h"
#include "den_records.h"
#include "den_sched.h"
#include "den_sha256.h"
#include "den_startup.h"
#include "den_state_log.h"
#include "den_time.h"
#include "den_verify.h"
#include "den_watchdog.h"
#include "den_wav.h"

static uint32_t s_failures;

static void check(int cond, const char *name)
{
    if (cond == 0) {
        qemu_puts("  FAIL: ");
        qemu_puts(name);
        qemu_puts("\n");
        ++s_failures;
    }
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static void put_be64(uint8_t *p, uint64_t v)
{
    put_be32(p, (uint32_t)(v >> 32));
    put_be32(p + 4, (uint32_t)v);
}

static int bytes_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

/* --- 1. SHA-256 --------------------------------------------------------- */

static void smoke_sha256(void)
{
    static const uint8_t empty_expect[32] = {
        0xe3u, 0xb0u, 0xc4u, 0x42u, 0x98u, 0xfcu, 0x1cu, 0x14u,
        0x9au, 0xfbu, 0xf4u, 0xc8u, 0x99u, 0x6fu, 0xb9u, 0x24u,
        0x27u, 0xaeu, 0x41u, 0xe4u, 0x64u, 0x9bu, 0x93u, 0x4cu,
        0xa4u, 0x95u, 0x99u, 0x1bu, 0x78u, 0x52u, 0xb8u, 0x55u
    };
    static const uint8_t abc_expect[32] = {
        0xbau, 0x78u, 0x16u, 0xbfu, 0x8fu, 0x01u, 0xcfu, 0xeau,
        0x41u, 0x41u, 0x40u, 0xdeu, 0x5du, 0xaeu, 0x22u, 0x23u,
        0xb0u, 0x03u, 0x61u, 0xa3u, 0x96u, 0x17u, 0x7au, 0x9cu,
        0xb4u, 0x10u, 0xffu, 0x61u, 0xf2u, 0x00u, 0x15u, 0xadu
    };
    uint8_t digest[32];

    qemu_puts("[1/15] sha256...\n");
    den_sha256_hash((const uint8_t *)"", 0u, digest);
    check(bytes_eq(digest, empty_expect, 32u), "sha256 empty");

    den_sha256_hash((const uint8_t *)"abc", 3u, digest);
    check(bytes_eq(digest, abc_expect, 32u), "sha256 abc");
}

/* --- 2. Ed25519 + boot key ---------------------------------------------- */

static void smoke_ed25519(void)
{
    static const uint8_t pk[32] = {
        0xa1u, 0x9eu, 0xb6u, 0xcau, 0x21u, 0xd8u, 0x2cu, 0xe8u,
        0xd6u, 0x90u, 0x7au, 0xf2u, 0xf7u, 0x6eu, 0x88u, 0x3eu,
        0x0au, 0xfeu, 0xa6u, 0xd9u, 0xbeu, 0xe5u, 0x2eu, 0x76u,
        0x9fu, 0xfcu, 0x45u, 0x6fu, 0x4eu, 0x00u, 0x42u, 0xb8u
    };
    static const uint8_t sig[64] = {
        0x74u, 0x71u, 0x25u, 0xc5u, 0x3cu, 0xaau, 0xcfu, 0x8du,
        0xfau, 0x5fu, 0x73u, 0xf1u, 0xe9u, 0x9fu, 0xfcu, 0x23u,
        0x19u, 0xd0u, 0x64u, 0xa1u, 0x49u, 0x12u, 0xafu, 0x4au,
        0xcau, 0xecu, 0x6du, 0xc3u, 0xcdu, 0xe7u, 0xfbu, 0xe8u,
        0xd0u, 0x72u, 0x1cu, 0x07u, 0x2du, 0x58u, 0x1bu, 0xf2u,
        0x47u, 0x89u, 0x36u, 0xd6u, 0x01u, 0x3fu, 0x13u, 0xbfu,
        0x30u, 0xcfu, 0xc4u, 0xc3u, 0xe8u, 0x93u, 0xebu, 0x9bu,
        0x08u, 0x5cu, 0xfau, 0x43u, 0x54u, 0xf2u, 0xe7u, 0x04u
    };
    static const uint8_t msg[128] = {
        0x63u, 0x0eu, 0xb9u, 0x7du, 0xdcu, 0x9bu, 0xb6u, 0x3du,
        0x2du, 0x65u, 0x3bu, 0x89u, 0x9fu, 0x64u, 0xc2u, 0xf7u,
        0x72u, 0x46u, 0x6bu, 0x06u, 0x60u, 0x56u, 0x08u, 0xaau,
        0x9cu, 0xbfu, 0xc1u, 0xc7u, 0x94u, 0x40u, 0xfau, 0x1bu,
        0x5eu, 0xd8u, 0xcbu, 0x31u, 0xe1u, 0x7du, 0x2du, 0xe4u,
        0xe4u, 0xc2u, 0x27u, 0xdau, 0xf1u, 0x9bu, 0xd1u, 0x2bu,
        0x62u, 0x88u, 0xe7u, 0xf9u, 0x58u, 0x09u, 0x0bu, 0x3fu,
        0x80u, 0xb8u, 0x60u, 0x83u, 0xe7u, 0xa8u, 0x82u, 0xd2u,
        0xd7u, 0xf8u, 0x89u, 0xf3u, 0xf5u, 0xfbu, 0x48u, 0xc1u,
        0xfeu, 0x9cu, 0xefu, 0xa5u, 0xbbu, 0x53u, 0xc0u, 0x88u,
        0xa3u, 0xcbu, 0xf9u, 0x50u, 0x94u, 0x03u, 0xe6u, 0x1du,
        0x5du, 0x0fu, 0x39u, 0xbdu, 0xb9u, 0xfeu, 0x1fu, 0x62u,
        0x4fu, 0x89u, 0x07u, 0xd8u, 0xfbu, 0x26u, 0xf0u, 0x76u,
        0x33u, 0xbdu, 0xb9u, 0x4au, 0x7cu, 0xa2u, 0x49u, 0x13u,
        0x31u, 0x35u, 0x17u, 0xf4u, 0xecu, 0x23u, 0x0fu, 0x41u,
        0x2au, 0x52u, 0x87u, 0xe7u
    };
    uint8_t bad_sig[64];

    qemu_puts("[2/15] ed25519...\n");
    check(den_boot_key_public[0] == 0x30u && den_boot_key_public[31] == 0x6bu,
          "boot key bytes");
    check(den_ed25519_verify(pk, sig, msg, 124u) == DEN_REFUSE_NONE,
          "ed25519 valid signature");

    memcpy(bad_sig, sig, 64u);
    bad_sig[10] ^= 0x01u;
    check(den_ed25519_verify(pk, bad_sig, msg, 124u) != DEN_REFUSE_NONE,
          "ed25519 flipped signature refused");
}

/* --- 3. CRC-32C, records, bootstate, boot_info, state_log --------------- */

#define SMOKE_SECTORS 8u
static uint8_t s_sectors[SMOKE_SECTORS][DEN_SECTOR_BYTES];

typedef struct {
    den_sector_io io;
} ram_disk;

static den_refusal ram_read(den_sector_io *self, uint64_t sector,
                            uint32_t count, uint8_t *into)
{
    uint32_t i;
    (void)self;
    if (sector < DEN_RECORDS_SECTOR)
        return DEN_REFUSE_IO;
    uint64_t rel = sector - DEN_RECORDS_SECTOR;
    if (rel >= SMOKE_SECTORS || count > SMOKE_SECTORS - (uint32_t)rel)
        return DEN_REFUSE_IO;
    for (i = 0u; i < count; ++i)
        memcpy(into + i * DEN_SECTOR_BYTES, s_sectors[rel + i], DEN_SECTOR_BYTES);
    return DEN_REFUSE_NONE;
}

static den_refusal ram_write(den_sector_io *self, uint64_t sector,
                             uint32_t count, const uint8_t *from)
{
    uint32_t i;
    (void)self;
    if (sector < DEN_RECORDS_SECTOR)
        return DEN_REFUSE_IO;
    uint64_t rel = sector - DEN_RECORDS_SECTOR;
    if (rel >= SMOKE_SECTORS || count > SMOKE_SECTORS - (uint32_t)rel)
        return DEN_REFUSE_IO;
    for (i = 0u; i < count; ++i)
        memcpy(s_sectors[rel + i], from + i * DEN_SECTOR_BYTES, DEN_SECTOR_BYTES);
    return DEN_REFUSE_NONE;
}

#define STATE_WIN_BYTES 8192u
static uint8_t s_bank0[STATE_WIN_BYTES];
static uint8_t s_bank1[STATE_WIN_BYTES];
static union den_state_index_slot s_state_idx[16];
static uint8_t s_state_scratch[DEN_STATE_MAX_PAYLOAD];
static uint32_t s_visit_hits;
static uint32_t s_visit_val;

static int32_t sparse_state_read(void *ctx, uint64_t offset, void *buf, uint32_t len)
{
    (void)ctx;
    if (offset + len <= STATE_WIN_BYTES) {
        memcpy(buf, s_bank0 + (uint32_t)offset, len);
        return 0;
    }
    if (offset >= DEN_STATE_BANK_BYTES &&
        (offset - DEN_STATE_BANK_BYTES) + len <= STATE_WIN_BYTES) {
        memcpy(buf, s_bank1 + (uint32_t)(offset - DEN_STATE_BANK_BYTES), len);
        return 0;
    }
    memset(buf, 0, len);
    return 0;
}

static int32_t sparse_state_write(void *ctx, uint64_t offset, const void *data,
                                  uint32_t len)
{
    (void)ctx;
    if (offset + len <= STATE_WIN_BYTES) {
        memcpy(s_bank0 + (uint32_t)offset, data, len);
        return (int32_t)len;
    }
    if (offset >= DEN_STATE_BANK_BYTES &&
        (offset - DEN_STATE_BANK_BYTES) + len <= STATE_WIN_BYTES) {
        memcpy(s_bank1 + (uint32_t)(offset - DEN_STATE_BANK_BYTES), data, len);
        return (int32_t)len;
    }
    return -1;
}

static int32_t sparse_state_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

static den_state_status visit_cb(void *ctx, uint16_t type, uint32_t key,
                                 const void *payload, uint32_t length)
{
    (void)ctx;
    if (type == 0xDFu && key == 7u && length == 4u) {
        ++s_visit_hits;
        s_visit_val = get_le32((const uint8_t *)payload);
    }
    return DEN_STATE_OK;
}

static void smoke_state_and_records(void)
{
    ram_disk disk;
    den_boot_header hdr_in, hdr_out;
    den_boot_state st;
    den_boot_state_cache cache;
    den_boot_choice choice;
    den_boot_info bi_in, bi_out;
    uint8_t bi_raw[DEN_BOOT_INFO_BYTES];
    struct den_state_log log;
    struct den_state_media media;
    uint8_t val_buf[4];
    static const uint8_t fake_hash[32] = { 0x42u };

    qemu_puts("[3/15] crc32c, records, bootstate, boot_info, state_log...\n");
    check(den_crc32c(0u, "123456789", 9u) == 0xe3069283u, "crc32c 123456789");

    memset(s_sectors, 0, sizeof(s_sectors));
    disk.io.read = ram_read;
    disk.io.write = ram_write;
    disk.io.sector_bytes = DEN_SECTOR_BYTES;

    memset(&hdr_in, 0, sizeof(hdr_in));
    hdr_in.format_version = DEN_RECORD_FORMAT_VERSION;
    hdr_in.board_id = 0x36470001u;
    hdr_in.image_capacity = DEN_IMAGE_MAX_BYTES;
    check(den_header_write(&disk.io, &hdr_in) == DEN_REFUSE_NONE, "header write");
    check(den_header_read(&disk.io, &hdr_out) == DEN_REFUSE_NONE, "header read");
    check(hdr_out.board_id == 0x36470001u, "header roundtrip");

    memset(&st, 0, sizeof(st));
    st.active_slot = 0u;
    st.slot_state[0] = (uint16_t)DEN_SLOT_TRYING;
    st.slot_state[1] = (uint16_t)DEN_SLOT_EMPTY;
    memset(&cache, 0, sizeof(cache));
    check(den_state_write(&disk.io, &st, &st, &cache) == DEN_REFUSE_NONE,
          "state write");
    check(den_bootstate_choose(&disk.io, &st, &cache, &choice) == DEN_REFUSE_NONE,
          "bootstate choose");
    check(choice.slot == 0u && st.attempts[0] == 1u, "bootstate attempt counted");
    check(den_bootstate_promote(&disk.io, &st, &cache, 0u) == DEN_REFUSE_NONE,
          "bootstate promote");
    check(st.slot_state[0] == (uint16_t)DEN_SLOT_GOOD, "slot promoted good");

    den_boot_info_build(&bi_in, 0x36470001u, 0u, 0x08000000u, 486916u,
                        fake_hash, DEN_BOOT_KEY_ID, 1u, st.generation, 0u);
    check(den_boot_info_encode(&bi_in, bi_raw) == DEN_REFUSE_NONE, "boot_info encode");
    check(den_boot_info_decode(bi_raw, &bi_out) == DEN_REFUSE_NONE, "boot_info decode");
    check(bi_out.image_length == 486916u && bi_out.verified == 1u, "boot_info fields");

    memset(s_bank0, 0, sizeof(s_bank0));
    memset(s_bank1, 0, sizeof(s_bank1));
    memset(&media, 0, sizeof(media));
    media.read = sparse_state_read;
    media.write = sparse_state_write;
    media.flush = sparse_state_flush;
    check(den_state_log_format(&log, &media) == DEN_STATE_OK, "state_log format");
    check(den_state_log_open(&log, &media, s_state_idx, 16u) == DEN_STATE_OK,
          "state_log open");
    put_le32(val_buf, 111u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "state_log append 1");
    put_le32(val_buf, 222u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "state_log append 2");
    check(den_state_log_compact(&log, s_state_scratch, sizeof(s_state_scratch)) == DEN_STATE_OK,
          "state_log compact");
    s_visit_hits = 0u;
    s_visit_val = 0u;
    check(den_state_log_read(&log, s_state_scratch, sizeof(s_state_scratch),
                             visit_cb, NULL) == DEN_STATE_OK,
          "state_log read");
    check(s_visit_hits == 1u && s_visit_val == 222u, "state_log compacted value");

    /* Multi-cycle compaction: bank 0 -> bank 1 -> bank 0 -> bank 1, with a new
     * value for the same (type, key) before each one. The live set is one record
     * every time, and the read after the third cycle must see only the newest. */
    check(log.bank == DEN_STATE_BANK_BYTES && log.sequence == 1u,
          "state_log first compaction moved to bank 1");
    put_le32(val_buf, 333u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "state_log append 3");
    check(den_state_log_compact(&log, s_state_scratch, sizeof(s_state_scratch)) == DEN_STATE_OK,
          "state_log compact 2");
    check(log.bank == 0u && log.sequence == 2u,
          "state_log second compaction moved back to bank 0");
    put_le32(val_buf, 444u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "state_log append 4");
    check(den_state_log_compact(&log, s_state_scratch, sizeof(s_state_scratch)) == DEN_STATE_OK,
          "state_log compact 3");
    check(log.bank == DEN_STATE_BANK_BYTES && log.sequence == 3u,
          "state_log third compaction moved to bank 1");
    s_visit_hits = 0u;
    s_visit_val = 0u;
    check(den_state_log_read(&log, s_state_scratch, sizeof(s_state_scratch),
                             visit_cb, NULL) == DEN_STATE_OK,
          "state_log read after three compactions");
    check(s_visit_hits == 1u && s_visit_val == 444u,
          "state_log survives three compactions with one live record");

    /*
     * Torn tail: three 4-byte appends, then the third frame's payload is
     * corrupted where it lies. The frame magic and length are intact, so the
     * scan reads it, fails its CRC, and stops -- the intact prefix before it
     * must still be readable, and the next append must overwrite the tear.
     */
    check(den_state_log_format(&log, &media) == DEN_STATE_OK,
          "state_log reformat for the torn tail");
    check(log.bank == 0u && log.used == DEN_STATE_HEADER_BYTES,
          "formatted log is empty in bank 0");
    put_le32(val_buf, 111u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "torn-tail append 1");
    put_le32(val_buf, 222u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "torn-tail append 2");
    put_le32(val_buf, 333u);
    check(den_state_log_append(&log, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
          "torn-tail append 3");
    check(log.used == DEN_STATE_HEADER_BYTES + 3u * 24u, "torn-tail log is 3 frames");
    /* Frame 2 starts at 512 + 2 * 24; its payload is 20 bytes into it. */
    s_bank0[DEN_STATE_HEADER_BYTES + 2u * 24u + 20u] ^= 0x5Au;

    {
        struct den_state_log torn;
        check(den_state_log_open(&torn, &media, s_state_idx, 16u) == DEN_STATE_OK,
              "torn-tail log still opens");
        check(torn.used == DEN_STATE_HEADER_BYTES + 2u * 24u,
              "torn-tail scan stops at the intact prefix");
        s_visit_hits = 0u;
        s_visit_val = 0u;
        check(den_state_log_read(&torn, s_state_scratch, sizeof(s_state_scratch),
                                 visit_cb, NULL) == DEN_STATE_OK,
              "torn-tail read of the intact prefix");
        check(s_visit_hits == 2u && s_visit_val == 222u,
              "torn-tail intact prefix is the first two records");
        put_le32(val_buf, 444u);
        check(den_state_log_append(&torn, 0xDFu, 7u, val_buf, 4u) == DEN_STATE_OK,
              "append overwrites the torn tail");
        s_visit_hits = 0u;
        s_visit_val = 0u;
        check(den_state_log_read(&torn, s_state_scratch, sizeof(s_state_scratch),
                                 visit_cb, NULL) == DEN_STATE_OK,
              "read after overwriting the tear");
        check(s_visit_hits == 3u && s_visit_val == 444u,
              "the tear cost one record, not the log");
    }
}

/* --- 4. MMU table ------------------------------------------------------- */

static uint32_t s_mmu_ttb[DEN_MMU_SECTION_COUNT] __attribute__((aligned(16384)));

static void smoke_mmu(void)
{
    qemu_puts("[4/15] mmu table build...\n");
    den_mmu_build(s_mmu_ttb);
    check((s_mmu_ttb[0] & 0xFFF0000Eu) == (DEN_BOARD_VECTOR_BASE | 0x0Eu),
          "mmu section 0 -> vector page cached");
    check((s_mmu_ttb[0x080u] & 0xFFF0000Eu) == (0x08000000u | 0x0Eu),
          "mmu SDRAM section cached");
    check((s_mmu_ttb[0x380u] & 0xFFF0000Eu) == 0x38000002u,
          "mmu IO section uncached");
    check((s_mmu_ttb[0x480u] & 0xFFF0000Eu) == 0x08000002u,
          "mmu alias SDRAM uncached");
    check(s_mmu_ttb[0x800u] == 0u, "mmu high range unmapped");
}

/* --- 5. DNIX index + cache ---------------------------------------------- */

static uint8_t s_dnix_blob[24576];
static uint8_t s_cache_pages[4u * DEN_INDEX_PAGE_BYTES];
static uint32_t s_cache_tags[4u];

static int dnix_mem_read(void *ctx, uint64_t offset, void *buf, size_t len)
{
    (void)ctx;
    if (offset + len > sizeof(s_dnix_blob))
        return -1;
    memcpy(buf, s_dnix_blob + (size_t)offset, len);
    return 0;
}

static void smoke_index(void)
{
    struct den_index idx;
    struct den_index_cache cache;
    struct den_index_record rec;
    struct den_index_anchor anchor;
    uint32_t rec_num = 99u;
    char text_buf[64];
    const uint64_t rec_off = 4096u;
    const uint64_t text_off = 8192u;
    const uint64_t ord_off = 12288u;
    const uint64_t anc_off = 16384u;

    qemu_puts("[5/15] dnix index + cache...\n");
    memset(s_dnix_blob, 0, sizeof(s_dnix_blob));
    put_le32(s_dnix_blob + 0, DEN_INDEX_MAGIC);
    put_le16(s_dnix_blob + 4, DEN_INDEX_VERSION);
    put_le16(s_dnix_blob + 6, DEN_INDEX_HEADER_BYTES);
    put_le32(s_dnix_blob + 8, DEN_INDEX_PAGE_BYTES);
    put_le32(s_dnix_blob + 12, DEN_INDEX_PAGE_SHIFT);
    put_le32(s_dnix_blob + 16, DEN_INDEX_RECORD_BYTES);
    put_le32(s_dnix_blob + 20, 1u);
    put_le64(s_dnix_blob + 24, rec_off);
    put_le64(s_dnix_blob + 32, text_off);
    put_le64(s_dnix_blob + 40, ord_off);
    put_le64(s_dnix_blob + 48, anc_off);
    put_le64(s_dnix_blob + 56, 20480u);
    put_le64(s_dnix_blob + 64, 20480u);
    put_le32(s_dnix_blob + 72, 0u);
    put_le32(s_dnix_blob + 76, 0u);
    put_le64(s_dnix_blob + 80, DEN_INDEX_RECORD_BYTES);
    put_le64(s_dnix_blob + 88, 64u);
    put_le64(s_dnix_blob + 96, DEN_INDEX_ORDER_COUNT * 4u);
    put_le64(s_dnix_blob + 104, DEN_INDEX_ANCHOR_COUNT * 8u);

    /* Record 0: path@0 "/a.wav", artist@8 "Artist", album@16 "Album", title@24 "Song" */
    put_le64(s_dnix_blob + rec_off + 0, 0x123456789abcdef0ull);
    put_le32(s_dnix_blob + rec_off + 8, 0u);
    put_le32(s_dnix_blob + rec_off + 12, 8u);
    put_le32(s_dnix_blob + rec_off + 16, 16u);
    put_le32(s_dnix_blob + rec_off + 20, 24u);
    put_le32(s_dnix_blob + rec_off + 24, 44144u);
    put_le32(s_dnix_blob + rec_off + 28, 1000u);
    put_le16(s_dnix_blob + rec_off + 32, 1u);
    put_le16(s_dnix_blob + rec_off + 34, 1u);
    put_le16(s_dnix_blob + rec_off + 36, 2026u);
    s_dnix_blob[rec_off + 38] = 3u;
    s_dnix_blob[rec_off + 39] = 40u;

    memcpy(s_dnix_blob + text_off + 0u, "/a.wav", 7u);
    memcpy(s_dnix_blob + text_off + 8u, "Artist", 7u);
    memcpy(s_dnix_blob + text_off + 16u, "Album", 6u);
    memcpy(s_dnix_blob + text_off + 24u, "Song", 5u);

    /* Anchor 0 ('A'): start 0, count 1 */
    put_le32(s_dnix_blob + anc_off + 0u, 0u);
    put_le32(s_dnix_blob + anc_off + 4u, 1u);

    check(den_index_open(&idx, dnix_mem_read, NULL, sizeof(s_dnix_blob)) == DEN_INDEX_OK,
          "dnix open");
    check(den_index_cache_init(&cache, s_cache_pages, s_cache_tags, 4u) == DEN_INDEX_OK,
          "dnix cache init");
    check(den_index_anchor(&idx, 0u, &anchor) == DEN_INDEX_OK && anchor.count == 1u,
          "dnix anchor");
    check(den_index_order_position(&idx, &cache, 0u, 0u, &rec_num) == DEN_INDEX_OK &&
          rec_num == 0u, "dnix order lookup");
    check(den_index_record(&idx, &cache, 0u, &rec) == DEN_INDEX_OK &&
          rec.duration_ms == 1000u, "dnix record decode");
    check(den_index_text(&idx, &cache, rec.title_offset, text_buf, sizeof(text_buf)) == DEN_INDEX_OK &&
          bytes_eq((const uint8_t *)text_buf, (const uint8_t *)"Song", 5u),
          "dnix text decode");
}

/* --- 6. HFS+ Unicode & volume header ------------------------------------ */

static uint8_t s_hfs_img[16384];

static int hfs_mem_read(void *ctx, uint64_t offset, void *buf, size_t len)
{
    (void)ctx;
    if (offset + len > sizeof(s_hfs_img))
        return -1;
    memcpy(buf, s_hfs_img + (size_t)offset, len);
    return 0;
}

static void smoke_hfs(void)
{
    static const uint8_t utf16_a[6] = { 0x00u, 'a', 0x00u, 'B', 0x00u, 'c' };
    static const uint8_t utf16_b[6] = { 0x00u, 'A', 0x00u, 'b', 0x00u, 'C' };
    /* U+00E9 LATIN SMALL LETTER E WITH ACUTE, composed, and its decomposition
     * U+0065 U+0301. HFS+ stores the decomposed form; both spellings must
     * normalize to the same two units or a composed name misses its file. */
    static const uint8_t utf16_acute_composed[2] = { 0x00u, 0xe9u };
    static const uint8_t utf16_acute_decomposed[4] = { 0x00u, 0x65u, 0x03u, 0x01u };
    /* "Café" with the composed e-acute, and "CAFÉ" in upper case. */
    static const uint8_t utf16_cafe[8] = {
        0x00u, 'C', 0x00u, 'a', 0x00u, 'f', 0x00u, 0xe9u
    };
    static const uint8_t utf16_cafe_upper[8] = {
        0x00u, 'C', 0x00u, 'A', 0x00u, 'F', 0x00u, 0xc9u
    };
    static const uint8_t utf16_lone_high[2] = { 0xd8u, 0x00u };
    static const uint8_t utf16_lone_low[2] = { 0xdcu, 0x00u };
    static const uint8_t utf16_nul[4] = { 0x00u, 'a', 0x00u, 0x00u };
    static const uint8_t utf8_overlong[2] = { 0xc0u, 0x80u };
    static const uint8_t utf8_surrogate[3] = { 0xedu, 0xa0u, 0x80u };
    uint8_t normalized_a[32];
    uint8_t normalized_b[32];
    size_t units_a = 0u;
    size_t units_b = 0u;
    uint8_t encoded[32];
    size_t encoded_units = 0u;
    char utf8[16];
    struct den_hfs_volume vol;
    uint8_t *vh;

    qemu_puts("[6/15] hfs+ unicode & volume probe...\n");
    check(den_hfs_fast_unicode_compare(utf16_a, 3u, utf16_b, 3u) == 0,
          "hfs fast unicode compare");
    check(den_hfs_utf16be_to_utf8(utf16_a, 3u, utf8, sizeof(utf8)) == DEN_HFS_OK &&
          bytes_eq((const uint8_t *)utf8, (const uint8_t *)"aBc", 4u),
          "hfs utf16be -> utf8");

    /* NFD/NFC: the composed and decomposed spellings normalize to one form. */
    check(den_hfs_unicode_normalize_name(utf16_acute_composed, 1u, normalized_a,
                                         sizeof(normalized_a), &units_a) == DEN_HFS_OK &&
          units_a == 2u &&
          bytes_eq(normalized_a, utf16_acute_decomposed, 4u),
          "hfs composed e-acute normalizes to e + combining acute");
    check(den_hfs_unicode_normalize_name(utf16_acute_decomposed, 2u, normalized_b,
                                         sizeof(normalized_b), &units_b) == DEN_HFS_OK &&
          units_b == units_a && bytes_eq(normalized_a, normalized_b, units_a * 2u),
          "hfs decomposed e-acute is already canonical");
    check(den_hfs_fast_unicode_compare(normalized_a, units_a, normalized_b,
                                      units_b) == 0,
          "hfs normalized forms compare equal");

    /* Accented UTF-8 <-> UTF-16BE, and case folding on the result. */
    check(den_hfs_utf8_to_utf16be("Caf\xc3\xa9", 5u, encoded, sizeof(encoded),
                                 &encoded_units) == DEN_HFS_OK &&
          encoded_units == 4u &&
          bytes_eq(encoded, utf16_cafe, 8u),
          "hfs accented utf8 -> utf16be");
    check(den_hfs_utf16be_to_utf8(encoded, encoded_units, utf8, sizeof(utf8))
              == DEN_HFS_OK &&
          bytes_eq((const uint8_t *)utf8, (const uint8_t *)"Caf\xc3\xa9", 6u),
          "hfs accented utf16be -> utf8 roundtrip");
    check(den_hfs_unicode_normalize_name(utf16_cafe, 4u, normalized_a,
                                         sizeof(normalized_a), &units_a)
              == DEN_HFS_OK &&
          den_hfs_unicode_normalize_name(utf16_cafe_upper, 4u, normalized_b,
                                         sizeof(normalized_b), &units_b)
              == DEN_HFS_OK &&
          units_a == 5u && units_b == units_a &&
          den_hfs_fast_unicode_compare(normalized_a, units_a, normalized_b,
                                      units_b) == 0,
          "hfs case folding ignores case on a decomposed accented name");

    /* Invalid UTF-16 is refused, not replaced, by the exact decoder. */
    check(den_hfs_utf16be_to_utf8(utf16_lone_high, 1u, utf8, sizeof(utf8))
              == DEN_HFS_ERR_NAME_INVALID,
          "hfs lone high surrogate refused");
    check(den_hfs_utf16be_to_utf8(utf16_lone_low, 1u, utf8, sizeof(utf8))
              == DEN_HFS_ERR_NAME_INVALID,
          "hfs lone low surrogate refused");
    check(den_hfs_utf16be_to_utf8(utf16_nul, 2u, utf8, sizeof(utf8))
              == DEN_HFS_ERR_NAME_INVALID,
          "hfs embedded NUL refused");
    /* The escaped decoder is the display path: it rewrites instead of refusing. */
    check(den_hfs_utf16be_to_utf8_escaped(utf16_lone_high, 1u, utf8,
                                         sizeof(utf8)) == DEN_HFS_OK &&
          bytes_eq((const uint8_t *)utf8,
                   (const uint8_t *)"\xef\xbf\xbd", 4u),
          "hfs escaped decoder replaces a lone surrogate");
    check(den_hfs_utf8_to_utf16be((const char *)utf8_overlong, 2u, encoded,
                                 sizeof(encoded), &encoded_units)
              == DEN_HFS_ERR_NAME_INVALID,
          "hfs overlong utf8 refused");
    check(den_hfs_utf8_to_utf16be((const char *)utf8_surrogate, 3u, encoded,
                                 sizeof(encoded), &encoded_units)
              == DEN_HFS_ERR_NAME_INVALID,
          "hfs utf8-encoded surrogate refused");

    memset(s_hfs_img, 0, sizeof(s_hfs_img));
    vh = s_hfs_img + DEN_HFS_VOLUME_HEADER_OFFSET;
    put_be16(vh + 0, 0x482bu);      /* 'H+' */
    put_be16(vh + 2, 4u);           /* version 4 */
    put_be32(vh + 4, 1u << 8);      /* kHFSVolumeUnmountedBit */
    put_be32(vh + 40, 4096u);       /* blockSize */
    put_be32(vh + 44, 4u);          /* totalBlocks */
    put_be32(vh + 48, 2u);          /* freeBlocks */
    check(den_hfs_volume_probe(&vol, hfs_mem_read, NULL, 0u, sizeof(s_hfs_img)) == DEN_HFS_OK,
          "hfs volume probe valid");
    check(vol.block_size == 4096u && vol.blocks == 4u && vol.journal_dirty == 0u,
          "hfs volume fields");
}

/* --- 7. Audio fixed-point, EQ, ReplayGain, Ring, and all 6 decoders ----- */

static union {
    den_wav wav;
    den_aiff aiff;
    den_flac flac;
    den_mp3 mp3;
    den_aac aac;
    den_alac alac;
} s_dec;

static den_audio_eq s_eq;
static uint8_t s_pcm_bytes[256];
static int16_t s_pcm_out[4096];

/* The CRC-32C of decoded PCM, fed as little-endian bytes so the ARM's byte
 * order is stated here rather than assumed: the host reference that produced
 * the expected constants runs the same two lines. */
static uint32_t pcm_crc32c(uint32_t crc, const int16_t *pcm, uint32_t samples)
{
    uint32_t i;
    for (i = 0u; i < samples; ++i) {
        uint8_t bytes[2];
        bytes[0] = (uint8_t)((uint16_t)pcm[i] & 0xffu);
        bytes[1] = (uint8_t)(((uint16_t)pcm[i] >> 8) & 0xffu);
        crc = den_crc32c(crc, bytes, 2u);
    }
    return crc;
}

typedef void (*dec_finish_fn)(void *dec);
typedef int32_t (*dec_feed_fn)(void *dec, const uint8_t *bytes, uint32_t len,
                               uint32_t *consumed);
typedef int32_t (*dec_pull_fn)(void *dec, int16_t *out, uint32_t max_pairs,
                               uint32_t *pairs);

static void wrap_wav_fin(void *d) { den_wav_finish((den_wav *)d); }
static int32_t wrap_wav_feed(void *d, const uint8_t *b, uint32_t l, uint32_t *c)
{
    return den_wav_feed((den_wav *)d, b, l, c);
}
static int32_t wrap_wav_pull(void *d, int16_t *o, uint32_t m, uint32_t *p)
{
    return den_wav_pull((den_wav *)d, o, m, p);
}

static void wrap_aiff_fin(void *d) { den_aiff_finish((den_aiff *)d); }
static int32_t wrap_aiff_feed(void *d, const uint8_t *b, uint32_t l, uint32_t *c)
{
    return den_aiff_feed((den_aiff *)d, b, l, c);
}
static int32_t wrap_aiff_pull(void *d, int16_t *o, uint32_t m, uint32_t *p)
{
    return den_aiff_pull((den_aiff *)d, o, m, p);
}

static void wrap_flac_fin(void *d) { den_flac_finish((den_flac *)d); }
static int32_t wrap_flac_feed(void *d, const uint8_t *b, uint32_t l, uint32_t *c)
{
    return den_flac_feed((den_flac *)d, b, l, c);
}
static int32_t wrap_flac_pull(void *d, int16_t *o, uint32_t m, uint32_t *p)
{
    return den_flac_pull((den_flac *)d, o, m, p);
}

static void wrap_mp3_fin(void *d) { den_mp3_finish((den_mp3 *)d); }
static int32_t wrap_mp3_feed(void *d, const uint8_t *b, uint32_t l, uint32_t *c)
{
    return den_mp3_feed((den_mp3 *)d, b, l, c);
}
static int32_t wrap_mp3_pull(void *d, int16_t *o, uint32_t m, uint32_t *p)
{
    return den_mp3_pull((den_mp3 *)d, o, m, p);
}

static void wrap_aac_fin(void *d) { den_aac_finish((den_aac *)d); }
static int32_t wrap_aac_feed(void *d, const uint8_t *b, uint32_t l, uint32_t *c)
{
    return den_aac_feed((den_aac *)d, b, l, c);
}
static int32_t wrap_aac_pull(void *d, int16_t *o, uint32_t m, uint32_t *p)
{
    return den_aac_pull((den_aac *)d, o, m, p);
}

static void wrap_alac_fin(void *d) { den_alac_finish((den_alac *)d); }
static int32_t wrap_alac_feed(void *d, const uint8_t *b, uint32_t l, uint32_t *c)
{
    return den_alac_feed((den_alac *)d, b, l, c);
}
static int32_t wrap_alac_pull(void *d, int16_t *o, uint32_t m, uint32_t *p)
{
    return den_alac_pull((den_alac *)d, o, m, p);
}

static uint32_t run_decoder_stream(void *dec, const uint8_t *buf, uint32_t len,
                                   uint32_t max_iters, dec_feed_fn feed,
                                   dec_finish_fn finish, dec_pull_fn pull,
                                   den_audio_eq *eq, uint32_t *crc,
                                   const char *label)
{
    uint32_t pos = 0u;
    uint32_t total = 0u;
    uint32_t iters;

    for (iters = 0u; iters < max_iters; ++iters) {
        uint32_t consumed = 0u;
        uint32_t pairs = 0u;
        int32_t st = feed(dec, buf + pos, len - pos, &consumed);

        pos += consumed;
        while (pull(dec, s_pcm_out, 2048u, &pairs) != 0) {
            /* The CRC is over the decoder's own PCM, before the equaliser:
             * the host reference that produced the constants applies no EQ. */
            if (crc != NULL)
                *crc = pcm_crc32c(*crc, s_pcm_out, pairs * 2u);
            if (eq != NULL)
                (void)den_audio_eq_apply(eq, s_pcm_out, pairs * 2u);
            total += pairs;
        }
        if (st == DEN_DEC_MORE) {
            finish(dec);
            continue;
        }
        if (st == DEN_DEC_DONE)
            return total;
        if (st < 0) {
            check(0, label);
            return total;
        }
    }
    check(0, label);
    return total;
}

/* The expected PCM CRCs, computed by running these same decoder sources on the
 * host over these same streams (qemu_audio_streams.h) and feeding each int16 to
 * den_crc32c as low byte then high byte. They are not guesses: a wrong one
 * fails the check below on the device, and the host program that prints them is
 * the exact loop this file uses. */
#define QEMU_CRC_WAV      0x59e216d2u
#define QEMU_CRC_AIFF     0x2564a5f6u
#define QEMU_CRC_FLAC     0xe371ccfdu
#define QEMU_CRC_MP3      0x24221dcau
#define QEMU_CRC_ADTS     0x781accf9u
#define QEMU_CRC_AAC_M4A  0xdf0dce57u
#define QEMU_CRC_ALAC_M4A 0xe371ccfdu

static void smoke_audio_and_decoders(void)
{
    den_audio_ring ring;
    den_audio_rg rg;
    uint32_t idx = 0u;
    uint32_t total = 0u;
    uint32_t wav_len;
    uint32_t aiff_len;
    uint32_t crc;
    const den_audio_eq_preset *preset;
    uint32_t p;
    int16_t block[128];
    int32_t expected;

    qemu_puts("[7/15] audio fixed/eq/ring/rg + 6 decoders, PCM CRCs...\n");

    check(den_audio_sat16(40000) == 32767 && den_audio_sat16(-40000) == -32768,
          "audio sat16");
    check(den_audio_apply_q30(12345, DEN_AUDIO_UNITY_Q30) == 12345,
          "audio unity q30");
    check(den_audio_apply_q30(12345, 536870912) == 6173,
          "audio half q30 rounds 12345 -> 6173");

    den_audio_rg_init(&rg);
    check(den_audio_rg_parse_db("-6.00 dB", 8u, &rg.track_db_x100,
                                &rg.track_q29) == 1 && rg.track_db_x100 == -600,
          "replaygain parse -6dB");
    /* 2^29 * 10^(-6/20) = 269081596.5...: the parser must land on the nearest
     * integer, and apply_q30 must then scale a sample by that same scalar. */
    /* The module's -6 dB entry: Q29 of 10^(-6/20), rounded in its table. */
    check(rg.track_q29 == 269072847,
          "replaygain -6dB scalar is the table's Q29");
    expected = (int32_t)((16384 * (int64_t)(rg.track_q29 << 1) + (1 << 29)) >> 30);
    check(den_audio_apply_q30(16384, rg.track_q29 << 1) == expected,
          "replaygain q29 scaled through apply_q30");

    check(den_audio_ring_init(&ring, 8u) == 1 &&
          den_audio_ring_next_write(&ring, &idx) == 1 &&
          den_audio_ring_publish(&ring) == 1 &&
          den_audio_ring_filled(&ring) == 1u &&
          den_audio_ring_consume(&ring) == 1 &&
          den_audio_ring_filled(&ring) == 0u,
          "audio ring publish/consume");

    /* EQ clipping counter stays zero for every preset, on a block that is a
     * full-scale alternating edge and a slow ramp at once. */
    check(den_audio_eq_init(&s_eq, DEN_AUDIO_EQ_RATE_44100) == 1, "eq init 44.1");
    check(den_audio_eq_set_enabled(&s_eq, 1u) == 1, "eq enable for the preset sweep");
    for (p = 0u; p < den_audio_eq_preset_count(); ++p) {
        uint32_t before = den_audio_eq_clipped(&s_eq);
        uint32_t i;
        preset = den_audio_eq_preset_at(p);
        check(preset != NULL && den_audio_eq_set_preset(&s_eq, preset) == 1,
              "eq preset accepted");
        for (i = 0u; i < 128u; ++i) {
            int32_t v = (int32_t)((i & 1u) != 0u ? 32000 - (int32_t)i * 7
                                                : -32000 + (int32_t)i * 11);
            block[i] = (int16_t)v;
        }
        (void)den_audio_eq_apply(&s_eq, block, 128u);
        check(den_audio_eq_clipped(&s_eq) == before,
              "eq preset adds no clipped sample");
    }

    /* 1. WAV through EQ bypass */
    wav_len = qemu_build_wav(s_pcm_bytes, 32u);
    check(den_audio_eq_init(&s_eq, DEN_AUDIO_EQ_RATE_44100) == 1,
          "eq re-init 44.1");
    den_wav_init(&s_dec.wav);
    crc = 0u;
    total = run_decoder_stream(&s_dec.wav, s_pcm_bytes, wav_len, 64u,
                               wrap_wav_feed, wrap_wav_fin, wrap_wav_pull,
                               &s_eq, &crc, "wav feed progress");
    check(total == 32u && den_audio_eq_multiplies(&s_eq) == 0u,
          "wav 32 pairs + eq bypass 0 mult");
    check(crc == QEMU_CRC_WAV, "wav decoded PCM CRC-32C");

    /* 2. AIFF through EQ preset (active multiplies, 0 clipped) */
    aiff_len = qemu_build_aiff(s_pcm_bytes, 32u);
    preset = den_audio_eq_preset_at(1u);
    check(preset != NULL && den_audio_eq_set_preset(&s_eq, preset) == 1 &&
          den_audio_eq_set_enabled(&s_eq, 1u) == 1, "eq preset enable");
    den_aiff_init(&s_dec.aiff);
    crc = 0u;
    total = run_decoder_stream(&s_dec.aiff, s_pcm_bytes, aiff_len, 64u,
                               wrap_aiff_feed, wrap_aiff_fin, wrap_aiff_pull,
                               &s_eq, &crc, "aiff feed progress");
    check(total == 32u && den_audio_eq_multiplies(&s_eq) == 64u &&
          den_audio_eq_clipped(&s_eq) == 0u, "aiff 32 pairs + eq active 0 clip");
    check(crc == QEMU_CRC_AIFF, "aiff decoded PCM CRC-32C");

    /* 3. FLAC */
    den_flac_init(&s_dec.flac);
    crc = 0u;
    total = run_decoder_stream(&s_dec.flac, qemu_flac_stream,
                               (uint32_t)sizeof(qemu_flac_stream), 64u,
                               wrap_flac_feed, wrap_flac_fin, wrap_flac_pull,
                               &s_eq, &crc, "flac feed progress");
    check(total == 1024u && den_audio_eq_clipped(&s_eq) == 0u, "flac 1024 pairs");
    check(crc == QEMU_CRC_FLAC, "flac decoded PCM CRC-32C");

    /* 4. MP3 */
    den_mp3_init(&s_dec.mp3);
    crc = 0u;
    total = run_decoder_stream(&s_dec.mp3, qemu_mp3_stream,
                               (uint32_t)sizeof(qemu_mp3_stream), 128u,
                               wrap_mp3_feed, wrap_mp3_fin, wrap_mp3_pull,
                               NULL, &crc, "mp3 feed progress");
    check(total == 4096u, "mp3 decoded 4096 pairs");
    check(crc == QEMU_CRC_MP3, "mp3 decoded PCM CRC-32C");

    /* 5. ADTS AAC */
    den_aac_init(&s_dec.aac);
    crc = 0u;
    total = run_decoder_stream(&s_dec.aac, qemu_adts_stream,
                               (uint32_t)sizeof(qemu_adts_stream), 128u,
                               wrap_aac_feed, wrap_aac_fin, wrap_aac_pull,
                               NULL, &crc, "adts feed progress");
    check(total == 2048u, "adts aac decoded 2048 pairs");
    check(crc == QEMU_CRC_ADTS, "adts aac decoded PCM CRC-32C");

    /* 6a. M4A AAC */
    den_aac_init(&s_dec.aac);
    crc = 0u;
    total = run_decoder_stream(&s_dec.aac, qemu_aac_m4a_stream,
                               (uint32_t)sizeof(qemu_aac_m4a_stream), 256u,
                               wrap_aac_feed, wrap_aac_fin, wrap_aac_pull,
                               NULL, &crc, "aac m4a feed progress");
    check(total == 1024u, "aac m4a gapless 1024 pairs");
    check(crc == QEMU_CRC_AAC_M4A, "aac m4a decoded PCM CRC-32C");

    /* 6b. ALAC M4A */
    den_alac_init(&s_dec.alac);
    crc = 0u;
    total = run_decoder_stream(&s_dec.alac, qemu_alac_m4a_stream,
                               (uint32_t)sizeof(qemu_alac_m4a_stream), 256u,
                               wrap_alac_feed, wrap_alac_fin, wrap_alac_pull,
                               NULL, &crc, "alac m4a feed progress");
    check(total == 1024u, "alac m4a 1024 pairs");
    check(crc == QEMU_CRC_ALAC_M4A, "alac m4a decoded PCM CRC-32C");

    /* ReplayGain through the equaliser: the scalar is a cut, so the output of
     * a DC block is attenuated and nothing clips. */
    check(den_audio_eq_init(&s_eq, DEN_AUDIO_EQ_RATE_44100) == 1,
          "eq init for replaygain");
    check(den_audio_eq_set_replaygain(&s_eq, rg.track_q29, 1u) == 1,
          "eq replaygain -6dB accepted");
    check(den_audio_eq_set_enabled(&s_eq, 1u) == 1,
          "eq enabled for replaygain");
    for (p = 0u; p < 64u; ++p)
        block[p] = (p & 1u) != 0u ? 16000 : -16000;
    {
        uint32_t before = den_audio_eq_clipped(&s_eq);
        uint32_t multiplies = den_audio_eq_multiplies(&s_eq);
        (void)den_audio_eq_apply(&s_eq, block, 64u);
        check(den_audio_eq_clipped(&s_eq) == before,
              "replaygain scaling clips nothing");
        check(den_audio_eq_multiplies(&s_eq) == multiplies + 64u,
              "replaygain scaling multiplies every sample");
        check(block[0] > -16000 && block[0] < 0 && block[1] > 0 &&
              block[1] < 16000,
              "replaygain -6dB attenuates both signs");
    }
}

/* --- 8. Model queue + playback ------------------------------------------ */

static void smoke_model(void)
{
    den_model_track slots[4];
    static const den_model_track init_tracks[3] = { 10u, 20u, 30u };
    den_model_queue q;
    den_model_playback pb;
    den_model_track cur = DEN_MODEL_TRACK_NONE;

    qemu_puts("[8/15] model queue & playback...\n");
    check(den_model_queue_init(&q, slots, 4u) == 1, "queue init");
    check(den_model_queue_set(&q, init_tracks, 3u) == 1, "queue set");
    check(den_model_queue_playing(&q, &cur) == 1 && cur == 10u, "queue playing 0");
    check(den_model_queue_pick_up(&q, 2u) == 1 &&
          den_model_queue_carry_move(&q, -1) == 1 &&
          den_model_queue_carry_drop(&q) == 1 &&
          den_model_queue_row(&q, 1u, &cur) == 1 && cur == 30u,
          "queue carry reorder");
    check(den_model_queue_advance(&q) == 1 &&
          den_model_queue_playing(&q, &cur) == 1 && cur == 30u,
          "queue advance");

    check(den_model_playback_init(&pb) == 1 &&
          den_model_playback_start(&pb) == 1 &&
          den_model_playback_advance(&pb, 2500u) == 1 &&
          den_model_playback_elapsed(&pb) == 2500u,
          "playback elapsed advance");
}

/* --- 9. Storage block & MSC CBW state machine --------------------------- */

typedef struct {
    uint8_t ep0[64];
    uint16_t ep0_len;
    uint8_t configured;
    uint8_t tx_pending;
    uint8_t rx_pending;
    const uint8_t *tx_ptr;
    uint32_t tx_len;
    uint8_t *rx_ptr;
    uint32_t rx_len;
    uint8_t last_tx[128];
} msc_sim;

static msc_sim s_usb;
static struct den_msc s_msc;
static uint8_t s_msc_sector0[512];

static bool msc_ep0_tx(void *ctx, const uint8_t *data, uint16_t len)
{
    msc_sim *u = (msc_sim *)ctx;
    if (len > sizeof(u->ep0))
        return false;
    memcpy(u->ep0, data, len);
    u->ep0_len = len;
    return true;
}
static void msc_ep0_stall(void *ctx) { (void)ctx; }
static void msc_ep0_ack(void *ctx) { (void)ctx; }
static void msc_set_addr(void *ctx, uint8_t addr) { (void)ctx; (void)addr; }
static void msc_cfg_eps(void *ctx, bool c) { ((msc_sim *)ctx)->configured = c ? 1u : 0u; }
static bool msc_bulk_tx(void *ctx, const uint8_t *d, uint32_t len)
{
    msc_sim *u = (msc_sim *)ctx;
    if (u->tx_pending != 0u)
        return false;
    u->tx_ptr = d;
    u->tx_len = len;
    u->tx_pending = 1u;
    if (len <= sizeof(u->last_tx))
        memcpy(u->last_tx, d, len);
    return true;
}
static bool msc_bulk_rx(void *ctx, uint8_t *d, uint32_t len)
{
    msc_sim *u = (msc_sim *)ctx;
    if (u->rx_pending != 0u)
        return false;
    u->rx_ptr = d;
    u->rx_len = len;
    u->rx_pending = 1u;
    return true;
}
static void msc_bulk_stall(void *ctx, uint8_t ep, bool stalled)
{
    (void)ctx;
    (void)ep;
    (void)stalled;
}
static bool msc_disk_read(void *ctx, uint64_t sec, uint32_t cnt, void *buf)
{
    uint32_t i;
    (void)ctx;
    (void)sec;
    for (i = 0u; i < cnt; ++i)
        memcpy((uint8_t *)buf + i * 512u, s_msc_sector0, 512u);
    return true;
}

static void smoke_storage_msc(void)
{
    struct den_msc_usb usb;
    struct den_msc_disk disk;
    static const uint8_t setup_get_dev[8] = { 0x80u, 0x06u, 0x00u, 0x01u, 0x00u, 0x00u, 0x12u, 0x00u };
    static const uint8_t setup_set_cfg[8] = { 0x00u, 0x09u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    uint8_t cbw[31];

    qemu_puts("[9/15] storage block + USB MSC...\n");
    check(den_block_offset(DEN_BLOCK_4TB_SECTORS) == 4096000000000ull,
          "block 64-bit offset");

    memset(&s_usb, 0, sizeof(s_usb));
    memset(&usb, 0, sizeof(usb));
    usb.context = &s_usb;
    usb.ep0_tx = msc_ep0_tx;
    usb.ep0_stall = msc_ep0_stall;
    usb.ep0_ack = msc_ep0_ack;
    usb.set_address = msc_set_addr;
    usb.config_eps = msc_cfg_eps;
    usb.bulk_tx = msc_bulk_tx;
    usb.bulk_rx = msc_bulk_rx;
    usb.bulk_stall = msc_bulk_stall;

    memset(&disk, 0, sizeof(disk));
    disk.sector_count_512 = 2048u;
    disk.read_only = true;
    disk.read_512 = msc_disk_read;

    check(den_msc_init(&s_msc, &usb, &disk) == DEN_OK, "msc init");
    den_msc_set_speed(&s_msc, true);
    check(den_msc_handle_setup(&s_msc, setup_get_dev) == DEN_OK &&
          s_usb.ep0_len == 18u && s_usb.ep0[0] == 18u,
          "msc get device descriptor");
    check(den_msc_handle_setup(&s_msc, setup_set_cfg) == DEN_OK &&
          s_usb.configured == 1u,
          "msc set configuration");

    check(den_msc_poll(&s_msc) == DEN_OK && s_usb.rx_pending == 1u &&
          s_usb.rx_len >= 31u, "msc armed cbw rx");

    /* Send SCSI READ CAPACITY(10) CBW */
    memset(cbw, 0, sizeof(cbw));
    put_le32(cbw + 0, 0x43425355u); /* "USBC" */
    put_le32(cbw + 4, 0x12345678u); /* tag */
    put_le32(cbw + 8, 8u);          /* dCBWDataTransferLength */
    cbw[12] = 0x80u;                /* IN */
    cbw[14] = 10u;                  /* CDB length */
    cbw[15] = 0x25u;                /* READ CAPACITY(10) */

    memcpy(s_usb.rx_ptr, cbw, 31u);
    s_usb.rx_pending = 0u;
    den_msc_rx_done(&s_msc, 31u);
    check(den_msc_poll(&s_msc) == DEN_OK && s_usb.tx_pending == 1u &&
          s_usb.tx_len == 8u, "msc read capacity data stage");
    /* 2048 512-byte sectors -> 256 4096-byte logical blocks -> last LBA 255 = 0xFF */
    check(s_usb.last_tx[3] == 0xffu && s_usb.last_tx[6] == 0x10u && s_usb.last_tx[7] == 0x00u,
          "msc 4096-byte capacity reply");
    s_usb.tx_pending = 0u;
    den_msc_tx_done(&s_msc, 8u);
    check(den_msc_poll(&s_msc) == DEN_OK && s_usb.tx_pending == 1u &&
          s_usb.tx_len == 13u, "msc csw stage");
    check(get_le32(s_usb.last_tx + 0) == 0x53425355u && s_usb.last_tx[12] == 0u,
          "msc csw success");
}

/* --- 10. HFS+ B-tree, catalog, extents & filesystem --------------------- */

#define HFS_FS_BLOCK 512u
#define HFS_FS_BLOCKS 64u
#define HFS_FS_IMAGE_BYTES (HFS_FS_BLOCKS * HFS_FS_BLOCK)
#define HFS_FS_CATALOG_BLOCK 8u
#define HFS_FS_CATALOG_NODES 2u
#define HFS_FS_EXTENTS_BLOCK 16u
#define HFS_FS_EXTENTS_NODES 2u
#define HFS_FS_DATA_BLOCK 24u
#define HFS_FS_DATA_BLOCKS 2u
#define HFS_FS_DATA_BYTES (HFS_FS_DATA_BLOCKS * HFS_FS_BLOCK)
#define HFS_FS_NODE 2048u
#define HFS_FS_TREE_BLOCKS ((HFS_FS_CATALOG_NODES * HFS_FS_NODE) / HFS_FS_BLOCK)

static uint8_t s_hfs_fs_img[HFS_FS_IMAGE_BYTES];
static uint8_t s_hfs_scratch[DEN_HFS_SCRATCH_SIZE];

static int hfs_fs_read(void *ctx, uint64_t offset, void *buf, size_t len)
{
    (void)ctx;
    if (offset + len > sizeof(s_hfs_fs_img))
        return -1;
    memcpy(buf, s_hfs_fs_img + (size_t)offset, len);
    return 0;
}

struct node_builder {
    uint8_t *node;
    uint16_t size;
    uint16_t cursor;
    uint16_t count;
};

static void nb_init(struct node_builder *nb, uint8_t *node, uint16_t size,
                    int8_t kind, uint8_t height)
{
    memset(node, 0, size);
    node[8] = (uint8_t)kind;
    node[9] = height;
    nb->node = node;
    nb->size = size;
    nb->cursor = 14u;
    nb->count = 0u;
}

static void nb_add(struct node_builder *nb, const uint8_t *record, uint16_t length)
{
    uint16_t at = nb->cursor;
    memcpy(nb->node + at, record, length);
    nb->cursor = (uint16_t)(at + length);
    nb->node[nb->size - 2u * (nb->count + 1u)] = (uint8_t)(at >> 8);
    nb->node[nb->size - 2u * (nb->count + 1u) + 1u] = (uint8_t)at;
    nb->node[nb->size - 2u * (nb->count + 2u)] = (uint8_t)(nb->cursor >> 8);
    nb->node[nb->size - 2u * (nb->count + 2u) + 1u] = (uint8_t)nb->cursor;
    ++nb->count;
}

static void nb_finish(struct node_builder *nb)
{
    nb->node[10] = (uint8_t)(nb->count >> 8);
    nb->node[11] = (uint8_t)nb->count;
}

static uint16_t hfs_catalog_record(uint8_t *out, uint32_t parent,
                                   const char *name, const uint8_t *data,
                                   uint16_t data_length)
{
    uint16_t units = 0u;
    uint16_t key_length;
    uint16_t i;

    while (name[units] != '\0')
        ++units;
    key_length = (uint16_t)(6u + units * 2u);
    out[0] = (uint8_t)(key_length >> 8);
    out[1] = (uint8_t)key_length;
    put_be32(out + 2, parent);
    put_be16(out + 6, units);
    for (i = 0u; i < units; ++i)
        put_be16(out + 8u + i * 2u, (uint16_t)name[i]);
    memcpy(out + 2u + key_length, data, data_length);
    return (uint16_t)(2u + key_length + data_length);
}

static void hfs_folder_data(uint8_t *data, uint32_t cnid)
{
    memset(data, 0, 88u);
    put_be16(data + 0, DEN_HFS_RECORD_FOLDER);
    put_be32(data + 8, cnid);
    put_be32(data + 12, 0x12345678u);
    put_be32(data + 16, 0x23456789u);
    put_be16(data + 42, 0755u);
}

static void hfs_thread_data(uint8_t *data, uint16_t kind, uint32_t parent,
                            uint32_t cnid)
{
    memset(data, 0, 16u);
    put_be16(data + 0, kind);
    put_be32(data + 4, parent);
    put_be32(data + 8, cnid);
}

static void hfs_file_data(uint8_t *data, uint32_t cnid, uint32_t size,
                          uint32_t blocks, uint32_t start, uint32_t count)
{
    memset(data, 0, 248u);
    put_be16(data + 0, DEN_HFS_RECORD_FILE);
    put_be32(data + 8, cnid);
    put_be16(data + 42, 0644u);
    put_be64(data + 88, size);
    put_be32(data + 88 + 12, blocks);
    put_be32(data + 88 + 16, start);
    put_be32(data + 88 + 20, count);
}

static void hfs_btree_header_record(uint8_t *record, uint16_t depth,
                                    uint32_t root, uint32_t leaf_records,
                                    uint32_t first_leaf, uint32_t last_leaf,
                                    uint16_t node_size, uint16_t max_key,
                                    uint32_t total_nodes, uint32_t free_nodes,
                                    uint8_t compare_type)
{
    memset(record, 0, 106u);
    put_be16(record + 0, depth);
    put_be32(record + 2, root);
    put_be32(record + 6, leaf_records);
    put_be32(record + 10, first_leaf);
    put_be32(record + 14, last_leaf);
    put_be16(record + 18, node_size);
    put_be16(record + 20, max_key);
    put_be32(record + 22, total_nodes);
    put_be32(record + 26, free_nodes);
    record[37] = compare_type;
}

static void hfs_fs_build(void)
{
    uint8_t *vh;
    uint8_t *catalog;
    uint8_t *extents;
    uint8_t record[600];
    uint8_t data[248];
    struct node_builder nb;
    uint16_t length;
    uint32_t i;

    memset(s_hfs_fs_img, 0, sizeof(s_hfs_fs_img));
    vh = s_hfs_fs_img + DEN_HFS_VOLUME_HEADER_OFFSET;
    put_be16(vh + 0, 0x482bu);          /* 'H+' */
    put_be16(vh + 2, 4u);               /* version 4 */
    put_be32(vh + 4, 1u << 8);          /* kHFSVolumeUnmountedBit */
    put_be32(vh + 40, HFS_FS_BLOCK);    /* blockSize */
    put_be32(vh + 44, HFS_FS_BLOCKS);   /* totalBlocks */
    put_be32(vh + 48, 46u);             /* freeBlocks: 64 - (8 + 8 + 2) */

    /* Extents-overflow fork at 192: header node plus one unused node. */
    put_be64(vh + 192, (uint64_t)HFS_FS_EXTENTS_NODES * HFS_FS_NODE);
    put_be32(vh + 192 + 12, HFS_FS_TREE_BLOCKS);
    put_be32(vh + 192 + 16, HFS_FS_EXTENTS_BLOCK);
    put_be32(vh + 192 + 20, HFS_FS_TREE_BLOCKS);

    /* Catalog fork at 272: header node plus one leaf. */
    put_be64(vh + 272, (uint64_t)HFS_FS_CATALOG_NODES * HFS_FS_NODE);
    put_be32(vh + 272 + 12, HFS_FS_TREE_BLOCKS);
    put_be32(vh + 272 + 16, HFS_FS_CATALOG_BLOCK);
    put_be32(vh + 272 + 20, HFS_FS_TREE_BLOCKS);

    /* The file's data, a pattern the read is checked against. */
    for (i = 0u; i < HFS_FS_DATA_BYTES; ++i)
        s_hfs_fs_img[HFS_FS_DATA_BLOCK * HFS_FS_BLOCK + i] =
            (uint8_t)((i * 13u + 7u) & 0xffu);

    /* Extents B-tree: an empty tree (root 0, no records) is valid. */
    extents = s_hfs_fs_img + HFS_FS_EXTENTS_BLOCK * HFS_FS_BLOCK;
    nb_init(&nb, extents, HFS_FS_NODE, DEN_HFS_NODE_HEADER, 0u);
    hfs_btree_header_record(record, 0u, 0u, 0u, 0u, 0u, HFS_FS_NODE, 10u,
                            HFS_FS_EXTENTS_NODES, HFS_FS_EXTENTS_NODES - 1u,
                            0u);
    nb_add(&nb, record, 106u);
    nb_finish(&nb);

    /* Catalog header node. */
    catalog = s_hfs_fs_img + HFS_FS_CATALOG_BLOCK * HFS_FS_BLOCK;
    nb_init(&nb, catalog, HFS_FS_NODE, DEN_HFS_NODE_HEADER, 0u);
    hfs_btree_header_record(record, 1u, 1u, 6u, 1u, 1u, HFS_FS_NODE, 516u,
                            HFS_FS_CATALOG_NODES, HFS_FS_CATALOG_NODES - 2u,
                            0xcfu);
    nb_add(&nb, record, 106u);
    nb_finish(&nb);

    /*
     * Catalog leaf, records in the catalog's own order: parent id, then the
     * name under FastUnicodeCompare. The root folder's record is keyed on the
     * volume name under parent 1, as macOS writes it.
     */
    nb_init(&nb, catalog + HFS_FS_NODE, HFS_FS_NODE, DEN_HFS_NODE_LEAF, 1u);

    hfs_folder_data(data, DEN_HFS_ROOT_CNID);
    length = hfs_catalog_record(record, DEN_HFS_ROOT_PARENT, "DenPodTest", data, 88u);
    nb_add(&nb, record, length);

    hfs_thread_data(data, DEN_HFS_RECORD_FOLDER_THREAD, DEN_HFS_ROOT_PARENT,
                    DEN_HFS_ROOT_CNID);
    length = hfs_catalog_record(record, DEN_HFS_ROOT_CNID, "", data, 16u);
    nb_add(&nb, record, length);

    hfs_folder_data(data, 3u);
    length = hfs_catalog_record(record, DEN_HFS_ROOT_CNID, "Music", data, 88u);
    nb_add(&nb, record, length);

    hfs_thread_data(data, DEN_HFS_RECORD_FOLDER_THREAD, DEN_HFS_ROOT_CNID, 3u);
    length = hfs_catalog_record(record, 3u, "", data, 16u);
    nb_add(&nb, record, length);

    hfs_file_data(data, 4u, HFS_FS_DATA_BYTES, HFS_FS_DATA_BLOCKS,
                  HFS_FS_DATA_BLOCK, HFS_FS_DATA_BLOCKS);
    length = hfs_catalog_record(record, 3u, "track.bin", data, 248u);
    nb_add(&nb, record, length);

    hfs_thread_data(data, DEN_HFS_RECORD_FILE_THREAD, 3u, 4u);
    length = hfs_catalog_record(record, 4u, "", data, 16u);
    nb_add(&nb, record, length);

    nb_finish(&nb);
}

static void smoke_hfs_filesystem(void)
{
    struct den_hfs_filesystem fs;
    struct den_hfs_entry entry;
    struct den_hfs_catalog_iter iter;
    struct den_hfs_file file;
    uint8_t readback[HFS_FS_DATA_BYTES];
    size_t done = 0u;
    uint32_t i;
    int pattern_ok = 1;

    qemu_puts("[10/15] hfs+ btree/catalog/extents/filesystem...\n");
    hfs_fs_build();

    check(den_hfs_filesystem_mount(&fs, hfs_fs_read, NULL, 0u,
                                   sizeof(s_hfs_fs_img), s_hfs_scratch,
                                   sizeof(s_hfs_scratch)) == DEN_HFS_OK,
          "hfs filesystem mount");
    check(fs.volume.block_size == HFS_FS_BLOCK &&
          fs.volume.blocks == HFS_FS_BLOCKS,
          "hfs filesystem volume fields");
    check(fs.catalog.tree.header.node_size == HFS_FS_NODE &&
          fs.catalog.tree.header.leaf_records == 6u,
          "hfs catalog tree header");

    check(den_hfs_filesystem_lookup(&fs, "/", &entry) == DEN_HFS_OK &&
          entry.id == DEN_HFS_ROOT_CNID && entry.is_directory == 1,
          "hfs lookup /");
    check(den_hfs_filesystem_lookup(&fs, "/Music", &entry) == DEN_HFS_OK &&
          entry.id == 3u && entry.is_directory == 1,
          "hfs lookup /Music");
    check(den_hfs_filesystem_lookup(&fs, "/Music/track.bin", &entry)
              == DEN_HFS_OK &&
          entry.kind == DEN_HFS_RECORD_FILE && entry.data.size ==
              HFS_FS_DATA_BYTES,
          "hfs lookup /Music/track.bin");
    check(den_hfs_filesystem_lookup(&fs, "/Music/missing.bin", &entry)
              == DEN_HFS_ERR_NOT_FOUND,
          "hfs missing name refused");
    check(den_hfs_filesystem_lookup(&fs, "/Music/track.bin/inside", &entry)
              == DEN_HFS_ERR_NOT_DIR,
          "hfs path through a file refused");

    check(den_hfs_catalog_iterate(&fs.catalog, 3u, &iter, &entry) == 1 &&
          entry.id == 4u && entry.kind == DEN_HFS_RECORD_FILE,
          "hfs catalog iterate first");
    check(den_hfs_catalog_next(&fs.catalog, &iter, &entry) == 0,
          "hfs catalog iterate end");
    check(den_hfs_catalog_iterate(&fs.catalog, DEN_HFS_ROOT_CNID, &iter,
                                  &entry) == 1 &&
          entry.id == 3u,
          "hfs catalog iterate root first");
    check(den_hfs_catalog_next(&fs.catalog, &iter, &entry) == 0,
          "hfs catalog iterate root end");

    check(den_hfs_filesystem_open_file(&fs, "/Music/track.bin", &file)
              == DEN_HFS_OK &&
          file.id == 4u && file.size == HFS_FS_DATA_BYTES,
          "hfs open file");
    check(den_hfs_file_read(&file, 0u, readback, sizeof(readback), &done)
              == DEN_HFS_OK && done == sizeof(readback),
          "hfs file read");
    for (i = 0u; i < HFS_FS_DATA_BYTES; ++i) {
        if (readback[i] != (uint8_t)((i * 13u + 7u) & 0xffu))
            pattern_ok = 0;
    }
    check(pattern_ok == 1, "hfs file read is the data the extent names");
    check(den_hfs_file_read(&file, 0u, readback, sizeof(readback) + 1u, &done)
              == DEN_HFS_ERR_FORMAT,
          "hfs read past the fork end refused");
    check(den_hfs_filesystem_open_file(&fs, "/Music", &file)
              == DEN_HFS_ERR_IS_DIR,
          "hfs open a directory as a file refused");
}

/* --- 11. Bootloader verification & boot flow ---------------------------- */

static uint8_t s_boot_header[DEN_SECTOR_BYTES];
static uint8_t s_boot_manifest0[DEN_SECTOR_BYTES];
static uint8_t s_boot_manifest1[DEN_SECTOR_BYTES];
static uint8_t s_boot_state0[DEN_SECTOR_BYTES];
static uint8_t s_boot_state1[DEN_SECTOR_BYTES];
static uint8_t s_boot_image0[2048];
static uint8_t s_boot_image1[2048];

typedef struct {
    den_sector_io io;
} boot_ram;

static boot_ram s_boot_ram;

static uint8_t *boot_sector_ptr(uint64_t sector)
{
    uint64_t rel;

    if (sector < DEN_RECORDS_SECTOR)
        return NULL;
    rel = sector - DEN_RECORDS_SECTOR;
    if (rel == 0u)
        return s_boot_header;
    if (rel == 1u)
        return s_boot_manifest0;
    if (rel == 2u)
        return s_boot_manifest1;
    if (rel == 3u)
        return s_boot_state0;
    if (rel == 4u)
        return s_boot_state1;
    if (rel >= DEN_SEC_IMAGE0 && rel < DEN_SEC_IMAGE0 + 4u)
        return s_boot_image0 + (uint32_t)(rel - DEN_SEC_IMAGE0) * DEN_SECTOR_BYTES;
    if (rel >= DEN_SEC_IMAGE1 && rel < DEN_SEC_IMAGE1 + 4u)
        return s_boot_image1 + (uint32_t)(rel - DEN_SEC_IMAGE1) * DEN_SECTOR_BYTES;
    return NULL;
}

static den_refusal boot_ram_read(den_sector_io *self, uint64_t sector,
                                 uint32_t count, uint8_t *into)
{
    uint32_t i;

    (void)self;
    for (i = 0u; i < count; ++i) {
        const uint8_t *src = boot_sector_ptr(sector + i);
        if (src == NULL)
            return DEN_REFUSE_IO;
        memcpy(into + i * DEN_SECTOR_BYTES, src, DEN_SECTOR_BYTES);
    }
    return DEN_REFUSE_NONE;
}

static den_refusal boot_ram_write(den_sector_io *self, uint64_t sector,
                                  uint32_t count, const uint8_t *from)
{
    uint32_t i;

    (void)self;
    for (i = 0u; i < count; ++i) {
        uint8_t *dst = boot_sector_ptr(sector + i);
        /* Only the boot state is ever written by the flow, and only its two
         * record sectors; anything else is a bug the test should see. */
        if (dst == NULL ||
            (dst != s_boot_state0 && dst != s_boot_state1))
            return DEN_REFUSE_IO;
        memcpy(dst, from + i * DEN_SECTOR_BYTES, DEN_SECTOR_BYTES);
    }
    return DEN_REFUSE_NONE;
}

static void boot_ram_reset(void)
{
    memcpy(s_boot_header, qemu_boot_header, sizeof(s_boot_header));
    memcpy(s_boot_manifest0, qemu_boot_manifest0, sizeof(s_boot_manifest0));
    memcpy(s_boot_manifest1, qemu_boot_manifest1, sizeof(s_boot_manifest1));
    memcpy(s_boot_state0, qemu_boot_state_good0, sizeof(s_boot_state0));
    memcpy(s_boot_state1, qemu_boot_state_good1, sizeof(s_boot_state1));
    memcpy(s_boot_image0, qemu_boot_image0, sizeof(s_boot_image0));
    memcpy(s_boot_image1, qemu_boot_image1, sizeof(s_boot_image1));
    s_boot_ram.io.read = boot_ram_read;
    s_boot_ram.io.write = boot_ram_write;
    s_boot_ram.io.sector_bytes = DEN_SECTOR_BYTES;
}

static void boot_fix_crc(uint8_t *block)
{
    put_le32(block + DEN_RECORD_CRC_AT, 0u);
    put_le32(block + DEN_RECORD_CRC_AT,
             den_crc32c(0u, block, DEN_SECTOR_BYTES));
}

static void boot_load_state(const uint8_t *copy0, const uint8_t *copy1,
                            den_boot_state *state, den_boot_state_cache *cache)
{
    memcpy(s_boot_state0, copy0, DEN_SECTOR_BYTES);
    memcpy(s_boot_state1, copy1, DEN_SECTOR_BYTES);
    check(den_state_read(&s_boot_ram.io, state, cache) == DEN_REFUSE_NONE,
          "boot state read");
}

static void smoke_boot_verify(void)
{
    den_verify_context context;
    den_verified verified;
    den_boot_state state;
    den_boot_state_cache cache;
    den_boot_decision decision;
    uint8_t digest[32];
    uint32_t i;
    int digest_ok = 1;

    qemu_puts("[11/15] bootloader verify & boot flow...\n");
    boot_ram_reset();
    context.board_id = 0x00000001u; /* DEV_BOARD, as bootimage.py writes it */
    context.window.load_min = 0x08000000u;
    context.window.load_max = 0x08000000u + DEN_IMAGE_MAX_BYTES - 1u;

    /* The valid signed slot: the dev seed really is den_boot_key_public. */
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_NONE,
          "boot valid signed slot 0 verified");
    check(verified.slot == 0u && verified.load_address == 0x08000000u &&
          verified.image_length == 2048u,
          "boot verified fields");
    den_sha256_hash(s_boot_image0, sizeof(s_boot_image0), digest);
    for (i = 0u; i < 32u; ++i) {
        if (digest[i] != verified.image_sha256[i])
            digest_ok = 0;
    }
    check(digest_ok == 1, "boot digest is the image's own SHA-256");

    /* Corrupt image byte -> the digest no longer matches. */
    boot_ram_reset();
    s_boot_image0[100] ^= 0xffu;
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_DIGEST,
          "boot corrupt image refused with DIGEST");

    /* Wrong board in the manifest -> BOARD, before the signature. */
    boot_ram_reset();
    put_le32(s_boot_manifest0 + DEN_MANIFEST_BOARD_AT, 2u);
    boot_fix_crc(s_boot_manifest0);
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_BOARD,
          "boot wrong board refused with BOARD");

    /* Wrong key id -> KEY, still before the signature. */
    boot_ram_reset();
    put_le16(s_boot_manifest0 + DEN_MANIFEST_KEY_ID_AT, 0x1234u);
    boot_fix_crc(s_boot_manifest0);
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_KEY,
          "boot wrong key id refused with KEY");

    /* A flipped signature byte, CRC fixed so it is the arithmetic that fails. */
    boot_ram_reset();
    s_boot_manifest0[DEN_MANIFEST_SIGNATURE_AT] ^= 0x01u;
    boot_fix_crc(s_boot_manifest0);
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_SIGNATURE,
          "boot flipped signature refused with SIGNATURE");

    /* Length past the slot capacity -> RANGE. */
    boot_ram_reset();
    put_le32(s_boot_manifest0 + DEN_MANIFEST_LENGTH_AT, DEN_IMAGE_MAX_BYTES + 1u);
    boot_fix_crc(s_boot_manifest0);
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_RANGE,
          "boot out-of-range length refused with RANGE");

    /* A load address outside the memory window -> RANGE too. */
    boot_ram_reset();
    put_le32(s_boot_manifest0 + DEN_MANIFEST_LOAD_AT, 0x00001000u);
    boot_fix_crc(s_boot_manifest0);
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_RANGE,
          "boot load address outside the window refused with RANGE");

    /* Bad header magic, CRC fixed: the header is read first, so it is MAGIC. */
    boot_ram_reset();
    s_boot_header[0] ^= 0x01u;
    boot_fix_crc(s_boot_header);
    check(den_verify_slot(&s_boot_ram.io, &context, 0u, &verified)
              == DEN_REFUSE_MAGIC,
          "boot bad header magic refused with MAGIC");

    /* The boot flow: a good state boots slot 0 and builds its boot info. */
    boot_ram_reset();
    boot_load_state(qemu_boot_state_good0, qemu_boot_state_good1, &state,
                    &cache);
    check(den_boot_decide(&s_boot_ram.io, &context, &state, &cache,
                          &decision) == DEN_REFUSE_NONE,
          "boot decide on a good state");
    check(decision.slot == 0u && decision.verified.slot == 0u &&
          decision.info.verified == 1u,
          "boot decision names slot 0 and a verified image");

    /* DEN_SLOT_FAILED fallback: slot 0 failed, slot 1 is tried and takes over. */
    boot_load_state(qemu_boot_state_fallback0, qemu_boot_state_fallback1,
                    &state, &cache);
    check(den_boot_decide(&s_boot_ram.io, &context, &state, &cache,
                          &decision) == DEN_REFUSE_NONE,
          "boot decide falls back to the other slot");
    check(decision.slot == 1u && decision.verified.slot == 1u &&
          state.active_slot == 1u && state.attempts[1] == 1u,
          "boot fallback moved to slot 1 and counted the attempt");

    /* Three starts without a promotion mark a TRYING slot FAILED. */
    boot_load_state(qemu_boot_state_exhausted0, qemu_boot_state_exhausted1,
                    &state, &cache);
    check(den_boot_decide(&s_boot_ram.io, &context, &state, &cache,
                          &decision) == DEN_REFUSE_NONE,
          "boot decide after an exhausted slot");
    check(state.slot_state[0] == (uint16_t)DEN_SLOT_FAILED &&
          decision.slot == 1u,
          "boot exhausted slot marked FAILED, slot 1 chosen");
}

/* --- 12. Scheduler, watchdog, startup & time ---------------------------- */

static uint32_t s_time_us;

static den_time_t fake_time_read(void)
{
    return (den_time_t)s_time_us;
}

static int text_eq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

typedef struct {
    den_sched_participant part; /* first member: the step casts back to this */
    uint32_t cost_us;
} sched_part;

static void sched_part_step(den_sched_participant *self, den_time_t deadline)
{
    sched_part *part = (sched_part *)self;
    (void)deadline;
    s_time_us += part->cost_us;
}

typedef struct {
    den_startup_step step; /* first member: the step casts back to this */
    uint32_t remaining;
    uint32_t need_mask;
    uint32_t *done_mask;
    uint32_t bit;
} start_part;

static den_err start_part_step(den_startup_step *self, den_time_t deadline)
{
    start_part *part = (start_part *)self;
    (void)deadline;
    s_time_us += 10u;
    if (part->remaining > 0u) {
        --part->remaining;
        return DEN_ERR_BUSY;
    }
    if ((*part->done_mask & part->need_mask) != part->need_mask)
        return DEN_ERR_ARGUMENT; /* a later group ran before an earlier one */
    *part->done_mask |= part->bit;
    return DEN_OK;
}

static void start_part_init(start_part *part, const char *name, uint8_t group,
                            uint32_t remaining, uint32_t need_mask,
                            uint32_t *done_mask, uint32_t bit)
{
    part->step.name = name;
    part->step.timeout_us = 1000u;
    part->step.step = start_part_step;
    part->step.group = group;
    part->step.on_expiry = DEN_START_REFUSE;
    part->remaining = remaining;
    part->need_mask = need_mask;
    part->done_mask = done_mask;
    part->bit = bit;
}

static void smoke_sched_watchdog_startup(void)
{
    den_watchdog wd;
    den_sched sched;
    sched_part fast;
    sched_part slow;
    den_startup startup;
    start_part a;
    start_part b;
    start_part c;
    start_part late;
    start_part optional;
    uint32_t mask = 0u;
    uint32_t guard;
    den_err status = DEN_ERR_BUSY;
    const den_watchdog_report *slip;

    qemu_puts("[12/15] sched/watchdog/startup/time...\n");
    check(den_time_init(fake_time_read) == DEN_OK, "time init");
    s_time_us = 1000u;
    check(den_time_now() == 1000u, "time reads the injected source");
    check(den_time_max_u32(5u, 9u) == 9u, "time max");
    check(den_time_add_us(0xfffffff0u, 0x20u) == 0x10u, "time add wraps");
    check(den_time_reached(0x10u, 0xfffffff0u) == 1,
          "time reached across a wrap");

    den_watchdog_init(&wd, NULL);
    check(den_sched_init(&sched, &wd, DEN_SCHED_PASS_DEADLINE_US) == DEN_OK,
          "sched init");
    check(den_sched_add(&sched, NULL) == DEN_ERR_ARGUMENT,
          "sched refuses a null participant");
    fast.part.name = "fast";
    fast.part.slice_us = 1000u;
    fast.part.step = sched_part_step;
    fast.cost_us = 100u;
    check(den_sched_add(&sched, &fast.part) == DEN_OK, "sched add fast");
    s_time_us = 2000u;
    den_sched_pass(&sched);
    check(den_watchdog_slice_slips(&wd) == 0u &&
          den_watchdog_pass_slips(&wd) == 0u,
          "a cooperative pass has no slips");
    check(den_sched_passes(&sched) == 1u &&
          den_sched_record_of(&sched, 0u)->last_us == 100u,
          "the pass measured the participant");

    slow.part.name = "slow";
    slow.part.slice_us = 1000u;
    slow.part.step = sched_part_step;
    slow.cost_us = 5000u;
    check(den_sched_add(&sched, &slow.part) == DEN_OK, "sched add slow");
    den_sched_pass(&sched);
    check(den_watchdog_slice_slips(&wd) == 1u,
          "the slow participant is one slip");
    check(den_watchdog_worst(&wd) != NULL &&
          text_eq(den_watchdog_worst(&wd), "slow"),
          "the watchdog names the culprit");
    slip = den_watchdog_slip(&wd, 0u);
    check(slip != NULL && slip->kind == DEN_WATCHDOG_SLICE &&
          slip->declared_us == 1000u && slip->actual_us == 5000u,
          "the slip report carries both numbers");
    check(den_sched_record_of(&sched, 1u)->slips == 1u,
          "the scheduler recorded the slip");

    /* Startup: two steps in group 0 and one in group 1, and the group-1 step
     * refuses to finish until both of them have. A pass therefore proves the
     * group barrier, not only that the steps ran. */
    check(den_startup_init(&startup) == DEN_OK, "startup init");
    mask = 0u;
    start_part_init(&a, "group0-a", 0u, 2u, 0u, &mask, 1u);
    start_part_init(&b, "group0-b", 0u, 1u, 0u, &mask, 2u);
    start_part_init(&c, "group1-c", 1u, 0u, 3u, &mask, 4u);
    check(den_startup_add(&startup, &a.step) == DEN_OK &&
          den_startup_add(&startup, &b.step) == DEN_OK &&
          den_startup_add(&startup, &c.step) == DEN_OK,
          "startup added three steps");
    for (guard = 0u; guard < 32u; ++guard) {
        status = den_startup_poll(&startup, den_time_now());
        if (status == DEN_OK || status == DEN_ERR_TIMEOUT)
            break;
    }
    check(status == DEN_OK && den_startup_outcome(&startup) == DEN_START_OK,
          "startup finished in order");
    check(mask == 7u, "every startup step completed, group 1 after group 0");
    check(den_startup_polls(&startup) >= 3u, "startup needed several polls");

    /* A step that never finishes: the limit is a refusal, not a longer wait. */
    check(den_startup_init(&startup) == DEN_OK, "startup re-init");
    late.step.name = "late";
    late.step.timeout_us = 100u;
    late.step.step = start_part_step;
    late.step.group = 0u;
    late.step.on_expiry = DEN_START_REFUSE;
    late.remaining = 1000u;
    late.need_mask = 0u;
    late.done_mask = &mask;
    late.bit = 8u;
    check(den_startup_add(&startup, &late.step) == DEN_OK,
          "startup added the late step");
    for (guard = 0u; guard < 32u; ++guard) {
        status = den_startup_poll(&startup, den_time_now());
        if (status != DEN_ERR_BUSY)
            break;
    }
    check(status == DEN_ERR_TIMEOUT &&
          den_startup_outcome(&startup) == DEN_START_REFUSED,
          "a step past its limit refuses the sequence");
    check(den_startup_failed_step(&startup) != NULL &&
          text_eq(den_startup_failed_step(&startup), "late"),
          "startup names the step that overran");

    /* The same overrun with DEGRADE: the sequence finishes, degraded. */
    check(den_startup_init(&startup) == DEN_OK, "startup init for degrade");
    optional = late;
    optional.step.name = "optional";
    optional.step.on_expiry = DEN_START_DEGRADE;
    check(den_startup_add(&startup, &optional.step) == DEN_OK,
          "startup added the optional step");
    for (guard = 0u; guard < 32u; ++guard) {
        status = den_startup_poll(&startup, den_time_now());
        if (status != DEN_ERR_BUSY)
            break;
    }
    check(status == DEN_OK &&
          den_startup_outcome(&startup) == DEN_START_DEGRADED,
          "a degradable overrun finishes degraded");
}

/* --- 13. ATA LBA48 (> 2 TiB) & den_disk ---------------------------------- */

struct tf_entry {
    uint8_t reg;
    uint8_t value;
};

static struct tf_entry s_tf_history[48];
static uint32_t s_tf_history_len;
static uint8_t s_ata_status;
static uint8_t s_ata_ident_data[512];
static uint32_t s_ata_ident_index;
static uint8_t s_ata_data_mode; /* 0 none, 1 identify, 2 sector read */
static uint64_t s_ata_data_sector;
static uint32_t s_ata_data_left;
static uint32_t s_ata_data_index;
static uint8_t s_ata_last_command;
static uint8_t s_ata_last_task[6];
static uint64_t s_ata_last_sector;
static uint32_t s_ata_last_count;
static uint32_t s_ata_commands;
static uint32_t s_ata_clock_ms;
static uint8_t s_ata_busy_forever;

static uint8_t fake_sector_byte(uint64_t sector, uint32_t index)
{
    uint32_t low = (uint32_t)sector;
    uint32_t high = (uint32_t)(sector >> 32);
    return (uint8_t)((low * 7u + index) ^ high ^ (low >> 9));
}

static uint8_t ata_fake_in8(void *ctx, enum den_ata_reg reg)
{
    (void)ctx;
    if (reg == DEN_ATA_REG_STATUS || reg == DEN_ATA_REG_ALT_STATUS)
        return s_ata_busy_forever != 0u ? 0x80u : s_ata_status;
    if (reg == DEN_ATA_REG_DATA) {
        if (s_ata_data_mode == 1u) {
            uint8_t value = s_ata_ident_data[s_ata_ident_index];
            ++s_ata_ident_index;
            if (s_ata_ident_index == sizeof(s_ata_ident_data))
                s_ata_status = 0x40u; /* DRDY, DRQ dropped */
            return value;
        }
        if (s_ata_data_mode == 2u) {
            uint8_t value = fake_sector_byte(s_ata_data_sector, s_ata_data_index);
            ++s_ata_data_index;
            if (s_ata_data_index == 512u) {
                s_ata_data_index = 0u;
                ++s_ata_data_sector;
                if (s_ata_data_left > 0u)
                    --s_ata_data_left;
                s_ata_status = s_ata_data_left == 0u ? 0x40u : 0x48u;
            }
            return value;
        }
        return 0u;
    }
    /* The signature registers are zero: a plain ATA drive, not ATAPI. */
    return 0u;
}

static int tf_last(uint32_t end, uint8_t reg, uint8_t *value)
{
    uint32_t i = end;

    while (i > 0u) {
        --i;
        if (s_tf_history[i].reg == reg) {
            *value = s_tf_history[i].value;
            return 1;
        }
    }
    return 0;
}

static void ata_issue_read(uint8_t command)
{
    uint8_t l0 = 0u, l1 = 0u, l2 = 0u, l3 = 0u, count = 0u;
    uint8_t h0 = 0u, h1 = 0u, h2 = 0u, count_hi = 0u;
    uint32_t i;

    (void)tf_last(s_tf_history_len, DEN_ATA_REG_COUNT, &count);
    (void)tf_last(s_tf_history_len, DEN_ATA_REG_LBA0, &l0);
    (void)tf_last(s_tf_history_len, DEN_ATA_REG_LBA1, &l1);
    (void)tf_last(s_tf_history_len, DEN_ATA_REG_LBA2, &l2);
    (void)tf_last(s_tf_history_len, DEN_ATA_REG_LBA3, &l3);

    if (command == 0x24u) {
        uint32_t last_lba3 = 0u;
        for (i = 0u; i < s_tf_history_len; ++i) {
            if (s_tf_history[i].reg == (uint8_t)DEN_ATA_REG_LBA3)
                last_lba3 = i;
        }
        (void)tf_last(last_lba3, DEN_ATA_REG_COUNT, &count_hi);
        (void)tf_last(last_lba3, DEN_ATA_REG_LBA0, &h0);
        (void)tf_last(last_lba3, DEN_ATA_REG_LBA1, &h1);
        (void)tf_last(last_lba3, DEN_ATA_REG_LBA2, &h2);
        s_ata_last_sector = ((uint64_t)h2 << 40) | ((uint64_t)h1 << 32) |
                            ((uint64_t)h0 << 24) | ((uint64_t)l2 << 16) |
                            ((uint64_t)l1 << 8) | (uint64_t)l0;
        s_ata_last_count = ((uint32_t)count_hi << 8) | count;
        s_ata_last_task[0] = l0;
        s_ata_last_task[1] = l1;
        s_ata_last_task[2] = l2;
        s_ata_last_task[3] = h0;
        s_ata_last_task[4] = h1;
        s_ata_last_task[5] = h2;
    } else {
        s_ata_last_sector = ((uint64_t)(l3 & 0x0fu) << 24) |
                            ((uint64_t)l2 << 16) | ((uint64_t)l1 << 8) |
                            (uint64_t)l0;
        s_ata_last_count = count == 0u ? 256u : (uint32_t)count;
    }

    s_ata_data_sector = s_ata_last_sector;
    s_ata_data_left = s_ata_last_count;
    s_ata_data_index = 0u;
    s_ata_data_mode = 2u;
    s_ata_status = 0x48u; /* DRDY | DRQ */
}

static void ata_fake_out8(void *ctx, enum den_ata_reg reg, uint8_t value)
{
    (void)ctx;
    if (reg != DEN_ATA_REG_STATUS) {
        if (s_tf_history_len < 48u) {
            s_tf_history[s_tf_history_len].reg = (uint8_t)reg;
            s_tf_history[s_tf_history_len].value = value;
            ++s_tf_history_len;
        }
        return;
    }

    ++s_ata_commands;
    s_ata_last_command = value;
    if (value == 0xecu) {
        s_ata_ident_index = 0u;
        s_ata_data_mode = 1u;
        s_ata_status = 0x48u;
    } else if (value == 0x20u || value == 0x24u) {
        ata_issue_read(value);
    }
    s_tf_history_len = 0u;
}

static uint32_t ata_fake_clock(void *ctx)
{
    (void)ctx;
    ++s_ata_clock_ms;
    return s_ata_clock_ms;
}

/* One ATA string field: the drive stores each 16-bit word byte-swapped. */
static void ata_string_field(uint8_t *data, uint32_t word, const char *text)
{
    uint32_t i = 0u;

    while (text[i] != '\0') {
        uint8_t first = (uint8_t)text[i];
        uint8_t second = text[i + 1u] != '\0' ? (uint8_t)text[i + 1u] : (uint8_t)' ';
        data[word * 2u + i] = second;
        data[word * 2u + i + 1u] = first;
        i += 2u;
    }
}

static void ata_build_identify(uint64_t sectors, uint8_t lba48)
{
    memset(s_ata_ident_data, 0, sizeof(s_ata_ident_data));
    put_le16(s_ata_ident_data + 0u * 2u, 0x0040u); /* fixed device */
    put_le16(s_ata_ident_data + 60u * 2u, (uint16_t)sectors);
    put_le16(s_ata_ident_data + 61u * 2u, (uint16_t)(sectors >> 16));
    if (lba48 != 0u) {
        put_le16(s_ata_ident_data + 83u * 2u, 0x2400u); /* LBA48 + flush ext */
        put_le16(s_ata_ident_data + 100u * 2u, (uint16_t)sectors);
        put_le16(s_ata_ident_data + 101u * 2u, (uint16_t)(sectors >> 16));
        put_le16(s_ata_ident_data + 102u * 2u, (uint16_t)(sectors >> 32));
        put_le16(s_ata_ident_data + 103u * 2u, (uint16_t)(sectors >> 48));
    }
    ata_string_field(s_ata_ident_data, 10u, "0000000001");
    ata_string_field(s_ata_ident_data, 23u, "1.0");
    ata_string_field(s_ata_ident_data, 27u, "QEMU FAKE ATA");
}

static void smoke_ata_disk(void)
{
    struct den_ata ata;
    struct den_ata_ident ident;
    struct den_ata_ident small;
    struct den_ata_request request;
    struct den_disk disk;
    uint8_t buf[1024];
    uint32_t i;
    int data_ok = 1;

    qemu_puts("[13/15] ATA LBA48 > 2 TiB & den_disk...\n");
    s_ata_clock_ms = 0u;
    s_ata_busy_forever = 0u;
    s_ata_status = 0x40u; /* DRDY */
    s_ata_commands = 0u;
    s_tf_history_len = 0u;
    s_ata_data_mode = 0u;
    s_ata_ident_index = 0u;
    ata_build_identify(0x200000000ull, 1u); /* 4 TiB */

    memset(&ata, 0, sizeof(ata));
    ata.port.in8 = ata_fake_in8;
    ata.port.out8 = ata_fake_out8;
    ata.clock = ata_fake_clock;
    ata.limit_ms = DEN_ATA_ANSWER_MS;

    check(den_ata_identify(&ata, &ident) == DEN_ATA_OK, "ata identify");
    check(ident.sectors == 0x200000000ull && ident.lba48 == 1u &&
          ident.flush_ext == 1u && ident.sector_bytes == 512u,
          "ata identify fields");
    check(text_eq(ident.model, "QEMU FAKE ATA"), "ata identify model string");

    /* Below the 28-bit line the old opcode is used even on a 48-bit drive. */
    check(den_ata_read(&ata, &ident, 5u, 1u, buf) == DEN_ATA_OK,
          "ata lba28 read");
    check(s_ata_last_command == 0x20u && s_ata_last_sector == 5u &&
          s_ata_last_count == 1u,
          "ata lba28 issue: READ SECTORS 0x20, sector 5");

    /* Above 2 TiB only the 48-bit command can name the sector. */
    check(den_ata_read(&ata, &ident, 0x100001000ull, 2u, buf) == DEN_ATA_OK,
          "ata lba48 read above 2 TiB");
    check(s_ata_last_command == 0x24u &&
          s_ata_last_sector == 0x100001000ull && s_ata_last_count == 2u,
          "ata lba48 issue: READ SECTORS EXT 0x24, sector 0x100001000");
    check(den_block_join_lba48(s_ata_last_task) == 0x100001000ull,
          "ata lba48 task file carries the sector");
    for (i = 0u; i < sizeof(buf); ++i) {
        if (buf[i] != fake_sector_byte(0x100001000ull + i / 512u, i % 512u))
            data_ok = 0;
    }
    check(data_ok == 1, "ata lba48 data is the addressed sectors");

    /* den_disk over the same drive, a window above 2 TiB. */
    check(den_disk_init(&disk, &ata, &ident, 0x100001000ull << 9, 1024u,
                        NULL, NULL) == 0,
          "disk init above 2 TiB");
    check(den_disk_read(&disk, 0u, buf, sizeof(buf)) == 0,
          "disk reads 1024 bytes");
    check(s_ata_last_sector == 0x100001000ull && s_ata_last_count == 2u,
          "disk issued one two-sector LBA48 command");
    data_ok = 1;
    for (i = 0u; i < sizeof(buf); ++i) {
        if (buf[i] != fake_sector_byte(0x100001000ull + i / 512u, i % 512u))
            data_ok = 0;
    }
    check(data_ok == 1, "disk data is the addressed sectors");
    check(den_disk_read(&disk, 1u, buf, 4u) == 0 &&
          s_ata_last_sector == 0x100001000ull && s_ata_last_count == 1u,
          "disk partial read bounces one sector");
    check(buf[0] == fake_sector_byte(0x100001000ull, 1u) &&
          buf[3] == fake_sector_byte(0x100001000ull, 4u),
          "disk partial read is the right slice");

    /* A 28-bit-only identification cannot name the sector: PARAM, and the
     * port is never touched. */
    small = ident;
    small.lba48 = 0u;
    small.sectors = 0x10000000ull;
    s_ata_commands = 0u;
    check(den_ata_begin(&request, &ata, &small, 0x10000000ull, 1u, buf)
              == DEN_ATA_PARAM,
          "ata refuses an LBA48 sector on a 28-bit drive");
    check(s_ata_commands == 0u, "the refused request wrote no command");

    /* A drive that never leaves BSY: §10.9's limit is a refusal. */
    s_ata_busy_forever = 1u;
    s_ata_commands = 0u;
    check(den_ata_read(&ata, &ident, 0u, 1u, buf) == DEN_ATA_TIMEOUT,
          "ata timeout is a refusal");
    check(s_ata_commands == 0u, "the timed-out request wrote no command");
    s_ata_busy_forever = 0u;
}

/* --- 14. Model library over an in-memory DNIX index -------------------- */

#define LIB_REC_OFF 4096u
#define LIB_TEXT_OFF 8192u
#define LIB_ORDER_OFF 12288u
#define LIB_ANCHOR_OFF 16384u

static uint8_t s_library_blob[32768];
static uint8_t s_library_pages[4u * DEN_INDEX_PAGE_BYTES];
static uint32_t s_library_tags[4u];

static int library_read(void *ctx, uint64_t offset, void *buf, size_t len)
{
    (void)ctx;
    if (offset + len > sizeof(s_library_blob))
        return -1;
    memcpy(buf, s_library_blob + (size_t)offset, len);
    return 0;
}

static void library_record(uint32_t number, uint64_t hash, uint32_t path,
                           uint32_t artist, uint32_t album, uint32_t title,
                           uint32_t length, uint32_t duration, uint16_t track,
                           uint8_t format, uint8_t bitrate, uint32_t album_id,
                           uint32_t artist_id)
{
    uint8_t *at = s_library_blob + LIB_REC_OFF + number * DEN_INDEX_RECORD_BYTES;

    put_le64(at + 0, hash);
    put_le32(at + 8, path);
    put_le32(at + 12, artist);
    put_le32(at + 16, album);
    put_le32(at + 20, title);
    put_le32(at + 24, length);
    put_le32(at + 28, duration);
    put_le16(at + 32, track);
    put_le16(at + 34, 1u);
    put_le16(at + 36, 2020u);
    at[38] = format;
    at[39] = bitrate;
    put_le32(at + 44, album_id);
    put_le32(at + 48, artist_id);
}

static void library_build(void)
{
    static const char *const path_text[4] = {
        "/Music/a.flac", "/Music/b.wav", "/Music/c.flac", "/Music/d.mp3"
    };
    static const char *const artist_text[2] = {
        "Alpha Artist", "Beta Artist"
    };
    static const char *const album_text[2] = {
        "First Album", "Second Album"
    };
    static const char *const title_text[4] = {
        "Alpha", "Bravo", "Charlie", "Delta"
    };
    static const uint32_t artist_order[4] = { 0u, 1u, 2u, 3u };
    static const uint32_t album_order[4] = { 0u, 2u, 3u, 1u };
    static const uint32_t title_order[4] = { 0u, 1u, 2u, 3u };
    static const uint32_t path_order[4] = { 0u, 1u, 2u, 3u };
    static const uint8_t formats[4] = { 1u, 3u, 1u, 5u };
    static const uint32_t album_ids[4] = { 100u, 101u, 100u, 100u };
    static const uint32_t artist_ids[4] = { 10u, 10u, 20u, 20u };
    uint32_t path_off[4];
    uint32_t artist_off[2];
    uint32_t album_off[2];
    uint32_t title_off[4];
    uint32_t cursor = 0u;
    uint32_t i;
    uint32_t o;

    memset(s_library_blob, 0, sizeof(s_library_blob));

    /* The text table, one NUL-terminated string after another. */
    for (i = 0u; i < 4u; ++i) {
        const char *text = path_text[i];
        path_off[i] = cursor;
        while (*text != '\0')
            s_library_blob[LIB_TEXT_OFF + cursor++] = (uint8_t)*text++;
        s_library_blob[LIB_TEXT_OFF + cursor++] = 0u;
    }
    for (i = 0u; i < 2u; ++i) {
        const char *text = artist_text[i];
        artist_off[i] = cursor;
        while (*text != '\0')
            s_library_blob[LIB_TEXT_OFF + cursor++] = (uint8_t)*text++;
        s_library_blob[LIB_TEXT_OFF + cursor++] = 0u;
    }
    for (i = 0u; i < 2u; ++i) {
        const char *text = album_text[i];
        album_off[i] = cursor;
        while (*text != '\0')
            s_library_blob[LIB_TEXT_OFF + cursor++] = (uint8_t)*text++;
        s_library_blob[LIB_TEXT_OFF + cursor++] = 0u;
    }
    for (i = 0u; i < 4u; ++i) {
        const char *text = title_text[i];
        title_off[i] = cursor;
        while (*text != '\0')
            s_library_blob[LIB_TEXT_OFF + cursor++] = (uint8_t)*text++;
        s_library_blob[LIB_TEXT_OFF + cursor++] = 0u;
    }

    for (i = 0u; i < 4u; ++i) {
        library_record(i, 0x100000000ull + i, path_off[i],
                       artist_off[artist_ids[i] == 10u ? 0u : 1u],
                       album_off[album_ids[i] == 100u ? 0u : 1u],
                       title_off[i], 1000u + i, 1000u + i * 3u,
                       (uint16_t)(i + 1u), formats[i], 40u, album_ids[i],
                       artist_ids[i]);
    }

    for (o = 0u; o < DEN_INDEX_ORDER_COUNT; ++o) {
        const uint32_t *order = o == DEN_INDEX_ORDER_ARTIST ? artist_order
                              : o == DEN_INDEX_ORDER_ALBUM ? album_order
                              : o == DEN_INDEX_ORDER_TITLE ? title_order
                              : path_order;
        for (i = 0u; i < 4u; ++i)
            put_le32(s_library_blob + LIB_ORDER_OFF + o * 4u * 4u + i * 4u,
                     order[i]);
    }

    /* Anchors: A starts at artist entry 0 (two records), B at entry 1 (two),
     * C..Z and the non-letter bucket are empty at the end. */
    for (i = 0u; i < DEN_INDEX_ANCHOR_COUNT; ++i) {
        uint32_t first = i == 0u ? 0u : (i == 1u ? 2u : 4u);
        uint32_t count = i < 2u ? 2u : 0u;
        put_le32(s_library_blob + LIB_ANCHOR_OFF + i * 8u, first);
        put_le32(s_library_blob + LIB_ANCHOR_OFF + i * 8u + 4u, count);
    }

    put_le32(s_library_blob + 0, DEN_INDEX_MAGIC);
    put_le16(s_library_blob + 4, DEN_INDEX_VERSION);
    put_le16(s_library_blob + 6, DEN_INDEX_HEADER_BYTES);
    put_le32(s_library_blob + 8, DEN_INDEX_PAGE_BYTES);
    put_le32(s_library_blob + 12, DEN_INDEX_PAGE_SHIFT);
    put_le32(s_library_blob + 16, DEN_INDEX_RECORD_BYTES);
    put_le32(s_library_blob + 20, 4u);
    put_le64(s_library_blob + 24, LIB_REC_OFF);
    put_le64(s_library_blob + 32, LIB_TEXT_OFF);
    put_le64(s_library_blob + 40, LIB_ORDER_OFF);
    put_le64(s_library_blob + 48, LIB_ANCHOR_OFF);
    put_le64(s_library_blob + 56, 20480u);
    put_le64(s_library_blob + 64, 20480u);
    put_le32(s_library_blob + 72, 0u);
    put_le32(s_library_blob + 76, 0u);
    put_le64(s_library_blob + 80, 4u * DEN_INDEX_RECORD_BYTES);
    put_le64(s_library_blob + 88, cursor);
    put_le64(s_library_blob + 96, DEN_INDEX_ORDER_COUNT * 4u * 4u);
    put_le64(s_library_blob + 104, DEN_INDEX_ANCHOR_COUNT * 8u);
}

static void smoke_model_library(void)
{
    struct den_index index;
    struct den_index_cache cache;
    struct den_model_library library;
    struct den_model_library_counts counts;
    struct den_model_library_view view;
    struct den_model_library_entry entry;
    struct den_model_library_track_info info;
    struct den_model_library_artist_albums cursor;
    den_model_track track = DEN_MODEL_TRACK_NONE;
    char text[64];
    uint32_t number = 1u;
    uint32_t letter_entry = 99u;

    qemu_puts("[14/15] model library over an in-memory DNIX index...\n");
    library_build();
    check(den_index_open(&index, library_read, NULL, sizeof(s_library_blob))
              == DEN_INDEX_OK,
          "library index open");
    check(den_index_cache_init(&cache, s_library_pages, s_library_tags, 4u)
              == DEN_INDEX_OK,
          "library cache init");
    check(den_model_library_open(&library, &index, &cache)
              == DEN_MODEL_LIBRARY_OK,
          "library open");
    check(den_model_library_counts(&library, &counts)
              == DEN_MODEL_LIBRARY_OK &&
          counts.tracks == 4u && counts.artists == 2u &&
          counts.albums == 2u && counts.formats[1] == 2u &&
          counts.formats[3] == 1u && counts.formats[5] == 1u,
          "library counts");

    check(den_model_library_reference(&library, 0u, &track)
              == DEN_MODEL_LIBRARY_OK &&
          den_model_library_number(&library, track, &number)
              == DEN_MODEL_LIBRARY_OK && number == 0u,
          "library reference roundtrip");
    check(den_model_library_track(&library, track, &info)
              == DEN_MODEL_LIBRARY_OK &&
          info.format == 1u && info.album_id == 100u && info.artist_id == 10u,
          "library track metadata");
    check(den_model_library_title(&library, track, text, sizeof(text))
              == DEN_MODEL_LIBRARY_OK && text_eq(text, "Alpha"),
          "library title text");
    check(den_model_library_artist_name(&library, track, text, sizeof(text))
              == DEN_MODEL_LIBRARY_OK && text_eq(text, "Alpha Artist"),
          "library artist text");
    check(den_model_library_album_name(&library, track, text, sizeof(text))
              == DEN_MODEL_LIBRARY_OK && text_eq(text, "First Album"),
          "library album text");
    check(den_model_library_path(&library, track, text, sizeof(text))
              == DEN_MODEL_LIBRARY_OK && text_eq(text, "/Music/a.flac"),
          "library path text");
    check(den_model_library_title(&library, track, text, 3u)
              == DEN_MODEL_LIBRARY_ERR_BUFFER,
          "library text refuses a short buffer");

    check(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS, &view)
              == DEN_MODEL_LIBRARY_OK,
          "library begin artists");
    check(den_model_library_next(&library, &view, &entry) == 1 &&
          entry.id == 10u && entry.tracks == 2u && entry.first == 0u,
          "library first artist");
    check(den_model_library_next(&library, &view, &entry) == 1 &&
          entry.id == 20u && entry.tracks == 2u && entry.first == 2u,
          "library second artist");
    check(den_model_library_next(&library, &view, &entry) == 0,
          "library artists end");

    check(den_model_library_begin(&library, DEN_MODEL_LIBRARY_ALBUMS, &view)
              == DEN_MODEL_LIBRARY_OK,
          "library begin albums");
    check(den_model_library_next(&library, &view, &entry) == 1 &&
          entry.id == 100u && entry.tracks == 3u,
          "library first album");
    check(den_model_library_next(&library, &view, &entry) == 1 &&
          entry.id == 101u && entry.tracks == 1u,
          "library second album");
    check(den_model_library_next(&library, &view, &entry) == 0,
          "library albums end");

    check(den_model_library_letter_entry(&library, 'A', &letter_entry)
              == DEN_MODEL_LIBRARY_OK && letter_entry == 0u,
          "library ladder A");
    check(den_model_library_letter_entry(&library, 'B', &letter_entry)
              == DEN_MODEL_LIBRARY_OK && letter_entry == 1u,
          "library ladder B");
    check(den_model_library_letter_entry(&library, 'C', &letter_entry)
              == DEN_MODEL_LIBRARY_OK && letter_entry == 1u,
          "library ladder C clamps to the last entry");
    check(den_model_library_letter_entry(&library, 'a', &letter_entry)
              == DEN_MODEL_LIBRARY_ERR_ARGUMENT,
          "library ladder refuses lower case");

    check(den_model_library_reference(&library, 0u, &track)
              == DEN_MODEL_LIBRARY_OK &&
          den_model_library_artist_albums_begin(&library, track, &cursor)
              == DEN_MODEL_LIBRARY_OK,
          "library artist albums begin");
    check(den_model_library_artist_albums_next(&library, &cursor, &entry) == 1 &&
          entry.id == 100u,
          "library artist album 100");
    check(den_model_library_artist_albums_next(&library, &cursor, &entry) == 1 &&
          entry.id == 101u,
          "library artist album 101");
    check(den_model_library_artist_albums_next(&library, &cursor, &entry) == 0,
          "library artist albums end");
}

/* --- 15. Index v1.1 + 4-way LRU, 32-bit queue/shuffle, ATA standby -----
 *
 * Wave 2C. Wave 1B added den_err.h to den_ata.h and Wave 1C widened
 * den_model_queue's capacity/count/head to uint32_t; subsystem 8 above needs
 * no change for either (its calls and values are width-identical), and this
 * subsystem exercises the wide forms on the target.
 *
 * den_board_6g_set_cpu_perf / den_board_6g_idle_us are deliberately NOT
 * called here, and den_board_6g.c is not in SMOKE_SOURCES: both write
 * S5L8702 hardware (CLKCON1 at 0x3C500004, Timer F/VIC0 for idle) and
 * versatilepb has no such MMIO, so linking them would dereference addresses
 * this machine does not have. Their write sequences stay host-tested only;
 * this subsystem remains free of S5L8702 MMIO writes.
 *
 * Every multi-byte field below is written byte by byte (put_le16/32/64), so
 * building the image is unaligned-safe under SCTLR.A=1 by construction.
 */

#define S15_BLOB_BYTES 204800u
#define S15_REC_OFF 4096u
#define S15_TEXT_OFF 8192u
#define S15_ORDER_OFF 12288u
#define S15_ANCHOR_OFF 16384u
#define S15_ADIR_OFF 20480u
#define S15_ALBUM_OFF 20512u
#define S15_AALBUMS_OFF 20584u
#define S15_HASH_OFF 20608u
#define S15_TAIL_OFF 20672u

static uint8_t s_smoke15_blob[S15_BLOB_BYTES];
static uint8_t s_smoke15_pages[16u * DEN_INDEX_PAGE_BYTES];
static uint32_t s_smoke15_tags[16u];
static den_model_track s_big_src[600];
static den_model_track s_big_slots[1024];
static den_model_playback_shuffle_entry s_shuffle[600];
static uint32_t s_seen[19u];
static uint32_t s_rand_state;

static int smoke15_read(void *ctx, uint64_t offset, void *buf, size_t len)
{
    (void)ctx;
    if (offset + (uint64_t)len > (uint64_t)sizeof(s_smoke15_blob))
        return -1;
    memcpy(buf, s_smoke15_blob + (size_t)offset, len);
    return 0;
}

static uint32_t smoke15_random(void *ctx, uint32_t limit)
{
    uint32_t v;

    (void)ctx;
    s_rand_state = s_rand_state * 1664525u + 1013904223u;
    v = (s_rand_state >> 16) & 0xffu;
    if (limit == 0u)
        return 0u;
    if (v >= limit)
        v = limit - 1u;
    return v;
}

static void smoke15_record(uint32_t number, uint64_t hash)
{
    uint8_t *at = s_smoke15_blob + S15_REC_OFF + number * DEN_INDEX_RECORD_BYTES;

    put_le64(at + 0, hash);
    put_le32(at + 8, 0u);
    put_le32(at + 12, 8u);
    put_le32(at + 16, 16u);
    put_le32(at + 20, 24u);
    put_le32(at + 24, 44144u);
    put_le32(at + 28, 1000u + number);
}

static void smoke_wave2c(void)
{
    static const uint32_t collide_pages[4] = { 0u, 16u, 32u, 48u };
    static const uint8_t collide_expect[4] = { 0x44u, 0xa1u, 0xb2u, 0xc3u };
    struct den_index idx15;
    struct den_index legacy;
    struct den_index_cache cache15;
    struct den_index_artist_dir adir;
    struct den_index_album_dir album;
    uint32_t first15 = 99u;
    uint32_t count15 = 99u;
    uint32_t record15 = 99u;
    uint32_t i;
    uint32_t p;
    uint32_t round;
    uint64_t misses_after_warmup;
    uint8_t byte15 = 0u;
    int lru_ok = 1;
    den_model_queue q15;
    den_model_track track15 = DEN_MODEL_TRACK_NONE;
    int queue_ok = 1;
    struct den_ata ata15;
    struct den_ata_ident ident15;
    struct den_ata_request req15;
    uint8_t buf15[512];
    den_ata_status st15 = DEN_ATA_BUSY;
    uint32_t guard15;
    int poll_ok = 0;

    qemu_puts("[15/15] index v1.1 dirs/hash + 4-way LRU + 32-bit queue/shuffle + ATA standby...\n");

    /* The v1.1 image: 4 records whose content hashes are not in record order,
     * 2 artists, 3 albums (artist 10 owns albums 0 and 1, artist 20 album 2),
     * and a hash index sorted by content_hash for the binary search. */
    memset(s_smoke15_blob, 0, sizeof(s_smoke15_blob));
    memset(s_smoke15_blob + 16u * DEN_INDEX_PAGE_BYTES, 0xa1, DEN_INDEX_PAGE_BYTES);
    memset(s_smoke15_blob + 32u * DEN_INDEX_PAGE_BYTES, 0xb2, DEN_INDEX_PAGE_BYTES);
    memset(s_smoke15_blob + 48u * DEN_INDEX_PAGE_BYTES, 0xc3, DEN_INDEX_PAGE_BYTES);
    smoke15_record(0u, 0x2000ull);
    smoke15_record(1u, 0x4000ull);
    smoke15_record(2u, 0x1000ull);
    smoke15_record(3u, 0x3000ull);
    memcpy(s_smoke15_blob + S15_TEXT_OFF + 0u, "/a.wav", 7u);
    memcpy(s_smoke15_blob + S15_TEXT_OFF + 8u, "Artist", 7u);
    memcpy(s_smoke15_blob + S15_TEXT_OFF + 16u, "Album", 6u);
    memcpy(s_smoke15_blob + S15_TEXT_OFF + 24u, "Song", 5u);
    for (p = 0u; p < DEN_INDEX_ORDER_COUNT; ++p) {
        for (i = 0u; i < 4u; ++i)
            put_le32(s_smoke15_blob + S15_ORDER_OFF + p * 16u + i * 4u, i);
    }
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 0u, 0u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 4u, 2u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 8u, 10u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 12u, 0u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 16u, 2u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 20u, 2u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 24u, 20u);
    put_le32(s_smoke15_blob + S15_ADIR_OFF + 28u, 2u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 0u, 0u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 4u, 2u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 8u, 100u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 12u, 10u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 16u, 0u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 24u, 2u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 28u, 1u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 32u, 101u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 36u, 10u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 40u, 2u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 48u, 3u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 52u, 1u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 56u, 102u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 60u, 20u);
    put_le32(s_smoke15_blob + S15_ALBUM_OFF + 64u, 3u);
    put_le32(s_smoke15_blob + S15_AALBUMS_OFF + 0u, 10u);
    put_le32(s_smoke15_blob + S15_AALBUMS_OFF + 4u, 0u);
    put_le32(s_smoke15_blob + S15_AALBUMS_OFF + 8u, 10u);
    put_le32(s_smoke15_blob + S15_AALBUMS_OFF + 12u, 1u);
    put_le32(s_smoke15_blob + S15_AALBUMS_OFF + 16u, 20u);
    put_le32(s_smoke15_blob + S15_AALBUMS_OFF + 20u, 2u);
    put_le64(s_smoke15_blob + S15_HASH_OFF + 0u, 0x1000ull);
    put_le32(s_smoke15_blob + S15_HASH_OFF + 8u, 2u);
    put_le64(s_smoke15_blob + S15_HASH_OFF + 16u, 0x2000ull);
    put_le32(s_smoke15_blob + S15_HASH_OFF + 24u, 0u);
    put_le64(s_smoke15_blob + S15_HASH_OFF + 32u, 0x3000ull);
    put_le32(s_smoke15_blob + S15_HASH_OFF + 40u, 3u);
    put_le64(s_smoke15_blob + S15_HASH_OFF + 48u, 0x4000ull);
    put_le32(s_smoke15_blob + S15_HASH_OFF + 56u, 1u);

    put_le32(s_smoke15_blob + 0, DEN_INDEX_MAGIC);
    put_le16(s_smoke15_blob + 4, DEN_INDEX_VERSION);
    put_le16(s_smoke15_blob + 6, DEN_INDEX_HEADER_BYTES);
    put_le32(s_smoke15_blob + 8, DEN_INDEX_PAGE_BYTES);
    put_le32(s_smoke15_blob + 12, DEN_INDEX_PAGE_SHIFT);
    put_le32(s_smoke15_blob + 16, DEN_INDEX_RECORD_BYTES);
    put_le32(s_smoke15_blob + 20, 4u);
    put_le64(s_smoke15_blob + 24, S15_REC_OFF);
    put_le64(s_smoke15_blob + 32, S15_TEXT_OFF);
    put_le64(s_smoke15_blob + 40, S15_ORDER_OFF);
    put_le64(s_smoke15_blob + 48, S15_ANCHOR_OFF);
    put_le64(s_smoke15_blob + 56, S15_TAIL_OFF);
    put_le64(s_smoke15_blob + 64, S15_TAIL_OFF);
    put_le32(s_smoke15_blob + 72, 0u);
    put_le32(s_smoke15_blob + 76, DEN_INDEX_HEADER_FLAG_DIRS);
    put_le64(s_smoke15_blob + 80, 4u * DEN_INDEX_RECORD_BYTES);
    put_le64(s_smoke15_blob + 88, 64u);
    put_le64(s_smoke15_blob + 96, DEN_INDEX_ORDER_COUNT * 4u * 4u);
    put_le64(s_smoke15_blob + 104, DEN_INDEX_ANCHOR_COUNT * 8u);
    put_le64(s_smoke15_blob + 112, 0u);
    put_le64(s_smoke15_blob + 120, 0u);
    put_le32(s_smoke15_blob + 128, 2u);
    put_le32(s_smoke15_blob + 132, 3u);
    put_le64(s_smoke15_blob + 168, S15_ADIR_OFF);
    put_le64(s_smoke15_blob + 176, 2u * DEN_INDEX_ARTIST_DIR_BYTES);
    put_le64(s_smoke15_blob + 184, S15_ALBUM_OFF);
    put_le64(s_smoke15_blob + 192, 3u * DEN_INDEX_ALBUM_DIR_BYTES);
    put_le64(s_smoke15_blob + 200, S15_AALBUMS_OFF);
    put_le64(s_smoke15_blob + 208, 3u * DEN_INDEX_ARTIST_ALBUM_BYTES);
    put_le64(s_smoke15_blob + 216, S15_HASH_OFF);
    put_le64(s_smoke15_blob + 224, 4u * DEN_INDEX_HASH_ENTRY_BYTES);

    check(den_index_open(&idx15, smoke15_read, NULL,
                         (uint64_t)sizeof(s_smoke15_blob)) == DEN_INDEX_OK,
          "v1.1 index open under SCTLR.A=1");
    check(den_index_has_dirs(&idx15) == 1, "v1.1 has_dirs == 1");
    check(den_index_open(&legacy, dnix_mem_read, NULL,
                         (uint64_t)sizeof(s_dnix_blob)) == DEN_INDEX_OK &&
          den_index_has_dirs(&legacy) == 0,
          "legacy v1 index has_dirs == 0");
    check(den_index_artist_dir_read(&idx15, 1u, &adir) == DEN_INDEX_OK &&
          adir.first == 2u && adir.tracks == 2u && adir.artist_id == 20u &&
          adir.first_record == 2u,
          "v1.1 artist_dir_read");
    check(den_index_artist_dir_read(&idx15, 2u, &adir) == DEN_INDEX_ERR_RANGE,
          "v1.1 artist_dir_read past the end refused");
    check(den_index_album_dir_read(&idx15, 2u, &album) == DEN_INDEX_OK &&
          album.first == 3u && album.tracks == 1u && album.album_id == 102u &&
          album.artist_id == 20u && album.first_record == 3u,
          "v1.1 album_dir_read");
    check(den_index_artist_albums_find(&idx15, 10u, &first15, &count15)
              == DEN_INDEX_OK && first15 == 0u && count15 == 2u,
          "v1.1 artist_albums_find artist 10");
    check(den_index_artist_albums_find(&idx15, 20u, &first15, &count15)
              == DEN_INDEX_OK && first15 == 2u && count15 == 1u,
          "v1.1 artist_albums_find artist 20");
    check(den_index_artist_albums_find(&idx15, 99u, &first15, &count15)
              == DEN_INDEX_ERR_RANGE && count15 == 0u,
          "v1.1 artist_albums_find miss is RANGE");
    check(den_index_hash_find(&idx15, 0x3000ull, &record15) == DEN_INDEX_OK &&
          record15 == 3u,
          "v1.1 hash_find locates record 3 by binary search");
    check(den_index_hash_find(&idx15, 0x9999ull, &record15)
              == DEN_INDEX_ERR_RANGE,
          "v1.1 hash_find miss is RANGE");

    /* 4-way LRU: pages 0, 16, 32, 48 all map to set 0 of a 16-slot cache
     * (4 sets x 4 ways). After one warmup pass they must stay resident
     * together: eight alternating rounds, zero further misses. */
    check(den_index_cache_init(&cache15, s_smoke15_pages, s_smoke15_tags, 16u)
              == DEN_INDEX_OK,
          "4-way LRU cache init (16 slots, 4 sets)");
    for (p = 0u; p < 4u; ++p) {
        uint64_t off = (uint64_t)collide_pages[p] * DEN_INDEX_PAGE_BYTES;
        if (den_index_cache_read(&cache15, &idx15, off, &byte15, 1u)
                != DEN_INDEX_OK ||
            byte15 != collide_expect[p])
            lru_ok = 0;
    }
    misses_after_warmup = cache15.misses;
    for (round = 0u; round < 8u; ++round) {
        for (p = 0u; p < 4u; ++p) {
            uint64_t off = (uint64_t)collide_pages[p] * DEN_INDEX_PAGE_BYTES;
            if (den_index_cache_read(&cache15, &idx15, off, &byte15, 1u)
                    != DEN_INDEX_OK ||
                byte15 != collide_expect[p])
                lru_ok = 0;
        }
    }
    check(lru_ok == 1, "4-way LRU colliding page bytes are the pages asked for");
    check(cache15.misses == misses_after_warmup,
          "4-way LRU: 0 colliding evictions after warmup");
    check(cache15.hits >= 32u, "4-way LRU: alternating rounds all hit");

    /* 32-bit ring queue: 600 rows, O(1) head moves, physical wrap past the
     * 1024-row storage end (head 599 + 500 appends wraps to slot 0). */
    for (i = 0u; i < 600u; ++i)
        s_big_src[i] = (den_model_track)(i + 1u);
    check(den_model_queue_init(&q15, s_big_slots, 1024u) == 1,
          "32-bit queue init capacity 1024");
    check(den_model_queue_set(&q15, s_big_src, 600u) == 1 &&
          den_model_queue_count(&q15) == 600u &&
          den_model_queue_playing(&q15, &track15) == 1 && track15 == 1u,
          "32-bit queue set 600 rows");
    check(den_model_queue_play_from(&q15, 599u) == 1 &&
          den_model_queue_count(&q15) == 1u && q15.head == 599u &&
          den_model_queue_playing(&q15, &track15) == 1 && track15 == 600u,
          "32-bit queue play_from moves head O(1) to row 599");
    for (i = 0u; i < 500u; ++i) {
        if (den_model_queue_append(&q15, (den_model_track)(1001u + i)) != 1)
            queue_ok = 0;
    }
    check(queue_ok == 1 && den_model_queue_count(&q15) == 501u,
          "32-bit queue append 500 wraps the ring");
    check(den_model_queue_row(&q15, 1u, &track15) == 1 && track15 == 1001u &&
          den_model_queue_row(&q15, 425u, &track15) == 1 && track15 == 1425u &&
          den_model_queue_row(&q15, 500u, &track15) == 1 && track15 == 1500u,
          "32-bit queue wrapped rows read back in play order");
    check(den_model_queue_advance(&q15) == 1 && q15.head == 600u &&
          den_model_queue_playing(&q15, &track15) == 1 && track15 == 1001u,
          "32-bit queue advance consumes the playing row");
    check(den_model_queue_play_from(&q15, 499u) == 1 &&
          den_model_queue_count(&q15) == 1u &&
          den_model_queue_playing(&q15, &track15) == 1 && track15 == 1500u,
          "32-bit queue play_from the last wrapped row");

    /* Blocked smart shuffle over 600 entries (blocks of 512 + 88): exact
     * permutation, no same-album/artist adjacency anywhere including the
     * block seam, and just-played entries form each block's suffix (rule 2,
     * since unique album/artist ids make every entry de-clump-equal). */
    for (i = 0u; i < 600u; ++i) {
        s_shuffle[i].track = (den_model_track)(i + 1u);
        s_shuffle[i].album_id = i + 1u;
        s_shuffle[i].artist_id = 600u - i;
        s_shuffle[i].album_id_valid = DEN_MODEL_SHUFFLE_ID_LEGACY;
        s_shuffle[i].artist_id_valid = DEN_MODEL_SHUFFLE_ID_LEGACY;
        s_shuffle[i].just_played = (i & 7u) == 0u ? 1u : 0u;
        s_shuffle[i].album_group = 0u;
        s_shuffle[i].artist_group = 0u;
    }
    s_rand_state = 0x12345678u;
    check(den_model_playback_smart_shuffle(s_shuffle, 600u, 777u, 888u, 1,
                                           smoke15_random, NULL) == 1,
          "smart shuffle 600 (blocked >512) runs");
    memset(s_seen, 0, sizeof(s_seen));
    {
        uint32_t perm_ok = 1u;
        uint32_t counted = 0u;

        for (i = 0u; i < 600u; ++i) {
            uint32_t idx = (uint32_t)(s_shuffle[i].track - 1u);
            uint32_t word;
            uint32_t mask;

            if (idx >= 600u) {
                perm_ok = 0u;
                continue;
            }
            word = idx >> 5;
            mask = 1u << (idx & 31u);
            if ((s_seen[word] & mask) != 0u)
                perm_ok = 0u;
            s_seen[word] |= mask;
            ++counted;
        }
        check(perm_ok == 1u && counted == 600u,
              "smart shuffle 600 is an exact permutation");
    }
    {
        uint32_t seam_ok = 1u;

        for (i = 1u; i < 600u; ++i) {
            if (s_shuffle[i].album_id == s_shuffle[i - 1u].album_id ||
                s_shuffle[i].artist_id == s_shuffle[i - 1u].artist_id)
                seam_ok = 0u;
        }
        check(seam_ok == 1u,
              "smart shuffle seam: no same-album/artist adjacency incl block seam");
    }
    {
        uint32_t suffix_ok = 1u;
        uint32_t block_start;

        for (block_start = 0u; block_start < 600u; block_start += 512u) {
            uint32_t block_end = block_start + 512u;
            uint32_t seen_jp = 0u;

            if (block_end > 600u)
                block_end = 600u;
            for (i = block_start; i < block_end; ++i) {
                if (s_shuffle[i].just_played != 0u)
                    seen_jp = 1u;
                else if (seen_jp != 0u)
                    suffix_ok = 0u;
            }
        }
        check(suffix_ok == 1u,
              "smart shuffle just-played entries suffix each block");
    }

    /* ATA STANDBY IMMEDIATE (0xE0) through begin/poll on subsystem 13's fake
     * port: completion sets sleeping and counts the transition; the next
     * read clears sleeping when its command is issued. */
    s_ata_clock_ms = 0u;
    s_ata_busy_forever = 0u;
    s_ata_status = 0x40u;
    s_ata_commands = 0u;
    s_tf_history_len = 0u;
    s_ata_data_mode = 0u;
    s_ata_ident_index = 0u;
    ata_build_identify(0x200000000ull, 1u);
    memset(&ata15, 0, sizeof(ata15));
    ata15.port.in8 = ata_fake_in8;
    ata15.port.out8 = ata_fake_out8;
    ata15.clock = ata_fake_clock;
    ata15.limit_ms = DEN_ATA_ANSWER_MS;
    check(den_ata_identify(&ata15, &ident15) == DEN_ATA_OK &&
          ata15.sleeping == 0u && ata15.standby_count == 0u,
          "ata standby: drive awake before 0xE0");
    check(den_ata_begin_standby_request(&req15, &ata15, &ident15) == DEN_ATA_OK,
          "ata begin standby request issues");
    for (guard15 = 0u; guard15 < 8u; ++guard15) {
        st15 = den_ata_poll(&req15, &ata15);
        if (st15 != DEN_ATA_BUSY) {
            poll_ok = st15 == DEN_ATA_OK ? 1 : 0;
            break;
        }
    }
    check(poll_ok == 1 && s_ata_last_command == 0xe0u,
          "ata standby poll completes on STANDBY IMMEDIATE 0xE0");
    check(ata15.sleeping == 1u && ata15.standby_count == 1u,
          "ata standby sets sleeping=1 and standby_count==1");
    check(den_ata_read(&ata15, &ident15, 5u, 1u, buf15) == DEN_ATA_OK &&
          ata15.sleeping == 0u,
          "ata read clears sleeping on issue");

    check(1, "board 6g perf/idle kept off versatilepb (no S5L8702 MMIO)");
}

int den_qemu_main(void)
{
    qemu_puts("QEMU-ARM926: DenPod bare-metal suite (SCTLR.A=1 strict alignment)\n");
    s_failures = 0u;

    smoke_sha256();
    smoke_ed25519();
    smoke_state_and_records();
    smoke_mmu();
    smoke_index();
    smoke_hfs();
    smoke_audio_and_decoders();
    smoke_model();
    smoke_storage_msc();
    smoke_hfs_filesystem();
    smoke_boot_verify();
    smoke_sched_watchdog_startup();
    smoke_ata_disk();
    smoke_model_library();
    smoke_wave2c();

    if (s_failures != 0u) {
        qemu_puts("QEMU-ARM926: FAILED count=");
        qemu_put_dec(s_failures);
        qemu_puts("\n");
        return 1;
    }

    qemu_puts("QEMU-ARM926: ALL PASS (15/15 subsystems)\n");
    return 0;
}
