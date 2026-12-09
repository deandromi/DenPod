// DenPod companion — the boot records' bytes and checksum, in Swift.
//
// §9.6 gives the boot partition fixed records and no filesystem, and
// `bootloader/den_records.c` is the authority for their bytes. This file is the
// companion's mirror of the two lowest-level conventions that code uses, and
// nothing else:
//
//   * **Little-endian, field by field, at fixed offsets.** The C side writes each
//     field through a `put_u16`/`put_u32`/`put_u64` pair rather than casting a
//     struct at a buffer (§13.6 refuses type punning). The Swift side does the
//     same for the same reason: a record is a byte layout, not a struct.
//   * **CRC-32C, Castagnoli, reflected, polynomial 0x82F63B78.** The companion
//     writes every CRC it reads: §10.2 has the app write the manifest, the images
//     and the boot state over USB, so a record's checksum is one this file
//     computed before the bootloader verified it. §9.5's `den_crc32c` is the one
//     definition of it; this is the companion's implementation of that definition,
//     not a second checksum: the suite pins it to the published check value for
//     `"123456789"` (0xE3069283), which is the same value
//     `tests/host/boot/test_crc32c.c` pins the C function to.
//
// The "zero your own field and hash the rest" rule from `den_records.h` is
// `RecordCRC32C.checksumWithFieldZeroed`, and it is the only way this file lets a
// caller compute a record's stored checksum — so a caller cannot forget the rule
// and produce a record its own reader refuses.

import Foundation

/// Fixed-offset access to a little-endian record block.
///
/// Every call site checks the block's length before using these; the indices here
/// are the record's, and a short block is refused by the record parser before a
/// byte is read. The helpers stay internal because they are not a public
/// serialisation API — the two record types are.
enum RecordBytes {
    static func u16(_ block: [UInt8], at offset: Int) -> UInt16 {
        UInt16(block[offset]) | (UInt16(block[offset + 1]) << 8)
    }

    static func u32(_ block: [UInt8], at offset: Int) -> UInt32 {
        UInt32(u16(block, at: offset)) | (UInt32(u16(block, at: offset + 2)) << 16)
    }

    static func u64(_ block: [UInt8], at offset: Int) -> UInt64 {
        UInt64(u32(block, at: offset)) | (UInt64(u32(block, at: offset + 4)) << 32)
    }

    static func put(_ value: UInt16, into block: inout [UInt8], at offset: Int) {
        block[offset] = UInt8(truncatingIfNeeded: value)
        block[offset + 1] = UInt8(truncatingIfNeeded: value >> 8)
    }

    static func put(_ value: UInt32, into block: inout [UInt8], at offset: Int) {
        put(UInt16(truncatingIfNeeded: value), into: &block, at: offset)
        put(UInt16(truncatingIfNeeded: value >> 16), into: &block, at: offset + 2)
    }

    static func put(_ value: UInt64, into block: inout [UInt8], at offset: Int) {
        put(UInt32(truncatingIfNeeded: value), into: &block, at: offset)
        put(UInt32(truncatingIfNeeded: value >> 32), into: &block, at: offset + 4)
    }

    /// Copy text into a record's magic field.
    static func put(magic: String, into block: inout [UInt8], at offset: Int) {
        let bytes = Array(magic.utf8)
        block.replaceSubrange(offset ..< offset + bytes.count, with: bytes)
    }

    /// The 32-byte SHA-256 field as the companion's hash type (§10.3).
    static func hash(_ block: [UInt8], at offset: Int) -> ContentHash {
        ContentHash(digestBytes: block[offset ..< offset + 32])
    }
}

extension Array where Element == UInt8 {
    /// The bytes of a 64-character lowercase hex string. `ContentHash` has already
    /// established that shape, so a caller holding one cannot produce a short or
    /// non-hex array here.
    init(hex: String) {
        self.init()
        guard hex.count.isMultiple(of: 2) else { return }
        reserveCapacity(hex.count / 2)
        var index = hex.startIndex
        while index < hex.endIndex {
            let next = hex.index(index, offsetBy: 2)
            append(UInt8(hex[index ..< next], radix: 16) ?? 0)
            index = next
        }
    }
}

/// CRC-32C, the checksum `den_records.h` and §9.5 put on a record.
///
/// Bitwise and table-free, exactly like `shared/services/state/den_crc32c.c`:
/// a table would be 1 KiB of constant data and a second thing to be wrong. The
/// companion computes this over a 512-byte sector a few times per update, so the
/// cycles do not matter.
enum RecordCRC32C {
    private static let polynomial: UInt32 = 0x82F6_3B78

    /// `seed` is the previous result, or 0 for the first chunk — the same
    /// convention as `den_crc32c`.
    static func checksum(_ bytes: some Sequence<UInt8>, seed: UInt32 = 0) -> UInt32 {
        var crc = seed ^ 0xFFFF_FFFF
        for byte in bytes {
            crc ^= UInt32(byte)
            for _ in 0 ..< 8 {
                crc = (crc & 1) != 0 ? (crc >> 1) ^ polynomial : crc >> 1
            }
        }
        return crc ^ 0xFFFF_FFFF
    }

    /// The stored value: the block's checksum with its own four-byte field set to
    /// zero. This is the "zero your own field and hash the rest" rule, applied in
    /// one place so no caller can compute a checksum the reader will refuse.
    static func checksumWithFieldZeroed(_ block: [UInt8], fieldAt offset: Int) -> UInt32 {
        var copy = block
        RecordBytes.put(UInt32(0), into: &copy, at: offset)
        return checksum(copy)
    }
}
