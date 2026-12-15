#!/usr/bin/env python3
"""test_parallel_checks.py — `make -j checks` is serial; `all`/`test` are not.

The check targets are not independent: several reach the same artifacts
through recursive submakes the root make cannot see (the boot lane's
toolchain stamp tmp+mv; the tools targets building the same boot, firmware
and atlas trees), so as a prerequisite aggregate `make -j checks` raced
concurrent submakes on them. `checks` always re-invokes `checks-run` in a
separate make, so the root scopes `.NOTPARALLEL` to that invocation only.

With a copy of the real root Makefile and fake targets logging begin/end:

  1. `make -j4 checks`: targets run one at a time, a failing middle target
     does not stop the rest (`-k` kept), the run exits non-zero with the
     wrapper's refusal message, and the failing target's own nested submake
     still parallelizes (all its begins precede its ends, no jobserver
     fallback warning);
  2. `make -j4` (all) and `make -j4 test`: the aggregates still parallelize.

Run: make -f mk/tools.mk tools-test
"""

import os
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))

PAR = ("t1", "t2", "t3", "t4")
SUBPAR = ("s1", "s2", "s3", "s4")


def sleeper(name, log, seconds, tail=""):
    return ("\t@printf 'begin %s\\n' >> %s; sleep %s; "
            "printf 'end %s\\n' >> %s%s\n" % (name, log, seconds, name, log, tail))


FAKE = "".join(
    ["CHECK_TARGETS += a fail b par\n",
     "TEST_TARGETS += %s\n" % " ".join(PAR),
     "ALL_TARGETS += %s\n" % " ".join(PAR),
     "\n.PHONY: a fail b par %s\n\n" % " ".join(PAR),
     "a:\n" + sleeper("a", "log.txt", "0.3"),
     "\nfail:\n" + sleeper("fail", "log.txt", "0.3", "; exit 7"),
     "\nb:\n" + sleeper("b", "log.txt", "0.3"),
     "\npar:\n\t@$(MAKE) --no-print-directory -f sub.mk all\n\n"]
    + ["%s:\n%s\n" % (name, sleeper(name, "parlog.txt", "0.6")) for name in PAR])

SUB = "".join(
    [".PHONY: all %s\nall: %s\n\n" % (" ".join(SUBPAR), " ".join(SUBPAR))]
    + ["%s:\n%s\n" % (name, sleeper(name, "sublog.txt", "0.6")) for name in SUBPAR])


def make_binary():
    candidate = os.environ.get("MAKE", "")
    if candidate and " " not in candidate:
        found = shutil.which(candidate)
        if found:
            return found
    return shutil.which("make")


class ParallelChecks(unittest.TestCase):
    def run_fixture(self, goals):
        binary = make_binary()
        if not binary:
            self.skipTest("no make on PATH")
        with tempfile.TemporaryDirectory() as directory:
            shutil.copy(os.path.join(ROOT, "Makefile"),
                        os.path.join(directory, "Makefile"))
            os.mkdir(os.path.join(directory, "mk"))
            for relative, text in (("mk/fake.mk", FAKE), ("sub.mk", SUB)):
                with open(os.path.join(directory, relative), "w") as handle:
                    handle.write(text)
            environment = dict(os.environ)
            # Jobserver auth from a suite launched by an outer -j make must
            # not leak into the fixture's separate make invocation.
            for name in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL"):
                environment.pop(name, None)
            result = subprocess.run(
                [binary, "-j4"] + goals, cwd=directory, env=environment,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, timeout=120)

            def lines(name):
                path = os.path.join(directory, name)
                if not os.path.exists(path):
                    return []
                with open(path) as handle:
                    return handle.read().splitlines()

            return result, {name: lines(name)
                            for name in ("log.txt", "parlog.txt", "sublog.txt")}

    def assert_parallel(self, lines, names, output):
        self.assertNotIn("jobserver unavailable", output)
        self.assertEqual(2 * len(names), len(lines), lines)
        self.assertEqual({"begin %s" % name for name in names},
                         set(lines[:len(names)]), lines)
        self.assertEqual({"end %s" % name for name in names},
                         set(lines[len(names):]), lines)

    def test_checks_serial_despite_j_and_failure(self):
        result, logs = self.run_fixture(["checks"])
        self.assertNotEqual(0, result.returncode, result.stdout)
        self.assertIn("a lane's checks refused", result.stdout)
        # Serial by construction, and `b` ran although `fail` failed (-k).
        self.assertEqual(
            ["begin a", "end a", "begin fail", "end fail",
             "begin b", "end b"],
            logs["log.txt"])
        # The check target's own nested make kept the caller's jobs.
        self.assert_parallel(logs["sublog.txt"], SUBPAR, result.stdout)

    def test_all_and_test_stay_parallel(self):
        for goals in ([], ["test"]):
            with self.subTest(goals=goals or ["all"]):
                result, logs = self.run_fixture(goals)
                self.assertEqual(0, result.returncode, result.stdout)
                self.assert_parallel(logs["parlog.txt"], PAR, result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
