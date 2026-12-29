#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""test_fuzz.py -- the fifteen fuzz targets, both seed generators, the driver's
dictionary and a multi-seed campaign.

The claims, each proved in both directions where a direction exists:

  1. every target compiles under the exact ASan+UBSan flags and survives a
     short mutation run against its generated corpus, `hfs_btree` included;
  2. the two generators fill all fifteen corpus directories with non-empty
     seeds -- a corpus that is silently empty would make (1) a green run that
     fuzzed nothing -- and the B-tree corpus really contains the crafted
     states (a cyclic leaf chain, an invalid offset table);
  3. a target with an intentional heap overflow is *refused*: the sanitizer
     reports it and the run exits non-zero. A harness that cannot fail is in
     an unknown state (AGENTS.md §5);
  4. the driver's watchdog captures a hanging input: the real den_fuzz_main.c
     source is copied to a scratch directory with its ten-second alarm
     shortened to one, linked against a harness that never returns, and the
     offending input is found in --crash-dir. Patching a copy keeps this under
     two seconds; the repository's driver is untouched;
  5. --dict is parsed (a summary count of the tokens), and dictionary
     mutations really reach the harness (a token that random bytes cannot
     produce is seen by a probe harness);
  6. --seeds and --jobs run every (target, seed) pair and the JSON summary
     carries both the old keys and the per-seed aggregate;
  7. a sanitizer violation saves the offending input under --crash-dir, byte
     for byte, and the sanitizer's report still precedes the abort -- and
     `--target all` names every registered target without a second list.

Run: python3 -m unittest tests/host/tools/test_fuzz.py -v
     (or `make -f mk/tools.mk tools-test`)
"""

import importlib.util
import json
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RUNNER = ROOT / "tools" / "fuzz" / "run_fuzz.py"
DRIVER = ROOT / "tools" / "fuzz" / "den_fuzz_main.c"

ACCEPT_SOURCE = """
#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    (void)data;
    (void)size;
    return 0;
}
"""

# Reports the token only when the whole eight bytes arrive in one piece: random
# mutations of a one-byte corpus cannot produce it, a dictionary insert can.
PROBE_SOURCE = r"""
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char token[] = "ZZZZZZZZ";
    size_t i;

    for (i = 0u; i + sizeof token - 1u <= size; ++i)
    {
        size_t j;

        for (j = 0u; j < sizeof token - 1u; ++j)
            if (data[i + j] != (uint8_t)token[j])
                break;
        if (j == sizeof token - 1u)
        {
            printf("DICT-TOKEN-SEEN\n");
            return 0;
        }
    }
    return 0;
}
"""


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

    def test_all_fifteen_targets_build_and_survive_a_smoke_run(self):
        self.assertEqual(15, len(run_fuzz.TARGET_NAMES))
        self.assertIn("hfs_btree", run_fuzz.TARGET_NAMES)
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

    def test_hfs_btree_seeds_include_a_cycle_and_a_bad_offset_table(self):
        directory = self.seed_dir / "hfs_btree"
        names = {path.name for path in directory.iterdir() if path.is_file()}
        crafted = ("valid_tree.bin", "cyclic_links.bin", "bad_offsets.bin",
                   "fragmented_overflow.bin", "unicode_keys.bin")
        for expected in crafted:
            self.assertIn(expected, names)
        with tempfile.TemporaryDirectory() as scratch:
            corpus = Path(scratch) / "hfs_btree"
            corpus.mkdir(parents=True)
            for name in crafted:
                shutil.copy(directory / name, corpus / name)
            result = run_fuzz.run_binary(
                "hfs_btree", self.binaries["hfs_btree"],
                seed_dir=Path(scratch), iters=20, seed=3, timeout=120,
                quiet=True)
            self.assertTrue(result.ok, result.output)
            self.assertIn("ok", result.output)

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

    def test_the_driver_parses_a_dictionary(self):
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            dictionary = scratch / "sample.dict"
            dictionary.write_text(
                "# a comment\n"
                "\n"
                '"RIFF"\n'
                '"WAVE\\x00"\n'
                '"\\xff\\xf8"\n')
            accept = scratch / "accept.c"
            accept.write_text(ACCEPT_SOURCE)
            binary = run_fuzz.compile_sources([accept, DRIVER],
                                              scratch / "accept",
                                              includes=[run_fuzz.FUZZ_DIR])
            plain = run_fuzz.run_binary("accept", binary, iters=0, seed=1,
                                        timeout=60, quiet=True)
            self.assertTrue(plain.ok, plain.output)
            self.assertIn("dict=0", plain.output)
            loaded = run_fuzz.run_binary("accept", binary, iters=0, seed=1,
                                         dictionary=dictionary, timeout=60,
                                         quiet=True)
            self.assertTrue(loaded.ok, loaded.output)
            self.assertIn("dict=3", loaded.output)

    def test_dictionary_mutations_reach_the_harness(self):
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            dictionary = scratch / "probe.dict"
            dictionary.write_text('"ZZZZZZZZ"\n')
            probe = scratch / "probe.c"
            probe.write_text(PROBE_SOURCE)
            binary = run_fuzz.compile_sources([probe, DRIVER],
                                              scratch / "probe",
                                              includes=[run_fuzz.FUZZ_DIR])
            result = run_fuzz.run_binary("probe", binary, iters=4000, seed=1,
                                         max_len=64, dictionary=dictionary,
                                         timeout=120, quiet=True)
            self.assertTrue(result.ok, result.output)
            self.assertIn("DICT-TOKEN-SEEN", result.output)

    def test_a_target_with_a_dictionary_gets_it_automatically(self):
        results = run_fuzz.run_targets(
            ["msc"], build_dir=self.build_dir, seed_dir=self.seed_dir,
            crash_dir=self.crash_dir, iters=1, seed=1, quiet=True)
        self.assertEqual(1, len(results))
        self.assertIsNotNone(results[0].dictionary)
        self.assertEqual("msc.dict", Path(results[0].dictionary).name)

        plain = run_fuzz.run_targets(
            ["msc"], build_dir=self.build_dir, seed_dir=self.seed_dir,
            crash_dir=self.crash_dir, iters=1, seed=1, quiet=True,
            use_dict=False)
        self.assertIsNone(plain[0].dictionary)

    def test_seeds_parse_as_a_comma_separated_list(self):
        self.assertEqual([1, 2, 3], run_fuzz.parse_seeds("1,2,3"))
        self.assertEqual([7], run_fuzz.parse_seeds("7"))
        with self.assertRaises(run_fuzz.FuzzError):
            run_fuzz.parse_seeds("1,x")
        with self.assertRaises(run_fuzz.FuzzError):
            run_fuzz.parse_seeds("")

    def test_iteration_arguments_are_strict_in_python_and_c(self):
        self.assertEqual(0, run_fuzz.validate_iterations(0))
        self.assertEqual(run_fuzz.SIZE_T_MAX,
                         run_fuzz.validate_iterations(run_fuzz.SIZE_T_MAX))
        for value in (-1, run_fuzz.SIZE_T_MAX + 1, 1.5, True):
            with self.assertRaises(run_fuzz.FuzzError):
                run_fuzz.validate_iterations(value)
        with self.assertRaises(run_fuzz.FuzzError):
            run_fuzz.run_binary("accept", Path("/missing"), iters=-1)

        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            accept = scratch / "accept.c"
            accept.write_text(ACCEPT_SOURCE)
            binary = run_fuzz.compile_sources(
                [accept, DRIVER], scratch / "accept",
                includes=[run_fuzz.FUZZ_DIR])
            for value in ("-1", "1x", str(run_fuzz.SIZE_T_MAX + 1)):
                result = subprocess.run(
                    [str(binary), "--iters", value],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    text=True, timeout=30)
                self.assertEqual(2, result.returncode,
                                 "%s: %s" % (value, result.stdout))
                self.assertIn("--iters", result.stdout)

    def test_a_multi_seed_parallel_campaign_writes_aggregate_json(self):
        document_path = self.build_dir.parent / "campaign.json"
        code = run_fuzz.main([
            "--target", "msc", "--iters", "3", "--seeds", "42,43",
            "--jobs", "2", "--build-dir", str(self.build_dir),
            "--json", str(document_path), "--quiet",
        ])
        self.assertEqual(0, code)
        document = json.loads(document_path.read_text())
        self.assertEqual(["msc"], document["targets"])
        self.assertEqual(3, document["iters"])
        self.assertEqual(42, document["seed"])
        self.assertEqual([42, 43], document["seeds"])
        self.assertEqual(6, document["total_iterations"])
        self.assertEqual(2, len(document["results"]))
        self.assertTrue(all(result["ok"] for result in document["results"]))
        self.assertEqual({42, 43},
                         {result["seed"] for result in document["results"]})
        self.assertEqual(2, len(document["per_seed"]))
        self.assertEqual(2, len(document["runs"]))
        self.assertIn("msc", document["dict_used"])
        self.assertTrue(document["dict_used"]["msc"].endswith("msc.dict"))

    def test_a_violation_saves_its_input_under_the_crash_dir(self):
        # A crash nobody can replay is a crash nobody can fix: the run must
        # leave the offending bytes behind. The harness overflows only on one
        # magic prefix no builtin seed carries, and the driver executes every
        # corpus entry unchanged before mutating, so the crash happens on
        # exactly the corpus file below and the saved bytes must equal it.
        # Under ASan only SIGABRT is hooked (ASan owns the other signals), so
        # the saved file is sigabrt.bin; a plain build hooks all five.
        magic = b"\xde\xad\xbe\xefcrash-me"
        source = """
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    volatile uint8_t *heap = (volatile uint8_t *)malloc(4u);

    if (heap == NULL)
        return 0;
    if (size >= 5u && data[0] == 0xDEu && data[1] == 0xADu
        && data[2] == 0xBEu && data[3] == 0xEFu)
        heap[8] = data[size - 1u]; /* heap-buffer-overflow by intent */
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
            corpus = scratch / "corpus" / "buggy"
            corpus.mkdir(parents=True)
            (corpus / "seed").write_bytes(magic)
            crashes = scratch / "crashes"
            result = run_fuzz.run_binary("buggy", binary, seed_dir=scratch / "corpus",
                                         iters=1, seed=1, crash_dir=crashes,
                                         timeout=60, quiet=True)
            self.assertFalse(result.ok)
            self.assertNotEqual(0, result.returncode)
            # The sanitizer's report still precedes the abort: saving the
            # input must not swallow the diagnostic.
            self.assertIn("AddressSanitizer", result.output)
            saved = list((crashes / "buggy").glob("sig*.bin"))
            self.assertEqual(1, len(saved),
                             "no crash input saved; output:\n%s"
                             % result.output)
            self.assertEqual(magic, saved[0].read_bytes())

    def test_the_crash_reraise_reaches_the_previous_disposition(self):
        """The re-raised signal must kill the process, not queue behind _exit.

        A handler runs with its own signal blocked, so raise() inside it
        would stay pending while _exit(128+sig) ran and the restored
        disposition never saw the signal. Unblocked, the re-raise delivers:
        in a plain build the previous disposition is SIG_DFL, so the process
        must die BY SIGABRT (subprocess returncode -SIGABRT), not exit with
        status 128+SIGABRT -- and the input must still be saved first.
        """
        magic = b"\xde\xad\xbe\xefreraise-me"
        source = """
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size >= 4u && data[0] == 0xDEu && data[1] == 0xADu
        && data[2] == 0xBEu && data[3] == 0xEFu)
        abort();
    return 0;
}
"""
        plain = ["-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror"]
        with tempfile.TemporaryDirectory() as scratch:
            scratch = Path(scratch)
            harness = scratch / "reraise.c"
            harness.write_text(source)
            with mock.patch.object(run_fuzz, "CFLAGS", plain):
                binary = run_fuzz.compile_sources([harness, DRIVER],
                                                  scratch / "reraise")
            corpus = scratch / "corpus" / "reraise"
            corpus.mkdir(parents=True)
            (corpus / "seed").write_bytes(magic)
            crashes = scratch / "crashes"
            result = run_fuzz.run_binary(
                "reraise", binary, seed_dir=scratch / "corpus", iters=1,
                seed=1, crash_dir=crashes, timeout=60, quiet=True)
            self.assertFalse(result.ok)
            self.assertEqual(-signal.SIGABRT, result.returncode)
            saved = crashes / "reraise" / "sigabrt.bin"
            self.assertEqual(magic, saved.read_bytes())


class TargetAggregate(unittest.TestCase):
    """`all` names every registered target, present and future."""

    def test_all_expands_to_the_registered_targets(self):
        self.assertEqual(list(run_fuzz.TARGET_NAMES),
                         run_fuzz.expand_targets(["all"]))

    def test_all_inside_a_list_does_not_duplicate(self):
        names = run_fuzz.expand_targets(["msc,all"])
        self.assertEqual(set(run_fuzz.TARGET_NAMES), set(names))
        self.assertEqual(len(names), len(set(names)))

    def test_an_unknown_name_is_still_refused(self):
        with self.assertRaises(run_fuzz.FuzzError):
            run_fuzz.expand_targets(["no-such-target"])


if __name__ == "__main__":
    unittest.main()
