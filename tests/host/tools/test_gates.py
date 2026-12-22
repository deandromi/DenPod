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
     running the script as a process and reading `$?`;
  9. §12.2 after the 2026-11-27 decision: a same-layer include is allowed across
     directories of one root (the shared/board <-> shared/hal shape), while a
     layer-up include still refuses, a layer-below include is still allowed, and
     the boot chain may not take a formats header just because both are layer 4;
 10. §3.1.2's duplicate-basename refusal: two headers with one name under shared/
     are refused, one per name is allowed, and bootloader/main.h with
     firmware/main.h is not a duplicate because each program is its own root.
     The gates report it, so `make checks` sees it.
 11. §13.4's closed list does not depend on a qualifier: `__asm__ volatile (`
     outside the HAL is an asm finding that reaches the gates verdict, the bare
     spelling still refuses, and the HAL's inline assembly is still allowed.
  12. the static gates are the registry's `needs == "none"` checks, so an eighth
      check does not need a second list in den_gates.py;
  13. `compile_pinned` reads the object it just built with `nm -u` and refuses a
      soft-float helper anywhere and a divide helper in a decoder, with no extra
      compile; a failed nm is that gate's finding and not a skip;
  14. `expected.txt` refuses a duplicated `gate|path` line instead of letting the
      second silently replace the first;
  15. the gates leave no `build-gates` directory in a tree judged with `--at
      none`; the objects go to a temporary directory and are removed.

Run: make -f mk/tools.mk tools-test
"""

import contextlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKS = os.path.abspath(os.path.join(HERE, "..", "..", "..", "tools", "checks"))
sys.path.insert(0, CHECKS)

import den_check  # noqa: E402
import den_gates  # noqa: E402

# The root's DEN_TOOLCHAIN when mk/tools.mk runs the suite; the checker's
# default when it is run directly. One value, so a lane's override is the one
# the pinned tests and the build both use.
TOOLCHAIN = os.environ.get("DEN_TOOLCHAIN") or den_gates.DEFAULT_TOOLCHAIN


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

    def test_a_duplicated_line_is_an_error_rather_than_a_late_override(self):
        # The first line would silently lose to the second, so a recorded
        # finding could change its message without anyone editing the message.
        path = self.write("layers|a.c|the message|owner|because\n"
                          "layers|a.c|another message|owner|because\n")
        with self.assertRaises(SystemExit):
            den_gates.load_expected(path)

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
        # A global commit.gpgsign=true would make the probe commit ask for a
        # signature this fixture has no key for, so the repo says no itself.
        _git(self.repo, "config", "commit.gpgsign", "false")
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


@unittest.skipUnless(shutil.which("git"), "no git on this machine")
class ExpectationSource(unittest.TestCase):
    """The expectation belongs to what is judged, not to the checkout.

    An uncommitted edit to the working tree's expected.txt used to change the
    verdict on a ref that never contained it -- the same shared-checkout fault
    the export exists to prevent. These cases judge a commit whose recorded
    expectation the working tree has since edited.
    """

    GHOST = "asm|firmware/ghost.c|ghost message|tools|recorded in the commit\n"

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory, True)
        self.repo = os.path.join(self.directory, "repo")
        os.makedirs(self.repo)
        _git(self.repo, "init", "-q")
        _git(self.repo, "config", "user.email", "probe@example.invalid")
        _git(self.repo, "config", "user.name", "probe")
        _git(self.repo, "config", "commit.gpgsign", "false")
        self.write("tools/checks/expected.txt", "# committed expectation\n" + self.GHOST)
        _git(self.repo, "add", "tools/checks/expected.txt")
        _git(self.repo, "commit", "-q", "-m", "one")

    def write(self, name, text):
        path = os.path.join(self.repo, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def run_gates(self, *argv):
        stdout = io.StringIO()
        with mock.patch.object(sys, "argv", ["den_gates.py"] + list(argv)), \
                contextlib.redirect_stdout(stdout):
            code = den_gates.main()
        return code, stdout.getvalue()

    def test_a_ref_is_judged_against_its_own_committed_expectation(self):
        # The working tree deletes the recorded line, uncommitted. Judging
        # HEAD must still see the commit's record: the ghost finding is FIXED
        # in the commit's tree, and the expectation named is the export's.
        self.write("tools/checks/expected.txt", "# edited, not committed\n")
        code, output = self.run_gates("--repo", self.repo, "--at", "HEAD",
                                      "--skip-compile")
        self.assertEqual(0, code, output)
        self.assertIn("FIXED", output)
        self.assertIn("firmware/ghost.c", output)
        expectation = [line for line in output.splitlines()
                       if "expectation:" in line]
        self.assertEqual(1, len(expectation), output)
        named = expectation[0].split("expectation:", 1)[1].strip()
        self.assertNotEqual(os.path.join(self.repo, "tools", "checks",
                                         "expected.txt"), named)
        self.assertTrue(named.endswith(os.path.join("tools", "checks",
                                                    "expected.txt")), named)

    def test_the_working_tree_keeps_the_scripts_own_expectation(self):
        # --at none judges the directory, so the script's beside-it file is
        # the expectation, as before.
        code, output = self.run_gates("--repo", self.repo, "--at", "none",
                                      "--skip-compile")
        self.assertEqual(0, code, output)
        self.assertIn("expectation: %s"
                      % os.path.join(os.path.dirname(den_gates.__file__),
                                     "expected.txt"), output)

    def test_an_explicit_expected_file_wins(self):
        chosen = os.path.join(self.directory, "chosen.txt")
        with open(chosen, "w") as handle:
            handle.write(self.GHOST)
        code, output = self.run_gates("--repo", self.repo, "--at", "HEAD",
                                      "--skip-compile", "--expected", chosen)
        self.assertEqual(0, code, output)
        self.assertIn("expectation: %s" % chosen, output)
        self.assertIn("FIXED", output)


class Fixture(unittest.TestCase):
    """A temporary tree that den_check.py's own functions read directly."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.tree = os.path.join(self.directory, "tree")

    def tearDown(self):
        shutil.rmtree(self.directory)

    def write(self, name, text="#"):
        path = os.path.join(self.tree, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(text)
        return path


class Layers(Fixture):
    """§12.2 after the 2026-11-27 decision: the layer is the unit."""

    def test_a_same_layer_include_is_allowed_across_directories(self):
        # Exactly the shapes §8's decision legalizes: shared/board <-> shared/hal,
        # and the state log's den_block.h beside it in shared/services/storage.
        self.write("shared/hal/den_hw.h")
        self.write("shared/board/6g/den_board.c",
                   '#include "den_hw.h"\n')
        self.write("shared/services/storage/den_block.h")
        self.write("shared/services/state/den_state_log.c",
                   '#include "den_block.h"\n')
        self.assertEqual([], den_check.check_layers(self.tree))

    def test_a_layer_up_include_is_still_refused(self):
        self.write("shared/ui/den_ui.h")
        self.write("shared/services/den_client.c",
                   '#include "den_ui.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertIn("layer 3 includes layer 6", offences[0].message)
        self.assertIn("shared/ui/den_ui.h", offences[0].message)

    def test_a_layer_below_is_still_allowed(self):
        self.write("shared/core/den_core.h")
        self.write("shared/hal/den_hw.c",
                   '#include "den_core.h"\n')
        self.assertEqual([], den_check.check_layers(self.tree))

    def test_the_bootloader_may_not_take_a_formats_header(self):
        # bootloader/ and shared/formats/ both carry the number 4 in the one-way
        # arrow, but §12.2 links the boot chain 1-3 only.
        self.write("shared/formats/index/den_index.h")
        self.write("bootloader/den_boot_client.c",
                   '#include "den_index.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertIn("layer 4 includes layer 4", offences[0].message)
        self.assertIn("shared/formats/index/den_index.h", offences[0].message)


class Duplicates(Fixture):
    """§3.1.2: shared/ is one library, so one header name is one module."""

    def test_two_headers_with_one_name_under_shared_are_refused(self):
        first = self.write("shared/services/state/den_crc32c.h")
        second = self.write("shared/services/storage/den_crc32c.h")
        offences = den_check.check_duplicates(self.tree)
        self.assertEqual(2, len(offences))
        messages = {os.path.relpath(item.where, self.tree): item.message
                    for item in offences}
        self.assertIn("den_crc32c.h",
                      messages["shared/services/state/den_crc32c.h"])
        self.assertIn("shared/services/storage/den_crc32c.h",
                      messages["shared/services/state/den_crc32c.h"])
        self.assertIn("shared/services/state/den_crc32c.h",
                      messages["shared/services/storage/den_crc32c.h"])
        self.assertEqual(
            [first, second],
            sorted(item.where for item in offences))

    def test_one_header_per_name_under_shared_is_allowed(self):
        self.write("shared/core/den_err.h")
        self.write("shared/services/state/den_state_log.h")
        self.assertEqual([], den_check.check_duplicates(self.tree))

    def test_the_two_programs_entry_header_is_not_a_duplicate(self):
        # bootloader/ and firmware/ are the two programs of §12.2, each its own
        # root. Their main.h is by design; the check reads shared/ only.
        self.write("bootloader/main.h")
        self.write("firmware/main.h")
        self.assertEqual([], den_check.check_duplicates(self.tree))


class Asm(Fixture):
    """§13.4's closed list does not depend on a qualifier, or on its spelling.

    The MP3 landing carried four `asm volatile (` blocks and the gate stayed
    quiet, because the pattern demanded the opening parenthesis immediately
    after the keyword. These are the spellings on either side of the HAL
    boundary, where §13.4 permits inline assembly.
    """

    def test_plain_asm_outside_the_hal_is_still_refused(self):
        self.write("bootloader/den_boot.c",
                   'static void den_fixture(void) { asm ("nop"); }\n')
        self.assertEqual(1, len(den_check.check_asm(self.tree)))

    def test_every_qualified_spelling_outside_the_hal_is_refused(self):
        for spelling in ("asm volatile (", "__asm__ volatile (",
                         "asm __volatile__ (", "__asm__ __volatile__ ("):
            self.write("bootloader/den_boot.c",
                       'static void den_fixture(void) { %s"nop"); }\n'
                       % spelling)
            self.assertEqual(1, len(den_check.check_asm(self.tree)), spelling)

    def test_asm_volatile_inside_the_hal_is_allowed(self):
        self.write("shared/hal/den_barrier.c",
                   'static void den_fixture(void) '
                   '{ asm volatile ("" ::: "memory"); }\n')
        self.assertEqual([], den_check.check_asm(self.tree))


class Process(unittest.TestCase):
    """The number `make checks` reads, read from a shell and not from a function.

    The fault §3.1.4 records was between the parts: every lane passed alone and the
    merged tree was never built. So the contract is checked the way the Makefile
    consumes it — run the script, read `$?`.
    """

    LAYER = ("layers|shared/services/den_client.c|layer 3 includes layer 6 "
             "(shared/ui/den_ui.h): §12.2 allows only the layers below"
             "|owner|the fixture, and nothing in the tree\n")

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.tree = os.path.join(self.directory, "tree")
        for path in ("shared/hal", "shared/services", "shared/ui"):
            os.makedirs(os.path.join(self.tree, path))
        self.write("shared/ui/den_ui.h", "\n")
        self.write("shared/services/den_client.h", "\n")
        self.write("shared/services/den_client.c",
                   '#include "den_client.h"\n'
                   '#include "den_ui.h"\n'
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
        self.assertIn(b"den_client.c", result.stdout)

    def test_a_recorded_finding_is_green(self):
        result = self.gates(self.LAYER)
        self.assertEqual(0, result.returncode)
        self.assertIn(b"gates: 1 known finding(s), 0 new, 0 fixed",
                      result.stdout)

    def test_a_duplicate_basename_reaches_the_gates_verdict(self):
        # §3.1.2's refusal has to be wired into the gates, not only into
        # den_check.py, or `make checks` would never see it.
        self.write("shared/hal/den_twin.h", "\n")
        self.write("shared/services/den_twin.h", "\n")
        result = self.gates(self.LAYER)
        self.assertEqual(1, result.returncode)
        self.assertIn(b"NEW", result.stdout)
        self.assertIn(b"duplicates", result.stdout)
        self.assertIn(b"shared/hal/den_twin.h", result.stdout)
        self.assertIn(b"shared/services/den_twin.h", result.stdout)

    def test_asm_volatile_reaches_the_gates_verdict(self):
        # §13.4's list does not depend on a qualifier, so a `__asm__ volatile (`
        # block outside the HAL has to be a NEW asm finding, not a quiet pass.
        os.makedirs(os.path.join(self.tree, "bootloader"))
        self.write("bootloader/den_boot.h", "\n")
        self.write("bootloader/den_boot.c",
                   '#include "den_boot.h"\n'
                   'static void den_fixture(void) '
                   '{ __asm__ volatile ("nop"); }\n')
        result = self.gates(self.LAYER)
        self.assertEqual(1, result.returncode)
        self.assertIn(b"NEW      asm", result.stdout)
        self.assertIn(b"bootloader/den_boot.c", result.stdout)

    def test_a_fixed_entry_is_green_with_a_nag_rather_than_red(self):
        ghost = self.LAYER.replace("den_client.c", "den_ghost.c")
        result = self.gates(self.LAYER, ghost)
        self.assertEqual(0, result.returncode)
        self.assertIn(b"FIXED", result.stdout)
        self.assertIn(b"delete this line from expected.txt", result.stdout)

    def test_the_static_gates_are_the_registry_s_tree_only_checks(self):
        # den_gates.py may not grow a second list of gates: the registry in
        # den_check.py decides which checks need no build input.
        self.assertEqual(
            [check.name for check in den_check.CHECKS if check.needs == "none"],
            [check.name for check in den_gates.STATIC_CHECKS])

    @unittest.skipUnless(
        os.path.exists(os.path.join(TOOLCHAIN,
                                    "arm-elf-eabi-gcc")),
        "no pinned compiler on this machine (§13.11)")
    def test_the_gates_leave_no_build_directory_in_the_tree(self):
        # §13.11's compiler writes an object per source. In `--at none` mode the
        # old path put them in <tree>/build-gates and left them there; a gate
        # that judges a folder must not add to it.
        tree = os.path.join(self.directory, "clean")
        os.makedirs(os.path.join(tree, "shared", "core"))
        with open(os.path.join(tree, "shared", "core", "den_good.h"), "w") as h:
            h.write("#ifndef DEN_GOOD_H\n#define DEN_GOOD_H\n#endif\n")
        with open(os.path.join(tree, "shared", "core", "den_good.c"), "w") as c:
            c.write('#include "den_good.h"\n'
                    "unsigned den_good(void) { return 1u; }\n")
        expected = os.path.join(self.directory, "clean-expected.txt")
        with open(expected, "w") as handle:
            handle.write("# nothing recorded\n")
        result = subprocess.run(
            [sys.executable, den_gates.__file__, "--repo", tree, "--at", "none",
             "--expected", expected,
             "--cc", os.path.join(TOOLCHAIN,
                                  "arm-elf-eabi-gcc"),
             "--nm", os.path.join(TOOLCHAIN,
                                  "arm-elf-eabi-nm")],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(0, result.returncode,
                         result.stdout.decode("utf-8", "replace"))
        self.assertFalse(os.path.exists(os.path.join(tree, "build-gates")))


@unittest.skipUnless(os.path.exists(os.path.join(TOOLCHAIN,
                                                 "arm-elf-eabi-gcc")),
                     "no pinned compiler on this machine (§13.11)")
class Pinned(unittest.TestCase):
    """The gate must refuse a real fault and allow a real file."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        os.makedirs(os.path.join(self.directory, "shared", "probe"))
        self.cc = os.path.join(TOOLCHAIN, "arm-elf-eabi-gcc")
        self.out = os.path.join(self.directory, "build")
        os.makedirs(self.out)

    def tearDown(self):
        shutil.rmtree(self.directory)

    def write(self, name, text):
        return self.write_at("shared/probe/" + name, text)

    def write_at(self, relative, text):
        path = os.path.join(self.directory, *relative.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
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

    def test_a_soft_float_reference_is_a_symbols_finding(self):
        # The object compiles; the symbol it asks libgcc for is the fault. This
        # is the scan that costs no second compile, and it covers every source.
        self.write("symbol.c",
                   "extern float __aeabi_fmul(float, float);\n"
                   "float den_symbol(float a, float b) "
                   "{ return __aeabi_fmul(a, b); }\n")
        findings, _ = den_gates.compile_pinned(self.directory, self.cc, self.out)
        symbols = [item for item in findings
                   if item.gate == "symbols"
                   and item.path == "shared/probe/symbol.c"]
        self.assertEqual(1, len(symbols))
        self.assertIn("__aeabi_fmul", symbols[0].message)

    def test_a_divide_is_refused_in_a_decoder_and_reported_elsewhere(self):
        # §13.9's row is a divide inside a decoder; HFS+ and the index divide by
        # design, so the same symbol outside a decoder is not a refusal here.
        self.write_at("shared/formats/decoders/den_div.c",
                      "extern unsigned __aeabi_uidiv(unsigned, unsigned);\n"
                      "unsigned den_div(unsigned a, unsigned b) "
                      "{ return __aeabi_uidiv(a, b); }\n")
        self.write_at("shared/core/den_div.c",
                      "extern unsigned __aeabi_uidiv(unsigned, unsigned);\n"
                      "unsigned den_div(unsigned a, unsigned b) "
                      "{ return __aeabi_uidiv(a, b); }\n")
        findings, _ = den_gates.compile_pinned(self.directory, self.cc, self.out)
        paths = [item.path for item in findings if item.gate == "symbols"]
        self.assertEqual(["shared/formats/decoders/den_div.c"], paths)
        self.assertIn("__aeabi_uidiv", findings[0].message)

    def test_a_failed_nm_is_a_symbols_finding_not_a_skip(self):
        # nm is how the object's symbols are known. If it fails, the gate knows
        # nothing about the object, which is a finding and not a clean pass.
        self.write("clean.c", "unsigned den_clean(void) { return 1u; }\n")
        findings, _ = den_gates.compile_pinned(self.directory, self.cc, self.out,
                                               nm=shutil.which("false"))
        symbols = [item for item in findings if item.gate == "symbols"]
        self.assertEqual(["shared/probe/clean.c"],
                         [item.path for item in symbols])
        self.assertIn("could not be read", symbols[0].message)


if __name__ == "__main__":
    unittest.main(verbosity=2)
