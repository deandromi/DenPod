#!/usr/bin/env python3
"""The §10.4 release gate: the key bytes, not the key's label.

`den_boot_key.h` carries `DEN_BOOT_KEY_ID`, and the manifest carries the same number
so "signed by another key" can be a distinct refusal from "signed wrongly". That
number is a label, not a selector (§10.4 has exactly one key), and it is therefore
useless as a release gate: changing it would still leave the development public key
compiled in. This script compares the 32 public key bytes with the development key's
recorded SHA-256, which is the property that actually matters.

Run with `--release` for a release build. `--selftest` proves the decision refuses
the development key even when its id has been changed, and accepts a different key;
it is run on every boot-modules check so the gate is never in an unknown state
(§13.15).

Standard library only, per §13.13.
"""

import argparse
import hashlib
import os
import re
import sys
import tempfile

# SHA-256 of the 32 public key bytes that den_boot_key.c carries as the development
# key. The bytes themselves stay in that one file; this is a digest, so this script
# cannot drift into being a second copy of the key.
DEV_KEY_SHA256 = "b164ccfd7085b56c4a79734dd46249774c6b425e05b9f83e6680db7a25f243da"

KEY_BYTES = 32
KEY_ARRAY = re.compile(
    r"den_boot_key_public\s*\[[^\]]*\]\s*=\s*\{(?P<body>.*?)\};", re.S)
KEY_BYTE = re.compile(r"0x([0-9A-Fa-f]{2})[uU]?")
KEY_ID = re.compile(r"^\s*#\s*define\s+DEN_BOOT_KEY_ID\s+\(?\s*0[xX]([0-9A-Fa-f]+)[uU]?",
                    re.M)


class GateError(Exception):
    pass


def read_text(path):
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def public_key(source):
    """The 32 bytes of the array in den_boot_key.c, in order."""
    match = KEY_ARRAY.search(source)
    if match is None:
        raise GateError("no den_boot_key_public array")
    key = bytes(int(token, 16) for token in KEY_BYTE.findall(match.group("body")))
    if len(key) != KEY_BYTES:
        raise GateError("the public key is %d bytes, not %d" % (len(key), KEY_BYTES))
    return key


def key_id(header):
    match = KEY_ID.search(header)
    if match is None:
        raise GateError("no DEN_BOOT_KEY_ID in den_boot_key.h")
    return int(match.group(1), 16)


def is_development_key(key):
    return hashlib.sha256(key).hexdigest() == DEV_KEY_SHA256


def gate(root, release):
    """Returns (allowed, message). The id is read for the message, never decided on."""
    key = public_key(read_text(os.path.join(root, "den_boot_key.c")))
    identifier = key_id(read_text(os.path.join(root, "den_boot_key.h")))

    if not release:
        return True, "check-key: development key, not a release build"
    if is_development_key(key):
        return False, ("check-key: refusing a release build with the development key "
                       "(§10.4), key id 0x%04x" % identifier)
    return True, "check-key: release key present, key id 0x%04x" % identifier


# ---------------------------------------------------------------------------
# Selftest: the same decision, on fixtures whose only difference is the key or id
# ---------------------------------------------------------------------------

DEV_KEY = bytes.fromhex(
    "30a7ff998f82a193901b5e48bf216a91"
    "a3f834106db703f6ffe1439edf902a6b")
NEW_KEY = bytes.fromhex(
    "00112233445566778899aabbccddeeff"
    "102132435465768798a9bacbdcedfe0f")


def key_source(key):
    lines = []
    for start in range(0, len(key), 8):
        chunk = key[start:start + 8]
        lines.append("    " + " ".join("0x%02xu," % byte for byte in chunk))
    return ("/* fixture */\n"
            "const unsigned char den_boot_key_public[32] = {\n"
            + "\n".join(lines) + "\n};\n")


def header_source(identifier):
    return ("/* fixture */\n#define DEN_BOOT_KEY_ID 0x%04xu\n" % identifier)


def run_selftest():
    cases = [
        # (key, id, release, must_be_allowed, label)
        (DEV_KEY, 0x64B1, True, False, "development key refused"),
        (DEV_KEY, 0x1234, True, False,
         "development key refused with a changed id"),
        (NEW_KEY, 0x1234, True, True, "a different key accepted"),
        (DEV_KEY, 0x64B1, False, True,
         "development key allowed in a development build"),
    ]

    for key, identifier, release, want, label in cases:
        with tempfile.TemporaryDirectory() as root:
            with open(os.path.join(root, "den_boot_key.c"), "w",
                      encoding="utf-8") as handle:
                handle.write(key_source(key))
            with open(os.path.join(root, "den_boot_key.h"), "w",
                      encoding="utf-8") as handle:
                handle.write(header_source(identifier))
            allowed, _ = gate(root, release)
        if allowed != want:
            print("check-key: selftest FAILED: %s (allowed=%s, wanted=%s)"
                  % (label, allowed, want))
            return 1
        print("check-key: selftest %s" % label)
    print("check-key: selftest ok")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release", action="store_true",
                        help="this is a release build (DEN_RELEASE=1)")
    parser.add_argument("--root", default=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "shared", "services", "state")),
                        help="the directory holding den_boot_key.c and .h")
    parser.add_argument("--selftest", action="store_true",
                        help="prove the gate refuses the development key by bytes")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()

    try:
        allowed, message = gate(args.root, args.release)
    except (GateError, OSError) as error:
        print("check-key: cannot judge the key: %s" % error)
        return 1
    print(message)
    return 0 if allowed else 1


if __name__ == "__main__":
    sys.exit(main())
