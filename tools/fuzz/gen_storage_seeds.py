#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""gen_storage_seeds.py [out_dir] -- deterministic storage fuzz seeds, pure Python.

Writes one directory per fuzz target under <out_dir> (default
build/tools/fuzz/seeds):

    hfs/  index/  state_log/  msc/

Nothing here shells out: every seed is assembled from bytes, so the same
<out_dir> always receives the same files and the generator works on any host
with Python 3.

The seeds are minimal but *valid*, so a mutation lands inside a structure
instead of in a field the reader refuses at the first check:

  hfs        a 16-block HFS+ image: one volume header (primary and alternate),
             an empty extents-overflow B-tree, and a catalog B-tree with the
             root folder, a Music/Album/track.flac chain and their thread
             records.
  index      a DNIX v1 index file: two records, their text, four orders,
             27 anchors and no seek tables.
  state_log  a DNB1 bank header, one CRC-valid DNS1 frame and the clean end;
             plus a boot-partition record area: header, manifest and two boot
             state copies.
  msc        five 31-byte CBWs: INQUIRY, TEST UNIT READY, READ CAPACITY(10),
             REQUEST SENSE and READ(10).

Usage: gen_storage_seeds.py [out_dir]
"""

import os
import struct
import sys


# --- byte helpers ---------------------------------------------------------

def be16(n):
    return struct.pack(">H", n & 0xFFFF)


def be32(n):
    return struct.pack(">I", n & 0xFFFFFFFF)


def be64(n):
    return struct.pack(">Q", n & 0xFFFFFFFFFFFFFFFF)


def put16(buf, at, n):
    buf[at:at + 2] = be16(n)


def put32(buf, at, n):
    buf[at:at + 4] = be32(n)


def put64(buf, at, n):
    buf[at:at + 8] = be64(n)


def le16(n):
    return struct.pack("<H", n & 0xFFFF)


def le32(n):
    return struct.pack("<I", n & 0xFFFFFFFF)


def le64(n):
    return struct.pack("<Q", n & 0xFFFFFFFFFFFFFFFF)


def put16le(buf, at, n):
    buf[at:at + 2] = le16(n)


def put32le(buf, at, n):
    buf[at:at + 4] = le32(n)


def put64le(buf, at, n):
    buf[at:at + 8] = le64(n)


def crc32c(data, seed=0):
    """CRC-32C (Castagnoli), reflected, bitwise -- den_crc32c.c's polynomial."""
    crc = seed ^ 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0x82F63B78 if crc & 1 else crc >> 1
    return crc ^ 0xFFFFFFFF


# --- HFS+ -----------------------------------------------------------------

HFS_BLOCK = 4096
HFS_BLOCKS = 16
HFS_NODE = HFS_BLOCK

HFS_FOLDER = 1
HFS_FILE = 2
HFS_FOLDER_THREAD = 3
HFS_FILE_THREAD = 4


def hfs_fork(size, blocks, extents):
    out = bytearray(80)
    put64(out, 0, size)
    put32(out, 8, 0)
    put32(out, 12, blocks)
    for i, (start, count) in enumerate(extents):
        put32(out, 16 + i * 8, start)
        put32(out, 20 + i * 8, count)
    return bytes(out)


def hfs_volume_header():
    header = bytearray(512)
    header[0:2] = b"H+"
    put16(header, 2, 4)                 # version
    put32(header, 4, 0x00000100)        # kHFSVolumeUnmountedBit: no journal wait
    put32(header, 16, 0x11111111)       # create date
    put32(header, 20, 0x22222222)       # modify date
    put32(header, 40, HFS_BLOCK)
    put32(header, 44, HFS_BLOCKS)
    put32(header, 48, HFS_BLOCKS - 8)
    header[112:192] = hfs_fork(0, 0, [])                  # allocation
    header[192:272] = hfs_fork(HFS_BLOCK, 1, [(6, 1)])    # extents overflow
    header[272:352] = hfs_fork(2 * HFS_BLOCK, 2, [(4, 2)])  # catalog
    header[352:432] = hfs_fork(0, 0, [])                  # attributes
    header[432:512] = hfs_fork(0, 0, [])                  # startup
    return bytes(header)


def hfs_btree_node(kind, height, records):
    node = bytearray(HFS_NODE)
    node[8] = kind & 0xFF
    node[9] = height
    put16(node, 10, len(records))
    at = 14
    offsets = []
    for record in records:
        offsets.append(at)
        node[at:at + len(record)] = record
        at += len(record)
    offsets.append(at)
    for i, offset in enumerate(offsets):
        put16(node, HFS_NODE - 2 * (i + 1), offset)
    return bytes(node)


def hfs_header_record(depth, root, leaf_records, first_leaf, last_leaf,
                      total_nodes):
    header = bytearray(106)
    put16(header, 0, depth)
    put32(header, 2, root)
    put32(header, 6, leaf_records)
    put32(header, 10, first_leaf)
    put32(header, 14, last_leaf)
    put16(header, 18, HFS_NODE)
    put16(header, 20, 516)              # HFS+ catalog key maximum
    put32(header, 22, total_nodes)
    put32(header, 26, 0)
    return bytes(header)


def hfs_catalog_record(parent, name, payload):
    units = name.encode("utf-16-be")
    key = be32(parent) + be16(len(units) // 2) + units
    return be16(len(key)) + key + payload


def hfs_folder_payload(cnid, valence=1):
    out = bytearray(88)
    put16(out, 0, HFS_FOLDER)
    put32(out, 4, valence)
    put32(out, 8, cnid)
    put32(out, 12, 0x11111111)
    put32(out, 16, 0x22222222)
    put16(out, 42, 0o40755)
    return bytes(out)


def hfs_file_payload(cnid, size, extent_start, extent_count):
    out = bytearray(248)
    put16(out, 0, HFS_FILE)
    put32(out, 8, cnid)
    put32(out, 12, 0x11111111)
    put32(out, 16, 0x22222222)
    put16(out, 42, 0o100644)
    out[88:168] = hfs_fork(size, extent_count, [(extent_start, extent_count)])
    out[168:248] = hfs_fork(0, 0, [])
    return bytes(out)


def hfs_thread_payload(kind, parent, name):
    units = name.encode("utf-16-be")
    out = bytearray(10 + len(units))
    put16(out, 0, kind)
    put32(out, 4, parent)
    put16(out, 8, len(units) // 2)
    out[10:] = units
    return bytes(out)


def hfs_seed():
    image = bytearray(HFS_BLOCK * HFS_BLOCKS)
    header = hfs_volume_header()
    image[1024:1536] = header
    image[len(image) - 1024:len(image) - 512] = header

    records = [
        # parent, name, payload -- in FastUnicodeCompare order per parent
        hfs_catalog_record(1, "DenPod", hfs_folder_payload(2)),
        hfs_catalog_record(2, "", hfs_thread_payload(HFS_FOLDER_THREAD, 1,
                                                    "DenPod")),
        hfs_catalog_record(2, "Music", hfs_folder_payload(16)),
        hfs_catalog_record(16, "", hfs_thread_payload(HFS_FOLDER_THREAD, 2,
                                                     "Music")),
        hfs_catalog_record(16, "Album", hfs_folder_payload(17)),
        hfs_catalog_record(17, "", hfs_thread_payload(HFS_FOLDER_THREAD, 16,
                                                     "Album")),
        hfs_catalog_record(17, "track.flac",
                           hfs_file_payload(18, 100, 10, 1)),
        hfs_catalog_record(18, "", hfs_thread_payload(HFS_FILE_THREAD, 17,
                                                     "track.flac")),
    ]

    catalog_header = hfs_btree_node(
        1, 0, [hfs_header_record(1, 1, len(records), 1, 1, 2)])
    catalog_leaf = hfs_btree_node(-1, 1, records)
    extents_header = hfs_btree_node(
        1, 0, [hfs_header_record(0, 0, 0, 0, 0, 1)])

    image[4 * HFS_BLOCK:5 * HFS_BLOCK] = catalog_header
    image[5 * HFS_BLOCK:6 * HFS_BLOCK] = catalog_leaf
    image[6 * HFS_BLOCK:7 * HFS_BLOCK] = extents_header
    image[10 * HFS_BLOCK:10 * HFS_BLOCK + 100] = bytes(range(100))
    return bytes(image)


# --- index ----------------------------------------------------------------

INDEX_PAGE = 4096


def index_seed():
    text = bytearray()

    def add_string(value):
        offset = len(text)
        text.extend(value.encode("ascii") + b"\x00")
        return offset

    paths = [add_string("/Music/a.flac"), add_string("/Music/b.flac")]
    artists = [add_string("Alpha"), add_string("Beta")]
    albums = [add_string("First"), add_string("Second")]
    titles = [add_string("One"), add_string("Two")]

    records = bytearray()
    for i in range(2):
        record = bytearray(64)
        put64le(record, 0, 0x100000000 + i)
        put32le(record, 8, paths[i])
        put32le(record, 12, artists[i])
        put32le(record, 16, albums[i])
        put32le(record, 20, titles[i])
        put32le(record, 24, 1000 + i)
        put32le(record, 28, 2000 + i)
        put16le(record, 32, i + 1)
        put16le(record, 34, 1)
        put16le(record, 36, 2000 + i)
        record[38] = 1                # FLAC
        record[39] = 40              # 320 kbit/s
        put32le(record, 44, i)
        put32le(record, 48, i)
        records.extend(record)

    orders = struct.pack("<8I", 0, 1, 1, 0, 1, 0, 0, 1)
    anchors = bytearray(27 * 8)
    put32le(anchors, 0, 0)            # A
    put32le(anchors, 4, 1)
    put32le(anchors, 8, 1)            # B
    put32le(anchors, 12, 1)
    for letter in range(2, 27):       # C..Z and the non-letter bucket
        put32le(anchors, letter * 8, 2)
        put32le(anchors, letter * 8 + 4, 0)

    records_offset = INDEX_PAGE
    text_offset = 2 * INDEX_PAGE
    orders_offset = 3 * INDEX_PAGE
    anchors_offset = 4 * INDEX_PAGE
    seek_index_offset = 5 * INDEX_PAGE
    seek_data_offset = 5 * INDEX_PAGE
    total = 5 * INDEX_PAGE

    header = bytearray(512)
    put32le(header, 0, 0x58494E44)     # "DNIX"
    put16le(header, 4, 1)
    put16le(header, 6, 512)
    put32le(header, 8, INDEX_PAGE)
    put32le(header, 12, 12)
    put32le(header, 16, 64)
    put32le(header, 20, 2)
    put64le(header, 24, records_offset)
    put64le(header, 32, text_offset)
    put64le(header, 40, orders_offset)
    put64le(header, 48, anchors_offset)
    put64le(header, 56, seek_index_offset)
    put64le(header, 64, seek_data_offset)
    put32le(header, 72, 0)             # seek entries
    put32le(header, 76, 0)             # flags
    put64le(header, 80, len(records))
    put64le(header, 88, len(text))
    put64le(header, 96, len(orders))
    put64le(header, 104, len(anchors))
    put64le(header, 112, 0)            # seek index bytes
    put64le(header, 120, 0)            # seek data bytes

    image = bytearray(total)
    image[0:512] = header
    image[records_offset:records_offset + len(records)] = records
    image[text_offset:text_offset + len(text)] = text
    image[orders_offset:orders_offset + len(orders)] = orders
    image[anchors_offset:anchors_offset + len(anchors)] = anchors
    return bytes(image)


# --- state log and the boot partition's records ---------------------------

STATE_MAGIC = b"DNS1"
BANK_MAGIC = b"DNB1"

DEN_RECORDS_SECTOR = 0x4000
DEN_SECTOR_BYTES = 512
DEN_IMAGE_MAX_BYTES = 0x00800000

DEN_SLOT_EMPTY = 0
DEN_SLOT_GOOD = 2


def state_log_seed():
    payload = b"denpod!!"
    frame = bytearray(20)
    frame[0:4] = STATE_MAGIC
    put16le(frame, 4, 1)             # type
    put16le(frame, 6, 0)             # flags
    put32le(frame, 8, 7)             # key
    put32le(frame, 12, len(payload))
    put32le(frame, 16, crc32c(bytes(frame[0:16]) + payload))

    used = 512 + len(frame) + len(payload)
    bank = bytearray(20)
    bank[0:4] = BANK_MAGIC
    put16le(bank, 4, 1)              # version
    put32le(bank, 8, 0)              # sequence
    put32le(bank, 12, used)
    put32le(bank, 16, crc32c(bytes(bank[0:16])))

    blob = bytearray(used + 4)       # the clean end is the zero tail
    blob[0:20] = bank
    blob[512:532] = frame
    blob[532:532 + len(payload)] = payload
    return bytes(blob)


def record_sector(magic, fill):
    block = bytearray(DEN_SECTOR_BYTES)
    block[0:8] = magic
    put16le(block, 8, 1)             # format version
    fill(block)
    put32le(block, 508, crc32c(bytes(block[0:508]) + b"\x00" * 4))
    return bytes(block)


def boot_header_sector():
    def fill(block):
        put32le(block, 12, 0x6A)     # board id
        put32le(block, 16, 0)        # flags
        put32le(block, 20, 0)        # apple checksum
        put64le(block, 24, 0)        # apple sector
        put32le(block, 32, 0)        # apple bytes
        put32le(block, 36, DEN_IMAGE_MAX_BYTES)

    return record_sector(b"DENPBOOT", fill)


def manifest_sector(slot):
    def fill(block):
        put16le(block, 10, slot)
        put32le(block, 12, 0x6A)
        put32le(block, 16, 0x08000000)
        put32le(block, 20, 0x1000)
        put64le(block, 24, DEN_RECORDS_SECTOR + 256 + slot * 16384)
        put16le(block, 32, 1)        # key id
        for i in range(32):
            block[36 + i] = i

    return record_sector(b"DENPMANI", fill)


def boot_state_sector(generation, active, slot_states, attempts, reason):
    def fill(block):
        put32le(block, 12, generation)
        put32le(block, 16, active)
        put16le(block, 20, slot_states[0])
        put16le(block, 22, slot_states[1])
        put16le(block, 24, attempts[0])
        put16le(block, 26, attempts[1])
        put32le(block, 28, reason)

    return record_sector(b"DENPSTAT", fill)


def records_seed():
    image = bytearray(5 * DEN_SECTOR_BYTES)
    image[0:512] = boot_header_sector()
    image[512:1024] = manifest_sector(0)
    image[1536:2048] = boot_state_sector(2, 0, [DEN_SLOT_GOOD, DEN_SLOT_EMPTY],
                                        [0, 0], 0)
    image[2048:2560] = boot_state_sector(1, 1, [DEN_SLOT_EMPTY, DEN_SLOT_EMPTY],
                                        [0, 0], 0)
    return bytes(image)


# --- USB mass storage -----------------------------------------------------

def msc_cbw(tag, transfer, direction_in, cdb, lun=0):
    cbw = bytearray(31)
    cbw[0:4] = b"USBC"
    put32le(cbw, 4, tag)
    put32le(cbw, 8, transfer)
    cbw[12] = 0x80 if direction_in else 0x00
    cbw[13] = lun
    cbw[14] = len(cdb)
    cbw[15:15 + len(cdb)] = cdb
    return bytes(cbw)


def msc_seed():
    return b"".join([
        msc_cbw(1, 36, True, bytes([0x12, 0, 0, 0, 36, 0])),        # INQUIRY
        msc_cbw(2, 0, False, bytes([0x00, 0, 0, 0, 0, 0])),         # TEST UNIT READY
        msc_cbw(3, 8, True, bytes([0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0])),  # READ CAPACITY
        msc_cbw(4, 18, True, bytes([0x03, 0, 0, 0, 18, 0])),        # REQUEST SENSE
        msc_cbw(5, 4096, True, bytes([0x28, 0, 0, 0, 0, 0, 0, 0, 1, 0])),  # READ(10)
    ])


# --- main -----------------------------------------------------------------

GROUPS = (
    ("hfs", lambda: {"minimal_hfsplus.img": hfs_seed()}),
    ("index", lambda: {"minimal_index.dnix": index_seed()}),
    ("state_log", lambda: {
        "log_frame.bin": state_log_seed(),
        "records_sector.bin": records_seed(),
    }),
    ("msc", lambda: {"valid_cbws.bin": msc_seed()}),
)


def main(argv):
    if len(argv) > 2:
        sys.stderr.write("usage: %s [out_dir]\n" % argv[0])
        return 2
    root = argv[1] if len(argv) == 2 else os.path.join("build", "tools", "fuzz",
                                                      "seeds")
    written = 0
    for group, maker in GROUPS:
        directory = os.path.join(root, group)
        os.makedirs(directory, exist_ok=True)
        for name, data in maker().items():
            path = os.path.join(directory, name)
            with open(path, "wb") as handle:
                handle.write(data)
            written += 1
    print("gen_storage_seeds: %d seeds under %s" % (written, root))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
