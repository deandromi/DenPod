#!/usr/bin/env python3
"""test_gates.py — proves that den_gates.py can refuse.

AGENTS.md §5 and §13.15's spirit: a check nobody has seen refuse is a check in an
unknown state. The boot lane's five checks each have a fixture they must reject;
this is the same idea for the two repo-wide gates, and it is why `make tools-test`
exists.

What is proven:

  1. the verdict's four answers — known, new, changed, fixed — are distinguished;
  2. two findings in one file merge instead of hiding each other;
  3. a path in a finding is relative, so an expectation survives a move;
  4. a compiler diagnostic loses its path and line number, so a blank line added
     above a fault does not invalidate the expectation;
  5. `expected.txt` refuses a line it cannot parse rather than skipping it;
  6. the pinned gate really refuses a source that includes <string.h>, really
     refuses a warning (because §13.8's set has -Werror), and really allows a clean
     file. Without (6) the gate could pass by finding nothing;
  7. the gate judges a commit and not the folder: an uncommitted edit is left out
     of what it reads, and the ref decides the content. This is the property the
     shared checkout needs — three lanes saving into one tree made the findings
     change between two runs of the same command;
  8. the exit code `make checks` reads is the one the verdict describes, proven by
     running the script as a process and reading `$?`.

Run: make -f mk/tools.mk tools-test
"""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKS = os.path.abspath(os.path.join(HERE, "..", "..", "..", "tools", "checks"))
sys.path.insert(0, CHECKS)

import den_gates  # noqa: E402


def recorded(message="a reason", owner="storage"):
    return {"message": message, "owner": owner, "reason": "because"}


class Verdict(unittest.TestCase):
    def test_a_recorded_finding_is_known(self):
        found = den_gates.merge([den_gates.Finding("layers", "a.c", "a reason")])
        new, changed, fixed = den_gates.verdict(
            found, {("layers", "a.c"): recorded()})
        self.assertEqual([], new)
        self.assertEqual([], changed)
        self.assertEqual([], fixed)

    def test_an_unrecorded_finding_is_new(self):
        found = den_gates.merge([
            den_gates.Finding("layers", "a.c", "a reason"),
            den_gates.Finding("pinned", "b.c", "string.h"),
        ])
        new, changed, fixed = den_gates.verdict(
            found, {("layers", "a.c"): recorded()})
        self.assertEqual([("pinned", "b.c")], [item.key() for item in new])
        self.assertEqual([], changed)
        self.assertEqual([], fixed)

    def test_a_recorded_finding_that_is_gone_is_fixed(self):
        new, changed, fixed = den_gates.verdict(
            {}, {("pinned", "b.c"): recorded()})
        self.assertEqual([], new)
        self.assertEqual([], changed)
        self.assertEqual([("pinned", "b.c")], fixed)

    def test_a_changed_message_is_not_known(self):
        found = den_gates.merge([den_gates.Finding("pinned", "b.c", "now")])
        new, changed, fixed = den_gates.verdict(
            found, {("pinned", "b.c"): recorded("was")})
        self.assertEqual([], new)
        self.assertEqual(1, len(changed))
        self.assertEqual("was", changed[0][1])
        self.assertEqual("now", changed[0][0].message)

    def test_the_same_path_in_two_gates_is_two_findings(self):
        found = den_gates.merge([
            den_gates.Finding("layers", "a.c", "first"),
            den_gates.Finding("pinned", "a.c", "second"),
        ])
        new, _, _ = den_gates.verdict(found, {("layers", "a.c"): recorded("first")})
        self.assertEqual([("pinned", "a.c")], [item.key() for item in new])


class Merge(unittest.TestCase):
    def test_two_faults_in_one_file_are_both_kept(self):
        merged = den_gates.merge([
            den_gates.Finding("layers", "a.c", "includes layer 2"),
            den_gates.Finding("layers", "a.c", "includes layer 3"),
        ])
        self.assertEqual(1, len(merged))
        message = merged[("layers", "a.c")].message
        self.assertIn("layer 2", message)
        self.assertIn("layer 3", message)

    def test_the_same_fault_twice_is_not_repeated(self):
        merged = den_gates.merge([
            den_gates.Finding("layers", "a.c", "same"),
            den_gates.Finding("layers", "a.c", "same"),
        ])
        self.assertEqual("same", merged[("layers", "a.c")].message)


class Paths(unittest.TestCase):
    def test_a_path_under_the_judged_tree_loses_its_prefix(self):
        self.assertEqual("shared/hal/x.c",
                         den_gates._relative("./shared/hal/x.c", "."))
        self.assertEqual("shared/hal/x.c",
                         den_gates._relative("/tmp/tree/shared/hal/x.c", "/tmp/tree"))

    def test_a_diagnostic_loses_its_path_and_line(self):
        line = ("shared/formats/hfsplus/den_hfs_btree.c:12:10: fatal error: "
                "string.h: No such file or directory")
        self.assertEqual("string.h: No such file or directory",
                         den_gates._diagnostic_message(line))


class Expected(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.directory)

    def write(self, text):
        path = os.path.join(self.directory, "expected.txt")
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def test_comments_and_blank_lines_are_ignored(self):
        path = self.write("# a comment\n\nlayers|a.c|the message|owner|because\n")
        expected = den_gates.load_expected(path)
        self.assertEqual({("layers", "a.c")}, set(expected))
        self.assertEqual("the message", expected[("layers", "a.c")]["message"])

    def test_a_short_line_is_an_error_rather_than_a_silent_skip(self):
        with self.assertRaises(SystemExit):
            den_gates.load_expected(self.write("layers|a.c|owner\n"))

    def test_a_missing_file_is_an_empty_expectation(self):
        self.assertEqual({}, den_gates.load_expected(
            os.path.join(self.directory, "nope.txt")))


def _git(directory, *args):
    subprocess.run(["git", "-C", directory] + list(args), check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


@unittest.skipUnless(shutil.which("git"), "no git on this machine")
class Export(unittest.TestCase):
    """§3.1.4: the gate judges a commit. This proves it is the commit."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.repo = os.path.join(self.directory, "repo")
        os.makedirs(self.repo)
        _git(self.repo, "init", "-q")
        _git(self.repo, "config", "user.email", "probe@example.invalid")
        _git(self.repo, "config", "user.name", "probe")
        self.write("a.c", "committed\n")
        _git(self.repo, "add", "a.c")
        _git(self.repo, "commit", "-q", "-m", "one")
        self.exported = []

    def tearDown(self):
        shutil.rmtree(self.directory)
        for directory in self.exported:
            shutil.rmtree(directory, ignore_errors=True)

    def write(self, name, text):
        path = os.path.join(self.repo, name)
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def export(self, ref):
        directory = den_gates.export_ref(self.repo, ref)
        self.exported.append(directory)
        return directory

    def read(self, directory, name):
        with open(os.path.join(directory, name)) as handle:
            return handle.read()

    def test_an_uncommitted_edit_is_left_behind(self):
        self.write("a.c", "edited, not committed\n")
        exported = self.export("HEAD")
        self.assertEqual("committed\n", self.read(exported, "a.c"))
        self.assertEqual("edited, not committed\n", self.read(self.repo, "a.c"))

    def test_the_ref_decides_what_is_exported(self):
        self.write("b.c", "later\n")
        _git(self.repo, "add", "b.c")
        _git(self.repo, "commit", "-q", "-m", "two")
        now = den_gates.export_ref(self.repo, "HEAD")
        self.exported.append(now)
        before = den_gates.export_ref(self.repo, "HEAD~1")
        self.exported.append(before)
        self.assertTrue(os.path.exists(os.path.join(now, "b.c")))
        self.assertFalse(os.path.exists(os.path.join(before, "b.c")))

    def test_a_ref_that_does_not_exist_is_refused_rather_than_exported_empty(self):
        with self.assertRaises(subprocess.CalledProcessError):
            den_gates.export_ref(self.repo, "no-such-ref")

    def test_commit_of_answers_and_says_unknown_when_it_cannot(self):
        short = subprocess.run(["git", "-C", self.repo, "rev-parse", "--short", "HEAD"],
                               check=True, stdout=subprocess.PIPE).stdout.decode().strip()
        self.assertEqual(short, den_gates.commit_of(self.repo, "HEAD"))
        self.assertEqual("unknown", den_gates.commit_of(self.repo, "no-such-ref"))
        self.assertEqual("unknown",
                         den_gates.commit_of(os.path.join(self.directory, "nope"), "HEAD"))


class Process(unittest.TestCase):
    """The number `make checks` reads, read from a shell and not from a function.

    The fault §3.1.4 records was between the parts: every lane passed alone and the
    merged tree was never built. So the contract is checked the way the Makefile
    consumes it — run the script, read `$?`.
    """

    LAYER = ("layers|shared/board/6g/den_board_6g.c|layer 2 includes layer 2 "
             "(shared/hal/den_hw.h): §12.2 allows only the layers below"
             "|owner|the fixture, and nothing in the tree\n")

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.tree = os.path.join(self.directory, "tree")
        for path in ("shared/hal", "shared/board/6g"):
            os.makedirs(os.path.join(self.tree, path))
        self.write("shared/hal/den_hw.h", "\n")
        self.write("shared/board/6g/den_board_6g.h", "\n")
        self.write("shared/board/6g/den_board_6g.c",
                   '#include "den_board_6g.h"\n'
                   '#include "den_hw.h"\n'
                   "unsigned den_probe(void) { return 1u; }\n")
        self.expected = os.path.join(self.directory, "expected.txt")

    def tearDown(self):
        shutil.rmtree(self.directory)

    def write(self, name, text):
        path = os.path.join(self.tree, name)
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def gates(self, *lines):
        with open(self.expected, "w") as handle:
            for line in lines:
                handle.write(line)
        return subprocess.run([sys.executable, den_gates.__file__,
                               "--repo", self.tree, "--at", "none",
                               "--skip-compile", "--expected", self.expected],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def test_a_new_finding_is_red(self):
        result = self.gates("# nothing recorded\n")
        self.assertEqual(1, result.returncode)
        self.assertIn(b"NEW", result.stdout)
        self.assertIn(b"den_board_6g.c", result.stdout)

    def test_a_recorded_finding_is_green(self):
        result = self.gates(self.LAYER)
        self.assertEqual(0, result.returncode)
        self.assertIn(b"gates: 1 known finding(s), 0 new, 0 fixed",
                      result.stdout)

    def test_a_fixed_entry_is_green_with_a_nag_rather_than_red(self):
        ghost = self.LAYER.replace("den_board_6g.c", "den_ghost.c")
        result = self.gates(self.LAYER, ghost)
        self.assertEqual(0, result.returncode)
        self.assertIn(b"FIXED", result.stdout)
        self.assertIn(b"delete this line from expected.txt", result.stdout)


@unittest.skipUnless(os.path.exists(os.path.join(den_gates.DEFAULT_TOOLCHAIN,
                                                 "arm-elf-eabi-gcc")),
                     "no pinned compiler on this machine (§13.11)")
class Pinned(unittest.TestCase):
    """The gate must refuse a real fault and allow a real file."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        os.makedirs(os.path.join(self.directory, "shared", "probe"))
        self.cc = os.path.join(den_gates.DEFAULT_TOOLCHAIN, "arm-elf-eabi-gcc")
        self.out = os.path.join(self.directory, "build")
        os.makedirs(self.out)

    def tearDown(self):
        shutil.rmtree(self.directory)

    def write(self, name, text):
        path = os.path.join(self.directory, "shared", "probe", name)
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def test_a_clean_source_is_allowed_and_string_h_is_refused(self):
        self.write("good.c", "#include <stdint.h>\n"
                             "uint32_t den_good(void) { return 1u; }\n")
        self.write("bad.c", "#include <string.h>\n"
                            "int den_bad(void) { return 0; }\n")
        findings, count = den_gates.compile_pinned(self.directory, self.cc, self.out)
        self.assertEqual(2, count)
        self.assertEqual(["shared/probe/bad.c"], [item.path for item in findings])
        self.assertIn("string.h", findings[0].message)

    def test_a_warning_is_a_refusal_because_the_flag_set_says_so(self):
        # §13.8: -Werror is not negotiable. An unused parameter is enough.
        self.write("warn.c", "unsigned den_warn(unsigned unused) { return 1u; }\n")
        findings, _ = den_gates.compile_pinned(self.directory, self.cc, self.out)
        self.assertEqual(["shared/probe/warn.c"], [item.path for item in findings])


if __name__ == "__main__":
    unittest.main(verbosity=2)
