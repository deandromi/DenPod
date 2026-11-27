// DenPod companion — the boot manifest record, exactly as the boot lane reads it.
//
// `bootloader/den_records.h` is the format authority for §9.6's boot partition,
// and this file is the companion's model of one of its three records. The offsets
// come from `bootloader/den_records.c`'s `OFF_*` and `MAN_*` defines, not from a
// second layout invented here:
//
//   offset  width  field
//   0       8      magic "DENPMANI"
//   8       2      format version (1)
//   10      2      slot (0 or 1)
//   12      4      board id
//   16      4      load address
//   20      4      image length
//   24      8      image sector (absolute, from the start of the boot partition)
//   32      2      key id (a label, never a selector — §10.4 has one key)
//   36      32     image SHA-256
//   68      64     ed25519 signature
//   508     4      CRC-32C
//
// The signature covers the whole 512-byte block with the signature and CRC fields
// zeroed (`den_manifest_signing_bytes`), which is why `signingBytes()` exists
// beside `encoded()`: the companion signs exactly those bytes.
//
// **What the record does not carry, and what that means for §7.8.** This is the
// one mismatch worth stating in code rather than only in a report:
//
//   * §9.6 calls the manifest "the signed description of the installed image",
//     singular, and the record indeed describes **one** image in **one** slot.
//     §7.8's update check needs two releases — a bootloader and a firmware — so
//     the update payload necessarily holds a second entry.
//   * The bootloader has **no record at all** (§10.2: it lives in Apple's image
//     slot, in Apple's format). The only boot-record fields about it are the
//     header's `apple_sector`, `apple_bytes` and `apple_checksum`; there is no
//     bootloader SHA-256 in the records.
//   * Neither the manifest nor the header carries a **product version**. The
//     `format version` above is the record format's (1), not `DenPod 0.0.0`;
//     §15.6's version appears nowhere in the boot records.
//
// So `UpdateManifest.swift` models the firmware entry with these exact fields and
// can emit this exact block, and adds only what the records do not name. It does
// not redefine a field this file owns.

import Foundation

/// Which of §9.6's two image slots a record is about.
public enum BootSlot: UInt16, CaseIterable, Hashable, Sendable {
    case zero = 0
    case one = 1
}

/// A 64-byte ed25519 signature, as §10.3 verifies it.
///
/// A count is part of the value: a signature that is not 64 bytes cannot be
/// constructed, so no encoder has to ask how many bytes to copy into the record's
/// signature field.
public struct Ed25519Signature: Hashable, Sendable {
    public static let byteCount = 64

    public let bytes: [UInt8]

    public init?(_ bytes: [UInt8]) {
        guard bytes.count == Self.byteCount else { return nil }
        self.bytes = bytes
    }

    /// An all-zero signature is what an unsigned block holds. The bootloader will
    /// refuse it at §10.3 step 7; this property lets the companion say so before
    /// a flash rather than after.
    public var isAllZero: Bool {
        bytes.allSatisfy { $0 == 0 }
    }
}

/// One `den_manifest` block, as a value.
///
/// The stored CRC is not a property of the record: it is recomputed from the
/// fields on every encode and verified on every decode. Keeping it out of the
/// value means two records that describe the same image compare equal whether
/// they came from a disk or from the update feed.
public struct BootManifestRecord: Equatable, Sendable {
    public static let sectorBytes = 512
    public static let formatVersion: UInt16 = 1
    public static let magic = "DENPMANI"

    public let slot: BootSlot
    public let boardID: UInt32
    public let loadAddress: UInt32
    public let imageLength: UInt32
    public let imageSector: UInt64
    public let keyID: UInt16
    public let imageSHA256: ContentHash
    public let signature: Ed25519Signature

    public init(slot: BootSlot, boardID: UInt32, loadAddress: UInt32,
                imageLength: UInt32, imageSector: UInt64, keyID: UInt16,
                imageSHA256: ContentHash, signature: Ed25519Signature) {
        self.slot = slot
        self.boardID = boardID
        self.loadAddress = loadAddress
        self.imageLength = imageLength
        self.imageSector = imageSector
        self.keyID = keyID
        self.imageSHA256 = imageSHA256
        self.signature = signature
    }

    // MARK: - the bytes

    /// The block the signature covers: every field, with the signature field and
    /// the CRC field zeroed. Matches `den_manifest_signing_bytes` byte for byte.
    public func signingBytes() -> [UInt8] {
        fieldsBlock()
    }

    /// The 512 bytes the bootloader's `den_manifest_read` expects.
    public func encoded() -> [UInt8] {
        var block = fieldsBlock()
        block.replaceSubrange(Layout.signature ..< Layout.signature + Ed25519Signature.byteCount,
                              with: signature.bytes)
        let crc = RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: Layout.crc)
        RecordBytes.put(crc, into: &block, at: Layout.crc)
        return block
    }

    /// The fields, with the signature and CRC fields still zero. One builder means
    /// the signing bytes and the written block cannot disagree about an offset.
    private func fieldsBlock() -> [UInt8] {
        var block = [UInt8](repeating: 0, count: Self.sectorBytes)
        RecordBytes.put(magic: Self.magic, into: &block, at: Layout.magic)
        RecordBytes.put(Self.formatVersion, into: &block, at: Layout.version)
        RecordBytes.put(slot.rawValue, into: &block, at: Layout.slot)
        RecordBytes.put(boardID, into: &block, at: Layout.boardID)
        RecordBytes.put(loadAddress, into: &block, at: Layout.loadAddress)
        RecordBytes.put(imageLength, into: &block, at: Layout.imageLength)
        RecordBytes.put(imageSector, into: &block, at: Layout.imageSector)
        RecordBytes.put(keyID, into: &block, at: Layout.keyID)

        let digest = Array(hex: imageSHA256.hex)
        block.replaceSubrange(Layout.sha256 ..< Layout.sha256 + digest.count,
                              with: digest)
        return block
    }

    // MARK: - reading

    /// Read a block the way `den_manifest_read` does, in the same order: size,
    /// magic, format version, slot, then CRC. `expectingSlot` is the slot whose
    /// sector the block came from; a block that names the other slot is refused
    /// rather than trusted, because its image sector would then be a claim about
    /// a slot it does not describe.
    public static func decode(_ block: [UInt8],
                              expectingSlot: BootSlot? = nil) throws -> BootManifestRecord {
        guard block.count == sectorBytes else {
            throw BootManifestRecordRefusal.size(actual: block.count)
        }
        guard Array(block[Layout.magic ..< Layout.magic + 8]) == Array(magic.utf8) else {
            throw BootManifestRecordRefusal.magic
        }

        let version = RecordBytes.u16(block, at: Layout.version)
        guard version == formatVersion else {
            throw BootManifestRecordRefusal.formatVersion(found: version)
        }

        let rawSlot = RecordBytes.u16(block, at: Layout.slot)
        guard let slot = BootSlot(rawValue: rawSlot) else {
            throw BootManifestRecordRefusal.slot(found: rawSlot)
        }
        if let expectingSlot, expectingSlot != slot {
            throw BootManifestRecordRefusal.slot(found: rawSlot)
        }

        let stored = RecordBytes.u32(block, at: Layout.crc)
        let computed = RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: Layout.crc)
        guard stored == computed else {
            throw BootManifestRecordRefusal.checksum(stored: stored, computed: computed)
        }

        let signatureBytes = Array(block[Layout.signature ..< Layout.signature + Ed25519Signature.byteCount])
        guard let signature = Ed25519Signature(signatureBytes) else {
            // Unreachable with the layout above, and still named so a changed
            // constant becomes a refusal and not a crash.
            throw BootManifestRecordRefusal.signature
        }

        return BootManifestRecord(slot: slot,
                                  boardID: RecordBytes.u32(block, at: Layout.boardID),
                                  loadAddress: RecordBytes.u32(block, at: Layout.loadAddress),
                                  imageLength: RecordBytes.u32(block, at: Layout.imageLength),
                                  imageSector: RecordBytes.u64(block, at: Layout.imageSector),
                                  keyID: RecordBytes.u16(block, at: Layout.keyID),
                                  imageSHA256: RecordBytes.hash(block, at: Layout.sha256),
                                  signature: signature)
    }

    /// The fixed offsets, mirroring `den_records.c`'s defines one for one.
    private enum Layout {
        static let magic = 0
        static let version = 8
        static let slot = 10
        static let boardID = 12
        static let loadAddress = 16
        static let imageLength = 20
        static let imageSector = 24
        static let keyID = 32
        static let sha256 = 36
        static let signature = 68
        static let crc = 508
    }
}

/// Why a block is not a `den_manifest` record this build can read.
public enum BootManifestRecordRefusal: Error, Equatable, Sendable {
    /// Not 512 bytes.
    case size(actual: Int)

    /// The first eight bytes are not `DENPMANI`.
    case magic

    /// The format version is not 1. A newer record format is refused before any
    /// field is believed, exactly as `den_manifest_read` refuses it.
    case formatVersion(found: UInt16)

    /// The slot field is not 0 or 1, or it names the other slot than the one the
    /// caller read the block from.
    case slot(found: UInt16)

    /// The stored CRC is not the CRC of the block with its own field zeroed.
    case checksum(stored: UInt32, computed: UInt32)

    /// The signature field did not yield 64 bytes. Unreachable with the fixed
    /// layout; named so a layout mistake is a refusal.
    case signature
}
