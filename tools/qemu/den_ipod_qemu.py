#!/usr/bin/env python3
"""den_ipod_qemu.py -- boot the DenPod chain on QEMU's iPod-Classic machine.

What this proves, and what it does not (§14.5):

  tested   the bootloader runs on the emulated S5L8702 iPod-Classic machine,
           reads its boot records from an ATA disk image, verifies the
           development-signed firmware slot, jumps to 0x08000000, and the
           firmware draws its Root screen; the monitor's screendump is the
           evidence and the wheel keys drive the UI.
  run      nothing. QEMU is a model of the S5L8702, not the device: the
           panel, the PMU and the ATA path are modelled, and no device has
           run this image. The word for that is `run`, and it needs a device
           with a recorded image hash (§14.6).

The emulator is the `iPod-Classic` machine of the qemu-ipod-classic fork
(ARM926EJ-S, SDRAM, IRAM, ATA, LCD, clickwheel, PMU, timers), not the
`versatilepb` core the lane's den_qemu_run.py uses. It has no boot ROM, so the
chain starts the way the fork's `-kernel` hand-off intends: the bootloader ELF
is loaded at its own addresses (MOVE, 0x22020800) and entered, exactly as a
Rockbox/emCORE bootloader would be. Everything after that -- the ATA disk, the
boot records, the jump, the firmware -- is DenPod's own.

The disk image is §9's layout, built here rather than by a device:

    MBR  entry 0  DENBOOT   128 MiB   the boot records and both image slots
         entry 1  DENSTATE   64 MiB   the append-only state log, bank 0 only
         entry 2  music      HFS+     a volume holding an empty /denpod-index

Every MBR start and length is written in one unit, chosen by --mbr-units:
4 KiB blocks (the unit Apple's own tables use, and this runner's original
fixture) or 512-byte sectors (the unit diskutil writes, README Step 2). The
firmware's MBR parser accepts both and chooses by validation
(firmware/den_storage.c: den_storage_probe_mbr — the state log must open, or
an HFS+ header must answer, under exactly one reading), and the bootloader
accepts either unit the same way, by trying each candidate base. The boot
records come from tools/image/den_fw_pack.py
(--dev: the development key, public on purpose), the state bank header is
den_state_log.h's 20-byte DNB1 header, and the index is den_index.h's header
with zero records -- the empty library, so the Root screen draws and every
library screen is empty instead of the E-09 error room.

Standard library only, per §13.13.

    python3 tools/qemu/den_ipod_qemu.py
    python3 tools/qemu/den_ipod_qemu.py --qemu /path/to/qemu-system-arm
    python3 tools/qemu/den_ipod_qemu.py --script "wait 8; dump a.ppm; key e; key ret 800; wait 2; dump b.ppm; quit"
    python3 tools/qemu/den_ipod_qemu.py --selftest

The script commands are:

    wait <seconds>          let the guest run
    dump <path>             monitor `screendump` (P6 PPM, 320x240)
    key <name> [hold-ms]    monitor `sendkey`; q/e turn the wheel, ret is
                           SELECT, w is MENU, a/d previous/next, s play
    monitor <command...>    any other monitor command, passed through
    quit                    monitor `quit` (the default script ends with it)
"""

import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

QEMU_NAME = "qemu-system-arm"
MACHINE = "iPod-Classic"
DEFAULT_BUILD = Path("build") / "tools" / "qemu-ipod"
DEFAULT_WAIT = 8.0
DEFAULT_TIMEOUT = 120.0

# The pinned toolchain's bin directory, for the recursive makes that build a
# missing image: the same default den_qemu_run.py and den_stack.py carry.
DEFAULT_TOOLCHAIN = os.path.join(os.path.expanduser("~"),
                                 ".rockbox-toolchain", "bin")

# --- the disk, from the C headers -----------------------------------------
SECTOR = 512

# MBR, from firmware/den_storage.h (DEN_STORAGE_MBR_*).
MBR_PART_OFF = 446
MBR_PART_BYTES = 16
MBR_ENTRIES = 4
MBR_SIG_OFF = 510
MBR_SIGNATURE = b"\x55\xaa"
MBR_TYPE_BOOT = 0x0B          # a plausible FAT32 boot-partition type
MBR_TYPE_STATE = 0xDF         # DEN_STORAGE_TYPE_STATE
MBR_TYPE_HFS = 0xAF           # DEN_STORAGE_TYPE_HFS

# §9.2's layout. The README's diskutil recipe names 128M DENBOOT, 64M DENSTATE
# and the rest HFS+; the offsets are ours (1 MiB aligned) because the real
# device's are a partition-table fact this runner does not need to reproduce.
BOOT_START_SECTOR = 2048
BOOT_SECTORS = 128 * 1024 * 1024 // SECTOR
STATE_SECTORS = 64 * 1024 * 1024 // SECTOR

# den_state_log.h: 64 MB, two 32 MB banks, a 20-byte header at each bank + 0.
STATE_PARTITION_BYTES = 64 * 1024 * 1024
STATE_BANK_MAGIC = b"DNB1"
STATE_BANK_VERSION = 1
STATE_HEADER_BYTES = 512

# den_index.h: the header every reader starts from.
INDEX_MAGIC = 0x58494E44      # "DNIX" read as little-endian bytes
INDEX_VERSION = 1
INDEX_HEADER_BYTES = 512
INDEX_PAGE_BYTES = 4096
INDEX_PAGE_SHIFT = 12
INDEX_RECORD_BYTES = 64
INDEX_ANCHOR_COUNT = 27
INDEX_ORDER_COUNT = 4

# The boot records live at sector 0x4000 of the boot partition
# (den_records.h DEN_RECORDS_SECTOR; den_fw_pack.py mirrors it).
RECORDS_SECTOR = 0x4000


class IpodQemuError(Exception):
    """A run that cannot continue: the message is the whole report."""


# --- small helpers --------------------------------------------------------


def crc32c(data):
    """CRC-32C (Castagnoli), the polynomial den_crc32c.c uses."""
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def put_le(value, width):
    return int(value).to_bytes(width, "little")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


# --- the three structures the disk is made of -----------------------------


def state_bank_header(sequence=1):
    """Bank 0's header for an empty log: DNB1, version 1, used = 512.

    den_state_log.h's layout: magic at 0, version u16 at 4, reserved at 6,
    sequence u32 at 8, used u32 at 12, crc32c over 0..15 at 16. `used` is the
    end of the valid prefix and the header itself occupies the first 512
    bytes; the rest of the bank is already zero, which is the clean end.
    """
    header = bytearray(20)
    header[0:4] = STATE_BANK_MAGIC
    header[4:6] = put_le(STATE_BANK_VERSION, 2)
    header[8:12] = put_le(sequence, 4)
    header[12:16] = put_le(STATE_HEADER_BYTES, 4)
    header[16:20] = put_le(crc32c(bytes(header[:16])), 4)
    return bytes(header)


def index_bytes():
    """An empty index: den_index.h's header and 27 zero anchors, 728 bytes.

    The field order is den_index.c's parse_header, not the header's struct:
    magic u32, version u16, header bytes u16, page u32, page shift u32, record
    u32, records u32, then six u64 region offsets, seek entries u32, flags
    u32, and six u64 region lengths. Every empty region points at the end of
    the anchor table, so each offset+length stays inside the file.
    """
    anchors_offset = INDEX_HEADER_BYTES
    anchors_bytes = INDEX_ANCHOR_COUNT * 8
    end = anchors_offset + anchors_bytes
    header = bytearray(INDEX_HEADER_BYTES)
    struct.pack_into("<I", header, 0, INDEX_MAGIC)
    struct.pack_into("<H", header, 4, INDEX_VERSION)
    struct.pack_into("<H", header, 6, INDEX_HEADER_BYTES)
    struct.pack_into("<I", header, 8, INDEX_PAGE_BYTES)
    struct.pack_into("<I", header, 12, INDEX_PAGE_SHIFT)
    struct.pack_into("<I", header, 16, INDEX_RECORD_BYTES)
    struct.pack_into("<I", header, 20, 0)   # records
    struct.pack_into("<Q", header, 24, end)  # records offset
    struct.pack_into("<Q", header, 32, end)  # text offset
    struct.pack_into("<Q", header, 40, end)  # orders offset
    struct.pack_into("<Q", header, 48, anchors_offset)
    struct.pack_into("<Q", header, 56, end)  # seek index offset
    struct.pack_into("<Q", header, 64, end)  # seek data offset
    struct.pack_into("<I", header, 72, 0)    # seek entries
    struct.pack_into("<I", header, 76, 0)    # flags
    struct.pack_into("<Q", header, 80, 0)    # records bytes
    struct.pack_into("<Q", header, 88, 0)    # text bytes
    struct.pack_into("<Q", header, 96, 0)    # orders bytes
    struct.pack_into("<Q", header, 104, anchors_bytes)
    struct.pack_into("<Q", header, 112, 0)   # seek index bytes
    struct.pack_into("<Q", header, 120, 0)   # seek data bytes
    return bytes(header) + bytes(anchors_bytes)


def mbr_bytes(entries, units="block"):
    """A 512-byte MBR from (type, start sector, count sector) triples.

    Start and count are written in `units`: "block" is 4 KiB blocks (>> 3,
    Apple's convention, and the alignment the block unit requires);
    "sector" is 512-byte sectors verbatim (diskutil's convention). The disk
    layout underneath is the same either way — only the encoding changes —
    which is what makes the two fixtures comparable. The CHS fields are the
    conventional maximum: nothing in DenPod reads them.
    """
    if units not in ("block", "sector"):
        raise IpodQemuError("unknown MBR units %r" % units)
    divisor = 8 if units == "block" else 1
    mbr = bytearray(SECTOR)
    for index, (kind, start, count) in enumerate(entries):
        if index >= MBR_ENTRIES:
            raise IpodQemuError("an MBR has %d entries" % MBR_ENTRIES)
        if start % divisor or count % divisor:
            raise IpodQemuError(
                "partition %d is not %s aligned (%d, %d)"
                % (index, units, start, count))
        entry = bytearray(MBR_PART_BYTES)
        entry[1:4] = b"\xfe\xff\xff"
        entry[4] = kind
        entry[5:8] = b"\xfe\xff\xff"
        struct.pack_into("<I", entry, 8, start // divisor)
        struct.pack_into("<I", entry, 12, count // divisor)
        offset = MBR_PART_OFF + index * MBR_PART_BYTES
        mbr[offset:offset + MBR_PART_BYTES] = entry
    mbr[MBR_SIG_OFF:MBR_SIG_OFF + 2] = MBR_SIGNATURE
    return bytes(mbr)


def disk_layout(music_sectors):
    """Where §9's three partitions sit, in 512-byte sectors."""
    boot_start = BOOT_START_SECTOR
    state_start = boot_start + BOOT_SECTORS
    music_start = state_start + STATE_SECTORS
    total = music_start + music_sectors
    return {
        "boot_start": boot_start,
        "boot_count": BOOT_SECTORS,
        "state_start": state_start,
        "state_count": STATE_SECTORS,
        "music_start": music_start,
        "music_count": music_sectors,
        "total": total,
    }


def build_disk(path, boot_part, music, with_state=True, mbr_units="block"):
    """Write the sparse disk image: MBR, boot records, state bank, music.

    `mbr_units` is the encoding of the MBR's words only ("block" or
    "sector"); where everything sits on the disk does not change.
    """
    music_sectors = 0
    if music:
        music_sectors = (len(music) + SECTOR - 1) // SECTOR
        music_sectors = (music_sectors + 7) // 8 * 8  # 4 KiB block units
    layout = disk_layout(music_sectors)
    entries = [(MBR_TYPE_BOOT, layout["boot_start"], layout["boot_count"])]
    if with_state:
        entries.append((MBR_TYPE_STATE, layout["state_start"],
                        layout["state_count"]))
    if music:
        entries.append((MBR_TYPE_HFS, layout["music_start"],
                        layout["music_count"]))
    with open(path, "wb") as disk:
        disk.truncate(layout["total"] * SECTOR)
        disk.seek(0)
        disk.write(mbr_bytes(entries, units=mbr_units))
        disk.seek(layout["boot_start"] * SECTOR)
        disk.write(boot_part)
        if with_state:
            disk.seek(layout["state_start"] * SECTOR)
            disk.write(state_bank_header())
        if music:
            disk.seek(layout["music_start"] * SECTOR)
            disk.write(music)
    return layout


# --- the pieces the disk is fed with --------------------------------------


def tool_path(root, relative):
    path = Path(root) / relative
    if not path.is_file():
        boot = "bootloader" in relative
        raise IpodQemuError(
            "%s is missing; build it with `make -f mk/%s.mk %s`"
            % (path, "boot.mk" if boot else "firmware.mk",
               "boot-image" if boot else "firmware-image"))
    return path


def pack_boot_partition(root, build_dir, firmware_bin, key_id):
    """Run the repository's own packer: one format, one implementation."""
    out = Path(build_dir) / "denboot.part"
    command = [
        sys.executable, str(Path(root) / "tools" / "image" / "den_fw_pack.py"),
        "--bin", str(firmware_bin),
        "--out-part", str(out),
        "--key-id", key_id,
        "--dev",  # the development seed; public on purpose, never ships
        "--quiet",
    ]
    result = subprocess.run(command, cwd=str(root), stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True)
    if result.returncode != 0:
        raise IpodQemuError("den_fw_pack.py failed:\n%s%s"
                            % (result.stdout, result.stderr))
    return out


def boot_key_id(root):
    """DEN_BOOT_KEY_ID from its one definition, den_boot_key.h (§3.1.2)."""
    header = Path(root) / "shared" / "services" / "state" / "den_boot_key.h"
    try:
        text = header.read_text()
    except OSError as error:
        raise IpodQemuError("cannot read %s: %s" % (header, error))
    for line in text.splitlines():
        if "DEN_BOOT_KEY_ID" in line and "0x" in line:
            literal = line.split("0x", 1)[1].split("u")[0].split()[0].strip("() ")
            return "0x" + literal
    raise IpodQemuError("%s defines no DEN_BOOT_KEY_ID" % header)


def create_music_image(path, hdiutil="hdiutil"):
    """A small flat HFS+ volume holding one empty /denpod-index.

    hdiutil is macOS's; -layout NONE gives the filesystem itself with no
    partition table, which is what the MBR entry needs to point at. The
    volume is cached beside the disk image because it costs a mount to make.
    """
    if shutil.which(hdiutil) is None:
        raise IpodQemuError(
            "hdiutil not found; pass --music-hfs with a prepared HFS+ image "
            "or --no-music")
    with tempfile.TemporaryDirectory() as stage:
        (Path(stage) / "denpod-index").write_bytes(index_bytes())
        # hdiutil appends .dmg when the name does not already end in it.
        temporary = Path(str(path) + ".dmg")
        temporary.unlink(missing_ok=True)
        result = subprocess.run(
            [hdiutil, "create", "-srcfolder", stage, "-fs", "HFS+",
             "-volname", "iPod", "-layout", "NONE", "-format", "UDRW",
             str(temporary)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if result.returncode == 0 and temporary.is_file():
            os.replace(temporary, path)
    if result.returncode != 0 or not Path(path).is_file():
        raise IpodQemuError("hdiutil could not create %s:\n%s%s"
                            % (path, result.stdout, result.stderr))
    return path


# --- QEMU and the build artifacts ----------------------------------------


def find_qemu(explicit=None, root=ROOT):
    """--qemu, then $QEMU_IPOD_CLASSIC, then the fork's build, then PATH."""
    candidates = []
    if explicit:
        candidates.append(explicit)
    if os.environ.get("QEMU_IPOD_CLASSIC"):
        candidates.append(os.environ["QEMU_IPOD_CLASSIC"])
    # A convenience only: the fork is a sibling of this checkout in the
    # owner's tree. Any other layout is a --qemu away.
    candidates.append(str(Path(root).resolve().parent
                          / "qemu-ipod-classic" / "build" / QEMU_NAME))
    found = shutil.which(QEMU_NAME)
    if found:
        candidates.append(found)
    for candidate in candidates:
        if candidate and os.path.isfile(candidate) and os.access(candidate,
                                                                 os.X_OK):
            return candidate
    return None


def qemu_supports_machine(qemu):
    result = subprocess.run([qemu, "-M", "help"], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True)
    return MACHINE in result.stdout


def build_images(root, toolchain=None):
    """Build the bootloader and firmware ELFs if they are missing.

    The recursive makes get the prepared toolchain environment: a make that
    inherits the caller's environment but not DEN_TOOLCHAIN builds with
    whatever compiler it finds first, which is not necessarily the pin.
    """
    environment = dict(os.environ)
    if toolchain:
        environment["DEN_TOOLCHAIN"] = str(toolchain)
    else:
        # Do not let an ambient pin leak into a run that explicitly has no
        # prepared toolchain; the recursive make must use its own default.
        environment.pop("DEN_TOOLCHAIN", None)
    for mk, target in (("mk/boot.mk", "boot-image"),
                       ("mk/firmware.mk", "firmware-image")):
        result = subprocess.run(["make", "-f", mk, target], cwd=str(root),
                                env=environment,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True)
        if result.returncode != 0:
            raise IpodQemuError("`make -f %s %s` failed:\n%s%s"
                                % (mk, target, result.stdout, result.stderr))


# --- the script and the session ------------------------------------------


def parse_script(text):
    """Split `a; b; c` into (command, argument) pairs, refusing unknowns."""
    known = {"wait", "dump", "key", "monitor", "quit"}
    commands = []
    for piece in text.split(";"):
        piece = piece.strip()
        if not piece:
            continue
        command, _, argument = piece.partition(" ")
        command = command.lower()
        if command not in known:
            raise IpodQemuError(
                "unknown script command %r (known: %s)"
                % (command, ", ".join(sorted(known))))
        commands.append((command, argument.strip()))
    return commands


def qemu_command(qemu, bootloader, disk, snapshot, trace, trace_log):
    command = [qemu, "-M", MACHINE, "-kernel", str(bootloader),
               "-display", "none", "-monitor", "stdio", "-serial", "null"]
    if disk is not None:
        command += ["-drive", "if=ide,format=raw,file=%s" % disk]
    if snapshot:
        command.append("-snapshot")
    if trace:
        command += ["-d", trace, "-D", str(trace_log)]
    return command


def run_session(qemu, bootloader, disk, script, log_path, snapshot=True,
                trace=None, trace_log=None, timeout=DEFAULT_TIMEOUT):
    """Feed monitor commands to QEMU on stdin, with waits between them."""
    command = qemu_command(qemu, bootloader, disk, snapshot, trace, trace_log)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    deadline = time.monotonic() + timeout
    with open(log_path, "w") as log:
        log.write(" ".join(str(part) for part in command) + "\n")
        log.flush()
        process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=log,
            stderr=subprocess.STDOUT, text=True)
        quit_sent = False
        try:
            for action, argument in script:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise IpodQemuError(
                        "the script did not finish within %gs" % timeout)
                if action == "wait":
                    time.sleep(min(float(argument or DEFAULT_WAIT), remaining))
                    continue
                if action == "quit":
                    line = "quit"
                    quit_sent = True
                elif action == "dump":
                    if not argument:
                        raise IpodQemuError("dump needs a path")
                    line = "screendump %s" % argument
                elif action == "key":
                    if not argument:
                        raise IpodQemuError("key needs a key name")
                    line = "sendkey %s" % argument
                else:  # monitor
                    line = argument
                try:
                    process.stdin.write(line + "\n")
                    process.stdin.flush()
                except (BrokenPipeError, OSError) as error:
                    raise IpodQemuError(
                        "QEMU closed the monitor before script command %r "
                        "(exit %s): %s; see %s"
                        % (line, process.poll(), error, log_path))
                if quit_sent:
                    break
        finally:
            try:
                process.stdin.close()
            except OSError:
                pass
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    return process.returncode


# --- evidence ------------------------------------------------------------


def frame_summary(path):
    """What the screen holds: size, dark pixels, colour count and the hash."""
    data = Path(path).read_bytes()
    fields = data.split(b"\n", 3)
    if len(fields) != 4 or fields[0].strip() != b"P6":
        raise IpodQemuError("%s is not a P6 PPM" % path)
    try:
        width, height = (int(part) for part in fields[1].split())
    except ValueError:
        raise IpodQemuError("%s has an invalid PPM dimension header" % path)
    if (width, height) != (320, 240):
        raise IpodQemuError(
            "%s is %dx%d, expected the iPod's 320x240 frame"
            % (path, width, height))
    if fields[2].strip() != b"255":
        raise IpodQemuError("%s has no 8-bit PPM maxval" % path)
    pixels = fields[3]
    expected = width * height * 3
    if len(pixels) != expected:
        raise IpodQemuError(
            "%s has %d pixel bytes, expected exactly %d"
            % (path, len(pixels), expected))
    colors = set()
    dark = 0
    for offset in range(0, expected, 3):
        pixel = pixels[offset:offset + 3]
        colors.add(bytes(pixel))
        if sum(pixel) < 600:
            dark += 1
    return ("%dx%d, %d dark pixels, %d colours, sha256 %s"
            % (width, height, dark, len(colors), sha256(path)))


def remove_stale_dumps(script):
    """A dump proves this session only if no older file can satisfy it."""
    for action, argument in script:
        if action != "dump":
            continue
        path = Path(argument)
        try:
            path.unlink(missing_ok=True)
        except OSError as error:
            raise IpodQemuError("cannot remove stale screendump %s: %s"
                                % (path, error))


def check_session(returncode, script, log_path):
    """Require a clean QEMU exit and fresh, complete frame evidence."""
    if returncode != 0:
        raise IpodQemuError("QEMU exited %s; see %s" % (returncode, log_path))
    dumps = [argument for action, argument in script if action == "dump"]
    if not dumps:
        raise IpodQemuError(
            "the script commands no screendump; PASS requires frame evidence "
            "from at least one dump (see %s)" % log_path)
    for argument in dumps:
        path = Path(argument)
        if not path.is_file():
            raise IpodQemuError("the screendump %s was not written" % path)
        print("frame: %s: %s" % (path, frame_summary(path)))


# --- the self-test -------------------------------------------------------


def selftest():
    """Check the three structures and the layout against literal offsets."""
    index = index_bytes()
    assert len(index) == INDEX_HEADER_BYTES + INDEX_ANCHOR_COUNT * 8
    assert struct.unpack_from("<I", index, 0)[0] == INDEX_MAGIC
    assert struct.unpack_from("<H", index, 4)[0] == INDEX_VERSION
    assert struct.unpack_from("<H", index, 6)[0] == INDEX_HEADER_BYTES
    records = struct.unpack_from("<I", index, 20)[0]
    records_bytes = struct.unpack_from("<Q", index, 80)[0]
    anchors_offset = struct.unpack_from("<Q", index, 48)[0]
    anchors_bytes = struct.unpack_from("<Q", index, 104)[0]
    assert records == 0 and records_bytes == records * INDEX_RECORD_BYTES
    assert anchors_bytes == INDEX_ANCHOR_COUNT * 8
    assert anchors_offset + anchors_bytes <= len(index)

    state = state_bank_header()
    assert state[0:4] == STATE_BANK_MAGIC
    assert struct.unpack_from("<H", state, 4)[0] == STATE_BANK_VERSION
    assert struct.unpack_from("<I", state, 12)[0] == STATE_HEADER_BYTES
    assert struct.unpack_from("<I", state, 16)[0] == crc32c(state[:16])

    layout = disk_layout(8 * 1024)
    entries = [(MBR_TYPE_BOOT, layout["boot_start"], layout["boot_count"]),
               (MBR_TYPE_STATE, layout["state_start"],
                layout["state_count"]),
               (MBR_TYPE_HFS, layout["music_start"], layout["music_count"])]
    mbr = mbr_bytes(entries)
    assert mbr[MBR_SIG_OFF:MBR_SIG_OFF + 2] == MBR_SIGNATURE
    for index_number, (kind, start, count) in enumerate(entries):
        offset = MBR_PART_OFF + index_number * MBR_PART_BYTES
        assert mbr[offset + 4] == kind
        assert struct.unpack_from("<I", mbr, offset + 8)[0] == start // 8
        assert struct.unpack_from("<I", mbr, offset + 12)[0] == count // 8
    # The same layout in 512-byte-sector units (diskutil's encoding): the
    # words are the sector numbers verbatim, everything else identical.
    mbr_sector = mbr_bytes(entries, units="sector")
    assert mbr_sector[MBR_SIG_OFF:MBR_SIG_OFF + 2] == MBR_SIGNATURE
    for index_number, (kind, start, count) in enumerate(entries):
        offset = MBR_PART_OFF + index_number * MBR_PART_BYTES
        assert mbr_sector[offset + 4] == kind
        assert struct.unpack_from("<I", mbr_sector, offset + 8)[0] == start
        assert struct.unpack_from("<I", mbr_sector, offset + 12)[0] == count
    assert (layout["boot_start"] + layout["boot_count"]
            == layout["state_start"])
    assert (layout["state_start"] + layout["state_count"]
            == layout["music_start"])
    assert layout["total"] == layout["music_start"] + layout["music_count"]

    print("selftest: PASS index %d bytes, state header %d bytes, MBR %d bytes"
          % (len(index), len(state), len(mbr)))
    print("selftest: PASS layout boot %d..%d, state %d..%d, music %d..%d"
          % (layout["boot_start"],
             layout["boot_start"] + layout["boot_count"],
             layout["state_start"],
             layout["state_start"] + layout["state_count"],
             layout["music_start"],
             layout["music_start"] + layout["music_count"]))
    return 0


# --- the front end -------------------------------------------------------


def run(args):
    root = Path(args.root).resolve() if args.root else ROOT
    build_dir = Path(args.build_dir)
    if not build_dir.is_absolute():
        build_dir = root / build_dir
    build_dir.mkdir(parents=True, exist_ok=True)

    if args.rebuild_disk and args.disk is None:
        for name in ("disk.img", "denboot.part", "music.hfs"):
            (build_dir / name).unlink(missing_ok=True)

    qemu = find_qemu(args.qemu, root)
    if qemu is None:
        if args.skip_if_no_qemu:
            print("qemu-system-arm not found; skipping the iPod-Classic "
                  "boot (--skip-if-no-qemu).")
            return 0
        raise IpodQemuError(
            "%s with the %r machine was not found\n"
            "  build the qemu-ipod-classic fork and pass --qemu, or set "
            "QEMU_IPOD_CLASSIC" % (QEMU_NAME, MACHINE))
    if not qemu_supports_machine(qemu):
        raise IpodQemuError(
            "%s has no %r machine; it is the qemu-ipod-classic fork's build, "
            "not another qemu-system-arm" % (qemu, MACHINE))
    print("qemu: %s (%s)" % (qemu, MACHINE))

    bootloader = root / "build" / "bootloader" / "bootloader.elf"
    firmware_bin = root / "build" / "firmware" / "firmware.bin"
    if args.build_images and not (bootloader.is_file()
                                  and firmware_bin.is_file()):
        print("building the bootloader and firmware ...")
        build_images(root, args.toolchain or os.environ.get("DEN_TOOLCHAIN")
                     or DEFAULT_TOOLCHAIN)

    if args.direct_firmware:
        kernel = tool_path(root, "build/firmware/firmware.elf")
        disk = None
        if args.disk is not None:
            disk = Path(args.disk)
    else:
        kernel = tool_path(root, "build/bootloader/bootloader.elf")

    if not args.direct_firmware:
        if args.disk is not None:
            disk = Path(args.disk)
        else:
            disk = build_dir / "disk.img"
            if not disk.is_file() or args.rebuild_disk:
                firmware = tool_path(root, "build/firmware/firmware.bin")
                part = build_dir / "denboot.part"
                pack_boot_partition(root, build_dir, firmware,
                                    boot_key_id(root))
                music = b""
                if args.music_hfs:
                    music = Path(args.music_hfs).read_bytes()
                elif not args.no_music:
                    music_path = build_dir / "music.hfs"
                    if not music_path.is_file():
                        print("creating the music volume ...")
                        create_music_image(music_path)
                    music = music_path.read_bytes()
                layout = build_disk(disk, part.read_bytes(), music,
                                    with_state=not args.no_state,
                                    mbr_units=args.mbr_units)
                print("disk: %s (%d MiB, MBR units %s, boot at %d, "
                      "state at %d, music at %s)"
                      % (disk, layout["total"] * SECTOR // (1024 * 1024),
                         args.mbr_units,
                         layout["boot_start"], layout["state_start"],
                         layout["music_start"] if music else "-"))
            else:
                print("disk: %s (cached; --rebuild-disk rebuilds it)" % disk)

    script_text = args.script
    if script_text is None:
        default_dump = build_dir / "root.ppm"
        script_text = "wait %g; dump %s; quit" % (args.wait, default_dump)
    script = parse_script(script_text)
    log_path = (Path(args.qemu_log) if args.qemu_log
                else build_dir / "qemu.log")
    trace_log = build_dir / "trace.log"

    remove_stale_dumps(script)
    returncode = run_session(
        qemu, kernel, disk, script, log_path,
        snapshot=not args.write, trace=args.trace,
        trace_log=trace_log, timeout=args.timeout)

    print("monitor log: %s" % log_path)
    if args.trace:
        print("trace log:   %s" % trace_log)
    check_session(returncode, script, log_path)
    print("")
    print("DenPod on QEMU iPod-Classic: %s"
          % ("PASS" if args.direct_firmware or disk else "PASS (no disk)"))
    print("tested, not run (§14.5): the S5L8702 is modelled, not the device "
          "-- no device has run this.")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Boot DenPod on QEMU's iPod-Classic machine (§14.5: "
                    "tested, not run).")
    parser.add_argument("--root", default=None,
                        help="repository root (default: from this file)")
    parser.add_argument("--qemu", default=None,
                        help="qemu-system-arm built from the qemu-ipod-classic "
                             "fork (default: $QEMU_IPOD_CLASSIC, the fork's "
                             "build, then PATH)")
    parser.add_argument("--toolchain", default=None,
                        help="bin directory of the pinned arm-elf-eabi "
                             "toolchain, handed to the recursive makes that "
                             "build a missing image (default: $DEN_TOOLCHAIN "
                             "or %s)" % DEFAULT_TOOLCHAIN)
    parser.add_argument("--build-dir", default=str(DEFAULT_BUILD),
                        help="where the disk image and screendumps go "
                             "(default: %s)" % DEFAULT_BUILD)
    parser.add_argument("--disk", default=None,
                        help="use this disk image instead of building one")
    parser.add_argument("--rebuild-disk", action="store_true",
                        help="rebuild the cached disk image")
    parser.add_argument("--music-hfs", default=None,
                        help="a prepared HFS+ volume for the music partition "
                             "(default: create one holding an empty index)")
    parser.add_argument("--no-music", action="store_true",
                        help="leave the music partition out; the firmware "
                             "then shows its E-07 error room")
    parser.add_argument("--no-state", action="store_true",
                        help="leave the state partition out")
    parser.add_argument("--mbr-units", choices=("block", "sector"),
                        default="block",
                        help="unit of the MBR start/count words: 'block' is "
                             "4 KiB blocks (default, Apple's convention), "
                             "'sector' is 512-byte sectors (diskutil's). "
                             "The layout is identical; only the encoding "
                             "changes. Note a cached disk in --build-dir is "
                             "reused as-is: pass --rebuild-disk (or a fresh "
                             "--build-dir) when switching units")
    parser.add_argument("--direct-firmware", action="store_true",
                        help="load firmware.elf directly instead of the "
                             "bootloader chain (diagnostic only)")
    parser.add_argument("--script", default=None,
                        help="monitor script: `wait N; dump PATH; key NAME "
                             "[MS]; monitor CMD; quit` (default: wait %g, one "
                             "screendump, quit)" % DEFAULT_WAIT)
    parser.add_argument("--wait", type=float, default=DEFAULT_WAIT,
                        help="seconds before the default screendump "
                             "(default: %g)" % DEFAULT_WAIT)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT,
                        help="hard limit for the whole script in seconds "
                             "(default: %g)" % DEFAULT_TIMEOUT)
    parser.add_argument("--write", action="store_true",
                        help="do not pass -snapshot: let the guest write the "
                             "disk image")
    parser.add_argument("--trace", default=None,
                        help="QEMU -d items, e.g. unimp or guest_errors "
                             "(writes the trace log)")
    parser.add_argument("--qemu-log", default=None,
                        help="where QEMU's monitor output goes (default: "
                             "BUILD/qemu.log)")
    parser.add_argument("--build-images", dest="build_images",
                        action="store_true", default=True,
                        help="build a missing bootloader/firmware (default)")
    parser.add_argument("--no-build-images", dest="build_images",
                        action="store_false",
                        help="refuse a missing image instead of building it")
    parser.add_argument("--skip-if-no-qemu", action="store_true",
                        help="exit 0 instead of failing when the emulator is "
                             "missing")
    parser.add_argument("--selftest", action="store_true",
                        help="check the disk structures and exit")
    args = parser.parse_args(argv)
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.selftest:
        return selftest()
    try:
        return run(args)
    except IpodQemuError as error:
        print("REFUSED: %s" % error, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
