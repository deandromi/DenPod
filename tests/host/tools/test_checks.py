#!/usr/bin/env python3
"""test_checks.py — proves that den_check.py can refuse, and that it does so once.

AGENTS.md §5: a check nobody has seen refuse is a check in an unknown state. The
checks' own `selftest` is one proof; this suite is the other, and it is the one
`make tools-test` runs.

What is proven:

  1. the registry is the one list: the CLI's choices are its names, every entry
     has a run, a fixture and a need, and the four tree-only checks are exactly
     the ones the gates take as static gates;
  2. an include is resolved by path — the includer's own directory first, then
     the tree — so one name in two places is ambiguous and refused rather than
     silently resolved to whichever file the walk reached last;
  3. §12.2's roots: shared/ is below both programs, a program may not include
     another program, and firmware -> bootloader is the direction the layer
     numbers alone allowed;
  4. the own-header skip compares paths: firmware/main.c including
     ../bootloader/main.h is refused even though both files are called main.h;
  5. an unlayered root header is still allowed, and the same-layer allowance
     across directories of one root is unchanged;
  6. duplicates reads the same header index the resolver reads;
  7. a failed nm is a finding in check_divide, not a skip;
  8. §13.9's divide row is a decoder's and only a decoder's: an object that
     divides inside formats/decoders is refused, and the storage lane's
     dividing objects are reported in the same answer and not refused;
  9. the selftest runs one fixture set per registered check and exits 0;
 10. an include inside a comment or a proven-dead `#if 0` block is not an
     include, while an undetermined `#ifdef` keeps both branches active;
 11. §13.4's inline-assembly refusal sees the `__asm` and `__asm__ volatile`
     spellings outside the HAL and allows the same construct inside it;
 12. §11.4's float gate scans the firmware ELF too: a VFP opcode that exists
     only in the firmware image is refused, and the bootloader alone is clean.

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

import den_check  # noqa: E402

# The root's DEN_TOOLCHAIN when mk/tools.mk runs the suite; the checker's
# default when it is run directly. One value, as in test_gates.py.
TOOLCHAIN = os.environ.get("DEN_TOOLCHAIN") or den_check.DEFAULT_TOOLCHAIN
PINNED = os.path.join(TOOLCHAIN, "arm-elf-eabi-gcc")
PINNED_NM = os.path.join(TOOLCHAIN, "arm-elf-eabi-nm")

# The core the objects below are assembled for, from the same constitution the
# build reads. It matters only because an object for another core is not what a
# lane's check sees; the helper names are the subject, not the encoding.
ARCH = os.environ.get("DEN_ARCH", "-mcpu=arm926ej-s -marm").split()


class Fixture(unittest.TestCase):
    """A temporary tree, written one relative path at a time."""

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.tree = os.path.join(self.directory, "tree")

    def tearDown(self):
        shutil.rmtree(self.directory)

    def write(self, name, text="#"):
        path = os.path.join(self.tree, *name.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(text)
        return path


class Registry(unittest.TestCase):
    """§13.9's checks are one list, not four lists that have to agree."""

    def test_the_registry_is_the_one_list_of_checks(self):
        self.assertEqual(
            ["layers", "duplicates", "float", "divide", "size", "headers",
             "asm"],
            [check.name for check in den_check.CHECKS])

    def test_every_entry_has_a_run_a_fixture_and_a_need(self):
        for check in den_check.CHECKS:
            self.assertTrue(callable(check.run), check.name)
            self.assertTrue(callable(check.selftest), check.name)
            self.assertIn(check.needs, ("none", "elf", "objects", "ipod"),
                          check.name)

    def test_the_static_gates_are_the_checks_that_need_nothing(self):
        # den_gates.py takes exactly these, so an eighth check with needs "none"
        # reaches `make checks` without a second list to edit.
        self.assertEqual(
            ["layers", "duplicates", "headers", "asm"],
            [check.name for check in den_check.CHECKS
             if check.needs == "none"])

    def test_an_unknown_check_name_is_refused(self):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory)
        result = subprocess.run(
            [sys.executable, den_check.__file__, "--repo", directory, "den_gates"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual(2, result.returncode)
        self.assertIn(b"invalid choice", result.stdout)


class Resolve(Fixture):
    """An include names a file: the includer's directory, then the tree."""

    def test_the_includer_s_own_directory_wins(self):
        # Two headers called den_client.h; the one beside the .c is the one it
        # means. Resolving by basename made this depend on the walk order.
        self.write("shared/hal/den_client.h")
        self.write("shared/services/den_client.h")
        self.write("shared/hal/den_client.c", '#include "den_client.h"\n')
        self.assertEqual([], den_check.check_layers(self.tree))

    def test_an_ambiguous_include_is_refused(self):
        self.write("shared/hal/den_twin.h")
        self.write("firmware/den_twin.h")
        self.write("shared/services/den_client.c", '#include "den_twin.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertIn("more than one header", offences[0].message)
        self.assertIn("shared/hal/den_twin.h", offences[0].message)
        self.assertIn("firmware/den_twin.h", offences[0].message)

    def test_a_program_may_not_include_another_program(self):
        # bootloader/ is layer 4 and firmware/ is layer 7, so the layer numbers
        # alone allowed firmware -> bootloader. The roots do not.
        self.write("bootloader/den_records.h")
        self.write("firmware/main.h")
        self.write("firmware/main.c",
                   '#include "main.h"\n#include "den_records.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertIn("another program", offences[0].message)
        self.assertIn("bootloader/den_records.h", offences[0].message)

    def test_a_program_s_own_header_is_allowed_with_a_namesake_elsewhere(self):
        self.write("bootloader/main.h")
        self.write("firmware/main.h")
        self.write("firmware/main.c", '#include "main.h"\n')
        self.assertEqual([], den_check.check_layers(self.tree))

    def test_the_own_header_skip_compares_paths(self):
        # Both files are main.h, so a basename comparison would skip the include
        # as "its own header". The resolved path is bootloader's, and it is not.
        self.write("bootloader/main.h")
        self.write("firmware/main.h")
        self.write("firmware/main.c", '#include "../bootloader/main.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertIn("another program", offences[0].message)

    def test_shared_is_below_both_programs(self):
        # The target is an unlayered root header, so no layer number decides it.
        self.write("firmware/den_extra.h")
        self.write("shared/core/den_core.c", '#include "den_extra.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertIn("shared/ is below both programs", offences[0].message)
        self.assertIn("firmware/den_extra.h", offences[0].message)

    def test_an_unlayered_root_header_is_still_allowed(self):
        self.write("shared/den_shared.h")
        self.write("firmware/main.c", '#include "den_shared.h"\n')
        self.assertEqual([], den_check.check_layers(self.tree))

    def test_a_root_header_cannot_launder_a_higher_layer_include(self):
        self.write("shared/ui/den_ui.h")
        self.write("shared/den_common.h", '#include "ui/den_ui.h"\n')
        self.write("shared/core/den_core.c", '#include "den_common.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertEqual("shared/den_common.h",
                         os.path.relpath(offences[0].where, self.tree))
        self.assertIn("layer 1 includes layer 6", offences[0].message)

    def test_a_root_header_cannot_launder_formats_into_the_bootloader(self):
        self.write("shared/formats/index/den_index.h")
        self.write("shared/den_common.h", '#include "formats/index/den_index.h"\n')
        self.write("bootloader/den_boot_client.c", '#include "den_common.h"\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))
        self.assertEqual("shared/den_common.h",
                         os.path.relpath(offences[0].where, self.tree))
        self.assertIn("layer 1 includes layer 4", offences[0].message)

    def test_the_same_layer_allowance_across_directories_is_kept(self):
        self.write("shared/hal/den_hw.h")
        self.write("shared/board/6g/den_board.c", '#include "den_hw.h"\n')
        self.assertEqual([], den_check.check_layers(self.tree))


class Duplicates(Fixture):
    """§3.1.2: duplicates are refused by name, through the shared index."""

    def test_duplicates_and_the_resolver_read_one_index(self):
        first = self.write("shared/hal/den_twin.h")
        second = self.write("shared/services/den_twin.h")
        index = den_check.header_index(self.tree)
        self.assertEqual(sorted([first, second]),
                         sorted(index["den_twin.h"]))
        offences = den_check.check_duplicates(self.tree, index)
        self.assertEqual(sorted([first, second]),
                         sorted(item.where for item in offences))
        self.assertEqual(2, len(offences))


class Size(unittest.TestCase):
    """§13.9: the standalone gate uses MOVE, not the whole SRAM window."""

    def test_the_move_ceiling_is_enforced_independently_of_the_linker(self):
        with tempfile.NamedTemporaryFile(suffix=".ipod") as image:
            image.write(b"\0" * (den_check.HEADER_BYTES + 96256))
            image.flush()
            self.assertEqual([], den_check.check_size(image.name))

        with tempfile.NamedTemporaryFile(suffix=".ipod") as image:
            image.write(b"\0" * (den_check.HEADER_BYTES + 96257))
            image.flush()
            offences = den_check.check_size(image.name)
            self.assertEqual(1, len(offences))
            self.assertIn("the ceiling is 96256", offences[0].message)

    def test_a_file_shorter_than_the_header_is_refused(self):
        """A 0..7-byte file must not pass on a negative payload."""
        for size in (0, 1, den_check.HEADER_BYTES - 1):
            with tempfile.NamedTemporaryFile(suffix=".ipod") as image:
                image.write(b"\0" * size)
                image.flush()
                offences = den_check.check_size(image.name)
                self.assertEqual(1, len(offences), "size %d" % size)
                self.assertIn("shorter than the %d-byte header"
                              % den_check.HEADER_BYTES,
                              offences[0].message)

    def test_a_header_only_file_is_at_the_boundary_not_below_it(self):
        with tempfile.NamedTemporaryFile(suffix=".ipod") as image:
            image.write(b"\0" * den_check.HEADER_BYTES)
            image.flush()
            self.assertEqual([], den_check.check_size(image.name))


class DivideNm(unittest.TestCase):
    """§13.9: an object nm could not read has an unknown divide answer."""

    def test_a_failed_nm_is_a_finding_not_a_skip(self):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory)
        broken = os.path.join(directory, "broken.o")
        with open(broken, "w") as handle:
            handle.write("not an object\n")
        offences, _ = den_check.check_divide(directory, shutil.which("false"), None)
        self.assertEqual([broken], [item.where for item in offences])
        self.assertIn("could not be read", offences[0].message)


@unittest.skipUnless(os.path.exists(PINNED), "no pinned compiler on this machine (§13.11)")
class DivideScope(unittest.TestCase):
    """§13.9's divide row is a decoder's: the report is not the refusal.

    The storage lane is why that scope is written down rather than implied. Its
    objects — block arithmetic and the HFS+ and index readers — divide where
    the arithmetic needs it, and §11.4 prices a divide at tens of cycles rather
    than calling it a finding, so a check that refused every caller would
    refuse work the document permits. Two objects are assembled here with the
    program's own toolchain, one inside a decoder and one at each of those
    lanes' paths, and the verdict has to name all three in its report while
    refusing exactly the decoder.
    """

    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        self.objects = os.path.join(self.directory, "objects")

    def assemble(self, relative, symbol):
        """One object whose only undefined symbol is the helper it calls."""
        path = os.path.join(self.objects, relative)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        source = path[:-2] + ".s"
        with open(source, "w") as handle:
            handle.write("\t.text\n\t.globl\tden_probe\n"
                         "den_probe:\n\tbl\t%s\n\tbx\tlr\n" % symbol)
        subprocess.run([PINNED] + ARCH + ["-c", source, "-o", path], check=True)
        return path

    def test_a_decoder_is_refused_and_the_storage_objects_are_not(self):
        decoder = self.assemble("shared/formats/decoders/den_decoder.o",
                                "__aeabi_uidivmod")
        storage = self.assemble("shared/services/storage/den_divides.o",
                                "__aeabi_uldivmod")
        index = self.assemble("shared/formats/index/den_divides.o",
                              "__aeabi_uldivmod")
        offences, report = den_check.check_divide(self.objects, PINNED_NM, None)
        self.assertEqual([os.path.relpath(decoder, self.objects)],
                         [item.where for item in offences],
                         "\n".join(report))
        self.assertIn("a decoder divides (§11.4)", offences[0].message)

        # The same answer lists every caller, so the two storage divides are
        # visible in the output that refuses the decoder — reported, not hidden,
        # and not refused.
        text = "\n".join(report)
        self.assertIn("3 object(s) call", text)
        for path in (storage, index):
            self.assertIn(os.path.relpath(path, self.objects), text)
        self.assertIn("__aeabi_uldivmod", text)
        self.assertIn("__aeabi_uidivmod", text)


@unittest.skipUnless(os.path.exists(PINNED), "no pinned compiler on this machine (§13.11)")
class Selftest(unittest.TestCase):
    """The check's own fixtures, run as the build runs them."""

    def test_every_check_s_fixtures_run_and_pass(self):
        result = subprocess.run(
            [sys.executable, den_check.__file__, "selftest",
             "--cc", PINNED, "--nm", PINNED_NM],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        output = result.stdout.decode("utf-8", "replace")
        self.assertEqual(0, result.returncode, output)
        for check in den_check.CHECKS:
            self.assertIn("selftest %s/" % check.name, output)
        self.assertIn("selftest: 0 failure(s)", output)


class IncludeScan(Fixture):
    """An include the compiler never sees is not an include.

    The bare regex used to read `#include "x.h"` out of comments and out of
    `#if 0` blocks, refusing files over headers nobody included. Only what the
    scanner can prove dead is dropped; everything undetermined stays active.
    """

    def includes_of(self, name, text):
        path = self.write(name, text)
        return den_check.quoted_includes(path)

    def test_an_include_inside_a_line_comment_is_not_an_include(self):
        self.assertEqual(
            ["real.h"], self.includes_of(
                "firmware/a.c",
                '// #include "ghost.h"\n#include "real.h"\n'))

    def test_an_include_inside_a_block_comment_is_not_an_include(self):
        self.assertEqual(
            ["real.h"], self.includes_of(
                "firmware/a.c",
                '/* #include "ghost.h"\n   still comment */\n'
                '#include "real.h"\n'))

    def test_an_include_inside_if_0_is_not_an_include(self):
        self.assertEqual(
            ["real.h"], self.includes_of(
                "firmware/a.c",
                '#if 0\n#include "ghost.h"\n#endif\n#include "real.h"\n'))

    def test_a_nested_if_0_inside_if_0_stays_dead(self):
        self.assertEqual(
            [], self.includes_of(
                "firmware/a.c",
                '#if 0\n#if 1\n#include "ghost.h"\n#endif\n#endif\n'))

    def test_the_else_of_a_dead_if_0_is_still_read(self):
        self.assertEqual(
            ["live.h"], self.includes_of(
                "firmware/a.c",
                '#if 0\n#include "ghost.h"\n#else\n#include "live.h"\n#endif\n'))

    def test_an_undetermined_ifdef_keeps_both_branches_active(self):
        # The scanner cannot prove an #ifdef dead, so both branches stay: the
        # old scan-everything behaviour where death is not provable.
        self.assertEqual(
            ["a.h", "b.h"], self.includes_of(
                "firmware/a.c",
                '#ifdef FLAG\n#include "a.h"\n#else\n#include "b.h"\n#endif\n'))

    def test_a_comment_opener_inside_a_string_does_not_blank_the_file(self):
        self.assertEqual(
            ["real.h"], self.includes_of(
                "firmware/a.c",
                'const char *s = "/* not a comment";\n#include "real.h"\n'))


class AsmSpellings(Fixture):
    """§13.4's closed list does not depend on the keyword's spelling."""

    def offences_in(self, name, text):
        self.write(name, text)
        return den_check.check_asm(self.tree)

    def test_the_short_underscore_spelling_is_refused_outside_the_hal(self):
        offences = self.offences_in("firmware/a.c", '__asm ("nop");\n')
        self.assertEqual(1, len(offences))
        self.assertIn("inline assembly", str(offences[0]))

    def test_the_dunder_spelling_with_volatile_is_refused(self):
        offences = self.offences_in("firmware/a.c",
                                    '__asm__ volatile ("nop");\n')
        self.assertEqual(1, len(offences))

    def test_the_same_construct_inside_the_hal_is_allowed(self):
        self.assertEqual(
            [], self.offences_in("shared/hal/a.c", '__asm ("nop");\n'))


class FirmwareFloat(Fixture):
    """§11.4 binds both images: a firmware-only float opcode is a finding.

    The fake nm lists no symbols and the fake objdump prints one VFP
    instruction, but only for the path that names the firmware image — the
    fixture for an offence that exists in exactly one of the two ELFs.
    """

    def setUp(self):
        super().setUp()
        self.bin = os.path.join(self.directory, "bin")
        os.makedirs(self.bin)
        self.nm = self._tool("nm", "#!/bin/sh\nexit 0\n")
        self.objdump = self._tool(
            "objdump",
            "#!/bin/sh\n"
            "case \"$2\" in\n"
            "  *firmware*) printf '   1234:\\tee000a10\\tvmov.f32\\ts0, s0\\n' ;;\n"
            "esac\n"
            "exit 0\n")
        self.boot = self.write("bootloader.elf", "")
        self.firmware = self.write("firmware.elf", "")

    def _tool(self, name, text):
        path = os.path.join(self.bin, name)
        with open(path, "w") as handle:
            handle.write(text)
        os.chmod(path, 0o755)
        return path

    def context(self, firmware_elf):
        return den_check.Context(
            repo=self.tree, elf=self.boot, firmware_elf=firmware_elf,
            nm=self.nm, objdump=self.objdump)

    def test_a_firmware_only_float_opcode_is_refused(self):
        offences = den_check.run_float(self.context(self.firmware))
        self.assertEqual(1, len(offences))
        self.assertIn("firmware.elf", str(offences[0]))
        self.assertIn("vmov.f32", str(offences[0]))

    def test_the_same_bootloader_alone_is_clean(self):
        # Without --firmware-elf the firmware image is never disassembled,
        # which is exactly the hole this fixture guards.
        self.assertEqual([], den_check.run_float(self.context(None)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
