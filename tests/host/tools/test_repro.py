#!/usr/bin/env python3
"""test_repro.py — proves that den_repro.py can refuse (§14.11, §14.12).

§14.11 is a test rather than a habit: the pinned toolchain produces a byte-identical
image, and `make tools-repro` is the comparison half of it. The comparison was run
by hand once; a comparison nobody has seen refuse is a comparison in an unknown
state (§5), which is why this file exists beside test_gates.py.

§14.12's last item is the one this file is written against — *a test that passes
because its assertion was weakened until it did*. So the contract is checked the
way mk/tools.mk consumes it: the script is run as a process, and the exit code and
the printed lines are read, not a function's return value.

What is proven:

   1. identical bytes exit 0 and print the sha256 of those bytes;
   2. an empty pair does the same, with the digest of no bytes;
   3. a one-bit flip exits 1 and names the exact offset of the difference;
   4. the offset reported is the *first* difference, not just a difference;
   5. a pure length difference names the shorter length, because the file that
      ends first has no byte there to compare;
   6. a short image that differs in its first byte is refused at byte 0x0;
   7. a mismatch exits 1 and not 2, so a caller can tell "not reproducible" from
      an argument error;
   8. a refusal prints both digests and both paths, so the two builds can be
      found and compared;
   9. a missing image is a refusal with a message naming the side and the path,
      exits 3 — distinct from a mismatch's 1 and argparse's 2 — and prints no
      traceback, in either direction;
  10. a pass writes nothing to stderr, so stderr is always a refusal.

Run: make -f mk/tools.mk tools-test
"""

import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPRO = os.path.abspath(os.path.join(HERE, "..", "..", "..", "tools", "repro"))
sys.path.insert(0, REPRO)

import den_repro  # noqa: E402

# Literals, not hashlib calls: a test that asks the same library the tool asks
# proves only that the library is deterministic. These are sha256 of the bytes
# named beside them, checked once against `shasum -a 256`.
EMPTY_SHA = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
DENPOD_SHA = "f647db3ef78a087c792e31f0e6bcaae513e05f9416fefccce05c1fac8edf5013"
IMAGE = bytes(range(64))  # 64 bytes, so an offset is visibly not the length


class Process(unittest.TestCase):
    """The script as mk/tools.mk runs it: two paths in, an exit code out."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.directory)

    def image(self, name, data):
        path = os.path.join(self.directory, name)
        with open(path, "wb") as handle:
            handle.write(data)
        return path

    def repro(self, a, b):
        return subprocess.run([sys.executable, den_repro.__file__,
                               "--a", a, "--b", b],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)


class Identical(Process):
    def test_identical_bytes_pass_and_print_the_sha256(self):
        a = self.image("a.ipod", b"denpod")
        b = self.image("b.ipod", b"denpod")
        result = self.repro(a, b)
        self.assertEqual(0, result.returncode)
        self.assertIn(DENPOD_SHA,
                      result.stdout.decode())
        self.assertIn("(6 bytes, two builds, \u00a714.11)", result.stdout.decode())

    def test_the_printed_digest_is_the_digest_of_the_bytes(self):
        # Three builds' worth of the same content in two files: the number printed
        # is sha256 of the file, not of the path or of some other encoding.
        a = self.image("a.ipod", IMAGE)
        b = self.image("b.ipod", IMAGE)
        result = self.repro(a, b)
        self.assertEqual(0, result.returncode)
        self.assertIn("sha256 " + hashlib.sha256(IMAGE).hexdigest(),
                      result.stdout.decode())

    def test_empty_images_pass_with_the_digest_of_no_bytes(self):
        a = self.image("a.ipod", b"")
        b = self.image("b.ipod", b"")
        result = self.repro(a, b)
        self.assertEqual(0, result.returncode)
        self.assertIn(EMPTY_SHA, result.stdout.decode())

    def test_a_pass_writes_nothing_to_stderr(self):
        a = self.image("a.ipod", IMAGE)
        b = self.image("b.ipod", IMAGE)
        result = self.repro(a, b)
        self.assertEqual(b"", result.stderr)


class Difference(Process):
    def test_one_bit_flip_is_refused_and_names_the_offset(self):
        b = bytearray(IMAGE)
        b[0x2c] ^= 0x01
        result = self.repro(self.image("a.ipod", IMAGE),
                            self.image("b.ipod", bytes(b)))
        lines = result.stdout.decode().splitlines()
        self.assertEqual(1, result.returncode)
        self.assertIn("NOT REPRODUCIBLE (\u00a714.11)", lines[0])
        # The whole line, so "0x2c" is the offset and not a prefix of "0x2c0".
        self.assertIn("  first difference at byte 0x2c", lines)

    def test_the_first_difference_is_the_one_named(self):
        b = bytearray(IMAGE)
        b[0x10] ^= 0xff
        b[0x20] ^= 0xff
        result = self.repro(self.image("a.ipod", IMAGE),
                            self.image("b.ipod", bytes(b)))
        self.assertEqual(1, result.returncode)
        self.assertIn("  first difference at byte 0x10",
                      result.stdout.decode().splitlines())

    def test_a_pure_length_difference_names_the_shorter_length(self):
        a = self.image("a.ipod", IMAGE)
        b = self.image("b.ipod", IMAGE + b"\x00")
        result = self.repro(a, b)
        self.assertEqual(1, result.returncode)
        # There is no byte at 0x40 in a: the files differ from there on.
        self.assertIn("  first difference at byte 0x40",
                      result.stdout.decode().splitlines())

    def test_a_short_image_differing_at_its_first_byte_is_refused(self):
        a = self.image("a.ipod", IMAGE)
        b = self.image("b.ipod", b"\xff" + IMAGE[1:-1])
        result = self.repro(a, b)
        self.assertEqual(1, result.returncode)
        self.assertIn("  first difference at byte 0x0",
                      result.stdout.decode().splitlines())

    def test_a_mismatch_exits_one_and_not_the_argument_error_code(self):
        # argparse exits 2 for a bad command line; 2 must keep meaning that.
        b = bytearray(IMAGE)
        b[0] ^= 0x01
        result = self.repro(self.image("a.ipod", IMAGE),
                            self.image("b.ipod", bytes(b)))
        self.assertEqual(1, result.returncode)

    def test_a_refusal_prints_both_digests_and_both_paths(self):
        b = bytearray(IMAGE)
        b[0x2c] ^= 0x01
        a_path = self.image("a.ipod", IMAGE)
        b_path = self.image("b.ipod", bytes(b))
        result = self.repro(a_path, b_path)
        out = result.stdout.decode()
        self.assertIn(hashlib.sha256(IMAGE).hexdigest(), out)
        self.assertIn(hashlib.sha256(bytes(b)).hexdigest(), out)
        self.assertIn(a_path, out)
        self.assertIn(b_path, out)
        self.assertIn("64 bytes", out)


class Missing(Process):
    def assert_refused(self, result, side, path):
        self.assertEqual(3, result.returncode)
        message = result.stderr.decode()
        self.assertIn("repro: cannot read %s image" % side, message)
        self.assertIn(path, message)
        # §14.11's docstring: a refusal, not a Python stack.
        self.assertNotIn("Traceback", message)
        self.assertEqual(b"", result.stdout)

    def test_a_missing_first_image_is_refused_with_a_message(self):
        path = os.path.join(self.directory, "nope.ipod")
        result = self.repro(path, self.image("b.ipod", IMAGE))
        self.assert_refused(result, "a", path)

    def test_a_missing_second_image_is_refused_and_names_the_side(self):
        path = os.path.join(self.directory, "nope.ipod")
        result = self.repro(self.image("a.ipod", IMAGE), path)
        self.assert_refused(result, "b", path)

    def test_a_directory_in_place_of_an_image_is_refused(self):
        # A path that exists but cannot be read as a file is the same refusal:
        # `make tools-repro` pointed at the wrong thing must not stack-trace.
        result = self.repro(self.directory, self.image("b.ipod", IMAGE))
        self.assertEqual(3, result.returncode)
        self.assertIn("repro: cannot read a image", result.stderr.decode())
        self.assertNotIn("Traceback", result.stderr.decode())


class Arithmetic(unittest.TestCase):
    """The two functions, for the cases a file pair cannot reach cheaply."""

    def test_the_first_difference_of_equal_bytes_is_the_length(self):
        self.assertEqual(4, den_repro.first_difference(b"same", b"same"))

    def test_the_first_difference_is_the_lowest_offset(self):
        self.assertEqual(1, den_repro.first_difference(b"abc", b"aXc"))
        self.assertEqual(2, den_repro.first_difference(b"ab", b"abc"))

    def test_the_digest_is_sha256_in_lowercase_hex(self):
        self.assertEqual(DENPOD_SHA, den_repro.digest(b"denpod"))
        self.assertEqual(EMPTY_SHA, den_repro.digest(b""))


if __name__ == "__main__":
    unittest.main(verbosity=2)
