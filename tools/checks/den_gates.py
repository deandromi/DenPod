#!/usr/bin/env python3
"""den_gates.py — the two gates no single lane can own, and a verdict.

AGENTS.md §5 draws the line this file lives on: "A check reads the paths its lane
owns. If an invariant really is repo-wide, it belongs in tools/checks/ and its
failure is the integrator's." Two invariants are repo-wide and neither had a target
that could answer them:

  pinned    Every source that can end up in an image compiles with the compiler
            §13.11 pins. Only the boot lane compiled its own sources that way, so a
            file that builds on clang and is refused by arm-elf-eabi-gcc 9.5.0
            survives until a merge — which is how den_wheel_bar.c cost two lanes a
            day (§5). On the first run this gate found seven sources that had never
            been compiled for the device at all.
  symbols   §11.4's two refused helpers, read with `nm -u` from the object the
            pinned gate just built: a soft-float helper anywhere, and a divide
            helper inside a decoder. The FLOAT_SYMBOLS and DIVIDE_SYMBOLS sets are
            den_check.py's, and the compile is the one pinned already did — the
            scan costs no second build. A failed nm is a finding, not a skip.
  layers      §12.2's layer rule over the whole tree, reused from den_check.py
              rather than reimplemented (§3.1.2: one module, one implementation).
  duplicates  §3.1.2's refusal: two headers with one name under shared/ are one
              module with two bodies, and the layer check, which resolves an
              include by path, still cannot make them one implementation.
  headers     §13.14's one-header rule.
  asm         §13.4's closed assembly list.

The static gates are not a second list: `STATIC_CHECKS` is den_check.py's registry
filtered to `needs == "none"`, so a check that reads only the tree joins
`make checks` by being registered there and nowhere else.

The second job is the one that makes §3.1.4 usable. Step 4 says `make checks` "is
expected red right now … if that count rises, you added one", which leaves a person
counting refusal lines from memory. Every finding is therefore compared against
`expected.txt`, which records each known one with the lane that owns it and the
reason it is standing. Four answers:

  known   every finding is recorded                        -> exit 0
  NEW     a finding is not recorded                        -> exit 1
  CHANGED a recorded path's message changed                -> exit 1
  FIXED   a recorded finding is gone                       -> exit 0, with a nag

FIXED is deliberately not red: a check that fails when somebody removes a fault
teaches the next agent to ignore the check, and the failure would belong to whoever
fixed it. The nag is the pressure — the line has to come out, and a list that only
grows is the scorecard §14.13 refuses.

**It judges a commit, not a directory.** `--at` exports a ref with `git archive` and
runs against that. The working tree of this repository is shared: on three separate
runs while this file was being written, another lane's uncommitted edits changed
which findings appeared. A gate that answers "is this commit what we agreed" is
reproducible; one that answers "what is in this folder right now" is a report about
whoever saved last. `--at none` judges the working tree, and says so.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import den_check  # noqa: E402

# §13.11's pin and §13.8's flags, in one place. A lane building for the device asks
# the same question these flags answer; it is not supposed to carry its own copy.
PINNED_VERSION = "9.5.0"
DEFAULT_TOOLCHAIN = den_check.DEFAULT_TOOLCHAIN

ARCH = ["-mcpu=arm926ej-s", "-marm", "-mno-thumb-interwork", "-mfloat-abi=soft"]

WARNINGS = ["-Wall", "-Wextra", "-Werror", "-Wconversion", "-Wshadow", "-Wundef",
            "-Wpointer-arith"]

CODEGEN = ["-std=c99", "-O2", "-ffreestanding", "-fno-builtin", "-nostdinc",
           "-ffunction-sections", "-fdata-sections", "-fno-common",
           "-fno-stack-protector", "-fno-unwind-tables",
           "-fno-asynchronous-unwind-tables", "-fwrapv", "-fno-strict-aliasing"]

# The include roots a device source may use. §12.2's rule is enforced by the layer
# check, not by withholding a path: a file that reaches above itself should be
# refused with a reason, not with "file not found".
INCLUDE_ROOTS = (
    "shared/core",
    "shared/hal",
    "shared/board/6g",
    "shared/services/state",
    "shared/services/storage",
    "shared/services/display",
    "shared/services/input",
    "shared/services/audio",
    "shared/formats/decoders",
    "shared/formats/hfsplus",
    "shared/formats/index",
    "shared/model",
    "shared/ui",
    "bootloader",
    "firmware",
)


class Finding(object):
    """One gate's answer about one path, in a form a text file can hold.

    The path is repo-relative and the message carries no line numbers, because an
    expectation that changes when somebody adds a blank line is an expectation
    nobody keeps up to date.
    """

    def __init__(self, gate, path, message):
        self.gate = gate
        self.path = path.replace(os.sep, "/")
        self.message = message.strip()

    def key(self):
        return (self.gate, self.path)

    def __str__(self):
        return "%s: %s" % (self.path, self.message)


# --- what to judge ---------------------------------------------------------


def export_ref(repo, ref):
    """A temporary copy of `ref`, so nothing uncommitted is judged."""
    directory = tempfile.mkdtemp(prefix="denpod-gates-")
    archive = subprocess.run(["git", "-C", repo, "archive", "--format=tar", ref],
                             check=True, stdout=subprocess.PIPE)
    subprocess.run(["tar", "-x", "-C", directory], check=True,
                   input=archive.stdout)
    return directory


def commit_of(repo, ref):
    try:
        return subprocess.run(["git", "-C", repo, "rev-parse", "--short", ref],
                              check=True, stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL).stdout.decode().strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def _relative(path, repo):
    path = path.replace(os.sep, "/")
    root = repo.replace(os.sep, "/").rstrip("/")
    if root and root != "." and path.startswith(root + "/"):
        path = path[len(root) + 1:]
    while path.startswith("./"):
        path = path[2:]
    return path


def _diagnostic_message(line):
    """The compiler's words, without the path and the line number."""
    text = line.strip()
    for marker in (": fatal error: ", ": error: ", ": warning: "):
        at = text.find(marker)
        if at >= 0:
            return text[at + len(marker):]
    return text


# --- the gates -------------------------------------------------------------


def device_sources(repo):
    """Every .c that can end up in an image. §13.9's checks read the same tree."""
    for path in den_check.walk_sources(repo):
        if path.endswith(".c"):
            yield path


def default_nm(cc):
    """The nm that belongs to the compiler beside it, or the one on PATH."""
    directory = os.path.dirname(cc)
    if directory:
        candidate = os.path.join(directory, "arm-elf-eabi-nm")
        if os.path.exists(candidate):
            return candidate
    return "arm-elf-eabi-nm"


def symbol_findings(relative, object_path, nm):
    """§11.4, read from the object the pinned compile just produced.

    A soft-float helper is refused everywhere: no image has floating point. A
    divide helper is refused in a decoder, which is §13.9's row; HFS+ and the
    index long-divide by design, and check_divide() reports those callers. The
    sets are den_check.py's curated ones, not a pattern repeated here.
    """
    names, error = den_check.symbols_of(object_path, nm, undefined=True)
    if error is not None:
        return [Finding("symbols", relative,
                        "could not be read by nm: %s" % error)]

    findings = []
    for name in sorted(set(names) & den_check.FLOAT_SYMBOLS):
        findings.append(
            Finding("symbols", relative,
                    "references the soft-float helper %s: no image has floating "
                    "point (§11.4)" % name))
    if "formats/decoders" in relative.replace(os.sep, "/"):
        for name in sorted(set(names) & den_check.DIVIDE_SYMBOLS):
            findings.append(
                Finding("symbols", relative,
                        "a decoder references the divide helper %s (§11.4)"
                        % name))
    return findings


def compile_pinned(repo, cc, outdir, nm=None):
    """Compiles each device source for the device. Returns (findings, count)."""
    if nm is None:
        nm = default_nm(cc)
    include = subprocess.run([cc, "-print-file-name=include"], check=True,
                             stdout=subprocess.PIPE).stdout.decode().strip()
    flags = ARCH + CODEGEN + WARNINGS + ["-isystem", include]
    flags += ["-I" + os.path.join(repo, root) for root in INCLUDE_ROOTS]

    findings = []
    sources = sorted(device_sources(repo))
    object_path = os.path.join(outdir, "gate.o")
    for source in sources:
        relative = _relative(source, repo)
        result = subprocess.run([cc] + flags + ["-c", source, "-o", object_path],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if result.returncode == 0:
            findings.extend(symbol_findings(relative, object_path, nm))
            continue
        message = "does not compile for the device"
        for line in result.stdout.decode("utf-8", "replace").splitlines():
            if ": error: " in line or ": fatal error: " in line:
                message = _diagnostic_message(line)
                break
        findings.append(Finding("pinned", relative, message))
    return findings, len(sources)


STATIC_CHECKS = tuple(check for check in den_check.CHECKS
                      if check.needs == "none")


def static_gates(repo):
    """Every registered check that needs only the tree, called by its registry name.

    `needs == "none"` is the whole filter: den_check.py's tuple is the list, so
    there is no second place to name a gate.
    """
    context = den_check.Context(repo=repo)
    findings = []
    for check in STATIC_CHECKS:
        for offence in check.run(context):
            findings.append(Finding(check.name, _relative(offence.where, repo),
                                    offence.message))
    return findings


# --- the expectation -------------------------------------------------------


def load_expected(path):
    """Reads expected.txt. Blank lines and # comments are ignored.

    A `gate|path` may appear once. A second line would silently replace the
    first, so the message a person read could stop being the message the verdict
    matched — refused like a short line.
    """
    expected = {}
    lines = {}
    if not os.path.exists(path):
        return expected
    with open(path, "r", errors="replace") as handle:
        for number, line in enumerate(handle, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = [part.strip() for part in line.split("|")]
            if len(parts) < 5:
                raise SystemExit("%s:%d: expected "
                                 "`gate|path|message|owner|reason`" % (path, number))
            key = (parts[0], parts[1])
            if key in expected:
                raise SystemExit("%s:%d: %s|%s is already recorded at line %d"
                                 % (path, number, parts[0], parts[1],
                                    lines[key]))
            expected[key] = {"message": parts[2],
                             "owner": parts[3],
                             "reason": parts[4]}
            lines[key] = number
    return expected


def merge(findings):
    """One entry per (gate, path), with every message kept.

    A file can break one invariant twice — two includes, one of them above the
    layer — and collapsing that to the first message would hide the second behind
    an entry somebody already recorded.
    """
    merged = {}
    for item in findings:
        key = item.key()
        if key in merged:
            if item.message not in merged[key].message:
                merged[key] = Finding(item.gate, item.path,
                                      merged[key].message + " / " + item.message)
        else:
            merged[key] = item
    return merged


def verdict(found, expected):
    """(new, changed, fixed). A recorded path whose message changed is new: the tree
    moved in a way the expectation does not describe, and a check that shrugs at
    that will shrug at the next change too."""
    new = []
    changed = []
    for key in sorted(found):
        if key not in expected:
            new.append(found[key])
        elif found[key].message != expected[key]["message"]:
            changed.append((found[key], expected[key]["message"]))
    fixed = [key for key in sorted(expected) if key not in found]
    return new, changed, fixed


# --- the front end ---------------------------------------------------------


def report(label, findings):
    if not findings:
        print("  %s: ok" % label)
        return
    for finding in findings:
        print("  %s: %s" % (label, finding))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=".",
                        help="the git repository to export the ref from")
    parser.add_argument("--at", default="auto",
                        help="the commit to judge, `none` for the working tree, or "
                             "`auto` (the default): HEAD when the directory is a "
                             "git repository, the directory itself when it is not — "
                             "a release tarball has no history to judge")
    parser.add_argument("--expected", default=None,
                        help="the expectation file (default: the judged "
                             "tree's own tools/checks/expected.txt when a "
                             "ref is exported, this script's beside it when "
                             "the working tree is judged)")
    parser.add_argument("--cc", default=os.path.join(DEFAULT_TOOLCHAIN,
                                                     "arm-elf-eabi-gcc"))
    parser.add_argument("--nm", default=os.path.join(DEFAULT_TOOLCHAIN,
                                                     "arm-elf-eabi-nm"))
    parser.add_argument("--skip-compile", action="store_true",
                        help="the static gates only; no compiler needed")
    args = parser.parse_args()

    at = args.at
    if at.lower() == "auto":
        try:
            subprocess.run(["git", "-C", args.repo, "rev-parse", "--git-dir"],
                           check=True, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            at = "HEAD"
        except (OSError, subprocess.CalledProcessError):
            at = "none"

    judged = args.repo
    temporary = None
    outdir = None
    if at.lower() != "none":
        try:
            temporary = export_ref(args.repo, at)
        except (OSError, subprocess.CalledProcessError) as error:
            print("gates: cannot export %s: %s" % (at, error))
            return 2
        judged = temporary

    # The expectation belongs to what is judged. When a ref is exported, the
    # working tree's expected.txt is that tree's draft, not the commit's: an
    # uncommitted edit there would change the verdict on a ref that never
    # contained it, which is the same shared-checkout fault the export exists
    # to prevent. `--at none` keeps the script's own file, as before.
    if args.expected is not None:
        expected_path = args.expected
    elif at.lower() != "none":
        expected_path = os.path.join(judged, "tools", "checks", "expected.txt")
    else:
        expected_path = os.path.join(HERE, "expected.txt")
    expected = load_expected(expected_path)

    try:
        findings = static_gates(judged)
        compiled = 0
        if not args.skip_compile:
            if not os.path.exists(args.cc):
                print("gates: no pinned compiler at %s" % args.cc)
                print("       pass --cc, or --skip-compile for the static gates")
                return 2
            if not os.path.exists(args.nm):
                print("gates: no pinned nm at %s" % args.nm)
                print("       the symbols gate reads the object it compiles; pass "
                      "--nm, or --skip-compile")
                return 2
            version = subprocess.run([args.cc, "-dumpversion"], check=True,
                                     stdout=subprocess.PIPE).stdout.decode().strip()
            if version != PINNED_VERSION:
                print("gates: REFUSED the compiler is %s, the pin is %s (§13.11)"
                      % (version, PINNED_VERSION))
                return 2
            # §13.11's compile writes one object per source. In `--at none` it
            # used to land in <tree>/build-gates, which made a gate that judges a
            # folder an author of it; a temporary directory has no such answer.
            outdir = tempfile.mkdtemp(prefix="denpod-gates-")
            pinned, compiled = compile_pinned(judged, args.cc, outdir, args.nm)
            findings.extend(pinned)
    finally:
        if outdir is not None:
            shutil.rmtree(outdir, ignore_errors=True)
        if temporary is not None:
            shutil.rmtree(temporary, ignore_errors=True)

    print("== gates, judged at %s"
          % (at if at.lower() == "none" else "%s (%s)" % (at, commit_of(args.repo, at))))
    print("  expectation: %s" % expected_path)
    if at.lower() == "none":
        print("  NOTE: the directory, not a commit — there is no git history here to "
              "judge, so anything uncommitted in it counts.")
    report("pinned", [f for f in findings if f.gate == "pinned"])
    report("symbols", [f for f in findings if f.gate == "symbols"])
    for check in STATIC_CHECKS:
        report(check.name, [f for f in findings if f.gate == check.name])
    if compiled:
        print("  pinned: %d device sources compiled with arm-elf-eabi-gcc %s"
              % (compiled, PINNED_VERSION))

    found = merge(findings)
    new, changed, fixed = verdict(found, expected)

    for item in new:
        print("  NEW      %-8s %-52s %s" % (item.gate, item.path, item.message))
    for item, was in changed:
        print("  CHANGED  %-8s %-52s" % (item.gate, item.path))
        print("             was: %s" % was)
        print("             now: %s" % item.message)
    for gate, where in fixed:
        print("  FIXED    %-8s %-52s was %s's — delete this line from expected.txt"
              % (gate, where, expected[(gate, where)]["owner"]))

    if new or changed:
        print("\ngates: RED — %d new, %d changed, %d fixed. Add what you meant to "
              "add; fix what you did not." % (len(new), len(changed), len(fixed)))
        return 1

    owners = {}
    for entry in expected.values():
        owners[entry["owner"]] = owners.get(entry["owner"], 0) + 1
    print("\ngates: %d known finding(s), 0 new, %d fixed"
          % (len(expected), len(fixed)))
    for owner in sorted(owners):
        print("  %-9s %d — tools/checks/expected.txt" % (owner, owners[owner]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
