#!/usr/bin/env python3
"""test_tool_fixes.py — one refusal/behaviour case per TOOL-* fix and BOOT-04.

Each class names the fix it proves, in the spirit of AGENTS.md §5: a check
nobody has seen refuse is a check in an unknown state.

Run: make -f mk/tools.mk tools-test
"""

import contextlib
import fcntl
import importlib.util
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CHECKS = ROOT / "tools" / "checks"
IMAGE = ROOT / "tools" / "image"
sys.path.insert(0, str(CHECKS))
sys.path.insert(0, str(IMAGE))

import den_check  # noqa: E402
import den_fw_pack  # noqa: E402
import den_image  # noqa: E402
import den_key_gen  # noqa: E402
import den_stack  # noqa: E402

TOOLCHAIN = os.environ.get("DEN_TOOLCHAIN") or den_check.DEFAULT_TOOLCHAIN
PINNED = os.path.join(TOOLCHAIN, "arm-elf-eabi-gcc")
PINNED_NM = os.path.join(TOOLCHAIN, "arm-elf-eabi-nm")
ARCH = os.environ.get("DEN_ARCH", "-mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft").split()


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


run_fuzz = load_module("run_fuzz_tool_fixes", ROOT / "tools" / "fuzz" / "run_fuzz.py")
gallery = load_module(
    "den_screen_gallery_tool_fixes",
    ROOT / "tools" / "render" / "den_screen_gallery.py")


# --- TOOL-01 ---------------------------------------------------------------

@unittest.skipUnless(os.path.exists(PINNED), "no pinned compiler (§13.11)")
class Tool01FlatDecoder(unittest.TestCase):
    def assemble_flat(self, directory):
        path = os.path.join(directory, "den_probe.o")
        source = path[:-2] + ".s"
        with open(source, "w") as handle:
            handle.write("\t.text\n\t.globl\tden_probe\n"
                         "den_probe:\n\tbl\t__aeabi_uidivmod\n\tbx\tlr\n")
        subprocess.run([PINNED] + ARCH + ["-c", source, "-o", path], check=True)
        return path

    def test_flat_object_classified_by_decoder_stem(self):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory)
        self.assemble_flat(directory)
        # Without the stem set the flat path carries no formats/decoders…
        offences, _ = den_check.check_divide(directory, PINNED_NM, None)
        self.assertEqual([], offences)
        # …and with den_probe named as a decoder source it is refused.
        offences, _ = den_check.check_divide(
            directory, PINNED_NM, None, decoder_stems={"den_probe"})
        self.assertEqual(1, len(offences))
        self.assertIn("a decoder divides (§11.4)", offences[0].message)


# --- TOOL-02 ---------------------------------------------------------------

class Tool02FwPackWidths(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        self.payload = os.path.join(self.directory, "payload.bin")
        with open(self.payload, "wb") as handle:
            handle.write(b"\x00" * 704)
        self.out_bin = os.path.join(self.directory, "out.bin")

    def test_out_of_range_fields_refused_before_out_bin(self):
        cases = (
            (["--board-id", "0x100000000"], "--board-id"),
            (["--board-id=-1"], "--board-id"),
            (["--apple-sector", "0x10000000000000000"], "--apple-sector"),
            (["--apple-bytes", "0x100000000"], "--apple-bytes"),
            (["--key-id", "0x10000"], "--key-id"),
        )
        for extra, needle in cases:
            with self.subTest(extra=extra):
                with self.assertRaises(SystemExit) as caught:
                    den_fw_pack.main(
                        ["--bin", self.payload, "--out-bin", self.out_bin,
                         "--quiet"] + extra)
                self.assertIn("REFUSED:", str(caught.exception))
                self.assertIn(needle, str(caught.exception))
                self.assertFalse(os.path.exists(self.out_bin),
                                 "a refusal wrote --out-bin")

    def test_refusal_precedes_read_elf(self):
        missing_elf = os.path.join(self.directory, "missing.elf")
        with self.assertRaises(SystemExit) as caught:
            den_fw_pack.main(
                ["--elf", missing_elf, "--out-bin", self.out_bin,
                 "--board-id", "0x100000000", "--quiet"])
        self.assertIn("--board-id", str(caught.exception))
        self.assertFalse(os.path.exists(self.out_bin))

    def test_maximum_widths_are_accepted(self):
        code = den_fw_pack.main(
            ["--bin", self.payload, "--out-bin", self.out_bin, "--quiet",
             "--board-id", "0xffffffff", "--apple-bytes", "0xffffffff"])
        self.assertEqual(0, code)
        self.assertEqual(704, os.path.getsize(self.out_bin))

    def test_put_guards_width(self):
        block = bytearray(8)
        with self.assertRaises(SystemExit) as caught:
            den_fw_pack._put(block, 0, 1 << 32, 4)
        self.assertIn("does not fit", str(caught.exception))
        with self.assertRaises(SystemExit):
            den_fw_pack._put(block, 0, -1, 4)


# --- TOOL-03 ---------------------------------------------------------------

class Tool03NeedsEnforcement(unittest.TestCase):
    def run_check(self, *args):
        return subprocess.run(
            [sys.executable, den_check.__file__] + list(args),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def test_missing_needs_is_a_clean_usage_error(self):
        cases = (
            (["float"], "float requires --elf"),
            (["divide"], "divide requires --objects"),
            (["size"], "size requires --ipod"),
        )
        for args, needle in cases:
            with self.subTest(args=args):
                result = self.run_check(*args)
                self.assertEqual(2, result.returncode, result.stderr)
                self.assertIn(needle, result.stderr)
                self.assertNotIn("Traceback", result.stderr)
                self.assertNotIn("TypeError", result.stderr)


# --- TOOL-04 ---------------------------------------------------------------

class Tool04AngleIncludes(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        self.tree = os.path.join(self.directory, "tree")

    def write(self, name, text="#"):
        path = os.path.join(self.tree, *name.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as handle:
            handle.write(text)
        return path

    def test_in_repo_angle_include_up_a_layer_is_refused(self):
        self.write("shared/ui/den_ui.h")
        self.write("shared/services/den_client.c", '#include <den_ui.h>\n')
        offences = den_check.check_layers(self.tree)
        self.assertEqual(1, len(offences))

    def test_system_angle_includes_are_skipped(self):
        self.write("shared/services/den_client.c",
                   '#include <stdint.h>\n#include <stddef.h>\n'
                   '#include <stdbool.h>\n')
        self.assertEqual([], den_check.check_layers(self.tree))

    def test_in_repo_angle_include_below_a_layer_is_allowed(self):
        self.write("shared/core/den_core.h")
        self.write("shared/services/den_client.c", '#include <den_core.h>\n')
        self.assertEqual([], den_check.check_layers(self.tree))


# --- TOOL-05 ---------------------------------------------------------------

class Tool05Proven(unittest.TestCase):
    def analysis(self, indirect=(), recursion=()):
        return den_stack.Analysis(
            elf="probe.elf", budget=1024, roots=["root"], depth=2048,
            chain=[{"function": "root", "frame": 2048, "cumulative": 2048}],
            top_frames=[], indirect=list(indirect), ambiguities={},
            veneers=set(), root_depths={"root": 2048}, notes=[],
            recursion=list(recursion))

    def test_proven_only_without_recursion_and_indirect(self):
        indirect = den_stack.Indirect("root", "blx r3", 0x8000)
        self.assertTrue(self.analysis().proven)
        self.assertFalse(self.analysis(indirect=[indirect]).proven)
        self.assertFalse(self.analysis(recursion=[["root", "root"]]).proven)

    def test_wording_says_recursion_and_or_indirect(self):
        indirect = den_stack.Indirect("root", "blx r3", 0x8000)
        analysis = self.analysis(indirect=[indirect])
        with self.assertRaises(den_stack.StackRefusal) as caught:
            analysis.require_budget()
        self.assertIn("recursion and/or unresolved indirect calls",
                      str(caught.exception))
        out = io.StringIO()
        den_stack.print_report("probe", analysis, out=out)
        self.assertIn("recursion and/or unresolved indirect calls",
                      out.getvalue())


# --- TOOL-06 ---------------------------------------------------------------

class Tool06UnconditionalSubtargets(unittest.TestCase):
    def test_mk_recipes_have_no_existence_guards(self):
        text = (ROOT / "mk" / "tools.mk").read_text(encoding="utf-8")
        self.assertNotIn("[ -f build/ui/gen/den_ui_atlas.c ]", text)
        self.assertNotIn("[ -f build/bootloader/bootloader.elf ]", text)
        self.assertNotIn("[ -f build/firmware/firmware.elf ]", text)
        self.assertIn("\t@$(MAKE) --no-print-directory -f $(TOOLS_UI_MK) atlas", text)
        self.assertIn("\t@$(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image", text)
        self.assertIn("\t@$(MAKE) --no-print-directory -f $(TOOLS_FW_MK) firmware-image", text)

    def test_gallery_auto_build_is_not_behind_existence(self):
        text = (ROOT / "tools" / "render" / "den_screen_gallery.py").read_text(
            encoding="utf-8")
        auto = text.index("if args.auto_build:")
        exists = text.index("if not dylib.exists():")
        self.assertLess(auto, exists)
        self.assertIn('"firmware-sim"', text[auto:exists])


# --- TOOL-07 ---------------------------------------------------------------

class Tool07KeyGenLock(unittest.TestCase):
    def test_writes_proceed_under_lock_and_lock_file_remains(self):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory)
        lock_path = os.path.join(directory, ".den-key-gen.lock")
        holder = open(lock_path, "a+")
        self.addCleanup(holder.close)
        fcntl.flock(holder.fileno(), fcntl.LOCK_EX)
        outcome = {}

        def run():
            try:
                outcome["result"] = den_key_gen.write_outputs(directory)
            except BaseException as error:  # noqa: BLE001 - asserted below
                outcome["error"] = error

        thread = threading.Thread(target=run)
        thread.start()
        try:
            time.sleep(0.5)
            self.assertTrue(thread.is_alive(),
                            "write_outputs ran without waiting for the lock")
            self.assertFalse(
                os.path.exists(os.path.join(directory, "release.seed.hex")))
        finally:
            fcntl.flock(holder.fileno(), fcntl.LOCK_UN)
            holder.close()
        thread.join(timeout=30)
        self.assertFalse(thread.is_alive())
        self.assertNotIn("error", outcome)
        self.assertTrue(os.path.exists(os.path.join(directory, "release.seed.hex")))
        self.assertTrue(os.path.exists(lock_path),
                        "the lock file was removed on exit")


# --- TOOL-08 ---------------------------------------------------------------

class Tool08FuzzSignature(unittest.TestCase):
    def test_signature_includes_fuzz_dir_headers(self):
        header = run_fuzz.FUZZ_DIR / "den_fuzz_common.h"
        self.assertTrue(header.exists())
        info = header.stat()
        expected = "%s:%d:%d" % (header, info.st_mtime_ns, info.st_size)
        self.assertIn(expected, run_fuzz.target_signature("wav"))


# --- TOOL-09 ---------------------------------------------------------------

class Tool09ImageIo(unittest.TestCase):
    def test_missing_elf_refused_by_name(self):
        missing = os.path.join(tempfile.gettempdir(),
                               "denpod-definitely-missing-probe.elf")
        with self.assertRaises(SystemExit) as caught:
            den_image.read_elf_entry(missing)
        self.assertIn("REFUSED: %s:" % missing, str(caught.exception))

    def test_unwritable_output_refused_by_name(self):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory)
        elf = os.path.join(directory, "probe.elf")
        data = bytearray(den_image.ELF_HEADER_BYTES)
        data[0:4] = b"\x7fELF"
        data[4] = den_image.ELF32
        data[5] = den_image.ELFDATA2LSB
        struct.pack_into("<H", data, 18, den_image.EM_ARM)
        struct.pack_into("<I", data, den_image.ELF_ENTRY_OFFSET,
                         den_image.IMAGE_BASE)
        with open(elf, "wb") as handle:
            handle.write(bytes(data))
        payload = os.path.join(directory, "payload.bin")
        with open(payload, "wb") as handle:
            handle.write(struct.pack("<I", 0xEA000000) + b"\0" * 700)
        objcopy = os.path.join(directory, "objcopy")
        with open(objcopy, "w") as handle:
            handle.write("#!/usr/bin/env python3\nimport sys\n"
                         "with open(%r,'rb') as s, open(sys.argv[-1],'wb') as d:\n"
                         "    d.write(s.read())\n" % payload)
        os.chmod(objcopy, 0o755)
        out = os.path.join(directory, "no-such-dir", "probe.ipod")
        result = subprocess.run(
            [sys.executable, den_image.__file__, "--elf", elf, "--out", out,
             "--objcopy", objcopy],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.assertNotEqual(0, result.returncode)
        self.assertIn("REFUSED: %s:" % out, result.stderr)
        self.assertNotIn("Traceback", result.stderr)


# --- TOOL-10 ---------------------------------------------------------------

class Tool10BaselineVersion(unittest.TestCase):
    def check(self, document):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory)
        path = Path(directory) / "baseline.json"
        path.write_text(__import__("json").dumps(document), encoding="utf-8")
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            return gallery.check_baseline(
                path, [], None, None, Path(directory))

    def test_only_integer_version_1_is_a_baseline(self):
        self.assertEqual(2, self.check({"version": 2, "frames": {}}))
        self.assertEqual(2, self.check({"version": "1", "frames": {}}))
        self.assertEqual(2, self.check({"version": True, "frames": {}}))
        self.assertEqual(2, self.check({"frames": {}}))
        self.assertEqual(0, self.check({"version": 1, "frames": {}}))


# --- BOOT-04 ---------------------------------------------------------------

class Boot04PinStamp(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.directory)
        toolchain = os.path.join(self.directory, "bin")
        os.makedirs(toolchain)
        self.cc = os.path.join(toolchain, "arm-elf-eabi-gcc")
        with open(self.cc, "w") as handle:
            handle.write(
                "#!/bin/sh\n"
                'case "$1" in\n'
                '  -dumpversion) echo "${FAKE_VERSION:-9.5.0}" ;;\n'
                '  --version) echo "fake arm-elf-eabi-gcc '
                '${FAKE_VERSION:-9.5.0} ${FAKE_IDENTITY:-}" ;;\n'
                '  *) echo "fake compiler: $*" >&2; exit 2 ;;\n'
                'esac\n')
        os.chmod(self.cc, 0o755)
        self.toolchain = toolchain
        self.stamp = os.path.join(self.directory, "toolchain.stamp")
        self.object_path = os.path.join(self.directory, "object.o")
        self.source_path = os.path.join(self.directory, "object.c")
        # The fixture includes a copy of the root Makefile, so a test can
        # change a constitution flag in the copy — never the tracked tree —
        # and watch the stamp react.
        self.makefile_copy = os.path.join(self.directory, "Makefile")
        shutil.copy(ROOT / "Makefile", self.makefile_copy)
        with open(self.source_path, "w") as handle:
            handle.write("int den_probe(void) { return 0; }\n")
        with open(os.path.join(self.directory, "fixture.mk"), "w") as handle:
            handle.write(
                "DEN_CONSTITUTION_ONLY := 1\n"
                "include %s/Makefile\n\n"
                "object.o: object.c $(DEN_PIN_STAMP)\n"
                "\t@echo compiled\n"
                "\t@touch object.o\n" % self.directory)

    def run_make(self, identity):
        env = dict(os.environ)
        env["FAKE_VERSION"] = "9.5.0"
        env["FAKE_IDENTITY"] = identity
        env.pop("DEN_CONSTITUTION_ONLY", None)
        return subprocess.run(
            ["make", "--no-print-directory", "-f", "fixture.mk", "object.o",
             "DEN_TOOLCHAIN=" + self.toolchain,
             "DEN_PIN_STAMP=" + self.stamp],
            cwd=self.directory, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def stamp_lines(self):
        with open(self.stamp) as handle:
            return handle.read().splitlines()

    def flag_line(self, name):
        for line in self.stamp_lines()[1:]:
            key, _, value = line.partition("=")
            if key == name:
                return value
        self.fail("%s has no %s line" % (self.stamp, name))

    def set_codegen(self, old, new):
        with open(self.makefile_copy) as handle:
            text = handle.read()
        self.assertIn("-std=c99 " + old, text)
        with open(self.makefile_copy, "w") as handle:
            handle.write(text.replace("-std=c99 " + old,
                                      "-std=c99 " + new, 1))

    def pin_mtimes_in_the_past(self):
        """Stamp and object at explicit past times, the object newest.

        The source is older than the stamp and the stamp two seconds older
        than the object — every gap wider than make's one-second timestamp
        resolution — and all three sit a thousand seconds in the past, so a
        stamp rewritten with the real clock is unambiguously newer than the
        object. Payback is the point: with the stamp left untouched the
        object is up to date, so a rebuild can only mean the stamp was
        rewritten. (Backdating the object alone, as an earlier version of
        this fixture did, can leave it older than the stamp and the
        source, and the test then passes whether or not the stamp was
        rewritten.)
        """
        base = int(time.time()) - 1000
        source_ns = base * 1_000_000_000
        stamp_ns = (base + 2) * 1_000_000_000
        object_ns = (base + 4) * 1_000_000_000
        os.utime(self.source_path, ns=(source_ns, source_ns))
        os.utime(self.stamp, ns=(stamp_ns, stamp_ns))
        os.utime(self.object_path, ns=(object_ns, object_ns))
        return stamp_ns, object_ns

    def test_stamp_depends_on_force_but_rewrites_only_on_change(self):
        makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
        self.assertIn("$(DEN_PIN_STAMP): $(DEN_MAKEFILE) FORCE", makefile)
        self.assertIn(".PHONY: FORCE", makefile)

        first = self.run_make("")
        self.assertEqual(0, first.returncode, first.stdout)
        self.assertIn("compiled", first.stdout)
        stamp_mtime = os.stat(self.stamp).st_mtime_ns
        object_mtime = os.stat(
            os.path.join(self.directory, "object.o")).st_mtime_ns

        second = self.run_make("")
        self.assertEqual(0, second.returncode, second.stdout)
        self.assertIn("toolchain:", second.stdout,
                      "the FORCE check did not run again")
        self.assertNotIn("compiled", second.stdout,
                         "an unchanged stamp rebuilt the object")
        self.assertEqual(stamp_mtime, os.stat(self.stamp).st_mtime_ns)
        self.assertEqual(object_mtime, os.stat(
            os.path.join(self.directory, "object.o")).st_mtime_ns)

        # Pin the mtimes in the past with the object newest: only a
        # rewritten stamp can now be newer than the object, so the swap
        # below cannot pass on a stamp that was left untouched.
        self.pin_mtimes_in_the_past()

        third = self.run_make("swapped")
        self.assertEqual(0, third.returncode, third.stdout)
        with open(self.stamp) as handle:
            self.assertIn("swapped", handle.read())
        self.assertGreater(os.stat(self.stamp).st_mtime_ns, stamp_mtime)
        self.assertIn("compiled", third.stdout,
                      "a swapped compiler identity did not rebuild")

    def test_changed_flags_rebuild_and_switching_back_rebuilds_again(self):
        first = self.run_make("")
        self.assertEqual(0, first.returncode, first.stdout)
        self.assertIn("compiled", first.stdout)
        # The first line stays the identity, exactly as before; the
        # constitution's flag lines follow it. (The trailing space is the
        # fixture's empty FAKE_IDENTITY, expanded after a space.)
        self.assertEqual("fake arm-elf-eabi-gcc 9.5.0" + " ",
                         self.stamp_lines()[0])
        self.assertEqual("9.5.0", self.flag_line("DEN_PIN"))
        self.assertIn("-O2", self.flag_line("DEN_CODEGEN").split())

        # No-op reuse: with the object pinned newest, an unchanged
        # compiler and flag set must neither rewrite the stamp nor
        # recompile the object.
        stamp_ns, object_ns = self.pin_mtimes_in_the_past()
        second = self.run_make("")
        self.assertEqual(0, second.returncode, second.stdout)
        self.assertIn("toolchain:", second.stdout,
                      "the FORCE check did not run again")
        self.assertNotIn("compiled", second.stdout,
                         "an unchanged stamp rebuilt the object")
        self.assertEqual(stamp_ns, os.stat(self.stamp).st_mtime_ns)
        self.assertEqual(object_ns, os.stat(self.object_path).st_mtime_ns)

        # Changed flags: the object is still the newest file, so a rebuild
        # here can only mean the stamp was rewritten.
        self.set_codegen("-O2", "-Os")
        third = self.run_make("")
        self.assertEqual(0, third.returncode, third.stdout)
        self.assertIn("compiled", third.stdout,
                      "a DEN_CODEGEN change did not rebuild the object")
        self.assertIn("-Os", self.flag_line("DEN_CODEGEN").split())
        self.assertGreater(os.stat(self.stamp).st_mtime_ns, object_ns)

        # Switching back is a change too, in the other direction.
        stamp_ns, object_ns = self.pin_mtimes_in_the_past()
        self.set_codegen("-Os", "-O2")
        fourth = self.run_make("")
        self.assertEqual(0, fourth.returncode, fourth.stdout)
        self.assertIn("compiled", fourth.stdout,
                      "switching DEN_CODEGEN back did not rebuild")
        self.assertIn("-O2", self.flag_line("DEN_CODEGEN").split())
        self.assertGreater(os.stat(self.stamp).st_mtime_ns, object_ns)


# --- TOOL-11 ---------------------------------------------------------------

class Tool11CompanionRecipe(unittest.TestCase):
    """The app recipe propagates failures and verifies its required assets."""

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="den-companion-recipe."))
        self.addCleanup(shutil.rmtree, self.directory)
        (self.directory / "mk").mkdir()
        shutil.copy(ROOT / "mk" / "companion.mk",
                    self.directory / "mk" / "companion.mk")
        self.write("mk/firmware.mk",
                   ".PHONY: firmware-sim\n"
                   "firmware-sim:\n"
                   "\t@mkdir -p build/firmware\n"
                   "\t@printf 'dylib' > build/firmware/libdenpod_sim.dylib\n")
        self.write("mk/tools.mk",
                   ".PHONY: tools-mks5lboot tools-release-local\n"
                   "tools-mks5lboot:\n"
                   "\t@mkdir -p build/tools\n"
                   "\t@printf '#!/bin/sh\\nexit 0\\n' > build/tools/mks5lboot\n"
                   "\t@chmod 755 build/tools/mks5lboot\n"
                   "tools-release-local:\n"
                   "\t@exit 99\n")
        self.write("companion/Packaging/Info.plist",
                   "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                   "<plist version=\"1.0\"><dict/></plist>\n")
        for name in ("denpod-firmware-update.denpod",
                     "firmware-ipod6g-dev.part", "firmware.bin",
                     "denpod-update-manifest"):
            self.write("release/" + name, name)
        self.write("swift-stub",
                   "#!/bin/sh\n"
                   "case \" $* \" in\n"
                   "  *\" --show-bin-path \"*)\n"
                   "    if [ \"${FAIL_SHOW_BIN_PATH:-0}\" = 1 ]; then exit 42; fi\n"
                   "    printf '%s\\n' \"$FIXTURE_DIR/bin\" ;;\n"
                   "  *\" --product \"*)\n"
                   "    for last do :; done\n"
                   "    mkdir -p \"$FIXTURE_DIR/bin\"\n"
                   "    printf '#!/bin/sh\\nexit 0\\n' > \"$FIXTURE_DIR/bin/$last\"\n"
                   "    chmod 755 \"$FIXTURE_DIR/bin/$last\" ;;\n"
                   "esac\n",
                   executable=True)
        self.write("stubs/codesign", "#!/bin/sh\nexit 0\n", executable=True)

    def write(self, relative, text, executable=False):
        path = self.directory / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        if executable:
            path.chmod(0o755)
        return path

    def run_app(self, fail_show_bin_path=False):
        env = dict(os.environ)
        env["PATH"] = str(self.directory / "stubs") + os.pathsep + env["PATH"]
        env["FIXTURE_DIR"] = str(self.directory)
        if fail_show_bin_path:
            env["FAIL_SHOW_BIN_PATH"] = "1"
        return subprocess.run(
            ["make", "--no-print-directory", "-f", "mk/companion.mk",
             "companion-app", "DEN_ROOT=1",
             "COMPANION_SWIFT=" + str(self.directory / "swift-stub"),
             "COMPANION_SKIP_DEVICE_BUILD=1",
             "COMPANION_BUNDLE_RELEASE_DIR=release",
             "DEN_CC=" + str(self.directory / "missing-compiler")],
            cwd=self.directory, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            timeout=60)

    def required_images(self, skip_device_build):
        self.write("print.mk",
                   "include mk/companion.mk\n"
                   ".PHONY: print-required\n"
                   "print-required:\n"
                   "\t@printf '%s\\n' $(COMPANION_REQUIRED_BUNDLED_IMAGES)\n")
        result = subprocess.run(
            ["make", "--no-print-directory", "-f", "print.mk",
             "print-required", "DEN_ROOT=1",
             "COMPANION_SKIP_DEVICE_BUILD=" + str(skip_device_build)],
            cwd=self.directory, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, timeout=30)
        self.assertEqual(0, result.returncode, result.stdout)
        return result.stdout.split()

    def test_stub_compiler_failure_inside_the_long_recipe_is_not_masked(self):
        result = self.run_app(fail_show_bin_path=True)
        self.assertNotEqual(0, result.returncode, result.stdout)
        self.assertNotIn("companion-app: build/companion/DenPod.app",
                         result.stdout)

    def test_malformed_plist_is_not_masked_by_the_final_echo(self):
        self.write("companion/Packaging/Info.plist", "not a plist\n")
        result = self.run_app()
        self.assertNotEqual(0, result.returncode, result.stdout)
        self.assertNotIn("companion-app: build/companion/DenPod.app",
                         result.stdout)

    def test_required_firmware_asset_is_verified(self):
        (self.directory / "release" / "firmware.bin").unlink()
        result = self.run_app()
        self.assertNotEqual(0, result.returncode, result.stdout)
        self.assertIn("required bundled image is missing: firmware.bin",
                      result.stdout)

    def test_staged_release_keeps_the_bootloader_optional(self):
        required = self.required_images(skip_device_build=1)
        self.assertNotIn("bootloader-ipod6g.ipod", required)
        self.assertEqual([
            "denpod-firmware-update.denpod", "firmware-ipod6g-dev.part",
            "firmware.bin", "DenPodUpdate.bin",
        ], required)
        result = self.run_app()
        self.assertEqual(0, result.returncode, result.stdout)

    def test_local_build_requires_the_bootloader(self):
        self.assertIn("bootloader-ipod6g.ipod",
                      self.required_images(skip_device_build=0))


if __name__ == "__main__":
    unittest.main(verbosity=2)
