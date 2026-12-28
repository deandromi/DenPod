/* den_update.c — see den_update.h.
 *
 * The order is the contract: authenticate the envelope and the signed
 * manifest, hash the payload, prove the target range fits and overlaps
 * nothing, and only then write. The payload write is verified by reading
 * it back and hashing it again, the manifest write by reading it back,
 * and the boot-state commit is the last write of all — so a refusal at
 * any earlier step leaves the running slot exactly as it was. All sector
 * arithmetic is shifts by DEN_BLOCK_SECTOR_LOG2; there is no divide, no
 * floating point and no heap anywhere in this file.
 */
#include "den_update.h"

#include "den_block.h"
#include "den_board.h"
#include "den_boot_key.h"
#include "den_crc32c.h"
#include "den_ed25519.h"
#include "den_hfs_filesystem.h"
#include "den_sha256.h"

/* The envelope header's fields, at den_fw_pack.py's fixed offsets. */
#define DEN_UPDATE_VERSION_AT 8u
#define DEN_UPDATE_FLAGS_AT 10u
#define DEN_UPDATE_BOARD_AT 12u
#define DEN_UPDATE_LOAD_AT 16u
#define DEN_UPDATE_LENGTH_AT 20u
#define DEN_UPDATE_KEY_ID_AT 24u
#define DEN_UPDATE_RESERVED_AT 26u
#define DEN_UPDATE_SHA256_AT 28u
#define DEN_UPDATE_CRC_AT 508u

static uint16_t upd_get_u16(const uint8_t *block, uint32_t at)
{
    return (uint16_t)((uint16_t)block[at]
                      | ((uint16_t)block[at + 1u] << 8));
}

static uint32_t upd_get_u32(const uint8_t *block, uint32_t at)
{
    return (uint32_t)upd_get_u16(block, at)
           | ((uint32_t)upd_get_u16(block, at + 2u) << 16);
}

static uint64_t upd_get_u64(const uint8_t *block, uint32_t at)
{
    return (uint64_t)upd_get_u32(block, at)
           | ((uint64_t)upd_get_u32(block, at + 4u) << 32);
}

static void upd_zero_bytes(uint8_t *dst, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
        dst[i] = 0u;
}

static void upd_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
        dst[i] = src[i];
}

static int upd_bytes_equal(const uint8_t *a, const uint8_t *b, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; ++i)
    {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static int upd_magic_is(const uint8_t *block, const char *magic)
{
    uint32_t i;

    for (i = 0u; i < 8u; ++i)
    {
        if (block[i] != (uint8_t)magic[i])
            return 0;
    }
    return 1;
}

/* The CRC a sector carries at 508: bytes 0..507, then four zero bytes in
 * place of the field itself. */
static uint32_t upd_sector_crc(const uint8_t *sector)
{
    static const uint8_t zero_word[4] = { 0u, 0u, 0u, 0u };
    uint32_t crc = den_crc32c(0u, sector, DEN_UPDATE_CRC_AT);

    return den_crc32c(crc, zero_word, sizeof zero_word);
}

static den_err upd_flush(const den_update_io *io)
{
    if (io->flush == NULL)
        return DEN_OK;
    return io->flush(io->flush_ctx);
}

/* [a_start, a_start+a_len) against [b_start, b_start+b_len), in sectors.
 * Lengths are the padded counts the caller computed; an overflowing end
 * is treated as touching everything, which refuses rather than wraps. */
static int upd_ranges_overlap(uint64_t a_start, uint64_t a_len,
                              uint64_t b_start, uint64_t b_len)
{
    uint64_t a_end;
    uint64_t b_end;

    if ((a_len == 0u) || (b_len == 0u))
        return 0;
    a_end = a_start + a_len;
    b_end = b_start + b_len;
    if ((a_end < a_start) || (b_end < b_start))
        return 1;
    return ((a_start < b_end) && (b_start < a_end)) ? 1 : 0;
}

/* A byte window [base, base+length) against a sector range, converted by
 * shift (the window's first sector down, its last sector up). */
static int upd_window_overlaps(uint64_t range_start, uint64_t range_len,
                               uint64_t base_bytes, uint64_t length_bytes)
{
    uint64_t start;
    uint64_t end;

    if (length_bytes == 0u)
        return 0;
    if (length_bytes > ((uint64_t)-1) - base_bytes
                            - ((uint64_t)DEN_SECTOR_BYTES - 1u))
        return 1;
    start = base_bytes >> DEN_BLOCK_SECTOR_LOG2;
    end = (base_bytes + length_bytes + ((uint64_t)DEN_SECTOR_BYTES - 1u))
          >> DEN_BLOCK_SECTOR_LOG2;
    return upd_ranges_overlap(range_start, range_len, start, end - start);
}

static int upd_manifest_equal(const den_manifest *a, const den_manifest *b)
{
    if ((a->format_version != b->format_version) || (a->slot != b->slot)
        || (a->board_id != b->board_id)
        || (a->load_address != b->load_address)
        || (a->image_length != b->image_length)
        || (a->image_sector != b->image_sector)
        || (a->key_id != b->key_id) || (a->crc32c != b->crc32c))
        return 0;
    if (upd_bytes_equal(a->image_sha256, b->image_sha256, 32u) == 0)
        return 0;
    return upd_bytes_equal(a->signature, b->signature, 64u);
}

/* Hash the payload out of the package, in workspace chunks. */
static den_update_result upd_hash_package(const den_update_io *io,
                                          den_update_work *work,
                                          uint32_t image_length,
                                          uint8_t digest[DEN_SHA256_BYTES])
{
    den_sha256 ctx;
    uint64_t done = 0u;

    den_sha256_init(&ctx);
    while (done < (uint64_t)image_length)
    {
        uint64_t remaining = (uint64_t)image_length - done;
        size_t chunk_len = (remaining
                            > (uint64_t)(DEN_UPDATE_CHUNK_SECTORS
                                         * DEN_SECTOR_BYTES))
                               ? (size_t)(DEN_UPDATE_CHUNK_SECTORS
                                          * DEN_SECTOR_BYTES)
                               : (size_t)remaining;

        if (io->read_pkg(io->pkg_ctx,
                         (uint64_t)DEN_UPDATE_HEADER_BYTES + done,
                         work->chunk, chunk_len) != 0)
            return DEN_UPDATE_REFUSED_IO;
        den_sha256_update(&ctx, work->chunk, chunk_len);
        done += (uint64_t)chunk_len;
    }
    den_sha256_final(&ctx, digest);
    return DEN_UPDATE_NONE;
}

/* Parse and field-check one package manifest sector. DEN_UPDATE_NONE here
 * means only "parsed and well-formed"; the signature is the caller's. */
static den_update_result upd_parse_manifest(const uint8_t *sector,
                                            uint32_t target_slot,
                                            const den_update_io *io,
                                            uint32_t header_length,
                                            const uint8_t *header_sha256,
                                            den_manifest *out)
{
    if (upd_sector_crc(sector) != upd_get_u32(sector, DEN_UPDATE_CRC_AT))
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_magic_is(sector, DEN_MANIFEST_MAGIC) == 0)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u16(sector, DEN_RECORD_VERSION_AT)
        != DEN_RECORD_FORMAT_VERSION)
        return DEN_UPDATE_REFUSED_FORMAT;

    out->format_version = upd_get_u16(sector, DEN_RECORD_VERSION_AT);
    out->slot = upd_get_u16(sector, DEN_MANIFEST_SLOT_AT);
    out->board_id = upd_get_u32(sector, DEN_MANIFEST_BOARD_AT);
    out->load_address = upd_get_u32(sector, DEN_MANIFEST_LOAD_AT);
    out->image_length = upd_get_u32(sector, DEN_MANIFEST_LENGTH_AT);
    out->image_sector = upd_get_u64(sector, DEN_MANIFEST_IMAGE_SECTOR_AT);
    out->key_id = upd_get_u16(sector, DEN_MANIFEST_KEY_ID_AT);
    upd_copy_bytes(out->image_sha256, &sector[DEN_MANIFEST_SHA256_AT], 32u);
    upd_copy_bytes(out->signature, &sector[DEN_MANIFEST_SIGNATURE_AT], 64u);
    out->crc32c = upd_get_u32(sector, DEN_UPDATE_CRC_AT);

    if ((uint32_t)out->slot != target_slot)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (out->board_id != io->board_id)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (out->load_address != io->expected_load_address)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (out->image_length != header_length)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (out->image_sector != den_slot_image_sector(target_slot))
        return DEN_UPDATE_REFUSED_FORMAT;
    if (out->key_id != DEN_BOOT_KEY_ID)
        return DEN_UPDATE_REFUSED_AUTH;
    if (upd_bytes_equal(out->image_sha256, header_sha256, 32u) == 0)
        return DEN_UPDATE_REFUSED_FORMAT;
    return DEN_UPDATE_NONE;
}

den_update_result den_update_stage_io(const den_update_io *io,
                                      den_update_work *work)
{
    den_boot_header boot_header;
    den_boot_state state;
    den_boot_state_cache cache;
    den_manifest slot_man;
    den_manifest target_man;
    uint32_t image_length;
    uint32_t active_slot;
    uint32_t target_slot;
    den_update_result parsed;

    if ((io == NULL) || (work == NULL) || (io->records_io == NULL)
        || (io->records_io->read == NULL) || (io->records_io->write == NULL)
        || (io->records_io->sector_bytes != DEN_SECTOR_BYTES)
        || (io->read_pkg == NULL))
        return DEN_UPDATE_REFUSED_FORMAT;

    /* 1. The envelope header sector. */
    if (io->read_pkg(io->pkg_ctx, 0u, work->header_sec,
                     DEN_SECTOR_BYTES) != 0)
        return DEN_UPDATE_REFUSED_IO;
    if (upd_sector_crc(work->header_sec)
        != upd_get_u32(work->header_sec, DEN_UPDATE_CRC_AT))
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_magic_is(work->header_sec, DEN_UPDATE_MAGIC) == 0)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u16(work->header_sec, DEN_UPDATE_VERSION_AT)
        != DEN_UPDATE_FORMAT_VERSION)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u16(work->header_sec, DEN_UPDATE_FLAGS_AT) != 0u)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u16(work->header_sec, DEN_UPDATE_RESERVED_AT) != 0u)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u32(work->header_sec, DEN_UPDATE_BOARD_AT) != io->board_id)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u32(work->header_sec, DEN_UPDATE_LOAD_AT)
        != io->expected_load_address)
        return DEN_UPDATE_REFUSED_FORMAT;
    image_length = upd_get_u32(work->header_sec, DEN_UPDATE_LENGTH_AT);
    if ((image_length == 0u) || (image_length > DEN_IMAGE_MAX_BYTES))
        return DEN_UPDATE_REFUSED_FORMAT;
    if (io->pkg_size != (uint64_t)DEN_UPDATE_HEADER_BYTES
                            + (uint64_t)image_length)
        return DEN_UPDATE_REFUSED_FORMAT;
    if (upd_get_u16(work->header_sec, DEN_UPDATE_KEY_ID_AT)
        != DEN_BOOT_KEY_ID)
        return DEN_UPDATE_REFUSED_AUTH;

    /* 2. The installed boot header and state: staging onto a slot the
     * bootloader would not call good is a state refusal, not a guess. */
    if (den_header_read(io->records_io, &boot_header) != DEN_REFUSE_NONE)
        return DEN_UPDATE_REFUSED_STATE;
    if ((boot_header.board_id != io->board_id)
        || (boot_header.image_capacity != DEN_IMAGE_MAX_BYTES))
        return DEN_UPDATE_REFUSED_STATE;
    if (den_state_read(io->records_io, &state, &cache) != DEN_REFUSE_NONE)
        return DEN_UPDATE_REFUSED_STATE;
    if ((cache.loaded == 0u) || (state.active_slot > 1u))
        return DEN_UPDATE_REFUSED_STATE;
    active_slot = state.active_slot;
    if ((den_slot_state)state.slot_state[active_slot] != DEN_SLOT_GOOD)
        return DEN_UPDATE_REFUSED_STATE;
    target_slot = 1u - active_slot;

    /* 3. The loop-breakers, before the payload is hashed: the running
     * image, or a target slot that already holds this image (failed after
     * its three starts, or still trying), ends the staging here. */
    if ((den_manifest_read(io->records_io, active_slot, &slot_man)
         == DEN_REFUSE_NONE)
        && (upd_bytes_equal(slot_man.image_sha256,
                            &work->header_sec[DEN_UPDATE_SHA256_AT],
                            32u) != 0))
        return DEN_UPDATE_ALREADY_INSTALLED;
    if ((den_manifest_read(io->records_io, target_slot, &slot_man)
         == DEN_REFUSE_NONE)
        && (upd_bytes_equal(slot_man.image_sha256,
                            &work->header_sec[DEN_UPDATE_SHA256_AT],
                            32u) != 0))
    {
        den_slot_state target_state =
            (den_slot_state)state.slot_state[target_slot];

        if (target_state == DEN_SLOT_FAILED)
            return DEN_UPDATE_PREVIOUSLY_FAILED;
        if (target_state == DEN_SLOT_TRYING)
            return DEN_UPDATE_STAGED_REBOOT;
    }

    /* 4. The target slot's signed manifest from the package. */
    if (io->read_pkg(io->pkg_ctx,
                     (uint64_t)(1u + target_slot) * DEN_SECTOR_BYTES,
                     work->manifest_sec, DEN_SECTOR_BYTES) != 0)
        return DEN_UPDATE_REFUSED_IO;
    parsed = upd_parse_manifest(work->manifest_sec, target_slot, io,
                                image_length,
                                &work->header_sec[DEN_UPDATE_SHA256_AT],
                                &target_man);
    if (parsed != DEN_UPDATE_NONE)
        return parsed;
    den_manifest_signing_bytes(&target_man, work->signing_sec);
    if (den_ed25519_verify(den_boot_key_public, target_man.signature,
                           work->signing_sec, DEN_SECTOR_BYTES)
        != DEN_REFUSE_NONE)
        return DEN_UPDATE_REFUSED_AUTH;

    /* 5. The payload digest, still with zero disk writes. */
    {
        uint8_t digest[DEN_SHA256_BYTES];

        parsed = upd_hash_package(io, work, image_length, digest);
        if (parsed != DEN_UPDATE_NONE)
            return parsed;
        if (upd_bytes_equal(digest, target_man.image_sha256, 32u) == 0)
            return DEN_UPDATE_REFUSED_AUTH;
    }

    /* 6. Capacity and non-overlap: the padded image range and the fixed
     * records must fit the drive and touch neither volume window. */
    {
        uint64_t padded_sectors =
            ((uint64_t)image_length + ((uint64_t)DEN_SECTOR_BYTES - 1u))
            >> DEN_BLOCK_SECTOR_LOG2;
        uint64_t image_start = io->records_base_sector + target_man.image_sector;
        uint64_t image_end;
        uint64_t records_start;
        uint64_t records_len = (uint64_t)DEN_SEC_STATE1 + 1u;
        uint64_t records_end;

        if (image_start < io->records_base_sector)
            return DEN_UPDATE_REFUSED_OVERLAP;
        image_end = image_start + padded_sectors;
        if ((image_end < image_start) || (image_end > io->disk_sectors))
            return DEN_UPDATE_REFUSED_OVERLAP;
        records_start = io->records_base_sector + DEN_RECORDS_SECTOR;
        if (records_start < io->records_base_sector)
            return DEN_UPDATE_REFUSED_OVERLAP;
        records_end = records_start + records_len;
        if ((records_end < records_start) || (records_end > io->disk_sectors))
            return DEN_UPDATE_REFUSED_OVERLAP;
        if ((io->have_music != 0u)
            && ((upd_window_overlaps(image_start, padded_sectors,
                                     io->music_base_bytes,
                                     io->music_length_bytes) != 0)
                || (upd_window_overlaps(records_start, records_len,
                                        io->music_base_bytes,
                                        io->music_length_bytes) != 0)))
            return DEN_UPDATE_REFUSED_OVERLAP;
        if ((io->have_state != 0u)
            && ((upd_window_overlaps(image_start, padded_sectors,
                                     io->state_base_bytes,
                                     io->state_length_bytes) != 0)
                || (upd_window_overlaps(records_start, records_len,
                                        io->state_base_bytes,
                                        io->state_length_bytes) != 0)))
            return DEN_UPDATE_REFUSED_OVERLAP;

        /* 7. The payload, in chunks, the tail sector zero-padded. */
        {
            uint64_t done = 0u;
            uint64_t sector_off = 0u;

            while (done < (uint64_t)image_length)
            {
                uint64_t remaining = (uint64_t)image_length - done;
                size_t chunk_len =
                    (remaining
                     > (uint64_t)(DEN_UPDATE_CHUNK_SECTORS
                                  * DEN_SECTOR_BYTES))
                        ? (size_t)(DEN_UPDATE_CHUNK_SECTORS
                                   * DEN_SECTOR_BYTES)
                        : (size_t)remaining;
                uint32_t chunk_sectors =
                    (uint32_t)(((uint64_t)chunk_len
                                + ((uint64_t)DEN_SECTOR_BYTES - 1u))
                               >> DEN_BLOCK_SECTOR_LOG2);

                if (io->read_pkg(io->pkg_ctx,
                                 (uint64_t)DEN_UPDATE_HEADER_BYTES + done,
                                 work->chunk, chunk_len) != 0)
                    return DEN_UPDATE_REFUSED_IO;
                if (((uint64_t)chunk_sectors * DEN_SECTOR_BYTES)
                    > (uint64_t)chunk_len)
                    upd_zero_bytes(work->chunk + chunk_len,
                                   (uint32_t)((uint64_t)chunk_sectors
                                                  * DEN_SECTOR_BYTES
                                              - (uint64_t)chunk_len));
                if (io->records_io->write(
                        (den_sector_io *)io->records_io,
                        target_man.image_sector + sector_off, chunk_sectors,
                        work->chunk) != DEN_REFUSE_NONE)
                    return DEN_UPDATE_REFUSED_IO;
                sector_off += (uint64_t)chunk_sectors;
                done += (uint64_t)chunk_len;
            }
            if (upd_flush(io) != DEN_OK)
                return DEN_UPDATE_REFUSED_IO;
        }

        /* 8. Read the payload back and hash exactly image_length bytes. */
        {
            den_sha256 ctx;
            uint8_t digest[DEN_SHA256_BYTES];
            uint64_t done = 0u;
            uint64_t sector_off = 0u;

            den_sha256_init(&ctx);
            while (done < (uint64_t)image_length)
            {
                uint64_t remaining_sectors = padded_sectors - sector_off;
                uint32_t chunk_sectors =
                    (remaining_sectors > DEN_UPDATE_CHUNK_SECTORS)
                        ? DEN_UPDATE_CHUNK_SECTORS
                        : (uint32_t)remaining_sectors;
                uint64_t available =
                    (uint64_t)chunk_sectors * DEN_SECTOR_BYTES;
                uint64_t remaining_bytes = (uint64_t)image_length - done;
                size_t feed_len = (remaining_bytes > available)
                                      ? (size_t)available
                                      : (size_t)remaining_bytes;

                if (io->records_io->read(
                        (den_sector_io *)io->records_io,
                        target_man.image_sector + sector_off, chunk_sectors,
                        work->chunk) != DEN_REFUSE_NONE)
                    return DEN_UPDATE_REFUSED_IO;
                den_sha256_update(&ctx, work->chunk, feed_len);
                done += (uint64_t)feed_len;
                sector_off += (uint64_t)chunk_sectors;
            }
            den_sha256_final(&ctx, digest);
            if (upd_bytes_equal(digest, target_man.image_sha256, 32u) == 0)
                return DEN_UPDATE_REFUSED_IO;
        }
    }

    /* The failed bit describes the old manifest. Retire that association
     * durably before replacing it, so a cut before TRYING is retryable. */
    if (state.slot_state[target_slot] == (uint16_t)DEN_SLOT_FAILED)
    {
        den_boot_state next = state;

        next.slot_state[target_slot] = (uint16_t)DEN_SLOT_EMPTY;
        next.attempts[target_slot] = 0u;
        if (den_state_write(io->records_io, &next, &state, &cache)
            != DEN_REFUSE_NONE || upd_flush(io) != DEN_OK)
            return DEN_UPDATE_REFUSED_IO;
    }

    /* 9. The manifest, flushed, then read back and compared field by
     * field. A mismatch here costs the staging, not the boot state. */
    if (den_manifest_write(io->records_io, &target_man) != DEN_REFUSE_NONE)
        return DEN_UPDATE_REFUSED_IO;
    if (upd_flush(io) != DEN_OK)
        return DEN_UPDATE_REFUSED_IO;
    {
        den_manifest verify_man;

        if (den_manifest_read(io->records_io, target_slot, &verify_man)
            != DEN_REFUSE_NONE)
            return DEN_UPDATE_REFUSED_IO;
        if (upd_manifest_equal(&target_man, &verify_man) == 0)
            return DEN_UPDATE_REFUSED_IO;
    }

    /* 10. Commit: the target becomes the trying slot, the running slot
     * stays good with its attempt count, and nothing else moves. */
    {
        den_boot_state next;

        next.generation = state.generation;
        next.active_slot = target_slot;
        next.slot_state[0] = state.slot_state[0];
        next.slot_state[1] = state.slot_state[1];
        next.attempts[0] = state.attempts[0];
        next.attempts[1] = state.attempts[1];
        next.last_reason = 0u;
        next.slot_state[target_slot] = (uint16_t)DEN_SLOT_TRYING;
        next.attempts[target_slot] = 0u;
        next.slot_state[active_slot] = (uint16_t)DEN_SLOT_GOOD;
        next.attempts[active_slot] = state.attempts[active_slot];

        if (den_state_write(io->records_io, &next, &state, &cache)
            != DEN_REFUSE_NONE)
            return DEN_UPDATE_REFUSED_IO;
        if (upd_flush(io) != DEN_OK)
            return DEN_UPDATE_REFUSED_IO;
    }
    return DEN_UPDATE_STAGED_REBOOT;
}

static int upd_pkg_read(void *context, uint64_t offset, uint8_t *dst,
                        size_t len)
{
    struct den_hfs_file *file = (struct den_hfs_file *)context;
    size_t done = 0u;

    if ((file == NULL) || (dst == NULL))
        return -1;
    if (den_hfs_file_read(file, offset, dst, len, &done) != DEN_HFS_OK)
        return -1;
    return (done == len) ? 0 : -1;
}

static den_err upd_storage_flush(void *context)
{
    return den_storage_flush_media((den_storage *)context);
}

den_update_result den_update_hfs_open_result(int open_error)
{
    if (open_error == DEN_HFS_OK)
        return DEN_UPDATE_NONE;
    if (open_error == DEN_HFS_ERR_NOT_FOUND)
        return DEN_UPDATE_NONE;
    if (open_error == DEN_HFS_ERR_IO)
        return DEN_UPDATE_REFUSED_IO;
    return DEN_UPDATE_REFUSED_FORMAT;
}

den_update_result den_update_apply_from_hfs(den_storage *storage,
                                            struct den_hfs_filesystem *fs,
                                            const char *path,
                                            uint32_t board_id,
                                            den_update_work *work)
{
    struct den_hfs_file file;
    den_storage_record_io records;
    den_update_io io;
    uint64_t records_base = 0u;
    uint64_t base = 0u;
    uint64_t length = 0u;
    const char *use_path = (path != NULL) ? path : DEN_UPDATE_DEFAULT_PATH;
    int open_error;

    if (fs == NULL)
        return DEN_UPDATE_REFUSED_STATE;
    if (fs->volume.journal_dirty != 0u)
        return DEN_UPDATE_REFUSED_STATE;
    if ((storage == NULL) || (work == NULL))
        return DEN_UPDATE_REFUSED_STATE;
    open_error = den_hfs_filesystem_open_file(fs, use_path, &file);
    if (open_error != DEN_HFS_OK)
        return den_update_hfs_open_result(open_error);
    if (den_storage_open_records(storage, &records, &records_base) != DEN_OK)
        return DEN_UPDATE_REFUSED_STATE;

    io.records_io = &records.io;
    io.flush = upd_storage_flush;
    io.flush_ctx = storage;
    io.read_pkg = upd_pkg_read;
    io.pkg_ctx = &file;
    io.pkg_size = file.size;
    io.disk_sectors = storage->ident.sectors;
    io.records_base_sector = records_base;
    io.have_music = (den_storage_music_window(storage, &base, &length) != 0)
                        ? 1u
                        : 0u;
    io.music_base_bytes = base;
    io.music_length_bytes = length;
    io.have_state = (uint8_t)(storage->state_length != 0u);
    io.state_base_bytes = storage->state_base;
    io.state_length_bytes = storage->state_length;
    io.board_id = board_id;
    io.expected_load_address = DEN_BOARD_DRAM_BASE;
    return den_update_stage_io(&io, work);
}
