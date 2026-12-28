#!/usr/bin/env python3
"""DenPod — the checks of §13.9, as Make targets rather than as a review habit.

A rule that is only in a document is a rule that will be broken by someone who
has not read it, so each of these refuses a build:

    layers     §12.2   a layer reaching past the one below it
    duplicates §3.1.2  two headers with one name under shared/
    float      §13.8   floating point in any image (§11.4)
    divide     §13.9   a divide helper, and which objects ask for one
    size       §1.4    a loaded payload over MOVE's 96,256 bytes
    headers    §13.14  a module without a public contract
    asm        §13.4   assembly outside the closed list

`CHECKS` below is the one list of those checks. The CLI takes its names from it,
den_gates.py takes the entries whose `needs` is "none", and `selftest` runs each
check's own fixtures — so an eighth check is one function, one fixture and one
line here, not an edit in four places that have to agree.

An include is resolved by path: the includer's own directory first, then the
tree. Resolving by basename collapsed two headers with one name into whichever
file the walk reached last, which is how §3.1.2's duplicate survived. The same
index (`header_index`) is what `duplicates` reads, so the two cannot disagree
about what a name means.

`selftest` is the part that makes the rest worth having: every check is run
against a fixture it must refuse, and one it must allow, so a check that has
quietly stopped working fails the build too. A check that has never failed is a
check nobody has seen work.

Standard library only, per §13.13.
"""

import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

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

# The root ordering §12.6 states: shared/ is what both programs compile, so it
# sits below both of them, and the two programs are separate from each other.
# The layer numbers alone cannot say this: firmware is layer 7 and bootloader is
# layer 4, so `firmware -> bootloader` was a layer-down include and passed.
LIBRARY_ROOT = "shared"
PROGRAM_ROOTS = ("bootloader", "firmware")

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

# §1.4: the loaded payload occupies MOVE, not the TTB and stack in the rest
# of the 129,024-byte SRAM window. bootloader.ld and den_image.py enforce the
# same ceiling.
IMAGE_MAX = 96256
HEADER_BYTES = 8

# §13.11's pin, in the one place a check reads it. A toolchain elsewhere is
# still reachable by passing --cc/--nm/--objdump; these are the defaults the
# boot lane's Makefile uses too.
DEFAULT_TOOLCHAIN = os.path.expanduser("~/.rockbox-toolchain/bin")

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

FIXTURE_HEADER = "#ifndef DEN_FIXTURE_H\n#define DEN_FIXTURE_H\n#endif\n"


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
ANGLE_INCLUDE = re.compile(r'^\s*#\s*include\s*<([^>]+)>', re.MULTILINE)

# A preprocessor line, and the one conditional this scanner can decide: the
# literal zero of `#if 0`, the tree's canonical disabled block (with the
# integer suffix spellings GCC accepts). Every other expression stays
# active, because a scanner that guessed at macros would drop includes the
# compiler actually reads -- and a dropped include is a hidden layer
# violation, which is worse than a reported dead one.
_DIRECTIVE = re.compile(r"^#\s*([A-Za-z]+)\b(.*)$")
_ZERO_EXPRESSION = re.compile(r"^0+[UuLl]*$")


def _is_zero(expression):
    return _ZERO_EXPRESSION.match(expression.strip()) is not None


def _without_comments(text):
    """The text with // and /* */ comments blanked, newlines preserved.

    An include inside a comment is not an include: the bare regex read
    `#include "x.h"` out of a block comment and refused a file for a header
    the compiler never saw. Quote state is tracked so a `/*` inside a
    string literal cannot blank the rest of the file, and it resets at each
    newline because a C string never spans one.
    """
    out = []
    i = 0
    n = len(text)
    in_block = False
    quote = None
    while i < n:
        c = text[i]
        if in_block:
            if c == "*" and i + 1 < n and text[i + 1] == "/":
                in_block = False
                out.append("  ")
                i += 2
                continue
            out.append("\n" if c == "\n" else " ")
            i += 1
            continue
        if c == "\n":
            quote = None
            out.append(c)
            i += 1
            continue
        if quote is not None:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if c == quote:
                quote = None
            i += 1
            continue
        if c == '"' or c == "'":
            quote = c
            out.append(c)
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            in_block = True
            out.append("  ")
            i += 2
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def _active_lines(text):
    """The lines the compiler would read, with comments already blanked.

    Only what the scanner *knows* is dead is dropped: a literal `#if 0`
    block (nested deadness included) and its comments. `#else` revives a
    level this scanner itself killed; `#elif` re-decides it. An
    undetermined conditional (`#ifdef`, a real expression) and its `#else`
    stay active, which keeps the old scan-everything behaviour everywhere
    the scanner cannot prove death.
    """
    dead = [False]
    lines = []
    for line in _without_comments(text).splitlines():
        directive = _DIRECTIVE.match(line.strip())
        if directive:
            name = directive.group(1)
            rest = directive.group(2).strip()
            if name in ("if", "ifdef", "ifndef"):
                dead.append(dead[-1] or (name == "if" and _is_zero(rest)))
                continue
            if name == "elif" and len(dead) > 1:
                if dead[-1] and not dead[-2]:
                    dead[-1] = _is_zero(rest)
                continue
            if name == "else" and len(dead) > 1:
                if dead[-1] and not dead[-2]:
                    dead[-1] = False
                continue
            if name == "endif":
                if len(dead) > 1:
                    dead.pop()
                continue
        if not dead[-1]:
            lines.append(line)
    return lines


def _includes(path, pattern):
    return pattern.findall("\n".join(_active_lines(read_text(path))))


def quoted_includes(path):
    return _includes(path, QUOTED_INCLUDE)


def angle_includes(path):
    return _includes(path, ANGLE_INCLUDE)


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


def _inside_root(path, root):
    relative = os.path.relpath(os.path.abspath(path), os.path.abspath(root))
    return relative != os.pardir and not relative.startswith(os.pardir + os.sep)


def header_index(root):
    """Every header under the device roots, by basename: the one table.

    check_layers, check_headers and check_duplicates all read this, so a name
    cannot mean one file to the resolver and another to the duplicate check
    (§3.1.2). Paths are normalized: walk_sources(root=".") yields
    "./shared/...", while a resolved include yields "shared/...".
    """
    index = {}
    for path in walk_sources(root):
        path = os.path.normpath(path)
        if path.endswith(".h"):
            index.setdefault(os.path.basename(path), []).append(path)
    for paths in index.values():
        paths.sort()
    return index


def resolve_include(includer, include, root, index=None):
    """The file a quoted include names: (path, matches).

    The order is the one the compiler uses for a quoted include: beside the
    file that includes it, then the tree. `path` is the file when exactly one
    was found and None otherwise; `matches` carries the candidates, so a caller
    can tell "no such header" (empty) from "more than one" (ambiguous).
    """
    spelling = include.replace("/", os.sep)
    beside = os.path.normpath(
        os.path.join(os.path.dirname(os.path.normpath(includer)), spelling))
    if os.path.isfile(beside) and _inside_root(beside, root):
        return beside, [beside]

    if index is None:
        index = header_index(root)
    wanted = os.path.normpath(spelling).replace(os.sep, "/")
    matches = []
    for paths in index.values():
        for path in paths:
            relative = os.path.relpath(path, root).replace(os.sep, "/")
            if relative == wanted or relative.endswith("/" + wanted):
                matches.append(path)
    matches = sorted(set(matches))
    if len(matches) == 1:
        return matches[0], matches
    return None, matches


# --- the checks ------------------------------------------------------------


def check_layers(root, index=None):
    """A layer may include headers of layers below it, and its own layer's.

    An include is resolved by path (`resolve_include`), not by basename. Two
    headers with one name are an ambiguity and are refused here rather than
    collapsed to whichever the walk reached last; `check_duplicates` refuses
    the same two by name (§3.1.2), which is the other half of the same fault.
    """
    if index is None:
        index = header_index(root)

    offences = []
    for raw in walk_sources(root):
        path = os.path.normpath(raw)
        layer = layer_of(path, root)
        # A header at the root of shared/ or a program belongs to the root, not
        # to a layer: it is allowed as a file and as a target (§12.6), and the
        # root ordering below still applies to it. A .c or .S has no such
        # excuse. For include comparison the shared root header gets the floor
        # layer, so it cannot launder an include from a higher layer.
        if layer is None and not path.endswith(".h"):
            offences.append(Offence(path, "is not inside a layer of §12.2"))
            continue
        if layer is None:
            layer = 1
        includer_root = root_of(path, root)
        own_header = os.path.normpath(os.path.splitext(path)[0] + ".h")
        includes = [(include, False) for include in quoted_includes(path)]
        includes += [(include, True) for include in angle_includes(path)]
        for include, is_angle in includes:
            target, matches = resolve_include(path, include, root, index)
            if target is None and is_angle and not matches:
                # TOOL-04: an unresolved <...> include is a system header
                # (<stdint.h>, <stddef.h>, ...) unless resolve_include found
                # it in header_index, in which case it is an in-repo header
                # and the layer rule below applies exactly as for "...".
                continue
            if target is None:
                if len(matches) > 1:
                    relatives = ", ".join(sorted(
                        os.path.relpath(item, root) for item in matches))
                    offences.append(
                        Offence(path, "includes %r, which resolves to more than "
                                      "one header (%s): a path decides, not a "
                                      "name (§12.2)" % (include, relatives)))
                else:
                    offences.append(
                        Offence(path, "includes %r, which is not a header in "
                                      "this tree" % include))
                continue
            if target == own_header:
                continue
            target_root = root_of(target, root)
            if (includer_root is not None and target_root is not None
                    and includer_root != target_root):
                relative = os.path.relpath(target, root)
                if includer_root == LIBRARY_ROOT:
                    offences.append(
                        Offence(path, "includes %s: shared/ is below both "
                                      "programs, so a library header may not "
                                      "include a program (§12.6)" % relative))
                    continue
                if target_root != LIBRARY_ROOT:
                    offences.append(
                        Offence(path, "includes %s: a program may not include "
                                      "another program (§12.2)" % relative))
                    continue
            target_layer = layer_of(target, root)
            if target_layer is None and target.endswith(".h"):
                target_layer = 1
            if target_layer is None or layer is None:
                continue
            same_layer = target_layer == layer
            same_root = includer_root == target_root
            if same_layer and same_root:
                continue
            if target_layer >= layer:
                offences.append(
                    Offence(path, "layer %d includes layer %d (%s): §12.2 "
                                  "allows only the layers below"
                            % (layer, target_layer,
                               os.path.relpath(target, root))))
    return offences


def check_duplicates(root, index=None):
    """One header name is one module: duplicate basenames under shared/ refuse.

    The layer check resolves an include by path, so it can tell a local header
    from a namesake elsewhere; that does not make the namesake a second module.
    §3.1.2 says a name is one implementation, so `shared/` may hold each name
    once. This check reads the same `header_index` the resolver reads, which is
    how the two answers stay one answer.

    bootloader/ and firmware/ are the two programs of §12.2, each its own root:
    their same-named entry headers (main.h) are by design, not duplicates, which
    is why this check reads shared/ and nothing else.
    """
    if index is None:
        index = header_index(root)

    offences = []
    for name in sorted(index):
        paths = sorted(path for path in index[name]
                       if root_of(path, root) == LIBRARY_ROOT)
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


def symbols_of(path, nm, undefined=False):
    command = [nm] + (["-u"] if undefined else ["-a"]) + [path]
    try:
        output = subprocess.run(command, check=True,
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
    """Which object asks for a divide helper, and which objects nm could not read.

    A failed nm is a finding and not a skip: an object nobody could read is an
    object whose divide symbols nobody knows (§13.9).
    """
    callers = {}
    helpers = set()
    unreadable = []
    for path, _, names in os.walk(objects_root):
        for name in sorted(names):
            if not name.endswith(".o"):
                continue
            object_path = os.path.join(path, name)
            try:
                output = subprocess.run([nm, "-u", object_path], check=True,
                                        stdout=subprocess.PIPE).stdout.decode(
                                            "utf-8", "replace")
            except (OSError, subprocess.CalledProcessError) as error:
                unreadable.append((object_path, str(error)))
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
    return callers, sorted(helpers), unreadable


def check_divide(objects_root, nm, elf, decoder_stems=None):
    offences = []
    decoder_stems = set(decoder_stems) if decoder_stems else set()
    callers, helpers, unreadable = divide_callers(objects_root, nm)

    for path, error in unreadable:
        offences.append(
            Offence(path, "could not be read by nm, so its divide symbols are "
                          "unknown: %s" % error))

    if callers:
        header = ("%d object(s) call %s" % (len(callers), ", ".join(helpers)))
    elif unreadable:
        header = "%d object(s) could not be read" % len(unreadable)
    else:
        header = "no object calls a divide helper"
    report = ["  divide: %s" % header]
    for path, error in unreadable:
        report.append("    %-52s unreadable (%s)" % (path, error))
    for path, symbols in sorted(callers.items()):
        report.append("    %-52s %s" % (path, " ".join(symbols)))
        # §13.9's own row: a divide inside a decoder. TOOL-01: an object
        # built into a flat directory has no formats/decoders in its path,
        # so its stem is matched against the decoder sources' stems too.
        normpath = path.replace(os.sep, "/")
        if "formats/decoders" in normpath or Path(path).stem in decoder_stems:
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
    if size < HEADER_BYTES:
        return [Offence(path, "is %d bytes, shorter than the %d-byte header"
                        % (size, HEADER_BYTES))]
    payload = size - HEADER_BYTES
    if payload > limit:
        return [Offence(path, "payload is %d bytes, the ceiling is %d (§1.4)"
                        % (payload, limit))]
    return []


def check_headers(root, index=None):
    if index is None:
        index = header_index(root)
    offences = []
    for raw in walk_sources(root):
        path = os.path.normpath(raw)
        if not path.endswith(".c"):
            continue
        if os.path.relpath(path, root).replace(os.sep, "/") in SECOND_BODY:
            continue
        header = os.path.normpath(os.path.splitext(path)[0] + ".h")
        if not os.path.exists(header):
            offences.append(
                Offence(path, "has no %s: a module without a public contract "
                              "(§13.14)" % os.path.basename(header)))
            continue
        # §13.14 is a module including *its* header. Comparing resolved paths
        # keeps a namesake elsewhere from passing for this module's contract.
        included = False
        for include in quoted_includes(path):
            target, _ = resolve_include(path, include, root, index)
            if target == header:
                included = True
                break
        if not included:
            offences.append(
                Offence(path, "does not include its own header %s (§13.14)"
                        % os.path.basename(header)))
    return offences


def check_asm(root, allowed=ALLOWED_ASM, inline_dir=INLINE_ASM_DIR):
    offences = []
    for raw in walk_sources(root):
        path = os.path.normpath(raw)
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
        # volatile spelling past the narrower pattern. The keyword itself has
        # three spellings -- `asm`, `__asm__` and `__asm` -- and the short
        # underscore form is the one the pattern used to miss.
        if re.search(
            r"\b(__asm__|__asm|asm)\b"
            r"(?:\s*\b(?:__volatile__|volatile|__inline__|inline"
            r"|__goto__|goto)\b)*\s*\(", text):
            if not relative.startswith(inline_dir):
                offences.append(
                    Offence(path, "uses inline assembly outside the HAL "
                                  "(§13.4)"))
    return offences


# --- self-tests ------------------------------------------------------------


class Probe(object):
    """The temporary trees and compiled fixtures one selftest run owns."""

    def __init__(self, cc_command, nm, objdump=None):
        self.cc = cc_command
        self.nm = nm
        self.objdump = objdump
        self.failures = 0
        self.directories = []

    def tree(self):
        directory = tempfile.mkdtemp(prefix="den-check-")
        self.directories.append(directory)
        return directory

    def expect(self, check, case, offences, should_refuse=True):
        label = "%s/%s" % (check, case)
        if should_refuse:
            if offences:
                print("  selftest %-24s refused, as required" % label)
            else:
                print("  selftest %-24s DID NOT REFUSE" % label)
                self.failures += 1
        else:
            if offences:
                print("  selftest %-24s refused something it allows: %s"
                      % (label, offences[0]))
                self.failures += 1
            else:
                print("  selftest %-24s allowed, as required" % label)

    def fail(self, check, case, message):
        print("  selftest %-24s FAILED: %s"
              % ("%s/%s" % (check, case), message))
        self.failures += 1

    def close(self):
        for directory in self.directories:
            shutil.rmtree(directory, ignore_errors=True)
        self.directories = []


def write_tree(root, relative, text="#"):
    path = os.path.join(root, *relative.split("/"))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as handle:
        handle.write(text)
    return path


def compile_fixture(cc_command, source_text, directory=None):
    handle, source = tempfile.mkstemp(suffix=".c", dir=directory)
    try:
        os.write(handle, source_text.encode("utf-8"))
    finally:
        os.close(handle)
    object_path = source + ".o"
    try:
        subprocess.run(shlex.split(cc_command) + ["-c", source,
                                                  "-o", object_path],
                       check=True)
    except (OSError, subprocess.CalledProcessError):
        for path in (source, object_path):
            if os.path.exists(path):
                os.unlink(path)
        raise
    os.unlink(source)
    return object_path


def selftest_layers(probe):
    tree = probe.tree()
    write_tree(tree, "shared/ui/den_ui.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c", '#include "den_ui.h"\n')
    probe.expect("layers", "up", check_layers(tree))

    tree = probe.tree()
    write_tree(tree, "shared/core/den_core.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c", '#include "den_core.h"\n')
    probe.expect("layers", "below", check_layers(tree), should_refuse=False)

    tree = probe.tree()
    write_tree(tree, "shared/hal/den_hw.h", FIXTURE_HEADER)
    write_tree(tree, "shared/board/6g/den_board.c", '#include "den_hw.h"\n')
    probe.expect("layers", "same-layer", check_layers(tree),
                 should_refuse=False)

    tree = probe.tree()
    write_tree(tree, "bootloader/den_records.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.c",
               '#include "main.h"\n#include "den_records.h"\n')
    probe.expect("layers", "program", check_layers(tree))

    tree = probe.tree()
    write_tree(tree, "bootloader/main.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.c", '#include "../bootloader/main.h"\n')
    probe.expect("layers", "own-path", check_layers(tree))

    tree = probe.tree()
    write_tree(tree, "firmware/den_extra.h", FIXTURE_HEADER)
    write_tree(tree, "shared/core/den_core.c", '#include "den_extra.h"\n')
    probe.expect("layers", "shared-below", check_layers(tree))

    tree = probe.tree()
    write_tree(tree, "shared/den_shared.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.c", '#include "den_shared.h"\n')
    probe.expect("layers", "unlayered", check_layers(tree),
                 should_refuse=False)

    tree = probe.tree()
    write_tree(tree, "shared/hal/den_twin.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/den_twin.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c", '#include "den_twin.h"\n')
    probe.expect("layers", "ambiguous", check_layers(tree))

    # TOOL-04: an angle include of an in-repo header is checked like a
    # quoted one; a system header that resolves nowhere in the tree is not.
    tree = probe.tree()
    write_tree(tree, "shared/ui/den_ui.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c", '#include <den_ui.h>\n')
    probe.expect("layers", "angle-up", check_layers(tree))

    tree = probe.tree()
    write_tree(tree, "shared/services/den_client.c", '#include <stdint.h>\n')
    probe.expect("layers", "angle-system", check_layers(tree),
                 should_refuse=False)

    # An include the compiler never reads is not an include: inside a block
    # comment, inside a line comment, and inside a literal `#if 0` block.
    tree = probe.tree()
    write_tree(tree, "shared/ui/den_ui.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c",
               '/* #include "den_ui.h" */\n'
               '// #include "den_ui.h"\n'
               '#if 0\n#include "den_ui.h"\n#endif\n'
               '#include <stdint.h>\n')
    probe.expect("layers", "commented-out", check_layers(tree),
                 should_refuse=False)

    # ...but the #else of a killed #if 0 is live, and an up-layer include
    # there must still refuse.
    tree = probe.tree()
    write_tree(tree, "shared/ui/den_ui.h", FIXTURE_HEADER)
    write_tree(tree, "shared/core/den_core.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c",
               '#if 0\n#include "den_core.h"\n#else\n#include "den_ui.h"\n#endif\n')
    probe.expect("layers", "if0-else-live", check_layers(tree))

    # A /* inside a string literal must not blank the rest of the file.
    tree = probe.tree()
    write_tree(tree, "shared/ui/den_ui.h", FIXTURE_HEADER)
    write_tree(tree, "shared/services/den_client.c",
               'const char *den_fixture_pattern = "/*";\n'
               '#include "den_ui.h"\n')
    probe.expect("layers", "string-not-comment", check_layers(tree))


def selftest_duplicates(probe):
    tree = probe.tree()
    first = write_tree(tree, "shared/services/den_twin.h", FIXTURE_HEADER)
    write_tree(tree, "shared/core/den_twin.h", FIXTURE_HEADER)
    probe.expect("duplicates", "twins", check_duplicates(tree))
    os.unlink(first)
    probe.expect("duplicates", "one", check_duplicates(tree),
                 should_refuse=False)

    tree = probe.tree()
    write_tree(tree, "bootloader/main.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.h", FIXTURE_HEADER)
    probe.expect("duplicates", "programs", check_duplicates(tree),
                 should_refuse=False)


def selftest_float(probe):
    tree = probe.tree()
    compiled = compile_fixture(
        probe.cc,
        "float den_fixture_float(float value) { return value * 2.0f; }\n",
        tree)
    names, error = symbols_of(compiled, probe.nm)
    if error is not None:
        probe.fail("float", "compiled", error)
    else:
        probe.expect("float", "compiled", check_float_symbols(names))

    clean = compile_fixture(
        probe.cc,
        "unsigned den_fixture_int(unsigned value) { return value + 1u; }\n",
        tree)
    names, error = symbols_of(clean, probe.nm)
    if error is not None:
        probe.fail("float", "clean", error)
    else:
        probe.expect("float", "clean", check_float_symbols(names),
                     should_refuse=False)

    # The opcode half reads the disassembly, and a host-compiled fixture
    # cannot carry an ARM mnemonic, so this fixture is a fake objdump whose
    # output names one VFP instruction for the firmware image only. That is
    # the firmware-only case: the bootloader ELF is clean and the scan must
    # still refuse, because §11.4 binds the firmware image too.
    if probe.objdump is None:
        print("  selftest float/opcode SKIPPED (no objdump given)")
        return
    tree = probe.tree()
    source = "unsigned den_fixture_int(unsigned value) { return value + 1u; }\n"
    boot_elf = os.path.join(tree, "bootloader.elf")
    fw_elf = os.path.join(tree, "firmware.elf")
    os.rename(compile_fixture(probe.cc, source, tree), boot_elf)
    os.rename(compile_fixture(probe.cc, source, tree), fw_elf)
    fake = os.path.join(tree, "objdump")
    with open(fake, "w") as handle:
        handle.write("#!/bin/sh\n"
                     "case \"$*\" in\n"
                     "  *firmware*) printf '  8000:\\te3a00000\\tvadd.f32 s0, s0, s0\\n' ;;\n"
                     "  *) printf '  8000:\\te3a00000\\tmov r0, r0\\n' ;;\n"
                     "esac\n")
    os.chmod(fake, 0o755)
    probe.expect("float", "opcode-clean",
                 check_float(boot_elf, probe.nm, fake), should_refuse=False)
    probe.expect("float", "opcode-firmware-only",
                 check_float(fw_elf, probe.nm, fake))


def selftest_divide(probe):
    tree = probe.tree()
    decoders = os.path.join(tree, "shared", "formats", "decoders")
    os.makedirs(decoders)
    compile_fixture(
        probe.cc,
        "unsigned den_fixture_divide(unsigned a, unsigned b) { return a / b; }\n",
        decoders)
    offences, _ = check_divide(tree, probe.nm, None)
    probe.expect("divide", "decoder", offences)

    tree = probe.tree()
    compile_fixture(
        probe.cc,
        "unsigned den_fixture_divide(unsigned a, unsigned b) { return a / b; }\n",
        tree)
    offences, _ = check_divide(tree, probe.nm, None)
    probe.expect("divide", "elsewhere", offences, should_refuse=False)

    tree = probe.tree()
    write_tree(tree, "broken.o", "not an object\n")
    offences, _ = check_divide(tree, probe.nm, None)
    probe.expect("divide", "nm", offences)

    # TOOL-01: a flat build directory has no formats/decoders in the
    # object's path; the stem matching shared/formats/decoders/den_probe.c
    # is what classifies it as a decoder.
    tree = probe.tree()
    write_tree(tree, "shared/formats/decoders/den_probe.c",
               "unsigned den_probe(unsigned a, unsigned b) { return a / b; }\n")
    flat = os.path.join(tree, "flat")
    os.makedirs(flat)
    compiled = compile_fixture(
        probe.cc,
        "unsigned den_probe(unsigned a, unsigned b) { return a / b; }\n",
        flat)
    os.rename(compiled, os.path.join(flat, "den_probe.o"))
    offences, _ = check_divide(tree, probe.nm, None,
                               decoder_stems={"den_probe"})
    probe.expect("divide", "flat-layout", offences)


def selftest_size(probe):
    probe.expect("size", "over",
                 check_size_with_size(IMAGE_MAX + HEADER_BYTES + 1))
    probe.expect("size", "ceiling",
                 check_size_with_size(IMAGE_MAX + HEADER_BYTES),
                 should_refuse=False)
    probe.expect("size", "header-only",
                 check_size_with_size(HEADER_BYTES),
                 should_refuse=False)
    probe.expect("size", "short-of-header",
                 check_size_with_size(HEADER_BYTES - 1))
    probe.expect("size", "empty",
                 check_size_with_size(0))


def check_size_with_size(size):
    handle, path = tempfile.mkstemp(suffix=".ipod")
    os.write(handle, b"\0" * size)
    os.close(handle)
    try:
        return check_size(path)
    finally:
        os.unlink(path)


def selftest_headers(probe):
    tree = probe.tree()
    write_tree(tree, "bootloader/den_fixture.c",
               "int den_fixture(void) { return 0; }\n")
    probe.expect("headers", "missing", check_headers(tree))
    write_tree(tree, "bootloader/den_fixture.h",
               "int den_fixture(void);\n")
    write_tree(tree, "bootloader/den_fixture.c",
               '#include "den_fixture.h"\n'
               "int den_fixture(void) { return 0; }\n")
    probe.expect("headers", "own", check_headers(tree), should_refuse=False)

    tree = probe.tree()
    write_tree(tree, "bootloader/main.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.h", FIXTURE_HEADER)
    write_tree(tree, "firmware/main.c", '#include "../bootloader/main.h"\n')
    probe.expect("headers", "own-path", check_headers(tree))


def selftest_asm(probe):
    tree = probe.tree()
    write_tree(tree, "bootloader/entry.S", ".arm\n")
    probe.expect("asm", "closed-list", check_asm(tree), should_refuse=False)
    write_tree(tree, "bootloader/stray.S", ".arm\n")
    probe.expect("asm", "stray", check_asm(tree))

    tree = probe.tree()
    write_tree(tree, "shared/hal/den_barrier.c",
               'static void den_fixture(void) '
               '{ asm volatile ("" ::: "memory"); }\n')
    probe.expect("asm", "hal", check_asm(tree), should_refuse=False)

    probe_file = "bootloader/den_inline.c"
    for case, spelling in (
            ("bare", 'asm ("nop")'),
            ("volatile", 'asm volatile ("nop")'),
            ("underscore", '__asm__ volatile ("nop")'),
            ("underscore-short", '__asm volatile ("nop")'),
            ("inline", 'asm inline ("nop")'),
            ("goto", 'asm volatile goto ("nop")')):
        write_tree(tree, probe_file,
                   "static void den_fixture(void) { %s; }\n" % spelling)
        probe.expect("asm", case, check_asm(tree))


def selftest(cc_command, nm, objdump=None):
    """Every check against something it must refuse, and a pass it must allow."""
    for command, label in ((cc_command, "compiler"), (nm, "nm")):
        program = shlex.split(command)[0]
        missing = (not os.path.exists(program) if os.path.sep in program
                   else shutil.which(program) is None)
        if missing:
            print("selftest: no %s at %s" % (label, command))
            return 2
    if objdump is not None:
        program = shlex.split(objdump)[0]
        missing = (not os.path.exists(program) if os.path.sep in program
                   else shutil.which(program) is None)
        if missing:
            # The opcode fixtures need an objdump; without one they are
            # skipped with a note rather than failing the whole selftest.
            print("selftest: no objdump at %s (opcode fixtures skipped)"
                  % objdump)
            objdump = None

    print("== selftest: fixtures built with %s" % cc_command)
    probe = Probe(cc_command, nm, objdump)
    try:
        for check in CHECKS:
            check.selftest(probe)
    finally:
        probe.close()
    print("\nselftest: %d failure(s)" % probe.failures)
    return 1 if probe.failures else 0


# --- the registry ----------------------------------------------------------


class Context(object):
    """What a check may read: the tree, plus the build output it was given."""

    def __init__(self, repo=".", elf=None, ipod=None, objects=None,
                 nm="arm-elf-eabi-nm", objdump="arm-elf-eabi-objdump", cc="cc",
                 firmware_elf=None):
        self.repo = repo
        self.elf = elf
        self.ipod = ipod
        self.objects = objects
        self.nm = nm
        self.objdump = objdump
        self.cc = cc
        # The firmware image, when the caller scans it too: §11.4 binds both
        # images, and until --firmware-elf existed only the boot lane's ELF
        # was ever disassembled.
        self.firmware_elf = firmware_elf


class Check(object):
    """One check: its name, how it runs, how it is proved, and what it needs.

    `needs` is "none" for a check that reads the tree, or the build output it
    cannot run without ("elf", "objects", "ipod"). den_gates.py takes the
    "none" entries by name, so this tuple is the only list of checks: an eighth
    needs a function, a fixture and one line here, and nothing in the CLI, the
    gates or the selftest has to learn its name.
    """

    def __init__(self, name, run, selftest, needs):
        self.name = name
        self.run = run
        self.selftest = selftest
        self.needs = needs


def run_layers(context):
    return check_layers(context.repo)


def run_duplicates(context):
    return check_duplicates(context.repo)


def run_float(context):
    offences = check_float(context.elf, context.nm, context.objdump)
    if context.firmware_elf:
        offences += check_float(context.firmware_elf, context.nm,
                                context.objdump)
    return offences


def run_divide(context):
    decoders_dir = Path(context.repo) / "shared" / "formats" / "decoders"
    decoder_stems = {Path(p).stem for p in decoders_dir.rglob("*.c")}
    offences, report = check_divide(context.objects, context.nm, context.elf,
                                    decoder_stems=decoder_stems)
    for line in report:
        print(line)
    return offences


def run_size(context):
    offences = check_size(context.ipod)
    if not offences:
        size = os.path.getsize(context.ipod) - HEADER_BYTES
        print("  size: payload %d bytes, %d spare against MOVE"
              % (size, IMAGE_MAX - size))
    return offences


def run_headers(context):
    return check_headers(context.repo)


def run_asm(context):
    return check_asm(context.repo)


CHECKS = (
    Check("layers", run_layers, selftest_layers, "none"),
    Check("duplicates", run_duplicates, selftest_duplicates, "none"),
    Check("float", run_float, selftest_float, "elf"),
    Check("divide", run_divide, selftest_divide, "objects"),
    Check("size", run_size, selftest_size, "ipod"),
    Check("headers", run_headers, selftest_headers, "none"),
    Check("asm", run_asm, selftest_asm, "none"),
)


# --- the front end ---------------------------------------------------------


def _tool_or(name, fallback):
    path = os.path.join(DEFAULT_TOOLCHAIN, name)
    return path if os.path.exists(path) else fallback


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=".")
    parser.add_argument("--elf")
    parser.add_argument("--firmware-elf", default=None,
                        help="the firmware image, scanned by the float check "
                             "besides --elf (§11.4 binds both images)")
    parser.add_argument("--ipod")
    parser.add_argument("--objects")
    parser.add_argument("--nm", default=_tool_or("arm-elf-eabi-nm",
                                                 "arm-elf-eabi-nm"))
    parser.add_argument("--objdump", default=_tool_or("arm-elf-eabi-objdump",
                                                      "arm-elf-eabi-objdump"))
    parser.add_argument("--cc", default=_tool_or("arm-elf-eabi-gcc", "cc"))
    parser.add_argument("check", nargs="?", default="all",
                        choices=["all", "selftest"]
                        + [check.name for check in CHECKS])
    args = parser.parse_args()

    if args.check == "selftest":
        return selftest(args.cc, args.nm, args.objdump)

    if args.check == "all":
        wanted = list(CHECKS)
    else:
        wanted = [check for check in CHECKS if check.name == args.check]

    # TOOL-03: a check whose `needs` input was not given is a usage error
    # (parser.error, exit 2), not a TypeError from deep inside the check.
    supplied = {"elf": args.elf, "objects": args.objects, "ipod": args.ipod}
    for check in wanted:
        if check.needs != "none" and supplied.get(check.needs) is None:
            parser.error("%s requires --%s" % (check.name, check.needs))

    context = Context(repo=args.repo, elf=args.elf, ipod=args.ipod,
                      objects=args.objects, nm=args.nm, objdump=args.objdump,
                      cc=args.cc, firmware_elf=args.firmware_elf)

    offences = []
    for check in wanted:
        print("== %s" % check.name)
        result = check.run(context)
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
