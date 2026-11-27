/* den_boot_key.h — the one public key, §10.4.
 *
 * Not a list, not a keyring, not a certificate chain with an expiry date that bricks
 * a working device on a day nobody wrote down. One key, compiled in. Rotating it
 * means shipping a new bootloader, which means DFU, and §10.4 accepts that cost.
 *
 * The verifier in den_verify.c reaches this key by name and has no parameter that
 * could carry another one. That is deliberate: "exactly one key" is a property of
 * the signatures in this tree, not a rule a reviewer has to remember.
 */
#ifndef DEN_BOOT_KEY_H
#define DEN_BOOT_KEY_H

#include <stdint.h>

#include "den_ed25519.h"

/* A label carried in the manifest, never a selector. A manifest that names a
 * different key is refused before the arithmetic starts (§10.4, DEN_REFUSE_KEY), which
 * turns "signed by the wrong thing" into a distinct refusal from "signed wrongly". */
#define DEN_BOOT_KEY_ID 0x64B1u

extern const uint8_t den_boot_key_public[DEN_ED25519_PUBLIC_BYTES];

#endif /* DEN_BOOT_KEY_H */
