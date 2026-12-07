#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""test_fuzz.py -- the eleven fuzz targets and both seed generators.

Four claims, each proved in both directions where a direction exists:

  1. every target compiles under the exact ASan+UBSan flags and survives a
     short mutation run against its generated corpus;
  2. the two generators fill all eleven corpus directories with non-empty
     seeds -- a corpus that is silently empty would make (1) a green run that
     fuzzed nothing;
  3. a target with an intentional heap overflow is *refused*: the sanitizer
     reports it and the run exits non-zero. A harness that cannot fail is in
     an unknown state (AGENTS.md §5);
  4. the driver's watchdog captures a hanging input: the real den_fuzz_main.c
     source is copied to a scratch directory with its ten-second alarm
     shortened to one, linked against a harness that never returns, and the
     offending input is found in --crash-dir. Patching a copy keeps this under
     two seconds; the repository's driver is untouched.

Run: python3 -m unittest tests/host/tools/test_fuzz.py -v
     (or `make -f mk/tools.mk tools-test`)
"""

import importlib.util
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RUNNER = ROOT / "tools" / "fuzz" / "run_fuzz.py"
DRIVER = ROOT / "tools" / "fuzz" / "den_fuzz_main.c"


def load_runner():
    spec = importlib.util.spec_from_file_location("run_fuzz", RUNNER)
    module = importlib.util.module_from_spec(spec)
    sys.modules["run_fuzz"] = module
    spec.loader.exec_module(module)
    return module


run_fuzz = load_runner()


class FuzzTargets(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory()
        root = Path(cls.scratch.name)
        cls.build_dir = root / "build"
        cls.seed_dir = root / "seeds"
        cls.crash_dir = root / "crashes"
        cls.binaries = run_fuzz.build_all(build_dir=cls.build_dir,
                                          quiet=True)
        run_fuzz.generate_seeds(cls.seed_dir, quiet=True)

    @classmethod
    def tearDownClass(cls):
        cls.scratch.cleanup()

    def test_all_eleven_targets_build_and_survive_a_smoke_run(self):
        self.assertEqual(run_fuzz.TARGET_NAMES, list(self.binaries))
        results = run_fuzz.run_targets(
            run_fuzz.TARGET_NAMES, build_dir=self.build_dir,
            seed_dir=self.seed_dir, crash_dir=self.crash_dir,
            iters=50, seed=1, timeout=120, quiet=True)
        self.assertEqual(len(run_fuzz.TARGET_NAMES), len(results))
        failed = [result for result in results if not result.ok]
        self.assertEqual([], failed,
                         "\n".join(result.output for result in failed))
        for result in results:
            self.assertEqual(0, result.returncode, result.output)
            self.assertIn("ok", result.output,
                          "%s did not report its summary line" % result.target)

    def test_both_seed_generators_fill_every_target_directory(self):
        for name in run_fuzz.TARGET_NAMES:
            directory = self.seed_dir / name
            self.assertTrue(directory.is_dir(), "%s: no corpus directory" % name)
            files = sorted(path for path in directory.iterdir()
                           if path.is_file())
            self.assertTrue(files, "%s: the corpus is empty" % name)
            for path in files:
                self.assertGreater(path.stat().st_size, 0,
                                   "%s: %s is empty" % (name, path.name))

    def test_a_target_with_an_intentional_bug_is_refused(self):
        source = """
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    volatile uint8_t *heap = (volatile uint8_t *)malloc(4u);

    if (heap == NULL)
        return 0;
    heap[8] = (size != 0u) ? data[0] : 0u; /* heap-buffer-overflow by intent */
    free((void *)heap);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            buggy = scratch / "buggy.c"
            buggy.write_text(source)
            binary = run_fuzz.compile_sources([buggy, DRIVER],
                                              scratch / "buggy")
            result = run_fuzz.run_binary("buggy", binary, iters=1, seed=1,
                                         timeout=60, quiet=True)
            self.assertFalse(result.ok)
            self.assertNotEqual(0, result.returncode)
            self.assertIn("AddressSanitizer", result.output)

    def test_the_watchdog_captures_a_hanging_input(self):
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            original = DRIVER.read_text()
            patched = original.replace(
                "#define FUZZ_WATCHDOG_SECONDS 10u",
                "#define FUZZ_WATCHDOG_SECONDS 1u")
            self.assertNotEqual(
                original, patched,
                "the watchdog constant moved; this test no longer shortcuts it")
            driver = scratch / "den_fuzz_main_fast.c"
            driver.write_text(patched)

            hang = scratch / "hang.c"
            hang.write_text("""
#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    volatile unsigned long spin = 0u;

    (void)data;
    (void)size;
    for (;;)
        spin += 1u;
}
""")
            crashes = scratch / "crashes"
            binary = run_fuzz.compile_sources([hang, driver],
                                              scratch / "hang",
                                              includes=[run_fuzz.FUZZ_DIR])
            result = run_fuzz.run_binary("hang", binary, iters=1, seed=1,
                                         crash_dir=crashes, timeout=30,
                                         quiet=True)
            self.assertFalse(result.ok)
            self.assertNotEqual(0, result.returncode)
            self.assertIn("watchdog", result.output)
            self.assertTrue((crashes / "hang" / "timeout.bin").exists(),
                            "the offending input was not saved")


if __name__ == "__main__":
    unittest.main()
