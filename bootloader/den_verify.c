/* den_verify.c — see den_verify.h. */

#include "den_verify.h"

#include "den_boot_key.h"
#include "den_ed25519.h"
#include "den_sha256.h"

/* Four sectors at a time: one read call covers a whole 2 KiB chunk, small enough
 * that the bootloader's stack stays inside what §12.8's working set can spare. The
 * image is hashed as it is read, so it never has to fit in DRAM to be refused. */
#define VERIFY_CHUNK_SECTORS 4u
#define VERIFY_CHUNK_BYTES (VERIFY_CHUNK_SECTORS * DEN_SECTOR_BYTES)

/* §10.3's fourth check: SHA-256 over the image, compared with the manifest. */
static den_refusal digest_image(const den_sector_io *io, const den_manifest *manifest,
                            uint8_t out[DEN_SHA256_BYTES])
{
    uint8_t buffer[VERIFY_CHUNK_BYTES];
    den_sha256 hash;
    uint32_t done = 0u;

    den_sha256_init(&hash);
    while (done < manifest->image_length) {
        uint32_t remaining = manifest->image_length - done;
        uint32_t bytes = (remaining > VERIFY_CHUNK_BYTES) ? VERIFY_CHUNK_BYTES : remaining;
        uint32_t sectors = (bytes + DEN_SECTOR_BYTES - 1u) / DEN_SECTOR_BYTES;
        uint64_t at = manifest->image_sector + (done / DEN_SECTOR_BYTES);
        den_refusal err;

        err = io->read((den_sector_io *)io, at, sectors, buffer);
        if (err != DEN_REFUSE_NONE) {
            /* Preserve the specific refusal. A timeout is not a generic IO
             * error: the diagnostic bands and the terminal classification
             * distinguish them, and collapsing TIMEOUT to IO loses the fact
             * that the drive was slow rather than wrong. */
            return err;
        }
        den_sha256_update(&hash, buffer, bytes);
        done += bytes;
    }
    den_sha256_final(&hash, out);
    return DEN_REFUSE_NONE;
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

den_refusal den_verify_slot(const den_sector_io *io,
                        const den_verify_context *context,
                        uint32_t slot,
                        den_verified *out)
{
    den_boot_header header;
    den_manifest manifest;
    uint8_t signing[DEN_SECTOR_BYTES];
    uint8_t digest[DEN_SHA256_BYTES];
    den_refusal err;

    if ((io == 0) || (context == 0) || (out == 0) || (slot > 1u)) {
        return DEN_REFUSE_ARGUMENT;
    }
    if (io->sector_bytes != DEN_SECTOR_BYTES) {
        return DEN_REFUSE_ARGUMENT;
    }

    /* 1. magic and format version, header first: a partition this bootloader does not
     *    understand is refused before anything in it is believed. */
    err = den_header_read(io, &header);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }

    /* 2. the manifest's own magic and format version. */
    err = den_manifest_read(io, slot, &manifest);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }

    /* 3. board id. A firmware for another board is refused, not attempted. Both the
     *    header and the manifest have to agree with the board we are running on,
     *    because either one being wrong means the records were written for something
     *    else. */
    if ((header.board_id != context->board_id) || (manifest.board_id != context->board_id)) {
        return DEN_REFUSE_BOARD;
    }

    /* 4. load address and length, against the memory map. */
    if (manifest.image_length == 0u) {
        return DEN_REFUSE_RANGE;
    }
    if (manifest.image_length > den_slot_capacity_bytes()) {
        return DEN_REFUSE_RANGE;
    }
    if (manifest.image_sector != den_slot_image_sector(slot)) {
        /* The manifest does not describe this slot. Trusting it would let a
         * correctly signed manifest for slot 0 vouch for bytes in slot 1. */
        return DEN_REFUSE_RANGE;
    }
    if ((manifest.load_address & 3u) != 0u) {
        /* ARM entry point and word-aligned SDRAM load require 4-byte alignment. */
        return DEN_REFUSE_RANGE;
    }
    if ((manifest.load_address < context->window.load_min)
        || (manifest.load_address > context->window.load_max)) {
        return DEN_REFUSE_RANGE;
    }
    if ((manifest.image_length - 1u) > (context->window.load_max - manifest.load_address)) {
        /* Written as a difference so the comparison cannot overflow: adding the
         * length to the address is the natural form and it wraps on a 32-bit word. */
        return DEN_REFUSE_RANGE;
    }

    /* 5. §10.4's key label. A manifest for another key is refused before the
     *    arithmetic, so "wrong key" and "wrong signature" stay distinguishable. */
    if (manifest.key_id != DEN_BOOT_KEY_ID) {
        return DEN_REFUSE_KEY;
    }

    /* 6. SHA-256 over the image. */
    err = digest_image(io, &manifest, digest);
    if (err != DEN_REFUSE_NONE) {
        return err;
    }
    if (bytes_equal(digest, manifest.image_sha256, DEN_SHA256_BYTES) == 0) {
        return DEN_REFUSE_DIGEST;
    }

    /* 7. the ed25519 signature over the manifest, against the one compiled-in key. */
    den_manifest_signing_bytes(&manifest, signing);
    if (den_ed25519_verify(den_boot_key_public, manifest.signature, signing, DEN_SECTOR_BYTES) != DEN_REFUSE_NONE) {
        return DEN_REFUSE_SIGNATURE;
    }

    /* The sixth item of §10.3 — the boot state — decides *which* slot is tried at
     * all, so it is den_bootstate_choose's job and it has already happened by the
     * time this runs. That is a departure from the order the section lists them in,
     * and it is the only order that can work: a check about which slot to verify
     * cannot come after verifying one. */
    out->slot = slot;
    out->load_address = manifest.load_address;
    out->image_length = manifest.image_length;
    {
        uint32_t i;
        for (i = 0u; i < DEN_SHA256_BYTES; i++) {
            out->image_sha256[i] = manifest.image_sha256[i];
        }
    }
    return DEN_REFUSE_NONE;
}
