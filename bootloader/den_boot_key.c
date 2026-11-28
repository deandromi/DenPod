/* den_boot_key.c — the development key, and what has to happen before release.
 *
 * THIS KEY IS NOT A SECRET AND MUST NOT SHIP.
 *
 * It is derived from the fixed string
 *
 *     "denpod development signing key - not for release"
 *
 * through SHA-256, which means anyone with this repository can sign an image this
 * bootloader accepts. That is exactly what a development key is for: it makes the
 * suites able to build manifests that are correctly signed for the wrong board, the
 * wrong length and the wrong everything else, which is the only way to test those
 * refusals. The seed lives in `tests/host/boot/bootimage.py`, so the property is
 * stated rather than hidden.
 *
 * §10.4's promise — that only our firmware loads — is a promise about the *release*
 * key. Before the first device run:
 *
 *   1. generate the real keypair with the companion's key tool, offline;
 *   2. put the public half here with a key id derived from it;
 *   3. delete the development seed from `tests/host/boot/bootimage.py` and the
 *      vectors derived from it;
 *   4. `make check-key DEN_RELEASE=1` (in bootloader/Makefile) fails while these 32
 *      bytes are still the development key. The gate compares the bytes' SHA-256
 *      with the digest in `check_key.py`, not the key id — the id is a label, and
 *      changing it cannot make a release build. The selftest proves both halves.
 *
 * The private half of the release key belongs to the owner and never enters this
 * repository. §9.1 says the companion writes the boot records; that is where the
 * signing happens.
 */

#include "den_boot_key.h"

const uint8_t den_boot_key_public[DEN_ED25519_PUBLIC_BYTES] = {
    0x30u, 0xA7u, 0xFFu, 0x99u, 0x8Fu, 0x82u, 0xA1u, 0x93u,
    0x90u, 0x1Bu, 0x5Eu, 0x48u, 0xBFu, 0x21u, 0x6Au, 0x91u,
    0xA3u, 0xF8u, 0x34u, 0x10u, 0x6Du, 0xB7u, 0x03u, 0xF6u,
    0xFFu, 0xE1u, 0x43u, 0x9Eu, 0xDFu, 0x90u, 0x2Au, 0x6Bu
};
