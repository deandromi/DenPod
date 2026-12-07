#!/usr/bin/env python3
"""test_qemu.py -- the QEMU ARM926EJ-S runner, proved in both directions.

Two tests, and they are the two claims tools/qemu/den_qemu_run.py makes:

  1. the whole runner, as a user runs it: exit 0, the smoke suite's ALL PASS,
     the alignment self-test's DATA ABORT with FSR 0x1, and the bootloader and
     firmware ELF inspections;
  2. the same two executions through the module's own API, one at a time: the
     smoke ELF exits 0 after printing all nine subsystem markers, and the
     align-trap ELF really exits non-zero because the unaligned load faulted --
     a negative test that passes when nothing traps would prove nothing.

QEMU and the pinned toolchain are external: without either, the module skips
with a reason instead of pretending to have verified something.

Run: python3 -m unittest tests/host/tools/test_qemu.py -v
     (or `make -f mk/tools.mk tools-test`)
"""

import importlib.util
import os
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RUNNER = ROOT / "tools" / "qemu" / "den_qemu_run.py"


def load_runner():
    spec = importlib.util.spec_from_file_location("den_qemu_run", RUNNER)
    module = importlib.util.module_from_spec(spec)
    sys.modules["den_qemu_run"] = module
    spec.loader.exec_module(module)
    return module


den_qemu_run = load_runner()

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
        # The positive half: nine subsystems ran and said so.
        self.assertIn("QEMU-ARM926: ALL PASS", output)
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
        for number in range(1, 10):
            self.assertIn("[%d/9]" % number, smoke.output)
        self.assertIn("QEMU-ARM926: ALL PASS (9/9 subsystems)", smoke.output)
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
