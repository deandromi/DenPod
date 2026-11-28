#!/usr/bin/env python3
"""test_image.py — the image tool refuses what it cannot read.

den_image.py reads four fields out of the ELF header before it does anything
else. A file shorter than the header is not an ELF whose entry cannot be found;
it is not an ELF, and the answer is a refusal, not an IndexError.

What is proven:

  1. a file shorter than the 52-byte ELF header is refused with a message;
  2. a header-sized file still yields its entry, so the refusal did not swallow
     the case the tool exists for.

Run: make -f mk/tools.mk tools-test
"""

import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
IMAGE = os.path.abspath(os.path.join(HERE, "..", "..", "..", "tools", "image"))
sys.path.insert(0, IMAGE)

import den_image  # noqa: E402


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


if __name__ == "__main__":
    unittest.main(verbosity=2)
