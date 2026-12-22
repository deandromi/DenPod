/* den_records.c — see den_records.h.
 *
 * Every field is written and read at a fixed offset through a small put/get pair.
 * That is more lines than a packed struct and it is the only version that does not
 * depend on alignment, packing attributes or the compiler's tolerance.
 */

#include "den_records.h"

#include "den_crc32c.h"
#include "den_sector_io.h"

/* ------------------------------------------------------------------------- */
/* Little-endian field access                                                */
/* ------------------------------------------------------------------------- */

static void put_u16(uint8_t *block, uint32_t at, uint16_t value)
{
    block[at] = (uint8_t)(value & 0xFFu);
    block[at + 1u] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *block, uint32_t at, uint32_t value)
{
    put_u16(block, at, (uint16_t)(value & 0xFFFFu));
    put_u16(block, at + 2u, (uint16_t)(value >> 16));
}

static void put_u64(uint8_t *block, uint32_t at, uint64_t value)
{
    put_u32(block, at, (uint32_t)(value & 0xFFFFFFFFu));
    put_u32(block, at + 4u, (uint32_t)(value >> 32));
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

static void put_bytes(uint8_t *block, uint32_t at, const uint8_t *from, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++) {
        block[at + i] = from[i];
    }
}

static void zero_block(uint8_t *block)
{
    uint32_t i;

    for (i = 0u; i < DEN_SECTOR_BYTES; i++) {
        block[i] = 0u;
    }
}

static int magic_is(const uint8_t *block, uint32_t at, const char *magic)
{
    uint32_t i;

    for (i = 0u; i < 8u; i++) {
        if (block[at + i] != (uint8_t)magic[i]) {
            return 0;
        }
    }
    return 1;
}

static void put_magic(uint8_t *block, uint32_t at, const char *magic)
{
    uint32_t i;

    for (i = 0u; i < 8u; i++) {
        block[at + i] = (uint8_t)magic[i];
    }
}

/* Field offsets live in den_records.h: the companion writes these records too and
 * reads the same table, so a second copy here would be the drift §7.3 refuses. */

/* ------------------------------------------------------------------------- */
/* Errors on disk                                                            */
/* ------------------------------------------------------------------------- */

uint8_t den_refusal_to_disk(den_refusal error)
{
    /* One byte, and the cast is checked by the suite for every value in den_refusal. */
    return (uint8_t)((unsigned)error & 0xFFu);
}

den_refusal den_refusal_from_disk(uint8_t raw)
{
    if (raw > (uint8_t)DEN_REFUSE_RECORD_CRC) {
        return DEN_REFUSE_STATE;
    }
    return (den_refusal)(unsigned)raw;
}

/* ------------------------------------------------------------------------- */
/* Sectors                                                                   */
/* ------------------------------------------------------------------------- */

uint64_t den_slot_manifest_sector(uint32_t slot)
{
    return DEN_RECORDS_SECTOR + ((slot == 0u) ? DEN_SEC_MANIFEST0 : DEN_SEC_MANIFEST1);
}

uint64_t den_slot_image_sector(uint32_t slot)
{
    return DEN_RECORDS_SECTOR + ((slot == 0u) ? DEN_SEC_IMAGE0 : DEN_SEC_IMAGE1);
}

uint32_t den_slot_capacity_bytes(void)
{
    return DEN_IMAGE_MAX_BYTES;
}

static den_refusal io_check(const den_sector_io *io)
{
    if ((io == 0) || (io->read == 0) || (io->write == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (io->sector_bytes != DEN_SECTOR_BYTES) {
        return DEN_REFUSE_ARGUMENT;
    }
    return DEN_REFUSE_NONE;
}

/* Reads one record and returns it with its stored CRC still in the block. */
static den_refusal read_record(const den_sector_io *io, uint64_t sector, uint8_t *block)
{
    den_refusal err = io_check(io);

    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    return io->read((den_sector_io *)io, sector, 1u, block);
}

static den_refusal write_record(const den_sector_io *io, uint64_t sector, const uint8_t *block)
{
    den_refusal err = io_check(io);

    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    return io->write((den_sector_io *)io, sector, 1u, block);
}

/* The CRC as stored covers the block with its own field zeroed. The whole sector is
 * one chunk, so §9.5's module is called with the first-chunk seed: the record and the
 * state log share one CRC-32C and one suite, not two implementations. */
static uint32_t crc_with_field_zeroed(const uint8_t *block, uint32_t field_at)
{
    uint8_t temp[DEN_SECTOR_BYTES];
    uint32_t i;

    for (i = 0u; i < DEN_SECTOR_BYTES; i++) {
        temp[i] = block[i];
    }
    put_u32(temp, field_at, 0u);
    return den_crc32c(0u, temp, DEN_SECTOR_BYTES);
}

/* ------------------------------------------------------------------------- */
/* Header                                                                    */
/* ------------------------------------------------------------------------- */

den_refusal den_header_read(const den_sector_io *io, den_boot_header *out)
{
    uint8_t block[DEN_SECTOR_BYTES];
    den_refusal err;

    if (out == 0) {
        return DEN_REFUSE_ARGUMENT;
    }
    err = read_record(io, DEN_RECORDS_SECTOR + DEN_SEC_HEADER, block);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    if (magic_is(block, DEN_RECORD_MAGIC_AT, DEN_HEADER_MAGIC) == 0) {
        return DEN_REFUSE_MAGIC;
    }
    if (get_u16(block, DEN_RECORD_VERSION_AT) != DEN_RECORD_FORMAT_VERSION) {
        return DEN_REFUSE_VERSION;
    }
    if (crc_with_field_zeroed(block, DEN_RECORD_CRC_AT) != get_u32(block, DEN_RECORD_CRC_AT)) {
        return DEN_REFUSE_RECORD_CRC;
    }

    out->format_version = get_u16(block, DEN_RECORD_VERSION_AT);
    out->board_id = get_u32(block, DEN_HEADER_BOARD_AT);
    out->flags = get_u32(block, DEN_HEADER_FLAGS_AT);
    out->apple_checksum = get_u32(block, DEN_HEADER_APPLE_CHECKSUM_AT);
    out->apple_sector = get_u64(block, DEN_HEADER_APPLE_SECTOR_AT);
    out->apple_bytes = get_u32(block, DEN_HEADER_APPLE_BYTES_AT);
    out->image_capacity = get_u32(block, DEN_HEADER_CAPACITY_AT);

    if (out->image_capacity != DEN_IMAGE_MAX_BYTES) {
        /* A record written for a different slot size is not readable by this
         * bootloader: the manifest's own bounds check would then disagree with the
         * check that put the image there. */
        return DEN_REFUSE_RANGE;
    }
    return DEN_REFUSE_NONE;
}

den_refusal den_header_write(const den_sector_io *io, const den_boot_header *header)
{
    uint8_t block[DEN_SECTOR_BYTES];
    den_refusal err;

    if (header == 0) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (header->image_capacity != DEN_IMAGE_MAX_BYTES) {
        /* Read refuses a header written for a different slot size, so write refuses
         * to produce one. A record this module would not read is not a record it
         * writes, and the refusal has to be the same on both sides. */
        return DEN_REFUSE_RANGE;
    }
    zero_block(block);
    put_magic(block, DEN_RECORD_MAGIC_AT, DEN_HEADER_MAGIC);
    put_u16(block, DEN_RECORD_VERSION_AT, DEN_RECORD_FORMAT_VERSION);
    put_u32(block, DEN_HEADER_BOARD_AT, header->board_id);
    put_u32(block, DEN_HEADER_FLAGS_AT, header->flags);
    put_u32(block, DEN_HEADER_APPLE_CHECKSUM_AT, header->apple_checksum);
    put_u64(block, DEN_HEADER_APPLE_SECTOR_AT, header->apple_sector);
    put_u32(block, DEN_HEADER_APPLE_BYTES_AT, header->apple_bytes);
    put_u32(block, DEN_HEADER_CAPACITY_AT, header->image_capacity);
    put_u32(block, DEN_RECORD_CRC_AT, crc_with_field_zeroed(block, DEN_RECORD_CRC_AT));

    err = write_record(io, DEN_RECORDS_SECTOR + DEN_SEC_HEADER, block);
    return err;
}

/* ------------------------------------------------------------------------- */
/* Manifest                                                                  */
/* ------------------------------------------------------------------------- */

void den_manifest_signing_bytes(const den_manifest *manifest, uint8_t out[DEN_SECTOR_BYTES])
{
    if ((manifest == 0) || (out == 0)) {
        return;
    }
    zero_block(out);
    put_magic(out, DEN_RECORD_MAGIC_AT, DEN_MANIFEST_MAGIC);
    put_u16(out, DEN_RECORD_VERSION_AT, DEN_RECORD_FORMAT_VERSION);
    put_u16(out, DEN_MANIFEST_SLOT_AT, manifest->slot);
    put_u32(out, DEN_MANIFEST_BOARD_AT, manifest->board_id);
    put_u32(out, DEN_MANIFEST_LOAD_AT, manifest->load_address);
    put_u32(out, DEN_MANIFEST_LENGTH_AT, manifest->image_length);
    put_u64(out, DEN_MANIFEST_IMAGE_SECTOR_AT, manifest->image_sector);
    put_u16(out, DEN_MANIFEST_KEY_ID_AT, manifest->key_id);
    put_bytes(out, DEN_MANIFEST_SHA256_AT, manifest->image_sha256, 32u);
    /* The signature field and the CRC field are both left zero here. */
}

static void manifest_to_block(const den_manifest *manifest, uint8_t block[DEN_SECTOR_BYTES])
{
    den_manifest_signing_bytes(manifest, block);
    put_bytes(block, DEN_MANIFEST_SIGNATURE_AT, manifest->signature, 64u);
}

den_refusal den_manifest_read(const den_sector_io *io, uint32_t slot, den_manifest *out)
{
    uint8_t block[DEN_SECTOR_BYTES];
    den_refusal err;

    if ((out == 0) || (slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    err = read_record(io, den_slot_manifest_sector(slot), block);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    if (magic_is(block, DEN_RECORD_MAGIC_AT, DEN_MANIFEST_MAGIC) == 0) {
        return DEN_REFUSE_MAGIC;
    }
    if (get_u16(block, DEN_RECORD_VERSION_AT) != DEN_RECORD_FORMAT_VERSION) {
        return DEN_REFUSE_VERSION;
    }
    if (get_u16(block, DEN_MANIFEST_SLOT_AT) != (uint16_t)slot) {
        /* A manifest that names the other slot has been copied by something that
         * did not understand it. Refuse rather than trust its image_sector. */
        return DEN_REFUSE_STATE;
    }
    if (crc_with_field_zeroed(block, DEN_RECORD_CRC_AT) != get_u32(block, DEN_RECORD_CRC_AT)) {
        return DEN_REFUSE_RECORD_CRC;
    }

    out->format_version = get_u16(block, DEN_RECORD_VERSION_AT);
    out->slot = get_u16(block, DEN_MANIFEST_SLOT_AT);
    out->board_id = get_u32(block, DEN_MANIFEST_BOARD_AT);
    out->load_address = get_u32(block, DEN_MANIFEST_LOAD_AT);
    out->image_length = get_u32(block, DEN_MANIFEST_LENGTH_AT);
    out->image_sector = get_u64(block, DEN_MANIFEST_IMAGE_SECTOR_AT);
    out->key_id = get_u16(block, DEN_MANIFEST_KEY_ID_AT);
    {
        uint32_t i;
        for (i = 0u; i < 32u; i++) {
            out->image_sha256[i] = block[DEN_MANIFEST_SHA256_AT + i];
        }
        for (i = 0u; i < 64u; i++) {
            out->signature[i] = block[DEN_MANIFEST_SIGNATURE_AT + i];
        }
    }
    out->crc32c = get_u32(block, DEN_RECORD_CRC_AT);
    return DEN_REFUSE_NONE;
}

den_refusal den_manifest_write(const den_sector_io *io, const den_manifest *manifest)
{
    uint8_t block[DEN_SECTOR_BYTES];

    if ((manifest == 0) || (manifest->slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    manifest_to_block(manifest, block);
    put_u32(block, DEN_RECORD_CRC_AT, 0u);
    put_u32(block, DEN_RECORD_CRC_AT, crc_with_field_zeroed(block, DEN_RECORD_CRC_AT));
    return write_record(io, den_slot_manifest_sector(manifest->slot), block);
}

/* ------------------------------------------------------------------------- */
/* Boot state                                                                */
/* ------------------------------------------------------------------------- */

static int state_is_coherent(const den_boot_state *state)
{
    uint32_t i;

    if (state->active_slot > 1u) {
        return 0;
    }
    for (i = 0u; i < 2u; i++) {
        if (state->slot_state[i] > (uint16_t)DEN_SLOT_FAILED) {
            return 0;
        }
        if (state->attempts[i] > (uint16_t)DEN_BOOT_ATTEMPTS_MAX) {
            /* More starts than §10.5 allows without a promotion means the counter
             * was not written by this code. */
            return 0;
        }
    }
    return 1;
}

/* One copy, read into its persisted fields only. Where it came from is the caller's
 * fact, not the value's: see den_boot_state_cache. */
static den_refusal state_read_copy(const den_sector_io *io, uint8_t copy, den_boot_state *out)
{
    uint8_t block[DEN_SECTOR_BYTES];
    den_refusal err;
    uint32_t i;

    err = read_record(io, DEN_RECORDS_SECTOR + ((copy == 0u) ? DEN_SEC_STATE0 : DEN_SEC_STATE1), block);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    if (magic_is(block, DEN_RECORD_MAGIC_AT, DEN_STATE_MAGIC) == 0) {
        return DEN_REFUSE_MAGIC;
    }
    if (get_u16(block, DEN_RECORD_VERSION_AT) != DEN_RECORD_FORMAT_VERSION) {
        return DEN_REFUSE_VERSION;
    }
    if (crc_with_field_zeroed(block, DEN_RECORD_CRC_AT) != get_u32(block, DEN_RECORD_CRC_AT)) {
        return DEN_REFUSE_RECORD_CRC;
    }

    out->generation = get_u32(block, DEN_STATE_GENERATION_AT);
    out->active_slot = get_u32(block, DEN_STATE_ACTIVE_AT);
    for (i = 0u; i < 2u; i++) {
        out->slot_state[i] = get_u16(block, DEN_STATE_SLOT_STATE_AT + (i * 2u));
        out->attempts[i] = get_u16(block, DEN_STATE_ATTEMPTS_AT + (i * 2u));
    }
    out->last_reason = get_u32(block, DEN_STATE_REASON_AT);
    return DEN_REFUSE_NONE;
}

den_refusal den_state_read(const den_sector_io *io, den_boot_state *out,
                           den_boot_state_cache *cache)
{
    den_boot_state first;
    den_boot_state second;
    den_refusal err_a;
    den_refusal err_b;
    uint8_t winner;

    if ((out == 0) || (cache == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    err_a = state_read_copy(io, 0u, &first);
    err_b = state_read_copy(io, 1u, &second);

    /* The copy with the higher generation wins: a power cut between the two writes
     * leaves one old and one new, never one ambiguous. Equal generations are an
     * ambiguity this code never writes, so they are refused rather than resolved. */
    if ((err_a == DEN_REFUSE_NONE) && (err_b == DEN_REFUSE_NONE)) {
        if (first.generation == second.generation) {
            cache->copy = 0u;
            cache->loaded = 0u;
            return DEN_REFUSE_STATE;
        }
        if (first.generation > second.generation) {
            winner = 0u;
        } else {
            winner = 1u;
        }
        *out = (winner == 0u) ? first : second;
    } else if (err_a == DEN_REFUSE_NONE) {
        winner = 0u;
        *out = first;
    } else if (err_b == DEN_REFUSE_NONE) {
        winner = 1u;
        *out = second;
    } else {
        /* Neither copy validated. A transport failure is not an empty device:
         * the state may be on the disk and merely unreadable, and §10.10's
         * "the bootloader does not invent a state" means this read fails rather
         * than letting the boot continue from a default. Only two missing
         * magics are unprovisioned; version and CRC failures stay refusals. */
        if ((err_a == DEN_REFUSE_IO) || (err_a == DEN_REFUSE_TIMEOUT)
            || (err_a == DEN_REFUSE_ARGUMENT)) {
            cache->loaded = 0u;
            return err_a;
        }
        if ((err_b == DEN_REFUSE_IO) || (err_b == DEN_REFUSE_TIMEOUT)
            || (err_b == DEN_REFUSE_ARGUMENT)) {
            cache->loaded = 0u;
            return err_b;
        }
        /* Only two absent magics prove an unprovisioned device. A readable
         * record with another format or a torn payload is not absence: preserve
         * that refusal so the caller does not misclassify it as NO_IMAGE. */
        if ((err_a == DEN_REFUSE_MAGIC) && (err_b == DEN_REFUSE_MAGIC)) {
            out->generation = 0u;
            out->active_slot = 0u;
            out->slot_state[0] = (uint16_t)DEN_SLOT_EMPTY;
            out->slot_state[1] = (uint16_t)DEN_SLOT_EMPTY;
            out->attempts[0] = 0u;
            out->attempts[1] = 0u;
            out->last_reason = 0u;
            cache->loaded = 0u;
            return DEN_REFUSE_NONE;
        }
        cache->loaded = 0u;
        if ((err_a == DEN_REFUSE_VERSION) || (err_b == DEN_REFUSE_VERSION)) {
            return DEN_REFUSE_VERSION;
        }
        if ((err_a == DEN_REFUSE_RECORD_CRC)
            || (err_b == DEN_REFUSE_RECORD_CRC)) {
            return DEN_REFUSE_RECORD_CRC;
        }
        return (err_a != DEN_REFUSE_NONE) ? err_a : err_b;
    }

    cache->copy = winner;
    cache->loaded = 1u;
    if (state_is_coherent(out) == 0) {
        cache->loaded = 0u;
        return DEN_REFUSE_STATE;
    }
    return DEN_REFUSE_NONE;
}

/* Everything a state write promises is what the next read must find. */
static int state_matches(const den_boot_state *a, const den_boot_state *b)
{
    uint32_t i;

    if ((a->generation != b->generation) || (a->active_slot != b->active_slot)
        || (a->last_reason != b->last_reason)) {
        return 0;
    }
    for (i = 0u; i < 2u; i++) {
        if ((a->slot_state[i] != b->slot_state[i])
            || (a->attempts[i] != b->attempts[i])) {
            return 0;
        }
    }
    return 1;
}

den_refusal den_state_write(const den_sector_io *io,
                            const den_boot_state *next,
                            den_boot_state *state,
                            den_boot_state_cache *cache)
{
    uint8_t block[DEN_SECTOR_BYTES];
    uint8_t target;
    uint32_t generation;
    uint32_t i;
    den_refusal err;
    den_boot_state check;

    if ((next == 0) || (state == 0) || (cache == 0)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (state_is_coherent(next) == 0) {
        return DEN_REFUSE_STATE;
    }

    /* Write the copy that is *not* the newest one. A cut during this write therefore
     * leaves the newest good copy untouched, which is the whole of §14.8 case 2. */
    target = ((cache->loaded != 0u) && (cache->copy == 0u)) ? 1u : 0u;
    generation = state->generation + 1u;

    zero_block(block);
    put_magic(block, DEN_RECORD_MAGIC_AT, DEN_STATE_MAGIC);
    put_u16(block, DEN_RECORD_VERSION_AT, DEN_RECORD_FORMAT_VERSION);
    put_u32(block, DEN_STATE_GENERATION_AT, generation);
    put_u32(block, DEN_STATE_ACTIVE_AT, next->active_slot);
    for (i = 0u; i < 2u; i++) {
        put_u16(block, DEN_STATE_SLOT_STATE_AT + (i * 2u), next->slot_state[i]);
        put_u16(block, DEN_STATE_ATTEMPTS_AT + (i * 2u), next->attempts[i]);
    }
    put_u32(block, DEN_STATE_REASON_AT, next->last_reason);
    put_u32(block, DEN_RECORD_CRC_AT, crc_with_field_zeroed(block, DEN_RECORD_CRC_AT));

    err = write_record(io, DEN_RECORDS_SECTOR + ((target == 0u) ? DEN_SEC_STATE0 : DEN_SEC_STATE1), block);
    if (err == DEN_REFUSE_NONE) {
        den_boot_state expected = *next;        /* what the next read has to find */

        expected.generation = generation;
        /* Read it back. A write that did not land is the same as a write that never
         * happened, and the caller has to know before it launches anything. */
        err = state_read_copy(io, target, &check);
        if (err != DEN_REFUSE_NONE) {
            err = DEN_REFUSE_IO;
        } else if (state_matches(&check, &expected) == 0) {
            err = DEN_REFUSE_IO;
        }
    }

    if (err != DEN_REFUSE_NONE) {
        /* Nothing is committed. Not the generation, not the copy, and above all not
         * the caller's `next`: a failed promotion must leave memory saying `trying`
         * when the disk still says `trying`, or the retry short-circuits and the
         * three-start rule marks a working image failed. */
        return err;
    }

    *state = *next;
    state->generation = generation;
    cache->copy = target;
    cache->loaded = 1u;
    return DEN_REFUSE_NONE;
}
