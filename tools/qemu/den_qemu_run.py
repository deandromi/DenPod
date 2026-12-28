#!/usr/bin/env python3
"""den_qemu_run.py -- ARM926EJ-S bare-metal verification under QEMU.

What this proves, and what it does not (§14.5):

  tested   the compiled ARMv5TE modules execute on QEMU's versatilepb
           ARM926EJ-S with SCTLR.A = 1 (strict alignment), and the negative
           self-test really takes a Data Abort with FSR 0x1 when it performs an
           unaligned 32-bit load.
  run      nothing. QEMU is a model of the core, not the S5L8702 in an iPod:
           no ATA disk, no SDRAM controller, and none of the real part's cache
           behaviour. This script prints ``tested``, never ``run``.

It builds two freestanding ELFs with the pinned compiler and the build's own
constitution (DEN_WARN, DEN_CODEGEN, DEN_ARCH from the root Makefile, through
den_gates.py -- one copy, not a second one here):

  qemu_align_trap.elf     the negative self-test: an unaligned ldr must trap
  qemu_arm926_smoke.elf    fifteen subsystems of device modules, linked as the
                          device links them, must print ALL PASS (15/15)

Then it reads the real DenPod ELFs (build/bootloader/bootloader.elf and
build/firmware/firmware.elf) and checks the facts a header can state: ELF32
ARM EABI5, the bootloader's entry at 0x22020800 inside the MOVE window with a
reset branch to den_entry, the firmware's entry at 0x08000000 with den_start
there and the image inside DEN_IMAGE_MAX_BYTES.

Standard library only, per §13.13.

    python3 tools/qemu/den_qemu_run.py
    python3 tools/qemu/den_qemu_run.py --skip-if-no-qemu --no-image-check
"""

import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CHECKS = ROOT / "tools" / "checks"
sys.path.insert(0, str(CHECKS))

import den_check  # noqa: E402  (path is the repository's, not an installed one)
import den_gates  # noqa: E402

# §12.4's IRAM1 window in the bootloader (bootloader/bootloader.ld): the
# loaded image lives in MOVE, and the section table and the supervisor stack
# are pinned above it. MOVE's top is where TTB begins -- a file-backed byte
# past it would be loaded over the section table -- and the window's top is
# the top of STACK, the end of IRAM1 (§1.4).
MOVE_BASE = 0x22020800
MOVE_TOP = 0x22038000          # MOVE region: 96,256 bytes, den_check's ceiling
TTB_TOP = 0x2203C000           # TTB region: 16 KiB
WINDOW_TOP = 0x22040000        # STACK region top = the end of the IRAM1 window

BOOTLOADER_ENTRY = MOVE_BASE
FIRMWARE_ENTRY = 0x08000000

DEFAULT_BUILD_DIR = Path("build") / "tools" / "qemu"
DEFAULT_TIMEOUT = 30.0

QEMU_NAME = "qemu-system-arm"
QEMU_FALLBACKS = ("/opt/homebrew/bin/qemu-system-arm",)

# The include roots the smoke test's dependency list needs. They are the
# repository's device roots plus tools/qemu itself; §12.2's layer rule is the
# checker's job, not the include path's.
INCLUDE_ROOTS = (
    "tools/qemu",
    "bootloader",
    "shared/core",
    "shared/hal",
    "shared/board/6g",
    "shared/services/state",
    "shared/services/storage",
    "shared/services/audio",
    "shared/formats/decoders",
    "shared/formats/hfsplus",
    "shared/formats/index",
    "shared/model",
)

# The two ELFs, as exact source lists. A wildcard here would make the smoke
# test grow when somebody saves a draft, and the thing it proves is that this
# exact set of modules links with no library at all.
ALIGN_SOURCES = (
    "tools/qemu/crt0_qemu.S",
    "tools/qemu/qemu_support.c",
    "tools/qemu/qemu_align_trap.c",
)

SMOKE_SOURCES = (
    "tools/qemu/crt0_qemu.S",
    "tools/qemu/qemu_support.c",
    "tools/qemu/qemu_arm926_smoke.c",
    "bootloader/den_boot_mem.c",
    "shared/services/state/den_sha256.c",
    "shared/services/state/den_ed25519.c",
    "shared/services/state/den_boot_key.c",
    "bootloader/den_verify.c",
    "bootloader/den_boot_flow.c",
    "shared/core/den_sched.c",
    "shared/core/den_watchdog.c",
    "shared/core/den_startup.c",
    "shared/core/den_time.c",
    "shared/services/state/den_crc32c.c",
    "shared/services/state/den_records.c",
    "shared/services/state/den_bootstate.c",
    "shared/services/state/den_boot_info.c",
    "shared/services/state/den_state_log.c",
    "shared/hal/den_mmu.c",
    "shared/formats/index/den_index.c",
    "shared/formats/index/den_index_cache.c",
    "shared/formats/hfsplus/den_hfs_volume.c",
    "shared/formats/hfsplus/den_hfs_unicode.c",
    "shared/formats/hfsplus/den_hfs_unicode_data.c",
    "shared/formats/hfsplus/den_hfs_btree.c",
    "shared/formats/hfsplus/den_hfs_extents.c",
    "shared/formats/hfsplus/den_hfs_catalog.c",
    "shared/formats/hfsplus/den_hfs_filesystem.c",
    "shared/services/audio/den_audio_fixed.c",
    "shared/services/audio/den_audio_ring.c",
    "shared/services/audio/den_audio_eq.c",
    "shared/services/audio/den_audio_rg.c",
    "shared/formats/decoders/den_pcm.c",
    "shared/formats/decoders/den_wav.c",
    "shared/formats/decoders/den_aiff.c",
    "shared/formats/decoders/den_flac.c",
    "shared/formats/decoders/den_mp3.c",
    "shared/formats/decoders/den_aac.c",
    "shared/formats/decoders/den_alac.c",
    "shared/formats/decoders/den_m4a.c",
    "shared/formats/decoders/m4a/den_m4a_atom.c",
    "shared/model/den_model_queue.c",
    "shared/model/den_model_playback.c",
    "shared/model/den_model_library.c",
    "shared/services/storage/den_block.c",
    "shared/services/storage/den_ata.c",
    "shared/services/storage/den_disk.c",
    "shared/services/storage/den_msc.c",
)

ELF_NAMES = ("qemu_align_trap.elf", "qemu_arm926_smoke.elf")

SMOKE_PASS = "QEMU-ARM926: ALL PASS (15/15 subsystems)"
SMOKE_MARKERS = tuple("[%d/15]" % number for number in range(1, 16))
ABORT_FSR = "fsr=0x00000001"


class QemuCheckError(Exception):
    """A verification refused: the message is the whole report."""


class QemuResult(object):
    """One QEMU run: what it returned and everything it printed."""

    def __init__(self, returncode, output, timed_out=False):
        self.returncode = returncode
        self.output = output
        self.timed_out = timed_out

    @property
    def ok(self):
        return (not self.timed_out) and self.returncode == 0


# --- running tools ---------------------------------------------------------


def _run_tool(command, cwd=None, timeout=None, env=None):
    try:
        return subprocess.run(
            [str(part) for part in command],
            cwd=None if cwd is None else str(cwd),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout,
        )
    except FileNotFoundError:
        raise QemuCheckError("no such tool: %s" % command[0])
    except subprocess.TimeoutExpired:
        raise QemuCheckError(
            "timed out after %ss: %s"
            % (timeout, " ".join(str(part) for part in command)))


def _must_run(command, cwd=None, timeout=None):
    result = _run_tool(command, cwd=cwd, timeout=timeout)
    if result.returncode != 0:
        raise QemuCheckError(
            "%s failed (exit %d):\n%s%s"
            % (command[0], result.returncode, result.stdout, result.stderr))
    return result


# --- toolchain and QEMU ----------------------------------------------------


def find_toolchain(explicit=None):
    """The pinned toolchain's bin directory, or a refusal that names the fix."""
    candidate = (explicit or os.environ.get("DEN_TOOLCHAIN")
                 or den_gates.DEFAULT_TOOLCHAIN)
    path = Path(os.path.expanduser(str(candidate)))
    compiler = path / "arm-elf-eabi-gcc"
    if not (compiler.is_file() and os.access(str(compiler), os.X_OK)):
        raise QemuCheckError(
            "no compiler at %s\n"
            "  set DEN_TOOLCHAIN (or pass --toolchain) to the pinned "
            "arm-elf-eabi %s toolchain"
            % (compiler, den_gates.PINNED_VERSION))
    return path


def tool_paths(toolchain):
    """Every tool this script runs, from the one toolchain directory."""
    needed = ("arm-elf-eabi-gcc", "arm-elf-eabi-nm",
              "arm-elf-eabi-objdump", "arm-elf-eabi-readelf")
    tools = {}
    missing = []
    for name in needed:
        path = Path(toolchain) / name
        if path.is_file():
            tools[name] = path
        else:
            missing.append(name)
    if missing:
        raise QemuCheckError(
            "the toolchain at %s is missing %s"
            % (toolchain, ", ".join(missing)))
    return tools


def verify_pin(toolchain):
    """§13.11: arm-elf-eabi-gcc must be the pin, and it says so before work."""
    compiler = Path(toolchain) / "arm-elf-eabi-gcc"
    version = _run_tool([compiler, "-dumpversion"])
    if version.returncode != 0:
        raise QemuCheckError("could not run %s -dumpversion:\n%s%s"
                             % (compiler, version.stdout, version.stderr))
    got = version.stdout.strip()
    identity = _run_tool([compiler, "--version"])
    first_line = (identity.stdout.splitlines() or ["arm-elf-eabi-gcc"])[0]
    if got != den_gates.PINNED_VERSION:
        raise QemuCheckError(
            "REFUSED: compiler is %s, the pin is %s (§13.11)\n"
            "         %s" % (got, den_gates.PINNED_VERSION, first_line))
    return first_line


def find_qemu():
    """qemu-system-arm from PATH, then Homebrew's prefix; None if neither."""
    found = shutil.which(QEMU_NAME)
    if found:
        return found
    for candidate in QEMU_FALLBACKS:
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    return None


# --- building the two ELFs -------------------------------------------------


def object_name(source):
    """One object per source path, flat, so two ELFs share the compile."""
    return str(source).replace("\\", "_").replace("/", "_") + ".o"


def _gcc_include(compiler):
    result = _must_run([compiler, "-print-file-name=include"])
    path = Path(result.stdout.strip())
    if not path.is_dir():
        raise QemuCheckError(
            "%s named no freestanding include directory (got %r)"
            % (compiler, result.stdout.strip()))
    return path


def compile_flags(compiler):
    """The build's constitution, in the order a lane compiles with."""
    return (list(den_gates.CODEGEN) + [
        "-fno-tree-loop-distribute-patterns",
        "-isystem", str(_gcc_include(compiler)),
    ] + list(den_gates.WARNINGS) + list(den_gates.ARCH)
        + ["-I" + relative for relative in INCLUDE_ROOTS])


def link_flags(linker_script):
    return list(den_gates.ARCH) + [
        "-nostdlib",
        "-Wl,--gc-sections",
        "-Wl,-T,%s" % linker_script,
    ]


def _newest_mtime(paths, suffixes=(".h", ".inc")):
    """The newest header mtime under the given files and directories, or 0."""
    newest = 0.0
    for path in paths:
        path = Path(path)
        try:
            if path.is_file():
                if path.suffix in suffixes:
                    newest = max(newest, path.stat().st_mtime)
            elif path.is_dir():
                for entry in path.rglob("*"):
                    if entry.is_file() and entry.suffix in suffixes:
                        newest = max(newest, entry.stat().st_mtime)
        except OSError:
            continue
    return newest


def _object_current(source, obj, newest_header):
    if not obj.is_file():
        return False
    built = obj.stat().st_mtime
    return built >= source.stat().st_mtime and built >= newest_header


def build_elfs(root, toolchain, build_dir=DEFAULT_BUILD_DIR, jobs=None):
    """Compile and link both ELFs; returns {elf name: Path}.

    Objects are shared between the two links and kept across invocations: an
    object is rebuilt only when its source or any header under the include
    roots is newer, so the second run is the fast one. The flag stamp makes a
    changed flag set a rebuild too -- an mtime alone would keep an object the
    old flags produced.
    """
    root = Path(root).resolve()
    tools = tool_paths(toolchain)
    compiler = tools["arm-elf-eabi-gcc"]

    build_dir = Path(build_dir)
    if not build_dir.is_absolute():
        build_dir = root / build_dir
    object_dir = build_dir / "obj"

    flags = compile_flags(compiler)
    stamp = build_dir / "compile.flags"
    stamp_text = "\n".join(flags) + "\n"
    if stamp.is_file() and stamp.read_text() != stamp_text:
        # The flags are not the ones these objects were made with.
        shutil.rmtree(object_dir, ignore_errors=True)
    build_dir.mkdir(parents=True, exist_ok=True)
    object_dir.mkdir(parents=True, exist_ok=True)
    stamp.write_text(stamp_text)

    programs = {
        "qemu_align_trap.elf": ALIGN_SOURCES,
        "qemu_arm926_smoke.elf": SMOKE_SOURCES,
    }
    every_source = sorted(set(ALIGN_SOURCES) | set(SMOKE_SOURCES))
    newest_header = _newest_mtime(
        [root / relative for relative in INCLUDE_ROOTS])

    def compile_one(relative):
        source = root / relative
        obj = object_dir / object_name(relative)
        if _object_current(source, obj, newest_header):
            return obj, False
        result = _run_tool(
            [compiler] + flags + ["-c", relative, "-o", str(obj)], cwd=root)
        if result.returncode != 0:
            raise QemuCheckError(
                "the pinned compiler refused %s:\n%s%s"
                % (relative, result.stdout, result.stderr))
        return obj, True

    workers = jobs or min(len(every_source), os.cpu_count() or 4)
    objects = {}
    built = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        futures = {pool.submit(compile_one, relative): relative
                   for relative in every_source}
        for future in concurrent.futures.as_completed(futures):
            relative = futures[future]
            obj, compiled = future.result()
            objects[relative] = obj
            built += 1 if compiled else 0

    linker_script = "tools/qemu/qemu_versatile.ld"
    linker_path = root / linker_script
    elfs = {}
    for name, sources in programs.items():
        elf = build_dir / name
        prerequisites = [objects[source] for source in sources]
        newest_input = max(path.stat().st_mtime for path in prerequisites)
        newest_input = max(newest_input, linker_path.stat().st_mtime)
        if elf.is_file() and elf.stat().st_mtime >= newest_input:
            elfs[name] = elf
            continue
        _must_run(
            [compiler] + link_flags(linker_script)
            + [str(objects[source]) for source in sources]
            + ["-o", str(elf)], cwd=root)
        elfs[name] = elf

    return elfs, built


def verify_elf_symbols(nm, elf, float_symbols=den_check.FLOAT_SYMBOLS,
                       divide_symbols=den_check.DIVIDE_SYMBOLS):
    """No undefined symbol, no soft-float helper and no divide helper, from nm."""
    undefined = _must_run([nm, "-u", elf]).stdout.splitlines()
    undefined = [line for line in undefined if line.strip()]
    if undefined:
        raise QemuCheckError(
            "%s has undefined symbols (it linked against something):\n  %s"
            % (elf, "\n  ".join(undefined)))

    names = set()
    for line in _must_run([nm, elf]).stdout.splitlines():
        fields = line.split()
        if fields:
            names.add(fields[-1])
    found = sorted(names & set(float_symbols))
    if found:
        raise QemuCheckError(
            "%s carries soft-float helper%s: %s"
            % (elf, "" if len(found) == 1 else "s", " ".join(found)))
    divided = sorted(names & set(divide_symbols))
    if divided:
        raise QemuCheckError(
            "%s carries divide helper%s: %s"
            % (elf, "" if len(divided) == 1 else "s", " ".join(divided)))


# --- the real DenPod ELFs --------------------------------------------------


def check_boot_records_fresh(root):
    """qemu_boot_records.h must be what its generator writes today.

    The smoke suite verifies signed boot records compiled from this header;
    a stale header means the suite checked records the current key and
    formats no longer produce, and nothing would say so. Regenerate to a
    temporary file and compare bytes -- a difference is refused with the
    command that fixes it, because a fixture nobody re-generates rots
    silently.
    """
    script = Path(root) / "tools" / "qemu" / "den_qemu_records.py"
    header = Path(root) / "tools" / "qemu" / "qemu_boot_records.h"
    if not header.is_file():
        raise QemuCheckError(
            "%s is missing; regenerate it with `python3 %s`" % (header, script))
    with tempfile.TemporaryDirectory(prefix="den-qemu-records-") as directory:
        regenerated = Path(directory) / "qemu_boot_records.h"
        result = _run_tool([sys.executable, str(script), "--out",
                            str(regenerated)], cwd=root)
        if result.returncode != 0:
            raise QemuCheckError(
                "the boot-records generator failed:\n%s%s"
                % (result.stdout, result.stderr))
        if regenerated.read_bytes() != header.read_bytes():
            raise QemuCheckError(
                "%s is stale: `python3 %s` writes different bytes today.\n"
                "  Regenerate it and commit the result -- the smoke suite "
                "signs its boot records from this header."
                % (header, script))
    return "qemu_boot_records.h: fresh (matches den_qemu_records.py)"


def _readelf_header(readelf, elf):
    text = _must_run([readelf, "-h", elf]).stdout
    fields = {}
    for line in text.splitlines():
        key, separator, value = line.partition(":")
        if separator:
            fields[key.strip()] = value.strip()
    return fields


def _load_segments(readelf, elf):
    segments = []
    for line in _must_run([readelf, "-l", elf]).stdout.splitlines():
        parts = line.split()
        if parts and parts[0] == "LOAD":
            segments.append({
                "offset": int(parts[1], 16),
                "vaddr": int(parts[2], 16),
                "paddr": int(parts[3], 16),
                "filesz": int(parts[4], 16),
                "memsz": int(parts[5], 16),
            })
    return segments


def _symbol_table(nm, elf):
    symbols = {}
    for line in _must_run([nm, elf]).stdout.splitlines():
        fields = line.split()
        if len(fields) >= 3:
            symbols.setdefault(fields[2], int(fields[0], 16))
    return symbols


INSTRUCTION = re.compile(
    r"^\s*([0-9a-fA-F]+):\s+([0-9a-fA-F]+)\s+(\S+)\s*(.*)$")


def _instruction_at(objdump, elf, address):
    text = _must_run([objdump, "-d", elf]).stdout
    for line in text.splitlines():
        match = INSTRUCTION.match(line)
        if match and int(match.group(1), 16) == address:
            return match.group(3), match.group(4).strip()
    raise QemuCheckError(
        "no instruction decoded at 0x%08x in %s" % (address, elf))


def _check_eabi(elf, header):
    if header.get("Class") != "ELF32":
        raise QemuCheckError(
            "%s: Class is %r, expected ELF32"
            % (elf, header.get("Class")))
    if header.get("Machine") != "ARM":
        raise QemuCheckError(
            "%s: Machine is %r, expected ARM"
            % (elf, header.get("Machine")))
    flags = header.get("Flags", "")
    if "Version5 EABI" not in flags:
        raise QemuCheckError(
            "%s: Flags are %r, expected an EABI5 ARM ELF"
            % (elf, flags))
    entry = int(header.get("Entry point address", "0"), 0)
    return entry


def check_bootloader_segments(elf, segments):
    """The MOVE/TTB/STACK interval rules for one bootloader's LOAD segments.

    File-backed bytes must live in MOVE; zero-filled bytes may fill MOVE
    (.bss), the pinned TTB and STACK, or DRAM below the window, but may not
    cross into the window from below it, straddle two of its regions, or run
    past its top. Raises QemuCheckError naming the first violation.
    """
    for segment in segments:
        start = segment["vaddr"]
        end = start + segment["memsz"]     # exact: these integers cannot wrap
        file_end = start + segment["filesz"]
        # File-backed bytes must live in MOVE, whose top is where TTB begins:
        # a file-backed byte in TTB or STACK would be loaded over the section
        # table or the stack.
        if segment["filesz"] > 0 and (start < MOVE_BASE or file_end > MOVE_TOP):
            raise QemuCheckError(
                "%s: file-backed segment 0x%08x..0x%08x is outside MOVE "
                "0x%08x..0x%08x"
                % (elf, start, file_end, MOVE_BASE, MOVE_TOP))
        # Zero-filled bytes may fill MOVE (.bss), the pinned TTB and STACK, or
        # DRAM below the window (.dram_bss at 0x08800000) -- but they may not
        # cross into the window from below it, straddle two of its regions, or
        # run past its top. Every intersection is computed with max/min, never
        # by subtraction, so no comparison can wrap.
        zero_start = file_end
        if zero_start < end:
            if zero_start < MOVE_BASE < end:
                raise QemuCheckError(
                    "%s: zero-fill segment 0x%08x..0x%08x crosses the bottom "
                    "of the IRAM1 window at 0x%08x"
                    % (elf, zero_start, end, MOVE_BASE))
            # The top refusal must not sit inside the lo < hi intersection: a
            # segment that begins at or above WINDOW_TOP has lo >= hi and
            # would otherwise skip every check below it.
            if zero_start >= MOVE_BASE and end > WINDOW_TOP:
                raise QemuCheckError(
                    "%s: zero-fill segment 0x%08x..0x%08x runs past the "
                    "top of the IRAM1 window at 0x%08x"
                    % (elf, zero_start, end, WINDOW_TOP))
            lo = max(zero_start, MOVE_BASE)
            hi = min(end, WINDOW_TOP)
            if lo < hi:
                regions = 0
                for region_lo, region_hi in ((MOVE_BASE, MOVE_TOP),
                                             (MOVE_TOP, TTB_TOP),
                                             (TTB_TOP, WINDOW_TOP)):
                    if lo < region_hi and region_lo < hi:
                        regions += 1
                if regions > 1:
                    raise QemuCheckError(
                        "%s: zero-fill segment 0x%08x..0x%08x straddles a "
                        "MOVE/TTB/STACK boundary inside the IRAM1 window"
                        % (elf, zero_start, end))


def inspect_bootloader(root, tools):
    """Entry, MOVE window and the reset branch -- the three a header states."""
    elf = Path(root) / "build" / "bootloader" / "bootloader.elf"
    if not elf.is_file():
        raise QemuCheckError(
            "%s is missing; build it with `make -f mk/boot.mk boot-image`"
            % elf)
    header = _readelf_header(tools["arm-elf-eabi-readelf"], elf)
    entry = _check_eabi(elf, header)
    if entry != BOOTLOADER_ENTRY:
        raise QemuCheckError(
            "%s: entry is 0x%08x, expected 0x%08x"
            % (elf, entry, BOOTLOADER_ENTRY))

    check_bootloader_segments(
        elf, _load_segments(tools["arm-elf-eabi-readelf"], elf))

    symbols = _symbol_table(tools["arm-elf-eabi-nm"], elf)
    for name in ("den_vectors", "den_entry"):
        if name not in symbols:
            raise QemuCheckError("%s has no %s symbol" % (elf, name))
    if symbols["den_vectors"] != entry:
        raise QemuCheckError(
            "%s: den_vectors is 0x%08x, not the entry 0x%08x"
            % (elf, symbols["den_vectors"], entry))

    mnemonic, operand = _instruction_at(
        tools["arm-elf-eabi-objdump"], elf, entry)
    if mnemonic != "b":
        raise QemuCheckError(
            "%s: the reset instruction is %r, not a branch"
            % (elf, mnemonic))
    target = int(operand.split()[0], 16)
    if target != symbols["den_entry"]:
        raise QemuCheckError(
            "%s: the reset instruction branches to 0x%08x, not den_entry "
            "0x%08x" % (elf, target, symbols["den_entry"]))

    return ("bootloader.elf: PASS ELF32 ARM EABI5, entry 0x%08x, reset "
            "branch -> den_entry 0x%08x, file-backed segments inside MOVE "
            "0x%08x..0x%08x, zero-fill inside the IRAM1 window "
            "0x%08x..0x%08x"
            % (entry, symbols["den_entry"], MOVE_BASE, MOVE_TOP,
               MOVE_BASE, WINDOW_TOP))


def image_max_bytes(root):
    """DEN_IMAGE_MAX_BYTES from its one definition, den_records.h."""
    header = Path(root) / "shared" / "services" / "state" / "den_records.h"
    try:
        text = header.read_text()
    except OSError as error:
        raise QemuCheckError("cannot read %s: %s" % (header, error))
    match = re.search(
        r"#define\s+DEN_IMAGE_MAX_BYTES\s+\(?\s*([0-9a-fA-FxXuUlL]+)\s*\)?",
        text)
    if not match:
        raise QemuCheckError(
            "%s defines no DEN_IMAGE_MAX_BYTES" % header)
    literal = match.group(1).rstrip("uUlL")
    return int(literal, 0)


def inspect_firmware(root, tools):
    """Entry, den_start and the image ceiling."""
    elf = Path(root) / "build" / "firmware" / "firmware.elf"
    if not elf.is_file():
        raise QemuCheckError(
            "%s is missing; build it with `make -f mk/firmware.mk "
            "firmware-image`" % elf)
    packed = elf.parent / "firmware.bin"
    if not packed.is_file():
        raise QemuCheckError(
            "%s is missing; build it with `make -f mk/firmware.mk "
            "firmware-image`" % packed)
    header = _readelf_header(tools["arm-elf-eabi-readelf"], elf)
    entry = _check_eabi(elf, header)
    if entry != FIRMWARE_ENTRY:
        raise QemuCheckError(
            "%s: entry is 0x%08x, expected 0x%08x"
            % (elf, entry, FIRMWARE_ENTRY))

    symbols = _symbol_table(tools["arm-elf-eabi-nm"], elf)
    if "den_start" not in symbols:
        raise QemuCheckError("%s has no den_start symbol" % elf)
    if symbols["den_start"] != FIRMWARE_ENTRY:
        raise QemuCheckError(
            "%s: den_start is 0x%08x, not 0x%08x"
            % (elf, symbols["den_start"], FIRMWARE_ENTRY))

    limit = image_max_bytes(root)
    size = elf.stat().st_size
    packed_size = packed.stat().st_size
    for label, measured in (("firmware.elf", size),
                            ("firmware.bin", packed_size)):
        if measured > limit:
            raise QemuCheckError(
                "%s is %d bytes, over DEN_IMAGE_MAX_BYTES %d"
                % (label, measured, limit))

    return ("firmware.elf: PASS ELF32 ARM EABI5, entry 0x%08x, den_start "
            "0x%08x, %d bytes (firmware.bin %d) <= DEN_IMAGE_MAX_BYTES %d"
            % (entry, symbols["den_start"], size, packed_size, limit))


# --- running QEMU ---------------------------------------------------------


def qemu_command(qemu, elf):
    return [
        qemu, "-M", "versatilepb", "-cpu", "arm926", "-m", "64M",
        "-nographic", "-monitor", "none", "-serial", "stdio",
        "-semihosting-config", "enable=on,target=native",
        "-kernel", str(elf),
    ]


def run_qemu(qemu, elf, timeout=DEFAULT_TIMEOUT):
    """One run, output combined; a timeout is a result, not a traceback."""
    try:
        result = subprocess.run(
            qemu_command(qemu, elf),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as expired:
        output = expired.output or ""
        if isinstance(output, bytes):
            output = output.decode(errors="replace")
        return QemuResult(None, output + "\n[qemu killed after %gs]" % timeout,
                          timed_out=True)
    return QemuResult(result.returncode, result.stdout or "")


def _line_with(output, needle):
    for line in output.splitlines():
        if needle in line:
            return line
    return ""


def check_smoke(result):
    if result.timed_out:
        raise QemuCheckError(
            "qemu_arm926_smoke.elf did not finish:\n%s" % result.output)
    if result.returncode != 0:
        raise QemuCheckError(
            "qemu_arm926_smoke.elf exited %d:\n%s"
            % (result.returncode, result.output))
    if SMOKE_PASS not in result.output:
        raise QemuCheckError(
            "qemu_arm926_smoke.elf did not print %r:\n%s"
            % (SMOKE_PASS, result.output))
    for marker in SMOKE_MARKERS:
        if marker not in result.output:
            # The final line is printed by one function, so it alone cannot
            # prove every subsystem ran: the markers are the evidence.
            raise QemuCheckError(
                "qemu_arm926_smoke.elf printed no %s marker:\n%s"
                % (marker, result.output))
    return _line_with(result.output, SMOKE_PASS)


def check_align_trap(result):
    if result.timed_out:
        raise QemuCheckError(
            "qemu_align_trap.elf did not finish:\n%s" % result.output)
    if result.returncode == 0:
        raise QemuCheckError(
            "qemu_align_trap.elf exited 0: the unaligned load did not trap, "
            "so SCTLR.A is not enforcing strict alignment:\n%s"
            % result.output)
    if "DATA ABORT" not in result.output:
        raise QemuCheckError(
            "qemu_align_trap.elf exited %d without a DATA ABORT:\n%s"
            % (result.returncode, result.output))
    if ABORT_FSR not in result.output:
        raise QemuCheckError(
            "qemu_align_trap.elf took a DATA ABORT with the wrong FSR "
            "(expected %s, the alignment fault):\n%s"
            % (ABORT_FSR, result.output))
    return _line_with(result.output, "DATA ABORT")


# --- the front end --------------------------------------------------------


def _build_dir(root, value):
    path = Path(value)
    return path if path.is_absolute() else Path(root) / path


def _maybe_build_images(root, toolchain, build_images):
    boot = Path(root) / "build" / "bootloader" / "bootloader.elf"
    firmware = Path(root) / "build" / "firmware" / "firmware.elf"
    firmware_bin = firmware.parent / "firmware.bin"
    environment = dict(os.environ)
    environment["DEN_TOOLCHAIN"] = str(toolchain)
    if build_images and not boot.is_file():
        print("building bootloader.elf ...")
        result = _run_tool(["make", "-f", "mk/boot.mk", "boot-image"],
                           cwd=root, env=environment)
        if result.returncode != 0:
            raise QemuCheckError(
                "`make -f mk/boot.mk boot-image` failed:\n%s%s"
                % (result.stdout, result.stderr))
    if build_images and not (firmware.is_file() and firmware_bin.is_file()):
        print("building firmware.elf and firmware.bin ...")
        result = _run_tool(["make", "-f", "mk/firmware.mk", "firmware-image"],
                           cwd=root, env=environment)
        if result.returncode != 0:
            raise QemuCheckError(
                "`make -f mk/firmware.mk firmware-image` failed:\n%s%s"
                % (result.stdout, result.stderr))


def run(args):
    root = Path(args.root).resolve() if args.root else ROOT

    qemu = find_qemu()
    if qemu is None:
        if args.skip_if_no_qemu:
            print("qemu-system-arm not found; skipping the QEMU verification "
                  "(--skip-if-no-qemu).")
            return 0
        raise QemuCheckError(
            "%s was not found on PATH or at %s\n"
            "  install QEMU (for example `brew install qemu`), or pass "
            "--skip-if-no-qemu to skip this verification"
            % (QEMU_NAME, " or ".join(QEMU_FALLBACKS)))

    toolchain = find_toolchain(args.toolchain)
    identity = verify_pin(toolchain)
    tools = tool_paths(toolchain)
    print("toolchain: %s" % identity)
    print("qemu:      %s" % qemu)

    build_dir = _build_dir(root, args.build_dir)
    print(check_boot_records_fresh(root))
    elfs, compiled = build_elfs(root, toolchain, build_dir, jobs=args.jobs)
    print("build:     %s (%d object%s compiled, the rest cached)"
          % (build_dir, compiled, "" if compiled == 1 else "s"))

    for name in ELF_NAMES:
        verify_elf_symbols(tools["arm-elf-eabi-nm"], elfs[name])
        print("%s: PASS no undefined symbols, no soft-float or divide helper"
              % name)

    if not args.no_image_check:
        _maybe_build_images(root, toolchain, args.build_images)
        print(inspect_bootloader(root, tools))
        print(inspect_firmware(root, tools))
    else:
        print("real ELF inspection: skipped (--no-image-check)")

    smoke = run_qemu(qemu, elfs["qemu_arm926_smoke.elf"], args.timeout)
    pass_line = check_smoke(smoke)
    print("qemu_arm926_smoke.elf: PASS exit 0, %r" % pass_line)

    trap = run_qemu(qemu, elfs["qemu_align_trap.elf"], args.timeout)
    abort_line = check_align_trap(trap)
    print("qemu_align_trap.elf: PASS exit %d (expected non-zero), %r"
          % (trap.returncode, abort_line))

    print("")
    print("QEMU ARM926EJ-S verification: PASS")
    print("tested, not run (§14.5): QEMU executes the compiled ARMv5TE code "
          "with SCTLR.A=1 strict alignment, but it is a model of the core, "
          "not the S5L8702 in an iPod -- no device has run this.")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="ARM926EJ-S bare-metal verification under QEMU (§14.5: "
                    "tested, not run).")
    parser.add_argument("--root", default=None,
                        help="repository root (default: from this file)")
    parser.add_argument("--toolchain", default=None,
                        help="bin directory of the pinned arm-elf-eabi "
                             "toolchain (default: $DEN_TOOLCHAIN or %s)"
                             % den_gates.DEFAULT_TOOLCHAIN)
    parser.add_argument("--build-dir", default=str(DEFAULT_BUILD_DIR),
                        help="where the two ELFs are built (default: %s)"
                             % DEFAULT_BUILD_DIR)
    parser.add_argument("--jobs", type=int, default=None,
                        help="parallel compiler jobs (default: CPU count)")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT,
                        help="hard limit per QEMU run in seconds "
                             "(default: %g)" % DEFAULT_TIMEOUT)
    parser.add_argument("--skip-if-no-qemu", action="store_true",
                        help="exit 0 instead of failing when "
                             "qemu-system-arm is missing")
    parser.add_argument("--no-image-check", action="store_true",
                        help="do not inspect bootloader.elf/firmware.elf")
    parser.add_argument("--build-images", dest="build_images",
                        action="store_true", default=True,
                        help="build a missing DenPod image (default)")
    parser.add_argument("--no-build-images", dest="build_images",
                        action="store_false",
                        help="refuse a missing image instead of building it")
    args = parser.parse_args(argv)
    if args.jobs is not None and args.jobs < 1:
        parser.error("--jobs must be at least 1")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")

    try:
        return run(args)
    except QemuCheckError as error:
        print("REFUSED: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
