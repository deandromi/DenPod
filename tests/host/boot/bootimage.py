"""bootimage.py — builds boot-partition records for the host suites.

It writes the same bytes the companion will write: the header, the two manifests, the
two boot-state copies and the image slots. Every offset here mirrors an offset in
`den_records.c`, and that duplication is checked rather than trusted — the suites read
records back through the C and compare field by field, so a drift between this file and
the bootloader fails a test instead of producing an image the device cannot read.

Signing uses `ed25519_ref.py`, which is checked against OpenSSL by
`check_reference.py`.

The key here is the development key from `den_boot_key.c`. It is not a secret; that
file says why, and what has to happen before release.
"""

import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ed25519_ref  # noqa: E402

SECTOR = 512
RECORDS_SECTOR = 0x4000
SEC_HEADER = 0
SEC_MANIFEST0 = 1
SEC_MANIFEST1 = 2
SEC_STATE0 = 3
SEC_STATE1 = 4
SEC_IMAGE0 = 256
SEC_IMAGE1 = 16640
IMAGE_MAX_BYTES = 0x800000
FORMAT_VERSION = 1
HEADER_MAGIC = b"DENPBOOT"
MANIFEST_MAGIC = b"DENPMANI"
STATE_MAGIC = b"DENPSTAT"
KEY_ID = 0x64B1

# §1.2 names the SoC, not a board id. A number invented here would be a fact without a
# source (§0.5), so this is unmistakably a placeholder: the suites only need a value
# that either matches the running board or does not.
DEV_BOARD = 0x00000001
OTHER_BOARD = 0x00000002

EMPTY, TRYING, GOOD, FAILED = 0, 1, 2, 3

DEV_SEED = hashlib.sha256(b"denpod development signing key - not for release").digest()
OTHER_SEED = hashlib.sha256(b"a key that is not the one in the bootloader").digest()


def crc32c(data):
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def _put(block, at, value, width):
    block[at:at + width] = int(value).to_bytes(width, "little")


def header(board=DEV_BOARD, capacity=IMAGE_MAX_BYTES, version=FORMAT_VERSION,
           magic=HEADER_MAGIC, apple_sector=1, apple_bytes=110920, apple_checksum=0):
    block = bytearray(SECTOR)
    block[0:8] = magic
    _put(block, 8, version, 2)
    _put(block, 12, board, 4)
    _put(block, 16, 0, 4)
    _put(block, 20, apple_checksum, 4)
    _put(block, 24, apple_sector, 8)
    _put(block, 32, apple_bytes, 4)
    _put(block, 36, capacity, 4)
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def manifest(slot, image_sector, image_length, image_sha256, board=DEV_BOARD,
             load_address=0x08000000, key_id=KEY_ID, seed=DEV_SEED,
             version=FORMAT_VERSION, magic=MANIFEST_MAGIC, signature=None):
    """Builds a manifest, signed unless `signature` is given.

    The two-zeroing rule from den_records.h: the signature covers the block with crc
    and signature zeroed, and the crc covers the block with its own field zeroed.
    """
    block = bytearray(SECTOR)
    block[0:8] = magic
    _put(block, 8, version, 2)
    _put(block, 10, slot, 2)
    _put(block, 12, board, 4)
    _put(block, 16, load_address, 4)
    _put(block, 20, image_length, 4)
    _put(block, 24, image_sector, 8)
    _put(block, 32, key_id, 2)
    block[36:68] = image_sha256
    # crc and signature fields are already zero
    if signature is None:
        signature = ed25519_ref.sign(seed, bytes(block))
    block[68:132] = signature
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def state(generation, active, states, attempts, reason=0, version=FORMAT_VERSION,
          magic=STATE_MAGIC):
    block = bytearray(SECTOR)
    block[0:8] = magic
    _put(block, 8, version, 2)
    _put(block, 12, generation, 4)
    _put(block, 16, active, 4)
    _put(block, 20, states[0], 2)
    _put(block, 22, states[1], 2)
    _put(block, 24, attempts[0], 2)
    _put(block, 26, attempts[1], 2)
    _put(block, 28, reason, 4)
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def image_sector(slot):
    return RECORDS_SECTOR + (SEC_IMAGE0 if slot == 0 else SEC_IMAGE1)


def manifest_sector(slot):
    return RECORDS_SECTOR + (SEC_MANIFEST0 if slot == 0 else SEC_MANIFEST1)


def state_sector(copy):
    return RECORDS_SECTOR + (SEC_STATE0 if copy == 0 else SEC_STATE1)


def firmware_image(size=4096, seed=0x11):
    """A deterministic, incompressible-ish blob. Not an image of anything: the
    bootloader never looks inside it, only at its digest."""
    out = bytearray()
    counter = 0
    while len(out) < size:
        out += hashlib.sha256(b"denpod firmware" + bytes([seed, counter])).digest()
        counter += 1
    return bytes(out[:size])


class Disk:
    """The commands that build a disk in the engine, in order."""

    def __init__(self, sectors=(RECORDS_SECTOR + SEC_IMAGE1 + IMAGE_MAX_BYTES // SECTOR)):
        self.sectors = sectors
        self.commands = ["load zero %d" % sectors]

    def put(self, sector, block):
        assert len(block) == SECTOR, "a record is one sector"
        self.commands.append("put %d %s" % (sector, block.hex()))
        return self

    def put_image(self, slot, data):
        """Writes an image as whole sectors, which is how it will be read."""
        padded = data + b"\x00" * ((-len(data)) % SECTOR)
        first = image_sector(slot)
        for index in range(0, len(padded), SECTOR):
            self.put(first + index // SECTOR, padded[index:index + SECTOR])
        return self

    def header(self, **kwargs):
        return self.put(RECORDS_SECTOR + SEC_HEADER, header(**kwargs))

    def manifest(self, slot, image_length, data=None, **kwargs):
        payload = data if data is not None else firmware_image(image_length)
        return self.put(manifest_sector(slot),
                        manifest(slot, image_sector(slot), image_length,
                                 hashlib.sha256(payload).digest(), **kwargs))

    def state(self, copy, generation, active, states, attempts, reason=0):
        return self.put(state_sector(copy), state(generation, active, states, attempts, reason))

    def install(self, slot, board=DEV_BOARD, size=4096, payload=None, state_kwargs=None,
                manifest_kwargs=None):
        """A complete, valid installation in one call: image, manifest, header."""
        payload = payload if payload is not None else firmware_image(size)
        self.put_image(slot, payload)
        self.put(manifest_sector(slot),
                 manifest(slot, image_sector(slot), len(payload),
                          hashlib.sha256(payload).digest(),
                          board=board, **(manifest_kwargs or {})))
        return self
