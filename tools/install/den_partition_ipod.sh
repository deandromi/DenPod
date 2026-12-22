#!/usr/bin/env bash
# den_partition_ipod.sh -- partition an iPod (or its card) for DenPod.
#
# The layout is DenPod §9.2's: MBR, a 135M DENBOOT gap, a 68M DENSTATE gap,
# then the rest of the disk as a JHFS+ music volume. diskutil writes the
# gaps as free space in front of the one HFS+ entry; den_install_lib.py
# patch-state then types the state partition 0xDF in the 64 MiB ending at
# the HFS+ start and writes both empty DNB1 bank headers. The volume is
# mounted and bootstrapped (an empty denpod-index and .denpod/device.json)
# so the first boot never stops at E-09.
#
# Partitioning erases the disk. A backup is required -- a single-slice copy
# whose complete file tree, hashes and exact MBR are read back, or a full raw
# image whose exact size and SHA-256 are verified before atomic no-clobber
# publication -- unless --no-backup says otherwise on purpose. Physical disks
# must expose a stable serial; identity is revalidated before destructive work.
#
#   tools/install/den_partition_ipod.sh --disk diskN --backup /path/to/ipod-backup
#   tools/install/den_partition_ipod.sh --disk /dev/diskN --raw-backup /path/to/ipod.img
#   tools/install/den_partition_ipod.sh --disk diskN --no-backup --yes
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
LIB="$SCRIPT_DIR/den_install_lib.py"

usage() {
    cat <<EOF
Usage: den_partition_ipod.sh --disk <diskN> (--backup <dir> | --raw-backup <file.img> | --no-backup) [options]

Partition a whole external disk for DenPod: MBR with a DENBOOT gap, a
DENSTATE gap typed 0xDF with empty DNB1 banks, and the rest JHFS+.
This erases the disk.

Options:
  --disk <diskN>        whole disk to partition: diskN, /dev/diskN or /dev/rdiskN
                        (e.g. disk4). disk0 is refused. If omitted, external
                        physical disks are listed and you are prompted.
  --name <VolumeName>   HFS+ volume name (default: DenPod)
  --backup <dir>        copy one mounted slice into <dir>/files/, save diskutil
                        facts and MBR sector 0, then verify every file,
                        directory, hash and the exact MBR; multiple slices refuse
  --raw-backup <file>   unmount, write a full raw image to a temporary file,
                        verify exact size and SHA-256, then publish atomically
                        without overwriting an existing destination
  --no-backup           partition without a backup (data loss is certain)
  --yes                 skip the "type the disk ID" confirmation
  --allow-disk-image    explicitly admit a virtual disk image (testing without
                        root); physical destructive writes require a serial and
                        stable identity; disk0 is always refused
  -h, --help            this help

If none of --backup, --raw-backup or --no-backup is given, you are prompted
interactively. Unless --yes is given you must type the exact disk ID to
continue. The iPod should be in Apple Disk Mode (or an equivalent whole,
unshrouded disk presented by a card reader / Service Mode).
EOF
}

DISK=""
VOL_NAME="DenPod"
BACKUP_DIR=""
RAW_BACKUP=""
NO_BACKUP=0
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

mount_point_for_slice() {
    # MountPoint of a slice (e.g. disk4s1) from diskutil info -plist, or empty.
    python3 - "$1" <<'PYEOF'
import plistlib
import subprocess
import sys
try:
    out = subprocess.check_output(
        ["diskutil", "info", "-plist", sys.argv[1]],
        stderr=subprocess.DEVNULL)
    info = plistlib.loads(out)
except Exception:
    info = {}
print(info.get("MountPoint") or "")
PYEOF
}

find_mount_point() {
    local slice mount_point
    for slice in "${DISK}s1" "${DISK}s2" "${DISK}s3"; do
        mount_point="$(mount_point_for_slice "$slice")"
        if [ -n "$mount_point" ]; then
            printf '%s' "$mount_point"
            return 0
        fi
    done
    printf ''
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --disk)
            [ "$#" -ge 2 ] || { echo "REFUSED: --disk needs a value (diskN)" >&2; exit 2; }
            DISK="$(normalize_disk "$2")"
            shift 2
            ;;
        --name)
            [ "$#" -ge 2 ] || { echo "REFUSED: --name needs a value" >&2; exit 2; }
            VOL_NAME="$2"
            shift 2
            ;;
        --backup)
            [ "$#" -ge 2 ] || { echo "REFUSED: --backup needs a directory, e.g. /path/to/ipod-backup" >&2; exit 2; }
            BACKUP_DIR="$2"
            shift 2
            ;;
        --raw-backup)
            [ "$#" -ge 2 ] || { echo "REFUSED: --raw-backup needs an image file, e.g. /path/to/ipod.img" >&2; exit 2; }
            RAW_BACKUP="$2"
            shift 2
            ;;
        --no-backup) NO_BACKUP=1; shift ;;
        --yes) YES=1; shift ;;
        --allow-disk-image) ALLOW_DISK_IMAGE=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "REFUSED: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

[ -n "$VOL_NAME" ] || { echo "REFUSED: --name must not be empty" >&2; exit 2; }

if [ "$NO_BACKUP" -eq 1 ] && { [ -n "$BACKUP_DIR" ] || [ -n "$RAW_BACKUP" ]; }; then
    echo "REFUSED: --no-backup cannot be combined with --backup or --raw-backup" >&2
    exit 2
fi

if [ -z "$DISK" ]; then
    echo "External physical disks:"
    diskutil list external physical
    printf 'Enter the whole-disk identifier to partition (e.g. disk4): '
    read -r DISK_INPUT || { echo "REFUSED: no disk given and none read" >&2; exit 1; }
    DISK="$(normalize_disk "$DISK_INPUT")"
fi

if [ "$DISK" = "disk0" ]; then
    echo "REFUSED: disk0 is the system disk and is never partitioned" >&2
    exit 1
fi

# The one validation, in the library: whole, external, not disk0.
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
        echo "REFUSED: disk identity changed; nothing else was written" >&2
        exit 1
    fi
}

if [ "$NO_BACKUP" -eq 0 ] && [ -z "$BACKUP_DIR" ] && [ -z "$RAW_BACKUP" ]; then
    if [ ! -t 0 ]; then
        echo "REFUSED: pass one of --backup <dir>, --raw-backup <file.img> or --no-backup" >&2
        exit 2
    fi
    echo "No backup choice was given. Partitioning erases $DISK."
    echo "  1) Copy the mounted volume's files (+ disk info and MBR) to a directory"
    echo "  2) Write, verify and atomically publish a full raw disk image"
    echo "  3) No backup (--no-backup)"
    printf 'Choose 1, 2 or 3: '
    read -r BACKUP_CHOICE || { echo "REFUSED: no backup choice read" >&2; exit 1; }
    case "$BACKUP_CHOICE" in
        1)
            printf 'Backup directory (e.g. /path/to/ipod-backup): '
            read -r BACKUP_DIR || { echo "REFUSED: no backup directory read" >&2; exit 1; }
            [ -n "$BACKUP_DIR" ] || { echo "REFUSED: backup directory is empty" >&2; exit 1; }
            ;;
        2)
            printf 'Raw backup image file (e.g. /path/to/ipod.img): '
            read -r RAW_BACKUP || { echo "REFUSED: no raw backup file read" >&2; exit 1; }
            [ -n "$RAW_BACKUP" ] || { echo "REFUSED: raw backup file is empty" >&2; exit 1; }
            ;;
        3) NO_BACKUP=1 ;;
        *) echo "REFUSED: '$BACKUP_CHOICE' is not 1, 2 or 3" >&2; exit 1 ;;
    esac
fi

if [ "$YES" -eq 0 ]; then
    echo "This will ERASE /dev/$DISK and partition it for DenPod (volume '$VOL_NAME')."
    printf 'Type the exact disk ID (%s) to continue: ' "$DISK"
    read -r TYPED_DISK || { echo "REFUSED: no confirmation read (pass --yes to skip it)" >&2; exit 1; }
    TYPED_DISK="$(normalize_disk "$TYPED_DISK")"
    if [ "$TYPED_DISK" != "$DISK" ]; then
        echo "REFUSED: typed '$TYPED_DISK', expected '$DISK'; nothing was done" >&2
        exit 1
    fi
fi

# --- backup (before anything destructive) ----------------------------------

if [ -n "$BACKUP_DIR" ]; then
    if [ -e "$BACKUP_DIR" ]; then
        if [ ! -d "$BACKUP_DIR" ] || [ -L "$BACKUP_DIR" ]; then
            echo "REFUSED: backup destination is not a real directory" >&2
            exit 1
        fi
        if [ -n "$(find "$BACKUP_DIR" -mindepth 1 -print -quit)" ]; then
            echo "REFUSED: backup directory must be empty; refusing to mix generations" >&2
            exit 1
        fi
    fi
    mkdir -p "$BACKUP_DIR/files"
    diskutil info "/dev/$DISK" > "$BACKUP_DIR/diskutil-info.txt"
    if [ -r "/dev/$DISK" ]; then
        dd if="/dev/$DISK" of="$BACKUP_DIR/mbr-sector0.bin" bs=512 count=1
    else
        sudo dd if="/dev/$DISK" of="$BACKUP_DIR/mbr-sector0.bin" bs=512 count=1
    fi
    MOUNT_POINT="$(find_mount_point)"
    if [ -z "$MOUNT_POINT" ]; then
        echo "REFUSED: no mounted slice found; a file backup would be incomplete" >&2
        exit 1
    fi
    cp -a "$MOUNT_POINT/." "$BACKUP_DIR/files/"
    python3 "$LIB" verify-file-backup --mount "$MOUNT_POINT" \
        --backup "$BACKUP_DIR" "${IDENTITY_ARGS[@]}"
    echo "Backup: every file, directory, hash and MBR sector verified in $BACKUP_DIR"
fi

if [ -n "$RAW_BACKUP" ]; then
    if [ -e "$RAW_BACKUP" ] || [ -L "$RAW_BACKUP" ]; then
        echo "REFUSED: raw backup destination already exists; refusing to overwrite it" >&2
        exit 1
    fi
    mkdir -p "$(dirname "$RAW_BACKUP")"
    RAW_BACKUP_TMP="$(mktemp "${RAW_BACKUP}.tmp.XXXXXX")"
    trap 'rm -f "$RAW_BACKUP_TMP"' EXIT
    revalidate_disk
    diskutil unmountDisk force "/dev/$DISK"
    if [ -r "/dev/r$DISK" ]; then
        dd if="/dev/r$DISK" of="$RAW_BACKUP_TMP" bs=4m
    else
        sudo dd if="/dev/r$DISK" of="$RAW_BACKUP_TMP" bs=4m
    fi
    python3 "$LIB" verify-raw-backup --image "$RAW_BACKUP_TMP" "${IDENTITY_ARGS[@]}"
    ln "$RAW_BACKUP_TMP" "$RAW_BACKUP"
    rm -f "$RAW_BACKUP_TMP"
    trap - EXIT
    echo "Backup: full raw image size and SHA-256 verified at $RAW_BACKUP"
fi

if [ "$NO_BACKUP" -eq 1 ]; then
    echo "Backup: none (--no-backup); $DISK will be erased"
fi

# --- partition, type the state partition, bootstrap -------------------------

revalidate_disk
diskutil unmountDisk force "/dev/$DISK"
revalidate_disk
diskutil partitionDisk "/dev/$DISK" MBR "Free Space" DENBOOT 135M "Free Space" DENSTATE 68M JHFS+ "$VOL_NAME" R
diskutil unmountDisk force "/dev/$DISK"

# sudo only when the raw device is not directly writable (a real disk);
# a writable image-backed disk being tested without root needs no sudo.
if [ -e "/dev/r$DISK" ] && [ -w "/dev/r$DISK" ]; then
    python3 "$LIB" patch-state --target "/dev/r$DISK" "${IDENTITY_ARGS[@]}"
else
    sudo python3 "$LIB" patch-state --target "/dev/r$DISK" "${IDENTITY_ARGS[@]}"
fi

diskutil mount "${DISK}s1" || true
MOUNT_POINT="$(mount_point_for_slice "${DISK}s1")"
if [ -z "$MOUNT_POINT" ]; then
    diskutil mountDisk "/dev/$DISK" || true
    MOUNT_POINT="$(mount_point_for_slice "${DISK}s1")"
fi
if [ -z "$MOUNT_POINT" ]; then
    echo "REFUSED: partitioned, but the HFS+ slice ${DISK}s1 did not mount; mount it and run:" >&2
    echo "  python3 $LIB write-bootstrap --mount <mount-point> --name '$VOL_NAME'" >&2
    exit 1
fi

python3 "$LIB" write-bootstrap --mount "$MOUNT_POINT" --name "$VOL_NAME"

cat <<EOF
Done. /dev/$DISK is partitioned for DenPod and '$VOL_NAME' is mounted at $MOUNT_POINT.
An empty denpod-index and .denpod/device.json have been written, and the
0xDF state partition carries both empty DNB1 banks.

Next steps:
  1. Keep the iPod in Apple Disk Mode and install the firmware:
       $SCRIPT_DIR/den_install_firmware.sh --disk /dev/$DISK --part /path/to/firmware-ipod6g-dev.part
  2. Put the iPod into DFU mode and install the bootloader:
       /path/to/mks5lboot --bl-inst /path/to/bootloader-ipod6g.ipod
  3. Boot into DenPod, open DenPod Companion, and sync your music over USB.
EOF
