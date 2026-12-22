#!/usr/bin/env python3
"""Cross-check ed25519_ref.py against OpenSSL through `cryptography`.

This is an optional development evidence command, not a root-suite dependency:
the signer and the firmware tools remain standard-library-only (§13.13). Run:

    python3 tests/host/boot/check_reference.py

The default 200 deterministic seeds match make_vectors.py's evidence claim.
No real key material is read or written.
"""

import argparse
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ed25519_ref as ref  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seeds", type=int, default=200)
    parser.add_argument("--seed", type=int, default=6)
    args = parser.parse_args()
    if args.seeds <= 0:
        parser.error("--seeds must be positive")
    try:
        from cryptography.exceptions import InvalidSignature
        from cryptography.hazmat.primitives.asymmetric.ed25519 import (
            Ed25519PrivateKey,
        )
        from cryptography.hazmat.primitives.serialization import (
            Encoding,
            PublicFormat,
        )
    except ImportError as error:
        print("OpenSSL cross-check unavailable: install cryptography: %s" % error,
              file=sys.stderr)
        return 2

    rnd = random.Random(args.seed)
    for index in range(args.seeds):
        seed = rnd.randbytes(32)
        message = rnd.randbytes((index * 37) % 1025)
        private = Ed25519PrivateKey.from_private_bytes(seed)
        openssl_public = private.public_key().public_bytes(
            Encoding.Raw, PublicFormat.Raw)
        reference_public = ref.public_key(seed)
        if reference_public != openssl_public:
            raise AssertionError("public key mismatch at seed %d" % index)

        openssl_signature = private.sign(message)
        reference_signature = ref.sign(seed, message)
        if reference_signature != openssl_signature:
            raise AssertionError("signature mismatch at seed %d" % index)
        private.public_key().verify(reference_signature, message)
        if not ref.verify(openssl_public, openssl_signature, message):
            raise AssertionError("reference verify refused OpenSSL at seed %d" % index)

        changed = bytes([message[0] ^ 1]) + message[1:] if message else b"x"
        if ref.verify(openssl_public, openssl_signature, changed):
            raise AssertionError("reference accepted a changed message at seed %d" % index)
        try:
            private.public_key().verify(openssl_signature, changed)
        except InvalidSignature:
            pass
        else:
            raise AssertionError("OpenSSL accepted a changed message at seed %d" % index)

    print("ed25519_ref vs OpenSSL: %d seeds; public keys and signatures identical; "
          "changed messages refused by both" % args.seeds)
    return 0


if __name__ == "__main__":
    sys.exit(main())
