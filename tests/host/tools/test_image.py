#!/usr/bin/env python3
"""test_image.py — the image tool refuses what it cannot read, and measures the
spare against the window the linker script actually places the image in.

den_image.py reads four fields out of the ELF header before it does anything
else. A file shorter than the header is not an ELF whose entry cannot be found;
it is not an ELF, and the answer is a refusal, not an IndexError.

The ceiling is the second half. §1.4's 129,024 bytes are the whole window the
first stage leaves, but the linker's MOVE region is 96,256 of them: the other
32 KiB are the section table and the stack, which no payload byte may occupy.
The tool prints the spare against MOVE and refuses a payload one byte over it —
a payload that fits §1.4's SRAM and not MOVE is the case that matters, because
that is the image the old 129,024 check would have passed.

What is proven:

  1. a file shorter than the 52-byte ELF header is refused with a message;
  2. a header-sized file still yields its entry, so the refusal did not swallow
     the case the tool exists for;
  3. the spare is MOVE minus the payload: 704 bytes of image have 95,552 free;
  4. a payload that fits §1.4's 129,024 but not MOVE's 96,256 is refused;
  5. one byte over MOVE is refused, and the refusal names the window;
  6. a payload exactly at MOVE is accepted, with zero spare.

Run: make -f mk/tools.mk tools-test
"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
IMAGE = os.path.abspath(os.path.join(HERE, "..", "..", "..", "tools", "image"))
sys.path.insert(0, IMAGE)

import den_image  # noqa: E402

# §1.4's window and the linker's MOVE region, as literals: a test that asks the
# module for its own ceiling proves only that the module agrees with itself.
MOVE = 96256
SRAM = 129024


def arm_elf_header(entry=den_image.IMAGE_BASE):
    """The 52 bytes read_elf_entry checks, and nothing else."""
    data = bytearray(den_image.ELF_HEADER_BYTES)
    data[0:4] = b"\x7fELF"
    data[4] = den_image.ELF32
    data[5] = den_image.ELFDATA2LSB
    struct.pack_into("<H", data, 18, den_image.EM_ARM)
    struct.pack_into("<I", data, den_image.ELF_ENTRY_OFFSET, entry)
    return bytes(data)


class ElfHeader(unittest.TestCase):
    def write(self, data):
        handle, path = tempfile.mkstemp(suffix=".elf")
        os.write(handle, data)
        os.close(handle)
        self.addCleanup(os.unlink, path)
        return path

    def test_a_file_shorter_than_the_header_is_refused(self):
        with self.assertRaises(SystemExit) as caught:
            den_image.read_elf_entry(self.write(b"\x7fELF" + b"\0" * 4))
        self.assertIn("shorter than", str(caught.exception))

    def test_a_file_one_byte_short_of_the_header_is_refused(self):
        # The old reader found e_entry at 24 and answered; the header is 52.
        data = bytearray(den_image.ELF_HEADER_BYTES - 1)
        data[0:4] = b"\x7fELF"
        data[4] = den_image.ELF32
        data[5] = den_image.ELFDATA2LSB
        struct.pack_into("<H", data, 18, den_image.EM_ARM)
        struct.pack_into("<I", data, den_image.ELF_ENTRY_OFFSET,
                         den_image.IMAGE_BASE)
        with self.assertRaises(SystemExit) as caught:
            den_image.read_elf_entry(self.write(bytes(data)))
        self.assertIn("shorter than", str(caught.exception))

    def test_a_header_sized_file_is_read(self):
        data = bytearray(den_image.ELF_HEADER_BYTES)
        data[0:4] = b"\x7fELF"
        data[4] = den_image.ELF32
        data[5] = den_image.ELFDATA2LSB
        struct.pack_into("<H", data, 18, den_image.EM_ARM)
        struct.pack_into("<I", data, den_image.ELF_ENTRY_OFFSET,
                         den_image.IMAGE_BASE)
        self.assertEqual(den_image.IMAGE_BASE,
                         den_image.read_elf_entry(self.write(bytes(data))))


class MoveWindow(unittest.TestCase):
    """The spare is MOVE minus the payload, and MOVE is the refusal."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        self.elf = os.path.join(self.directory, "probe.elf")
        with open(self.elf, "wb") as handle:
            handle.write(arm_elf_header())
        self.payload = os.path.join(self.directory, "payload.bin")
        self.output = os.path.join(self.directory, "probe.ipod")
        self.objcopy = os.path.join(self.directory, "objcopy")

    def write_payload(self, size):
        # A real ARM branch at the entry, then zeroes: main() checks the first
        # word after the payload size, so a payload of zeros would be refused
        # for the wrong reason.
        data = struct.pack("<I", 0xEA000000) + b"\0" * (size - 4)
        with open(self.payload, "wb") as handle:
            handle.write(data)
        with open(self.objcopy, "w") as handle:
            handle.write(
                "#!/usr/bin/env python3\n"
                "import sys\n"
                "with open(%r, 'rb') as src, open(sys.argv[-1], 'wb') as dst:\n"
                "    dst.write(src.read())\n" % self.payload)
        os.chmod(self.objcopy, 0o755)

    def run_image(self, size):
        self.write_payload(size)
        if os.path.exists(self.output):
            os.unlink(self.output)
        return subprocess.run(
            [sys.executable, den_image.__file__, "--elf", self.elf,
             "--out", self.output, "--objcopy", self.objcopy],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def test_the_spare_is_measured_against_move_not_sram(self):
        result = self.run_image(704)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertRegex(result.stdout, r"spare against MOVE\s+95552 bytes")
        self.assertNotIn("spare against §1.4", result.stdout)

    def test_a_payload_that_fits_sram_but_not_move_is_refused(self):
        self.assertLess(MOVE + 4096, SRAM)
        result = self.run_image(MOVE + 4096)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("MOVE window", result.stderr)
        self.assertFalse(os.path.exists(self.output))

    def test_a_payload_one_byte_over_move_is_refused(self):
        result = self.run_image(MOVE + 1)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("MOVE window", result.stderr)
        self.assertIn(str(MOVE), result.stderr)
        self.assertFalse(os.path.exists(self.output))

    def test_a_payload_at_the_move_ceiling_has_no_spare(self):
        result = self.run_image(MOVE)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertRegex(result.stdout, r"spare against MOVE\s+0 bytes")
        self.assertEqual(MOVE + 8, os.path.getsize(self.output))


if __name__ == "__main__":
    unittest.main(verbosity=2)
