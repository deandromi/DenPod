#!/usr/bin/env python3
"""den_install_lib.py -- the bytes and disk checks the install scripts share.

One implementation of the install-time disk arithmetic, so the shell front
ends (`den_partition_ipod.sh`, `den_install_firmware.sh`) stay thin wrappers
around tested decisions:

  * the `0xDF` state partition carved out of the free-space gap
    `diskutil partitionDisk ... MBR "Free Space" ...` leaves in front of the
    HFS+ volume, and the empty `DNB1` bank headers in it
    (`shared/services/state/den_state_log.h`, `tools/qemu/den_ipod_qemu.py`);
  * the empty `DNIX` index (`shared/formats/index/den_index.h`);
  * `.denpod/device.json`, matching the companion's `DeviceJSONFile`
    (`DeviceBootstrap.swift`);
  * the boot-partition `.part` origins of `tools/image/den_fw_pack.py`
    (`--part-origin partition|records`), and sector `0x4000` where the
    records live -- a byte offset the MBR at sector 0 never overlaps.

Standard library only. Every refusal is a `ValueError` naming the fact that
failed; the CLI prints it as `REFUSED: ...` and exits 1.

    python3 den_install_lib.py check-disk --disk /dev/diskN
    python3 den_install_lib.py patch-state --target /dev/rdiskN [--dry-run]
    python3 den_install_lib.py write-bootstrap --mount /Volumes/DenPod --name DenPod
    python3 den_install_lib.py inspect-part --part firmware-ipod6g-dev.part
    python3 den_install_lib.py write-part --target /dev/rdiskN \
        --part /path/to/DenPod/build/release/firmware-ipod6g-dev.part
"""

from __future__ import annotations

import argparse
import errno
import hashlib
import json
import os
import plistlib
import re
import stat
import struct
import subprocess
import sys
from pathlib import Path

SECTOR = 512
MBR_BLOCK_BYTES = 4096                  # Apple's 4 KiB MBR units (§9.2)
RECORDS_SECTOR = 0x4000                 # den_records.h DEN_RECORDS_SECTOR
RECORDS_OFFSET = RECORDS_SECTOR * SECTOR
DENPBOOT_MAGIC = b"DENPBOOT"

MBR_PART_OFF = 446
MBR_PART_BYTES = 16
MBR_ENTRIES = 4
MBR_SIG_OFF = 510
MBR_SIGNATURE = b"\x55\xaa"
MBR_TYPE_STATE = 0xDF                   # DEN_STORAGE_TYPE_STATE
MBR_TYPE_HFS = 0xAF                     # DEN_STORAGE_TYPE_HFS

# §9.2's layout in 512-byte sectors: a 128 MiB boot gap, then a 64 MiB state
# partition carved immediately before the HFS+ volume. Their sum is the
# 192 MiB of free space the partition script asks diskutil to leave.
DEFAULT_STATE_SECTORS = 64 * 1024 * 1024 // SECTOR        # 131072
DEFAULT_MIN_BOOT_SECTORS = 128 * 1024 * 1024 // SECTOR    # 262144
STATE_BANK_SECTORS = 32 * 1024 * 1024 // SECTOR            # 65536 per bank

STATE_BANK_MAGIC = b"DNB1"
STATE_BANK_VERSION = 1
STATE_HEADER_BYTES = 512

INDEX_MAGIC = 0x58494E44                # "DNIX" as little-endian bytes
INDEX_VERSION = 1
INDEX_HEADER_BYTES = 512
INDEX_PAGE_BYTES = 4096
INDEX_PAGE_SHIFT = 12
INDEX_RECORD_BYTES = 64
INDEX_ANCHOR_COUNT = 27

DEVICE_JSON_VERSION = "0.2.0"
DEVICE_JSON_BOARD_ID = 1

_DISK_RE = re.compile(r"^disk[0-9]+$")
_DISK_SERIAL_KEYS = (
    "DeviceSerial", "SerialNumber", "USBSerialNumber", "Serial",
)
_DISK_IDENTITY_KEYS = (
    "DeviceLocation", "BusProtocol", "MediaType", "RemovableMedia",
    "SolidState", "VirtualOrPhysical", "Internal",
)


# --- CRC-32C ----------------------------------------------------------------


def crc32c(data: bytes) -> int:
    """CRC-32C (Castagnoli), the polynomial den_crc32c.c uses.

    Mirrors `den_fw_pack.crc32c` / `den_ipod_qemu.crc32c` exactly; its check
    value for b"123456789" is 0xE3069283.
    """
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


# --- disk identity ----------------------------------------------------------


def normalize_disk_id(disk: str) -> str:
    """`disk4`, `/dev/disk4` and `/dev/rdisk4` all become `disk4`.

    Anything else -- a slice (`disk4s1`), a path elsewhere, an empty string --
    is refused: the installers take a whole disk, never a partition.
    """
    text = str(disk).strip()
    if text.startswith("/dev/"):
        text = text[len("/dev/"):]
    elif "/" in text:
        raise ValueError(
            "%r is not a whole-disk identifier (expected diskN, /dev/diskN "
            "or /dev/rdiskN)" % (disk,))
    if text.startswith("r"):
        text = text[1:]
    if not _DISK_RE.match(text):
        raise ValueError(
            "%r is not a whole-disk identifier (expected diskN, /dev/diskN "
            "or /dev/rdiskN)" % (disk,))
    return text


def validate_external_whole_disk(
    disk: str,
    *,
    allow_disk_image: bool = False,
    info_plist: bytes | None = None,
    require_stable_identity: bool = False,
) -> dict:
    """Refuse every disk a raw write must never be aimed at.

    `disk0` (the system disk) is refused unconditionally. Otherwise the
    `diskutil info -plist` facts for `/dev/<disk>` must say: whole disk,
    not internal, not a virtual disk. `allow_disk_image=True` admits a
    virtual disk image (the writable-file case used for testing without
    root); it never admits `disk0` and never admits a physical internal
    disk.

    `info_plist` supplies the plist bytes directly (tests); a dict is also
    accepted as already-parsed facts. Returns the parsed facts plus
    `disk_id`, `raw_device`, `block_device`, `size_bytes` and
    `block_size`.
    """
    disk_id = normalize_disk_id(disk)
    if disk_id == "disk0":
        raise ValueError("refusing disk0: the system disk is never a target")

    if info_plist is None:
        try:
            out = subprocess.check_output(
                ["diskutil", "info", "-plist", "/dev/%s" % disk_id],
                stderr=subprocess.STDOUT)
        except (OSError, subprocess.CalledProcessError) as error:
            raise ValueError(
                "diskutil info -plist /dev/%s failed: %s" % (disk_id, error))
        info = plistlib.loads(out)
    elif isinstance(info_plist, dict):
        info = dict(info_plist)
    else:
        try:
            info = plistlib.loads(bytes(info_plist))
        except Exception as error:  # plistlib raises several types
            raise ValueError(
                "cannot parse diskutil plist for %s: %s" % (disk_id, error))
    if not isinstance(info, dict):
        raise ValueError("diskutil info for %s is not a plist dictionary"
                         % disk_id)

    # diskutil spells the whole-disk fact "WholeDisk"; "Whole" is accepted
    # too, and either spelling present-and-false refuses.
    whole_facts = [info[key] for key in ("WholeDisk", "Whole") if key in info]
    if not whole_facts:
        raise ValueError(
            "%s: diskutil reports no WholeDisk fact; refusing a disk whose "
            "wholeness is unknown" % disk_id)
    if not all(bool(value) for value in whole_facts):
        raise ValueError(
            "%s is not a whole disk (WholeDisk is false): refusing to aim a "
            "raw write at a partition" % disk_id)

    is_virtual = (
        info.get("VirtualOrPhysical") == "Virtual" or bool(info.get("Virtual"))
    )
    if info.get("Internal") is True:
        if not (allow_disk_image and is_virtual):
            raise ValueError(
                "%s is an internal disk: refusing to partition or write it"
                % disk_id)
    if is_virtual and not allow_disk_image:
        raise ValueError(
            "%s is a virtual disk: pass --allow-disk-image only for a disk "
            "image you mean to write" % disk_id)

    def _first_int(keys):
        for key in keys:
            if key in info and info[key] is not None:
                try:
                    return int(info[key])
                except (TypeError, ValueError):
                    return None
        return None

    result = dict(info)
    result["disk_id"] = disk_id
    result["raw_device"] = "/dev/r%s" % disk_id
    result["block_device"] = "/dev/%s" % disk_id
    result["size_bytes"] = _first_int(
        ("Size", "TotalSize", "size_bytes", "DeviceSize"))
    result["block_size"] = _first_int(
        ("BlockSize", "DeviceBlockSize", "block_size"))
    serial = next((str(info[key]).strip() for key in _DISK_SERIAL_KEYS
                   if info.get(key) is not None and str(info[key]).strip()), "")
    identity = {
        "disk_id": disk_id,
        "size_bytes": result["size_bytes"],
        "block_size": result["block_size"],
        "serial": serial,
    }
    for key in _DISK_IDENTITY_KEYS:
        if key in info:
            identity[key] = info[key]
    if require_stable_identity:
        if not result["size_bytes"] or result["size_bytes"] <= 0:
            raise ValueError(
                "%s: diskutil reports no positive disk size; refusing a "
                "destructive write without a stable identity" % disk_id)
        if not result["block_size"] or result["block_size"] <= 0:
            raise ValueError(
                "%s: diskutil reports no positive block size; refusing a "
                "destructive write without a stable identity" % disk_id)
        if not serial and not (allow_disk_image and is_virtual):
            raise ValueError(
                "%s: diskutil reports no USB/device serial; refusing a "
                "destructive write whose identity cannot be revalidated"
                % disk_id)
    result["identity"] = identity
    return result


def assert_same_disk_identity(before: dict, after: dict) -> None:
    """Refuse a target swap between validation and a destructive write."""
    if before.get("identity") != after.get("identity"):
        raise ValueError(
            "disk identity changed before the write (expected %r, now %r); "
            "nothing was written" % (before.get("identity"),
                                     after.get("identity")))


def validate_disk_image_file(path) -> dict:
    """Explicit host-test allowance for a regular, non-symlink image file."""
    try:
        info = os.lstat(path)
    except OSError as error:
        raise ValueError("cannot inspect disk image %s: %s" % (path, error))
    if stat.S_ISLNK(info.st_mode) or not stat.S_ISREG(info.st_mode):
        raise ValueError("%s is not a regular, non-symlink disk image" % path)
    if info.st_size <= 0:
        raise ValueError("%s is empty; refusing a destructive write" % path)
    identity = {
        "kind": "disk-image",
        "device": info.st_dev,
        "inode": info.st_ino,
        "size_bytes": info.st_size,
    }
    return {"path": os.fspath(path), "size_bytes": info.st_size,
            "identity": identity}


def assert_same_open_disk_image(path, handle, before: dict) -> None:
    """Bind the path and the already-open descriptor to the validated image."""
    opened = os.fstat(handle.fileno())
    current = os.lstat(path)
    expected = before["identity"]
    actual = {
        "kind": "disk-image",
        "device": opened.st_dev,
        "inode": opened.st_ino,
        "size_bytes": opened.st_size,
    }
    if (stat.S_ISLNK(current.st_mode) or not stat.S_ISREG(current.st_mode)
            or current.st_dev != opened.st_dev
            or current.st_ino != opened.st_ino or actual != expected):
        raise ValueError(
            "disk image identity changed before the write; nothing was written")


# --- the MBR and the state partition ---------------------------------------


def mbr_entries(mbr_bytes: bytes) -> list:
    """The four MBR entries as dicts, after the length/signature check."""
    if len(mbr_bytes) != SECTOR:
        raise ValueError("an MBR is 512 bytes, got %d" % len(mbr_bytes))
    if bytes(mbr_bytes[MBR_SIG_OFF:MBR_SIG_OFF + 2]) != MBR_SIGNATURE:
        raise ValueError("sector 0 is not an MBR: no 0x55AA signature at "
                         "bytes 510..511")
    entries = []
    for index in range(MBR_ENTRIES):
        at = MBR_PART_OFF + index * MBR_PART_BYTES
        raw = bytes(mbr_bytes[at:at + MBR_PART_BYTES])
        entries.append({
            "index": index,
            "status": raw[0],
            "type": raw[4],
            "lba_start": struct.unpack_from("<I", raw, 8)[0],
            "lba_count": struct.unpack_from("<I", raw, 12)[0],
            "raw": raw,
        })
    return entries


def _find_hfs_entry(entries):
    for entry in entries:
        if entry["type"] == MBR_TYPE_HFS:
            if entry["lba_start"] == 0 or entry["lba_count"] == 0:
                raise ValueError(
                    "the HFS+ MBR entry %d has a zero start or count (%d, %d)"
                    % (entry["index"], entry["lba_start"], entry["lba_count"]))
            return entry
    raise ValueError("no HFS+ (0xAF) partition entry in the MBR")


def _find_state_entry(entries):
    for entry in entries:
        if entry["type"] == MBR_TYPE_STATE:
            return entry
    return None


def patch_mbr_add_state(
    mbr_bytes: bytes,
    *,
    state_sectors: int = DEFAULT_STATE_SECTORS,
    min_boot_sectors: int = DEFAULT_MIN_BOOT_SECTORS,
) -> tuple:
    """Type the state partition `0xDF` in the gap in front of HFS+.

    Two situations, one answer each:

    a) a `0xDF` entry already exists and fits (count >= `state_sectors`,
       start >= `min_boot_sectors`, end <= HFS+ start): it is kept and
       `(mbr_bytes, start, count)` is returned unchanged;
    b) otherwise -- `diskutil partitionDisk MBR "Free Space" ... JHFS+ ...`
       leaves entry 0 = `0xAF` and entries 1..3 all zero, the free space
       existing only as distance: the `0xDF` entry is written into the
       first all-zero entry (entry 1 at byte 462 when it is free), ending
       at the HFS+ start, 8-sector (4 KiB) aligned.

    Returns `(mbr, state_start_sector, state_count_sectors)`. Any other
    shape -- no HFS+, a gap smaller than boot+state, no free entry -- is a
    `ValueError`, because guessing here writes over music.
    """
    entries = mbr_entries(mbr_bytes)
    hfs = _find_hfs_entry(entries)
    hfs_start = hfs["lba_start"]

    existing = _find_state_entry(entries)
    if existing is not None:
        start, count = existing["lba_start"], existing["lba_count"]
        if count < state_sectors:
            raise ValueError(
                "the existing 0xDF state entry %d is %d sectors, smaller "
                "than the %d the state log needs"
                % (existing["index"], count, state_sectors))
        if start < min_boot_sectors:
            raise ValueError(
                "the existing 0xDF state entry starts at sector %d, inside "
                "the %d-sector boot area" % (start, min_boot_sectors))
        if start + count > hfs_start:
            raise ValueError(
                "the existing 0xDF state entry (%d..%d) runs into the HFS+ "
                "partition at sector %d" % (start, start + count, hfs_start))
        return bytes(mbr_bytes), start, count

    if hfs_start < min_boot_sectors + state_sectors:
        raise ValueError(
            "the HFS+ partition starts at sector %d, leaving no room for "
            "the %d-sector boot area plus the %d-sector state partition "
            "(%d + %d = %d sectors of 512 bytes)"
            % (hfs_start, min_boot_sectors, state_sectors,
               min_boot_sectors, state_sectors,
               min_boot_sectors + state_sectors))

    free_index = None
    for index in (1, 2, 3, 0):  # entry 1 (byte 462) first, then the rest
        if entries[index]["raw"] == b"\x00" * MBR_PART_BYTES:
            free_index = index
            break
    if free_index is None:
        raise ValueError("no all-zero MBR entry is free for the 0xDF state "
                         "partition")

    state_start = ((hfs_start - state_sectors) // 8) * 8
    if state_start < min_boot_sectors:
        raise ValueError(
            "the state partition would start at sector %d, inside the "
            "%d-sector boot area" % (state_start, min_boot_sectors))
    if state_start + state_sectors > hfs_start:
        raise ValueError(
            "the state partition (%d..%d) would run into the HFS+ "
            "partition at sector %d"
            % (state_start, state_start + state_sectors, hfs_start))

    buf = bytearray(mbr_bytes)
    at = MBR_PART_OFF + free_index * MBR_PART_BYTES
    entry = bytearray(MBR_PART_BYTES)
    entry[0] = 0x00                     # status: not bootable
    entry[1:4] = b"\xfe\xff\xff"         # CHS first: the conventional maximum
    entry[4] = MBR_TYPE_STATE
    entry[5:8] = b"\xfe\xff\xff"         # CHS last
    struct.pack_into("<I", entry, 8, state_start)
    struct.pack_into("<I", entry, 12, state_sectors)
    buf[at:at + MBR_PART_BYTES] = entry
    return bytes(buf), state_start, state_sectors


# --- the state bank and the empty index -------------------------------------


def make_state_bank_sector(sequence: int = 1) -> bytes:
    """One 512-byte sector holding an empty log's `DNB1` bank header.

    `den_state_log.h`'s 20-byte header (magic, version u16 = 1, reserved,
    sequence u32, used u32 = 512, CRC-32C over bytes 0..15) at the start of
    a zero sector -- the clean end the reader's scan stops at. Bank 0 is
    sequence 1 and bank 1 sequence 0, as `StatePartitionLayout.emptyBankSectors`
    writes them, so the first bank is the one `den_state_log_open` chooses.
    """
    header = bytearray(20)
    header[0:4] = STATE_BANK_MAGIC
    struct.pack_into("<H", header, 4, STATE_BANK_VERSION)
    struct.pack_into("<I", header, 8, sequence)
    struct.pack_into("<I", header, 12, STATE_HEADER_BYTES)
    struct.pack_into("<I", header, 16, crc32c(bytes(header[:16])))
    sector = bytearray(SECTOR)
    sector[0:20] = header
    return bytes(sector)


def make_empty_index_bytes() -> bytes:
    """An empty index: `den_index.h`'s 512-byte header, 27 zero anchors.

    728 bytes exactly as `den_ipod_qemu.index_bytes` builds it: every empty
    region points at the end of the anchor table, so each offset+length
    stays inside the file, and the library opens as zero tracks.
    """
    anchors_offset = INDEX_HEADER_BYTES
    anchors_bytes = INDEX_ANCHOR_COUNT * 8
    end = anchors_offset + anchors_bytes
    header = bytearray(INDEX_HEADER_BYTES)
    struct.pack_into("<I", header, 0, INDEX_MAGIC)
    struct.pack_into("<H", header, 4, INDEX_VERSION)
    struct.pack_into("<H", header, 6, INDEX_HEADER_BYTES)
    struct.pack_into("<I", header, 8, INDEX_PAGE_BYTES)
    struct.pack_into("<I", header, 12, INDEX_PAGE_SHIFT)
    struct.pack_into("<I", header, 16, INDEX_RECORD_BYTES)
    struct.pack_into("<I", header, 20, 0)    # records
    struct.pack_into("<Q", header, 24, end)  # records offset
    struct.pack_into("<Q", header, 32, end)  # text offset
    struct.pack_into("<Q", header, 40, end)  # orders offset
    struct.pack_into("<Q", header, 48, anchors_offset)
    struct.pack_into("<Q", header, 56, end)  # seek index offset
    struct.pack_into("<Q", header, 64, end)  # seek data offset
    struct.pack_into("<I", header, 72, 0)    # seek entries
    struct.pack_into("<I", header, 76, 0)    # flags
    struct.pack_into("<Q", header, 80, 0)    # records bytes
    struct.pack_into("<Q", header, 88, 0)    # text bytes
    struct.pack_into("<Q", header, 96, 0)    # orders bytes
    struct.pack_into("<Q", header, 104, anchors_bytes)
    struct.pack_into("<Q", header, 112, 0)   # seek index bytes
    struct.pack_into("<Q", header, 120, 0)   # seek data bytes
    return bytes(header) + bytes(anchors_bytes)


def make_device_json_bytes(
    name: str,
    *,
    version: str = DEVICE_JSON_VERSION,
    bootloader: str = "0.2.0",
    board_id: int = DEVICE_JSON_BOARD_ID,
) -> bytes:
    """`.denpod/device.json` as the companion's `DeviceJSONFile` encodes it.

    Both spellings of the two renamed fields are written -- `bootloader` and
    `bootloaderVersion`, `board` and `boardID` (a JSON number) -- keys
    sorted, pretty-printed in `JSONEncoder`'s `[.sortedKeys, .prettyPrinted]`
    shape, as `DeviceBootstrap.writeDeviceJSON` writes it. An empty version
    or bootloader is omitted, and board 0 ("unknown", `effectiveBoardID`)
    omits the board keys, exactly as the Swift `encodeIfPresent` does.
    """
    fields = {}
    if board_id:
        fields["board"] = int(board_id)
        fields["boardID"] = int(board_id)
    if bootloader:
        fields["bootloader"] = bootloader
        fields["bootloaderVersion"] = bootloader
    if name:
        fields["name"] = name
    if version:
        fields["version"] = version
    lines = []
    for key in sorted(fields):
        value = fields[key]
        rendered = (json.dumps(value, ensure_ascii=False) if isinstance(value, str)
                    else str(value))
        lines.append('  "%s" : %s' % (key, rendered))
    text = "{\n" + ",\n".join(lines) + "\n}"
    return text.encode("utf-8")


# --- boot-partition .part origins -------------------------------------------


def _magic_at_bytes(data, offset):
    return bytes(data[offset:offset + 8]) == DENPBOOT_MAGIC


def _magic_at_file(handle, offset, total):
    if total < offset + 8:
        return False
    handle.seek(offset)
    return handle.read(8) == DENPBOOT_MAGIC


def detect_part_origin(part_bytes_or_file) -> tuple:
    """Where a `.part` file's offset 0 sits, from its `DENPBOOT` magic.

    Returns `(origin, payload_offset, payload_size)`:

      * `DENPBOOT` at byte `0x4000 * 512` (8388608): `"partition"` -- the
        file is `--part-origin partition`, a whole boot-partition image
        whose record area starts at sector 0x4000;
      * `DENPBOOT` at byte 0: `"records"` -- a `--part-origin records`
        image starting at the record area itself.

    Accepts bytes, a path, or a binary file object; a file is only ever
    read at the two header offsets, never whole.
    """
    if isinstance(part_bytes_or_file, (bytes, bytearray, memoryview)):
        data = bytes(part_bytes_or_file)
        total = len(data)
        if _magic_at_bytes(data, RECORDS_OFFSET):
            return "partition", RECORDS_OFFSET, total - RECORDS_OFFSET
        if _magic_at_bytes(data, 0):
            return "records", 0, total
        raise ValueError(
            "no DENPBOOT header at 0x%x (partition) or at 0 (records): "
            "neither --part-origin partition nor --part-origin records "
            "magic was found" % RECORDS_OFFSET)

    if isinstance(part_bytes_or_file, (str, os.PathLike)):
        with open(part_bytes_or_file, "rb") as handle:
            total = os.fstat(handle.fileno()).st_size
            if _magic_at_file(handle, RECORDS_OFFSET, total):
                return "partition", RECORDS_OFFSET, total - RECORDS_OFFSET
            if _magic_at_file(handle, 0, total):
                return "records", 0, total
        raise ValueError(
            "no DENPBOOT header at 0x%x (partition) or at 0 (records) in "
            "%s: neither --part-origin partition nor --part-origin records "
            "magic was found" % (RECORDS_OFFSET, part_bytes_or_file))

    handle = part_bytes_or_file
    if hasattr(handle, "seek") and hasattr(handle, "read"):
        here = None
        try:
            here = handle.tell()
        except (OSError, ValueError):
            here = None
        try:
            handle.seek(0, os.SEEK_END)
            total = handle.tell()
            if _magic_at_file(handle, RECORDS_OFFSET, total):
                return "partition", RECORDS_OFFSET, total - RECORDS_OFFSET
            if _magic_at_file(handle, 0, total):
                return "records", 0, total
        finally:
            if here is not None:
                try:
                    handle.seek(here)
                except (OSError, ValueError):
                    pass
        raise ValueError(
            "no DENPBOOT header at 0x%x (partition) or at 0 (records): "
            "neither --part-origin partition nor --part-origin records "
            "magic was found" % RECORDS_OFFSET)

    raise TypeError("detect_part_origin needs bytes, a path, or a binary "
                    "file object, got %r" % type(part_bytes_or_file).__name__)


# --- aligned target I/O -------------------------------------------------------
# A macOS raw character device (/dev/rdiskN) accepts only sector-aligned
# (512/4096-byte) transfers anchored at aligned offsets, so every access to
# one goes through a 4096-byte read-modify-write. Regular files (disk
# images) take the direct path. This is what makes patch-state and
# write-part safe against /dev/rdiskN as well as against a testing image.


def _is_raw_device(path) -> bool:
    text = str(path)
    return text.startswith("/dev/r") or os.path.basename(text).startswith("rdisk")


def _read_exact_at(handle, offset, length, *, raw):
    if not raw:
        handle.seek(offset)
        chunks = []
        remaining = length
        while remaining:
            chunk = handle.read(remaining)
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        return b"".join(chunks)
    out = bytearray()
    while len(out) < length:
        at = offset + len(out)
        block_start = (at // 4096) * 4096
        handle.seek(block_start)
        block = bytearray()
        while len(block) < 4096:
            chunk = handle.read(4096 - len(block))
            if not chunk:
                break
            block += chunk
        if len(block) < 4096:
            raise OSError(
                "short read at offset %d (%d of 4096 bytes); refusing a "
                "read-modify-write that would zero-fill the tail"
                % (block_start, len(block)))
        start = at - block_start
        out += block[start:start + (length - len(out))]
    return bytes(out)


def _write_at(handle, offset, data, *, raw):
    if not raw:
        handle.seek(offset)
        view = memoryview(data)
        written = 0
        while written < len(view):
            count = handle.write(view[written:])
            if not count:
                raise OSError("short write at offset %d" % (offset + written))
            written += count
        return
    done = 0
    while done < len(data):
        at = offset + done
        block_start = (at // 4096) * 4096
        handle.seek(block_start)
        block = bytearray()
        while len(block) < 4096:
            chunk = handle.read(4096 - len(block))
            if not chunk:
                break
            block += chunk
        if len(block) < 4096:
            raise OSError(
                "short read at offset %d (%d of 4096 bytes); refusing a "
                "read-modify-write that would zero-fill the tail"
                % (block_start, len(block)))
        start = at - block_start
        take = min(4096 - start, len(data) - done)
        block[start:start + take] = data[done:done + take]
        handle.seek(block_start)
        view = memoryview(bytes(block))
        written = 0
        while written < len(view):
            count = handle.write(view[written:])
            if not count:
                raise OSError("short write at offset %d" % block_start)
            written += count
        done += take


def _fsync_required(handle):
    """Flush and fsync, or refuse to call the write durable."""
    try:
        handle.flush()
        os.fsync(handle.fileno())
    except (OSError, ValueError, AttributeError) as error:
        raise OSError(
            "flush/fsync failed; the write is not verified as durable: %s"
            % error) from error


def _open_target(path):
    return open(path, "r+b", buffering=0)


def _validate_destructive_target(target, disk, allow_disk_image):
    """Validate inside every destructive subcommand, not only its wrapper."""
    raw = _is_raw_device(target)
    if raw:
        if not disk:
            raise ValueError(
                "a raw target requires --disk so its identity can be "
                "validated and revalidated before writing")
        info = validate_external_whole_disk(
            disk, allow_disk_image=allow_disk_image,
            require_stable_identity=True)
        if normalize_disk_id(target) != info["disk_id"]:
            raise ValueError(
                "target %s and --disk %s name different disks"
                % (target, disk))
        return raw, info
    if not allow_disk_image:
        raise ValueError(
            "a regular-file target requires the explicit --allow-disk-image "
            "test allowance; raw devices require --disk")
    return raw, validate_disk_image_file(target)


def _revalidate_destructive_target(target, disk, allow_disk_image, before,
                                   handle):
    raw = _is_raw_device(target)
    if raw:
        after = validate_external_whole_disk(
            disk, allow_disk_image=allow_disk_image,
            require_stable_identity=True)
        assert_same_disk_identity(before, after)
        return
    assert_same_open_disk_image(target, handle, before)


# --- the bootstrap pair -------------------------------------------------------


def write_bootstrap(mount, name, *, force=False, version=DEVICE_JSON_VERSION,
                    bootloader="0.2.0", board_id=DEVICE_JSON_BOARD_ID):
    """Write `<mount>/denpod-index` and `<mount>/.denpod/device.json`.

    The index is written only when absent (or `--force`): a volume that
    already carries a library keeps it. `device.json` is always rewritten,
    creating `.denpod/`; when `.denpod` is a regular file (the marker
    spelling the companion also accepts) the JSON goes into that file.
    Returns a dict of what was written.
    """
    mount_path = Path(mount)
    if not mount_path.is_dir():
        raise ValueError("%s is not a mounted directory" % mount)

    index_path = mount_path / "denpod-index"
    index_written = False
    if force or not index_path.exists():
        index_path.write_bytes(make_empty_index_bytes())
        index_written = True

    marker = mount_path / ".denpod"
    payload = make_device_json_bytes(
        name, version=version, bootloader=bootloader, board_id=board_id)
    if marker.is_file():
        marker.write_bytes(payload)
        json_path = marker
    else:
        marker.mkdir(parents=True, exist_ok=True)
        json_path = marker / "device.json"
        json_path.write_bytes(payload)

    return {"index": str(index_path), "index_written": index_written,
            "device_json": str(json_path)}


# --- verified backups ---------------------------------------------------------


def _read_stream_exact(handle, length):
    chunks = []
    remaining = length
    while remaining:
        chunk = handle.read(remaining)
        if not chunk:
            raise ValueError("read ended %d bytes early" % remaining)
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


def _hash_stream_exact(handle, length):
    digest = hashlib.sha256()
    remaining = length
    while remaining:
        chunk = handle.read(min(1024 * 1024, remaining))
        if not chunk:
            raise ValueError("read ended %d bytes early" % remaining)
        digest.update(chunk)
        remaining -= len(chunk)
    return digest.hexdigest()


def verify_raw_backup(source_path, backup_path, expected_size=None):
    """Require equal size and full source/backup SHA-256 read-back."""
    backup = validate_disk_image_file(backup_path)
    with open(source_path, "rb", buffering=0) as source:
        source_stat = os.fstat(source.fileno())
        source_size = (source_stat.st_size
                       if stat.S_ISREG(source_stat.st_mode) else None)
        size = expected_size or source_size
        if not size or size <= 0:
            raise ValueError("raw backup requires a positive source disk size")
        if source_size is not None and source_size != size:
            raise ValueError(
                "source size changed (expected %d, found %d)"
                % (size, source_size))
        if backup["size_bytes"] != size:
            raise ValueError(
                "raw backup size is %d, expected %d"
                % (backup["size_bytes"], size))
        source_hash = _hash_stream_exact(source, size)
    with open(backup_path, "rb", buffering=0) as backup_handle:
        backup_hash = _hash_stream_exact(backup_handle, size)
    if source_hash != backup_hash:
        raise ValueError(
            "raw backup SHA-256 differs (source %s, backup %s)"
            % (source_hash, backup_hash))
    return {"size_bytes": size, "sha256": source_hash}


def verify_mbr_backup(source_path, backup_path, *, raw=False):
    backup = validate_disk_image_file(backup_path)
    if backup["size_bytes"] != SECTOR:
        raise ValueError("MBR backup must be exactly 512 bytes")
    with open(source_path, "rb", buffering=0) as source:
        if raw:
            source_mbr = _read_exact_at(source, 0, SECTOR, raw=True)
        else:
            source_mbr = _read_stream_exact(source, SECTOR)
    with open(backup_path, "rb") as backup_handle:
        backup_mbr = _read_stream_exact(backup_handle, SECTOR)
    if source_mbr != backup_mbr:
        raise ValueError("MBR backup differs from the source sector")
    return hashlib.sha256(source_mbr).hexdigest()


def _disk_partitions(disk, layout_plist=None):
    disk_id = normalize_disk_id(disk)
    if layout_plist is None:
        try:
            layout_plist = subprocess.check_output(
                ["diskutil", "list", "-plist", "/dev/%s" % disk_id],
                stderr=subprocess.STDOUT)
        except (OSError, subprocess.CalledProcessError) as error:
            raise ValueError("diskutil list -plist failed: %s" % error)
    if isinstance(layout_plist, dict):
        layout = layout_plist
    else:
        try:
            layout = plistlib.loads(bytes(layout_plist))
        except Exception as error:
            raise ValueError("cannot parse diskutil layout: %s" % error)
    if not isinstance(layout, dict):
        raise ValueError("diskutil layout is not a dictionary")
    # The shape macOS actually prints for `diskutil list -plist`: WholeDisks
    # holds the whole-disk identifiers as strings, and the per-disk
    # dictionaries -- each carrying its nested Partitions array -- live under
    # AllDisksAndPartitions. Membership in WholeDisks is the whole-disk
    # guard: a slice such as disk4s1 is never listed there.
    whole_disks = layout.get("WholeDisks")
    if not isinstance(whole_disks, list):
        raise ValueError("diskutil layout has no WholeDisks array")
    if disk_id not in whole_disks:
        raise ValueError("diskutil layout does not list %s as a whole disk"
                         % disk_id)
    entries = layout.get("AllDisksAndPartitions")
    if not isinstance(entries, list):
        raise ValueError("diskutil layout has no AllDisksAndPartitions array")
    for entry in entries:
        if not isinstance(entry, dict):
            continue
        if entry.get("DeviceIdentifier") != disk_id:
            continue
        partitions = entry.get("Partitions", entry.get("Slices"))
        if not isinstance(partitions, list):
            raise ValueError("diskutil layout has no partition array for %s"
                             % disk_id)
        return partitions
    raise ValueError("diskutil layout does not describe %s" % disk_id)


def _path_within(child, parent):
    try:
        return os.path.commonpath((child, parent)) == parent
    except ValueError:
        return False


def _tree_hashes(root):
    root = os.path.realpath(root)
    root_stat = os.lstat(root)
    if stat.S_ISLNK(root_stat.st_mode) or not stat.S_ISDIR(root_stat.st_mode):
        raise ValueError("%s is not a real directory" % root)
    files = {}
    directories = set()

    def walk(directory, prefix):
        with os.scandir(directory) as entries:
            for entry in entries:
                relative = prefix + entry.name
                info = entry.stat(follow_symlinks=False)
                if stat.S_ISLNK(info.st_mode):
                    raise ValueError("symbolic link in backup tree: %s" % relative)
                path = os.path.join(directory, entry.name)
                if stat.S_ISDIR(info.st_mode):
                    directories.add(relative)
                    walk(path, relative + "/")
                elif stat.S_ISREG(info.st_mode):
                    with open(path, "rb") as handle:
                        digest = _hash_stream_exact(handle, info.st_size)
                    files[relative] = (info.st_size, digest)
                else:
                    raise ValueError("special file in backup tree: %s" % relative)

    walk(root, "")
    return files, directories


def verify_file_backup(mount, backup, partitions):
    """Verify a single-slice file backup, every file and both directions."""
    if len(partitions) != 1:
        raise ValueError(
            "file backup covers only one slice but the disk has %d partitions; "
            "use a verified raw backup" % len(partitions))
    partition = partitions[0]
    if not isinstance(partition, dict):
        raise ValueError("diskutil returned a malformed partition entry")
    mount_real = os.path.realpath(mount)
    backup_real = os.path.realpath(backup)
    if _path_within(backup_real, mount_real) or _path_within(mount_real, backup_real):
        raise ValueError("source and backup directories must not contain each other")
    reported_mount = partition.get("MountPoint")
    if reported_mount and os.path.realpath(reported_mount) != mount_real:
        raise ValueError(
            "mounted slice is %s, not the backed-up %s"
            % (reported_mount, mount))
    files_root = os.path.join(backup_real, "files")
    source_files, source_dirs = _tree_hashes(mount_real)
    backup_files, backup_dirs = _tree_hashes(files_root)
    if source_files != backup_files or source_dirs != backup_dirs:
        raise ValueError(
            "file backup file/directory sets or SHA-256 hashes differ")
    info_path = os.path.join(backup_real, "diskutil-info.txt")
    info_stat = os.lstat(info_path)
    if not stat.S_ISREG(info_stat.st_mode) or info_stat.st_size == 0:
        raise ValueError("diskutil-info.txt is missing or empty")
    return {"files": len(source_files), "directories": len(source_dirs),
            "bytes": sum(item[0] for item in source_files.values())}


# --- CLI subcommands ----------------------------------------------------------


def _cmd_check_disk(args):
    info = validate_external_whole_disk(
        args.disk, allow_disk_image=args.allow_disk_image,
        require_stable_identity=True)
    if args.json:
        print(json.dumps(info["identity"], sort_keys=True,
                         separators=(",", ":")))
        return 0
    print("disk:         %s" % info["disk_id"])
    print("block device: %s" % info["block_device"])
    print("raw device:   %s" % info["raw_device"])
    if info.get("size_bytes") is not None:
        print("size bytes:   %d" % info["size_bytes"])
    if info.get("block_size") is not None:
        print("block size:   %d" % info["block_size"])
    print("whole external disk: yes")
    return 0


def _cmd_verify_raw_backup(args):
    info = validate_external_whole_disk(
        args.disk, allow_disk_image=args.allow_disk_image,
        require_stable_identity=True)
    source = args.source or info["raw_device"]
    if args.source and not args.allow_disk_image:
        raise ValueError("--source is only for an explicit disk-image test")
    result = verify_raw_backup(source, args.image, info["size_bytes"])
    after = validate_external_whole_disk(
        args.disk, allow_disk_image=args.allow_disk_image,
        require_stable_identity=True)
    assert_same_disk_identity(info, after)
    print("verified raw backup: %d bytes, SHA-256 %s"
          % (result["size_bytes"], result["sha256"]))
    return 0


def _cmd_verify_file_backup(args):
    info = validate_external_whole_disk(
        args.disk, allow_disk_image=args.allow_disk_image,
        require_stable_identity=True)
    partitions = _disk_partitions(info["disk_id"])
    result = verify_file_backup(args.mount, args.backup, partitions)
    verify_mbr_backup(info["raw_device"],
                      os.path.join(args.backup, "mbr-sector0.bin"), raw=True)
    after = validate_external_whole_disk(
        args.disk, allow_disk_image=args.allow_disk_image,
        require_stable_identity=True)
    assert_same_disk_identity(info, after)
    print("verified file backup: %(files)d files, %(directories)d directories, "
          "%(bytes)d bytes, plus exact MBR" % result)
    return 0


def _cmd_patch_state(args):
    raw, identity = _validate_destructive_target(
        args.target, args.disk, args.allow_disk_image)
    with _open_target(args.target) as handle:
        mbr = _read_exact_at(handle, 0, SECTOR, raw=raw)
        if len(mbr) != SECTOR:
            raise ValueError("%s is shorter than one 512-byte MBR sector"
                             % args.target)
        unit = _choose_mbr_unit_bytes(
            handle, mbr, raw=raw, disk_size_bytes=identity["size_bytes"])
        if unit != SECTOR:
            raise ValueError(
                "patch-state writes 512-byte sector words; the validated "
                "table uses %d-byte units, so no write was attempted" % unit)
        patched, state_start, state_count = patch_mbr_add_state(mbr)
        print("state partition: sectors %d..%d (%d sectors)"
              % (state_start, state_start + state_count, state_count))
        if args.dry_run:
            print("dry run: nothing written")
            return 0
        _revalidate_destructive_target(
            args.target, args.disk, args.allow_disk_image, identity, handle)
        bank0 = make_state_bank_sector(sequence=1)
        bank1 = make_state_bank_sector(sequence=0)
        bank0_offset = state_start * SECTOR
        bank1_offset = (state_start + STATE_BANK_SECTORS) * SECTOR
        _write_at(handle, 0, patched, raw=raw)
        _write_at(handle, bank0_offset, bank0, raw=raw)
        _write_at(handle, bank1_offset, bank1, raw=raw)
        _fsync_required(handle)
        if _read_exact_at(handle, 0, SECTOR, raw=raw) != patched:
            raise ValueError("MBR read-back differs; the state patch is not verified")
        if _read_exact_at(handle, bank0_offset, SECTOR, raw=raw) != bank0:
            raise ValueError("state bank 0 read-back differs")
        if _read_exact_at(handle, bank1_offset, SECTOR, raw=raw) != bank1:
            raise ValueError("state bank 1 read-back differs")
    print("MBR patched and read back: 0xDF state entry at sector %d"
          % state_start)
    print("DNB1 bank headers written and read back at banks 0 and 1")
    return 0


def _cmd_write_bootstrap(args):
    result = write_bootstrap(
        args.mount, args.name, force=args.force, version=args.version,
        bootloader=args.bootloader, board_id=args.board_id)
    if result["index_written"]:
        print("wrote %s (empty index, %d bytes)"
              % (result["index"], len(make_empty_index_bytes())))
    else:
        print("kept existing %s" % result["index"])
    print("wrote %s" % result["device_json"])
    return 0


def _cmd_inspect_part(args):
    origin, offset, size = detect_part_origin(args.part)
    print("origin: %s" % origin)
    print("payload offset: %d" % offset)
    print("payload size: %d" % size)
    print("target sector: %d" % RECORDS_SECTOR)
    print("target offset: %d" % RECORDS_OFFSET)
    return 0


def _mbr_first_candidates(mbr_bytes):
    """Every non-empty MBR entry participates in placement and fit checks."""
    entries = mbr_entries(mbr_bytes)
    _find_hfs_entry(entries)
    candidates = []
    for entry in entries:
        if entry["raw"] == b"\x00" * MBR_PART_BYTES:
            continue
        if (entry["type"] == 0 or entry["lba_start"] == 0
                or entry["lba_count"] == 0):
            raise ValueError(
                "malformed non-empty MBR entry %d (type 0x%02x, start %d, "
                "count %d); refusing to guess its span"
                % (entry["index"], entry["type"], entry["lba_start"],
                   entry["lba_count"]))
        candidates.append(entry)
    return candidates


def _first_partition_start(mbr_bytes):
    """The lowest start word across every partition type, not only AF/DF."""
    return min(entry["lba_start"]
               for entry in _mbr_first_candidates(mbr_bytes))


def _candidate_validates(handle, entry, unit_bytes, raw):
    """Does an HFS+ or state header answer at this candidate base?"""
    base = entry["lba_start"] * unit_bytes
    try:
        if entry["type"] == MBR_TYPE_HFS:
            sig = _read_exact_at(handle, base + 1024, 2, raw=raw)
            return sig in (b"H+", b"HX")
        if entry["type"] == MBR_TYPE_STATE:
            return _read_exact_at(handle, base, 4, raw=raw) == STATE_BANK_MAGIC
    except OSError:
        return False
    return False


def _disk_size_bytes(handle, raw, supplied=None):
    if supplied is not None:
        return int(supplied) if int(supplied) > 0 else None
    try:
        size = os.fstat(handle.fileno()).st_size
    except (OSError, ValueError, AttributeError):
        return None
    return size if size > 0 else None


def _mbr_reading_fits(candidates, unit_bytes, size):
    return all((entry["lba_start"] + entry["lba_count"]) * unit_bytes <= size
               for entry in candidates)


def _choose_mbr_unit_bytes(handle, mbr_bytes, raw=False, disk_size_bytes=None):
    """Choose exactly one validated 512-byte or 4 KiB reading, or refuse.

    A span past the drive disqualifies the whole reading (§9.2). Positive
    HFS+/DNB1 evidence wins when it identifies one reading. Without such
    evidence, disk size may choose only when exactly one reading fits; the
    old unconditional 4096 fallback was not evidence and is removed.
    """
    candidates = _mbr_first_candidates(mbr_bytes)
    if handle is None:
        raise ValueError("cannot validate MBR units without a target")
    size = _disk_size_bytes(handle, raw, disk_size_bytes)

    def positively_valid(unit):
        if size is not None and not _mbr_reading_fits(candidates, unit, size):
            return False
        return any(_candidate_validates(handle, entry, unit, raw)
                   for entry in candidates)

    valid_512 = positively_valid(SECTOR)
    valid_4096 = positively_valid(MBR_BLOCK_BYTES)
    if valid_512 and valid_4096:
        raise ValueError(
            "ambiguous MBR: both unit readings validate; refusing to guess")
    if valid_512:
        return SECTOR
    if valid_4096:
        return MBR_BLOCK_BYTES
    if size is None:
        raise ValueError(
            "MBR units are unknown and the disk size is unavailable; "
            "refusing to guess between 512-byte and 4 KiB units")
    fits_512 = _mbr_reading_fits(candidates, SECTOR, size)
    fits_4096 = _mbr_reading_fits(candidates, MBR_BLOCK_BYTES, size)
    if fits_512 == fits_4096:
        raise ValueError(
            "MBR units are ambiguous or invalid: %s; refusing to guess"
            % ("both readings fit" if fits_512 else
               "neither reading fits the drive"))
    return SECTOR if fits_512 else MBR_BLOCK_BYTES


def _first_partition_limit_bytes(handle, mbr_bytes, raw=False,
                                 disk_size_bytes=None):
    """`(byte limit, unit bytes, first start word)` for the fit check."""
    first = _first_partition_start(mbr_bytes)
    unit = _choose_mbr_unit_bytes(
        handle, mbr_bytes, raw=raw, disk_size_bytes=disk_size_bytes)
    return first * unit, unit, first


def _check_part_fits_before_first_partition(handle, mbr_bytes, end_offset,
                                            raw=False, disk_size_bytes=None):
    """Refuse a payload reaching the first span of any partition type."""
    limit, unit, first = _first_partition_limit_bytes(
        handle, mbr_bytes, raw=raw, disk_size_bytes=disk_size_bytes)
    if end_offset > limit:
        raise ValueError(
            "the payload ending at byte %d would overlap the first "
            "partition at MBR word %d (byte %d in %d-byte units, byte %d "
            "in 512-byte sectors); refusing to write it"
            % (end_offset, first, limit, unit, first * SECTOR))
    return first, limit, unit


def _os_error_message(error):
    """An OSError as one refusal line, with unlock guidance when denied.

    A raw write denied with EACCES/EROFS/EPERM usually means the device is
    still locked: the actionable fix is a Service Mode unlock (0xE0, via
    the Companion) or a Sync Mode update, not a different target path.
    """
    text = str(error)
    if getattr(error, "errno", None) in (errno.EACCES, errno.EROFS, errno.EPERM) \
            and "Service Mode unlock" not in text:
        text += ("; write permission denied -- unlock the device with "
                 "Service Mode unlock (0xE0 / Companion) or use a Sync Mode "
                 "update, then retry")
    return text


def _cmd_write_part(args):
    origin, payload_offset, payload_size = detect_part_origin(args.part)
    raw, identity = _validate_destructive_target(
        args.target, args.disk, args.allow_disk_image)

    with _open_target(args.target) as target:
        mbr = _read_exact_at(target, 0, SECTOR, raw=raw)
        if len(mbr) != SECTOR:
            raise ValueError("%s is shorter than one 512-byte MBR sector"
                             % args.target)
        end_offset = RECORDS_OFFSET + payload_size
        first_start, limit, _unit = _check_part_fits_before_first_partition(
            target, mbr, end_offset, raw=raw,
            disk_size_bytes=identity["size_bytes"])
        padded_size = payload_size
        if raw:
            padded_size = ((payload_size + 4095) // 4096) * 4096
            if RECORDS_OFFSET + padded_size > limit:
                raise ValueError(
                    "the 4 KiB-aligned payload (%d bytes) would run into "
                    "the first partition at sector %d; refusing to write "
                    "it" % (padded_size, first_start))

        _revalidate_destructive_target(
            args.target, args.disk, args.allow_disk_image, identity, target)
        expected_hash = hashlib.sha256()
        with open(args.part, "rb") as part:
            part.seek(payload_offset)
            remaining = payload_size
            at = RECORDS_OFFSET
            while remaining:
                want = min(4096, remaining)
                chunk = bytearray()
                while len(chunk) < want:
                    piece = part.read(want - len(chunk))
                    if not piece:
                        raise ValueError(
                            "%s ended %d bytes early while reading the "
                            "payload" % (args.part, remaining))
                    chunk += piece
                remaining -= len(chunk)
                expected_hash.update(chunk)
                if raw and remaining == 0 and len(chunk) < 4096:
                    # Only the intentional final transfer may be padded; the
                    # fit check above proves that this block is on the disk.
                    chunk += b"\x00" * (4096 - len(chunk))
                _write_at(target, at, bytes(chunk), raw=raw)
                at += len(chunk)
        _fsync_required(target)
        _revalidate_destructive_target(
            args.target, args.disk, args.allow_disk_image, identity, target)

        actual_hash = hashlib.sha256()
        remaining = payload_size
        at = RECORDS_OFFSET
        while remaining:
            want = min(4096, remaining)
            chunk = _read_exact_at(target, at, want, raw=raw)
            if len(chunk) != want:
                raise ValueError(
                    "payload read-back ended %d bytes early at offset %d"
                    % (want - len(chunk), at))
            actual_hash.update(chunk)
            remaining -= want
            at += want
        if actual_hash.digest() != expected_hash.digest():
            raise ValueError(
                "full payload read-back SHA-256 differs (expected %s, got %s)"
                % (expected_hash.hexdigest(), actual_hash.hexdigest()))

    print("wrote %s payload (%d bytes, origin %s) to %s at sector %d"
          % (args.part, payload_size, origin, args.target, RECORDS_SECTOR))
    print("verified full payload read-back SHA-256 %s"
          % expected_hash.hexdigest())
    return 0


def build_parser():
    parser = argparse.ArgumentParser(
        prog="den_install_lib.py",
        description="DenPod install disk checks and image writes "
                    "(shared by den_partition_ipod.sh and "
                    "den_install_firmware.sh).")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("check-disk", help="validate a whole external disk")
    p.add_argument("--disk", required=True,
                   help="whole disk: diskN, /dev/diskN or /dev/rdiskN")
    p.add_argument("--allow-disk-image", action="store_true",
                   help="admit a virtual disk image (testing without root)")
    p.add_argument("--json", action="store_true",
                   help="print the stable identity as canonical JSON")
    p.set_defaults(func=_cmd_check_disk)

    p = sub.add_parser("verify-raw-backup",
                       help="compare a full raw backup with its source disk")
    p.add_argument("--disk", required=True)
    p.add_argument("--image", required=True)
    p.add_argument("--source", help=argparse.SUPPRESS)
    p.add_argument("--allow-disk-image", action="store_true")
    p.set_defaults(func=_cmd_verify_raw_backup)

    p = sub.add_parser("verify-file-backup",
                       help="verify a single-slice file backup and its MBR")
    p.add_argument("--disk", required=True)
    p.add_argument("--mount", required=True)
    p.add_argument("--backup", required=True)
    p.add_argument("--allow-disk-image", action="store_true")
    p.set_defaults(func=_cmd_verify_file_backup)

    p = sub.add_parser("patch-state",
                       help="type the 0xDF state partition and write its "
                            "empty DNB1 banks")
    p.add_argument("--target", required=True,
                   help="disk image file or raw device, e.g. /dev/rdiskN")
    p.add_argument("--disk",
                   help="whole disk identity to validate before writing")
    p.add_argument("--allow-disk-image", action="store_true",
                   help="explicitly allow a regular-file host-test image")
    p.add_argument("--dry-run", action="store_true",
                   help="report the state partition, write nothing")
    p.set_defaults(func=_cmd_patch_state)

    p = sub.add_parser("write-bootstrap",
                       help="write denpod-index and .denpod/device.json "
                            "on a mounted volume")
    p.add_argument("--mount", required=True, help="mounted volume directory")
    p.add_argument("--name", required=True, help="volume/device name")
    p.add_argument("--force", action="store_true",
                   help="rewrite denpod-index even when one is present")
    p.add_argument("--version", default=DEVICE_JSON_VERSION,
                   help="device.json version (default %(default)s)")
    p.add_argument("--bootloader", default="0.2.0",
                   help="device.json bootloader version (default %(default)s)")
    p.add_argument("--board-id", type=int, default=DEVICE_JSON_BOARD_ID,
                   help="device.json board id (default %(default)s)")
    p.set_defaults(func=_cmd_write_bootstrap)

    p = sub.add_parser("inspect-part",
                       help="report a .part file's origin and payload")
    p.add_argument("--part", required=True, help=".part file to inspect")
    p.set_defaults(func=_cmd_inspect_part)

    p = sub.add_parser("write-part",
                       help="write a .part payload at sector 0x4000 of a "
                            "disk (the MBR is never touched)")
    p.add_argument("--target", required=True,
                   help="disk image file or raw device, e.g. /dev/rdiskN")
    p.add_argument("--disk",
                   help="whole disk identity to validate before writing")
    p.add_argument("--allow-disk-image", action="store_true",
                   help="explicitly allow a regular-file host-test image")
    p.add_argument("--part", required=True, help=".part file to write")
    p.set_defaults(func=_cmd_write_part)
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        return args.func(args)
    except ValueError as error:
        print("REFUSED: %s" % error, file=sys.stderr)
        return 1
    except OSError as error:
        print("REFUSED: %s" % _os_error_message(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
