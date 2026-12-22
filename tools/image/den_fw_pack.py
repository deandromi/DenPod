#!/usr/bin/env python3
"""den_fw_pack.py — the firmware, measured and packed into §9.6's records.

One input, three artefacts:

    --out-bin    the linked firmware as raw bytes. This is what an image slot
                 holds: objcopy's binary output of the ELF, with nothing wrapped
                 around it. The bootloader hashes exactly these bytes (§10.3).
    --out-part   a boot-partition image carrying §9.6's fixed records: the
                 `DENPBOOT` header, a `DENPMANI` manifest for slot 0 signed with
                 ed25519, a `DENPSTAT` boot state marking slot 0 `trying` (or
                 `good`), and the payload at `DEN_SEC_IMAGE0`.
    --out-update a dual-slot signed update package (`.denpod`): a `DENPUPD1`
                 envelope header sector, a signed `DENPMANI` manifest for
                 slot 0 and one for slot 1, then the exact raw payload with no
                 tail padding. The firmware and the Swift companion read the
                 same bytes at the same fixed offsets.

Every offset and every constant below is `bootloader/den_records.h`'s wire table
and `shared/services/state/den_boot_key.h`'s key id, mirrored rather than re-derived: the
header is the format, and the companion writes the same bytes from it (§9.1,
§7.3). Two consequences:

  * the records are one 512-byte sector each, little-endian field by field, and
    no byte is ever read by casting a struct at a buffer (§13.6 has the same
    rule for the C side);
  * the checksum rules are `den_records.h`'s: the manifest's signature covers
    the block with the signature and CRC fields zero, and the CRC covers the
    block with only its own field zero, so neither check is circular.

The partition image starts at sector 0 of the boot partition and is sparse in
its front: the record area begins at `DEN_RECORDS_SECTOR` (0x4000, PROVISIONAL
until §1.5 is known), so sector N in the file is sector N on the partition and
the manifest's `image_sector` — which §9.6 defines as absolute from the start of
the partition — needs no arithmetic at flash time. `--part-origin records`
writes only the record area instead, for a writer that seeks to 0x4000 itself;
the manifest fields are identical either way.

The boot state is one copy, not two. `den_state_read` refuses two readable
copies of the same generation as an ambiguity, and the write path never makes
them: on a partition with nothing readable, `den_state_write` writes copy 0 and
leaves copy 1 empty, so that is what a fresh installation looks like here. Copy
1 appears on the first boot that records a start.

Signing. §10.4 compiles exactly one public key into the bootloader, and a
manifest that names a different key id is refused before the arithmetic starts.
This tool therefore needs to be told which seed to sign with:

    --dev                the development seed from `den_boot_key.c`, which is
                         public on purpose and must never ship;
    --privkey-hex HEX    32 bytes, a seed the release key's owner has generated
                         offline; only a bootloader compiled with that public
                         half accepts the result;
    --privkey-file PATH  the same seed read from a file, so it never appears
                         in a process's argument list, where every user on the
                         machine can read it;
    DEN_FW_PACK_SEED_HEX the same seed in the environment, for a caller (CI)
                         that already holds it as a secret.

There is no default, because a default is a key somebody forgets they used.
Exactly one source may be named: two keys is a refusal, not a preference. The
public half is printed with the result, and a warning names the mismatch
when the seed is not the development one.

Refusals this tool makes rather than reports (§1.4, §10.3, §12.8):

  * the ELF must be 32-bit little-endian ARM, 52 bytes of header at minimum,
    and its entry point must equal the load address the manifest names — a
    firmware whose entry is somewhere else is not the thing this pack describes;
  * the payload may not be empty, may not exceed `DEN_IMAGE_MAX_BYTES` (8 MiB,
    the slot capacity `den_verify_slot` enforces), and may not run past the DRAM
    window of §1.4 (0x08000000-0x0C000000);
  * `--out-part` and `--out-update` need a key -- `--dev`, `--privkey-hex`,
    `--privkey-file` or `DEN_FW_PACK_SEED_HEX` -- and two sources at once is
    a refusal, not a preference.

Standard library only, per §13.13. `--selftest` builds a dummy firmware, packs
it, decodes every record back with literal offsets and literal sector numbers,
checks the price of tampering with each field, and exits non-zero on any
disagreement — a check that has never failed is a check nobody has seen work.
"""

import argparse
import hashlib
import os
import struct
import subprocess
import sys
import tempfile

# --- the boot partition, from den_records.h ---------------------------------
SECTOR = 512
RECORDS_SECTOR = 0x4000        # PROVISIONAL: §1.5 has not been measured yet
SEC_HEADER = 0
SEC_MANIFEST0 = 1
SEC_MANIFEST1 = 2
SEC_STATE0 = 3
SEC_STATE1 = 4
SEC_IMAGE0 = 256
SEC_IMAGE1 = 16640

IMAGE_MAX_BYTES = 0x00800000   # DEN_IMAGE_MAX_BYTES: 8 MiB per slot, PROVISIONAL
FORMAT_VERSION = 1
HEADER_MAGIC = b"DENPBOOT"
MANIFEST_MAGIC = b"DENPMANI"
STATE_MAGIC = b"DENPSTAT"

# The dual-slot update package (`--out-update`): a DENPUPD1 envelope header
# (sector 0), the slot-0 and slot-1 DENPMANI manifests (sectors 1 and 2), then
# the raw payload at byte 1536 with no tail padding. Little-endian at fixed
# offsets, byte-for-byte the format the firmware and the Swift companion read.
UPDATE_MAGIC = b"DENPUPD1"
UPDATE_FORMAT_VERSION = 1
UPDATE_HEADER_SECTORS = 3
UPDATE_HEADER_BYTES = UPDATE_HEADER_SECTORS * SECTOR   # 1536

# den_boot_key.h: a label, never a selector.
KEY_ID = 0x64B1

# §10.5. Stored as uint16_t; the record layer refuses anything else.
EMPTY, TRYING, GOOD, FAILED = 0, 1, 2, 3
STATE_GENERATION = 1           # a freshly written partition; the counter is the
                               # companion's from then on (§9.1, den_records.h)

# §1.4: DRAM is 0x08000000-0x0C000000. The firmware runs above the bootloader's
# SRAM window, and the load address is the first byte of DRAM until the firmware
# linker script says otherwise.
DRAM_BASE = 0x08000000
DRAM_END = 0x0C000000
DEFAULT_LOAD_ADDRESS = DRAM_BASE

# §1.2 names the SoC, not a board id, so a number here would be a fact without a
# source (§0.5). This is unmistakably a placeholder, and it is the same
# placeholder `tests/host/boot/bootimage.py` uses and the suites measure against;
# `den_boot_types.h` carries no board id to default from.
DEV_BOARD_ID = 0x00000001

# den_boot_key.c. The seed is written into the source tree on purpose (that file
# says why); these are the public half of it and the digest of that public half.
DEV_SEED_TEXT = b"denpod development signing key - not for release"
DEV_SEED = hashlib.sha256(DEV_SEED_TEXT).digest()
DEV_PUBLIC_KEY = bytes.fromhex(
    "30a7ff998f82a193901b5e48bf216a91a3f834106db703f6ffe1439edf902a6b")

# --- ELF --------------------------------------------------------------------
ELF_HEADER_BYTES = 52
ELF_ENTRY_OFFSET = 24
ELF32 = 1
ELFDATA2LSB = 1
EM_ARM = 40

# --- ed25519, pure Python ---------------------------------------------------
# The same arithmetic as tests/host/boot/ed25519_ref.py, which is checked against
# OpenSSL by that suite. Copied rather than imported because tools/ may not reach
# into tests/ and because a signing tool that needs a package is a signing tool
# that works on one machine.
_P = 2 ** 255 - 19
_L = 2 ** 252 + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_SQRT_M1 = pow(2, (_P - 1) // 4, _P)


def _recover_x(y, sign):
    if y >= _P:
        return None
    x2 = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P != 0:
        x = x * _SQRT_M1 % _P
    if (x * x - x2) % _P != 0:
        return None
    if (x & 1) != sign:
        x = _P - x
    return x


_BY = 4 * pow(5, _P - 2, _P) % _P
_BX = _recover_x(_BY, 0)
_B = (_BX % _P, _BY % _P, 1, _BX * _BY % _P)


def _add(p1, p2):
    x1, y1, z1, t1 = p1
    x2, y2, z2, t2 = p2
    a = (y1 - x1) * (y2 - x2) % _P
    b = (y1 + x1) * (y2 + x2) % _P
    c = t1 * 2 * _D * t2 % _P
    d = z1 * 2 * z2 % _P
    e = (b - a) % _P
    f = (d - c) % _P
    g = (d + c) % _P
    h = (b + a) % _P
    return (e * f % _P, g * h % _P, f * g % _P, e * h % _P)


def _mul(point, scalar):
    acc = (0, 1, 1, 0)
    # Most significant bit first: double, then add.
    for bit in bin(scalar)[2:]:
        acc = _add(acc, acc)
        if bit == "1":
            acc = _add(acc, point)
    return acc


def _encode(point):
    x, y, z, _ = point
    zinv = pow(z, _P - 2, _P)
    x = x * zinv % _P
    y = y * zinv % _P
    return int.to_bytes(y | ((x & 1) << 255), 32, "little")


def _decode(enc):
    if len(enc) != 32:
        return None
    value = int.from_bytes(enc, "little")
    sign_bit = value >> 255
    y = value & ((1 << 255) - 1)
    x = _recover_x(y, sign_bit)
    if x is None:
        return None
    return (x, y, 1, x * y % _P)


def _expand(seed):
    if len(seed) != 32:
        raise ValueError("an ed25519 seed is 32 bytes")
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed):
    a, _ = _expand(seed)
    return _encode(_mul(_B, a))


def sign(seed, message):
    a, prefix = _expand(seed)
    big_a = public_key(seed)
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % _L
    big_r = _encode(_mul(_B, r))
    k = int.from_bytes(hashlib.sha512(big_r + big_a + message).digest(), "little") % _L
    s = (r + k * a) % _L
    return big_r + int.to_bytes(s, 32, "little")


def verify(public, signature, message):
    """The C code is the real verifier; this is what lets the selftest prove the
    signature it wrote is one a verifier would accept."""
    if len(signature) != 64 or len(public) != 32:
        return False
    s = int.from_bytes(signature[32:], "little")
    if s >= _L:
        return False
    a = _decode(public)
    r = _decode(signature[:32])
    if a is None or r is None:
        return False
    k = int.from_bytes(hashlib.sha512(signature[:32] + public + message).digest(),
                       "little")
    return _encode(_mul(_B, s)) == _encode(_add(r, _mul(a, k)))


# --- records ----------------------------------------------------------------
def crc32c(data):
    """CRC-32C (Castagnoli), the polynomial den_records.c uses. Its check value
    for b"123456789" is 0xE3069283, which the selftest asserts."""
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def _put(block, at, value, width):
    number = int(value)
    if not 0 <= number < (1 << (8 * width)):
        raise SystemExit(
            "REFUSED: value %r does not fit in %d byte(s)" % (value, width))
    block[at:at + width] = number.to_bytes(width, "little")


def header_block(board_id, apple_sector=0, apple_bytes=0, capacity=IMAGE_MAX_BYTES):
    """DENPBOOT. `apple_sector`/`apple_bytes` describe where Apple's slot holds
    *our bootloader* (§10.2); that image is the companion's DFU write, not this
    tool's, so zero is the honest answer here — "not described by this file" —
    and `--apple-sector`/`--apple-bytes` let a caller that did write it say so."""
    block = bytearray(SECTOR)
    block[0:8] = HEADER_MAGIC
    _put(block, 8, FORMAT_VERSION, 2)
    _put(block, 12, board_id, 4)
    _put(block, 16, 0, 4)               # flags
    _put(block, 20, 0, 4)               # apple checksum: an Apple-slot property
    _put(block, 24, apple_sector, 8)
    _put(block, 32, apple_bytes, 4)
    _put(block, 36, capacity, 4)
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def manifest_signing_bytes(block):
    """The block with the signature (68..132) and CRC (508..512) zeroed."""
    copy = bytearray(block)
    copy[68:132] = b"\x00" * 64
    copy[508:512] = b"\x00" * 4
    return bytes(copy)


def manifest_block(slot, image_sector, image_length, image_sha256, board_id,
                   load_address, seed, key_id=KEY_ID):
    block = bytearray(SECTOR)
    block[0:8] = MANIFEST_MAGIC
    _put(block, 8, FORMAT_VERSION, 2)
    _put(block, 10, slot, 2)
    _put(block, 12, board_id, 4)
    _put(block, 16, load_address, 4)
    _put(block, 20, image_length, 4)
    _put(block, 24, image_sector, 8)
    _put(block, 32, key_id, 2)
    block[36:68] = image_sha256
    block[68:132] = sign(seed, manifest_signing_bytes(block))
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def state_block(active, states, attempts, generation=STATE_GENERATION, reason=0):
    block = bytearray(SECTOR)
    block[0:8] = STATE_MAGIC
    _put(block, 8, FORMAT_VERSION, 2)
    _put(block, 12, generation, 4)
    _put(block, 16, active, 4)
    _put(block, 20, states[0], 2)
    _put(block, 22, states[1], 2)
    _put(block, 24, attempts[0], 2)
    _put(block, 26, attempts[1], 2)
    _put(block, 28, reason, 4)
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def image_sector_for(slot, records_sector=RECORDS_SECTOR):
    """Absolute, from the start of the boot partition (§9.6)."""
    return records_sector + (SEC_IMAGE0 if slot == 0 else SEC_IMAGE1)


def records_for(payload, board_id, load_address, seed, slot_state=TRYING,
                apple_sector=0, apple_bytes=0, records_sector=RECORDS_SECTOR,
                key_id=KEY_ID):
    """Every record of a one-slot installation, and the digest they describe."""
    digest = hashlib.sha256(payload).digest()
    return {
        "header": header_block(board_id, apple_sector=apple_sector,
                               apple_bytes=apple_bytes),
        "manifest": manifest_block(0, image_sector_for(0, records_sector),
                                   len(payload), digest, board_id, load_address,
                                   seed, key_id=key_id),
        # One copy, and one only. den_state_read refuses two readable copies of the
        # same generation as an ambiguity, and the write path never produces them:
        # on a partition with nothing readable, den_state_write writes copy 0 and
        # leaves copy 1 empty. Copy 1 appears on the first boot that records a
        # start. Writing both here would produce a state the bootloader refuses.
        "state": state_block(0, [slot_state, EMPTY], [0, 0]),
        "sha256": digest,
    }


def part_image(records, payload, origin="partition", records_sector=RECORDS_SECTOR):
    """The boot-partition image. `origin` is where file offset 0 is: the start of
    the partition, or the start of the record area."""
    base = records_sector * SECTOR if origin == "partition" else 0
    image_at = base + SEC_IMAGE0 * SECTOR
    padded = len(payload) + ((-len(payload)) % SECTOR)
    image = bytearray(image_at + padded)

    for relative, key in ((SEC_HEADER, "header"), (SEC_MANIFEST0, "manifest"),
                          (SEC_STATE0, "state")):
        at = base + relative * SECTOR
        image[at:at + SECTOR] = records[key]

    image[image_at:image_at + len(payload)] = payload
    return bytes(image)


def update_header_block(board_id, load_address=DEFAULT_LOAD_ADDRESS,
                        image_length=None, payload_sha256=None, key_id=KEY_ID,
                        *, payload=None, flags=0):
    """The DENPUPD1 envelope header, one 512-byte sector.

    Field by field, little-endian at fixed offsets: magic 0..8, format
    version 8..10, flags 10..12, board id 12..16, load address 16..20, image
    length 20..24, key id 24..26, reserved 26..28, the payload's SHA-256 at
    28..60, zero padding 60..508 and the CRC-32C at 508..512 over the whole
    sector with the CRC field itself zeroed. `payload=` is accepted as an
    alternative to naming the length and digest separately, and a bytes
    payload may also be passed as the first argument with the board id and
    load address following it, mirroring `update_package_for`'s order.
    """
    if isinstance(board_id, (bytes, bytearray, memoryview)):
        # update_header_block(payload, board_id, load_address, ...)
        payload = bytes(board_id)
        board_id = load_address
        load_address = DEFAULT_LOAD_ADDRESS if image_length is None else image_length
        if isinstance(payload_sha256, int):
            key_id = payload_sha256
        image_length = None
        payload_sha256 = None
    if payload is not None:
        if image_length is None:
            image_length = len(payload)
        if payload_sha256 is None:
            payload_sha256 = hashlib.sha256(payload).digest()
    if image_length is None:
        raise SystemExit("REFUSED: update_header_block needs an image length "
                         "or a payload")
    if payload_sha256 is None:
        raise SystemExit("REFUSED: update_header_block needs the payload's "
                         "sha256 or a payload")
    if len(payload_sha256) != 32:
        raise SystemExit("REFUSED: a payload sha256 is 32 bytes, got %d"
                         % len(payload_sha256))
    block = bytearray(SECTOR)
    block[0:8] = UPDATE_MAGIC
    _put(block, 8, UPDATE_FORMAT_VERSION, 2)
    _put(block, 10, flags, 2)
    _put(block, 12, board_id, 4)
    _put(block, 16, load_address, 4)
    _put(block, 20, image_length, 4)
    _put(block, 24, key_id, 2)
    _put(block, 26, 0, 2)               # reserved
    block[28:60] = payload_sha256
    # 60..508 stay zero: the padding is part of the format, not slack.
    _put(block, 508, crc32c(block), 4)
    return bytes(block)


def update_package_for(payload, board_id, load_address, seed, key_id=KEY_ID):
    """The whole dual-slot update package for one payload.

    Sector 0 is the DENPUPD1 envelope, sectors 1 and 2 are the signed
    DENPMANI manifests for slot 0 (image sector 0x4100) and slot 1 (image
    sector 0x8100), and the payload follows at byte 1536 exactly as given --
    this is the bytes the bootloader hashes, so no padding is added or
    needed. Both manifests describe the same payload; the slot words differ.
    """
    digest = hashlib.sha256(payload).digest()
    header = update_header_block(board_id, load_address, len(payload), digest,
                                 key_id=key_id)
    manifest0 = manifest_block(0, image_sector_for(0), len(payload), digest,
                               board_id, load_address, seed, key_id=key_id)
    manifest1 = manifest_block(1, image_sector_for(1), len(payload), digest,
                               board_id, load_address, seed, key_id=key_id)
    return header + manifest0 + manifest1 + payload


# --- reading and measuring --------------------------------------------------
def read_elf(path):
    """The ELF this tool will describe, or a refusal that says which field is
    wrong. A file shorter than its 52-byte header is refused, not read past its
    end for an entry (§13.6's rule applies to the reader too)."""
    try:
        with open(path, "rb") as handle:
            data = handle.read()
    except OSError as error:
        raise SystemExit("REFUSED: %s: %s" % (path, error))
    if len(data) < ELF_HEADER_BYTES:
        raise SystemExit("%s: is %d bytes, shorter than the %d-byte ELF header"
                         % (path, len(data), ELF_HEADER_BYTES))
    if data[:4] != b"\x7fELF":
        raise SystemExit("%s: not an ELF file" % path)
    if data[4] != ELF32 or data[5] != ELFDATA2LSB:
        raise SystemExit("%s: not a 32-bit little-endian ELF" % path)
    if struct.unpack("<H", data[18:20])[0] != EM_ARM:
        raise SystemExit("%s: not an ARM ELF" % path)
    return struct.unpack("<I", data[ELF_ENTRY_OFFSET:ELF_ENTRY_OFFSET + 4])[0]


def payload_from_elf(elf_path, objcopy):
    handle, raw_path = tempfile.mkstemp(suffix=".bin")
    os.close(handle)
    try:
        subprocess.run([objcopy, "-O", "binary", elf_path, raw_path], check=True)
        with open(raw_path, "rb") as raw:
            return raw.read()
    except (OSError, subprocess.CalledProcessError) as error:
        raise SystemExit("REFUSED: objcopy failed: %s" % error)
    finally:
        os.unlink(raw_path)


def validate(payload, load_address):
    """The three bounds den_verify_slot enforces, refused here instead of on the
    device with no way to say which one was wrong."""
    if len(payload) == 0:
        raise SystemExit("REFUSED: the payload is 0 bytes; a slot needs an image")
    if len(payload) > IMAGE_MAX_BYTES:
        raise SystemExit(
            "REFUSED: the payload is %d bytes and DEN_IMAGE_MAX_BYTES is %d; "
            "den_verify_slot refuses a longer image and it never reaches the CPU"
            % (len(payload), IMAGE_MAX_BYTES))
    if load_address % 4 != 0:
        raise SystemExit("REFUSED: load address 0x%08x is not 4-byte aligned"
                         % load_address)
    if load_address < DRAM_BASE or load_address >= DRAM_END:
        raise SystemExit(
            "REFUSED: load address 0x%08x is outside §1.4's DRAM window "
            "0x%08x-0x%08x" % (load_address, DRAM_BASE, DRAM_END))
    if len(payload) > DRAM_END - load_address:
        raise SystemExit(
            "REFUSED: %d bytes at 0x%08x run past the end of DRAM at 0x%08x"
            % (len(payload), load_address, DRAM_END))


SEED_ENV = "DEN_FW_PACK_SEED_HEX"


def _parse_seed_hex(text, source):
    """One 32-byte seed from hex text, refused by name when it is wrong."""
    try:
        seed = bytes.fromhex(text.strip())
    except ValueError:
        raise SystemExit("REFUSED: %s is not hexadecimal" % source)
    if len(seed) != 32:
        raise SystemExit("REFUSED: %s is %d bytes; an ed25519 seed is 32"
                         % (source, len(seed)))
    return seed


def seed_from(args):
    """The one key to sign with, from exactly one named source.

    The file and environment forms exist so the seed never has to appear in
    a process's argument list, where every user on the machine can read it;
    the hex form stays for a person typing at a terminal.
    """
    env_hex = os.environ.get(SEED_ENV)
    sources = []
    if args.dev:
        sources.append("--dev")
    if args.key_seed_hex:
        sources.append("--privkey-hex")
    if args.key_seed_file:
        sources.append("--privkey-file")
    if env_hex is not None:
        sources.append(SEED_ENV)
    if len(sources) > 1:
        raise SystemExit(
            "REFUSED: %s name two keys; §10.4 has one, and this tool will not "
            "guess which you meant" % " and ".join(sources))
    if args.dev:
        return DEV_SEED, "development key (den_boot_key.c, not for release)"
    if args.key_seed_hex:
        return (_parse_seed_hex(args.key_seed_hex, "--privkey-hex"),
                "caller-supplied seed")
    if args.key_seed_file:
        try:
            with open(args.key_seed_file, "r") as handle:
                text = handle.read()
        except OSError as error:
            raise SystemExit("REFUSED: cannot read %s: %s"
                             % (args.key_seed_file, error))
        return (_parse_seed_hex(text, "--privkey-file %s" % args.key_seed_file),
                "seed file %s" % args.key_seed_file)
    if env_hex is not None:
        return _parse_seed_hex(env_hex, SEED_ENV), "seed from %s" % SEED_ENV
    raise SystemExit(
        "REFUSED: --out-part/--out-update signs the manifest, so it needs a key: "
        "--dev (the public development seed), --privkey-hex, --privkey-file, "
        "or %s (32 bytes, from the release key's owner)" % SEED_ENV)


# --- the command ------------------------------------------------------------
def _validate_widths(args):
    """TOOL-02: the four sized fields, refused before any input is read or
    any output is written — an out-of-range --board-id must not leave a
    --out-bin behind describing a pack that was refused."""
    fields = (
        ("--board-id", args.board_id, 32,
         "--board-id must fit in 32 bits (0..0xffffffff)"),
        ("--apple-sector", args.apple_sector, 64,
         "--apple-sector must fit in 64 bits (0..0xffffffffffffffff)"),
        ("--apple-bytes", args.apple_bytes, 32,
         "--apple-bytes must fit in 32 bits (0..0xffffffff)"),
        ("--key-id", args.key_id, 16,
         "--key-id must fit in 16 bits (0..0xffff)"),
    )
    for name, value, bits, wording in fields:
        if value is None:
            continue
        if not 0 <= value <= (1 << bits) - 1:
            raise SystemExit("REFUSED: %s; got %s %r"
                             % (wording, name, value))


def run(args):
    parser = args
    if not parser.elf and not parser.bin_path:
        raise SystemExit("REFUSED: one of --elf or --bin is required")
    out_update = getattr(parser, "out_update", None)
    if not parser.out_bin and not parser.out_part and not out_update:
        raise SystemExit(
            "REFUSED: one of --out-bin, --out-part or --out-update is required")
    _validate_widths(parser)

    if parser.elf:
        entry = read_elf(parser.elf)
        if entry != parser.load_address:
            raise SystemExit(
                "REFUSED: the ELF enters at 0x%08x and the manifest says "
                "0x%08x; the bootloader jumps to the load address and nothing "
                "in the record can move it" % (entry, parser.load_address))
        payload = payload_from_elf(parser.elf, parser.objcopy)
    else:
        try:
            with open(parser.bin_path, "rb") as handle:
                payload = handle.read()
        except OSError as error:
            raise SystemExit("REFUSED: %s: %s" % (parser.bin_path, error))

    validate(payload, parser.load_address)

    summary = [("payload", "%d bytes" % len(payload)),
               ("payload sha256", hashlib.sha256(payload).hexdigest()),
               ("load address", "0x%08x" % parser.load_address),
               ("board id", "0x%08x" % parser.board_id)]

    seed = key_note = public = None
    if parser.out_part or out_update:
        if not (0 <= parser.key_id <= 0xFFFF):
            raise SystemExit("REFUSED: --key-id must fit in 16 bits (0..0xffff)")
        seed, key_note = seed_from(parser)
        public = public_key(seed)

    if parser.out_bin:
        with open(parser.out_bin, "wb") as handle:
            handle.write(payload)
        summary.append(("raw image", "%s (%d bytes)"
                        % (parser.out_bin, len(payload))))

    if parser.out_part:
        records = records_for(payload, parser.board_id, parser.load_address,
                              seed, slot_state=parser.slot_state,
                              apple_sector=parser.apple_sector,
                              apple_bytes=parser.apple_bytes,
                              key_id=parser.key_id)
        image = part_image(records, payload, origin=parser.part_origin)
        with open(parser.out_part, "wb") as handle:
            handle.write(image)
        summary += [
            ("signing key", "%s (%s)" % (public.hex(), key_note)),
            ("image sector", "%d (record-area sector %d)"
             % (image_sector_for(0), SEC_IMAGE0)),
            ("header crc32c", "0x%08x" % struct.unpack_from("<I", records["header"], 508)[0]),
            ("manifest crc32c", "0x%08x" % struct.unpack_from("<I", records["manifest"], 508)[0]),
            ("slot 0 state", {TRYING: "trying", GOOD: "good",
                              EMPTY: "empty", FAILED: "failed"}[parser.slot_state]),
            ("boot partition image", "%s (%d bytes)" % (parser.out_part, len(image))),
            ("part sha256", hashlib.sha256(image).hexdigest()),
        ]
        if public != DEV_PUBLIC_KEY:
            summary.append(("notice", "the bootloader must be compiled with this "
                                      "public key; DEN_BOOT_KEY_ID is only a label"))

    if out_update:
        package = update_package_for(payload, parser.board_id,
                                     parser.load_address, seed,
                                     key_id=parser.key_id)
        with open(out_update, "wb") as handle:
            handle.write(package)
        if not parser.out_part:
            summary.append(("signing key", "%s (%s)" % (public.hex(), key_note)))
        summary += [
            ("update package", "%s (%d bytes)" % (out_update, len(package))),
            ("update sha256", hashlib.sha256(package).hexdigest()),
        ]
        if not parser.out_part and public != DEV_PUBLIC_KEY:
            summary.append(("notice", "the bootloader must be compiled with this "
                                      "public key; DEN_BOOT_KEY_ID is only a label"))

    if not parser.quiet:
        for name, value in summary:
            print("%-24s %s" % (name, value))
    return 0


def build_parser():
    parser = argparse.ArgumentParser(
        description="Pack the DenPod firmware into §9.6's boot-partition records.")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--elf", help="the linked firmware ELF")
    source.add_argument("--bin", dest="bin_path",
                        help="the firmware as raw bytes, skipping objcopy")
    parser.add_argument("--objcopy", default="arm-elf-eabi-objcopy",
                        help="objcopy for --elf (pinned: arm-elf-eabi-objcopy)")
    parser.add_argument("--out-bin", help="write the raw firmware image")
    parser.add_argument("--out-part",
                        help="write the boot-partition image with §9.6's records")
    parser.add_argument("--out-update",
                        help="write the dual-slot signed update package "
                             "(DENPUPD1 envelope, slot 0 and slot 1 manifests, "
                             "then the raw payload)")
    parser.add_argument("--board-id", type=lambda text: int(text, 0),
                        default=DEV_BOARD_ID,
                        help="the board id in the header and manifest "
                             "(default 0x%08x, the suites' placeholder)" % DEV_BOARD_ID)
    parser.add_argument("--load-address", type=lambda text: int(text, 0),
                        default=DEFAULT_LOAD_ADDRESS,
                        help="where the image is loaded (default 0x%08x)"
                             % DEFAULT_LOAD_ADDRESS)
    parser.add_argument("--dev", action="store_true",
                        help="sign with the development seed in den_boot_key.c")
    parser.add_argument("--privkey-hex", "--key-seed", dest="key_seed_hex",
                        default=None,
                        help="sign with this 32-byte ed25519 seed, as hex")
    parser.add_argument("--privkey-file", dest="key_seed_file", default=None,
                        help="sign with the 32-byte ed25519 seed in this file "
                             "(hex; the seed stays out of the argument list), "
                             "or set %s in the environment" % SEED_ENV)
    parser.add_argument("--key-id", type=lambda text: int(text, 0), default=KEY_ID,
                        help="the manifest's key label (default 0x%04x)" % KEY_ID)
    parser.add_argument("--slot-state", choices=("trying", "good"), default="trying",
                        help="the state slot 0 is written with (default trying)")
    parser.add_argument("--apple-sector", type=lambda text: int(text, 0), default=0,
                        help="where Apple's slot begins, if this file describes it")
    parser.add_argument("--apple-bytes", type=lambda text: int(text, 0), default=0,
                        help="the bootloader image length in Apple's slot, if known")
    parser.add_argument("--part-origin", choices=("partition", "records"),
                        default="partition",
                        help="file offset 0 is the partition (default) or the "
                             "record area")
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--selftest", action="store_true",
                        help="pack a dummy firmware and check every record back")
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.selftest:
        return selftest()
    if args.slot_state == "good":
        args.slot_state = GOOD
    else:
        args.slot_state = TRYING
    return run(args)


# --- the selftest -----------------------------------------------------------
# Offsets, sectors and magic values are literals here rather than module
# constants: a check that asks the module for its own numbers proves only that
# the module agrees with itself.
_SECTOR = 512
_RECORDS_AT = 0x4000 * _SECTOR
_IMAGE0_SECTOR = 0x4000 + 256


def _crc_over(block, crc_at=508):
    copy = bytearray(block)
    copy[crc_at:crc_at + 4] = b"\x00" * 4
    return crc32c(copy)


def _u(block, at, width):
    return int.from_bytes(block[at:at + width], "little")


def _refusal(call, needle):
    try:
        call()
    except SystemExit as stop:
        message = str(stop)
        assert needle in message, "refusal did not name %r: %s" % (needle, message)
        return
    raise AssertionError("expected a refusal containing %r, got none" % needle)


def _fake_elf(entry=0x08000000):
    data = bytearray(ELF_HEADER_BYTES)
    data[0:4] = b"\x7fELF"
    data[4] = ELF32
    data[5] = ELFDATA2LSB
    struct.pack_into("<H", data, 18, EM_ARM)
    struct.pack_into("<I", data, 24, entry)
    return bytes(data)


def _dummy_payload(size=704, seed=0x11):
    out = bytearray()
    counter = 0
    while len(out) < size:
        out += hashlib.sha256(b"denpod firmware" + bytes([seed, counter])).digest()
        counter += 1
    return bytes(out[:size])


class _Workspace:
    def __init__(self):
        self.directory = tempfile.mkdtemp(prefix="den-fw-pack-selftest.")
        self.payload = _dummy_payload()
        self.elf = self.path("probe.elf")
        with open(self.elf, "wb") as handle:
            handle.write(_fake_elf())
        self.payload_path = self.path("payload.bin")
        with open(self.payload_path, "wb") as handle:
            handle.write(self.payload)
        self.objcopy = self.path("objcopy")
        with open(self.objcopy, "w") as handle:
            handle.write("#!/usr/bin/env python3\n"
                         "import sys\n"
                         "with open(%r, 'rb') as src, open(sys.argv[-1], 'wb') as dst:\n"
                         "    dst.write(src.read())\n" % self.payload_path)
        os.chmod(self.objcopy, 0o755)

    def path(self, name):
        return os.path.join(self.directory, name)

    def pack(self, *extra):
        part = self.path("part-%d.img" % len(extra) if extra else "part.img")
        code = main(["--elf", self.elf, "--objcopy", self.objcopy,
                     "--out-part", part, "--dev", "--quiet"] + list(extra))
        assert code == 0, "pack returned %d" % code
        with open(part, "rb") as handle:
            return bytes(handle.read())

    def close(self):
        import shutil
        shutil.rmtree(self.directory, ignore_errors=True)


def _check_crc_vector():
    assert crc32c(b"123456789") == 0xE3069283, "CRC-32C check value is wrong"


def _check_dev_key():
    assert public_key(DEV_SEED) == DEV_PUBLIC_KEY, \
        "the development seed no longer derives den_boot_key.c's public half"
    assert DEV_PUBLIC_KEY.hex() == \
        "30a7ff998f82a193901b5e48bf216a91a3f834106db703f6ffe1439edf902a6b"


def _check_elf_refusals(work):
    short = work.path("short.elf")
    with open(short, "wb") as handle:
        handle.write(b"\x7fELF" + b"\x00" * 4)
    _refusal(lambda: read_elf(short), "shorter than the 52-byte ELF header")

    be = bytearray(_fake_elf())
    be[5] = 2
    big_endian = work.path("be.elf")
    with open(big_endian, "wb") as handle:
        handle.write(bytes(be))
    _refusal(lambda: read_elf(big_endian), "32-bit little-endian")

    wrong_machine = bytearray(_fake_elf())
    struct.pack_into("<H", wrong_machine, 18, 3)      # EM_386
    machine = work.path("x86.elf")
    with open(machine, "wb") as handle:
        handle.write(bytes(wrong_machine))
    _refusal(lambda: read_elf(machine), "not an ARM ELF")

    elsewhere = work.path("elsewhere.elf")
    with open(elsewhere, "wb") as handle:
        handle.write(_fake_elf(0x08000004))
    _refusal(lambda: main(["--elf", elsewhere, "--objcopy", work.objcopy,
                           "--out-bin", work.path("no.bin"), "--quiet"]),
             "the ELF enters at 0x08000004 and the manifest says 0x08000000")


def _check_bounds():
    _refusal(lambda: validate(b"", DRAM_BASE), "payload is 0 bytes")
    _refusal(lambda: validate(b"\0" * (IMAGE_MAX_BYTES + 1), DRAM_BASE),
             "DEN_IMAGE_MAX_BYTES")
    _refusal(lambda: validate(b"\0" * 8, DRAM_BASE + 2), "4-byte aligned")
    _refusal(lambda: validate(b"\0" * 8, 0x02000000), "outside §1.4's DRAM window")
    _refusal(lambda: validate(b"\0" * 0x100, DRAM_END - 0x80),
             "run past the end of DRAM")
    # Exactly the slot capacity is fine; one byte more is the refusal above.
    validate(b"\0" * IMAGE_MAX_BYTES, DRAM_BASE)


def _check_key_rules(work):
    _refusal(lambda: main(["--bin", work.payload_path,
                           "--out-part", work.path("nokey.img"), "--quiet"]),
             "needs a key")
    _refusal(lambda: main(["--bin", work.payload_path,
                           "--out-part", work.path("both.img"), "--dev",
                           "--privkey-hex", DEV_SEED.hex(), "--quiet"]),
             "two keys")
    _refusal(lambda: main(["--bin", work.payload_path,
                           "--out-part", work.path("short-seed.img"),
                           "--privkey-hex", "00112233", "--quiet"]),
             "an ed25519 seed is 32")


def _check_records(work, part):
    header = part[_RECORDS_AT:_RECORDS_AT + _SECTOR]
    assert header[0:8] == b"DENPBOOT", "header magic"
    assert _u(header, 8, 2) == 1, "header version"
    assert _u(header, 12, 4) == 0x00000001, "header board"
    assert _u(header, 20, 4) == 0, "header apple checksum, not this tool's to guess"
    assert _u(header, 36, 4) == 0x00800000, "header capacity"
    assert _u(header, 508, 4) == _crc_over(header), "header crc"

    manifest = part[_RECORDS_AT + _SECTOR:_RECORDS_AT + 2 * _SECTOR]
    assert manifest[0:8] == b"DENPMANI", "manifest magic"
    assert _u(manifest, 8, 2) == 1, "manifest version"
    assert _u(manifest, 10, 2) == 0, "manifest slot"
    assert _u(manifest, 12, 4) == 0x00000001, "manifest board"
    assert _u(manifest, 16, 4) == 0x08000000, "manifest load address"
    assert _u(manifest, 20, 4) == len(work.payload), "manifest length"
    assert _u(manifest, 24, 8) == 0x4100, \
        "manifest image sector must be 0x4000 + 256, absolute"
    assert _u(manifest, 32, 2) == 0x64B1, "manifest key id"
    assert manifest[36:68] == hashlib.sha256(work.payload).digest(), "manifest digest"
    assert _u(manifest, 508, 4) == _crc_over(manifest), "manifest crc"
    assert verify(DEV_PUBLIC_KEY, manifest[68:132],
                  manifest_signing_bytes(manifest)), "manifest signature"

    # The slot's bytes are where the manifest says, and nothing else is.
    at = _IMAGE0_SECTOR * _SECTOR
    assert part[at:at + len(work.payload)] == work.payload, "payload position"
    padded = len(work.payload) + ((-len(work.payload)) % _SECTOR)
    assert part[at + len(work.payload):at + padded] == b"\x00" * (padded - len(work.payload))

    # Slot 1 is empty and must stay empty: a manifest there would describe an
    # image nobody wrote.
    other = part[_RECORDS_AT + 2 * _SECTOR:_RECORDS_AT + 3 * _SECTOR]
    assert other == b"\x00" * _SECTOR, "slot 1's manifest sector is not empty"

    first = part[_RECORDS_AT + 3 * _SECTOR:_RECORDS_AT + 4 * _SECTOR]
    second = part[_RECORDS_AT + 4 * _SECTOR:_RECORDS_AT + 5 * _SECTOR]
    assert second == b"\x00" * _SECTOR, \
        "copy 1 must stay empty: den_state_read refuses two copies of one generation"
    assert first[0:8] == b"DENPSTAT", "state magic"
    assert _u(first, 12, 4) == 1, "state generation"
    assert _u(first, 16, 4) == 0, "active slot"
    assert _u(first, 20, 2) == 1 and _u(first, 22, 2) == 0, "slot states [trying, empty]"
    assert _u(first, 24, 2) == 0 and _u(first, 26, 2) == 0, "attempts"
    assert _u(first, 28, 4) == 0, "last reason"
    assert _u(first, 508, 4) == _crc_over(first), "state crc"


def _check_tampering(work, part):
    flipped = bytearray(part)
    flipped[_IMAGE0_SECTOR * _SECTOR] ^= 0x01
    assert hashlib.sha256(flipped[_IMAGE0_SECTOR * _SECTOR:
                                  _IMAGE0_SECTOR * _SECTOR + len(work.payload)]).digest() \
        != hashlib.sha256(work.payload).digest(), "a flipped image byte must change the digest"

    manifest_at = _RECORDS_AT + _SECTOR
    board_byte = manifest_at + 12
    tampered = bytearray(part)
    tampered[board_byte] ^= 0x01
    block = tampered[manifest_at:manifest_at + _SECTOR]
    assert _u(block, 508, 4) != _crc_over(block), "a changed field must break the crc"
    assert not verify(DEV_PUBLIC_KEY, block[68:132], manifest_signing_bytes(block)), \
        "a changed field must break the signature"

    header_at = _RECORDS_AT
    tampered_header = bytearray(part)
    tampered_header[header_at + 12] ^= 0x01
    block = tampered_header[header_at:header_at + _SECTOR]
    assert _u(block, 508, 4) != _crc_over(block), "a changed header must break its crc"


def _check_update_package(work):
    def verify_package(package, public):
        assert len(package) == 1536 + len(work.payload), \
            "update package is %d bytes, not 1536 + payload (%d)" \
            % (len(package), len(work.payload))
        header = package[0:_SECTOR]
        assert header[0:8] == b"DENPUPD1", "update header magic"
        assert _u(header, 8, 2) == 1, "update format version"
        assert _u(header, 10, 2) == 0, "update flags"
        assert _u(header, 12, 4) == 0x00000001, "update board id"
        assert _u(header, 16, 4) == 0x08000000, "update load address"
        assert _u(header, 20, 4) == len(work.payload), "update image length"
        assert _u(header, 24, 2) == 0x64B1, "update key id"
        assert _u(header, 26, 2) == 0, "update reserved word"
        assert header[28:60] == hashlib.sha256(work.payload).digest(), \
            "update payload sha256"
        assert header[60:508] == b"\x00" * 448, "update header padding"
        assert _u(header, 508, 4) == _crc_over(header), "update header crc32c"
        for slot, sector, image_sector in ((0, 1, 0x4100), (1, 2, 0x8100)):
            manifest = package[sector * _SECTOR:(sector + 1) * _SECTOR]
            assert manifest[0:8] == b"DENPMANI", "slot %d manifest magic" % slot
            assert _u(manifest, 8, 2) == 1, "slot %d manifest version" % slot
            assert _u(manifest, 10, 2) == slot, "slot %d manifest slot word" % slot
            assert _u(manifest, 12, 4) == 0x00000001, "slot %d board id" % slot
            assert _u(manifest, 16, 4) == 0x08000000, "slot %d load address" % slot
            assert _u(manifest, 20, 4) == len(work.payload), \
                "slot %d image length" % slot
            assert _u(manifest, 24, 8) == image_sector, \
                "slot %d image sector must be 0x%04x" % (slot, image_sector)
            assert _u(manifest, 32, 2) == 0x64B1, "slot %d key id" % slot
            assert manifest[36:68] == hashlib.sha256(work.payload).digest(), \
                "slot %d digest" % slot
            assert _u(manifest, 508, 4) == _crc_over(manifest), \
                "slot %d manifest crc32c" % slot
            assert verify(public, manifest[68:132],
                          manifest_signing_bytes(manifest)), \
                "slot %d manifest signature" % slot
        assert package[1536:] == work.payload, \
            "the payload follows the 1536-byte header byte for byte"

    direct = update_package_for(work.payload, 0x00000001, DRAM_BASE, DEV_SEED)
    verify_package(direct, DEV_PUBLIC_KEY)

    out = work.path("update.denpod")
    assert main(["--bin", work.payload_path, "--out-update", out,
                 "--dev", "--quiet"]) == 0
    with open(out, "rb") as handle:
        cli = handle.read()
    assert cli == direct, "--out-update and update_package_for disagree"
    verify_package(cli, DEV_PUBLIC_KEY)

    # Tampering: the header CRC, both signatures and the payload digest each
    # refuse a flipped byte in the field they cover.
    tampered = bytearray(direct)
    tampered[12] ^= 0x01
    assert _u(tampered[0:_SECTOR], 508, 4) != _crc_over(tampered[0:_SECTOR]), \
        "a changed update header must break its crc32c"
    tampered = bytearray(direct)
    tampered[1536] ^= 0x01
    assert hashlib.sha256(bytes(tampered[1536:])).digest() != direct[28:60], \
        "a flipped payload byte must change the digest"
    for sector in (1, 2):
        tampered = bytearray(direct)
        tampered[sector * _SECTOR + 68] ^= 0x01       # signature's first byte
        block = tampered[sector * _SECTOR:(sector + 1) * _SECTOR]
        assert not verify(DEV_PUBLIC_KEY, block[68:132],
                          manifest_signing_bytes(block)), \
            "a flipped signature byte must not verify (sector %d)" % sector
        tampered = bytearray(direct)
        tampered[sector * _SECTOR + 12] ^= 0x01       # board id field
        block = tampered[sector * _SECTOR:(sector + 1) * _SECTOR]
        assert _u(block, 508, 4) != _crc_over(block), \
            "a changed manifest field must break its crc (sector %d)" % sector
        assert not verify(DEV_PUBLIC_KEY, block[68:132],
                          manifest_signing_bytes(block)), \
            "a changed manifest field must break its signature (sector %d)" % sector


def _check_update_rules(work):
    nokey = work.path("update-nokey.denpod")
    _refusal(lambda: main(["--bin", work.payload_path,
                           "--out-update", nokey, "--quiet"]),
             "needs a key")
    assert not os.path.exists(nokey), "a refusal wrote an update package"
    _refusal(lambda: main(["--bin", work.payload_path,
                           "--out-update", work.path("update-both.denpod"),
                           "--dev", "--privkey-hex", DEV_SEED.hex(), "--quiet"]),
             "two keys")
    bad_key = work.path("update-bad-key.denpod")
    _refusal(lambda: main(["--bin", work.payload_path,
                           "--out-update", bad_key, "--dev",
                           "--key-id", "0x10000", "--quiet"]),
             "--key-id must fit in 16 bits")
    assert not os.path.exists(bad_key), "an out-of-range key id wrote a package"


def selftest():
    work = _Workspace()
    cases = []

    def case(name, call):
        try:
            call()
        except AssertionError as error:
            cases.append((name, str(error)))
            return
        except SystemExit as stop:                     # noqa: BLE001 — reported
            cases.append((name, "unexpected refusal: %s" % stop))
            return
        cases.append((name, None))

    try:
        case("crc32c check value", _check_crc_vector)
        case("development seed derives den_boot_key.c's public half", _check_dev_key)
        case("ELF refusals name the field that is wrong",
             lambda: _check_elf_refusals(work))
        case("bounds are §1.4's window and the slot capacity", _check_bounds)
        case("a key is required, exactly one", lambda: _check_key_rules(work))
        case("an update package needs a key and a 16-bit key id",
             lambda: _check_update_rules(work))

        part = work.pack()
        case("records decode field by field", lambda: _check_records(work, part))
        case("tampering breaks the crc or the digest", lambda: _check_tampering(work, part))
        case("the update package decodes field by field, both slots signed",
             lambda: _check_update_package(work))

        def files():
            binary = work.path("out.bin")
            code = main(["--elf", work.elf, "--objcopy", work.objcopy,
                         "--out-bin", binary, "--quiet"])
            assert code == 0
            with open(binary, "rb") as handle:
                assert handle.read() == work.payload, "--out-bin is not the payload"
        case("--out-bin writes the payload unchanged", files)

        def origin():
            records = work.pack("--part-origin", "records")
            assert records[:8] == b"DENPBOOT", "record-origin image does not start at the header"
            assert len(records) == 256 * _SECTOR + \
                (len(work.payload) + (-len(work.payload)) % _SECTOR), \
                "record-origin image has the wrong length"
            assert _u(records[_SECTOR:], 24, 8) == 0x4100, \
                "image sector must stay absolute from the partition"
            assert records[256 * _SECTOR:256 * _SECTOR + len(work.payload)] == work.payload
        case("--part-origin records shifts the file, not the manifest", origin)

        def binary_input():
            from_bin = work.path("from-bin.img")
            assert main(["--bin", work.payload_path, "--out-part", from_bin,
                         "--dev", "--quiet"]) == 0
            with open(from_bin, "rb") as handle:
                assert handle.read() == work.pack(), "--bin and --elf disagree"
        case("--bin and --elf pack the same image", binary_input)

        def good_state():
            image = work.pack("--slot-state", "good")
            state = image[_RECORDS_AT + 3 * _SECTOR:_RECORDS_AT + 4 * _SECTOR]
            assert _u(state, 20, 2) == 2 and _u(state, 22, 2) == 0, \
                "--slot-state good did not write [good, empty]"
        case("--slot-state good writes GOOD", good_state)

        def custom_key():
            image = work.path("custom.img")
            seed = hashlib.sha256(b"a key that is not the development one").digest()
            assert main(["--bin", work.payload_path, "--out-part", image,
                         "--privkey-hex", seed.hex(), "--quiet"]) == 0
            with open(image, "rb") as handle:
                block = handle.read()[_RECORDS_AT + _SECTOR:_RECORDS_AT + 2 * _SECTOR]
            assert verify(public_key(seed), block[68:132],
                          manifest_signing_bytes(block)), "custom-key signature"
            assert not verify(DEV_PUBLIC_KEY, block[68:132],
                              manifest_signing_bytes(block)), \
                "a custom seed must not verify against the development key"
        case("a caller-supplied seed signs a manifest only its key accepts", custom_key)

        def custom_key_id():
            image = work.path("custom-key-id.img")
            seed = hashlib.sha256(b"release key with explicit key id").digest()
            assert main(["--bin", work.payload_path, "--out-part", image,
                         "--privkey-hex", seed.hex(),
                         "--key-id", "0x1234", "--quiet"]) == 0
            with open(image, "rb") as handle:
                block = handle.read()[_RECORDS_AT + _SECTOR:_RECORDS_AT + 2 * _SECTOR]
            assert block[32:34] == b"\x34\x12", \
                "manifest key_id did not record --key-id 0x1234"
            assert _u(block, 508, 4) == _crc_over(block), "custom key_id crc32c"
            assert verify(public_key(seed), block[68:132],
                          manifest_signing_bytes(block)), "custom key_id signature"
            _refusal(lambda: main(["--bin", work.payload_path,
                                   "--out-part", work.path("bad-key-id.img"),
                                   "--dev", "--key-id", "0x10000", "--quiet"]),
                     "--key-id must fit in 16 bits")
        case("--key-id sets the manifest key label and refuses >16-bit ids", custom_key_id)

        def deterministic():
            assert work.pack() == work.pack(), "two packs of one payload differ"
        case("packing the same payload twice is byte-identical", deterministic)

        def summary():
            import contextlib
            import io
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                assert main(["--bin", work.payload_path,
                             "--out-part", work.path("summary.img"), "--dev"]) == 0
            text = out.getvalue()
            assert "payload sha256" in text and hashlib.sha256(work.payload).hexdigest() in text
            assert "part sha256" in text and "8 MiB" not in text

            out = io.StringIO()
            update = work.path("summary.denpod")
            with contextlib.redirect_stdout(out):
                assert main(["--bin", work.payload_path,
                             "--out-update", update, "--dev"]) == 0
            text = out.getvalue()
            with open(update, "rb") as handle:
                package = handle.read()
            assert "update package" in text and update in text, text
            assert "update sha256" in text and \
                hashlib.sha256(package).hexdigest() in text, text
        case("the summary prints the digests and sizes", summary)
    finally:
        work.close()

    failures = [(name, detail) for name, detail in cases if detail]
    for name, detail in cases:
        print("%-6s %s" % ("ok" if detail is None else "FAIL", name))
        if detail:
            print("       %s" % detail)
    print("%d cases, %d failed" % (len(cases), len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
