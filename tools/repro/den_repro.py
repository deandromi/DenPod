#!/usr/bin/env python3
"""DenPod — one image built twice, compared (§14.11).

§14.11 is a test rather than a habit: the pinned toolchain produces a
byte-identical image. This is the comparison half of that test. `tools-repro`
in mk/tools.mk builds the boot image twice, into two build directories that
share no object, and hands both files here.

Two things are printed on purpose:

  * the hash, because that is the number §14.6 records when an image is flashed,
    and §14.10 says a number carries its command — the command is this one;
  * the offset of the first difference on failure, because "the hashes differ"
    sends the reader looking at a whole build, while "byte 0x2c" says the two
    builds diverged there and the objects either side of it can be compared.

The comparison is the bytes and not the digest: a hash collision would pass the
digest check, and two files that differ only in length are compared by length
first. The digest is only what gets printed.

Standard library only (§13.13). Exit 0 identical, 1 different, 3 unreadable
input — a caller can tell a bad path from a real difference without parsing the
message. A missing file is a refusal rather than a traceback, because a caller
that pointed this at the wrong path should be told that and not shown a Python
stack.
"""

import argparse
import hashlib
import sys


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read(path, label):
    try:
        with open(path, "rb") as handle:
            return handle.read()
    except OSError as error:
        print("repro: cannot read %s image %s: %s"
              % (label, path, error), file=sys.stderr)
        raise SystemExit(3)


def first_difference(a, b):
    for offset in range(min(len(a), len(b))):
        if a[offset] != b[offset]:
            return offset
    return min(len(a), len(b))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--a", required=True, help="image from the first build")
    parser.add_argument("--b", required=True, help="image from the second build")
    args = parser.parse_args()

    a = read(args.a, "a")
    b = read(args.b, "b")

    if a == b:
        print("reproducible: sha256 %s (%d bytes, two builds, §14.11)"
              % (digest(a), len(a)))
        return 0

    offset = first_difference(a, b)
    print("NOT REPRODUCIBLE (§14.11): one source tree, two images.")
    print("  a  %s  %d bytes  %s" % (digest(a), len(a), args.a))
    print("  b  %s  %d bytes  %s" % (digest(b), len(b), args.b))
    print("  first difference at byte 0x%x" % offset)
    return 1


if __name__ == "__main__":
    sys.exit(main())
