#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the images the disk suite reads. Every "good" image is made and
# populated by macOS itself (hdiutil, mount, cp), because §14.9 asks for images
# macOS created and not for images this project drew. The malformed ones are
# byte-level mutations of those, so the only difference between a case and its
# control is the mutation.
#
# Usage: make-images.sh <output directory>
# Prints the directory it filled. Exits non-zero if a step fails.
set -eu

OUT=${1:-build/host-images}

mkdir -p "$OUT"
# Physical path: /tmp is a symlink on macOS and mount prints the resolved one.
OUT=$(cd "$OUT" && pwd -P)
# One work directory per process, and one mount point inside it: two builds of
# this suite in one checkout used to share `$OUT/mnt`, so one run's detach
# unmounted the other's volume mid-write and the filler files vanished.
WORK="$OUT/.work.$$"
MOUNT="$WORK/mnt"
rm -rf "$WORK"
mkdir -p "$WORK"

cleanup() {
    detach
    rm -rf "$WORK"
}

detach() {
    if mount | grep -q "on $MOUNT \|on ${MOUNT#/private} "; then
        hdiutil detach "$MOUNT" >/dev/null 2>&1 || hdiutil detach -force "$MOUNT" >/dev/null 2>&1 || true
    fi
}
trap cleanup EXIT

wait_for_mount() {
    i=0
    while [ $i -lt 100 ]; do
        if mount | grep -q "on $MOUNT \|on ${MOUNT#/private} "; then
            return 0
        fi
        i=$((i + 1))
        sleep 0.1
    done
    echo "error: $MOUNT did not appear" >&2
    return 1
}

# The same pattern the C tests recompute: byte i is (i * 7 + 13) & 0xff.
file_content() {
    python3 - "$1" "$2" <<'PY'
import sys
path, size = sys.argv[1], int(sys.argv[2])
with open(path, 'wb') as f:
    f.write(bytes(((i * 7 + 13) & 0xFF) for i in range(size)))
PY
}

new_image() {
    # hdiutil insists on a .dmg extension and then forgets it means nothing;
    # the file is a bare volume, so it is renamed once it exists.
    rm -f "$1" "$1.dmg"
    hdiutil create -size "$2" -fs "$3" -volname "$4" -layout NONE -quiet "$1.dmg"
    mv "$1.dmg" "$1"
}

attach() {
    rm -rf "$MOUNT"
    mkdir -p "$MOUNT"
    hdiutil attach -nobrowse -mountpoint "$MOUNT" "$1" >/dev/null 2>&1
    wait_for_mount
}

# ---------------------------------------------------------------- good.hfs
#
# One volume with a music tree, a Unicode name, an empty directory, and a file
# forced past the eight inline extents by writing it into holes that deleting
# every second filler file left behind.
new_image "$WORK/good.hfs" 12m HFS+ DenPodTest
attach "$WORK/good.hfs"
mkdir -p "$MOUNT/Music/Album 01" "$MOUNT/Music/Album 02" "$MOUNT/Empty" \
         "$MOUNT/Fragment" "$MOUNT/Notes"

file_content "$MOUNT/Music/Album 01/01 - Café del Mar.flac" 40000
file_content "$MOUNT/Music/Album 01/02 - Après.flac" 12345
file_content "$MOUNT/Music/Album 01/03 - plain.mp3" 100
file_content "$MOUNT/Music/Album 02/01 - Second.flac" 70000
file_content "$MOUNT/Music/Album 02/02 - Ångström.flac" 5000
printf 'the quick brown fox jumps over the lazy dog\n' > "$MOUNT/Notes/today.txt"

# Fill the volume until almost nothing is contiguous, then free every second
# file. The 1.5 MiB file that follows can only land in the holes, which is what
# makes it longer than the eight inline extents.
i=0
while [ $i -lt 200 ]; do
    free=$(df -k "$MOUNT" | awk 'NR==2 {print $4}')
    if [ "$free" -lt 600 ]; then
        break
    fi
    file_content "$MOUNT/Fragment/filler-$i.bin" 131072
    i=$((i + 1))
done
printf '%s fillers\n' "$i" > "$WORK/fillers.txt"
i=0
while [ $i -lt 200 ]; do
    if [ -f "$MOUNT/Fragment/filler-$i.bin" ]; then
        rm -f "$MOUNT/Fragment/filler-$i.bin"
    fi
    i=$((i + 2))
done
file_content "$MOUNT/Fragment/big.bin" 1572864

detach
sleep 0.2

# ------------------------------------------------------- good-journaled.hfs
#
# The same tree on a journaled volume, which is what the companion writes
# (§9.3 keeps the journal on).
new_image "$WORK/good-journaled.hfs" 16m HFS+J DenPodJournaled
attach "$WORK/good-journaled.hfs"
mkdir -p "$MOUNT/Music"
file_content "$MOUNT/Music/journaled.flac" 3000
detach
sleep 0.2

# ------------------------------------------------------------ the mutations
python3 - "$WORK" <<'PY'
import os
import shutil
import struct
import sys

out = sys.argv[1]


def read(name):
    with open(os.path.join(out, name), 'rb') as f:
        return bytearray(f.read())


def write(name, data):
    with open(os.path.join(out, name), 'wb') as f:
        f.write(data)


def journal_header_end(data):
    """Offset and size of the journal header described by the volume header."""
    journal_info_block, = struct.unpack_from('>I', data, 1024 + 12)
    block_size, = struct.unpack_from('>I', data, 1024 + 40)
    info = journal_info_block * block_size
    offset, size = struct.unpack_from('>QQ', data, info + 36)
    return offset, size


good = read('good.hfs')

# A volume whose signature is gone: the primary header is a hole, and the
# alternate at the end is intact, so the reader must open the alternate.
alternate = bytearray(good)
alternate[1024:1024 + 512] = b'\x00' * 512
write('alternate-header.hfs', alternate)

# Neither header valid.
dead = bytearray(good)
dead[1024:1024 + 2] = b'\x00\x00'
dead[-1024:-1024 + 2] = b'\x00\x00'
write('bad-signature.hfs', dead)

# A case-sensitive volume: refused by name, not by accident.
hfsx = bytearray(good)
hfsx[1024:1026] = b'HX'
write('hfsx.hfs', hfsx)

# Truncated mid-header.
write('truncated.hfs', good[:1200])

# A catalog B-tree whose header node is scribbled. The catalog's first extent
# is in the volume header; writing 0xFF over its first node is the smallest
# damage that makes the tree unreadable.
broken = bytearray(good)
catalog_blocks, = struct.unpack_from('>I', broken, 1024 + 272 + 12)
block_size, = struct.unpack_from('>I', broken, 1024 + 40)
catalog_start, = struct.unpack_from('>I', broken, 1024 + 272 + 16)
assert catalog_blocks > 0 and catalog_start > 0
node_at = catalog_start * block_size
broken[node_at:node_at + 512] = b'\xff' * 512
write('bad-catalog.hfs', broken)

# A journal with transactions in it: start != end, with the header checksum
# recomputed so the only thing wrong with the image is that it is dirty.
journaled = read('good-journaled.hfs')
offset, size = journal_header_end(journaled)
header = bytearray(journaled[offset:offset + 512])
little = struct.unpack_from('>I', header, 4)[0] == 0x78563412
fmt = '<' if little else '>'
start, end = struct.unpack_from(fmt + 'QQ', header, 8)
header_size, = struct.unpack_from(fmt + 'I', header, 40)
if size > 0 and header_size > 0:
    end = start + header_size
    struct.pack_into(fmt + 'Q', header, 16, end)
    struct.pack_into(fmt + 'I', header, 36, 0)
    checksum = 0
    # The checksum covers the 44 bytes through jhdr_size, not the whole block.
    for byte in header[:44]:
        checksum = ((checksum << 8) ^ ((checksum + byte) & 0xFFFFFFFF)) & 0xFFFFFFFF
    struct.pack_into(fmt + 'I', header, 36, (~checksum) & 0xFFFFFFFF)
    journaled[offset:offset + 512] = header
write('dirty-journal.hfs', journaled)

# A journaled volume whose journal header was never initialised, which is what
# a fresh format looks like when the volume was cleanly unmounted.
uninitialised = read('good-journaled.hfs')
offset, size = journal_header_end(uninitialised)
uninitialised[offset:offset + 512] = b'\x00' * 512
write('uninitialised-journal.hfs', uninitialised)

# The good image, kept byte for byte, so the suite can prove the reader did not
# touch it: the hash after the run must equal the hash now.
shutil.copyfile(os.path.join(out, 'good.hfs'), os.path.join(out, 'good.pristine'))
PY

# The evidence that the images are ones macOS agrees with (§14.9): macOS's own
# checker, on a read-only device node, with the output kept. A refusal is a
# failure: this check used to end in `|| true`, so a volume fsck rejected was
# recorded as evidence that it was fine. -f is needed because a journaled
# volume is otherwise reported as "no checking performed" rather than checked.
check_volume() {
    device=$(hdiutil attach -nomount -nobrowse "$1" 2>/dev/null | awk 'NR==1 {print $1}')
    if [ -z "$device" ]; then
        echo "error: $1 could not be attached" >&2
        return 1
    fi
    if ! fsck_hfs -n -f "$device" > "$2" 2>&1; then
        cat "$2" >&2
        hdiutil detach "$device" >/dev/null 2>&1 || true
        echo "error: fsck_hfs refused $1 (§14.9)" >&2
        return 1
    fi
    if ! grep -q 'appears to be OK' "$2"; then
        cat "$2" >&2
        hdiutil detach "$device" >/dev/null 2>&1 || true
        echo "error: fsck_hfs did not confirm $1 is OK (§14.9)" >&2
        return 1
    fi
    hdiutil detach "$device" >/dev/null 2>&1 || true
}

if command -v fsck_hfs >/dev/null 2>&1; then
    check_volume "$WORK/good.hfs" "$WORK/fsck-good.txt"
    check_volume "$WORK/good-journaled.hfs" "$WORK/fsck-journaled.txt"
fi

# Each file arrives complete: a reader sees the old set or the new one, never a
# half-written image, because mv is a rename inside one directory.
for artefact in "$WORK"/*; do
    if [ -f "$artefact" ]; then
        mv -f "$artefact" "$OUT/$(basename "$artefact")"
    fi
done

echo "$OUT"
