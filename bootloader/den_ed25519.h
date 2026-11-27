/* den_ed25519.h — one ed25519 verification, for §10.3's fifth check.
 *
 * §10.4: exactly one public key is compiled into the bootloader. This module holds
 * the verifier; the key itself is in den_boot_key.h, and nothing here selects
 * between keys because there is only ever one.
 *
 * The signature covers the manifest, never the image. The image is bound by the
 * SHA-256 inside the manifest, so one signature check plus one digest check covers
 * both, and the image does not have to be loaded to be refused.
 *
 * §13.10 records what this is: a small, unoptimised, well-understood
 * implementation, measured in bytes rather than argued about. Speed is not its
 * purpose. It is **not** constant time, and §13.10 says why that is a decision:
 * the signature being checked is our own firmware's, presented by a device the
 * attacker already controls.
 *
 * Two properties worth knowing before changing it:
 *
 *   1. `S` is rejected when it is not canonical (S >= L). That is the malleability
 *      check, and it costs two comparisons.
 *   2. The challenge is used **unreduced** — the full 512 bits of the hash, not the
 *      hash mod L. The group equation [S]B = R + [k]A holds exactly for the
 *      unreduced k, so the reduction is not needed for correctness; it costs about
 *      260 extra point doublings per check and saves an implementation of
 *      arithmetic modulo L. On a boot with one check that is the right trade.
 */
#ifndef DEN_ED25519_H
#define DEN_ED25519_H

#include <stddef.h>
#include <stdint.h>

#include "den_boot_types.h"

#define DEN_ED25519_PUBLIC_BYTES 32u
#define DEN_ED25519_SIGNATURE_BYTES 64u

/* Returns DEN_REFUSE_NONE only if the signature is valid for this message under this key.
 * Every other outcome is a refusal, and the caller must not distinguish them: the
 * bootloader's answer to the firmware is no either way (§10.3).
 *
 * `public_key` is 32 bytes, `signature` is 64 bytes. `message` may be any length
 * and is not copied. */
den_refusal den_ed25519_verify(const uint8_t public_key[DEN_ED25519_PUBLIC_BYTES],
                           const uint8_t signature[DEN_ED25519_SIGNATURE_BYTES],
                           const uint8_t *message,
                           size_t message_length);

#endif /* DEN_ED25519_H */
