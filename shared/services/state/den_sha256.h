/* den_sha256.h — SHA-256 over an image, for §10.3's fourth check.
 *
 * The digest is compared against the one inside the manifest, and the manifest is
 * what carries the signature, so this is what binds the bytes on the disk to the
 * bytes that were signed. It is a separate module from the ed25519 verification
 * because the two are checked separately: a wrong digest and a wrong signature are
 * different refusals (§14.9 names both).
 */
#ifndef DEN_SHA256_H
#define DEN_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define DEN_SHA256_BYTES 32u

/* A running context, so an image is hashed in pieces as it is read instead of
 * being loaded whole first (§12.8's code region is bounded, and the bootloader
 * must not need the image in DRAM to know whether it may have it). */
typedef struct den_sha256 {
    uint32_t state[8];
    uint64_t total_bytes;
    uint8_t  block[64];
    uint32_t block_used;
} den_sha256;

void den_sha256_init(den_sha256 *ctx);
void den_sha256_update(den_sha256 *ctx, const uint8_t *data, size_t length);
void den_sha256_final(den_sha256 *ctx, uint8_t out[DEN_SHA256_BYTES]);

/* The one-shot form, for a manifest or a header rather than an image. */
void den_sha256_hash(const uint8_t *data, size_t length, uint8_t out[DEN_SHA256_BYTES]);

#endif /* DEN_SHA256_H */
