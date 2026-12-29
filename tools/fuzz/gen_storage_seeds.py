#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""gen_storage_seeds.py [out_dir] -- deterministic storage fuzz seeds, pure Python.

Writes one directory per fuzz target under <out_dir> (default
build/tools/fuzz/seeds):

    hfs/  hfs_btree/  index/  state_log/  msc/  settings/  dnmc/  lyrics/

Nothing here shells out: every seed is assembled from bytes, so the same
<out_dir> always receives the same files and the generator works on any host
with Python 3.

The seeds are minimal but *valid*, so a mutation lands inside a structure
instead of in a field the reader refuses at the first check:

  hfs        a 16-block HFS+ image: one volume header (primary and alternate),
             an empty extents-overflow B-tree, and a catalog B-tree with the
             root folder, a Music/Album/track.flac chain and their thread
             records.
  hfs_btree  the B-tree harness's two forks (catalog, extents overflow) as
             four 4096-byte nodes each: a valid header/index/leaf tree, a leaf
             chain that points back at itself, an offset table that describes
             nothing, a fork that continues in overflow extents, and
             case-folded/decomposed Unicode catalog keys.
  index      a DNIX v1 index file: two records, their text, four orders,
             27 anchors and no seek tables.
  state_log  a DNB1 bank header, one CRC-valid DNS1 frame and the clean end;
             plus a boot-partition record area: header, manifest and two boot
             state copies.
  msc        five 31-byte CBWs: INQUIRY, TEST UNIT READY, READ CAPACITY(10),
             REQUEST SENSE and READ(10).
  settings   a valid 64-byte DNST settings image (magic, version, in-range
             fields, correct CRC-32C) and one with a valid envelope but
             out-of-range field bytes.
  dnmc       a valid DNMC mood compass file (header, three entries, trailing
             CRC) and one whose entries carry out-of-range axis values and
             non-zero reserved bytes.
  lyrics     a valid LRC file (BOM, metadata tags, multi-tag lines, UTF-8
             text) and a hostile one (malformed tags, embedded NULs,
             over-long lines, invalid UTF-8).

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


def hfs_btree_node(kind, height, records, node_size=HFS_NODE, next_node=0,
                   prev_node=0):
    node = bytearray(node_size)
    put32(node, 0, next_node)
    put32(node, 4, prev_node)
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
        put16(node, node_size - 2 * (i + 1), offset)
    return bytes(node)


def hfs_header_record(depth, root, leaf_records, first_leaf, last_leaf,
                      total_nodes, node_size=HFS_NODE, max_key=516):
    header = bytearray(106)
    put16(header, 0, depth)
    put32(header, 2, root)
    put32(header, 6, leaf_records)
    put32(header, 10, first_leaf)
    put32(header, 14, last_leaf)
    put16(header, 18, node_size)
    put16(header, 20, max_key)          # HFS+ catalog key maximum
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


# --- the B-tree harness's own seeds ---------------------------------------
#
# fuzz_hfs_btree.c lays the input out as two forks: the first half is the
# catalog tree, the second half the extents-overflow tree, each four 4096-byte
# nodes with data[0] = 3 selecting that node size. These seeds fill both
# regions with a header, an index and leaves -- and, deliberately, with the
# states the harness's loop caps exist for: a leaf chain that points back at
# itself, an offset table that does not describe its node, and a fork whose
# extents continue in the overflow records. The header fields are rebuilt by
# the harness, so only the node bodies matter here.

BTREE_NODE = 4096
BTREE_NODES = 4
BTREE_REGION = BTREE_NODE * BTREE_NODES


def btree_header(root, leaf_records, first_leaf, last_leaf, depth=1):
    return hfs_btree_node(
        1, 0,
        [hfs_header_record(depth, root, leaf_records, first_leaf, last_leaf,
                           BTREE_NODES, node_size=BTREE_NODE, max_key=1302)],
        node_size=BTREE_NODE)


def btree_region(nodes):
    region = bytearray(BTREE_REGION)
    for i, node in enumerate(nodes):
        if node is not None:
            region[i * BTREE_NODE:(i + 1) * BTREE_NODE] = node
    return bytes(region)


def btree_seed(catalog, extents):
    image = bytearray(2 * BTREE_REGION)
    image[0] = 3                       # data[0]: node size selector -> 4096
    image[:BTREE_REGION] = catalog
    image[BTREE_REGION:] = extents
    return bytes(image)


def btree_leaf(records, next_node=0, prev_node=0):
    return hfs_btree_node(0xFF, 1, records, node_size=BTREE_NODE,
                         next_node=next_node, prev_node=prev_node)


def btree_catalog_index(child, parent=1, name=""):
    units = name.encode("utf-16-be")
    key = be32(parent) + be16(len(units) // 2) + units
    return hfs_btree_node(0, 1, [be16(len(key)) + key + be32(child)],
                         node_size=BTREE_NODE)


def hfs_extents_record(fork_type, file_id, start_block, extents):
    key = bytes([fork_type & 0xFF, 0]) + be32(file_id) + be32(start_block)
    payload = b"".join(be32(start) + be32(count) for start, count in extents)
    return be16(len(key)) + key + payload


def btree_extents_index(child, fork_type=0, file_id=1, start=0):
    key = bytes([fork_type & 0xFF, 0]) + be32(file_id) + be32(start)
    return hfs_btree_node(0, 1, [be16(len(key)) + key + be32(child)],
                         node_size=BTREE_NODE)


def hfs_file_payload_extents(cnid, size, blocks, extents):
    out = bytearray(248)
    put16(out, 0, HFS_FILE)
    put32(out, 8, cnid)
    put32(out, 12, 0x11111111)
    put32(out, 16, 0x22222222)
    put16(out, 42, 0o100644)
    out[88:168] = hfs_fork(size, blocks, extents)
    out[168:248] = hfs_fork(0, 0, [])
    return bytes(out)


def btree_valid_seed():
    catalog_records = [
        hfs_catalog_record(1, "DenPod", hfs_folder_payload(2)),
        hfs_catalog_record(2, "", hfs_thread_payload(HFS_FOLDER_THREAD, 1,
                                                    "DenPod")),
        hfs_catalog_record(2, "Music", hfs_folder_payload(16)),
        hfs_catalog_record(16, "", hfs_thread_payload(HFS_FOLDER_THREAD, 2,
                                                     "Music")),
        hfs_catalog_record(16, "track.flac",
                           hfs_file_payload(17, 4096, 1, 8)),
    ]
    extents_records = [
        hfs_extents_record(0, 17, 8, [(1, 1), (2, 1), (0, 0)]),
        hfs_extents_record(0, 17, 10, [(3, 2)]),
        hfs_extents_record(0xFF, 17, 12, [(5, 1)]),
    ]
    catalog = btree_region([
        btree_header(2, len(catalog_records), 1, 3),
        btree_leaf(catalog_records),
        btree_catalog_index(1),
        btree_leaf([hfs_catalog_record(17, "",
                                       hfs_thread_payload(HFS_FILE_THREAD, 16,
                                                          "track.flac"))]),
    ])
    extents = btree_region([
        btree_header(2, len(extents_records), 1, 3),
        btree_leaf(extents_records),
        btree_extents_index(1),
        btree_leaf([hfs_extents_record(0, 18, 0, [(6, 1)])]),
    ])
    return btree_seed(catalog, extents)


def btree_cyclic_seed():
    catalog = btree_region([
        btree_header(1, 6, 1, 3),
        btree_leaf([hfs_catalog_record(2, "", hfs_thread_payload(
            HFS_FOLDER_THREAD, 1, "DenPod"))], next_node=2),
        btree_leaf([hfs_catalog_record(2, "loop", hfs_folder_payload(3))],
                   next_node=1, prev_node=1),
        btree_leaf([hfs_catalog_record(2, "tail", hfs_folder_payload(4))],
                   next_node=2),
    ])
    extents = btree_region([
        btree_header(1, 3, 1, 3),
        btree_leaf([hfs_extents_record(0, 17, 0, [(1, 1)])], next_node=2),
        btree_leaf([hfs_extents_record(0, 17, 1, [(2, 1)])], next_node=1),
        btree_leaf([hfs_extents_record(0, 17, 2, [(3, 1)])], next_node=2),
    ])
    return btree_seed(catalog, extents)


def btree_bad_offsets_node():
    node = bytearray(BTREE_NODE)
    node[8] = 0xFF                     # leaf
    node[9] = 1
    put16(node, 10, 4)
    put16(node, BTREE_NODE - 2, 0)      # record 0 starts before the descriptor
    put16(node, BTREE_NODE - 4, 13)     # record 1 too
    put16(node, BTREE_NODE - 6, BTREE_NODE)  # record 2 at the very end
    put16(node, BTREE_NODE - 8, BTREE_NODE - 1)  # record 3 end before start
    put16(node, BTREE_NODE - 10, 14)
    return bytes(node)


def btree_huge_count_node():
    node = bytearray(BTREE_NODE)
    node[8] = 0xFF
    put16(node, 10, 0xFFFF)             # more records than the node can hold
    return bytes(node)


def btree_bad_offsets_seed():
    catalog = btree_region([
        btree_header(1, 1, 1, 2),
        btree_bad_offsets_node(),
        btree_huge_count_node(),
        btree_leaf([hfs_catalog_record(2, "x", hfs_folder_payload(3))]),
    ])
    extents = btree_region([
        btree_header(1, 2, 1, 2),
        btree_bad_offsets_node(),
        btree_huge_count_node(),
        btree_leaf([hfs_extents_record(0, 17, 0, [(1, 1)])]),
    ])
    return btree_seed(catalog, extents)


def btree_overflow_seed():
    file_extents = [(1, 1), (2, 1), (3, 1), (4, 1),
                    (5, 1), (6, 1), (7, 1), (8, 1)]
    catalog_records = [
        hfs_catalog_record(1, "DenPod", hfs_folder_payload(2)),
        hfs_catalog_record(2, "", hfs_thread_payload(HFS_FOLDER_THREAD, 1,
                                                    "DenPod")),
        hfs_catalog_record(2, "fragmented.bin",
                           hfs_file_payload_extents(21, 12 * HFS_BLOCK, 12,
                                                    file_extents)),
    ]
    extents_records = [
        hfs_extents_record(0, 21, 8, [(9, 1), (10, 1), (11, 1), (12, 1)]),
        hfs_extents_record(0, 21, 12, [(13, 1)]),
        hfs_extents_record(0xFF, 21, 8, [(14, 1)]),
        hfs_extents_record(0, 22, 0, [(15, 1)]),
    ]
    catalog = btree_region([
        btree_header(2, len(catalog_records), 1, 3),
        btree_leaf(catalog_records),
        btree_catalog_index(1),
        btree_leaf([hfs_catalog_record(21, "", hfs_thread_payload(
            HFS_FILE_THREAD, 2, "fragmented.bin"))]),
    ])
    extents = btree_region([
        btree_header(2, len(extents_records), 1, 3),
        btree_leaf(extents_records),
        btree_extents_index(1),
        btree_leaf([hfs_extents_record(0, 23, 0, [(16, 1)])]),
    ])
    return btree_seed(catalog, extents)


def btree_unicode_seed():
    names = ["caf\u00e9", "cafe\u0301", "CAF\u00c9", "\u0130stanbul",
             "\ufb01le", "\u00c4", "\u00e4", "A", "\uff21"]
    records = [hfs_catalog_record(2, "", hfs_thread_payload(
        HFS_FOLDER_THREAD, 1, "DenPod"))]
    for i, name in enumerate(names):
        records.append(hfs_catalog_record(2, name, hfs_folder_payload(100 + i)))
    catalog = btree_region([
        btree_header(2, len(records), 1, 3),
        btree_leaf(records),
        btree_catalog_index(1),
        btree_leaf([hfs_catalog_record(100, "", hfs_thread_payload(
            HFS_FOLDER_THREAD, 2, "caf\u00e9"))]),
    ])
    extents = btree_region([
        btree_header(1, 2, 1, 3),
        btree_leaf([hfs_extents_record(0, 100, 0, [(1, 1)]),
                    hfs_extents_record(0, 100, 1, [(2, 1)])]),
        btree_extents_index(1, 0, 100, 0),
        btree_leaf([hfs_extents_record(0xFF, 100, 0, [(3, 1)])]),
    ])
    return btree_seed(catalog, extents)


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


# --- settings.bin, mood compass and LRC lyrics -----------------------------

DNST_MAGIC = 0x54534E44  # "DNST" little-endian
DNMC_MAGIC = 0x434D4E44  # "DNMC" little-endian


def settings_bin_seed():
    """A valid 64-byte DNST settings image: magic, version 1, in-range
    fields, EQ custom active with clamped bands, and a correct CRC-32C."""
    buf = bytearray(64)
    put32le(buf, 0, DNST_MAGIC)
    put16le(buf, 4, 1)              # version
    put16le(buf, 6, 0x0001)         # flags: EQ custom active
    buf[8] = 2                      # accent (0..4)
    buf[9] = 3                      # backlight index (0..4)
    buf[10] = 1                     # shuffle (0..1)
    buf[11] = 2                     # repeat (0..2)
    buf[12] = 1                     # volume limit (0..1)
    buf[13] = 4                     # eq preset (0..6)
    buf[14] = 160                   # volume 0..255
    buf[15] = 1                     # album view list (0..1)
    buf[16] = 1                     # show format (0..1)
    buf[17] = 2                     # replaygain mode (0..2)
    buf[18] = 0xF4                  # EQ band 0: -12 dB
    buf[19] = 0x08                  # EQ band 1: +8 dB
    buf[20] = 0x00                  # EQ band 2: 0 dB
    buf[21] = 0x0C                  # EQ band 3: +12 dB
    buf[22] = 0x80                  # EQ band 4: -128 -> clamps to -12
    buf[23] = 3                     # brightness (0..4)
    put64le(buf, 24, 1700000000)    # updated_unix_s
    buf[32] = 30                    # sleep timer minutes (valid set)
    buf[33] = 1                     # battery always visible
    buf[34] = 1                     # player layout (0..1)
    buf[35] = 2                     # progress style (0..2)
    put32le(buf, 60, crc32c(bytes(buf[0:60])))
    return bytes(buf)


def settings_bin_bad_fields_seed():
    """A DNST image with a valid envelope but out-of-range field bytes, so
    the decoder's per-field refusal path is exercised from the corpus."""
    buf = bytearray(64)
    put32le(buf, 0, DNST_MAGIC)
    put16le(buf, 4, 1)
    buf[8] = 0xFF                   # accent > 4: refused
    buf[9] = 0xFF                   # backlight > 4
    buf[13] = 0xFF                  # eq preset > 6
    buf[32] = 7                     # sleep timer not in the offered set
    put32le(buf, 60, crc32c(bytes(buf[0:60])))
    return bytes(buf)


def dnmc_entry(hash_lo, hash_hi, valence, arousal):
    """One 12-byte DNMC entry: uint64 hash, int8 valence, int8 arousal,
    two reserved zero bytes."""
    entry = bytearray(12)
    put32le(entry, 0, hash_lo)
    put32le(entry, 4, hash_hi)
    entry[8] = valence & 0xFF
    entry[9] = arousal & 0xFF
    return bytes(entry)


def dnmc_seed():
    """A valid DNMC mood compass file: header, 3 entries, trailing CRC."""
    entries = b"".join([
        dnmc_entry(0x11111111, 0x22222222, 50, -30),   # val=50, ar=-30
        dnmc_entry(0x33333333, 0x44444444, 0, 0),      # neutral
        dnmc_entry(0x55555555, 0x66666666, 0x9C, 0x64),  # -100, +100
    ])
    header = bytearray(12)
    put32le(header, 0, DNMC_MAGIC)
    put32le(header, 4, 1)             # version
    put32le(header, 8, 3)             # entry count
    body = bytes(header) + entries
    crc = crc32c(body)
    return body + le32(crc)


def dnmc_bad_entry_seed():
    """A DNMC file whose second entry has an out-of-range valence and a
    non-zero reserved byte: the parser must refuse the whole table."""
    entries = b"".join([
        dnmc_entry(0x11111111, 0x22222222, 50, 50),
        dnmc_entry(0x33333333, 0x44444444, 0x7F, 0),   # 127 > 100: refused
        b"\x00" * 8 + bytes([0, 0, 0xFF, 0x00]),       # reserved byte set
    ])
    header = bytearray(12)
    put32le(header, 0, DNMC_MAGIC)
    put32le(header, 4, 1)
    put32le(header, 8, 3)
    body = bytes(header) + entries
    return body + le32(crc32c(body))


def lrc_seed():
    """A valid LRC file: BOM, metadata tags, multi-tag lines, CRLF and LF
    endings, UTF-8 text with a combining mark and an emoji."""
    lines = [
        b"\xef\xbb\xbf[ar:DenPod]",
        b"[ti:Test Song]",
        b"[al:Test Album]",
        b"[00:01.00]First line",
        b"[00:05.50][00:09.25]Repeated chorus",
        b"[00:12.000]Fraction with three digits",
        b"[01:23.45]Caf\xc3\xa9 na\xcc\x81ive \xf0\x9f\x8e\xb5",
        b"[02:00.00]  trimmed whitespace  ",
        b"no timestamp line",
        b"[99:59.99]Last line",
    ]
    return b"\r\n".join(lines[:5]) + b"\n" + b"\r\n".join(lines[5:])


def lrc_hostile_seed():
    """An LRC file with malformed tags, embedded NULs, over-long lines and
    more tags per line than the parser accepts."""
    parts = [
        b"[00:00.00][00:01.00][00:02.00][00:03.00][00:04.00]five tags",
        b"[xx:yy.zz]bad tag",
        b"[00:60.00]seconds overflow",
        b"[99999999:99999999.99999999]huge numbers",
        b"[00:00.00]embedded\x00nul",
        b"[00:00.00]" + b"A" * 200,  # over-long line
        b"[00:00.00]\xff\xfeinvalid utf-8",
        b"[00:00.00]trailing tag with no text",
        b"[00:00.00]",
        b"[]",
        b"[",
        b"[00:",
        b"\xef\xbb\xbf[00:10.00]after bom",
    ]
    return b"\n".join(parts)


# --- main -----------------------------------------------------------------

GROUPS = (
    ("hfs", lambda: {"minimal_hfsplus.img": hfs_seed()}),
    ("hfs_btree", lambda: {
        "valid_tree.bin": btree_valid_seed(),
        "cyclic_links.bin": btree_cyclic_seed(),
        "bad_offsets.bin": btree_bad_offsets_seed(),
        "fragmented_overflow.bin": btree_overflow_seed(),
        "unicode_keys.bin": btree_unicode_seed(),
    }),
    ("index", lambda: {"minimal_index.dnix": index_seed()}),
    ("state_log", lambda: {
        "log_frame.bin": state_log_seed(),
        "records_sector.bin": records_seed(),
    }),
    ("msc", lambda: {"valid_cbws.bin": msc_seed()}),
    ("settings", lambda: {
        "valid_settings.bin": settings_bin_seed(),
        "bad_fields.bin": settings_bin_bad_fields_seed(),
    }),
    ("dnmc", lambda: {
        "valid_mood.bin": dnmc_seed(),
        "bad_entry.bin": dnmc_bad_entry_seed(),
    }),
    ("lyrics", lambda: {
        "valid_lyrics.lrc": lrc_seed(),
        "hostile_lyrics.lrc": lrc_hostile_seed(),
    }),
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
