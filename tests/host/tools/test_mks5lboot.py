#!/usr/bin/env python3
"""test_mks5lboot.py — the vendored Rockbox mks5lboot host tool.

`tools/mks5lboot/` is verbatim Rockbox `utils/mks5lboot/` (GPL-2.0-or-later;
see `tools/mks5lboot/NOTICE` there) built by `mk/tools.mk`'s
`tools-mks5lboot` target. The IOKit backend is macOS-only, so the whole
suite is skipped off Darwin.

What is proven:

  1. `make -f mk/tools.mk tools-mks5lboot` builds `build/tools/mks5lboot`,
     it is executable, and `otool -L` links only Apple system libraries
     (IOKit, CoreFoundation, libSystem) — no libusb, no Homebrew dylib;
  2. `--dfuscan` runs cleanly: exit 0 when a DFU device answers, or exit 1
     with "no DFU devices found" when none is attached — never a crash,
     a signal, or a missing-dylib dyld failure;
  3. `--mkdfu-inst` wraps a synthetic `.ipod` bootloader image (the
     `den_image.py` container: big-endian `(71 + sum(payload))` checksum,
     `ip6g` model name, an ARM branch word, then payload) into a `.dfu`
     of at most 131072 bytes containing the exact payload bytes.

Run: make -f mk/tools.mk tools-test
"""

import os
import stat
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
MK = os.path.join(ROOT, "mk", "tools.mk")
BINARY = os.path.join(ROOT, "build", "tools", "mks5lboot")

# Apple system libraries the Darwin build is allowed to link, and nothing
# else: the IOKit/CoreFoundation frameworks and libc. No libusb.
ALLOWED_LINK_SUBSTRINGS = ("IOKit.framework", "CoreFoundation.framework",
                           "/usr/lib/libSystem")


def run(argv, timeout=60):
    return subprocess.run(argv, cwd=ROOT, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, universal_newlines=True,
                          timeout=timeout)


@unittest.skipUnless(sys.platform == "darwin", "macOS IOKit only")
class TestMks5lBoot(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        result = run(["make", "-f", "mk/tools.mk", "tools-mks5lboot"],
                     timeout=120)
        assert result.returncode == 0, (
            "make tools-mks5lboot failed (%d):\n%s%s"
            % (result.returncode, result.stdout, result.stderr))

    def test_build_links_only_apple_system_libraries(self):
        result = run(["make", "-f", "mk/tools.mk", "tools-mks5lboot"],
                     timeout=120)
        self.assertEqual(result.returncode, 0,
                         result.stdout + result.stderr)
        self.assertTrue(os.path.isfile(BINARY), BINARY)
        self.assertTrue(os.access(BINARY, os.X_OK), BINARY)
        self.assertTrue(stat.S_IMODE(os.stat(BINARY).st_mode) & 0o111,
                        "binary has no execute bit: %s" % BINARY)

        otool = run(["otool", "-L", BINARY])
        self.assertEqual(otool.returncode, 0, otool.stdout + otool.stderr)
        linked = []
        for line in otool.stdout.splitlines()[1:]:
            line = line.strip()
            if line:
                linked.append(line.split()[0])
        self.assertTrue(linked, "otool -L listed no libraries:\n"
                                + otool.stdout)
        for library in linked:
            self.assertTrue(
                any(allowed in library for allowed in ALLOWED_LINK_SUBSTRINGS),
                "mks5lboot links a non-Apple-system library: %s" % library)
        joined = "\n".join(linked)
        self.assertIn("IOKit.framework", joined)
        self.assertIn("CoreFoundation.framework", joined)
        self.assertIn("/usr/lib/libSystem", joined)

    def test_dfuscan_runs_cleanly(self):
        result = run([BINARY, "--dfuscan"], timeout=30)
        output = result.stdout + result.stderr
        # A clean run, never a crash (negative = killed by a signal) and
        # never a dyld "Library not loaded" failure.
        self.assertGreaterEqual(result.returncode, 0, output)
        self.assertNotIn("Library not loaded", output)
        self.assertIn("mks5lboot Version", output)
        if result.returncode == 0:
            pass  # a DFU device is attached and answered
        else:
            self.assertEqual(result.returncode, 1, output)
            self.assertIn("no DFU devices found", output)

    def test_mkdfu_inst_wraps_synthetic_ipod(self):
        # The den_image.py container for ipod6g: an 8-byte header (the
        # big-endian checksum (71 + sum(payload)) followed by b"ip6g"),
        # then the payload, whose first word is an ARM branch.
        payload = (struct.pack("<I", 0xea00000e)
                   + bytes((i * 7 + 3) & 0xFF for i in range(512)))
        header = (struct.pack(">I", (71 + sum(payload)) & 0xFFFFFFFF)
                  + b"ip6g")
        with tempfile.TemporaryDirectory() as scratch:
            ipod_path = os.path.join(scratch, "testboot.ipod")
            dfu_path = os.path.join(scratch, "testboot.dfu")
            with open(ipod_path, "wb") as handle:
                handle.write(header + payload)

            result = run([BINARY, "--mkdfu-inst", ipod_path, dfu_path],
                         timeout=30)
            self.assertEqual(result.returncode, 0,
                             result.stdout + result.stderr)
            self.assertTrue(os.path.isfile(dfu_path))
            with open(dfu_path, "rb") as handle:
                dfu = handle.read()
            self.assertLessEqual(len(dfu), 131072)
            self.assertIn(payload, dfu)


if __name__ == "__main__":
    unittest.main()
