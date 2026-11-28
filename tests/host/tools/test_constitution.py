#!/usr/bin/env python3
"""test_constitution.py — the root Makefile is the one copy (§13.8, §13.11).

The root now carries DEN_WARN, DEN_CODEGEN, DEN_ARCH, DEN_PIN and DEN_FORBIDDEN
before it includes a fragment. The tools-side copies still exist while wave 2b
moves the lanes; this suite reads the root's block, den_gates.py's flag lists and
den_check.py's curated sets, and asserts that they say the same thing.

What is proven:

  1. DEN_WARN, DEN_CODEGEN, DEN_ARCH and DEN_PIN are exactly the lists
     den_gates.py compiles with, so a lane and the pinned gate cannot disagree;
  2. DEN_FORBIDDEN matches every symbol in den_check.py's curated float and
     divide sets, and does not match the allowed 64-bit multiply;
  3. the suite receives the root's values through mk/tools.mk (skipped when the
     suite is run without the fragment);
  4. den-require-pinned refuses a compiler whose version is not the pin before
     the first object is built, and records the identity of one that is.

The three fragment copies are not read here: they belong to their lanes, and a
tools-owned suite that goes red on another lane's rename is the cross-lane check
§5 refuses. Wave 2b points each at $(DEN_FORBIDDEN) and $(DEN_PIN); the root's
pattern is their union, so that adoption strengthens a lane's check rather than
losing a name.

Run: make -f mk/tools.mk tools-test
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
CHECKS = os.path.join(ROOT, "tools", "checks")
sys.path.insert(0, CHECKS)

import den_check  # noqa: E402
import den_gates  # noqa: E402


def logical_lines(text):
    """Join make's backslash continuations; a flag list is one value."""
    lines = []
    joined = ""
    for line in text.splitlines():
        if line.rstrip().endswith("\\"):
            joined += line.rstrip()[:-1] + " "
        else:
            lines.append(joined + line)
            joined = ""
    if joined:
        lines.append(joined)
    return lines


def make_variable(relative, name):
    """The right-hand side of NAME in a makefile, continuations joined."""
    path = os.path.join(ROOT, relative)
    pattern = re.compile(r"^%s\s*(?::=|\?=|=)\s*(.*)$" % re.escape(name))
    with open(path) as handle:
        for line in logical_lines(handle.read()):
            match = pattern.match(line)
            if match:
                return match.group(1).strip()
    raise AssertionError("%s defines no %s" % (relative, name))


class SharedTruth(unittest.TestCase):
    def test_warnings_are_the_gates_warnings(self):
        self.assertEqual(den_gates.WARNINGS,
                         make_variable("Makefile", "DEN_WARN").split())

    def test_codegen_is_the_gates_codegen(self):
        self.assertEqual(den_gates.CODEGEN,
                         make_variable("Makefile", "DEN_CODEGEN").split())

    def test_arch_is_the_gates_arch(self):
        self.assertEqual(den_gates.ARCH,
                         make_variable("Makefile", "DEN_ARCH").split())

    def test_the_pin_is_the_gates_pin(self):
        self.assertEqual(den_gates.PINNED_VERSION,
                         make_variable("Makefile", "DEN_PIN"))

    def test_the_forbidden_pattern_is_the_checker_s_curated_sets(self):
        # The pattern is written for grep -E and is deliberately a prefix match:
        # __aeabi_d covers __aeabi_dcmpeq without naming every comparison.
        pattern = re.compile(make_variable("Makefile", "DEN_FORBIDDEN"))
        symbols = den_check.FLOAT_SYMBOLS | den_check.DIVIDE_SYMBOLS
        for symbol in sorted(symbols):
            self.assertIsNotNone(pattern.search(symbol), symbol)
        for allowed in ("__aeabi_lmul", "__aeabi_memcpy", "den_verify"):
            self.assertIsNone(pattern.search(allowed), allowed)

    def test_the_canonical_pattern_is_at_least_the_old_family(self):
        # The root's pattern is the three copies plus the names above. A symbol
        # the old family refused must still be refused; the two samples are the
        # ends of that family, not a second list of every symbol.
        pattern = re.compile(make_variable("Makefile", "DEN_FORBIDDEN"))
        for symbol in ("__aeabi_fadd", "__aeabi_ddiv", "__aeabi_uidiv",
                       "__floatunsidf", "__fixdfsi", "__divsi3"):
            self.assertIsNotNone(pattern.search(symbol), symbol)
        self.assertIsNone(pattern.search("__aeabi_lmul"))


class Wiring(unittest.TestCase):
    def test_the_suite_received_the_root_s_values(self):
        names = ("DEN_WARN", "DEN_CODEGEN", "DEN_ARCH", "DEN_PIN",
                 "DEN_FORBIDDEN")
        missing = [name for name in names if not os.environ.get(name)]
        if missing:
            self.skipTest("run through mk/tools.mk, not python -m unittest")
        for name in names:
            with self.subTest(variable=name):
                # Make keeps the indentation of a continuation line in the
                # value; flags are whitespace-separated, so compare words.
                from_makefile = " ".join(
                    make_variable("Makefile", name).split())
                from_environment = " ".join(os.environ[name].split())
                self.assertEqual(from_makefile, from_environment)


class PinMacro(unittest.TestCase):
    """The macro through the rule the lanes will use, not a copy of its text."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        self.toolchain = os.path.join(self.directory, "bin")
        os.makedirs(self.toolchain)
        self.cc = os.path.join(self.toolchain, "arm-elf-eabi-gcc")
        with open(self.cc, "w") as handle:
            handle.write(
                "#!/bin/sh\n"
                'case "$1" in\n'
                '  -dumpversion) echo "${FAKE_VERSION:-9.5.0}" ;;\n'
                '  --version) echo "fake arm-elf-eabi-gcc '
                '${FAKE_VERSION:-9.5.0}" ;;\n'
                '  *) echo "fake compiler: $*" >&2; exit 2 ;;\n'
                'esac\n')
        os.chmod(self.cc, 0o755)
        self.stamp = os.path.join(self.directory, "toolchain.stamp")
        self.object = os.path.join(self.directory, "object.o")
        with open(os.path.join(self.directory, "object.c"), "w") as handle:
            handle.write("int den_probe(void) { return 0; }\n")
        with open(os.path.join(self.directory, "fixture.mk"), "w") as handle:
            handle.write(
                "DEN_CONSTITUTION_ONLY := 1\n"
                "include %s/Makefile\n\n"
                "object.o: object.c $(DEN_PIN_STAMP)\n"
                "\t@echo compiled\n"
                "\t@touch object.o\n" % ROOT)

    def run_make(self, version):
        environment = dict(os.environ)
        environment["FAKE_VERSION"] = version
        environment.pop("DEN_CONSTITUTION_ONLY", None)
        return subprocess.run(
            ["make", "--no-print-directory", "-f", "fixture.mk", "object.o",
             "DEN_TOOLCHAIN=" + self.toolchain,
             "DEN_PIN_STAMP=" + self.stamp],
            cwd=self.directory, env=environment,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def test_a_compiler_that_is_not_the_pin_fails_before_the_object(self):
        result = self.run_make("1.2.3")
        self.assertNotEqual(0, result.returncode, result.stdout)
        self.assertIn("REFUSED: compiler is 1.2.3, the pin is 9.5.0",
                      result.stdout)
        self.assertNotIn("compiled", result.stdout)
        self.assertFalse(os.path.exists(self.object))
        self.assertFalse(os.path.exists(self.stamp))

    def test_the_pinned_identity_is_recorded(self):
        result = self.run_make("9.5.0")
        self.assertEqual(0, result.returncode, result.stdout)
        self.assertIn("compiled", result.stdout)
        self.assertTrue(os.path.exists(self.object))
        with open(self.stamp) as handle:
            self.assertEqual("fake arm-elf-eabi-gcc 9.5.0",
                             handle.read().strip())

    def test_a_missing_compiler_names_the_variable_to_set(self):
        self.toolchain = os.path.join(self.directory, "missing")
        result = self.run_make("9.5.0")
        self.assertNotEqual(0, result.returncode)
        self.assertIn("no compiler at", result.stdout)
        self.assertIn("set DEN_TOOLCHAIN=", result.stdout)
        self.assertFalse(os.path.exists(self.object))


if __name__ == "__main__":
    unittest.main(verbosity=2)
