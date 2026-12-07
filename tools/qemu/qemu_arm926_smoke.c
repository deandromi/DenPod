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

#include "den_aac.h"
#include "den_aiff.h"
#include "den_alac.h"
#include "den_audio_eq.h"
#include "den_audio_fixed.h"
#include "den_audio_rg.h"
#include "den_audio_ring.h"
#include "den_block.h"
#include "den_board.h"
#include "den_boot_info.h"
#include "den_boot_key.h"
#include "den_boot_mem.h"
#include "den_bootstate.h"
#include "den_crc32c.h"
#include "den_ed25519.h"
#include "den_flac.h"
#include "den_hfs_unicode.h"
#include "den_hfs_volume.h"
#include "den_index.h"
#include "den_index_cache.h"
#include "den_mmu.h"
#include "den_model_playback.h"
#include "den_model_queue.h"
#include "den_mp3.h"
#include "den_msc.h"
#include "den_records.h"
#include "den_sha256.h"
#include "den_state_log.h"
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

    qemu_puts("[1/9] sha256...\n");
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

    qemu_puts("[2/9] ed25519...\n");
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

    qemu_puts("[3/9] crc32c, records, bootstate, boot_info, state_log...\n");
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
}

/* --- 4. MMU table ------------------------------------------------------- */

static uint32_t s_mmu_ttb[DEN_MMU_SECTION_COUNT] __attribute__((aligned(16384)));

static void smoke_mmu(void)
{
    qemu_puts("[4/9] mmu table build...\n");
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

    qemu_puts("[5/9] dnix index + cache...\n");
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
    char utf8[16];
    struct den_hfs_volume vol;
    uint8_t *vh;

    qemu_puts("[6/9] hfs+ unicode & volume probe...\n");
    check(den_hfs_fast_unicode_compare(utf16_a, 3u, utf16_b, 3u) == 0,
          "hfs fast unicode compare");
    check(den_hfs_utf16be_to_utf8(utf16_a, 3u, utf8, sizeof(utf8)) == DEN_HFS_OK &&
          bytes_eq((const uint8_t *)utf8, (const uint8_t *)"aBc", 4u),
          "hfs utf16be -> utf8");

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

static uint32_t build_tiny_wav(uint8_t *buf, uint32_t pairs)
{
    uint32_t data_bytes = pairs * 4u;
    uint32_t i;

    memcpy(buf + 0, "RIFF", 4u);
    put_le32(buf + 4, 36u + data_bytes);
    memcpy(buf + 8, "WAVEfmt ", 8u);
    put_le32(buf + 16, 16u);
    put_le16(buf + 20, 1u);         /* PCM */
    put_le16(buf + 22, 2u);         /* stereo */
    put_le32(buf + 24, 44100u);
    put_le32(buf + 28, 44100u * 4u);
    put_le16(buf + 32, 4u);
    put_le16(buf + 34, 16u);
    memcpy(buf + 36, "data", 4u);
    put_le32(buf + 40, data_bytes);
    for (i = 0u; i < pairs; ++i) {
        int16_t l = (int16_t)(1000 + (int32_t)i * 37);
        int16_t r = (int16_t)(-l);
        put_le16(buf + 44u + i * 4u, (uint16_t)l);
        put_le16(buf + 44u + i * 4u + 2u, (uint16_t)r);
    }
    return 44u + data_bytes;
}

static uint32_t build_tiny_aiff(uint8_t *buf, uint32_t pairs)
{
    static const uint8_t ext_44100[10] = {
        0x40u, 0x0eu, 0xacu, 0x44u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };
    uint32_t ssnd_payload = pairs * 4u;
    uint32_t form_size = 4u + 8u + 18u + 8u + 8u + ssnd_payload;
    uint32_t i;

    memcpy(buf + 0, "FORM", 4u);
    put_be32(buf + 4, form_size);
    memcpy(buf + 8, "AIFFCOMM", 8u);
    put_be32(buf + 16, 18u);
    put_be16(buf + 20, 2u);
    put_be32(buf + 22, pairs);
    put_be16(buf + 26, 16u);
    memcpy(buf + 28, ext_44100, 10u);
    memcpy(buf + 38, "SSND", 4u);
    put_be32(buf + 42, 8u + ssnd_payload);
    put_be32(buf + 46, 0u);         /* offset */
    put_be32(buf + 50, 0u);         /* blockSize */
    for (i = 0u; i < pairs; ++i) {
        int16_t l = (int16_t)(500 + (int32_t)i * 19);
        int16_t r = (int16_t)(-l);
        put_be16(buf + 54u + i * 4u, (uint16_t)l);
        put_be16(buf + 54u + i * 4u + 2u, (uint16_t)r);
    }
    return 54u + ssnd_payload;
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
                                   den_audio_eq *eq, const char *label)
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

static void smoke_audio_and_decoders(void)
{
    den_audio_ring ring;
    den_audio_rg rg;
    uint32_t idx = 0u;
    uint32_t total = 0u;
    uint32_t wav_len;
    uint32_t aiff_len;
    const den_audio_eq_preset *preset;

    qemu_puts("[7/9] audio fixed/eq/ring/rg + 6 decoders...\n");

    check(den_audio_sat16(40000) == 32767 && den_audio_sat16(-40000) == -32768,
          "audio sat16");
    check(den_audio_apply_q30(12345, DEN_AUDIO_UNITY_Q30) == 12345,
          "audio unity q30");

    den_audio_rg_init(&rg);
    check(den_audio_rg_parse_db("-6.00 dB", 8u, &rg.track_db_x100,
                                &rg.track_q29) == 1 && rg.track_db_x100 == -600,
          "replaygain parse -6dB");

    check(den_audio_ring_init(&ring, 8u) == 1 &&
          den_audio_ring_next_write(&ring, &idx) == 1 &&
          den_audio_ring_publish(&ring) == 1 &&
          den_audio_ring_filled(&ring) == 1u &&
          den_audio_ring_consume(&ring) == 1 &&
          den_audio_ring_filled(&ring) == 0u,
          "audio ring publish/consume");

    /* 1. WAV through EQ bypass */
    wav_len = build_tiny_wav(s_pcm_bytes, 32u);
    den_wav_init(&s_dec.wav);
    check(den_audio_eq_init(&s_eq, DEN_AUDIO_EQ_RATE_44100) == 1, "eq init 44.1");
    total = run_decoder_stream(&s_dec.wav, s_pcm_bytes, wav_len, 64u,
                               wrap_wav_feed, wrap_wav_fin, wrap_wav_pull,
                               &s_eq, "wav feed progress");
    check(total == 32u && den_audio_eq_multiplies(&s_eq) == 0u,
          "wav 32 pairs + eq bypass 0 mult");

    /* 2. AIFF through EQ preset (active multiplies, 0 clipped) */
    aiff_len = build_tiny_aiff(s_pcm_bytes, 32u);
    preset = den_audio_eq_preset_at(1u);
    check(preset != NULL && den_audio_eq_set_preset(&s_eq, preset) == 1 &&
          den_audio_eq_set_enabled(&s_eq, 1u) == 1, "eq preset enable");
    den_aiff_init(&s_dec.aiff);
    total = run_decoder_stream(&s_dec.aiff, s_pcm_bytes, aiff_len, 64u,
                               wrap_aiff_feed, wrap_aiff_fin, wrap_aiff_pull,
                               &s_eq, "aiff feed progress");
    check(total == 32u && den_audio_eq_multiplies(&s_eq) == 64u &&
          den_audio_eq_clipped(&s_eq) == 0u, "aiff 32 pairs + eq active 0 clip");

    /* 3. FLAC */
    den_flac_init(&s_dec.flac);
    total = run_decoder_stream(&s_dec.flac, qemu_flac_stream,
                               (uint32_t)sizeof(qemu_flac_stream), 64u,
                               wrap_flac_feed, wrap_flac_fin, wrap_flac_pull,
                               &s_eq, "flac feed progress");
    check(total == 1024u && den_audio_eq_clipped(&s_eq) == 0u, "flac 1024 pairs");

    /* 4. MP3 */
    den_mp3_init(&s_dec.mp3);
    total = run_decoder_stream(&s_dec.mp3, qemu_mp3_stream,
                               (uint32_t)sizeof(qemu_mp3_stream), 128u,
                               wrap_mp3_feed, wrap_mp3_fin, wrap_mp3_pull,
                               NULL, "mp3 feed progress");
    check(total == 4096u, "mp3 decoded 4096 pairs");

    /* 5. ADTS AAC */
    den_aac_init(&s_dec.aac);
    total = run_decoder_stream(&s_dec.aac, qemu_adts_stream,
                               (uint32_t)sizeof(qemu_adts_stream), 128u,
                               wrap_aac_feed, wrap_aac_fin, wrap_aac_pull,
                               NULL, "adts feed progress");
    check(total > 0u, "adts aac decoded pairs > 0");

    /* 6a. M4A AAC */
    den_aac_init(&s_dec.aac);
    total = run_decoder_stream(&s_dec.aac, qemu_aac_m4a_stream,
                               (uint32_t)sizeof(qemu_aac_m4a_stream), 256u,
                               wrap_aac_feed, wrap_aac_fin, wrap_aac_pull,
                               NULL, "aac m4a feed progress");
    check(total == 1024u, "aac m4a gapless 1024 pairs");

    /* 6b. ALAC M4A */
    den_alac_init(&s_dec.alac);
    total = run_decoder_stream(&s_dec.alac, qemu_alac_m4a_stream,
                               (uint32_t)sizeof(qemu_alac_m4a_stream), 256u,
                               wrap_alac_feed, wrap_alac_fin, wrap_alac_pull,
                               NULL, "alac m4a feed progress");
    check(total == 1024u, "alac m4a 1024 pairs");
}

/* --- 8. Model queue + playback ------------------------------------------ */

static void smoke_model(void)
{
    den_model_track slots[4];
    static const den_model_track init_tracks[3] = { 10u, 20u, 30u };
    den_model_queue q;
    den_model_playback pb;
    den_model_track cur = DEN_MODEL_TRACK_NONE;

    qemu_puts("[8/9] model queue & playback...\n");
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

    qemu_puts("[9/9] storage block + USB MSC...\n");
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

    if (s_failures != 0u) {
        qemu_puts("QEMU-ARM926: FAILED count=");
        qemu_put_dec(s_failures);
        qemu_puts("\n");
        return 1;
    }

    qemu_puts("QEMU-ARM926: ALL PASS (9/9 subsystems)\n");
    return 0;
}
