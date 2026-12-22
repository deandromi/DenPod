#!/usr/bin/env python3
"""test_stack.py - proves that den_stack.py can measure, and can refuse.

AGENTS.md §5 and §13.15's spirit: a check nobody has seen refuse is a check in
an unknown state. Every fixture here is a tiny ARM program compiled and linked
with the pinned arm-elf-eabi-gcc 9.5.0, so the analyzer is exercised against the
real .su format, the real disassembly and the real call graph - not against a
hand-written imitation of them.

What is proven:

  1. a three-function chain measures the exact sum of the three frames, in the
     exact call order, and every frame is at least the buffer it holds;
  2. a runtime VLA is refused: its .su qualifier is `dynamic`, and no static
     number is honest;
  3. an image over its budget is refused, and the chain names both functions;
  4. mutual recursion is refused with the cycle path;
  5. an indirect call through a function pointer is reported, and a sibling
     tail call still contributes the callee's frame to the depth;
  6. the real bootloader and firmware are measured by the CLI: the bootloader is
     clean and inside 16 KiB; the firmware is inside 64 KiB with zero dynamic
     frames and no recursion. The firmware's unresolved indirect calls make its
     depth a lower bound (proven is false) rather than a refusal -- there is no
     --allow-indirect flag, and whether one should exist is the owner's policy
     choice, not this suite's;
  7. a .su path with a colon in it is parsed from the right, and
     `dynamic,bounded` is not refused while bare `dynamic` is.

Run: python3 -m unittest tests/host/tools/test_stack.py -v
     (or: make -f mk/tools.mk tools-test)
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
CHECKS = os.path.join(REPO, "tools", "checks")
DEN_STACK = os.path.join(CHECKS, "den_stack.py")
sys.path.insert(0, CHECKS)

import den_stack  # noqa: E402

# The root's DEN_TOOLCHAIN when mk/tools.mk runs the suite; the tool's default
# when it is run directly. One value, so a lane's override is the one both use.
TOOLCHAIN = os.environ.get("DEN_TOOLCHAIN") or den_stack.DEFAULT_TOOLCHAIN
GCC = os.path.join(TOOLCHAIN, "arm-elf-eabi-gcc")
OBJDUMP = os.path.join(TOOLCHAIN, "arm-elf-eabi-objdump")
NM = os.path.join(TOOLCHAIN, "arm-elf-eabi-nm")
HAVE_TOOLCHAIN = all(os.path.exists(tool) for tool in (GCC, OBJDUMP, NM))

ARCH = ["-mcpu=arm926ej-s", "-marm", "-mno-thumb-interwork", "-mfloat-abi=soft"]

FIXTURE_FLAGS = ARCH + [
    "-O2", "-ffreestanding", "-fno-builtin", "-nostdinc",
    "-ffunction-sections", "-fdata-sections",
    "-fno-stack-protector", "-fno-unwind-tables",
    "-fno-asynchronous-unwind-tables",
]


def _run(command, **kwargs):
    return subprocess.run(command, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kwargs)


class Fixture(unittest.TestCase):
    """One tiny ARM program, compiled and linked in its own temporary tree."""

    def setUp(self):
        self.directory = tempfile.mkdtemp(prefix="den-stack-")
        self.addCleanup(shutil.rmtree, self.directory, True)
        self.elf = None
        self.su = None

    def build(self, source, root, extra_flags=()):
        source_path = os.path.join(self.directory, "fixture.c")
        with open(source_path, "w") as handle:
            handle.write(source)
        include = _run([GCC, "-print-file-name=include"]).stdout.decode().strip()
        obj = os.path.join(self.directory, "fixture.o")
        compile_command = ([GCC] + FIXTURE_FLAGS + list(extra_flags)
                           + ["-isystem", include, "-fstack-usage",
                              "-c", source_path, "-o", obj])
        compiled = _run(compile_command)
        if compiled.returncode != 0:
            raise AssertionError("fixture did not compile:\n%s\n%s"
                                 % (" ".join(compile_command),
                                    compiled.stderr.decode()))
        self.elf = os.path.join(self.directory, "fixture.elf")
        link_command = ([GCC] + ARCH
                        + ["-nostdlib", "-Wl,--gc-sections", "-Wl,-e," + root,
                           "-o", self.elf, obj])
        linked = _run(link_command)
        if linked.returncode != 0:
            raise AssertionError("fixture did not link:\n%s\n%s"
                                 % (" ".join(link_command),
                                    linked.stderr.decode()))
        self.su = os.path.splitext(obj)[0] + ".su"
        self.assertTrue(os.path.exists(self.su), "no .su beside the object")
        return self.elf, self.su

    def analyze(self, source, root, budget=16384, extra_flags=(), **kwargs):
        self.build(source, root, extra_flags)
        return den_stack.analyze_elf(self.elf, [self.su], [root], budget,
                                     OBJDUMP, nm=NM, **kwargs)

    def frames(self):
        """function -> frame, from the .su file this fixture produced."""
        frames = {}
        for entry in den_stack.parse_su_file(self.su):
            frames.setdefault(entry.function, entry.frame)
        return frames


@unittest.skipUnless(HAVE_TOOLCHAIN,
                     "the pinned arm-elf-eabi toolchain is not installed")
class StaticChain(Fixture):
    SOURCE = """
volatile char *den_sink;

__attribute__((noinline)) int chain_leaf(int x)
{
    volatile char buffer[64];
    buffer[0] = (char)x;
    den_sink = buffer;
    return buffer[0];
}

__attribute__((noinline)) int chain_middle(int x)
{
    volatile char buffer[96];
    buffer[0] = (char)chain_leaf(x);
    den_sink = buffer;
    return buffer[0];
}

__attribute__((noinline)) int chain_root(int x)
{
    volatile char buffer[128];
    buffer[0] = (char)chain_middle(x);
    den_sink = buffer;
    return buffer[0];
}
"""

    def test_exact_static_chain(self):
        analysis = self.analyze(self.SOURCE, "chain_root")
        names = [step["function"] for step in analysis.chain]
        self.assertEqual(["chain_root", "chain_middle", "chain_leaf"], names)
        frames = self.frames()
        self.assertGreaterEqual(frames["chain_leaf"], 64)
        self.assertGreaterEqual(frames["chain_middle"], 96)
        self.assertGreaterEqual(frames["chain_root"], 128)
        self.assertEqual(sum(frames[name] for name in names), analysis.depth)
        self.assertEqual(analysis.depth, analysis.chain[-1]["cumulative"])
        self.assertTrue(analysis.proven)
        self.assertEqual([], analysis.recursion)


@unittest.skipUnless(HAVE_TOOLCHAIN,
                     "the pinned arm-elf-eabi toolchain is not installed")
class Refusals(Fixture):
    def test_refuses_dynamic_vla(self):
        source = """
volatile char *den_sink;

__attribute__((noinline)) int vla_leaf(int n)
{
    volatile char buffer[n];
    buffer[0] = (char)n;
    den_sink = buffer;
    return buffer[0];
}

__attribute__((noinline)) int vla_root(int n)
{
    return vla_leaf(n) + 1;
}
"""
        with self.assertRaises(den_stack.StackRefusal) as raised:
            self.analyze(source, "vla_root")
        message = str(raised.exception)
        self.assertIn("dynamic", message)
        self.assertIn("vla_leaf", message)
        qualifiers = [entry.qualifier
                      for entry in den_stack.parse_su_file(self.su)
                      if entry.function == "vla_leaf"]
        self.assertTrue(any(den_stack.is_unbounded_dynamic(q)
                            for q in qualifiers))

    def test_refuses_budget_exceeded(self):
        source = """
volatile char *den_sink;

__attribute__((noinline)) int budget_leaf(int x)
{
    volatile char buffer[200];
    buffer[0] = (char)x;
    den_sink = buffer;
    return buffer[0];
}

__attribute__((noinline)) int budget_root(int x)
{
    volatile char buffer[200];
    buffer[0] = (char)budget_leaf(x);
    den_sink = buffer;
    return buffer[0];
}
"""
        analysis = self.analyze(source, "budget_root", budget=256)
        self.assertTrue(analysis.over_budget)
        self.assertGreater(analysis.depth, 256)
        with self.assertRaises(den_stack.StackRefusal) as raised:
            analysis.require_budget()
        message = str(raised.exception)
        self.assertIn("budget_root", message)
        self.assertIn("budget_leaf", message)

    def test_refuses_recursion(self):
        source = """
__attribute__((noinline)) int ping(int x);
__attribute__((noinline)) int pong(int x);

__attribute__((noinline)) int pong(int x)
{
    if (x <= 0)
        return 0;
    return ping(x - 1) + 1;
}

__attribute__((noinline)) int ping(int x)
{
    if (x <= 0)
        return 0;
    return pong(x - 1) + 1;
}

__attribute__((noinline)) int recursion_root(int x)
{
    return ping(x);
}
"""
        with self.assertRaises(den_stack.StackRefusal) as raised:
            self.analyze(source, "recursion_root")
        message = str(raised.exception)
        self.assertIn("recursion", message)
        self.assertIn("ping", message)
        self.assertIn("pong", message)


@unittest.skipUnless(HAVE_TOOLCHAIN,
                     "the pinned arm-elf-eabi toolchain is not installed")
class IndirectAndTail(Fixture):
    SOURCE = """
typedef int (*den_fn)(int);

volatile char *den_sink;

__attribute__((noinline)) int indirect_target(int x)
{
    volatile char buffer[48];
    buffer[0] = (char)x;
    den_sink = buffer;
    return buffer[0];
}

__attribute__((noinline)) int indirect_caller(den_fn fn, int x)
{
    return fn(x);
}

__attribute__((noinline)) int tail_caller(int x)
{
    return indirect_target(x);
}

__attribute__((noinline)) int indirect_root(den_fn fn, int x)
{
    int value = indirect_caller(fn, x);
    return tail_caller(value);
}
"""

    def test_indirect_and_tail_call(self):
        analysis = self.analyze(self.SOURCE, "indirect_root")
        callers = [item.caller for item in analysis.indirect]
        self.assertIn("indirect_caller", callers)
        self.assertTrue(analysis.indirect)
        names = [step["function"] for step in analysis.chain]
        self.assertIn("tail_caller", names)
        self.assertIn("indirect_target", names)
        self.assertLess(names.index("tail_caller"),
                        names.index("indirect_target"))
        frames = self.frames()
        self.assertGreaterEqual(frames["indirect_target"], 48)
        self.assertGreaterEqual(
            analysis.depth, frames["tail_caller"] + frames["indirect_target"])
        # TOOL-05: an unresolved indirect call makes the depth a lower bound.
        self.assertFalse(analysis.proven)


@unittest.skipUnless(HAVE_TOOLCHAIN,
                     "the pinned arm-elf-eabi toolchain is not installed")
class RealImages(unittest.TestCase):
    """The CLI over the real tree - the number the linker scripts promise."""

    def setUp(self):
        self.directory = tempfile.mkdtemp(prefix="den-stack-real-")
        self.addCleanup(shutil.rmtree, self.directory, True)

    def run_stack(self, *arguments):
        return subprocess.run(
            [sys.executable, DEN_STACK] + list(arguments), cwd=REPO,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=1800)

    def test_real_denpod_images(self):
        boot_json = os.path.join(self.directory, "boot.json")
        result = self.run_stack("--only", "bootloader", "--json", boot_json,
                                "--quiet")
        self.assertEqual(0, result.returncode,
                         result.stderr.decode() + result.stdout.decode())
        with open(boot_json) as handle:
            boot = json.load(handle)["bootloader"]
        for key in ("depth", "budget", "chain", "top_frames", "indirect",
                    "dynamic", "recursion"):
            self.assertIn(key, boot)
        self.assertGreater(boot["depth"], 0)
        self.assertLessEqual(boot["depth"], 16384)
        self.assertEqual([], boot["dynamic"])
        self.assertEqual([], boot["recursion"])

        default_json = os.path.join(self.directory, "fw-default.json")
        default = self.run_stack("--only", "firmware", "--json", default_json,
                                 "--quiet")
        self.assertEqual(0, default.returncode,
                         default.stderr.decode() + default.stdout.decode())
        with open(default_json) as handle:
            firmware = json.load(handle)["firmware"]
        for key in ("depth", "budget", "chain", "top_frames", "indirect",
                    "dynamic", "recursion"):
            self.assertIn(key, firmware)
        self.assertGreater(firmware["depth"], 0)
        self.assertLessEqual(firmware["depth"], 65536)
        self.assertEqual([], firmware["dynamic"])
        self.assertEqual([], firmware["recursion"])
        # TOOL-05: unresolved indirect calls make the depth a lower bound.
        self.assertFalse(firmware["proven"])
        self.assertGreater(firmware["indirect_count"], 0)


class SuFormat(unittest.TestCase):
    """The parser's own edges, with no compiler involved."""

    def test_a_colon_in_the_path_is_split_from_the_right(self):
        entries = den_stack.parse_su_text(
            "C:/src/den_file.c:41:7:den_function\t96\tstatic\n")
        self.assertEqual(1, len(entries))
        entry = entries[0]
        self.assertEqual("C:/src/den_file.c", entry.path)
        self.assertEqual(41, entry.line)
        self.assertEqual(7, entry.column)
        self.assertEqual("den_function", entry.function)
        self.assertEqual(96, entry.frame)
        self.assertEqual("static", entry.qualifier)

    def test_bounded_dynamic_is_not_unbounded(self):
        self.assertTrue(den_stack.is_unbounded_dynamic("dynamic"))
        self.assertFalse(den_stack.is_unbounded_dynamic("dynamic,bounded"))
        self.assertFalse(den_stack.is_unbounded_dynamic("static"))

    def test_clone_suffixes_strip_until_stable(self):
        self.assertEqual("den_ui_router",
                         den_stack.base_function_name("den_ui_router.constprop.0"))
        self.assertEqual("den_mp3_feed",
                         den_stack.base_function_name("den_mp3_feed.isra.0.cold"))
        self.assertEqual("plain", den_stack.base_function_name("plain"))


class MakeVariablesExitStatus(unittest.TestCase):
    """A make that failed is not a database of the build's flags (§13.8).

    `make -n -p` used to have its output parsed even when make exited
    non-zero, so a broken makefile measured an image with flags that were
    never the build's. The exit status is now checked first.
    """

    def makefile(self, directory, text):
        path = os.path.join(directory, "fixture.mk")
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def test_a_broken_makefile_raises_instead_of_parsing_its_output(self):
        with tempfile.TemporaryDirectory() as directory:
            makefile = self.makefile(
                directory, "all:\n\t@true\n$(error this makefile is broken)\n")
            with self.assertRaises(den_stack.StackRefusal) as caught:
                den_stack.make_variables(directory, "toolchain", makefile, "all")
            self.assertIn("exited", str(caught.exception))

    def test_a_working_makefile_still_returns_its_variables(self):
        with tempfile.TemporaryDirectory() as directory:
            makefile = self.makefile(
                directory, "DEN_WARN := -Wall\nall:\n\t@true\n")
            variables = den_stack.make_variables(
                directory, "toolchain", makefile, "all")
            self.assertEqual("-Wall", variables.get("DEN_WARN"))


class NonNodeAttribution(unittest.TestCase):
    """A disassembly block whose symbol is not a node owns no edges.

    The scanner used to leave `current` at the previous node when a block's
    symbol was unknown, so a ghost block's calls were charged to a function
    that never executed them — inflating the measured depth of the image.
    """

    def test_a_ghost_block_s_calls_are_not_attributed_to_the_previous_node(self):
        with tempfile.TemporaryDirectory() as directory:
            su = os.path.join(directory, "fixture.su")
            with open(su, "w") as handle:
                handle.write("main.c:1:1:main\t32\tstatic\n"
                             "helper.c:1:1:helper\t64\tstatic\n")
            symbols = {"main": (0x1000, 0x20), "helper": (0x2000, 0x10)}
            # main makes no calls; the only `bl helper` sits in a block whose
            # symbol the symbol table never described.
            blocks = [("main", []),
                      ("ghost", [(0x3000, "bl", "2000 <helper>")])]
            with mock.patch.object(den_stack, "elf_symbols",
                                   return_value=symbols), \
                 mock.patch.object(den_stack, "disassemble",
                                   return_value=blocks):
                analysis = den_stack.analyze_elf(
                    "fixture.elf", [su], ["main"], 16384, "objdump", nm="nm")
            self.assertEqual(32, analysis.depth)
            self.assertEqual(["main"],
                             [step["function"] for step in analysis.chain])

    def test_a_real_node_s_calls_are_still_attributed(self):
        # Control: the same call inside a block that IS a node must count.
        with tempfile.TemporaryDirectory() as directory:
            su = os.path.join(directory, "fixture.su")
            with open(su, "w") as handle:
                handle.write("main.c:1:1:main\t32\tstatic\n"
                             "helper.c:1:1:helper\t64\tstatic\n")
            symbols = {"main": (0x1000, 0x20), "helper": (0x2000, 0x10)}
            blocks = [("main", [(0x1000, "bl", "2000 <helper>")]),
                      ("helper", [])]
            with mock.patch.object(den_stack, "elf_symbols",
                                   return_value=symbols), \
                 mock.patch.object(den_stack, "disassemble",
                                   return_value=blocks):
                analysis = den_stack.analyze_elf(
                    "fixture.elf", [su], ["main"], 16384, "objdump", nm="nm")
            self.assertEqual(96, analysis.depth)


if __name__ == "__main__":
    unittest.main()
