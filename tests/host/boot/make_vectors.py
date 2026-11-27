"""make_vectors.py — writes tests/host/vectors.txt.

Run it with:  python3 tests/host/make_vectors.py > tests/host/vectors.txt

Pure standard library (§13.13). The digests come from `hashlib`, the signatures from
`ed25519_ref.py`, which `check_reference.py` checks against OpenSSL's ed25519 on two
hundred random seeds before this file is trusted.

The negative cases are the point of the file. A verifier that accepts everything
passes every positive vector ever written, so each of these is a signature that a
careless implementation would accept:
"""

import hashlib
import random
import sys

sys.path.insert(0, ".")
import ed25519_ref as ref  # noqa: E402


def emit(kind, *fields):
    print(kind + " " + " ".join(fields))


def data(value):
    """A message in the vector file: hex, or a single dash for the empty one."""
    return value.hex() if value else "-"


def main():
    print("# DenPod boot-chain vectors.")
    print("# Regenerate: python3 tests/host/make_vectors.py > tests/host/vectors.txt")
    print("# Digests: hashlib. Signatures: ed25519_ref.py, checked against OpenSSL.")
    print("# One ed25519 case per line: public key, signature, message, expected verdict.")
    print()

    # --- SHA-256: the empty string, the padding boundaries, and long input.
    messages = [b"", b"abc", b"a" * 55, b"a" * 56, b"a" * 63, b"a" * 64,
                bytes(range(256)), b"\xff" * 1000]
    for message in messages:
        emit("sha256", data(message), hashlib.sha256(message).hexdigest())

    # --- CRC-32C. "123456789" gives e3069283, the published check value for this
    # polynomial, which is evidence from outside this repository.
    print()
    def crc32c(data):
        crc = 0xFFFFFFFF
        for byte in data:
            crc ^= byte
            for _ in range(8):
                crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
        return crc ^ 0xFFFFFFFF

    for message in [b"", b"123456789", b"\x00" * 32, bytes(range(256))]:
        emit("crc32c", data(message), "%08x" % crc32c(message))

    # --- ed25519
    print()
    rnd = random.Random(6)
    for index in range(24):
        seed = bytes(rnd.randrange(256) for _ in range(32))
        message = bytes(rnd.randrange(256) for _ in range(rnd.randrange(0, 200)))
        public = ref.public_key(seed)
        signature = ref.sign(seed, message)
        emit("ed25519", public.hex(), signature.hex(), data(message), "ok")

        # Mutation 1: one bit of the message, signature untouched.
        changed = bytes([message[0] ^ 1]) if message else b"\x01"
        emit("ed25519", public.hex(), signature.hex(), data(changed), "bad")

        # Mutation 2: one bit of the signature.
        broken = bytearray(signature)
        broken[index % 64] ^= 0x40
        emit("ed25519", public.hex(), bytes(broken).hex(), data(message), "bad")

        # Mutation 3: S + L, which is the same signature value modulo the group
        # order and must still be refused (§10.3: one signature, one encoding).
        s = int.from_bytes(signature[32:], "little")
        malleable = signature[:32] + int.to_bytes(s + ref.L, 32, "little")
        emit("ed25519", public.hex(), malleable.hex(), data(message), "bad")

        # Mutation 4: the wrong public key.
        other_seed = bytes(rnd.randrange(256) for _ in range(32))
        emit("ed25519", ref.public_key(other_seed).hex(), signature.hex(), data(message), "bad")

    # --- ed25519 refusals that need a crafted encoding rather than a mutation.
    print()
    seed = bytes(32)
    public = ref.public_key(seed)
    signature = ref.sign(seed, b"crafted")
    # R encoded as a y value at or above p: not a canonical point encoding.
    high = bytearray(signature)
    high[0:32] = (2 ** 255 - 19).to_bytes(32, "little")
    emit("ed25519", public.hex(), bytes(high).hex(), b"crafted".hex(), "bad")
    # The all-ones signature.
    emit("ed25519", public.hex(), "ff" * 64, b"crafted".hex(), "bad")
    # The zero signature.
    emit("ed25519", public.hex(), "00" * 64, b"crafted".hex(), "bad")
    # A public key whose y is at or above p.
    emit("ed25519", (2 ** 255 - 19).to_bytes(32, "little").hex(), signature.hex(),
         b"crafted".hex(), "bad")
    # The identity as a public key: a small-order point, and a signature over it
    # that the naive equation would accept.
    emit("ed25519", (1).to_bytes(32, "little").hex(), signature.hex(),
         b"crafted".hex(), "bad")


if __name__ == "__main__":
    main()
