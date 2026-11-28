#!/usr/bin/env python3
"""DenPod — the checks of §13.9, as Make targets rather than as a review habit.

A rule that is only in a document is a rule that will be broken by someone who
has not read it, so each of these refuses a build:

    layers     §12.2   a layer reaching past the one below it
    duplicates §3.1.2  two headers with one name under shared/
    float      §13.8   floating point in any image (§11.4)
    divide     §13.9   a divide helper, and which objects ask for one
    size       §1.4    an image over 129,024 bytes
    headers    §13.14  a module without a public contract
    asm        §13.4   assembly outside the closed list

`selftest` is the part that makes the rest worth having: every check is run
against a fixture it must refuse, so a check that has quietly stopped working
fails the build too. A check that has never failed is a check nobody has seen
work.

Standard library only, per §13.13.
"""

import argparse
import os
import re
import shlex
import subprocess
import sys
import tempfile

DEVICE_DIRS = ("bootloader", "firmware", "shared")
SOURCE_SUFFIXES = (".c", ".h", ".S")

# --- §12.2: six layers, and the boot chain as a smaller program -------------
# A file in layer N may include layers N and below. For N, the root matters: the
# shared library is one root and each program is its own, so shared/board/6g may
# include shared/hal/den_hw.h and shared/services/state may include
# shared/services/storage/den_block.h (same layer, same root), while bootloader/
# may not include shared/formats/ just because both carry the number 4. The layer
# is the unit, not the directory (decided 2026-11-27, AGENTS.md §8).
ROOT_DIRS = ("bootloader", "firmware", "shared")

LAYER_OF_PREFIX = (
    ("shared/core", 1),
    # §12.2's table has no board row, and the board is the register map of one
    # device: it is the "only code that touches a register", which is layer 2's
    # job. Mapped to 1 it may use nothing at all, which no board file can honour.
    ("shared/board", 2),
    ("shared/hal", 2),
    ("shared/services", 3),
    ("shared/formats", 4),
    ("shared/model", 5),
    ("shared/ui", 6),
    # §12.2: "a separate program that links 1-3 only", so 1, 2 and 3 are
    # below it.
    ("bootloader", 4),
    ("firmware", 7),
)

# §13.4: the entry point and the vector table, and the MMU and cache set-up of
# §12.4. Nothing else, ever — adding to this list is a change to §13.4, not a
# change to a file.
ALLOWED_ASM = ("bootloader/entry.S",)
INLINE_ASM_DIR = "shared/hal/"

# §13.14's "a header for every .c, and one only" has one shape it cannot be
# literal about: a module with one contract and two bodies. Each entry below
# includes the header of the module it belongs to and is not a module itself, so
# it is named here rather than left to a wildcard that any file could join.
SECOND_BODY = (
    "shared/hal/den_hw_device.c",                  # den_hw.h: device body
    "shared/formats/hfsplus/den_hfs_unicode_data.c"  # den_hfs_unicode.h: tables
)

# §1.4, measured.
IMAGE_MAX = 129024
HEADER_BYTES = 8

# libgcc's soft-float entry points, by the names that actually appear in a
# link. A curated list rather than a pattern: a pattern that matches any
# __aeabi_ name containing an 'f' or a 'd' also matches __aeabi_uidivmod.
FLOAT_SYMBOLS = frozenset("""
__aeabi_fadd __aeabi_fsub __aeabi_fmul __aeabi_fdiv __aeabi_frsub
__aeabi_fneg __aeabi_fcmpeq __aeabi_fcmplt __aeabi_fcmple __aeabi_fcmpge
__aeabi_fcmpgt __aeabi_fcmpun __aeabi_f2iz __aeabi_f2uiz __aeabi_f2lz
__aeabi_f2ulz __aeabi_f2d __aeabi_dadd __aeabi_dsub __aeabi_dmul
__aeabi_ddiv __aeabi_drsub __aeabi_dneg __aeabi_dcmpeq __aeabi_dcmplt
__aeabi_dcmple __aeabi_dcmpge __aeabi_dcmpgt __aeabi_dcmpun __aeabi_d2iz
__aeabi_d2uiz __aeabi_d2lz __aeabi_d2ulz __aeabi_d2f __aeabi_i2f
__aeabi_i2d __aeabi_ui2f __aeabi_ui2d __aeabi_l2f __aeabi_l2d __aeabi_ul2f
__aeabi_ul2d __addsf3 __subsf3 __mulsf3 __divsf3 __negsf2 __adddf3
__subdf3 __muldf3 __divdf3 __negdf2 __extendsfdf2 __truncdfsf2 __fixsfsi
__fixdfsi __fixunssfsi __fixunsdfsi __floatsisf __floatsidf __floatunsisf
__floatunsidf __cmpsf2 __cmpdf2 __eqsf2 __nesf2 __ltsf2 __lesf2 __gtsf2
__gesf2 __unordsf2 __eqdf2 __nedf2 __ltdf2 __ledf2 __gtdf2 __gedf2
__unorddf2
""".split())

DIVIDE_SYMBOLS = frozenset("""
__aeabi_uidiv __aeabi_idiv __aeabi_uidivmod __aeabi_idivmod __aeabi_uldivmod
__aeabi_ldivmod __udivsi3 __divsi3 __umodsi3 __modsi3 __divdi3 __udivdi3
""".split())

# FPA and VFP mnemonics. No integer ARM instruction starts with a 'v', and
# the FPA families are spelled out because this core has no FPU at all, so the
# only way one of these appears is a compiler that ignored -mfloat-abi=soft.
FLOAT_OPCODE = re.compile(
    r"^\s*[0-9a-f]+:\s+([0-9a-f]{8})\s+(\S+)", re.ASCII)
FPA_OPCODE = re.compile(
    r"^(adf|muf|suf|rsf|dvf|rdf|pow|rpw|rmf|fms|fmd|fcd|fcm|cnf|cmf|mvf|mnf|"
    r"abs|rnd|sqt|log|lgn|exp|sin|cos|tan|asn|acs|atn|urd|nrm|flt|fix|wfs|"
    r"rfs|wfc|rfc|ldf|stf|stfe|lfm|sfm)[sd]", re.ASCII)

FAIL = "  REFUSED "


class Offence(object):
    def __init__(self, where, message):
        self.where = where
        self.message = message

    def __str__(self):
        return "%s: %s" % (self.where, self.message)


def walk_sources(root):
    for directory in DEVICE_DIRS:
        base = os.path.join(root, directory)
        for path, _, names in os.walk(base):
            for name in sorted(names):
                if name.endswith(SOURCE_SUFFIXES):
                    yield os.path.join(path, name)


def read_text(path):
    with open(path, "r", errors="replace") as handle:
        return handle.read()


QUOTED_INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.MULTILINE)


def quoted_includes(path):
    return QUOTED_INCLUDE.findall(read_text(path))


def layer_of(path, root):
    relative = os.path.relpath(path, root)
    for prefix, layer in LAYER_OF_PREFIX:
        if relative == prefix or relative.startswith(prefix + os.sep):
            return layer
    return None


def root_of(path, root):
    """The §12.2 root a path belongs to: the shared library, or one program."""
    relative = os.path.relpath(path, root)
    for directory in ROOT_DIRS:
        if relative == directory or relative.startswith(directory + os.sep):
            return directory
    return None


# --- the checks ------------------------------------------------------------


def check_layers(root, headers=None):
    """A layer may include headers of layers below it, and its own layer's."""
    if headers is None:
        headers = {}
        for path in walk_sources(root):
            if path.endswith(".h"):
                headers[os.path.basename(path)] = path

    offences = []
    for path in walk_sources(root):
        layer = layer_of(path, root)
        if layer is None:
            offences.append(Offence(path, "is not inside a layer of §12.2"))
            continue
        own_header = os.path.splitext(os.path.basename(path))[0] + ".h"
        for include in quoted_includes(path):
            name = os.path.basename(include)
            if name == own_header:
                continue
            target = headers.get(name)
            if target is None:
                offences.append(
                    Offence(path, "includes %r, which is not a header in this "
                                  "tree" % include))
                continue
            target_layer = layer_of(target, root)
            if target_layer is None:
                continue
            same_layer = target_layer == layer
            same_root = root_of(path, root) == root_of(target, root)
            if same_layer and same_root:
                continue
            if target_layer >= layer:
                offences.append(
                    Offence(path, "layer %d includes layer %d (%s): §12.2 "
                                  "allows only the layers below"
                            % (layer, target_layer,
                               os.path.relpath(target, root))))
    return offences


def check_duplicates(root):
    """One header name is one module: duplicate basenames under shared/ refuse.

    The layer check resolves an include by basename, so with two `den_crc32c.h`
    in the tree it cannot tell which one a file meant — which is how §3.1.2's
    duplicate survived. `shared/` is one library, so a name may appear once.

    bootloader/ and firmware/ are the two programs of §12.2, each its own root:
    their same-named entry headers (main.h) are by design, not duplicates, which
    is why this check reads shared/ and nothing else.
    """
    by_name = {}
    for directory, _, names in os.walk(os.path.join(root, "shared")):
        for name in sorted(names):
            if name.endswith(".h"):
                by_name.setdefault(name, []).append(
                    os.path.join(directory, name))

    offences = []
    for name in sorted(by_name):
        paths = sorted(by_name[name])
        if len(paths) < 2:
            continue
        relatives = [os.path.relpath(path, root) for path in paths]
        for path, relative in zip(paths, relatives):
            others = ", ".join(other for other in relatives
                               if other != relative)
            offences.append(
                Offence(path, "shares its basename %s with %s: one module, one "
                              "implementation (§3.1.2)" % (name, others)))
    return offences


def symbols_of(path, nm):
    try:
        output = subprocess.run([nm, "-a", path], check=True,
                                stdout=subprocess.PIPE).stdout.decode(
                                    "utf-8", "replace")
    except (OSError, subprocess.CalledProcessError) as error:
        return None, str(error)
    names = []
    for line in output.splitlines():
        parts = line.split()
        if parts:
            names.append(parts[-1])
    return names, None


def check_float_symbols(names):
    return sorted(set(names) & FLOAT_SYMBOLS)


def check_float(elf, nm, objdump):
    offences = []
    names, error = symbols_of(elf, nm)
    if error is not None:
        return [Offence(elf, "could not be read: %s" % error)]
    for name in check_float_symbols(names):
        offences.append(Offence(elf, "links the soft-float helper %s (§11.4)"
                                % name))

    try:
        text = subprocess.run([objdump, "-d", elf], check=True,
                              stdout=subprocess.PIPE).stdout.decode(
                                  "utf-8", "replace")
    except (OSError, subprocess.CalledProcessError) as error:
        return offences + [Offence(elf, "objdump failed: %s" % error)]

    for line in text.splitlines():
        match = FLOAT_OPCODE.match(line)
        if match is None:
            continue
        mnemonic = match.group(2)
        if mnemonic.startswith("v") or FPA_OPCODE.match(mnemonic):
            offences.append(
                Offence(elf, "contains the floating-point instruction %r"
                        % mnemonic))
    return offences


def divide_callers(objects_root, nm):
    """Which object asks for a divide helper, and what that costs."""
    callers = {}
    helpers = set()
    for path, _, names in os.walk(objects_root):
        for name in sorted(names):
            if not name.endswith(".o"):
                continue
            object_path = os.path.join(path, name)
            try:
                output = subprocess.run([nm, "-u", object_path], check=True,
                                        stdout=subprocess.PIPE).stdout.decode(
                                            "utf-8", "replace")
            except (OSError, subprocess.CalledProcessError):
                continue
            found = set()
            for line in output.splitlines():
                parts = line.split()
                if parts:
                    symbol = parts[-1]
                    if symbol in DIVIDE_SYMBOLS:
                        found.add(symbol)
                        helpers.add(symbol)
            if found:
                callers[os.path.relpath(object_path, objects_root)] = sorted(
                    found)
    return callers, sorted(helpers)


def check_divide(objects_root, nm, elf):
    offences = []
    callers, helpers = divide_callers(objects_root, nm)

    report = ["  divide: %s" % ("no object calls a divide helper"
                                if not callers else
                                "%d object(s) call %s"
                                % (len(callers), ", ".join(helpers)))]
    for path, symbols in sorted(callers.items()):
        report.append("    %-52s %s" % (path, " ".join(symbols)))
        # §13.9's own row: a divide inside a decoder.
        if "formats/decoders" in path.replace(os.sep, "/"):
            offences.append(Offence(path, "a decoder divides (§11.4)"))

    if callers and elf is not None:
        names, error = symbols_of(elf, nm)
        if error is None:
            linked = sorted(set(names) & DIVIDE_SYMBOLS)
            for symbol in linked:
                offences.append(
                    Offence(elf, "the bootloader links %s: no image of this "
                                 "project has a reason to divide (§1.2, §1.4)"
                            % symbol))
    return offences, report


def check_size(ipod_path, limit=IMAGE_MAX):
    path = os.path.abspath(ipod_path)
    if not os.path.exists(path):
        return [Offence(path, "does not exist")]
    size = os.path.getsize(path)
    payload = size - HEADER_BYTES
    if payload > limit:
        return [Offence(path, "payload is %d bytes, the ceiling is %d (§1.4)"
                        % (payload, limit))]
    return []


def check_headers(root):
    offences = []
    for path in walk_sources(root):
        if not path.endswith(".c"):
            continue
        if os.path.relpath(path, root).replace(os.sep, "/") in SECOND_BODY:
            continue
        header = os.path.splitext(path)[0] + ".h"
        if not os.path.exists(header):
            offences.append(
                Offence(path, "has no %s: a module without a public contract "
                              "(§13.14)" % os.path.basename(header)))
            continue
        if os.path.basename(header) not in [
                os.path.basename(include)
                for include in quoted_includes(path)]:
            offences.append(
                Offence(path, "does not include its own header %s (§13.14)"
                        % os.path.basename(header)))
    return offences


def check_asm(root, allowed=ALLOWED_ASM, inline_dir=INLINE_ASM_DIR):
    offences = []
    for path in walk_sources(root):
        relative = os.path.relpath(path, root).replace(os.sep, "/")
        if path.endswith(".S"):
            if relative not in allowed:
                offences.append(
                    Offence(path, "is assembly outside §13.4's closed list"))
            continue
        text = read_text(path)
        # §13.4's list does not depend on a qualifier: `asm volatile (` is the
        # same construct as `asm (`, and so are the inline and goto spellings
        # GCC allows. Four such blocks in the MP3 landing carried exactly the
        # volatile spelling past the narrower pattern.
        if re.search(
            r"\b(__asm__|asm)\b"
            r"(?:\s*\b(?:__volatile__|volatile|__inline__|inline"
            r"|__goto__|goto)\b)*\s*\(", text):
            if not relative.startswith(inline_dir):
                offences.append(
                    Offence(path, "uses inline assembly outside the HAL "
                                  "(§13.4)"))
    return offences


# --- self-tests ------------------------------------------------------------


def compile_fixture(cc_command, source_text, suffix=".c"):
    handle, path = tempfile.mkstemp(suffix=suffix)
    os.write(handle, source_text.encode("utf-8"))
    os.close(handle)
    object_path = path + ".o"
    command = shlex.split(cc_command) + ["-c", path, "-o", object_path]
    subprocess.run(command, check=True)
    return object_path


def selftest(cc_command, nm):
    """Every check against something it must refuse, and a pass it must allow."""
    failures = 0

    def expect(name, offences, should_refuse=True):
        nonlocal failures
        if should_refuse:
            if offences:
                print("  selftest %-10s refused, as required" % name)
            else:
                print("  selftest %-10s DID NOT REFUSE" % name)
                failures += 1
        else:
            if offences:
                print("  selftest %-10s refused something it allows: %s"
                      % (name, offences[0]))
                failures += 1
            else:
                print("  selftest %-10s allowed, as required" % name)

    # float: a real floating-point function, built by the same compiler.
    float_object = compile_fixture(
        cc_command,
        "float den_fixture_float(float value) { return value * 2.0f; }\n")
    names, _ = symbols_of(float_object, nm)
    expect("float", check_float_symbols(names or []))
    os.unlink(float_object)

    # divide: a divisor the compiler cannot turn into a multiply.
    divide_object = compile_fixture(
        cc_command,
        "unsigned den_fixture_divide(unsigned a, unsigned b) { return a / b; }\n")
    output = subprocess.run([nm, "-u", divide_object], check=True,
                            stdout=subprocess.PIPE).stdout.decode("utf-8")
    found = [line.split()[-1] for line in output.splitlines()
             if any(symbol in line for symbol in DIVIDE_SYMBOLS)]
    expect("divide", found)
    os.unlink(divide_object)

    # asm: a file that is not on the closed list, inside a tree that has a
    # layer, and the one file that is.
    directory = tempfile.mkdtemp()
    os.makedirs(os.path.join(directory, "bootloader"))
    with open(os.path.join(directory, "bootloader", "entry.S"), "w") as handle:
        handle.write(".arm\n")
    expect("asm", check_asm(directory), should_refuse=False)
    with open(os.path.join(directory, "bootloader", "stray.S"), "w") as handle:
        handle.write(".arm\n")
    expect("asm", check_asm(directory))
    os.unlink(os.path.join(directory, "bootloader", "stray.S"))

    # asm, qualified: §13.4's list does not depend on a qualifier, so a volatile
    # block is read like the bare one. The HAL is where inline assembly is
    # allowed, which is also the one spelling the tree carries today.
    os.makedirs(os.path.join(directory, "shared", "hal"))
    barrier = os.path.join(directory, "shared", "hal", "den_barrier.c")
    with open(barrier, "w") as handle:
        handle.write('static void den_fixture(void) '
                     '{ asm volatile ("" ::: "memory"); }\n')
    expect("asm", check_asm(directory), should_refuse=False)
    probe = os.path.join(directory, "bootloader", "den_inline.c")
    with open(probe, "w") as handle:
        handle.write('static void den_fixture(void) { asm ("nop"); }\n')
    expect("asm", check_asm(directory))
    with open(probe, "w") as handle:
        handle.write('static void den_fixture(void) '
                     '{ __asm__ volatile ("nop"); }\n')
    expect("asm", check_asm(directory))
    with open(probe, "w") as handle:
        handle.write('static void den_fixture(void) '
                     '{ asm inline ("nop"); }\n')
    expect("asm", check_asm(directory))
    with open(probe, "w") as handle:
        handle.write('static void den_fixture(void) '
                     '{ asm volatile goto ("nop"); }\n')
    expect("asm", check_asm(directory))
    os.unlink(probe)
    os.unlink(barrier)

    # headers: a module with no contract, and then with one.
    module = os.path.join(directory, "bootloader", "den_fixture.c")
    with open(module, "w") as handle:
        handle.write("int den_fixture(void) { return 0; }\n")
    expect("headers", check_headers(directory))
    with open(os.path.splitext(module)[0] + ".h", "w") as handle:
        handle.write("int den_fixture(void);\n")
    with open(module, "w") as handle:
        handle.write('#include "den_fixture.h"\n'
                     "int den_fixture(void) { return 0; }\n")
    expect("headers", check_headers(directory), should_refuse=False)

    # layers: a services file reaching into the screens (refused), one that
    # only reaches down (allowed), and one that reaches sideways into another
    # directory of its own layer (allowed: the layer is the unit, §8).
    os.makedirs(os.path.join(directory, "shared", "ui"))
    os.makedirs(os.path.join(directory, "shared", "services"))
    os.makedirs(os.path.join(directory, "shared", "services", "other"))
    os.makedirs(os.path.join(directory, "shared", "core"))
    with open(os.path.join(directory, "shared", "ui", "den_ui.h"), "w") as h:
        h.write("#ifndef DEN_UI_H\n#define DEN_UI_H\n#endif\n")
    with open(os.path.join(directory, "shared", "core", "den_core.h"), "w") as h:
        h.write("#ifndef DEN_CORE_H\n#define DEN_CORE_H\n#endif\n")
    with open(os.path.join(directory, "shared", "services", "other",
                           "den_peer.h"), "w") as h:
        h.write("#ifndef DEN_PEER_H\n#define DEN_PEER_H\n#endif\n")
    client = os.path.join(directory, "shared", "services", "den_client.c")
    with open(os.path.join(directory, "shared", "services", "den_client.h"),
              "w") as h:
        h.write("#ifndef DEN_CLIENT_H\n#define DEN_CLIENT_H\n#endif\n")
    with open(client, "w") as handle:
        handle.write('#include "den_client.h"\n#include "den_core.h"\n'
                     '#include "den_peer.h"\n')
    expect("layers", check_layers(directory), should_refuse=False)
    with open(client, "w") as handle:
        handle.write('#include "den_client.h"\n#include "den_peer.h"\n'
                     '#include "den_ui.h"\n')
    expect("layers", check_layers(directory))

    # layers across roots: bootloader/ and shared/formats/ both carry the number
    # 4 in the one-way arrow, but §12.2 links the boot chain 1-3 only, so a
    # format header is refused (the layer is the unit, not the number alone).
    os.makedirs(os.path.join(directory, "shared", "formats", "index"))
    with open(os.path.join(directory, "shared", "formats", "index",
                           "den_index.h"), "w") as h:
        h.write("#ifndef DEN_INDEX_H\n#define DEN_INDEX_H\n#endif\n")
    with open(os.path.join(directory, "bootloader", "den_boot_client.c"),
              "w") as handle:
        handle.write('#include "den_index.h"\n')
    expect("layers", check_layers(directory))

    # duplicates: one header name twice under shared/ is §3.1.2's failure; the
    # same name under bootloader/ and firmware/ is each program's own main.h and
    # is by design, which is why only shared/ is read.
    twins = []
    for where in ("shared/services", "shared/core"):
        twin = os.path.join(directory, *where.split("/"), "den_twin.h")
        with open(twin, "w") as handle:
            handle.write("#ifndef DEN_TWIN_H\n#define DEN_TWIN_H\n#endif\n")
        twins.append(twin)
    expect("duplicates", check_duplicates(directory))
    os.unlink(twins[0])
    expect("duplicates", check_duplicates(directory), should_refuse=False)
    os.makedirs(os.path.join(directory, "firmware"))
    for program in ("bootloader", "firmware"):
        with open(os.path.join(directory, program, "main.h"), "w") as handle:
            handle.write("#ifndef MAIN_H\n#define MAIN_H\n#endif\n")
    expect("duplicates", check_duplicates(directory), should_refuse=False)

    for root, _, files in os.walk(directory, topdown=False):
        for name in files:
            os.unlink(os.path.join(root, name))
        os.rmdir(root)

    # size: one byte over §1.4's ceiling, and one byte under it.
    expect("size", check_size_with_size(IMAGE_MAX + HEADER_BYTES + 1))
    expect("size", check_size_with_size(IMAGE_MAX + HEADER_BYTES),
           should_refuse=False)

    return failures


def check_size_with_size(size):
    handle, path = tempfile.mkstemp(suffix=".ipod")
    os.write(handle, b"\0" * size)
    os.close(handle)
    try:
        return check_size(path)
    finally:
        os.unlink(path)


# --- the front end ---------------------------------------------------------


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=".")
    parser.add_argument("--elf")
    parser.add_argument("--ipod")
    parser.add_argument("--objects")
    parser.add_argument("--nm", default="arm-elf-eabi-nm")
    parser.add_argument("--objdump", default="arm-elf-eabi-objdump")
    parser.add_argument("--cc", default="cc")
    parser.add_argument("check", nargs="?", default="all")
    args = parser.parse_args()

    if args.check == "selftest":
        failures = selftest(args.cc, args.nm)
        return 1 if failures else 0

    wanted = ["layers", "duplicates", "float", "divide", "size", "headers",
              "asm"]
    if args.check != "all":
        if args.check not in wanted:
            parser.error("unknown check %r" % args.check)
        wanted = [args.check]

    offences = []
    for name in wanted:
        print("== %s" % name)
        if name == "layers":
            result = check_layers(args.repo)
        elif name == "duplicates":
            result = check_duplicates(args.repo)
        elif name == "float":
            result = check_float(args.elf, args.nm, args.objdump)
        elif name == "divide":
            result, report = check_divide(args.objects, args.nm, args.elf)
            for line in report:
                print(line)
        elif name == "size":
            result = check_size(args.ipod)
            if not result:
                size = os.path.getsize(args.ipod) - HEADER_BYTES
                print("  size: payload %d bytes, %d spare against §1.4"
                      % (size, IMAGE_MAX - size))
        elif name == "headers":
            result = check_headers(args.repo)
        else:
            result = check_asm(args.repo)

        for offence in result:
            print(FAIL + str(offence))
        offences.extend(result)
        if not result:
            print("  ok")

    if offences:
        print("\n%d refusal(s)." % len(offences))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
