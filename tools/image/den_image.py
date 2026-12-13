#!/usr/bin/env python3
"""DenPod — the linked ELF, made into the file the DFU installer accepts.

Nothing here is invented: the container is the one `utils/mks5lboot` reads, and
its loader (`mkdfu.c: load_file`) is the specification. It opens the file,
checks four bytes at offset 4 against a model name, then sums every byte after
the eight-byte header and compares the result with a big-endian word at offset
0. The sum starts at the model's Rockbox number. For the 6G that name is
`ip6g` and that number is 71.

That is §10.2's "Apple's checksum" as far as it is knowable today: the first
stage's own requirements are §1.5's unknown, but the installer's are not, and
an image the installer refuses never reaches the device at all.

Two rules this tool enforces rather than reports:

  * the payload may not exceed 96,256 bytes, the MOVE window the linker script
    places the loaded sections in (§1.4). .bss lives in MOVE too but is not in
    the image; the rest of the first stage's 129,024-byte window is the 16 KiB
    section table and the 16 KiB stack, and neither is part of the image. The
    linker already asserts the same boundary; this is the second refusal, and
    it is the one that catches an ELF handed to the tool without the script.
  * the image must start with an ARM branch, because the first stage jumps to
    the first byte of the payload and not to an entry field.

A third is a precondition of reading at all: a file shorter than its 52-byte
ELF header is refused with a message, not read past its end for an entry.

Standard library only, per §13.13.
"""

import argparse
import hashlib
import os
import struct
import subprocess
import sys
import tempfile

IMAGE_BASE = 0x22020800
MOVE_BYTES = 96256       # code, constants and .data; the linker's MOVE region
SRAM_BYTES = 129024      # §1.4's whole window: MOVE + TTB + stack
MODEL_NAME = b"ip6g"
MODEL_NUMBER = 71
HEADER_BYTES = 8

ELF_HEADER_BYTES = 52
ELF_ENTRY_OFFSET = 24
ELF32 = 1
ELFDATA2LSB = 1
EM_ARM = 40


def read_elf_entry(elf_path):
    try:
        with open(elf_path, "rb") as handle:
            data = handle.read()
    except OSError as error:
        raise SystemExit("REFUSED: %s: %s" % (elf_path, error))
    if len(data) < ELF_HEADER_BYTES:
        raise SystemExit("%s: is %d bytes, shorter than the %d-byte ELF header"
                         % (elf_path, len(data), ELF_HEADER_BYTES))
    if data[:4] != b"\x7fELF":
        raise SystemExit("%s: not an ELF file" % elf_path)
    if data[4] != ELF32 or data[5] != ELFDATA2LSB:
        raise SystemExit("%s: not a 32-bit little-endian ELF" % elf_path)
    if struct.unpack("<H", data[18:20])[0] != EM_ARM:
        raise SystemExit("%s: not an ARM ELF" % elf_path)
    return struct.unpack("<I", data[ELF_ENTRY_OFFSET:ELF_ENTRY_OFFSET + 4])[0]


def payload_from(elf_path, objcopy):
    handle, raw_path = tempfile.mkstemp(suffix=".bin")
    os.close(handle)
    try:
        subprocess.run([objcopy, "-O", "binary", elf_path, raw_path],
                       check=True)
        with open(raw_path, "rb") as raw:
            return raw.read()
    except (OSError, subprocess.CalledProcessError) as error:
        raise SystemExit("objcopy failed: %s" % error)
    finally:
        os.unlink(raw_path)


def checksum(payload):
    return (MODEL_NUMBER + sum(payload)) & 0xFFFFFFFF


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--objcopy", default="arm-elf-eabi-objcopy")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    entry = read_elf_entry(args.elf)
    if entry != IMAGE_BASE:
        raise SystemExit(
            "REFUSED: entry is 0x%08x, the first stage jumps to 0x%08x"
            % (entry, IMAGE_BASE))

    payload = payload_from(args.elf, args.objcopy)
    if len(payload) > MOVE_BYTES:
        raise SystemExit(
            "REFUSED: payload is %d bytes, the MOVE window is %d; the other "
            "%d bytes of §1.4's window are the section table and stack"
            % (len(payload), MOVE_BYTES, SRAM_BYTES - MOVE_BYTES))
    if len(payload) < 4:
        raise SystemExit("REFUSED: payload is %d bytes" % len(payload))

    first_word = struct.unpack("<I", payload[:4])[0]
    if ((first_word >> 25) & 0x7) != 0x5:
        raise SystemExit(
            "REFUSED: 0x%08x at the entry is not an ARM branch; the first "
            "stage jumps to the first byte of the payload" % first_word)

    header = struct.pack(">I", checksum(payload)) + MODEL_NAME
    image = header + payload
    try:
        with open(args.out, "wb") as handle:
            handle.write(image)
    except OSError as error:
        raise SystemExit("REFUSED: %s: %s" % (args.out, error))

    if not args.quiet:
        digest = hashlib.sha256(image).hexdigest()
        payload_digest = hashlib.sha256(payload).hexdigest()
        print("%-40s %d bytes" % ("image", len(image)))
        print("%-40s %d bytes" % ("payload", len(payload)))
        print("%-40s %d bytes" % ("spare against MOVE", MOVE_BYTES - len(payload)))
        print("%-40s 0x%08x (%s + %d)"
              % ("header checksum", checksum(payload), MODEL_NAME.decode(),
                 MODEL_NUMBER))
        print("%-40s %s" % ("payload sha256", payload_digest))
        print("%-40s %s" % ("image sha256", digest))
    return 0


if __name__ == "__main__":
    sys.exit(main())
