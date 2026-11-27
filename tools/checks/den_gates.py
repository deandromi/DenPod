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
  layers      §12.2's layer rule over the whole tree, reused from den_check.py
              rather than reimplemented (§3.1.2: one module, one implementation).
  duplicates  §3.1.2's refusal: two headers with one name under shared/ are one
              module with two bodies, and the layer check, which resolves an
              include by basename, cannot tell them apart.
  headers     §13.14's one-header rule.
  asm         §13.4's closed assembly list.

The second job is the one that makes §3.1.4 usable. Step 4 says `make checks` "is
expected red right now … if that count rises, you added one", which leaves a person
counting refusal lines from memory. Every finding is therefore compared against
`expected.txt`, which records each known one with the lane that owns it and the
reason it is standing. Three answers:

  known   every finding is recorded                        -> exit 0
  NEW     a finding is not recorded                        -> exit 1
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
DEFAULT_TOOLCHAIN = os.path.expanduser("~/.rockbox-toolchain/bin")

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
    "shared/services/audio",
    "shared/formats/hfsplus",
    "shared/formats/index",
    "bootloader",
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


def compile_pinned(repo, cc, outdir):
    """Compiles each device source for the device. Returns (findings, count)."""
    include = subprocess.run([cc, "-print-file-name=include"], check=True,
                             stdout=subprocess.PIPE).stdout.decode().strip()
    flags = ARCH + CODEGEN + WARNINGS + ["-isystem", include]
    flags += ["-I" + os.path.join(repo, root) for root in INCLUDE_ROOTS]

    findings = []
    sources = sorted(device_sources(repo))
    for source in sources:
        result = subprocess.run([cc] + flags + ["-c", source,
                                                "-o", os.path.join(outdir, "gate.o")],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if result.returncode == 0:
            continue
        message = "does not compile for the device"
        for line in result.stdout.decode("utf-8", "replace").splitlines():
            if ": error: " in line or ": fatal error: " in line:
                message = _diagnostic_message(line)
                break
        findings.append(Finding("pinned", _relative(source, repo), message))
    return findings, len(sources)


def static_gates(repo):
    """The four repo-wide invariants that need no build, from den_check.py."""
    findings = []
    for gate, offences in (("layers", den_check.check_layers(repo)),
                           ("duplicates", den_check.check_duplicates(repo)),
                           ("headers", den_check.check_headers(repo)),
                           ("asm", den_check.check_asm(repo))):
        for offence in offences:
            findings.append(Finding(gate, _relative(offence.where, repo),
                                    offence.message))
    return findings


# --- the expectation -------------------------------------------------------


def load_expected(path):
    """Reads expected.txt. Blank lines and # comments are ignored."""
    expected = {}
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
            expected[(parts[0], parts[1])] = {"message": parts[2],
                                              "owner": parts[3],
                                              "reason": parts[4]}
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
    parser.add_argument("--expected", default=os.path.join(HERE, "expected.txt"))
    parser.add_argument("--cc", default=os.path.join(DEFAULT_TOOLCHAIN,
                                                     "arm-elf-eabi-gcc"))
    parser.add_argument("--skip-compile", action="store_true",
                        help="the static gates only; no compiler needed")
    args = parser.parse_args()

    expected = load_expected(args.expected)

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
    if at.lower() != "none":
        try:
            temporary = export_ref(args.repo, at)
        except (OSError, subprocess.CalledProcessError) as error:
            print("gates: cannot export %s: %s" % (at, error))
            return 2
        judged = temporary

    try:
        findings = static_gates(judged)
        compiled = 0
        if not args.skip_compile:
            if not os.path.exists(args.cc):
                print("gates: no pinned compiler at %s" % args.cc)
                print("       pass --cc, or --skip-compile for the static gates")
                return 2
            version = subprocess.run([args.cc, "-dumpversion"], check=True,
                                     stdout=subprocess.PIPE).stdout.decode().strip()
            if version != PINNED_VERSION:
                print("gates: REFUSED the compiler is %s, the pin is %s (§13.11)"
                      % (version, PINNED_VERSION))
                return 2
            outdir = os.path.join(judged, "build-gates")
            os.makedirs(outdir, exist_ok=True)
            pinned, compiled = compile_pinned(judged, args.cc, outdir)
            findings.extend(pinned)
    finally:
        if temporary is not None:
            shutil.rmtree(temporary, ignore_errors=True)

    print("== gates, judged at %s"
          % (at if at.lower() == "none" else "%s (%s)" % (at, commit_of(args.repo, at))))
    if at.lower() == "none":
        print("  NOTE: the directory, not a commit — there is no git history here to "
              "judge, so anything uncommitted in it counts.")
    report("pinned", [f for f in findings if f.gate == "pinned"])
    for gate in ("layers", "duplicates", "headers", "asm"):
        report(gate, [f for f in findings if f.gate == gate])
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
