#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# §14.9's fsck half of the crash matrix: run the composite-disk crash suite,
# then hand every music-volume copy it leaves behind to macOS's fsck_hfs and
# require zero repairs.
#
# The suite (test_crash_fsck) puts the boot records, a 64 MB state partition
# and a real HFS+ volume on one disk and cuts power through §14.8's three
# cases. It writes one music-volume copy per case, and it has already refused
# to pass if a single write went past the state partition. This script adds
# the two things only the shell can check:
#
#   1. each copy's SHA-256 equals the source image's -- the volume did not
#      change at all, not merely "changed in a way fsck tolerates";
#   2. fsck_hfs -n -f on the attached copy exits 0 and says it is OK.
#
# No `|| true` anywhere: a volume fsck refuses is a failed case, which is what
# §14.9 asks for and what the old make-images check was hiding.
#
# Usage: run_fsck_crash.sh <images-dir> <work-dir> <test-binary>

set -eu

if [ $# -lt 3 ]; then
    echo "usage: run_fsck_crash.sh <images-dir> <work-dir> <test-binary>" >&2
    exit 2
fi

IMAGES=$1
WORK=$2
TEST=$3

mkdir -p "$WORK"
rm -f "$WORK"/*.hfs "$WORK"/*.fsck.txt 2>/dev/null || true

# Build the composite, cut power through every case, and write one music
# volume per (image, case).
"$TEST" "$IMAGES" "$WORK"

# --- the volume is byte-identical to the source --------------------------
for source in good.hfs good-journaled.hfs; do
    if [ ! -f "$IMAGES/$source" ]; then
        echo "FAIL: $IMAGES/$source is missing" >&2
        exit 1
    fi
    before=$(shasum -a 256 "$IMAGES/$source" | cut -d' ' -f1)
    label=${source%.hfs}
    found=0
    for copy in "$WORK/$label-after-"*.hfs; do
        if [ ! -f "$copy" ]; then
            continue
        fi
        found=$((found + 1))
        after=$(shasum -a 256 "$copy" | cut -d' ' -f1)
        if [ "$before" != "$after" ]; then
            echo "FAIL: $(basename "$copy") is not byte-identical to $source" >&2
            echo "  before $before" >&2
            echo "  after  $after" >&2
            exit 1
        fi
        echo "sha256: $(basename "$copy") == $source"
    done
    if [ "$found" -eq 0 ]; then
        echo "FAIL: the crash suite wrote no $label copies" >&2
        exit 1
    fi
done

# --- and fsck_hfs agrees ------------------------------------------------
if ! command -v fsck_hfs >/dev/null 2>&1; then
    echo "fsck_hfs is not available; the crash suite ran but fsck did not" >&2
    exit 0
fi

device=""
detach() {
    if [ -n "$device" ]; then
        hdiutil detach "$device" >/dev/null 2>&1 \
            || hdiutil detach -force "$device" >/dev/null 2>&1 \
            || true
        device=""
    fi
}
# Always detach, including when fsck fails or the script is interrupted.
trap 'detach' EXIT
trap 'exit 1' INT TERM HUP

for copy in "$WORK"/*.hfs; do
    log="$copy.fsck.txt"
    device=$(hdiutil attach -nomount -nobrowse \
             -imagekey diskimage-class=CRawDiskImage "$copy" 2>/dev/null \
             | awk 'NR==1 {print $1}')
    if [ -z "$device" ]; then
        echo "FAIL: $copy could not be attached (permissions?)" >&2
        exit 1
    fi
    if ! fsck_hfs -n -f "$device" > "$log" 2>&1; then
        cat "$log" >&2
        echo "FAIL: fsck_hfs refused $copy" >&2
        exit 1
    fi
    if ! grep -q 'appears to be OK' "$log"; then
        cat "$log" >&2
        echo "FAIL: fsck_hfs did not confirm $copy is OK" >&2
        exit 1
    fi
    echo "fsck: $(basename "$copy") appears to be OK"
    detach
done
