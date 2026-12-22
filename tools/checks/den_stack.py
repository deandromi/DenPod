#!/usr/bin/env python3
"""den_stack.py - worst-case static stack depth for DenPod's two images.

A stack budget is a promise in a linker script (``bootloader/bootloader.ld`` has
16 KiB under ``STACK``, ``firmware/firmware.ld`` has 64 KiB under ``.stack``),
and a promise that nothing measures is a comment. This tool measures it from the
linked ELF, not from a guess about the sources:

  compile    Every device source of an image is compiled with the image's own
             flags (read from the makefiles, never restated here) plus
             ``-fstack-usage``, so GCC writes one ``.su`` record per function.
  link       The objects are linked with the image's own linker script and
             ``--gc-sections``, so the call graph is the one the device runs,
             not the one the sources mention.
  analyse    ``objdump -d`` gives the call graph (direct calls, tail calls and
             the indirect branches that break it), the ``.su`` files give each
             frame, and a longest-path walk over the DAG gives the worst-case
             depth and the exact chain that reaches it.

Three conditions are refused rather than reported:

  dynamic    a function whose frame is ``dynamic`` without ``bounded``: its
             stack is only known at run time, so no static number is honest.
  recursion  a cycle in the call graph: the depth is unbounded by construction.
  unmapped   a function in the linked ``.text`` with no ``.su`` record. A
             number that silently treats it as zero is worse than no number.

The budgets are checked last: an image over its linker script's stack is a
refusal too, and the chain that reaches the depth is printed so the fix has an
address.

This module is also a library. ``parse_su_file`` and ``analyze_elf`` are the
reusable half, so the host suite can compile tiny ARM fixtures and analyse them
without rebuilding DenPod.

Standard library only, per §13.13.

    python3 tools/checks/den_stack.py
    python3 tools/checks/den_stack.py --only firmware --json build/stack.json
"""

import argparse
import collections
import concurrent.futures
import json
import os
import re
import shlex
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))

# §13.11's pin and the toolchain the boot lane's Makefile uses by default. A
# toolchain elsewhere is still reachable through --toolchain or DEN_TOOLCHAIN;
# this is the same default den_check.py and den_gates.py carry.
DEFAULT_TOOLCHAIN = os.path.join(os.path.expanduser("~"), ".rockbox-toolchain", "bin")
DEFAULT_PIN = "9.5.0"

# The linker scripts' stack sizes, kept here as the CLI's defaults and read
# again from the scripts by nothing: a script that changes its stack must change
# this default in the same commit, which is exactly the visibility wanted.
BOOT_BUDGET = 16384
FW_BUDGET = 65536

# §13.4: the only assembly in an image is the bootloader's entry.S. Its
# functions are hand-written and have no compiler-generated frame record, so
# they are zero-cost nodes in the graph. A library caller with other assembly
# passes its own set.
ASM_ZERO_SYMBOLS = frozenset((
    "den_vectors",
    "den_entry",
    "den_relocated",
    "den_halt",
    "den_boot_jump",
    "den_mmu_enable",
))

# The roots of each image. den_entry/den_start are the entry points; den_main is
# named too because both programs call it and it is the one function a reader
# would call "the program".
BOOT_ROOTS = ("den_entry", "den_main")
FW_ROOTS = ("den_start", "den_main")


class StackRefusal(Exception):
    """A stack claim that cannot be made: dynamic frame, cycle, unmapped code.

    The message is the report. The CLI prints it verbatim and exits non-zero;
    the library raises it so a test can assert on it.
    """

    def __init__(self, message, analysis=None):
        Exception.__init__(self, message)
        self.analysis = analysis


# --- the .su record ---------------------------------------------------------

SuEntry = collections.namedtuple(
    "SuEntry", "path line column function frame qualifier")


def parse_su_text(text, source="<su>"):
    """Reads GCC's -fstack-usage output into SuEntry records.

    A line is ``<file>:<line>:<col>:<func>\\t<bytes>\\t<qualifier>``. The path may
    contain ':' (a Windows drive, a colon in a directory name), so the fields
    are split from the right: the function name is the last ':' field, and the
    tab is what separates the frame from the qualifier. Splitting on ':' from
    the left is the bug this comment exists to prevent.
    """
    entries = []
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.rstrip("\r\n")
        if not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 3:
            # A hand-written or space-separated record is not GCC's format.
            parts = line.split(None, 2)
        if len(parts) < 3:
            raise StackRefusal(
                "%s:%d: cannot parse a stack-usage line: %r" % (source, number, line))
        head, size, qualifier = parts[0], parts[1], ",".join(parts[2:])
        try:
            frame = int(size)
        except ValueError:
            raise StackRefusal(
                "%s:%d: the frame is not a number: %r" % (source, number, size))
        fields = head.rsplit(":", 3)
        if len(fields) != 4:
            raise StackRefusal(
                "%s:%d: cannot find file:line:column:function in %r"
                % (source, number, head))
        path, line_number, column, function = fields
        try:
            line_number = int(line_number)
            column = int(column)
        except ValueError:
            raise StackRefusal(
                "%s:%d: malformed location in %r" % (source, number, head))
        entries.append(SuEntry(path, line_number, column, function, frame,
                               qualifier.strip()))
    return entries


def parse_su_file(path):
    """The SuEntry records of one .su file."""
    with open(path, "r", errors="replace") as handle:
        return parse_su_text(handle.read(), path)


def is_unbounded_dynamic(qualifier):
    """True for a bare ``dynamic``; ``dynamic,bounded`` has a known bound."""
    parts = [part.strip() for part in qualifier.split(",")]
    return "dynamic" in parts and "bounded" not in parts


# --- names ------------------------------------------------------------------

# GCC's clone suffixes. A .su record may carry them, an ELF symbol may carry
# them, and the two do not always agree (a function renamed after the .su was
# written is the ordinary case), so both sides are stripped before matching.
_CLONE_SUFFIX = re.compile(
    r"(?:\.(?:isra|constprop|part|cold|hot|clone)(?:\.\d+)?|\.\d+)$")


def base_function_name(name):
    """The name without GCC's clone suffixes, stripped until stable."""
    previous = None
    while previous != name:
        previous = name
        name = _CLONE_SUFFIX.sub("", name)
    return name


def is_veneer(name):
    """A linker veneer: a thunk with no frame of its own.

    ARM's long-branch veneers are named ``__<symbol>_veneer`` (and the old
    interworking forms ``<symbol>_from_arm``/``_from_thumb``). They exist only
    to reach a target the branch cannot encode, so their stack cost is zero and
    their branch is the real edge.
    """
    return (name.endswith("_veneer") or name.endswith("_from_arm")
            or name.endswith("_from_thumb"))


# --- the ELF ----------------------------------------------------------------

ElfFunction = collections.namedtuple("ElfFunction", "name address size")
Indirect = collections.namedtuple("Indirect", "caller instruction address")

_HEADER = re.compile(r"^([0-9a-fA-F]+)\s+<([^>]+)>:\s*$")
_INSN = re.compile(r"^\s*([0-9a-fA-F]+):\s+(\S+)(?:\s+(.*))?$")
_DIRECT = re.compile(r"^(bl|blx)\s+[0-9a-fA-F]+\s+<([^>]+)>$")
_BRANCH = re.compile(
    r"^(b|beq|bne|bcs|bcc|bmi|bpl|bvs|bvc|bhi|bls|bge|blt|bgt|ble)"
    r"\s+[0-9a-fA-F]+\s+<([^>]+)>$")
_INDIRECT_REGISTER = re.compile(r"^(bx|blx)\w*\s+(\w+)$")
_MOV_PC = re.compile(r"^mov\w*\s+pc\s*,\s*(\w+)$")
_LDR_PC = re.compile(r"^ldr\w*\s+pc\s*,")
_ADD_PC = re.compile(r"^add\w*\s+pc\s*,")


def _run(command, cwd=None, what=None):
    """Run a tool and return its stdout, or refuse with what it said."""
    try:
        result = subprocess.run(command, cwd=cwd, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
    except OSError as error:
        raise StackRefusal("cannot run %s: %s" % (command[0], error))
    output = result.stdout.decode("utf-8", "replace")
    if result.returncode != 0:
        label = what or " ".join(command[:2])
        raise StackRefusal("%s failed (%d):\n%s"
                           % (label, result.returncode, output.rstrip()))
    return output


def elf_symbols(elf_path, nm):
    """The defined text symbols of an ELF: name -> (address, size)."""
    output = _run([nm, "-S", "--defined-only", elf_path], what="nm")
    symbols = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 4:
            address, size, kind, name = fields
        elif len(fields) == 3:
            address, kind, name = fields
            size = "0"
        else:
            continue
        if kind not in ("t", "T", "w", "W"):
            continue
        try:
            symbols[name] = (int(address, 16), int(size, 16))
        except ValueError:
            continue
    return symbols


def disassemble(elf_path, objdump):
    """The disassembly as [(symbol, [(address, mnemonic, operands), ...]), ...].

    ``--no-show-raw-insn`` keeps the parse to one shape; a comment after ';'
    (objdump's symbol annotation) is removed before the operands are matched, so
    ``ldr pc, [pc, #20] ; 8028 <foo>`` is still an indirect branch and
    ``bl 8008 <foo>`` is still a direct call.
    """
    output = _run([objdump, "-d", "--no-show-raw-insn", elf_path],
                  what="objdump")
    blocks = []
    current = None
    for raw in output.splitlines():
        header = _HEADER.match(raw)
        if header:
            current = (header.group(2), [])
            blocks.append(current)
            continue
        if current is None:
            continue
        instruction = _INSN.match(raw)
        if not instruction:
            continue
        address = int(instruction.group(1), 16)
        mnemonic = instruction.group(2)
        operands = (instruction.group(3) or "").strip()
        if ";" in operands:
            operands = operands.split(";", 1)[0].rstrip()
        current[1].append((address, mnemonic, operands))
    return blocks


def _index_su(entries):
    exact = {}
    normalized = {}
    for entry in entries:
        exact.setdefault(entry.function, []).append(entry)
        normalized.setdefault(base_function_name(entry.function), []).append(entry)
    return exact, normalized


def _is_indirect(mnemonic, operands):
    """True for a branch whose target is a register, not a symbol."""
    text = (mnemonic + " " + operands).strip()
    match = _INDIRECT_REGISTER.match(text)
    if match:
        return not (match.group(1).startswith("bx") and match.group(2) == "lr")
    match = _MOV_PC.match(text)
    if match:
        return match.group(1) != "lr"
    return bool(_LDR_PC.match(text) or _ADD_PC.match(text))


class Analysis(object):
    """One image's measured stack, in the shape a report and a test both read."""

    def __init__(self, elf, budget, roots, depth, chain, top_frames, indirect,
                 ambiguities, veneers, root_depths, notes, recursion=()):
        self.elf = elf
        self.budget = budget
        self.roots = roots
        self.depth = depth
        self.chain = chain
        self.top_frames = top_frames
        self.indirect = indirect
        self.ambiguities = ambiguities
        self.veneers = veneers
        self.root_depths = root_depths
        self.notes = notes
        self.recursion = list(recursion)

    @property
    def proven(self):
        """False when a cycle was cut or an indirect call's target is unknown:
        depth is a lower bound."""
        return (not self.recursion) and (not self.indirect)

    @property
    def percent(self):
        if not self.budget:
            return 0.0
        return 100.0 * self.depth / self.budget

    @property
    def over_budget(self):
        return self.depth > self.budget

    def require_budget(self):
        """Refuse an image over its linker script's stack, naming the chain."""
        if not self.over_budget:
            return
        lines = [
            "REFUSED: worst-case stack is %d bytes against a %d-byte budget "
            "(%d over)" % (self.depth, self.budget, self.depth - self.budget),
            "  worst chain:",
        ]
        for step in self.chain:
            lines.append("    %-44s %6d  cumulative %6d"
                         % (step["function"], step["frame"],
                            step["cumulative"]))
        if not self.proven:
            lines.append("  (a lower bound: recursion and/or unresolved "
                         "indirect calls; --allow-recursion cuts cycles "
                         "only, and no flag resolves an indirect call)")
        raise StackRefusal("\n".join(lines), self)

    def as_dict(self):
        return {
            "elf": self.elf,
            "budget": self.budget,
            "depth": self.depth,
            "percent": round(self.percent, 2),
            "over_budget": self.over_budget,
            "proven": self.proven,
            "roots": list(self.roots),
            "root_depths": dict(self.root_depths),
            "chain": self.chain,
            "top_frames": self.top_frames,
            "indirect": self.indirect,
            "indirect_count": len(self.indirect),
            "ambiguities": self.ambiguities,
            "veneers": sorted(self.veneers),
            "dynamic": [],
            "recursion": self.recursion,
            "notes": self.notes,
        }


def analyze_elf(elf_path, su_paths, roots, budget, objdump,
                asm_zero_syms=ASM_ZERO_SYMBOLS, nm=None, enforce_budget=False,
                allow_recursion=False):
    """Worst-case stack depth of one linked ELF.

    This is the library seam the host suite uses: it takes an ELF, the .su files
    its objects produced, the roots to measure from and the budget, and returns
    an Analysis. It raises StackRefusal for the three conditions that make a
    number dishonest (dynamic frame, recursion, unmapped function); the budget
    is checked only when ``enforce_budget`` is true, because a caller that wants
    to print the chain before refusing needs the Analysis first.

    ``allow_recursion`` does not make a cycle safe: it cuts each back edge,
    records the cycle paths in the Analysis and returns a depth that is a lower
    bound (``Analysis.proven`` is false). It exists for a tree with a known,
    data-bounded recursion whose cost the owner still wants to see; the default
    is the refusal, because a static tool cannot prove the bound.

    ``nm`` defaults to the nm beside ``objdump``, so one toolchain directory is
    enough.
    """
    if nm is None:
        candidate = os.path.join(os.path.dirname(objdump), "arm-elf-eabi-nm")
        nm = candidate if os.path.exists(candidate) else "nm"

    entries = []
    for path in su_paths:
        entries.extend(parse_su_file(path))

    dynamic = [entry for entry in entries if is_unbounded_dynamic(entry.qualifier)]
    if dynamic:
        lines = ["REFUSED: unbounded dynamic stack in %d function(s):"
                 % len(dynamic)]
        for entry in dynamic:
            lines.append("  %s:%d %s  %s"
                         % (entry.path, entry.line, entry.function,
                            entry.qualifier))
        lines.append("  A VLA or alloca has no static bound; the budget cannot "
                     "be proven, so it is refused (§12.8).")
        raise StackRefusal("\n".join(lines))

    exact, normalized = _index_su(entries)

    def candidates(name):
        if name in exact:
            return exact[name]
        return normalized.get(base_function_name(name), [])

    symbols = elf_symbols(elf_path, nm)
    blocks = disassemble(elf_path, objdump)
    notes = []

    nodes = {}
    for name, (address, size) in symbols.items():
        if name.startswith("$"):
            continue
        if (size > 0 or candidates(name) or name in asm_zero_syms
                or is_veneer(name) or name in roots):
            nodes[name] = ElfFunction(name, address, size)
    for name, _instructions in blocks:
        if name.startswith("$") or name in nodes:
            continue
        if candidates(name):
            nodes[name] = ElfFunction(name, 0, 0)

    edges = dict((name, set()) for name in nodes)
    indirect = []
    veneers = set(name for name in nodes if is_veneer(name))
    current = None
    for name, instructions in blocks:
        # A block whose symbol is not a node owns no edges: leaving `current`
        # at the previous node would attribute this block's calls and indirect
        # branches to a function that never executed them.
        current = name if name in nodes else None
        if current is None:
            continue
        for address, mnemonic, operands in instructions:
            text = (mnemonic + " " + operands).strip()
            direct = _DIRECT.match(text)
            if direct:
                target = direct.group(2)
                if "+" in target:
                    continue
                if target not in nodes:
                    # A call target the symbol table did not describe. It is
                    # kept as a node on purpose: the frame check below then
                    # refuses it by name instead of pretending it is free.
                    nodes[target] = ElfFunction(target, 0, 0)
                    edges[target] = set()
                edges[current].add(target)
                continue
            branch = _BRANCH.match(text)
            if branch:
                target = branch.group(2)
                if "+" in target or target == current:
                    continue
                if target in nodes:
                    edges[current].add(target)
                continue
            if current in asm_zero_syms or current in veneers:
                continue
            if _is_indirect(mnemonic, operands):
                indirect.append(Indirect(current, text, address))

    frames = {}
    ambiguities = {}
    unmapped = []
    for name in sorted(nodes):
        found = candidates(name)
        if found:
            values = sorted(set(entry.frame for entry in found))
            frames[name] = values[-1]
            if len(found) > 1:
                ambiguities[name] = {"records": len(found),
                                     "min": values[0], "max": values[-1]}
        elif name in asm_zero_syms or name in veneers:
            frames[name] = 0
        else:
            unmapped.append(name)

    if unmapped:
        lines = ["REFUSED: %d function(s) in %s have no stack-usage record:"
                 % (len(unmapped), elf_path)]
        for name in unmapped:
            lines.append("  %s" % name)
        lines.append("  Compile the image with -fstack-usage, or name genuine "
                     "assembly in asm_zero_syms.")
        raise StackRefusal("\n".join(lines))

    present_roots = [root for root in roots if root in nodes]
    for root in roots:
        if root not in nodes:
            notes.append("root %s is not in the image" % root)
    if not present_roots:
        raise StackRefusal("REFUSED: none of the roots %s are in %s"
                           % (", ".join(roots), elf_path))

    # --- cycles, before any depth is computed ------------------------------
    # Every back edge is a cycle. The default is a refusal: a cycle has no worst
    # case. --allow-recursion cuts the back edges and keeps the paths, so the
    # depth that follows is an honest lower bound rather than a silent zero.
    WHITE, GRAY, BLACK = 0, 1, 2
    colour = dict((name, WHITE) for name in nodes)
    parent = {}
    back_edges = []
    cycles = []
    for start in sorted(nodes):
        if colour[start] != WHITE:
            continue
        colour[start] = GRAY
        stack = [(start, iter(sorted(edges[start])))]
        while stack:
            node, children = stack[-1]
            try:
                child = next(children)
            except StopIteration:
                colour[node] = BLACK
                stack.pop()
                continue
            if child not in colour:
                continue
            if colour[child] == WHITE:
                parent[child] = node
                colour[child] = GRAY
                stack.append((child, iter(sorted(edges[child]))))
            elif colour[child] == GRAY:
                back_edges.append((node, child))
                path = [node]
                while path[-1] != child:
                    path.append(parent[path[-1]])
                path.reverse()
                path.append(child)
                cycles.append(path)
    if cycles and not allow_recursion:
        raise StackRefusal(
            "REFUSED: recursion in the call graph: %s\n"
            "  A cycle has no worst case; break it or the budget is meaningless."
            % " -> ".join(cycles[0]))

    walk = dict((name, set(edges[name])) for name in nodes)
    for caller, target in back_edges:
        walk[caller].discard(target)

    # --- longest path over the DAG -----------------------------------------
    # Kahn's order, then a reverse pass: no recursion in this tool either, so a
    # deep image cannot hit Python's stack limit while measuring the stack.
    indegree = dict((name, 0) for name in nodes)
    for name in nodes:
        for child in walk[name]:
            indegree[child] = indegree.get(child, 0) + 1
    queue = collections.deque(sorted(name for name in nodes if indegree[name] == 0))
    order = []
    while queue:
        name = queue.popleft()
        order.append(name)
        for child in sorted(walk[name]):
            indegree[child] -= 1
            if indegree[child] == 0:
                queue.append(child)
    if len(order) != len(nodes):  # pragma: no cover - the cycle check above
        raise StackRefusal("REFUSED: the call graph is not a DAG")

    depth = {}
    best_path = {}
    for name in reversed(order):
        best = 0
        best_child = None
        for child in sorted(walk[name]):
            if depth[child] > best:
                best = depth[child]
                best_child = child
        depth[name] = frames[name] + best
        best_path[name] = [name] + (best_path[best_child] if best_child else [])

    root_depths = dict((root, depth[root]) for root in present_roots)
    worst_root = max(sorted(root_depths), key=lambda root: root_depths[root])
    names = best_path[worst_root]
    chain = []
    cumulative = 0
    for name in names:
        cumulative += frames[name]
        chain.append({"function": name, "frame": frames[name],
                      "cumulative": cumulative})

    top = sorted(((name, frame) for name, frame in frames.items() if frame),
                 key=lambda item: (-item[1], item[0]))[:10]
    top_frames = [{"function": name, "frame": frame} for name, frame in top]

    analysis = Analysis(
        elf=elf_path, budget=budget, roots=present_roots, depth=depth[worst_root],
        chain=chain, top_frames=top_frames, indirect=indirect,
        ambiguities=ambiguities, veneers=veneers, root_depths=root_depths,
        notes=notes, recursion=cycles)
    if enforce_budget:
        analysis.require_budget()
    return analysis


# --- the build --------------------------------------------------------------

_VARIABLE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*[:+?]?=\s*(.*)$")


def pinned_version(repo):
    """DEN_PIN from the root Makefile, or §13.11's value if it cannot be read."""
    try:
        with open(os.path.join(repo, "Makefile"), "r", errors="replace") as handle:
            for line in handle:
                match = re.match(r"^DEN_PIN\s*[:+?]?=\s*(\S+)", line)
                if match:
                    return match.group(1)
    except OSError:
        pass
    return DEFAULT_PIN


def tool_paths(toolchain):
    return (os.path.join(toolchain, "arm-elf-eabi-gcc"),
            os.path.join(toolchain, "arm-elf-eabi-objdump"),
            os.path.join(toolchain, "arm-elf-eabi-nm"))


def check_pin(gcc, pin):
    """§13.11: the compiler is the pin, or nothing is measured."""
    if not os.path.exists(gcc):
        raise StackRefusal(
            "REFUSED: no compiler at %s\n"
            "  set DEN_TOOLCHAIN or --toolchain to the pinned arm-elf-eabi %s "
            "toolchain" % (gcc, pin))
    version = _run([gcc, "-dumpversion"], what="gcc -dumpversion").strip()
    if version != pin:
        identity = _run([gcc, "--version"], what="gcc --version").splitlines()
        raise StackRefusal(
            "REFUSED: compiler is %s, the pin is %s (§13.11)\n         %s"
            % (version, pin, identity[0] if identity else gcc))


def make_variables(repo, toolchain, makefile, goal):
    """The make database of one program, without running a recipe.

    ``make -n -p`` expands the makefiles exactly as a build would (the flags,
    the source lists, the include roots) and executes nothing. Parsing the
    assignment lines is what keeps this tool from carrying a second copy of
    §13.8's flags: the copy in the root Makefile stays the only one.
    """
    environment = os.environ.copy()
    environment["DEN_TOOLCHAIN"] = toolchain
    # A recursive make must not inherit the parent's jobserver: this call runs
    # no recipe, and the inherited descriptors are what make warns about.
    for name in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL"):
        environment.pop(name, None)
    result = subprocess.run(
        ["make", "-n", "-p", "-f", makefile, goal], cwd=repo,
        env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode != 0:
        # A make that failed but still printed assignments used to pass
        # silently: the database of a broken makefile is not the build's
        # flags, and measuring with them would measure a different image.
        raise StackRefusal(
            "REFUSED: `make -n -p -f %s %s` exited %d:\n%s"
            % (makefile, goal, result.returncode,
               result.stderr.decode("utf-8", "replace").rstrip()))
    variables = {}
    for line in result.stdout.decode("utf-8", "replace").splitlines():
        match = _VARIABLE.match(line)
        if match:
            variables[match.group(1)] = match.group(2).strip()
    if not variables:
        raise StackRefusal(
            "REFUSED: `make -n -p -f %s %s` produced no make database:\n%s"
            % (makefile, goal,
               result.stderr.decode("utf-8", "replace").rstrip()))
    return variables


def _need(variables, names, makefile):
    missing = [name for name in names if not variables.get(name)]
    if missing:
        raise StackRefusal(
            "REFUSED: %s did not define %s; the build changed shape and this "
            "tool reads it by name" % (makefile, ", ".join(missing)))


def ensure_atlas(repo, toolchain):
    """The firmware links the generated atlas; ask the ui lane for it if absent."""
    atlas = os.path.join(repo, "build", "ui", "gen", "den_ui_atlas.c")
    if os.path.exists(atlas):
        return atlas
    environment = os.environ.copy()
    environment["DEN_TOOLCHAIN"] = toolchain
    for name in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL"):
        environment.pop(name, None)
    result = subprocess.run(["make", "-f", "mk/ui.mk", "atlas"], cwd=repo,
                            env=environment, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    if result.returncode != 0 or not os.path.exists(atlas):
        raise StackRefusal(
            "REFUSED: the ui atlas is missing and could not be generated:\n%s"
            % result.stdout.decode("utf-8", "replace").rstrip())
    return atlas


def _relative(source, repo):
    return os.path.relpath(source, repo) if os.path.isabs(source) else source


def _object_path(build_dir, image, source):
    stem = os.path.splitext(source)[0]
    return os.path.join(build_dir, image, "obj", stem + ".o")


def _compile_one(repo, gcc, flags, source, obj, stack_usage, verbose):
    directory = os.path.dirname(obj)
    if directory:
        os.makedirs(directory, exist_ok=True)
    command = [gcc] + flags
    if stack_usage:
        command.append("-fstack-usage")
    command += ["-c", source, "-o", obj]
    if verbose:
        print("  compile %s" % source)
    result = subprocess.run(command, cwd=repo, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    if result.returncode != 0:
        raise StackRefusal(
            "REFUSED: %s did not compile:\n%s\n  %s"
            % (source, result.stdout.decode("utf-8", "replace").rstrip(),
               " ".join(shlex.quote(part) for part in command)))


def _compile_all(repo, jobs, verbose):
    """Compile (gcc, flags, source, object, stack_usage) jobs in parallel."""
    workers = max(1, min(len(jobs), os.cpu_count() or 4))
    error = None
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        futures = [pool.submit(_compile_one, repo, gcc, flags, source, obj,
                               usage, verbose)
                   for (gcc, flags, source, obj, usage) in jobs]
        for future in concurrent.futures.as_completed(futures):
            try:
                future.result()
            except StackRefusal as refusal:
                if error is None:
                    error = refusal
    if error is not None:
        raise error


def _link(repo, gcc, flags, linker_script, elf, objects, verbose):
    directory = os.path.dirname(elf)
    if directory:
        os.makedirs(directory, exist_ok=True)
    command = ([gcc] + flags + ["-nostdlib", "-Wl,--gc-sections",
                                "-Wl,-T," + linker_script, "-o", elf] + objects)
    if verbose:
        print("  link %s" % elf)
    result = subprocess.run(command, cwd=repo, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    if result.returncode != 0:
        raise StackRefusal("REFUSED: the link failed:\n%s"
                           % result.stdout.decode("utf-8", "replace").rstrip())


def _su_path(obj):
    return os.path.splitext(obj)[0] + ".su"


def _split(value):
    return shlex.split(value)


def _unique(items):
    return list(collections.OrderedDict.fromkeys(items))


def build_bootloader(repo, toolchain, build_dir, budget, verbose,
                     allow_recursion=False):
    """Compile, link and analyse the bootloader image."""
    gcc, objdump, nm = tool_paths(toolchain)
    variables = make_variables(repo, toolchain, "bootloader/Makefile", "image")
    _need(variables, ("IMAGE_C", "IMAGE_S", "BOOT_CFLAGS"), "bootloader/Makefile")
    sources = _unique(_relative(source, repo)
                      for source in variables["IMAGE_C"].split())
    assembly = _unique(_relative(source, repo)
                       for source in variables["IMAGE_S"].split())
    flags = _split(variables["BOOT_CFLAGS"])
    image_dir = os.path.join(build_dir, "bootloader")

    jobs = [(gcc, flags, source, _object_path(build_dir, "bootloader", source), True)
            for source in sources]
    jobs += [(gcc, flags, source, _object_path(build_dir, "bootloader", source), False)
             for source in assembly]
    _compile_all(repo, jobs, verbose)

    objects = [_object_path(build_dir, "bootloader", source)
               for source in sources + assembly]
    su_paths = [_su_path(obj) for obj in objects if os.path.exists(_su_path(obj))]
    elf = os.path.join(image_dir, "bootloader.elf")
    _link(repo, gcc, flags, os.path.join(repo, "bootloader", "bootloader.ld"),
          elf, objects, verbose)
    return analyze_elf(elf, su_paths, BOOT_ROOTS, budget, objdump, nm=nm,
                       allow_recursion=allow_recursion)


def build_firmware(repo, toolchain, build_dir, budget, verbose,
                   allow_recursion=False):
    """Compile, link and analyse the firmware image."""
    gcc, objdump, nm = tool_paths(toolchain)
    atlas = ensure_atlas(repo, toolchain)
    variables = make_variables(repo, toolchain, "mk/firmware.mk", "firmware-image")
    _need(variables, ("FW_DEVICE_SRC", "FW_IMAGE_DEVICE_SRC",
                      "FW_DEVICE_CFLAGS", "DEN_ARCH"), "mk/firmware.mk")
    sources = _unique(_relative(source, repo)
                      for source in (variables["FW_DEVICE_SRC"].split()
                                     + variables["FW_IMAGE_DEVICE_SRC"].split()
                                     + [atlas]))
    flags = _split(variables["FW_DEVICE_CFLAGS"])
    arch = _split(variables["DEN_ARCH"])
    image_dir = os.path.join(build_dir, "firmware")

    jobs = [(gcc, flags, source, _object_path(build_dir, "firmware", source), True)
            for source in sources]
    _compile_all(repo, jobs, verbose)

    objects = [_object_path(build_dir, "firmware", source) for source in sources]
    su_paths = [_su_path(obj) for obj in objects if os.path.exists(_su_path(obj))]
    elf = os.path.join(image_dir, "firmware.elf")
    _link(repo, gcc, arch, os.path.join(repo, "firmware", "firmware.ld"),
          elf, objects, verbose)
    return analyze_elf(elf, su_paths, FW_ROOTS, budget, objdump, nm=nm,
                       allow_recursion=allow_recursion)


# --- the report -------------------------------------------------------------

def print_report(name, analysis, out=sys.stdout, verbose=False):
    print("== %s: %s" % (name, analysis.elf), file=out)
    label = ("worst-case static stack" if analysis.proven
             else "static stack lower bound (recursion and/or unresolved "
                  "indirect calls)")
    print("   %s: %d of %d bytes (%.1f%%), from %s"
          % (label, analysis.depth, analysis.budget, analysis.percent,
             analysis.chain[0]["function"]), file=out)
    print("   worst-case chain:", file=out)
    for step in analysis.chain:
        print("     %-46s %6d  cumulative %6d"
              % (step["function"], step["frame"], step["cumulative"]), file=out)
    print("   top frames:", file=out)
    for item in analysis.top_frames:
        print("     %-46s %6d" % (item["function"], item["frame"]), file=out)
    callers = collections.Counter(item.caller for item in analysis.indirect)
    print("   indirect calls: %d site(s) in %d function(s)%s"
          % (len(analysis.indirect), len(callers),
             "" if not callers else " ("
             + ", ".join("%s x%d" % (caller, count)
                         for caller, count in sorted(callers.items())) + ")"),
          file=out)
    if verbose:
        for item in analysis.indirect:
            print("     %s  %s  at 0x%x"
                  % (item.caller, item.instruction, item.address), file=out)
    if analysis.ambiguities:
        print("   ambiguous static names (conservative max taken):", file=out)
        for function, record in sorted(analysis.ambiguities.items()):
            print("     %-46s %d records, %d..%d bytes"
                  % (function, record["records"], record["min"],
                     record["max"]), file=out)
    if analysis.veneers:
        print("   linker veneers (zero frame): %s"
              % ", ".join(sorted(analysis.veneers)), file=out)
    for cycle in analysis.recursion:
        print("   recursion (cut; depth is a lower bound): %s"
              % " -> ".join(cycle), file=out)
    for note in analysis.notes:
        print("   note: %s" % note, file=out)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Worst-case static stack depth of the DenPod images.",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--toolchain", default=os.environ.get("DEN_TOOLCHAIN")
                        or DEFAULT_TOOLCHAIN,
                        help="the pinned arm-elf-eabi bin directory "
                             "(default: DEN_TOOLCHAIN or ~/.rockbox-toolchain/bin)")
    parser.add_argument("--repo", default=REPO, help="the DenPod checkout")
    parser.add_argument("--build-dir", default=None,
                        help="where objects and ELFs go "
                             "(default: <repo>/build/tools/stack)")
    parser.add_argument("--boot-budget", type=int, default=BOOT_BUDGET,
                        help="the bootloader stack budget (default: %d)"
                             % BOOT_BUDGET)
    parser.add_argument("--fw-budget", type=int, default=FW_BUDGET,
                        help="the firmware stack budget (default: %d)"
                             % FW_BUDGET)
    parser.add_argument("--json", default=None, help="write the report as JSON")
    parser.add_argument("--only", choices=("all", "bootloader", "firmware"),
                        default="all", help="which image to measure")
    parser.add_argument("--quiet", action="store_true",
                        help="the summary line only")
    parser.add_argument("--verbose", action="store_true",
                        help="every compile, link and indirect site")
    parser.add_argument("--allow-recursion", action="store_true",
                        help="cut recursion cycles, report them, and measure a "
                             "lower bound instead of refusing")
    args = parser.parse_args(argv)

    repo = os.path.abspath(args.repo)
    build_dir = (os.path.abspath(args.build_dir) if args.build_dir
                 else os.path.join(repo, "build", "tools", "stack"))
    toolchain = os.path.abspath(os.path.expanduser(args.toolchain))
    gcc = tool_paths(toolchain)[0]

    report = {"toolchain": toolchain, "pin": pinned_version(repo)}
    failures = []
    try:
        check_pin(gcc, report["pin"])
    except StackRefusal as refusal:
        print(str(refusal), file=sys.stderr)
        return 1

    if args.only in ("all", "bootloader"):
        try:
            analysis = build_bootloader(repo, toolchain, build_dir,
                                        args.boot_budget, args.verbose,
                                        args.allow_recursion)
            report["bootloader"] = analysis.as_dict()
            if not args.quiet:
                print_report("bootloader", analysis, verbose=args.verbose)
            analysis.require_budget()
        except StackRefusal as refusal:
            failures.append(("bootloader", refusal))
            report["bootloader"] = (refusal.analysis.as_dict()
                                    if refusal.analysis is not None
                                    else {"error": str(refusal)})
            if refusal.analysis is not None:
                report["bootloader"]["error"] = str(refusal)
            print(str(refusal), file=sys.stderr)

    if args.only in ("all", "firmware"):
        try:
            analysis = build_firmware(repo, toolchain, build_dir,
                                      args.fw_budget, args.verbose,
                                      args.allow_recursion)
            report["firmware"] = analysis.as_dict()
            if not args.quiet:
                print_report("firmware", analysis, verbose=args.verbose)
            analysis.require_budget()
        except StackRefusal as refusal:
            failures.append(("firmware", refusal))
            report["firmware"] = (refusal.analysis.as_dict()
                                  if refusal.analysis is not None
                                  else {"error": str(refusal)})
            if refusal.analysis is not None:
                report["firmware"]["error"] = str(refusal)
            print(str(refusal), file=sys.stderr)

    if args.json:
        directory = os.path.dirname(os.path.abspath(args.json))
        if directory:
            os.makedirs(directory, exist_ok=True)
        with open(args.json, "w") as handle:
            json.dump(report, handle, indent=2, sort_keys=True)
            handle.write("\n")

    summary = []
    unproven = False
    for name in ("bootloader", "firmware"):
        if name in report and "depth" in report[name]:
            unproven = unproven or not report[name]["proven"]
            summary.append("%s %d/%d (%.1f%%)"
                           % (name, report[name]["depth"], report[name]["budget"],
                              report[name]["percent"]))
    if summary:
        print("den_stack: " + ", ".join(summary)
              + ("" if failures else " - within budget")
              + (" (lower bound: recursion and/or unresolved indirect calls)"
                 if unproven and not failures else ""))
    if failures:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
