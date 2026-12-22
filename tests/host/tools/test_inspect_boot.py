"""Offline inspection never consumes an attempt, including on failed images."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/image"))
import den_fw_pack as fw


class BootInspection(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "card.img"
        self.header = fw.RECORDS_SECTOR * fw.SECTOR
        with self.path.open("wb") as disk:
            disk.seek(self.header)
            disk.write(fw.header_block(1))
            disk.seek(self.header + fw.SEC_STATE0 * fw.SECTOR)
            disk.write(fw.state_block(0, [fw.TRYING, fw.EMPTY], [3, 0], 10, 7))
            disk.write(fw.state_block(0, [fw.FAILED, fw.EMPTY], [3, 0], 11, 11))

    def inspect(self):
        before = hashlib.sha256(self.path.read_bytes()).digest()
        result = subprocess.run([ROOT / "build/tools/den_inspect_boot", self.path],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(hashlib.sha256(self.path.read_bytes()).digest(), before)
        return result.stdout

    def test_failed_image_with_previous_digest_refusal(self):
        report = self.inspect()
        self.assertIn("A=trying/3 B=empty/0 last=digest(7)", report)
        self.assertIn("selected generation=11 active=0 A=failed/3", report)
        self.assertIn("No eligible slot", report)
        self.assertIn("A release verification=magic", report)

    def test_equal_generation_and_second_header(self):
        with self.path.open("r+b") as disk:
            disk.seek(self.header + fw.SEC_STATE1 * fw.SECTOR)
            disk.write(fw.state_block(0, [fw.GOOD, fw.EMPTY], [0, 0], 10))
            disk.seek(2 * self.header)
            disk.write(fw.header_block(1))
        report = self.inspect()
        self.assertIn("selected state", report)
        self.assertIn("272 MiB: 2", report)

    def test_torn_newer_copy_and_failure_log(self):
        def frame(prefix, payload=b""):
            return prefix + struct.pack("<I", fw.crc32c(prefix + payload)) + payload

        with self.path.open("r+b") as disk:
            disk.seek(self.header + fw.SEC_STATE1 * fw.SECTOR + 12)
            disk.write(b"\xff")
            disk.seek(446 + 4)
            disk.write(struct.pack("<B3xII", 0xdf, 32768, 131072))
            disk.seek(510)
            disk.write(b"\x55\xaa")
            disk.seek(32768 * 512)
            disk.write(frame(struct.pack("<4sIII", b"DNB1", 1, 1, 512)))
            disk.seek(32769 * 512)
            disk.write(frame(struct.pack("<4sIII", b"DNS1", 4, 1, 16),
                             struct.pack("<HHIQ", 1, 11, 4, 248)))
            disk.truncate(80 * 1024 * 1024)
        report = self.inspect()
        self.assertIn("selected generation=10", report)
        self.assertIn("failure source=1 code=11 detail=4 context=00000000000000f8", report)


class StateLogEvidence(unittest.TestCase):
    """A state entry whose log no reading opens is evidence, not silence.

    The inspector used to list the candidate readings and say nothing when
    none of them opened: an unread log looked like a clean one. The binary is
    built here from the current sources into a temporary directory, so this
    test cannot pass against a stale prebuilt one.
    """

    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.mkdtemp()
        cls.addClassCleanup(shutil.rmtree, cls.directory, True)
        cls.binary = os.path.join(cls.directory, "den_inspect_boot")
        sources = [
            "tools/image/den_inspect_boot.c",
            "bootloader/den_verify.c",
            "keys/release/den_boot_key.c",
            "shared/services/state/den_records.c",
            "shared/services/state/den_state_log.c",
            "shared/services/state/den_crc32c.c",
            "shared/services/state/den_sha256.c",
            "shared/services/state/den_ed25519.c",
        ]
        command = ([os.environ.get("CC", "cc"), "-std=c99", "-O2", "-Wall",
                    "-Wextra", "-Werror", "-Ikeys/release",
                    "-Ishared/services/state", "-Ibootloader"]
                   + [str(ROOT / source) for source in sources]
                   + ["-o", cls.binary])
        result = subprocess.run(command, cwd=str(ROOT), capture_output=True,
                                text=True)
        assert result.returncode == 0, result.stderr

    def build_disk(self, path, state_magic=b"DNB1"):
        """One header + an MBR state entry whose 512-unit reading holds a log.

        The 4096-unit reading of the same entry lands on zeros and must not
        open; with the magic corrupted, no reading opens at all.
        """
        header_at = fw.RECORDS_SECTOR * fw.SECTOR

        def frame(prefix, payload=b""):
            return prefix + struct.pack("<I", fw.crc32c(prefix + payload)) + payload

        with open(path, "wb") as disk:
            disk.seek(header_at)
            disk.write(fw.header_block(1))
            disk.seek(header_at + fw.SEC_STATE0 * fw.SECTOR)
            disk.write(fw.state_block(0, [fw.TRYING, fw.EMPTY], [3, 0], 10, 7))
            disk.write(fw.state_block(0, [fw.FAILED, fw.EMPTY], [3, 0], 11, 11))
            disk.seek(446 + 4)
            disk.write(struct.pack("<B3xII", 0xdf, 32768, 131072))
            disk.seek(510)
            disk.write(b"\x55\xaa")
            disk.seek(32768 * 512)
            disk.write(frame(struct.pack("<4sIII", state_magic, 1, 1, 512)))
            disk.seek(32769 * 512)
            disk.write(frame(struct.pack("<4sIII", b"DNS1", 4, 1, 16),
                             struct.pack("<HHIQ", 1, 11, 4, 248)))
            disk.truncate(80 * 1024 * 1024)

    def run_inspector(self, path):
        return subprocess.run([self.binary, str(path)], capture_output=True,
                              text=True, check=False)

    def test_a_reading_that_opens_leaves_no_complaint(self):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "one-opening.img"
            self.build_disk(image)
            result = self.run_inspector(image)
        self.assertNotIn("no reading opens the log", result.stdout)
        self.assertIn("candidate byte=16777216 ok", result.stdout)

    def test_a_log_no_reading_opens_is_said_out_loud(self):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "none-opening.img"
            self.build_disk(image, state_magic=b"XXXX")
            result = self.run_inspector(image)
        self.assertIn("no reading opens the log", result.stdout)
        self.assertNotEqual(0, result.returncode)
