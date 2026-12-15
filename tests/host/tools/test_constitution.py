#!/usr/bin/env python3
"""test_constitution.py — the root Makefile is the one copy (§13.8, §13.11).

The root carries DEN_WARN, DEN_CODEGEN, DEN_ARCH, DEN_PIN and DEN_FORBIDDEN
before it includes a fragment, and no fragment defines any of them. This suite
reads the root's block, den_gates.py's flag lists and den_check.py's curated
sets, and asserts that they say the same thing.

What is proven:

  1. DEN_WARN, DEN_CODEGEN, DEN_ARCH and DEN_PIN are exactly the lists
     den_gates.py compiles with, so a lane and the pinned gate cannot disagree;
  2. DEN_FORBIDDEN_FLOAT and DEN_FORBIDDEN_DIVIDE are den_check.py's two curated
     sets, one arm each: every soft-float helper matches the float arm and no
     divide helper does, and the other way round. That is the property a lane
     gates on — §13.9 refuses a divide only inside a decoder, so the storage
     lane gates the float arm alone, and a name that crossed arms would make
     that gate refuse arithmetic §11.4 permits;
  3. DEN_FORBIDDEN is those two arms joined and nothing else: it matches every
     name in both sets and none of the allowed ones. __aeabi_lmul is absent on
     purpose — a 64-bit multiply is neither a float nor a divide;
  4. the suite receives the root's values through mk/tools.mk, both arms
     included (skipped when the suite is run without the fragment);
  5. den-require-pinned refuses a compiler whose version is not the pin before
     the first object is built, and records the identity of one that is with
     the DEN_PIN/DEN_WARN/DEN_CODEGEN/DEN_ARCH lines, so a flag change
     rewrites the stamp and rebuilds objects instead of leaving them stale.

No fragment is read here: they belong to their lanes, and a tools-owned suite
that goes red on another lane's rename is the cross-lane check §5 refuses. The
root's pattern was their union while they carried copies, which is why adopting
it strengthened a lane's check rather than losing a name.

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


def raw_variables(relative):
    """Every NAME := / ?= / = in a makefile, as written, last definition wins."""
    values = {}
    pattern = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*(?::=|\?=|=)\s*(.*)$")
    path = os.path.join(ROOT, relative)
    with open(path) as handle:
        for line in logical_lines(handle.read()):
            match = pattern.match(line)
            if match:
                values[match.group(1)] = match.group(2).strip()
    return values


REFERENCE = re.compile(r"\$\(([A-Za-z_][A-Za-z0-9_]*)\)")


def make_variable(relative, name):
    """The right-hand side of NAME as a recipe receives it.

    Continuations are joined and $(NAME) references are resolved, because
    DEN_FORBIDDEN is defined as its two arms joined with a bar: reading the raw
    text would compile a reference rather than the pattern grep is handed.
    References to something this file does not define — $(HOME), $(abspath …) —
    are left as they are; resolving make's function library is not this suite's
    job, and none of the values asserted here need it.
    """
    values = raw_variables(relative)
    if name not in values:
        raise AssertionError("%s defines no %s" % (relative, name))

    def expand(text, depth=0):
        if depth > 8:
            return text
        return REFERENCE.sub(
            lambda match: expand(values[match.group(1)], depth + 1)
            if match.group(1) in values else match.group(0),
            text)

    return expand(values[name])


class ForbiddenArms(unittest.TestCase):
    """§13.9's two rows have two scopes, and the root's pattern says which.

    "No soft-float helpers in the map" refuses floating point in any image.
    "Which objects call a divide helper" refuses a divide **inside a decoder**,
    and nothing else: __aeabi_uldivmod in den_hfs_volume.o and den_index.o and
    __aeabi_uidivmod in den_index_cache.o are §11.4's tens of cycles, not a
    finding. One pattern over both families is right for a decoder and too blunt
    for that lane, so the root keeps the two apart and recomposes the union for
    everyone who wants both rows. These tests are the proof that the arms are
    two: a name matches one or the other, and never both.
    """

    @classmethod
    def setUpClass(cls):
        cls.float_arm = make_variable("Makefile", "DEN_FORBIDDEN_FLOAT")
        cls.divide_arm = make_variable("Makefile", "DEN_FORBIDDEN_DIVIDE")
        cls.union = make_variable("Makefile", "DEN_FORBIDDEN")

    def test_the_float_arm_is_the_checker_s_float_set(self):
        pattern = re.compile(self.float_arm)
        helpers = sorted(den_check.FLOAT_SYMBOLS)
        missed = [name for name in helpers if pattern.search(name) is None]
        self.assertEqual(
            [], missed,
            "DEN_FORBIDDEN_FLOAT misses %d of %d soft-float helpers: %s"
            % (len(missed), len(helpers), " ".join(missed)))
        divides = sorted(den_check.DIVIDE_SYMBOLS)
        crossed = [name for name in divides if pattern.search(name) is not None]
        self.assertEqual(
            [], crossed,
            "DEN_FORBIDDEN_FLOAT matches %d of %d divide helpers (%s): the arm a "
            "lane may gate would refuse arithmetic §13.9 permits"
            % (len(crossed), len(divides), " ".join(crossed)))

    def test_the_divide_arm_is_the_checker_s_divide_set(self):
        pattern = re.compile(self.divide_arm)
        divides = sorted(den_check.DIVIDE_SYMBOLS)
        missed = [name for name in divides if pattern.search(name) is None]
        self.assertEqual(
            [], missed,
            "DEN_FORBIDDEN_DIVIDE misses %d of %d divide helpers: %s"
            % (len(missed), len(divides), " ".join(missed)))
        helpers = sorted(den_check.FLOAT_SYMBOLS)
        crossed = [name for name in helpers if pattern.search(name) is not None]
        self.assertEqual(
            [], crossed,
            "DEN_FORBIDDEN_DIVIDE matches %d of %d soft-float helpers (%s): a "
            "decoder's gate would then be reporting a float as a divide"
            % (len(crossed), len(helpers), " ".join(crossed)))

    def test_the_union_is_the_two_arms_joined(self):
        # Not a third hand-written list: the union *is* the two arms. A name
        # added to one arm is refused by everyone who reads the union, and a
        # name added by hand to the union alone would break this equality —
        # which is the drift a second list is.
        self.assertEqual("%s|%s" % (self.float_arm, self.divide_arm),
                         self.union)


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
        # The union is the two arms, and every lane's check reads it. A symbol
        # the copies refused before the adoption must still be refused; these
        # six are the ends of that family, not a second list of every symbol.
        pattern = re.compile(make_variable("Makefile", "DEN_FORBIDDEN"))
        for symbol in ("__aeabi_fadd", "__aeabi_ddiv", "__aeabi_uidiv",
                       "__floatunsidf", "__fixdfsi", "__divsi3"):
            self.assertIsNotNone(pattern.search(symbol), symbol)
        self.assertIsNone(pattern.search("__aeabi_lmul"))


class Wiring(unittest.TestCase):
    def test_the_suite_received_the_root_s_values(self):
        names = ("DEN_WARN", "DEN_CODEGEN", "DEN_ARCH", "DEN_PIN",
                 "DEN_FORBIDDEN", "DEN_FORBIDDEN_FLOAT", "DEN_FORBIDDEN_DIVIDE")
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
            lines = handle.read().splitlines()
        # The first line stays the compiler identity, exactly as recorded
        # before the flag lines were added: readers that take the identity
        # (and the bootloader's cmp against its temp stamp) keep working.
        self.assertEqual("fake arm-elf-eabi-gcc 9.5.0", lines[0])
        recorded = dict(line.split("=", 1) for line in lines[1:])
        for name in ("DEN_PIN", "DEN_WARN", "DEN_CODEGEN", "DEN_ARCH"):
            with self.subTest(variable=name):
                self.assertIn(name, recorded)
                # Make keeps a continuation line's indentation in the value;
                # flags are whitespace-separated, so compare words.
                self.assertEqual(
                    " ".join(make_variable("Makefile", name).split()),
                    " ".join(recorded[name].split()))

    def test_a_missing_compiler_names_the_variable_to_set(self):
        self.toolchain = os.path.join(self.directory, "missing")
        result = self.run_make("9.5.0")
        self.assertNotEqual(0, result.returncode)
        self.assertIn("no compiler at", result.stdout)
        self.assertIn("set DEN_TOOLCHAIN=", result.stdout)
        self.assertFalse(os.path.exists(self.object))


if __name__ == "__main__":
    unittest.main(verbosity=2)
