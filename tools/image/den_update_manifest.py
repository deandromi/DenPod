#!/usr/bin/env python3
"""den_update_manifest.py — the 512-byte DENPUPDT block the companion reads.

§7.8's update check needs a release description that the boot records cannot
carry: one bootloader and one firmware, with two product versions, the bootloader
SHA-256 the records do not have, and the firmware entry in the boot manifest's own
field names. `companion/Sources/DenPodCompanion/UpdateManifest.swift` is the
format authority and its header is the table this file mirrors:

    offset  width  field
    0       8      magic "DENPUPDT"
    8       2      format version (1)
    10      2      reserved (0)
    12      6      bootloader version: major, minor, patch (three u16)
    18      6      firmware version: major, minor, patch (three u16)
    24      4      board id
    28      4      bootloader image length (the header's apple_bytes)
    32      4      bootloader Apple checksum (the header's apple_checksum)
    36      32     bootloader SHA-256
    68      4      firmware load address
    72      4      firmware image length
    76      2      firmware key id
    78      2      firmware slot (0 or 1)
    80      32     firmware SHA-256
    112     64     firmware ed25519 signature
    176     332    zero
    508     4      CRC-32C over the block with its own field zeroed

Everything is little-endian, field by field, and no byte is read by casting a
struct at a buffer (§13.6). The CRC is `den_fw_pack.crc32c`, imported rather than
copied (§3.1.2): the boot records and this envelope use the same polynomial.

Inputs:

    --part FILE            a boot-partition image: `DENPBOOT` plus the slot
                           manifests. `--part-origin auto` finds the record area
                           at 0 (`records`) or at 0x4000 sectors (`partition`).
    --bootloader FILE      the .ipod DFU image. Its 8-byte Apple header is
                           big-endian: checksum, then the model name "ip6g".
                           Length and SHA-256 are the whole file's.
    --boot-version X.Y.Z   the bootloader release's product version
    --fw-version X.Y.Z     the firmware release's product version
    --out FILE             where the 512 bytes go

The firmware entry is read from the part's manifest, never guessed: load
address, length, key id, slot, SHA-256 and signature are the signed record's own
fields. When both slots hold a manifest, `--slot` says which release this is.
`--firmware FILE` re-hashes the flat image and refuses a disagreement, and the
payload embedded in the part is checked against the same digest when it is
present. The header's `apple_bytes`/`apple_checksum` are checked against the
.ipod when they are non-zero; zero there means "not described by this file"
(den_fw_pack.py), not a contradiction.

Standard library only, per §13.13. `--selftest` packs a real dummy firmware with
den_fw_pack.py, generates the block, decodes every field back with literal
offsets, and shows each refusal refusing.
"""

import argparse
import hashlib
import os
import struct
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import den_fw_pack  # noqa: E402
from den_fw_pack import crc32c  # noqa: E402

# --- the DENPUPDT envelope, from UpdateManifest.swift ------------------------
MAGIC = b"DENPUPDT"
UPDATE_FORMAT_VERSION = 1
BOOTLOADER_VERSION_AT = 12
FIRMWARE_VERSION_AT = 18
BOARD_ID_AT = 24
BOOTLOADER_LENGTH_AT = 28
BOOTLOADER_CHECKSUM_AT = 32
BOOTLOADER_SHA256_AT = 36
FIRMWARE_LOAD_ADDRESS_AT = 68
FIRMWARE_LENGTH_AT = 72
FIRMWARE_KEY_ID_AT = 76
FIRMWARE_SLOT_AT = 78
FIRMWARE_SHA256_AT = 80
FIRMWARE_SIGNATURE_AT = 112
CRC_AT = 508
SHA256_BYTES = 32
SIGNATURE_BYTES = 64
VERSION_FIELDS = 3

# den_records.h's header offsets, mirrored here because this file reads a header
# den_fw_pack.py wrote and there is no Python copy of that table to import.
HEADER_APPLE_CHECKSUM_AT = 20
HEADER_APPLE_BYTES_AT = 32

# The .ipod container is `utils/mks5lboot`'s (tools/image/den_image.py): a
# big-endian checksum, then the model name the installer compares.
IPOD_MODEL = b"ip6g"
IPOD_HEADER_BYTES = 8


def _u(block, at, width):
    return int.from_bytes(block[at:at + width], "little")


def _put(block, at, value, width):
    block[at:at + width] = int(value).to_bytes(width, "little")


def _crc(block):
    """CRC-32C with the CRC field zeroed, the rule both records and this block use."""
    copy = bytearray(block)
    copy[CRC_AT:CRC_AT + 4] = b"\x00" * 4
    return crc32c(bytes(copy))


def _check_record(block, label):
    version = _u(block, 8, 2)
    if version != den_fw_pack.FORMAT_VERSION:
        raise SystemExit("REFUSED: %s has format version %d; this build reads %d"
                         % (label, version, den_fw_pack.FORMAT_VERSION))
    stored = _u(block, CRC_AT, 4)
    computed = _crc(block)
    if stored != computed:
        raise SystemExit("REFUSED: %s has crc32c 0x%08x, the block is 0x%08x"
                         % (label, stored, computed))


def _origin_of(data, requested, path):
    if requested == "records":
        return 0
    if requested == "partition":
        return den_fw_pack.RECORDS_SECTOR * den_fw_pack.SECTOR

    if data[:8] == den_fw_pack.HEADER_MAGIC:
        return 0
    at = den_fw_pack.RECORDS_SECTOR * den_fw_pack.SECTOR
    if data[at:at + 8] == den_fw_pack.HEADER_MAGIC:
        return at
    # No header to go by: the manifest's own sector is the other tell.
    if data[den_fw_pack.SECTOR:den_fw_pack.SECTOR + 8] == den_fw_pack.MANIFEST_MAGIC:
        return 0
    if data[at + den_fw_pack.SECTOR:at + den_fw_pack.SECTOR + 8] == \
            den_fw_pack.MANIFEST_MAGIC:
        return at
    raise SystemExit(
        "REFUSED: %s: no DENPBOOT header at 0 or 0x%x, and no DENPMANI manifest "
        "at sector 1 of either origin" % (path, at))


def read_part(path, origin="auto"):
    """Returns (file bytes, record-area offset, header block or None, manifests).

    `manifests` is a list of (slot, 512-byte block), one per readable slot.
    """
    try:
        with open(path, "rb") as handle:
            data = handle.read()
    except OSError as error:
        raise SystemExit("REFUSED: %s: %s" % (path, error))

    base = _origin_of(data, origin, path)

    header = None
    candidate = data[base:base + den_fw_pack.SECTOR]
    if candidate[:8] == den_fw_pack.HEADER_MAGIC:
        _check_record(candidate, "the DENPBOOT header in %s" % path)
        header = candidate

    manifests = []
    for sector, slot in ((den_fw_pack.SEC_MANIFEST0, 0),
                         (den_fw_pack.SEC_MANIFEST1, 1)):
        at = base + sector * den_fw_pack.SECTOR
        block = data[at:at + den_fw_pack.SECTOR]
        if len(block) == den_fw_pack.SECTOR and block[:8] == den_fw_pack.MANIFEST_MAGIC:
            _check_record(block, "the DENPMANI manifest in slot %d" % slot)
            stored = _u(block, 10, 2)
            if stored != slot:
                raise SystemExit(
                    "REFUSED: the manifest in slot %d's sector says slot %d; the "
                    "bootloader refuses that" % (slot, stored))
            manifests.append((slot, block))

    if not manifests:
        raise SystemExit("REFUSED: %s: no DENPMANI manifest in slot 0's or "
                         "slot 1's sector" % path)
    return data, base, header, manifests


def choose_manifest(manifests, slot):
    if slot is not None:
        for candidate, block in manifests:
            if candidate == slot:
                return block
        raise SystemExit("REFUSED: --slot %d, but the part holds %s"
                         % (slot, ", ".join("slot %d" % candidate
                                            for candidate, _ in manifests)))
    if len(manifests) == 1:
        return manifests[0][1]
    raise SystemExit("REFUSED: the part holds manifests for both slots; --slot "
                     "says which release this is")


def read_bootloader(path):
    """Returns (bytes, Apple checksum, SHA-256)."""
    try:
        with open(path, "rb") as handle:
            data = handle.read()
    except OSError as error:
        raise SystemExit("REFUSED: %s: %s" % (path, error))
    if len(data) < IPOD_HEADER_BYTES:
        raise SystemExit("REFUSED: %s is %d bytes; an iPod bootloader image has "
                         "an 8-byte Apple header" % (path, len(data)))
    if data[4:8] != IPOD_MODEL:
        raise SystemExit("REFUSED: %s is not an iPod 6G bootloader image: "
                         "expected %r at offset 4, found %r"
                         % (path, IPOD_MODEL, data[4:8]))
    return data, int.from_bytes(data[0:4], "big"), hashlib.sha256(data).digest()


def parse_version(text, flag):
    parts = text.split(".")
    if len(parts) != VERSION_FIELDS:
        raise SystemExit("REFUSED: %s %r is not MAJOR.MINOR.PATCH" % (flag, text))
    try:
        numbers = [int(part, 10) for part in parts]
    except ValueError:
        raise SystemExit("REFUSED: %s %r is not MAJOR.MINOR.PATCH" % (flag, text))
    if any(number < 0 or number > 0xFFFF for number in numbers):
        raise SystemExit("REFUSED: %s %r has a field wider than 16 bits"
                         % (flag, text))
    return numbers


def _put_version(block, at, version):
    for index, number in enumerate(version):
        _put(block, at + 2 * index, number, 2)


def build_block(board_id, bootloader_version, firmware_version,
                bootloader_length, bootloader_checksum, bootloader_sha256,
                load_address, firmware_length, key_id, slot,
                firmware_sha256, signature):
    """The 512 bytes, exactly as UpdateManifest.encoded() writes them."""
    block = bytearray(den_fw_pack.SECTOR)
    block[0:8] = MAGIC
    _put(block, 8, UPDATE_FORMAT_VERSION, 2)
    _put(block, 10, 0, 2)                       # reserved
    _put_version(block, BOOTLOADER_VERSION_AT, bootloader_version)
    _put_version(block, FIRMWARE_VERSION_AT, firmware_version)
    _put(block, BOARD_ID_AT, board_id, 4)
    _put(block, BOOTLOADER_LENGTH_AT, bootloader_length, 4)
    _put(block, BOOTLOADER_CHECKSUM_AT, bootloader_checksum, 4)
    block[BOOTLOADER_SHA256_AT:BOOTLOADER_SHA256_AT + SHA256_BYTES] = bootloader_sha256
    _put(block, FIRMWARE_LOAD_ADDRESS_AT, load_address, 4)
    _put(block, FIRMWARE_LENGTH_AT, firmware_length, 4)
    _put(block, FIRMWARE_KEY_ID_AT, key_id, 2)
    _put(block, FIRMWARE_SLOT_AT, slot, 2)
    block[FIRMWARE_SHA256_AT:FIRMWARE_SHA256_AT + SHA256_BYTES] = firmware_sha256
    block[FIRMWARE_SIGNATURE_AT:FIRMWARE_SIGNATURE_AT + SIGNATURE_BYTES] = signature
    _put(block, CRC_AT, _crc(block), 4)
    return bytes(block)


def run(args):
    for name in ("part", "bootloader", "boot_version", "fw_version", "out"):
        if not getattr(args, name):
            raise SystemExit("REFUSED: --%s is required" % name.replace("_", "-"))

    data, base, header, manifests = read_part(args.part, args.part_origin)
    manifest = choose_manifest(manifests, args.slot)

    slot = _u(manifest, 10, 2)
    board_id = _u(manifest, 12, 4)
    load_address = _u(manifest, 16, 4)
    firmware_length = _u(manifest, 20, 4)
    image_sector = _u(manifest, 24, 8)
    key_id = _u(manifest, 32, 2)
    firmware_sha256 = manifest[36:68]
    signature = manifest[68:132]

    if args.board_id is not None and args.board_id != board_id:
        raise SystemExit("REFUSED: --board-id 0x%08x, but the part's manifest "
                         "says 0x%08x" % (args.board_id, board_id))
    if args.load_address is not None and args.load_address != load_address:
        raise SystemExit("REFUSED: --load-address 0x%08x, but the part's manifest "
                         "says 0x%08x" % (args.load_address, load_address))
    if args.key_id is not None and args.key_id != key_id:
        raise SystemExit("REFUSED: --key-id 0x%04x, but the part's manifest says "
                         "0x%04x" % (args.key_id, key_id))

    if firmware_length == 0 or firmware_length > den_fw_pack.IMAGE_MAX_BYTES:
        raise SystemExit(
            "REFUSED: the manifest's firmware length is %d; a slot holds 1..%d "
            "bytes" % (firmware_length, den_fw_pack.IMAGE_MAX_BYTES))
    if signature == b"\x00" * SIGNATURE_BYTES:
        raise SystemExit("REFUSED: the firmware signature is all zero; the update "
                         "check refuses an unsigned release")

    if args.firmware:
        try:
            with open(args.firmware, "rb") as handle:
                flat = handle.read()
        except OSError as error:
            raise SystemExit("REFUSED: %s: %s" % (args.firmware, error))
        if len(flat) != firmware_length:
            raise SystemExit("REFUSED: --firmware is %d bytes, the manifest says %d"
                             % (len(flat), firmware_length))
        digest = hashlib.sha256(flat).digest()
        if digest != firmware_sha256:
            raise SystemExit("REFUSED: --firmware's sha256 %s is not the manifest's %s"
                             % (digest.hex(), firmware_sha256.hex()))

    # The payload in the part, when it is there, must be the image the manifest
    # describes. The manifest's `image_sector` is absolute from the partition,
    # while file offset 0 is the partition or the record area, so the record
    # area's start is subtracted first (den_fw_pack.part_image writes it the
    # same way). A trimmed part simply does not carry the image, and that is
    # not a lie.
    image_at = (image_sector - den_fw_pack.RECORDS_SECTOR) * den_fw_pack.SECTOR + base
    if image_at >= 0 and image_at + firmware_length <= len(data):
        embedded = data[image_at:image_at + firmware_length]
        if embedded != b"\x00" * firmware_length:
            digest = hashlib.sha256(embedded).digest()
            if digest != firmware_sha256:
                raise SystemExit(
                    "REFUSED: the part's image has sha256 %s, the manifest says %s"
                    % (digest.hex(), firmware_sha256.hex()))

    bootloader_data, bootloader_checksum, bootloader_sha256 = \
        read_bootloader(args.bootloader)
    bootloader_length = len(bootloader_data)

    if args.apple_checksum is not None and args.apple_checksum != bootloader_checksum:
        raise SystemExit(
            "REFUSED: --apple-checksum 0x%08x is not the bootloader header's "
            "0x%08x" % (args.apple_checksum, bootloader_checksum))

    if header is not None:
        header_bytes = _u(header, HEADER_APPLE_BYTES_AT, 4)
        header_checksum = _u(header, HEADER_APPLE_CHECKSUM_AT, 4)
        if header_bytes not in (0, bootloader_length):
            raise SystemExit(
                "REFUSED: the part's header says Apple's slot holds %d bytes, "
                "but %s is %d" % (header_bytes, args.bootloader, bootloader_length))
        if header_checksum not in (0, bootloader_checksum):
            raise SystemExit(
                "REFUSED: the part's header says Apple's checksum is 0x%08x, but "
                "%s's header says 0x%08x"
                % (header_checksum, args.bootloader, bootloader_checksum))

    block = build_block(
        board_id,
        parse_version(args.boot_version, "--boot-version"),
        parse_version(args.fw_version, "--fw-version"),
        bootloader_length, bootloader_checksum, bootloader_sha256,
        load_address, firmware_length, key_id, slot,
        firmware_sha256, signature)

    try:
        with open(args.out, "wb") as handle:
            handle.write(block)
    except OSError as error:
        raise SystemExit("REFUSED: %s: %s" % (args.out, error))

    if not args.quiet:
        print("%-24s %s (%d bytes)" % ("update manifest", args.out, len(block)))
        print("%-24s 0x%08x" % ("crc32c", _u(block, CRC_AT, 4)))
        print("%-24s slot %d, 0x%08x" % ("firmware", slot, load_address))
        print("%-24s %s" % ("firmware sha256", firmware_sha256.hex()))
        print("%-24s %d bytes, 0x%08x" % ("bootloader", bootloader_length,
                                          bootloader_checksum))
        print("%-24s %s" % ("bootloader sha256", bootloader_sha256.hex()))
    return 0


def build_parser():
    parser = argparse.ArgumentParser(
        description="Write the companion's 512-byte DENPUPDT update manifest.")
    parser.add_argument("--part", help="the boot-partition image")
    parser.add_argument("--part-origin", choices=("auto", "records", "partition"),
                        default="auto",
                        help="where file offset 0 is (default: detect)")
    parser.add_argument("--bootloader", help="the .ipod DFU image")
    parser.add_argument("--firmware",
                        help="the flat firmware image, re-hashed and checked")
    parser.add_argument("--boot-version", help="the bootloader version, X.Y.Z")
    parser.add_argument("--fw-version", help="the firmware version, X.Y.Z")
    parser.add_argument("--slot", type=int, choices=(0, 1),
                        help="the slot this release is for, checked against the part")
    parser.add_argument("--board-id", type=lambda text: int(text, 0),
                        help="checked against the part's manifest")
    parser.add_argument("--load-address", type=lambda text: int(text, 0),
                        help="checked against the part's manifest")
    parser.add_argument("--key-id", type=lambda text: int(text, 0),
                        help="checked against the part's manifest")
    parser.add_argument("--apple-checksum", type=lambda text: int(text, 0),
                        help="checked against the .ipod header")
    parser.add_argument("--out", help="write the 512-byte block here")
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--selftest", action="store_true",
                        help="pack a dummy firmware and check the block back")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.selftest:
        return selftest()
    return run(args)


# --- the selftest -----------------------------------------------------------
# Offsets, sectors and magic values are literals here rather than module
# constants: a check that asks the module for its own numbers proves only that
# the module agrees with itself.
_SECTOR = 512
_RECORDS_AT = 0x4000 * _SECTOR
_MANIFEST0_AT = _RECORDS_AT + _SECTOR
_IMAGE0_AT = _RECORDS_AT + 256 * _SECTOR


def _fake_elf(entry=0x08000000):
    data = bytearray(den_fw_pack.ELF_HEADER_BYTES)
    data[0:4] = b"\x7fELF"
    data[4] = den_fw_pack.ELF32
    data[5] = den_fw_pack.ELFDATA2LSB
    struct.pack_into("<H", data, 18, den_fw_pack.EM_ARM)
    struct.pack_into("<I", data, den_fw_pack.ELF_ENTRY_OFFSET, entry)
    return bytes(data)


def _make_part(directory, seed, origin="partition"):
    elf = os.path.join(directory, "probe.elf")
    with open(elf, "wb") as handle:
        handle.write(_fake_elf())

    objcopy = os.path.join(directory, "objcopy")
    with open(objcopy, "w") as handle:
        handle.write('#!/bin/sh\ncp "$3" "$4"\n')
    os.chmod(objcopy, 0o755)

    part = os.path.join(directory, "probe-%s.part" % origin)
    code = den_fw_pack.main(["--elf", elf, "--objcopy", objcopy,
                             "--out-part", part, "--privkey-hex", seed.hex(),
                             "--part-origin", origin, "--quiet"])
    assert code == 0, "den_fw_pack returned %d" % code
    return part


def _make_bootloader(directory):
    payload = bytes(range(256)) * 4 + b"denpod bootloader"
    path = os.path.join(directory, "bootloader-ipod6g.ipod")
    with open(path, "wb") as handle:
        handle.write(struct.pack(">I", 0xA1B2C3D4) + b"ip6g" + payload)
    return path


def _refusal(call, needle):
    try:
        call()
    except SystemExit as stop:
        message = str(stop)
        assert needle in message, "refusal did not name %r: %s" % (needle, message)
        return
    raise AssertionError("expected a refusal containing %r, got none" % needle)


def selftest():
    cases = []
    with tempfile.TemporaryDirectory(prefix="den-update-manifest-selftest.") \
            as directory:
        seed = hashlib.sha256(b"den_update_manifest selftest signing key").digest()
        part = _make_part(directory, seed)
        records_part = _make_part(directory, seed, origin="records")
        ipod = _make_bootloader(directory)

        with open(part, "rb") as handle:
            part_data = handle.read()
        with open(records_part, "rb") as handle:
            records_data = handle.read()
        manifest = part_data[_MANIFEST0_AT:_MANIFEST0_AT + _SECTOR]
        with open(ipod, "rb") as handle:
            ipod_data = handle.read()

        out = os.path.join(directory, "update.bin")

        def generate(path=part, destination=out, extra=()):
            return main(["--part", path, "--bootloader", ipod,
                         "--boot-version", "1.2.3", "--fw-version", "4.5.6",
                         "--out", destination, "--quiet"] + list(extra))

        def case(name, call):
            try:
                call()
            except AssertionError as error:
                cases.append((name, str(error)))
            except SystemExit as stop:                 # noqa: BLE001 — reported
                cases.append((name, "unexpected refusal: %s" % stop))
            else:
                cases.append((name, None))

        generate()
        with open(out, "rb") as handle:
            block = handle.read()

        def layout():
            assert len(block) == 512, "the block is %d bytes, not 512" % len(block)
            assert block[0:8] == b"DENPUPDT", "magic"
            assert _u(block, 8, 2) == 1, "format version"
            assert _u(block, 10, 2) == 0, "reserved"
            assert [_u(block, 12 + 2 * i, 2) for i in range(3)] == [1, 2, 3], \
                "bootloader version"
            assert [_u(block, 18 + 2 * i, 2) for i in range(3)] == [4, 5, 6], \
                "firmware version"
            assert _u(block, 24, 4) == _u(manifest, 12, 4), "board id"
            assert _u(block, 28, 4) == len(ipod_data), "bootloader length"
            assert _u(block, 32, 4) == 0xA1B2C3D4, "bootloader Apple checksum"
            assert block[36:68] == hashlib.sha256(ipod_data).digest(), \
                "bootloader sha256"
            assert _u(block, 68, 4) == _u(manifest, 16, 4), "load address"
            assert _u(block, 72, 4) == _u(manifest, 20, 4), "firmware length"
            assert _u(block, 76, 2) == _u(manifest, 32, 2), "key id"
            assert _u(block, 78, 2) == _u(manifest, 10, 2), "slot"
            assert block[80:112] == manifest[36:68], "firmware sha256"
            assert block[112:176] == manifest[68:132], "firmware signature"
            assert block[176:508] == b"\x00" * 332, "the reserved tail is not zero"
        case("every field is at the offset UpdateManifest.swift reads", layout)

        def checksum():
            assert crc32c(b"123456789") == 0xE3069283, "the CRC-32C check value"
            zeroed = block[:508] + b"\x00" * 4
            assert _u(block, 508, 4) == crc32c(zeroed), "the stored CRC"
            tampered = bytearray(block)
            tampered[40] ^= 0xFF
            assert _u(tampered, 508, 4) != crc32c(bytes(tampered[:508]) + b"\x00" * 4), \
                "a changed field must break the CRC"
        case("the CRC covers the block with its own field zeroed", checksum)

        def origins():
            other = os.path.join(directory, "records-update.bin")
            generate(path=records_part, destination=other)
            with open(other, "rb") as handle:
                assert handle.read() == block, \
                    "the two part origins produced different blocks"
        case("records and partition origins produce the same block", origins)

        def embedded():
            # Both origins: the payload's file offset depends on where the
            # record area starts, which is the arithmetic this check shares
            # with den_fw_pack.part_image.
            for source, at in ((part_data, _IMAGE0_AT),
                               (records_data, 256 * _SECTOR)):
                data = bytearray(source)
                data[at] ^= 0xFF
                path = os.path.join(directory, "tampered-%d.part" % at)
                with open(path, "wb") as handle:
                    handle.write(bytes(data))
                _refusal(lambda: generate(path=path,
                                          destination=os.path.join(directory, "t.bin")),
                         "the part's image has sha256")
        case("an image in the part that is not the manifest's is refused", embedded)

        def malformed():
            garbage = os.path.join(directory, "garbage.bin")
            with open(garbage, "wb") as handle:
                handle.write(b"\x00" * 4096)
            _refusal(lambda: generate(path=garbage,
                                      destination=os.path.join(directory, "no.bin")),
                     "DENPBOOT")
        case("a file that is not a boot partition is refused", malformed)

        def firmware_mismatch():
            wrong = os.path.join(directory, "wrong.bin")
            with open(wrong, "wb") as handle:
                handle.write(b"\x01" * _u(manifest, 20, 4))
            _refusal(lambda: generate(destination=os.path.join(directory, "wrong-update.bin"),
                                      extra=["--firmware", wrong]),
                     "is not the manifest's")
        case("a firmware that disagrees with the manifest is refused", firmware_mismatch)

        def slot_mismatch():
            _refusal(lambda: generate(destination=os.path.join(directory, "slot.bin"),
                                      extra=["--slot", "1"]),
                     "--slot 1")
        case("a slot that disagrees with the part is refused", slot_mismatch)

        def bad_version():
            _refusal(lambda: main(["--part", part, "--bootloader", ipod,
                                   "--boot-version", "1.2", "--fw-version", "1.0.0",
                                   "--out", os.path.join(directory, "v.bin"),
                                   "--quiet"]),
                     "MAJOR.MINOR.PATCH")
        case("a version that is not three numbers is refused", bad_version)

        def bad_bootloader():
            not_ipod = os.path.join(directory, "not-an-ipod.bin")
            with open(not_ipod, "wb") as handle:
                handle.write(b"\x00" * 64)
            _refusal(lambda: main(["--part", part, "--bootloader", not_ipod,
                                   "--boot-version", "1.0.0", "--fw-version", "1.0.0",
                                   "--out", os.path.join(directory, "b.bin"),
                                   "--quiet"]),
                     "not an iPod 6G bootloader image")
        case("a bootloader without the Apple header is refused", bad_bootloader)

        def apple_checksum():
            _refusal(lambda: generate(destination=os.path.join(directory, "a.bin"),
                                      extra=["--apple-checksum", "0x12345678"]),
                     "--apple-checksum")
        case("an Apple checksum that disagrees with the .ipod is refused",
             apple_checksum)

        def unsigned():
            data = bytearray(part_data)
            data[_MANIFEST0_AT + 68:_MANIFEST0_AT + 132] = b"\x00" * 64
            _put(data, _MANIFEST0_AT + 508,
                 crc32c(bytes(data[_MANIFEST0_AT:_MANIFEST0_AT + 508]) + b"\x00" * 4), 4)
            path = os.path.join(directory, "unsigned.part")
            with open(path, "wb") as handle:
                handle.write(bytes(data))
            _refusal(lambda: generate(path=path,
                                      destination=os.path.join(directory, "u.bin")),
                     "signature is all zero")
        case("an unsigned firmware signature is refused", unsigned)

    failures = [name for name, detail in cases if detail]
    for name, detail in cases:
        print("%-6s %s" % ("ok" if detail is None else "FAIL", name))
        if detail:
            print("       %s" % detail)
    print("%d cases, %d failed" % (len(cases), len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
