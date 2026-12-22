#!/usr/bin/env bash
# den_install_firmware.sh -- write a DenPod .part payload to sector 0x4000.
#
# The .part (tools/image/den_fw_pack.py --out-part) carries DENPBOOT and
# the signed slot manifest; its record area belongs at sector 0x4000 of
# the whole disk, in the DENBOOT gap in front of the state partition --
# never over the MBR at sector 0. den_install_lib.py write-part proves
# the payload fits before the first partition (0xDF state or 0xAF HFS+),
# writes it in aligned blocks, requires flush/fsync, revalidates disk identity,
# and reads the complete payload back for a SHA-256 comparison.
#
#   tools/install/den_install_firmware.sh --disk diskN
#   tools/install/den_install_firmware.sh --disk /dev/diskN --part /path/to/firmware.part --no-eject
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
LIB="$SCRIPT_DIR/den_install_lib.py"

usage() {
    cat <<EOF
Usage: den_install_firmware.sh --disk <diskN> [--part <file.part>] [options]

Write the DenPod firmware .part payload at sector 16384 (0x4000) of a
whole, unshrouded disk -- the DENBOOT gap, before the state and HFS+
partitions. The MBR is validated and read, never modified. The write is flushed
and fsynced, disk identity is revalidated, and the full payload SHA-256 is read
back before success is reported.

Options:
  --disk <diskN>        whole disk to write: diskN, /dev/diskN or /dev/rdiskN
                        (e.g. disk4). disk0 is refused. If omitted, external
                        physical disks are listed and you are prompted.
  --part <file.part>    boot-partition image from den_fw_pack.py. Default:
                        <repo>/build/release/firmware-ipod6g-dev.part, then
                        <repo>/build/firmware/firmware-ipod6g-dev.part
                        (repo root: $REPO_ROOT)
  --no-eject            leave the disk mounted/unmounted as found instead
                        of ejecting it after the write
  --yes                 skip the "type the disk ID" confirmation
  --allow-disk-image    explicitly admit a virtual disk image (testing without
                        root); physical destructive writes require a serial and
                        stable identity; disk0 is always refused
  -h, --help            this help

Unless --yes is given you must type the exact disk ID to continue. The
disk must be one whose raw sector 0x4000 the Mac can reach: Apple Disk
Mode, DenPod Service Mode, a direct card reader, or the card itself -- not
a shrouded sync-mode LUN.
EOF
}

DISK=""
PART_FILE=""
NO_EJECT=0
YES=0
ALLOW_DISK_IMAGE=0

normalize_disk() {
    # Prints the bare diskN for diskN | /dev/diskN | /dev/rdiskN; refuses rest.
    local disk="$1"
    case "$disk" in
        /dev/rdisk*) disk="${disk#/dev/r}" ;;
        /dev/disk*)  disk="${disk#/dev/}" ;;
        rdisk*)      disk="${disk#r}" ;;
        disk*)       ;;
        *) echo "REFUSED: '$1' is not a whole-disk identifier (expected diskN, /dev/diskN or /dev/rdiskN)" >&2; return 1 ;;
    esac
    if ! [[ "$disk" =~ ^disk[0-9]+$ ]]; then
        echo "REFUSED: '$1' is not a whole-disk identifier (expected diskN, /dev/diskN or /dev/rdiskN)" >&2
        return 1
    fi
    printf '%s' "$disk"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --disk)
            [ "$#" -ge 2 ] || { echo "REFUSED: --disk needs a value (diskN)" >&2; exit 2; }
            DISK="$(normalize_disk "$2")"
            shift 2
            ;;
        --part)
            [ "$#" -ge 2 ] || { echo "REFUSED: --part needs a .part file" >&2; exit 2; }
            PART_FILE="$2"
            shift 2
            ;;
        --no-eject) NO_EJECT=1; shift ;;
        --yes) YES=1; shift ;;
        --allow-disk-image) ALLOW_DISK_IMAGE=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "REFUSED: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

if [ -z "$DISK" ]; then
    echo "External physical disks:"
    diskutil list external physical
    printf 'Enter the whole-disk identifier to write (e.g. disk4): '
    read -r DISK_INPUT || { echo "REFUSED: no disk given and none read" >&2; exit 1; }
    DISK="$(normalize_disk "$DISK_INPUT")"
fi

if [ "$DISK" = "disk0" ]; then
    echo "REFUSED: disk0 is the system disk and is never written" >&2
    exit 1
fi

if [ -z "$PART_FILE" ]; then
    if [ -f "$REPO_ROOT/build/release/firmware-ipod6g-dev.part" ]; then
        PART_FILE="$REPO_ROOT/build/release/firmware-ipod6g-dev.part"
    elif [ -f "$REPO_ROOT/build/firmware/firmware-ipod6g-dev.part" ]; then
        PART_FILE="$REPO_ROOT/build/firmware/firmware-ipod6g-dev.part"
    else
        echo "REFUSED: no .part given and none found. Searched:" >&2
        echo "  $REPO_ROOT/build/release/firmware-ipod6g-dev.part" >&2
        echo "  $REPO_ROOT/build/firmware/firmware-ipod6g-dev.part" >&2
        echo "Build one (make -f mk/tools.mk tools-release-local) or pass --part <file.part>." >&2
        exit 1
    fi
fi

if [ ! -f "$PART_FILE" ]; then
    echo "REFUSED: .part file not found: $PART_FILE" >&2
    exit 1
fi

# The library validates the disk and reads the .part's origin before
# anything is written.
if [ "$ALLOW_DISK_IMAGE" -eq 1 ]; then
    python3 "$LIB" check-disk --disk "$DISK" --allow-disk-image
else
    python3 "$LIB" check-disk --disk "$DISK"
fi
IDENTITY_ARGS=(--disk "$DISK")
CHECK_JSON_ARGS=(--disk "$DISK" --json)
if [ "$ALLOW_DISK_IMAGE" -eq 1 ]; then
    IDENTITY_ARGS+=(--allow-disk-image)
    CHECK_JSON_ARGS+=(--allow-disk-image)
fi
IDENTITY_BEFORE="$(python3 "$LIB" check-disk "${CHECK_JSON_ARGS[@]}")"
revalidate_disk() {
    local current
    current="$(python3 "$LIB" check-disk "${CHECK_JSON_ARGS[@]}")"
    if [ "$current" != "$IDENTITY_BEFORE" ]; then
        echo "REFUSED: disk identity changed; nothing was written" >&2
        exit 1
    fi
}
python3 "$LIB" inspect-part --part "$PART_FILE"

if [ "$YES" -eq 0 ]; then
    echo "This writes the firmware payload to sector 16384 (0x4000) of /dev/$DISK."
    printf 'Type the exact disk ID (%s) to continue: ' "$DISK"
    read -r TYPED_DISK || { echo "REFUSED: no confirmation read (pass --yes to skip it)" >&2; exit 1; }
    TYPED_DISK="$(normalize_disk "$TYPED_DISK")"
    if [ "$TYPED_DISK" != "$DISK" ]; then
        echo "REFUSED: typed '$TYPED_DISK', expected '$DISK'; nothing was written" >&2
        exit 1
    fi
fi

revalidate_disk
diskutil unmountDisk force "/dev/$DISK"
revalidate_disk

# sudo only when the raw device is not directly writable (a real disk);
# a writable image-backed disk being tested without root needs no sudo.
if [ -e "/dev/r$DISK" ] && [ -w "/dev/r$DISK" ]; then
    python3 "$LIB" write-part --target "/dev/r$DISK" --part "$PART_FILE" "${IDENTITY_ARGS[@]}"
else
    sudo python3 "$LIB" write-part --target "/dev/r$DISK" --part "$PART_FILE" "${IDENTITY_ARGS[@]}"
fi

if [ "$NO_EJECT" -eq 0 ]; then
    diskutil eject "/dev/$DISK"
    echo "Ejected /dev/$DISK. Next, install the bootloader in DFU mode (if not already installed) or boot the iPod."
else
    echo "Wrote firmware to /dev/$DISK (--no-eject: not ejected)."
fi
