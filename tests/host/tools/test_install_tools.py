#!/usr/bin/env python3
"""test_install_tools.py -- the install lane's library, on synthetic disks.

Everything here is host-side and device-free (§14.5 `tested`): the `0xDF`
state carving, the `DNB1` bank and empty `DNIX` bytes, `device.json`, the
`.part` origins and the sector-`0x4000` write are held to literal offsets
and to the reference builders in `tools/qemu/den_ipod_qemu.py`, against
throwaway disk images in a temp directory. No `diskutil`, no root, and no
real disk is touched.

Run: make -f mk/tools.mk tools-test
"""

import contextlib
import hashlib
import io
import json
import os
import plistlib
import py_compile
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
INSTALL = os.path.join(ROOT, "tools", "install")
sys.path.insert(0, INSTALL)
sys.path.insert(0, os.path.join(ROOT, "tools", "qemu"))
sys.path.insert(0, os.path.join(ROOT, "tools", "image"))

import den_apple_monitor    # noqa: E402
import den_fw_pack          # noqa: E402
import den_install_lib as lib  # noqa: E402
import den_ipod_qemu as ref_qemu  # noqa: E402

SECTOR = 512
RECORDS_SECTOR = 16384
RECORDS_OFFSET = RECORDS_SECTOR * SECTOR
STATE_SECTORS = 131072
MIN_BOOT_SECTORS = 262144


def u16(block, at):
    return struct.unpack_from("<H", block, at)[0]


def u32(block, at):
    return struct.unpack_from("<I", block, at)[0]


def u64(block, at):
    return struct.unpack_from("<Q", block, at)[0]


def make_mbr(entries):
    """A 512-byte MBR from {index: (type, lba_start, lba_count)}."""
    mbr = bytearray(SECTOR)
    for index, (ptype, start, count) in entries.items():
        at = 446 + index * 16
        mbr[at + 1:at + 4] = b"\xfe\xff\xff"
        mbr[at + 4] = ptype
        mbr[at + 5:at + 8] = b"\xfe\xff\xff"
        struct.pack_into("<I", mbr, at + 8, start)
        struct.pack_into("<I", mbr, at + 12, count)
    mbr[510] = 0x55
    mbr[511] = 0xAA
    return bytes(mbr)


def entry_of(mbr, index):
    at = 446 + index * 16
    return {
        "status": mbr[at],
        "chs1": bytes(mbr[at + 1:at + 4]),
        "type": mbr[at + 4],
        "chs2": bytes(mbr[at + 5:at + 8]),
        "start": u32(mbr, at + 8),
        "count": u32(mbr, at + 12),
        "raw": bytes(mbr[at:at + 16]),
    }


def plist_bytes(**facts):
    return plistlib.dumps(facts)


class TemporaryDirectoryCase(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.mkdtemp(prefix="den-install-test.")
        self.addCleanup(shutil.rmtree, self.directory)

    def path(self, name):
        return os.path.join(self.directory, name)

    def write(self, name, data):
        path = self.path(name)
        with open(path, "wb") as handle:
            handle.write(data)
        return path

    def make_disk_image(self, name, mbr, total_sectors):
        path = self.path(name)
        with open(path, "wb") as handle:
            handle.truncate(total_sectors * SECTOR)
            handle.seek(0)
            handle.write(mbr)
        return path


class CrcAndBuilders(TemporaryDirectoryCase):
    def test_crc32c_matches_the_reference_implementations(self):
        self.assertEqual(0xE3069283, lib.crc32c(b"123456789"))
        for payload in (b"", b"\x00" * 512, bytes(range(256)),
                        b"DenPod" * 1000):
            self.assertEqual(ref_qemu.crc32c(payload), lib.crc32c(payload))
            self.assertEqual(den_fw_pack.crc32c(payload), lib.crc32c(payload))

    def test_state_bank_sector_is_a_full_empty_dnb1_sector(self):
        sector = lib.make_state_bank_sector()
        self.assertEqual(512, len(sector))
        self.assertEqual(b"DNB1", sector[0:4])
        self.assertEqual(1, u16(sector, 4))        # version
        self.assertEqual(0, u16(sector, 6))        # reserved
        self.assertEqual(1, u32(sector, 8))        # bank 0 sequence
        self.assertEqual(512, u32(sector, 12))     # used = header sector
        self.assertEqual(lib.crc32c(sector[:16]), u32(sector, 16))
        self.assertEqual(bytes(492), sector[20:])  # the clean end
        # the reference builder: same 20-byte header, sector-padded here
        self.assertEqual(ref_qemu.state_bank_header(), sector[:20])
        bank1 = lib.make_state_bank_sector(sequence=0)
        self.assertEqual(ref_qemu.state_bank_header(sequence=0), bank1[:20])
        self.assertEqual(0, u32(bank1, 8))
        self.assertEqual(lib.crc32c(bank1[:16]), u32(bank1, 16))

    def test_empty_index_matches_the_reference_builder(self):
        index = lib.make_empty_index_bytes()
        self.assertEqual(ref_qemu.index_bytes(), index)
        self.assertEqual(728, len(index))
        self.assertEqual(0x58494E44, u32(index, 0))    # "DNIX"
        self.assertEqual(1, u16(index, 4))             # version
        self.assertEqual(512, u16(index, 6))           # header bytes
        self.assertEqual(4096, u32(index, 8))          # page bytes
        self.assertEqual(12, u32(index, 12))           # page shift
        self.assertEqual(64, u32(index, 16))           # record bytes
        self.assertEqual(0, u32(index, 20))            # records
        self.assertEqual(728, u64(index, 24))          # records offset
        self.assertEqual(728, u64(index, 32))          # text offset
        self.assertEqual(728, u64(index, 40))          # orders offset
        self.assertEqual(512, u64(index, 48))          # anchors offset
        self.assertEqual(728, u64(index, 56))          # seek index offset
        self.assertEqual(728, u64(index, 64))          # seek data offset
        self.assertEqual(0, u32(index, 72))            # seek entries
        self.assertEqual(0, u32(index, 76))            # flags
        self.assertEqual(216, u64(index, 104))         # anchors bytes (27*8)
        self.assertEqual(bytes(216), index[512:728])   # zero anchors

    def test_device_json_matches_devicejsonfile_schema(self):
        data = lib.make_device_json_bytes("DenPod")
        decoded = json.loads(data.decode("utf-8"))
        self.assertEqual({
            "name": "DenPod",
            "version": "0.2.0",
            "bootloader": "0.2.0",
            "bootloaderVersion": "0.2.0",
            "board": 1,
            "boardID": 1,
        }, decoded)
        self.assertIsInstance(decoded["board"], int)
        self.assertNotIsInstance(decoded["board"], bool)
        custom = json.loads(lib.make_device_json_bytes(
            "DEANDRO'S IPOD", version="0.2.1", bootloader="1.4.0",
            board_id=0x36470001).decode("utf-8"))
        self.assertEqual("DEANDRO'S IPOD", custom["name"])
        self.assertEqual("0.2.1", custom["version"])
        self.assertEqual("1.4.0", custom["bootloader"])
        self.assertEqual("1.4.0", custom["bootloaderVersion"])
        self.assertEqual(0x36470001, custom["board"])
        self.assertEqual(0x36470001, custom["boardID"])
        self.assertNotIn("failureCode", custom)

    def test_normalize_disk_id(self):
        for given in ("disk4", "/dev/disk4", "/dev/rdisk4", "rdisk4"):
            self.assertEqual("disk4", lib.normalize_disk_id(given))
        self.assertEqual("disk12", lib.normalize_disk_id("/dev/rdisk12"))
        for bad in ("", "disk", "disk4s1", "/dev/disk4s1", "/tmp/disk4",
                    "disk-1", "4", "sd0"):
            with self.assertRaises(ValueError, msg=bad):
                lib.normalize_disk_id(bad)


class PatchMbrAddState(TemporaryDirectoryCase):
    def test_free_space_style_mbr_gains_a_df_entry_before_hfs(self):
        # diskutil "Free Space" shape: entry 0 = 0xAF, entries 1..3 zero.
        hfs_start = 500000
        mbr = make_mbr({0: (0xAF, hfs_start, 1000000)})
        patched, start, count = lib.patch_mbr_add_state(mbr)
        expected_start = ((hfs_start - STATE_SECTORS) // 8) * 8
        self.assertEqual((expected_start, STATE_SECTORS), (start, count))
        self.assertEqual(b"\x55\xaa", patched[510:512])
        self.assertEqual(entry_of(mbr, 0), entry_of(patched, 0))
        state = entry_of(patched, 1)
        self.assertEqual(0x00, state["status"])
        self.assertEqual(b"\xfe\xff\xff", state["chs1"])
        self.assertEqual(0xDF, state["type"])
        self.assertEqual(b"\xfe\xff\xff", state["chs2"])
        self.assertEqual(expected_start, state["start"])
        self.assertEqual(STATE_SECTORS, state["count"])
        self.assertEqual(hfs_start, state["start"] + state["count"])
        self.assertEqual(bytes(16), entry_of(patched, 2)["raw"])
        self.assertEqual(bytes(16), entry_of(patched, 3)["raw"])
        # the unaligned case rounds the start down to a 4 KiB boundary
        odd = make_mbr({0: (0xAF, hfs_start + 1, 1000000)})
        _, odd_start, _ = lib.patch_mbr_add_state(odd)
        self.assertEqual(0, odd_start % 8)
        self.assertLessEqual(odd_start + STATE_SECTORS, hfs_start + 1)

    def test_exactly_192_mib_of_gap_is_enough(self):
        hfs_start = MIN_BOOT_SECTORS + STATE_SECTORS
        mbr = make_mbr({0: (0xAF, hfs_start, 100000)})
        _, start, _ = lib.patch_mbr_add_state(mbr)
        self.assertEqual(MIN_BOOT_SECTORS, start)

    def test_existing_df_entry_is_kept_unchanged(self):
        mbr = make_mbr({0: (0xAF, 600000, 100000),
                        1: (0xDF, 400000, 140000)})
        patched, start, count = lib.patch_mbr_add_state(mbr)
        self.assertEqual(mbr, patched)
        self.assertEqual((400000, 140000), (start, count))

    def test_refuses_a_gap_smaller_than_192_mib(self):
        mbr = make_mbr({0: (0xAF, MIN_BOOT_SECTORS + STATE_SECTORS - 8, 1000)})
        with self.assertRaises(ValueError) as caught:
            lib.patch_mbr_add_state(mbr)
        self.assertIn("HFS+", str(caught.exception))

    def test_refuses_invalid_mbrs(self):
        with self.assertRaises(ValueError):
            lib.patch_mbr_add_state(b"\x00" * 511)
        unsigned = bytearray(make_mbr({0: (0xAF, 500000, 1000)}))
        unsigned[510] = 0
        with self.assertRaises(ValueError):
            lib.patch_mbr_add_state(bytes(unsigned))
        with self.assertRaises(ValueError):      # no HFS+ entry at all
            lib.patch_mbr_add_state(make_mbr({0: (0x0B, 2048, 262144)}))
        with self.assertRaises(ValueError):      # zero HFS+ start
            lib.patch_mbr_add_state(make_mbr({0: (0xAF, 0, 1000)}))
        with self.assertRaises(ValueError):      # no free entry
            lib.patch_mbr_add_state(make_mbr({
                0: (0xAF, 500000, 1000), 1: (0x0B, 2048, 1000),
                2: (0x0B, 2048, 1000), 3: (0x0B, 2048, 1000)}))

    def test_refuses_an_existing_df_entry_that_does_not_fit(self):
        cases = [
            make_mbr({0: (0xAF, 600000, 1000), 1: (0xDF, 400000, 1000)}),
            make_mbr({0: (0xAF, 600000, 1000), 1: (0xDF, 1000, STATE_SECTORS)}),
            make_mbr({0: (0xAF, 500000, 1000),
                      1: (0xDF, 400000, STATE_SECTORS + 1)}),
        ]
        for mbr in cases:
            with self.assertRaises(ValueError):
                lib.patch_mbr_add_state(mbr)


class ValidateExternalWholeDisk(TemporaryDirectoryCase):
    def external(self, **overrides):
        facts = {
            "WholeDisk": True,
            "Whole": True,
            "Internal": False,
            "VirtualOrPhysical": "Physical",
            "DeviceIdentifier": "disk4",
            "Size": 123456789012,
            "BlockSize": 512,
        }
        facts.update(overrides)
        return plist_bytes(**facts)

    def test_accepts_an_external_whole_disk(self):
        info = lib.validate_external_whole_disk(
            "/dev/disk4", info_plist=self.external())
        self.assertEqual("disk4", info["disk_id"])
        self.assertEqual("/dev/rdisk4", info["raw_device"])
        self.assertEqual("/dev/disk4", info["block_device"])
        self.assertEqual(123456789012, info["size_bytes"])
        self.assertEqual(512, info["block_size"])

    def test_destructive_identity_requires_a_serial_and_detects_a_swap(self):
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk(
                "disk4", info_plist=self.external(),
                require_stable_identity=True)
        before = lib.validate_external_whole_disk(
            "disk4", info_plist=self.external(DeviceSerial="SERIAL-A"),
            require_stable_identity=True)
        after = lib.validate_external_whole_disk(
            "disk4", info_plist=self.external(DeviceSerial="SERIAL-B"),
            require_stable_identity=True)
        with self.assertRaises(ValueError):
            lib.assert_same_disk_identity(before, after)
        lib.assert_same_disk_identity(before, before)

    def test_accepts_the_whole_spelling_alone(self):
        info = lib.validate_external_whole_disk(
            "disk5", info_plist=plist_bytes(Whole=True, Internal=False,
                                            VirtualOrPhysical="Physical",
                                            Size=10))
        self.assertEqual("disk5", info["disk_id"])
        self.assertEqual(10, info["size_bytes"])

    def test_refuses_disk0_unconditionally(self):
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk("disk0", info_plist=self.external())
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk(
                "/dev/rdisk0", allow_disk_image=True,
                info_plist=self.external(VirtualOrPhysical="Virtual",
                                         Internal=True))

    def test_refuses_internal_disks(self):
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk(
                "disk4", info_plist=self.external(Internal=True))
        # --allow-disk-image admits a virtual image, not a physical internal
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk(
                "disk4", allow_disk_image=True,
                info_plist=self.external(Internal=True))

    def test_refuses_partitions(self):
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk(
                "disk4", info_plist=self.external(WholeDisk=False, Whole=False))
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk(
                "disk4", info_plist=plist_bytes(Internal=False))

    def test_virtual_disks_need_allow_disk_image(self):
        virtual = self.external(VirtualOrPhysical="Virtual")
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk("disk4", info_plist=virtual)
        flagged = self.external(Virtual=True)
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk("disk4", info_plist=flagged)
        accepted = lib.validate_external_whole_disk(
            "disk4", allow_disk_image=True, info_plist=virtual)
        self.assertEqual("disk4", accepted["disk_id"])
        # an internal-looking virtual image (a hosted disk file) is the case
        # --allow-disk-image exists for
        image = self.external(VirtualOrPhysical="Virtual", Internal=True)
        accepted = lib.validate_external_whole_disk(
            "disk9", allow_disk_image=True, info_plist=image)
        self.assertEqual("/dev/rdisk9", accepted["raw_device"])

    def test_refuses_a_slice_identifier(self):
        with self.assertRaises(ValueError):
            lib.validate_external_whole_disk("disk4s1",
                                             info_plist=self.external())


class PartOrigin(TemporaryDirectoryCase):
    def records_part(self, size=8192):
        data = bytearray((i % 251) for i in range(size))
        data[0:8] = b"DENPBOOT"
        return bytes(data)

    def partition_part(self, payload_size=8192):
        data = bytearray(RECORDS_OFFSET + payload_size)
        for i in range(payload_size):
            data[RECORDS_OFFSET + i] = i % 251
        data[RECORDS_OFFSET:RECORDS_OFFSET + 8] = b"DENPBOOT"
        return bytes(data)

    def test_detects_both_origins_from_bytes_and_from_a_file(self):
        records = self.records_part()
        self.assertEqual(("records", 0, len(records)),
                         lib.detect_part_origin(records))
        partition = self.partition_part()
        self.assertEqual(("partition", RECORDS_OFFSET, 8192),
                         lib.detect_part_origin(partition))
        for name, payload, expected in (
                ("r.part", records, ("records", 0, len(records))),
                ("p.part", partition, ("partition", RECORDS_OFFSET, 8192))):
            path = self.write(name, payload)
            self.assertEqual(expected, lib.detect_part_origin(path))
            with open(path, "rb") as handle:
                self.assertEqual(expected, lib.detect_part_origin(handle))

    def test_detect_refuses_a_file_with_neither_magic(self):
        with self.assertRaises(ValueError) as caught:
            lib.detect_part_origin(b"\x00" * 9000000)
        self.assertIn("DENPBOOT", str(caught.exception))
        with self.assertRaises(ValueError):
            lib.detect_part_origin(b"short")

    def test_inspect_part_reports_the_origin_and_target_sector(self):
        path = self.write("fw.part", self.partition_part())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(0, lib.main(["inspect-part", "--part", path]))
        text = out.getvalue()
        self.assertIn("origin: partition", text)
        self.assertIn("payload offset: %d" % RECORDS_OFFSET, text)
        self.assertIn("payload size: 8192", text)
        self.assertIn("target sector: 16384", text)


class WritePart(TemporaryDirectoryCase):
    def records_part(self, size=8192):
        data = bytearray((i % 251) for i in range(size))
        data[0:8] = b"DENPBOOT"
        return bytes(data)

    def partition_part(self, payload_size=8192):
        data = bytearray(RECORDS_OFFSET + payload_size)
        for i in range(payload_size):
            data[RECORDS_OFFSET + i] = i % 251
        data[RECORDS_OFFSET:RECORDS_OFFSET + 8] = b"DENPBOOT"
        return bytes(data)

    def disk(self, name, entries):
        mbr = make_mbr(entries)
        total = max(start + count for _, start, count in entries.values())
        total = max(total, RECORDS_SECTOR + 4096)
        path = self.make_disk_image(name, mbr, total)
        with open(path, "r+b") as handle:  # a sentinel before the boot area
            handle.seek(100 * SECTOR)
            handle.write(b"SENTINEL" * 8)
        return path, mbr

    def read_at(self, path, offset, length):
        with open(path, "rb") as handle:
            handle.seek(offset)
            return handle.read(length)

    def test_writes_a_records_payload_at_sector_16384(self):
        disk, mbr = self.disk("disk.img", {0: (0xAF, 50000, 20000),
                                           1: (0xDF, 30000, 5000)})
        part = self.write("fw.part", self.records_part())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                      "--allow-disk-image"])
        self.assertEqual(0, code, out.getvalue())
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR),
                         "sector 0 (the MBR) is never modified")
        self.assertEqual(b"SENTINEL" * 8, self.read_at(disk, 100 * SECTOR, 64))
        self.assertEqual(bytes(512),
                         self.read_at(disk, (RECORDS_SECTOR - 1) * SECTOR, 512))
        self.assertEqual(self.records_part(),
                         self.read_at(disk, RECORDS_OFFSET, 8192))
        self.assertEqual(b"DENPBOOT", self.read_at(disk, RECORDS_OFFSET, 8))

    def test_writes_a_partition_payload_skipping_the_sparse_front(self):
        disk, mbr = self.disk("disk.img", {0: (0xAF, 50000, 20000)})
        whole = self.partition_part()
        part = self.write("fw.part", whole)
        with contextlib.redirect_stdout(io.StringIO()):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                      "--allow-disk-image"])
        self.assertEqual(0, code)
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))
        self.assertEqual(whole[RECORDS_OFFSET:],
                         self.read_at(disk, RECORDS_OFFSET, 8192))

    def test_refuses_a_payload_that_would_overlap_a_partition(self):
        payload = self.records_part(size=16384)
        part = self.write("fw.part", payload)
        layouts = [
            {0: (0xAF, 16400, 5000)},                              # HFS+ at 16400
            {0: (0xAF, 50000, 5000), 1: (0xDF, 16400, 5000)},      # 0xDF at 16400
            {0: (0xAF, 50000, 5000), 1: (0x0B, 16400, 5000)},      # other type
            {0: (0xAF, 50000, 5000), 1: (0xAF, 16400, 5000)},      # second AF
        ]
        for number, entries in enumerate(layouts):
            disk, mbr = self.disk("disk%d.img" % number, entries)
            err = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(err):
                code = lib.main(["write-part", "--target", disk,
                                 "--part", part, "--allow-disk-image"])
            self.assertEqual(1, code)
            self.assertIn("overlap", err.getvalue())
            self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))
            self.assertEqual(bytes(8), self.read_at(disk, RECORDS_OFFSET, 8),
                             "a refusal writes nothing")

    def apple_disk(self, name, start, count, total_sectors, sign=False):
        """A disk whose MBR words are 4 KiB units, Apple-style (§9.2)."""
        mbr = make_mbr({0: (0xAF, start, count)})
        path = self.make_disk_image(name, mbr, total_sectors)
        if sign:
            with open(path, "r+b") as handle:
                handle.seek(start * 4096 + 1024)
                handle.write(b"H+")          # the HFS+ volume header signature
        return path, mbr

    def test_apple_4kib_units_fit_where_512_looks_small(self):
        # start * 4096 clears the payload while start * 512 is far below
        # RECORDS_OFFSET: the old 512-only check refused this table.
        start, count = 2064, 1000
        self.assertGreaterEqual(start * 4096, RECORDS_OFFSET + 8192)
        self.assertLess(start * 512, RECORDS_OFFSET + 8192)
        disk, mbr = self.apple_disk("apple.img", start, count, 30000,
                                    sign=True)
        part = self.write("fw.part", self.records_part())
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                      "--allow-disk-image"])
        self.assertEqual(0, code, err.getvalue())
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))
        self.assertEqual(b"DENPBOOT", self.read_at(disk, RECORDS_OFFSET, 8))
        self.assertEqual(self.records_part(),
                         self.read_at(disk, RECORDS_OFFSET, 8192))

    def test_ambiguous_units_without_a_signature_are_refused(self):
        # Both readings fit and no header validates either one. Size alone
        # cannot choose the Apple reading; the old 4096 fallback is forbidden.
        disk, mbr = self.apple_disk("apple.img", 2064, 1000, 30000)
        part = self.write("fw.part", self.records_part())
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                             "--allow-disk-image"])
        self.assertEqual(1, code)
        self.assertIn("ambiguous", err.getvalue())
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))
        self.assertEqual(bytes(8), self.read_at(disk, RECORDS_OFFSET, 8))

    def test_genuine_overlap_under_both_units_still_refused(self):
        # 1024 * 4096 is still below the payload's end, and this disk's size
        # fits only the 512-byte span, confirming the 512-byte reading: the
        # refusal for a genuine overlap is unchanged.
        disk, mbr = self.disk("disk.img", {0: (0xAF, 1024, 5000)})
        part = self.write("fw.part", self.records_part())
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                      "--allow-disk-image"])
        self.assertEqual(1, code)
        self.assertIn("overlap", err.getvalue())
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))

    @unittest.skipIf(hasattr(os, "geteuid") and os.geteuid() == 0,
                     "root ignores file mode bits")
    def test_permission_denied_names_service_mode_unlock(self):
        disk, _ = self.disk("disk.img", {0: (0xAF, 50000, 20000)})
        part = self.write("fw.part", self.records_part())
        os.chmod(disk, 0o444)
        self.addCleanup(os.chmod, disk, 0o644)
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                      "--allow-disk-image"])
        self.assertEqual(1, code)
        text = err.getvalue()
        self.assertIn("Service Mode unlock", text)
        self.assertIn("0xE0", text)
        self.assertIn("Sync Mode", text)

    def test_refuses_a_target_without_an_mbr(self):
        disk = self.path("disk.img")
        with open(disk, "wb") as handle:
            handle.truncate((RECORDS_SECTOR + 4096) * SECTOR)
        part = self.write("fw.part", self.records_part())
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                      "--allow-disk-image"])
        self.assertEqual(1, code)

    def test_direct_write_requires_explicit_disk_image_allowance(self):
        disk, mbr = self.disk("disk.img", {0: (0xAF, 50000, 20000)})
        part = self.write("fw.part", self.records_part())
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part])
        self.assertEqual(1, code)
        self.assertIn("--allow-disk-image", err.getvalue())
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))
        self.assertEqual(bytes(8), self.read_at(disk, RECORDS_OFFSET, 8))

    def test_a_past_drive_entry_disqualifies_the_whole_reading(self):
        mbr = make_mbr({0: (0xAF, 1000, 100),
                        1: (0x0B, 19000, 100000)})
        disk = self.make_disk_image("past.img", mbr, 20000)
        with open(disk, "r+b") as handle:
            handle.seek(1000 * SECTOR + 1024)
            handle.write(b"H+")
        part = self.write("fw.part", self.records_part())
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                             "--allow-disk-image"])
        self.assertEqual(1, code)
        self.assertIn("neither reading fits", err.getvalue())
        self.assertEqual(bytes(8), self.read_at(disk, RECORDS_OFFSET, 8))

    def test_full_readback_rejects_mid_payload_corruption(self):
        disk, _ = self.disk("disk.img", {0: (0xAF, 50000, 20000)})
        part = self.write("fw.part", self.records_part())
        real_read = lib._read_exact_at

        def corrupt_payload(handle, offset, length, *, raw):
            data = real_read(handle, offset, length, raw=raw)
            if offset == RECORDS_OFFSET and length == 4096:
                changed = bytearray(data)
                changed[100] ^= 0xFF       # DENPBOOT itself remains intact
                return bytes(changed)
            return data

        err = io.StringIO()
        with mock.patch.object(lib, "_read_exact_at", side_effect=corrupt_payload), \
                contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                             "--allow-disk-image"])
        self.assertEqual(1, code)
        self.assertIn("SHA-256", err.getvalue())

    def test_fsync_failure_is_not_reported_as_a_durable_write(self):
        disk, _ = self.disk("disk.img", {0: (0xAF, 50000, 20000)})
        part = self.write("fw.part", self.records_part())
        err = io.StringIO()
        with mock.patch.object(lib.os, "fsync",
                               side_effect=OSError("injected fsync failure")), \
                contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                             "--allow-disk-image"])
        self.assertEqual(1, code)
        self.assertIn("not verified as durable", err.getvalue())
        self.assertIn("injected fsync failure", err.getvalue())

    def test_identity_swap_after_validation_is_refused_before_writing(self):
        entries = {0: (0xAF, 50000, 20000)}
        disk, _ = self.disk("first.img", entries)
        other, _ = self.disk("other.img", entries)
        with open(other, "r+b") as handle:
            handle.seek(100 * SECTOR)
            handle.write(b"OTHER-DISK" * 8)
        part = self.write("fw.part", self.records_part())
        real_check = lib._check_part_fits_before_first_partition

        def swap_after_check(*args, **kwargs):
            result = real_check(*args, **kwargs)
            os.replace(other, disk)
            return result

        err = io.StringIO()
        with open(disk, "rb") as original, \
                mock.patch.object(lib, "_check_part_fits_before_first_partition",
                                  side_effect=swap_after_check), \
                contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            code = lib.main(["write-part", "--target", disk, "--part", part,
                             "--allow-disk-image"])
            self.assertEqual(1, code)
            self.assertIn("identity changed", err.getvalue())
            original.seek(RECORDS_OFFSET)
            self.assertEqual(bytes(8), original.read(8))

    def test_raw_short_read_never_zero_fills_a_write_block(self):
        class ShortHandle:
            def __init__(self):
                self.data = bytes(128)
                self.position = 0
                self.writes = []

            def seek(self, offset):
                self.position = offset

            def read(self, length):
                end = min(len(self.data), self.position + min(length, 8))
                chunk = self.data[self.position:end]
                self.position = end
                return chunk

            def write(self, data):
                self.writes.append(bytes(data))
                return len(data)

        with self.assertRaises(OSError):
            lib._read_exact_at(ShortHandle(), 0, 512, raw=True)
        handle = ShortHandle()
        with self.assertRaises(OSError):
            lib._write_at(handle, 0, bytes(512), raw=True)
        self.assertEqual([], handle.writes)


class PatchStateCli(TemporaryDirectoryCase):
    def free_space_disk(self, name="disk.img"):
        hfs_start = MIN_BOOT_SECTORS + STATE_SECTORS
        mbr = make_mbr({0: (0xAF, hfs_start, 100000)})
        path = self.make_disk_image(name, mbr, hfs_start + 100000)
        return path, mbr, hfs_start

    def read_at(self, path, offset, length):
        with open(path, "rb") as handle:
            handle.seek(offset)
            return handle.read(length)

    def test_dry_run_writes_nothing(self):
        disk, mbr, _ = self.free_space_disk()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = lib.main(["patch-state", "--target", disk, "--dry-run",
                      "--allow-disk-image"])
        self.assertEqual(0, code, out.getvalue())
        self.assertEqual(mbr, self.read_at(disk, 0, SECTOR))

    def test_patch_state_types_df_and_writes_both_banks(self):
        disk, _, hfs_start = self.free_space_disk()
        with contextlib.redirect_stdout(io.StringIO()):
            code = lib.main(["patch-state", "--target", disk, "--allow-disk-image"])
        self.assertEqual(0, code)
        mbr = self.read_at(disk, 0, SECTOR)
        state = entry_of(mbr, 1)
        self.assertEqual(0xDF, state["type"])
        self.assertEqual(MIN_BOOT_SECTORS, state["start"])
        self.assertEqual(STATE_SECTORS, state["count"])
        self.assertEqual(hfs_start, state["start"] + state["count"])
        bank0 = self.read_at(disk, state["start"] * SECTOR, SECTOR)
        bank1 = self.read_at(disk, (state["start"] + 65536) * SECTOR, SECTOR)
        self.assertEqual(lib.make_state_bank_sector(sequence=1), bank0)
        self.assertEqual(lib.make_state_bank_sector(sequence=0), bank1)


class WriteBootstrap(TemporaryDirectoryCase):
    def test_writes_the_index_and_device_json(self):
        mount = self.path("vol")
        os.makedirs(mount)
        with contextlib.redirect_stdout(io.StringIO()):
            code = lib.main(["write-bootstrap", "--mount", mount,
                             "--name", "DenPod"])
        self.assertEqual(0, code)
        with open(os.path.join(mount, "denpod-index"), "rb") as handle:
            self.assertEqual(lib.make_empty_index_bytes(), handle.read())
        marker = os.path.join(mount, ".denpod")
        self.assertTrue(os.path.isdir(marker))
        with open(os.path.join(marker, "device.json"), "rb") as handle:
            decoded = json.loads(handle.read().decode("utf-8"))
        self.assertEqual("DenPod", decoded["name"])
        self.assertEqual("0.2.0", decoded["version"])
        self.assertEqual(1, decoded["boardID"])

    def test_an_existing_index_survives_unless_forced(self):
        mount = self.path("vol")
        os.makedirs(mount)
        index = os.path.join(mount, "denpod-index")
        with open(index, "wb") as handle:
            handle.write(b"SENTINEL")
        with contextlib.redirect_stdout(io.StringIO()):
            lib.main(["write-bootstrap", "--mount", mount, "--name", "DenPod"])
        with open(index, "rb") as handle:
            self.assertEqual(b"SENTINEL", handle.read())
        with contextlib.redirect_stdout(io.StringIO()):
            lib.main(["write-bootstrap", "--mount", mount, "--name", "DenPod",
                      "--force"])
        with open(index, "rb") as handle:
            self.assertEqual(lib.make_empty_index_bytes(), handle.read())


def realistic_diskutil_layout(whole_disk, partitions):
    """The shape macOS actually prints for `diskutil list -plist /dev/diskN`.

    Mirrors the companion's RepairTargetResolverTests realisticPlistData:
    `WholeDisks` (and `AllDisks`) hold the identifier as a plain string,
    and `AllDisksAndPartitions` holds one dictionary per whole disk whose
    nested `Partitions` array carries the slice dictionaries with their
    Content, Size and MountPoint keys alongside DeviceIdentifier.
    """
    entries = []
    for content, identifier in partitions:
        entry = {"Content": content, "DeviceIdentifier": identifier,
                 "Size": 1234567}
        if identifier != whole_disk:
            entry["MountPoint"] = "/Volumes/DenPod"
        entries.append(entry)
    whole_entry = {
        "Content": "FDisk_partition_scheme",
        "DeviceIdentifier": whole_disk,
        "Partitions": entries,
        "Volumes": [identifier for _, identifier in partitions],
        "Size": 9876543,
    }
    return {
        "AllDisks": [whole_disk],
        "AllDisksAndPartitions": [whole_entry],
        "WholeDisks": [whole_disk],
    }


class VerifiedBackups(TemporaryDirectoryCase):
    def test_disk_layout_requires_the_exact_whole_disk_identifier(self):
        layout = realistic_diskutil_layout("disk4", [("Apple_HFS", "disk4s1")])
        expected = layout["AllDisksAndPartitions"][0]["Partitions"]
        self.assertEqual(expected, lib._disk_partitions("disk4", layout))
        for malformed in (
                # the entry describes a different whole disk
                realistic_diskutil_layout(
                    "disk5", [("Apple_HFS", "disk5s1")]),
                # described on disk, but not listed as a *whole* disk
                {"AllDisksAndPartitions":
                     layout["AllDisksAndPartitions"],
                 "WholeDisks": ["disk5"]},
                # listed as a whole disk, but no entry describes it
                {"WholeDisks": ["disk4"], "AllDisksAndPartitions": []},
                # no WholeDisks array at all
                {"AllDisksAndPartitions":
                     layout["AllDisksAndPartitions"]},
                # no AllDisksAndPartitions array at all
                {"WholeDisks": ["disk4"]},
                # the whole-disk entry carries no partition array
                {"WholeDisks": ["disk4"], "AllDisksAndPartitions": [
                    {"DeviceIdentifier": "disk4"}]},
                # the old synthetic shape -- dictionaries inside WholeDisks --
                # is not a shape diskutil ever prints and stays refused
                {"WholeDisks": [{"DeviceIdentifier": "disk4",
                                 "Partitions": expected}]}):
            with self.assertRaises(ValueError):
                lib._disk_partitions("disk4", malformed)

    def test_a_slice_identifier_is_refused_before_the_plist_is_read(self):
        with self.assertRaises(ValueError):
            lib._disk_partitions(
                "disk4s1",
                realistic_diskutil_layout("disk4", [("Apple_HFS", "disk4s1")]))

    def test_the_real_diskutil_plist_bytes_are_accepted(self):
        """The parser takes diskutil's XML plist bytes, not only dicts."""
        layout = realistic_diskutil_layout(
            "disk7", [("Windows_FAT_32", "disk7s1"),
                      ("Apple_HFS", "disk7s2")])
        blob = plistlib.dumps(layout, fmt=plistlib.FMT_XML)
        partitions = lib._disk_partitions("/dev/disk7", blob)
        self.assertEqual(["disk7s1", "disk7s2"],
                         [p["DeviceIdentifier"] for p in partitions])
        self.assertEqual("/Volumes/DenPod", partitions[0]["MountPoint"])
        # Bare, /dev/ and /dev/rdisk identifiers all normalize to disk7.
        self.assertEqual(partitions, lib._disk_partitions("disk7", layout))
        self.assertEqual(partitions,
                         lib._disk_partitions("/dev/rdisk7", blob))

    def test_raw_backup_requires_exact_size_and_sha256(self):
        payload = bytes(range(256)) * 8193 + b"tail"
        source = self.write("source.img", payload)
        backup = self.write("backup.img", payload)
        result = lib.verify_raw_backup(source, backup, len(payload))
        self.assertEqual(len(payload), result["size_bytes"])
        self.assertEqual(hashlib.sha256(payload).hexdigest(), result["sha256"])

        wrong_size = self.write("wrong-size.img", payload[:-1])
        with self.assertRaises(ValueError):
            lib.verify_raw_backup(source, wrong_size, len(payload))
        corrupted = self.write("corrupted.img",
                               payload[:100] + b"X" + payload[101:])
        with self.assertRaises(ValueError):
            lib.verify_raw_backup(source, corrupted, len(payload))

    def file_pair(self):
        mount = self.path("mount")
        backup = self.path("backup")
        os.makedirs(os.path.join(mount, "Albums"))
        with open(os.path.join(mount, "root.txt"), "wb") as handle:
            handle.write(b"root")
        with open(os.path.join(mount, "Albums", "track.flac"), "wb") as handle:
            handle.write(b"FLAC" * 1000)
        os.makedirs(os.path.join(backup, "files"))
        shutil.copytree(mount, os.path.join(backup, "files"),
                        dirs_exist_ok=True)
        with open(os.path.join(backup, "diskutil-info.txt"), "wb") as handle:
            handle.write(b"diskutil facts")
        mbr = bytes((index % 251 for index in range(SECTOR)))
        source_mbr = self.write("source-mbr.bin", mbr)
        with open(os.path.join(backup, "mbr-sector0.bin"), "wb") as handle:
            handle.write(mbr)
        return mount, backup, source_mbr

    def test_single_slice_file_backup_and_mbr_verify(self):
        mount, backup, source_mbr = self.file_pair()
        partitions = [{"DeviceIdentifier": "disk4s1", "MountPoint": mount}]
        result = lib.verify_file_backup(mount, backup, partitions)
        self.assertEqual(2, result["files"])
        self.assertEqual(1, result["directories"])
        digest = lib.verify_mbr_backup(
            source_mbr, os.path.join(backup, "mbr-sector0.bin"))
        self.assertEqual(hashlib.sha256(self.read_bytes(source_mbr)).hexdigest(),
                         digest)

    def read_bytes(self, path):
        with open(path, "rb") as handle:
            return handle.read()

    def test_multi_slice_missing_extra_and_changed_files_are_refused(self):
        mount, backup, _ = self.file_pair()
        partitions = [{"DeviceIdentifier": "disk4s1", "MountPoint": mount}]
        with self.assertRaises(ValueError):
            lib.verify_file_backup(mount, backup, partitions * 2)

        target = os.path.join(backup, "files", "root.txt")
        with open(target, "wb") as handle:
            handle.write(b"changed")
        with self.assertRaises(ValueError):
            lib.verify_file_backup(mount, backup, partitions)
        with open(target, "wb") as handle:
            handle.write(b"root")
        with open(os.path.join(backup, "files", "extra"), "wb") as handle:
            handle.write(b"extra")
        with self.assertRaises(ValueError):
            lib.verify_file_backup(mount, backup, partitions)

    def test_symlink_and_mbr_mismatch_are_refused(self):
        mount, backup, source_mbr = self.file_pair()
        partitions = [{"DeviceIdentifier": "disk4s1", "MountPoint": mount}]
        os.symlink("root.txt", os.path.join(mount, "link"))
        with self.assertRaises(ValueError):
            lib.verify_file_backup(mount, backup, partitions)
        with open(os.path.join(backup, "mbr-sector0.bin"), "r+b") as handle:
            handle.seek(20)
            handle.write(b"X")
        with self.assertRaises(ValueError):
            lib.verify_mbr_backup(
                source_mbr, os.path.join(backup, "mbr-sector0.bin"))


class ScriptsAndMonitor(TemporaryDirectoryCase):
    def read_install(self, name):
        with open(os.path.join(INSTALL, name), "r", encoding="utf-8") as handle:
            return handle.read()

    def test_python_files_compile(self):
        for name in ("den_install_lib.py", "den_apple_monitor.py"):
            cfile = self.path(name + ".pyc")
            py_compile.compile(os.path.join(INSTALL, name), cfile=cfile,
                               doraise=True)
            self.assertTrue(os.path.isfile(cfile))

    @unittest.skipUnless(shutil.which("bash"), "bash is not available")
    def test_shell_scripts_parse(self):
        for name in ("den_partition_ipod.sh", "den_install_firmware.sh"):
            result = subprocess.run(
                ["bash", "-n", os.path.join(INSTALL, name)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            self.assertEqual(0, result.returncode, result.stdout)

    def test_scripts_are_executable(self):
        for name in ("den_partition_ipod.sh", "den_install_firmware.sh",
                     "den_apple_monitor.py"):
            path = os.path.join(INSTALL, name)
            self.assertTrue(os.access(path, os.X_OK), name)

    def test_monitor_watches_the_donor_helpers(self):
        self.assertEqual({
            "AMPDevicesAgent",
            "AMPDeviceDiscoveryAgent",
            "com.apple.amp.devicesui",
            "iTunesHelper",
        }, den_apple_monitor.NAMES)
        self.assertIsInstance(den_apple_monitor.processes(), dict)

    def test_shell_scripts_carry_the_specified_commands(self):
        partition = self.read_install("den_partition_ipod.sh")
        self.assertIn('diskutil partitionDisk "/dev/$DISK" MBR "Free Space" '
                      'DENBOOT 135M "Free Space" DENSTATE 68M JHFS+ '
                      '"$VOL_NAME" R', partition)
        self.assertIn('diskutil list external physical', partition)
        self.assertIn('check-disk --disk "$DISK"', partition)
        self.assertIn('diskutil unmountDisk force "/dev/$DISK"', partition)
        self.assertIn('dd if="/dev/$DISK" of="$BACKUP_DIR/mbr-sector0.bin" '
                      'bs=512 count=1', partition)
        self.assertIn('sudo dd if="/dev/r$DISK" of="$RAW_BACKUP_TMP" bs=4m',
                      partition)
        self.assertIn('verify-raw-backup --image "$RAW_BACKUP_TMP"', partition)
        self.assertIn('verify-file-backup --mount "$MOUNT_POINT"', partition)
        self.assertIn('revalidate_disk\ndiskutil partitionDisk', partition)
        self.assertIn('patch-state --target "/dev/r$DISK"', partition)
        self.assertIn('diskutil mount "${DISK}s1"', partition)
        self.assertIn('write-bootstrap --mount "$MOUNT_POINT" '
                      '--name "$VOL_NAME"', partition)

        firmware = self.read_install("den_install_firmware.sh")
        self.assertIn('build/release/firmware-ipod6g-dev.part', firmware)
        self.assertIn('build/firmware/firmware-ipod6g-dev.part', firmware)
        self.assertIn('check-disk --disk "$DISK"', firmware)
        self.assertIn('inspect-part --part "$PART_FILE"', firmware)
        self.assertIn('diskutil unmountDisk force "/dev/$DISK"', firmware)
        self.assertIn('revalidate_disk\ndiskutil unmountDisk', firmware)
        self.assertIn('write-part --target "/dev/r$DISK" --part "$PART_FILE"',
                      firmware)
        self.assertIn('diskutil eject "/dev/$DISK"', firmware)

    def test_partition_script_backup_flag_rules(self):
        script = os.path.join(INSTALL, "den_partition_ipod.sh")
        for flag, val in (("--backup", "/path/to/ipod-backup"),
                          ("--raw-backup", "/path/to/ipod-raw.img")):
            res = subprocess.run(
                ["bash", script, "--disk", "disk0", "--no-backup", flag, val],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            self.assertEqual(2, res.returncode, res.stdout)
            self.assertIn("--no-backup cannot be combined", res.stdout)

        # Combining --backup and --raw-backup is accepted (script proceeds to disk0 guard).
        res = subprocess.run(
            ["bash", script, "--disk", "disk0",
             "--backup", "/path/to/ipod-backup",
             "--raw-backup", "/path/to/ipod-raw.img"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertEqual(1, res.returncode, res.stdout)
        self.assertIn("disk0 is the system disk", res.stdout)

    def test_no_personal_machine_paths_in_the_install_lane(self):
        for name in sorted(os.listdir(INSTALL)):
            path = os.path.join(INSTALL, name)
            if not os.path.isfile(path):
                continue
            with open(path, "rb") as handle:
                content = handle.read()
            self.assertNotIn(b"/Users/", content, name)


if __name__ == "__main__":
    unittest.main(verbosity=2)
