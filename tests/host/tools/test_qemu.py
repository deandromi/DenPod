#!/usr/bin/env python3
"""test_qemu.py -- the QEMU ARM926EJ-S runner, proved in both directions.

Two tests, and they are the two claims tools/qemu/den_qemu_run.py makes:

  1. the whole runner, as a user runs it: exit 0, the smoke suite's ALL PASS,
     the alignment self-test's DATA ABORT with FSR 0x1, and the bootloader and
     firmware ELF inspections;
  2. the same two executions through the module's own API, one at a time: the
     smoke ELF exits 0 after printing all fifteen subsystem markers, and the
     align-trap ELF really exits non-zero because the unaligned load faulted --
     a negative test that passes when nothing traps would prove nothing.

QEMU and the pinned toolchain are external: without either, the module skips
with a reason instead of pretending to have verified something.

Run: python3 -m unittest tests/host/tools/test_qemu.py -v
     (or `make -f mk/tools.mk tools-test`)
"""

import contextlib
import importlib.util
import io
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RUNNER = ROOT / "tools" / "qemu" / "den_qemu_run.py"
IPOD_RUNNER = ROOT / "tools" / "qemu" / "den_ipod_qemu.py"


def load_runner(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


den_qemu_run = load_runner("den_qemu_run", RUNNER)
den_ipod_qemu = load_runner("den_ipod_qemu", IPOD_RUNNER)

try:
    TOOLCHAIN = den_qemu_run.find_toolchain(None)
except den_qemu_run.QemuCheckError:
    TOOLCHAIN = None
QEMU = den_qemu_run.find_qemu()

READY = TOOLCHAIN is not None and QEMU is not None
WHY_NOT = ("needs the pinned arm-elf-eabi toolchain and "
           "qemu-system-arm on this machine")


class QemuRunner(unittest.TestCase):
    @unittest.skipUnless(READY, WHY_NOT)
    def test_qemu_smoke_and_real_elf_inspection(self):
        """The runner end to end, as `make test` would call it."""
        environment = dict(os.environ)
        environment["DEN_TOOLCHAIN"] = str(TOOLCHAIN)
        result = subprocess.run(
            [sys.executable, str(RUNNER)],
            cwd=str(ROOT), env=environment,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, timeout=600)
        output = result.stdout
        self.assertEqual(0, result.returncode, output)
        # The positive half: fifteen subsystems ran and said so.
        self.assertIn("QEMU-ARM926: ALL PASS (15/15 subsystems)", output)
        # The negative half: the strict-alignment fault really fired.
        self.assertIn("DATA ABORT", output)
        self.assertIn("fsr=0x00000001", output)
        # The real ELFs, not only the QEMU ones.
        self.assertIn("bootloader.elf: PASS", output)
        self.assertIn("firmware.elf: PASS", output)

    @unittest.skipUnless(READY, WHY_NOT)
    def test_qemu_reports_positive_and_negative_checks(self):
        """Each ELF on its own: smoke passes, the align trap must abort."""
        elfs, _compiled = den_qemu_run.build_elfs(ROOT, TOOLCHAIN)

        smoke = den_qemu_run.run_qemu(
            QEMU, elfs["qemu_arm926_smoke.elf"], timeout=30.0)
        self.assertFalse(smoke.timed_out, smoke.output)
        self.assertEqual(0, smoke.returncode, smoke.output)
        for number in range(1, 16):
            self.assertIn("[%d/15]" % number, smoke.output)
        self.assertIn("QEMU-ARM926: ALL PASS (15/15 subsystems)", smoke.output)
        self.assertNotIn("FAIL", smoke.output)

        trap = den_qemu_run.run_qemu(
            QEMU, elfs["qemu_align_trap.elf"], timeout=30.0)
        self.assertFalse(trap.timed_out, trap.output)
        self.assertNotEqual(
            0, trap.returncode,
            "the unaligned ldr did not trap, so SCTLR.A is not enforcing "
            "strict alignment:\n%s" % trap.output)
        self.assertIn("DATA ABORT", trap.output)
        self.assertIn("fsr=0x00000001", trap.output)
        self.assertNotIn("did NOT trap", trap.output)

    def test_the_divide_gate_refuses_a_helper(self):
        """A gate nobody has seen refuse is a gate in an unknown state.

        The smoke ELF is the one that must carry no __aeabi_uldivmod: its
        sources are the 64-bit sector arithmetic and the HFS+ reader, and the
        pinned compiler is the one that decides. A fake nm prints the symbol,
        and verify_elf_symbols must refuse it -- otherwise the gate in the
        runner would be a check that only ever passes.
        """
        with tempfile.TemporaryDirectory() as directory:
            nm = Path(directory) / "nm"
            nm.write_text("#!/bin/sh\n"
                          "case \"$1\" in\n"
                          "-u) exit 0 ;;\n"
                          "esac\n"
                          "echo '00000000 T __aeabi_uldivmod'\n")
            nm.chmod(0o755)
            with self.assertRaises(den_qemu_run.QemuCheckError) as caught:
                den_qemu_run.verify_elf_symbols(nm, Path(directory) / "fake.elf")
        self.assertIn("divide helper", str(caught.exception))


def valid_frame(width=320, height=240):
    header = ("P6\n%d %d\n255\n" % (width, height)).encode("ascii")
    return header + bytes(width * height * 3)


class QemuFailureGates(unittest.TestCase):
    def run_ipod_main(self, root, script, session):
        stdout = io.StringIO()
        stderr = io.StringIO()
        with mock.patch.object(den_ipod_qemu, "find_qemu",
                               return_value="/fake/qemu"), \
                mock.patch.object(den_ipod_qemu, "qemu_supports_machine",
                                  return_value=True), \
                mock.patch.object(den_ipod_qemu, "tool_path",
                                  side_effect=lambda root, relative:
                                  Path(root) / relative), \
                mock.patch.object(den_ipod_qemu, "run_session",
                                  side_effect=session), \
                contextlib.redirect_stdout(stdout), \
                contextlib.redirect_stderr(stderr):
            result = den_ipod_qemu.main([
                "--root", str(root), "--build-dir", str(root / "out"),
                "--direct-firmware", "--no-build-images",
                "--script", script,
            ])
        return result, stdout.getvalue(), stderr.getvalue()

    def test_missing_firmware_bin_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            firmware = root / "build" / "firmware"
            firmware.mkdir(parents=True)
            (firmware / "firmware.elf").write_bytes(b"elf")
            with self.assertRaises(den_qemu_run.QemuCheckError) as caught:
                den_qemu_run.inspect_firmware(root, {})
        self.assertIn("firmware.bin is missing", str(caught.exception))

    def test_monitor_broken_pipe_is_refused_even_when_qemu_exits_zero(self):
        process = mock.Mock()
        process.stdin.write.side_effect = BrokenPipeError("closed")
        process.poll.return_value = 0
        process.wait.return_value = 0
        process.returncode = 0
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with mock.patch.object(den_ipod_qemu.subprocess, "Popen",
                                   return_value=process):
                with self.assertRaises(den_ipod_qemu.IpodQemuError) as caught:
                    den_ipod_qemu.run_session(
                        "/fake/qemu", root / "bootloader.elf", None,
                        [("key", "ret")], root / "qemu.log", timeout=5)
        self.assertIn("closed the monitor", str(caught.exception))

    def test_nonzero_qemu_exit_cannot_print_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            result, output, error = self.run_ipod_main(
                Path(directory), "quit", lambda *args, **kwargs: 1)
        self.assertEqual(1, result)
        self.assertNotIn("DenPod on QEMU iPod-Classic: PASS", output)
        self.assertIn("QEMU exited 1", error)

    def test_stale_dump_cannot_satisfy_a_session_that_wrote_nothing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dump = root / "root.ppm"
            dump.write_bytes(valid_frame())
            result, output, error = self.run_ipod_main(
                root, "dump %s; quit" % dump,
                lambda *args, **kwargs: 0)
            self.assertFalse(dump.exists())
        self.assertEqual(1, result)
        self.assertNotIn("DenPod on QEMU iPod-Classic: PASS", output)
        self.assertIn("was not written", error)

    def test_fresh_complete_dump_passes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dump = root / "root.ppm"

            def session(*args, **kwargs):
                dump.write_bytes(valid_frame())
                return 0

            result, output, error = self.run_ipod_main(
                root, "dump %s; quit" % dump, session)
        self.assertEqual(0, result, error)
        self.assertIn("frame:", output)
        self.assertIn("DenPod on QEMU iPod-Classic: PASS", output)

    def test_truncated_dump_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            dump = Path(directory) / "short.ppm"
            dump.write_bytes(valid_frame()[:-1])
            with self.assertRaises(den_ipod_qemu.IpodQemuError) as caught:
                den_ipod_qemu.frame_summary(dump)
        self.assertIn("expected exactly", str(caught.exception))

    def test_a_script_without_a_dump_cannot_print_pass(self):
        """A clean exit alone is not evidence: PASS needs a screendump."""
        with tempfile.TemporaryDirectory() as directory:
            result, output, error = self.run_ipod_main(
                Path(directory), "wait 0.01; key ret; quit",
                lambda *args, **kwargs: 0)
        self.assertEqual(1, result)
        self.assertNotIn("DenPod on QEMU iPod-Classic: PASS", output)
        self.assertIn("no screendump", error)


def seg(vaddr, filesz, memsz):
    return {"offset": 0, "vaddr": vaddr, "paddr": vaddr,
            "filesz": filesz, "memsz": memsz}


class BootloaderSegmentRules(unittest.TestCase):
    """The MOVE/TTB/STACK interval rules, without needing a toolchain.

    check_bootloader_segments is the pure heart of inspect_bootloader, so
    each interval rule is exercised here on crafted segment lists -- including
    the zero-fill segment that begins at or above WINDOW_TOP, which the
    lo < hi intersection used to let through unchecked.
    """

    ELF = "bootloader.elf"

    def assert_refused(self, segments, phrase):
        with self.assertRaises(den_qemu_run.QemuCheckError) as caught:
            den_qemu_run.check_bootloader_segments(self.ELF, segments)
        self.assertIn(phrase, str(caught.exception))

    def assert_allowed(self, segments):
        den_qemu_run.check_bootloader_segments(self.ELF, segments)

    def test_a_file_backed_segment_in_ttb_is_refused(self):
        self.assert_refused([seg(0x22038000, 0x100, 0x100)], "outside MOVE")

    def test_a_file_backed_segment_below_the_window_is_refused(self):
        self.assert_refused([seg(0x22020000, 0x900, 0x900)], "outside MOVE")

    def test_a_zero_fill_crossing_the_window_bottom_is_refused(self):
        self.assert_refused([seg(0x22020000, 0, 0x900)], "crosses the bottom")

    def test_a_zero_fill_straddling_move_and_ttb_is_refused(self):
        self.assert_refused([seg(0x22037F00, 0, 0x200)], "straddles")

    def test_a_zero_fill_straddling_ttb_and_stack_is_refused(self):
        self.assert_refused([seg(0x2203BF00, 0, 0x200)], "straddles")

    def test_a_zero_fill_straddling_the_window_top_is_refused(self):
        self.assert_refused([seg(0x22040000 - 0x100, 0, 0x200)],
                            "runs past the top")

    def test_a_zero_fill_beginning_at_the_window_top_is_refused(self):
        self.assert_refused([seg(0x22040000, 0, 0x1000)], "runs past the top")

    def test_a_zero_fill_beginning_above_the_window_top_is_refused(self):
        self.assert_refused([seg(0x22041000, 0, 0x1000)], "runs past the top")

    def test_a_huge_memsz_cannot_wrap_past_the_top(self):
        self.assert_refused([seg(0x22020800, 0, 0xFFFFFFFF)],
                            "runs past the top")

    def test_a_zero_fill_of_exactly_move_is_allowed(self):
        self.assert_allowed([seg(0x22020800, 0, 0x17800)])

    def test_a_zero_fill_of_exactly_ttb_is_allowed(self):
        self.assert_allowed([seg(0x22038000, 0, 0x4000)])

    def test_a_zero_fill_of_exactly_stack_is_allowed(self):
        self.assert_allowed([seg(0x2203C000, 0, 0x4000)])

    def test_a_zero_fill_in_dram_below_the_window_is_allowed(self):
        self.assert_allowed([seg(0x08800000, 0, 0x1000)])

    def test_a_file_backed_segment_inside_move_is_allowed(self):
        self.assert_allowed([seg(0x22020800, 0x100, 0x100)])


BOOT_ELF = ROOT / "build" / "bootloader" / "bootloader.elf"
READELF_TOOLS = None
if TOOLCHAIN is not None:
    READELF_TOOLS = {
        name: os.path.join(TOOLCHAIN, name)
        for name in ("arm-elf-eabi-readelf", "arm-elf-eabi-nm",
                     "arm-elf-eabi-objdump")}
HAVE_BOOT_ELF = (READELF_TOOLS is not None
                 and all(os.path.exists(tool) for tool in READELF_TOOLS.values())
                 and BOOT_ELF.is_file())


@unittest.skipUnless(HAVE_BOOT_ELF,
                     "needs the pinned toolchain and a built bootloader.elf")
class BootloaderIntervals(unittest.TestCase):
    """The MOVE/TTB/STACK interval rules, each crossing refused by name.

    The real bootloader ELF satisfies the entry, symbol and reset-branch
    checks; only the segment list is crafted, so each case isolates one
    interval rule. Every intersection is max/min, never a subtraction, so the
    huge-memsz case cannot wrap a comparison.
    """

    def setUp(self):
        self.real = den_qemu_run._load_segments(
            READELF_TOOLS["arm-elf-eabi-readelf"], str(BOOT_ELF))

    def seg(self, vaddr, filesz, memsz):
        return {"offset": 0, "vaddr": vaddr, "paddr": vaddr,
                "filesz": filesz, "memsz": memsz}

    def inspect_with(self, extra):
        with mock.patch.object(den_qemu_run, "_load_segments",
                               return_value=self.real + extra):
            return den_qemu_run.inspect_bootloader(str(ROOT), READELF_TOOLS)

    def assert_refused(self, extra, phrase):
        with self.assertRaises(den_qemu_run.QemuCheckError) as caught:
            self.inspect_with(extra)
        self.assertIn(phrase, str(caught.exception))

    def test_the_real_layout_passes(self):
        self.assertIn("PASS", self.inspect_with([]))

    def test_a_file_backed_segment_in_ttb_is_refused(self):
        self.assert_refused([self.seg(0x22038000, 0x100, 0x100)],
                            "outside MOVE")

    def test_a_file_backed_segment_below_the_window_is_refused(self):
        self.assert_refused([self.seg(0x22020000, 0x900, 0x900)],
                            "outside MOVE")

    def test_a_zero_fill_crossing_the_window_bottom_is_refused(self):
        self.assert_refused([self.seg(0x22020000, 0, 0x900)],
                            "crosses the bottom")

    def test_a_zero_fill_straddling_move_and_ttb_is_refused(self):
        self.assert_refused([self.seg(0x22037F00, 0, 0x200)], "straddles")

    def test_a_zero_fill_straddling_ttb_and_stack_is_refused(self):
        self.assert_refused([self.seg(0x2203BF00, 0, 0x200)], "straddles")

    def test_a_zero_fill_past_the_window_top_is_refused(self):
        self.assert_refused([self.seg(0x22040000 - 0x100, 0, 0x200)],
                            "runs past the top")

    def test_a_huge_memsz_cannot_wrap_past_the_top(self):
        self.assert_refused([self.seg(0x22020800, 0, 0xFFFFFFFF)],
                            "runs past the top")

    def test_a_zero_fill_of_exactly_ttb_is_allowed(self):
        self.assertIn("PASS", self.inspect_with(
            [self.seg(0x22038000, 0, 0x4000)]))

    def test_a_zero_fill_of_exactly_stack_is_allowed(self):
        self.assertIn("PASS", self.inspect_with(
            [self.seg(0x2203C000, 0, 0x4000)]))

    def test_a_zero_fill_in_dram_below_the_window_is_allowed(self):
        self.assertIn("PASS", self.inspect_with(
            [self.seg(0x08800000, 0, 0x1000)]))


class BuildImagesEnvironment(unittest.TestCase):
    """The recursive makes get the prepared toolchain, not the ambient one."""

    def capture(self, toolchain):
        captured = []

        def fake_run(command, **kwargs):
            captured.append((command, kwargs))

            class Result:
                returncode = 0
                stdout = ""
                stderr = ""
            return Result()

        with mock.patch.object(den_ipod_qemu.subprocess, "run", fake_run):
            den_ipod_qemu.build_images(ROOT, toolchain)
        return captured

    def test_the_toolchain_reaches_both_recursive_makes(self):
        captured = self.capture("/pinned/toolchain")
        self.assertEqual(2, len(captured))
        for command, kwargs in captured:
            self.assertEqual("make", command[0])
            self.assertEqual("/pinned/toolchain",
                             kwargs["env"].get("DEN_TOOLCHAIN"))

    def test_no_toolchain_injects_nothing(self):
        captured = self.capture(None)
        self.assertEqual(2, len(captured))
        for _command, kwargs in captured:
            self.assertNotIn("DEN_TOOLCHAIN", kwargs["env"])


class BootRecordsFreshness(unittest.TestCase):
    """qemu_boot_records.h must be what its generator writes today."""

    def fake_root(self, directory, header_bytes):
        root = Path(directory)
        (root / "tools" / "qemu").mkdir(parents=True)
        (root / "tests" / "host" / "boot").mkdir(parents=True)
        for relative in ("tools/qemu/den_qemu_records.py",
                         "tests/host/boot/bootimage.py",
                         "tests/host/boot/ed25519_ref.py"):
            source = ROOT / relative
            target = root / relative
            target.write_bytes(source.read_bytes())
        (root / "tools" / "qemu" / "qemu_boot_records.h").write_bytes(header_bytes)
        return root

    def test_the_checked_in_header_is_fresh(self):
        message = den_qemu_run.check_boot_records_fresh(str(ROOT))
        self.assertIn("fresh", message)

    def test_a_stale_header_is_refused(self):
        original = (ROOT / "tools" / "qemu" / "qemu_boot_records.h").read_bytes()
        with tempfile.TemporaryDirectory() as directory:
            root = self.fake_root(directory, original + b"\n/* stale */\n")
            with self.assertRaises(den_qemu_run.QemuCheckError) as caught:
                den_qemu_run.check_boot_records_fresh(str(root))
        self.assertIn("stale", str(caught.exception))

    def test_a_missing_header_is_refused_by_name(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tools" / "qemu").mkdir(parents=True)
            (root / "tests" / "host" / "boot").mkdir(parents=True)
            for relative in ("tools/qemu/den_qemu_records.py",
                             "tests/host/boot/bootimage.py",
                             "tests/host/boot/ed25519_ref.py"):
                (root / relative).write_bytes((ROOT / relative).read_bytes())
            with self.assertRaises(den_qemu_run.QemuCheckError) as caught:
                den_qemu_run.check_boot_records_fresh(str(root))
        self.assertIn("qemu_boot_records.h", str(caught.exception))


if __name__ == "__main__":
    unittest.main(verbosity=2)
