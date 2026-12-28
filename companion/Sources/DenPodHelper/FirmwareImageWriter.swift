// DenPod helper — write a boot-partition `.part` image without corrupting
// the disk around it (§9.6).
//
// `install-firmware` used to be one `dd` at sector 0x4000. That is correct
// only for a `records`-origin image, and only when nothing around the record
// area matters. A `partition`-origin image (the default `den_fw_pack.py`
// output) carries the whole boot partition from sector 0 — MBR prefix
// included — and `dd`-ing it at 0x4000 would stamp a second, wrong partition
// table over the record area. This writer instead:
//
//   * inspects the `.part` first — either origin — and proves the slot-0
//     manifest (magic, CRC-32C, image length, full payload SHA-256) before
//     any byte moves;
//   * refuses a write whose sector range would overlap a validated `0xAF`
//     HFS+ or `0xDF` state partition, telling 512-byte and 4 KiB Apple MBR
//     units apart the way `den_storage_probe_mbr` and
//     `tools/install/den_install_lib.py` do (HFS+ signature at
//     candidate-base + 1024, `DNB1` at a state candidate base);
//   * read-modify-writes in 4 KiB blocks at `seekSectors * 512`, so the
//     untouched neighbour sectors sharing the leading and trailing blocks
//     survive byte for byte (the final sector is zero-padded to 512);
//   * `F_FULLFSYNC`s (best effort) and `fsync`s, then reads `DENPBOOT`, the
//     slot-0 `DENPMANI` and the full payload SHA-256 back from the target
//     and throws on any mismatch.
//
// No `DenPodCompanion` import: §7.9 keeps this target self-contained, so the
// record bytes are read field by field here and the CRC is
// `StatePartitionPatch.crc32c`, the helper's own implementation.

import CryptoKit
import Darwin
import Foundation

/// Why a firmware image write was refused.
public enum FirmwareImageWriterError: Error, Equatable, Sendable, LocalizedError {
    case unreadable(String)
    case badMagic(String)
    case tooShort(String)
    case manifestMagic
    case manifestVersion(found: UInt16)
    case manifestSlot(found: UInt16)
    case manifestChecksum(stored: UInt32, computed: UInt32)
    case unsignedManifest
    case manifestKeyID(found: UInt16, expected: UInt16)
    case invalidManifestSignature
    case invalidReleasePublicKey
    case imageLength(value: UInt32)
    case truncatedPayload(expectedBytes: UInt64, actualBytes: UInt64)
    case invalidPartLength(expectedBytes: UInt64, actualBytes: UInt64)
    case payloadDigestMismatch(expected: String, actual: String)
    case mbrOverlap(detail: String)
    case ambiguousMBR
    case readBackMismatch(detail: String)
    case ioFailure(String)

    public var errorDescription: String? {
        switch self {
        case .unreadable(let path):
            return "the firmware image could not be read: \(path)"
        case .badMagic(let detail):
            return detail
        case .tooShort(let detail):
            return detail
        case .manifestMagic:
            return "slot 0 manifest does not begin with DENPMANI"
        case .manifestVersion(let found):
            return "slot 0 manifest format version \(found), expected 1"
        case .manifestSlot(let found):
            return "slot 0 manifest names slot \(found), expected 0"
        case .manifestChecksum(let stored, let computed):
            return "slot 0 manifest CRC-32C mismatch (stored "
                + String(format: "0x%08X", stored) + ", computed "
                + String(format: "0x%08X", computed) + ")"
        case .unsignedManifest:
            return "slot 0 manifest signature (bytes 68..<132) is all-zero: "
                + "unsigned firmware images are refused"
        case .manifestKeyID(let found, let expected):
            return "slot 0 manifest key id " + String(format: "0x%04X", found)
                + ", expected release key " + String(format: "0x%04X", expected)
        case .invalidManifestSignature:
            return "slot 0 manifest Ed25519 signature is invalid for the release public key"
        case .invalidReleasePublicKey:
            return "the release Ed25519 public key is invalid; firmware installation is refused"
        case .imageLength(let value):
            return "firmware image length \(value) is outside 1…8,388,608 bytes"
        case .truncatedPayload(let expectedBytes, let actualBytes):
            return "firmware image is truncated: \(actualBytes) payload bytes present, "
                + "\(expectedBytes) required by the manifest"
        case .invalidPartLength(let expected, let actual):
            return "firmware part length \(actual) does not equal the authenticated "
                + "\(expected) bytes (fixed records plus sector-padded payload); "
                + "missing or trailing bytes are refused"
        case .payloadDigestMismatch(let expected, let actual):
            return "firmware payload SHA-256 \(actual) does not match the manifest digest \(expected)"
        case .mbrOverlap(let detail):
            return detail
        case .ambiguousMBR:
            return "refusing to write: the MBR validates under both the 512-byte and "
                + "the 4 KiB readings, so the partition the write would overlap "
                + "cannot be told apart"
        case .readBackMismatch(let detail):
            return detail
        case .ioFailure(let detail):
            return detail
        }
    }
}

/// A `.part` image proved ready to write: where its record area starts in
/// the file, and what its slot-0 manifest claims.
public struct InspectedPart: Equatable, Sendable {
    public enum Origin: String, Equatable, Sendable {
        /// `DENPBOOT` at file offset 0 (`--part-origin records`): the writer
        /// seeks to the record area itself.
        case records
        /// `DENPBOOT` at `0x4000 * 512` (`--part-origin partition`): the
        /// prefix before the record area is skipped, never written.
        case partition
    }

    public let origin: Origin
    /// The file offset of the `DENPBOOT` header sector (0 or `0x4000 * 512`).
    public let baseOffset: UInt64
    public let fileSize: UInt64
    public let boardID: UInt32
    public let loadAddress: UInt32
    public let imageLength: UInt32
    public let imageSector: UInt64
    public let keyID: UInt16
    public let imageSHA256: String
    /// The file offset of the payload the manifest describes.
    public let payloadFileOffset: UInt64
    /// Bytes from the record area to end of file — what the write moves.
    public let residentBytes: UInt64
    /// `residentBytes` rounded up to whole 512-byte sectors.
    public let writeSectors: UInt64
}

public enum FirmwareImageWriter {

    public static let sectorBytes: UInt64 = 512
    public static let recordsSector: UInt64 = 0x4000
    public static let payloadSectorInRecords: UInt64 = 256
    public static let maximumImageBytes: UInt32 = 0x0080_0000

    // keys/release/den_boot_key.h and den_boot_key.c: the one public key the
    // release bootloader accepts. The private half never enters this target.
    static let releaseKeyID: UInt16 = 0x3584
    static let releasePublicKeyBytes: [UInt8] = [
        0x8C, 0x78, 0xC7, 0x58, 0x5A, 0x2A, 0x33, 0x22,
        0x49, 0xAB, 0x71, 0x9B, 0x31, 0xE0, 0x27, 0xEB,
        0xBA, 0x05, 0xFA, 0xF1, 0x50, 0xF0, 0x07, 0x1B,
        0xE4, 0x6E, 0xD5, 0xD2, 0xB5, 0x82, 0x52, 0x3C,
    ]

    private enum InspectionPolicy: Equatable {
        case structureOnly
        case release
    }

    // MARK: - inspection

    /// Prove a `.part`/`.img` image before anything is written.
    ///
    /// Accepts a records-origin image (`DENPBOOT` at offset 0) or a
    /// partition-origin image (`DENPBOOT` at `0x4000 * 512`, whose prefix is
    /// skipped so the MBR and Apple bootloader area are never written).
    /// Validates the slot-0 `DENPMANI` header and its CRC-32C, the image
    /// length bound, and the full payload SHA-256 against the manifest.
    /// Raw writes add release-key validation automatically; a caller performing
    /// its own raw install must use `validateReleaseManifest(at:)` as well.
    public static func inspectPartImage(at path: String) throws -> InspectedPart {
        try inspectPartImage(at: path, policy: .structureOnly)
    }

    /// Apply every structural check plus the release bootloader's key ID and
    /// Ed25519 signature checks. This reads only the image, never a target.
    @discardableResult
    public static func validateReleaseManifest(at path: String) throws -> InspectedPart {
        try inspectPartImage(at: path, policy: .release)
    }

    /// The write path's policy selector is internal so tests can prove the
    /// `/dev/` gate using a fixture path without opening a real device.
    static func inspectPartImageForWrite(at path: String,
                                         targetPath: String,
                                         sourceHandle: FileHandle? = nil) throws -> InspectedPart {
        try inspectPartImage(
            at: path,
            policy: targetPath.hasPrefix("/dev/") ? .release : .structureOnly,
            sourceHandle: sourceHandle)
    }

    private static func inspectPartImage(at path: String,
                                         policy: InspectionPolicy,
                                         sourceHandle: FileHandle? = nil) throws -> InspectedPart {
        let handle: FileHandle
        if let sourceHandle {
            handle = sourceHandle
        } else {
            do {
                handle = try FileHandle(forReadingFrom: URL(fileURLWithPath: path))
            } catch {
                throw FirmwareImageWriterError.unreadable(path)
            }
        }
        defer {
            if sourceHandle == nil { try? handle.close() }
        }

        let fileSize = try handle.seekToEnd()

        func bytes(at offset: UInt64, count: Int) throws -> [UInt8] {
            try handle.seek(toOffset: offset)
            guard let data = try handle.read(upToCount: count) else { return [] }
            return [UInt8](data)
        }

        let denpboot = Array("DENPBOOT".utf8)
        let partitionBase = recordsSector * sectorBytes
        let baseOffset: UInt64
        let origin: InspectedPart.Origin
        if fileSize >= 8, try bytes(at: 0, count: 8) == denpboot {
            baseOffset = 0
            origin = .records
        } else if fileSize >= partitionBase + 8,
                  (try? bytes(at: partitionBase, count: 8)) == denpboot {
            baseOffset = partitionBase
            origin = .partition
        } else {
            throw FirmwareImageWriterError.badMagic(
                "\(path) does not begin with DENPBOOT at offset 0 or at the "
                + "record area (sector 0x4000)")
        }

        let manifestOffset = baseOffset + sectorBytes
        guard fileSize >= manifestOffset + sectorBytes else {
            throw FirmwareImageWriterError.tooShort(
                "\(path) is too short to hold a slot 0 manifest record")
        }
        let manifest = try bytes(at: manifestOffset, count: 512)
        guard Array(manifest[0..<8]) == Array("DENPMANI".utf8) else {
            throw FirmwareImageWriterError.manifestMagic
        }
        let version = u16(manifest, at: 8)
        guard version == 1 else {
            throw FirmwareImageWriterError.manifestVersion(found: version)
        }
        let slot = u16(manifest, at: 10)
        guard slot == 0 else {
            throw FirmwareImageWriterError.manifestSlot(found: slot)
        }
        // An unsigned image carries an all-zero signature field (bytes
        // 68..<132). Refuse it here, before any sector is written and even
        // if its CRC has been resealed over the zeroed field.
        guard manifest[68..<132].contains(where: { $0 != 0 }) else {
            throw FirmwareImageWriterError.unsignedManifest
        }
        let storedCRC = u32(manifest, at: 508)
        var zeroed = manifest
        zeroed[508] = 0
        zeroed[509] = 0
        zeroed[510] = 0
        zeroed[511] = 0
        let computedCRC = StatePartitionPatch.crc32c(zeroed)
        guard storedCRC == computedCRC else {
            throw FirmwareImageWriterError.manifestChecksum(stored: storedCRC,
                                                            computed: computedCRC)
        }

        let keyID = u16(manifest, at: 32)
        if policy == .release {
            guard keyID == releaseKeyID else {
                throw FirmwareImageWriterError.manifestKeyID(
                    found: keyID, expected: releaseKeyID)
            }
        }

        let imageLength = u32(manifest, at: 20)
        guard imageLength >= 1, imageLength <= maximumImageBytes else {
            throw FirmwareImageWriterError.imageLength(value: imageLength)
        }

        let payloadOffset = baseOffset + payloadSectorInRecords * sectorBytes
        guard fileSize >= payloadOffset + UInt64(imageLength) else {
            throw FirmwareImageWriterError.truncatedPayload(
                expectedBytes: UInt64(imageLength),
                actualBytes: fileSize > payloadOffset ? fileSize - payloadOffset : 0)
        }
        let resident = payloadSectorInRecords * sectorBytes
            + alignUp(UInt64(imageLength), to: sectorBytes)
        let expectedFileSize = baseOffset + resident
        guard fileSize == expectedFileSize else {
            throw FirmwareImageWriterError.invalidPartLength(
                expectedBytes: expectedFileSize, actualBytes: fileSize)
        }
        let expectedHex = manifest[36..<68].map { String(format: "%02x", $0) }.joined()
        let actualHex = try hashPayload(at: payloadOffset, length: UInt64(imageLength),
                                        in: handle)
        guard actualHex == expectedHex else {
            throw FirmwareImageWriterError.payloadDigestMismatch(expected: expectedHex,
                                                                 actual: actualHex)
        }

        if policy == .release {
            try validateManifestSignature(
                manifest,
                verificationKey: makeReleaseVerificationKey(),
                expectedKeyID: releaseKeyID)
        }

        return InspectedPart(
            origin: origin,
            baseOffset: baseOffset,
            fileSize: fileSize,
            boardID: u32(manifest, at: 12),
            loadAddress: u32(manifest, at: 16),
            imageLength: imageLength,
            imageSector: u64(manifest, at: 24),
            keyID: keyID,
            imageSHA256: expectedHex,
            payloadFileOffset: payloadOffset,
            residentBytes: resident,
            writeSectors: (resident + sectorBytes - 1) / sectorBytes)
    }

    // MARK: - device sizing

    /// `DKIOCGETBLOCKSIZE` on macOS: block size (bytes) of a disk.
    private static let dkIOCGetBlockSize: UInt = 0x4004_6418
    /// `DKIOCGETBLOCKCOUNT` on macOS: block count of a disk.
    private static let dkIOCGetBlockCount: UInt = 0x4008_6419

    /// The exact byte count of the file or device behind `fd`.
    ///
    /// A macOS block/character device (`/dev/diskN`, `/dev/rdiskN`) reports
    /// `st_size == 0` and `seekToEnd()` is unreliable (typically 0), so a
    /// size taken from either would silently skip the MBR overlap check.
    /// For such a device the size is `blockSize * blockCount` from
    /// `DKIOCGETBLOCKSIZE`/`DKIOCGETBLOCKCOUNT`, and any failure to obtain
    /// a non-zero total is refused — never a fail-open guess. A regular
    /// file (unit-test fixtures) is sized by `st_size`, refusing 0.
    public static func targetByteCount(forPath path: String,
                                       atFileDescriptor fd: Int32) throws -> UInt64 {
        guard fd >= 0 else {
            throw FirmwareImageWriterError.ioFailure(
                "refusing to size \(path): invalid file descriptor \(fd)")
        }
        var st = stat()
        guard fstat(fd, &st) == 0 else {
            throw FirmwareImageWriterError.ioFailure(
                "refusing to size \(path): fstat failed (errno \(errno))")
        }
        // `S_ISCHR`/`S_ISBLK` are function-like C macros unavailable to
        // Swift; comparing `st_mode & S_IFMT` is their exact spelling.
        let kind = st.st_mode & S_IFMT
        if kind == S_IFCHR || kind == S_IFBLK {
            var blockSize: UInt32 = 0
            let sizeKR = withUnsafeMutablePointer(to: &blockSize) { pointer in
                ioctl(fd, dkIOCGetBlockSize, pointer)
            }
            guard sizeKR == 0 else {
                throw FirmwareImageWriterError.ioFailure(
                    "refusing to size device \(path): DKIOCGETBLOCKSIZE failed "
                    + "(errno \(errno))")
            }
            var blockCount: UInt64 = 0
            let countKR = withUnsafeMutablePointer(to: &blockCount) { pointer in
                ioctl(fd, dkIOCGetBlockCount, pointer)
            }
            guard countKR == 0 else {
                throw FirmwareImageWriterError.ioFailure(
                    "refusing to size device \(path): DKIOCGETBLOCKCOUNT failed "
                    + "(errno \(errno))")
            }
            guard blockSize > 0, blockCount > 0 else {
                throw FirmwareImageWriterError.ioFailure(
                    "refusing to size device \(path): block size \(blockSize), "
                    + "block count \(blockCount)")
            }
            let (total, overflow) = UInt64(blockSize)
                .multipliedReportingOverflow(by: blockCount)
            guard !overflow, total > 0 else {
                throw FirmwareImageWriterError.ioFailure(
                    "refusing to size device \(path): \(blockSize) * \(blockCount) "
                    + "is not a usable byte count")
            }
            return total
        }
        if kind == S_IFREG {
            guard st.st_size > 0 else {
                throw FirmwareImageWriterError.ioFailure(
                    "refusing to size \(path): regular file is empty (0 bytes)")
            }
            return UInt64(st.st_size)
        }
        throw FirmwareImageWriterError.ioFailure(
            "refusing to size \(path): neither a regular file nor a "
            + "block/character device (mode \(String(kind, radix: 8)))")
    }

    // MARK: - the MBR overlap check

    /// The full 512-byte MBR through an already-open target, or a thrown
    /// refusal (CC10). The overlap check must never fail open: a short or
    /// failed sector-0 read means the partition layout is unknown, and a
    /// write that proceeds on an unknown layout can land on a live
    /// partition. A target smaller than 512 bytes never reaches this — it
    /// cannot hold an MBR — and returns before the read. Internal so the
    /// security tests can feed a short read without fault injection.
    static func readMBR(handle: FileHandle, targetPath: String) throws -> [UInt8] {
        try handle.seek(toOffset: 0)
        guard let data = try handle.read(upToCount: 512), data.count == 512 else {
            throw FirmwareImageWriterError.ioFailure(
                "could not read the full 512-byte MBR from \(targetPath); "
                + "refusing to write without the partition-overlap check")
        }
        return [UInt8](data)
    }

    /// Refuse a write that would land on a validated `0xAF` HFS+ or `0xDF`
    /// state partition.
    ///
    /// Sector 0 is read when it is an MBR (`55 AA` at 510). Its entries are
    /// read in one unit — 512-byte sectors or Apple's 4 KiB blocks — chosen
    /// the way the firmware probe chooses: an HFS+ entry validates when
    /// `H+`/`HX` sits at candidate-base + 1024, a state entry when `DNB1`
    /// sits at its candidate base. Both readings validating is ambiguous
    /// and refused; neither validating falls back to the file-size fit
    /// test, then to the Apple 4 KiB reading. The write range
    /// `[seekSectors, seekSectors + writeSectors)` (512-byte sectors) must
    /// not overlap any `0xAF`/`0xDF` entry under the chosen unit.
    public static func checkMBROverlap(in targetURL: URL,
                                       seekSectors: UInt64,
                                       writeSectors: UInt64) throws {
        guard writeSectors > 0 else { return }

        let handle: FileHandle
        do {
            handle = try FileHandle(forReadingFrom: targetURL)
        } catch {
            throw FirmwareImageWriterError.ioFailure(
                "could not open \(targetURL.path) to check its MBR: "
                + error.localizedDescription)
        }
        defer { try? handle.close() }

        // Never fail open on a device size: `/dev/rdiskN` reports
        // `seekToEnd() == 0`, which used to skip this check entirely.
        // `targetByteCount` sizes a device by ioctl (and refuses if it
        // cannot), a regular file by `st_size`.
        let deviceSize = try targetByteCount(forPath: targetURL.path,
                                             atFileDescriptor: handle.fileDescriptor)
        guard deviceSize >= 512 else { return }
        let mbr = try readMBR(handle: handle, targetPath: targetURL.path)
        guard mbr[510] == 0x55, mbr[511] == 0xAA else { return }

        struct Entry { let type: UInt8; let start: UInt64; let count: UInt64 }
        var candidates: [Entry] = []
        for index in 0..<4 {
            let at = 446 + index * 16
            let type = mbr[at + 4]
            let start = UInt64(u32(mbr, at: at + 8))
            let count = UInt64(u32(mbr, at: at + 12))
            guard type != 0, start > 0, count > 0 else { continue }
            candidates.append(Entry(type: type, start: start, count: count))
        }
        guard !candidates.isEmpty else { return }

        func signature(at offset: UInt64, count: Int) -> [UInt8] {
            // Read through the same descriptor the MBR came from (CC10):
            // re-opening the path for every probe would allow a replacement
            // between the overlap check's reads.
            do {
                try handle.seek(toOffset: offset)
                guard let data = try handle.read(upToCount: count) else { return [] }
                return [UInt8](data)
            } catch {
                return []
            }
        }

        func validates(_ entry: Entry, unitBytes: UInt64) -> Bool {
            let base = entry.start * unitBytes
            if entry.type == 0xAF {
                let sig = signature(at: base + 1024, count: 2)
                return sig == Array("H+".utf8) || sig == Array("HX".utf8)
            }
            if entry.type == 0xDF {
                return signature(at: base, count: 4) == Array("DNB1".utf8)
            }
            return false
        }

        let valid512 = candidates.contains { validates($0, unitBytes: 512) }
        let valid4096 = candidates.contains { validates($0, unitBytes: 4096) }

        // A validated signature selects one reading. Without one, guessing a
        // default can move a partition away from the write; check both instead.
        let unitChoices: [UInt64]
        if valid512 && valid4096 {
            throw FirmwareImageWriterError.ambiguousMBR
        } else if valid512 {
            unitChoices = [512]
        } else if valid4096 {
            unitChoices = [4096]
        } else {
            unitChoices = [512, 4096]
        }

        let writeStart = seekSectors
        let writeEnd = seekSectors + writeSectors
        guard writeEnd >= writeStart else {
            throw FirmwareImageWriterError.mbrOverlap(
                detail: "refusing to write: sector range \(seekSectors)+\(writeSectors) overflows")
        }
        for unitBytes in unitChoices {
            let sectorsPerUnit = unitBytes / sectorBytes
            for entry in candidates {
                let partStart = entry.start * sectorsPerUnit
                let partEnd = (entry.start + entry.count) * sectorsPerUnit
                if writeStart < partEnd && partStart < writeEnd {
                    let kind: String
                    switch entry.type {
                    case 0xAF: kind = "HFS+ (0xAF)"
                    case 0xDF: kind = "DENSTATE (0xDF)"
                    default: kind = String(format: "type 0x%02X", entry.type)
                    }
                    throw FirmwareImageWriterError.mbrOverlap(
                        detail: "refusing to write sectors \(writeStart)..<\(writeEnd): "
                            + "the range overlaps the \(kind) partition at sector "
                            + "\(partStart) (MBR word \(entry.start) in "
                            + "\(unitBytes)-byte units)")
                }
            }
        }
    }

    // MARK: - the aligned write

    /// Write an inspected `.part` image to `targetPath` at
    /// `seekSectors * 512`, 4 KiB-block aligned, and prove it landed.
    ///
    /// A partition-origin image's prefix (everything before the record
    /// area) is skipped, so the target's MBR and Apple bootloader area are
    /// never written. Neighbour sectors sharing the leading and trailing
    /// 4 KiB blocks are preserved; the final sector is zero-padded. The
    /// write is verified by reading `DENPBOOT`, slot 0 `DENPMANI` and the
    /// full payload SHA-256 back from the target.
    @discardableResult
    public static func writeAlignedAndVerify(partPath: String,
                                             targetPath: String,
                                             seekSectors: UInt64,
                                             blockSize: Int = 4096) throws -> String {
        guard blockSize > 0 else {
            throw FirmwareImageWriterError.ioFailure("block size must be positive")
        }
        // One source descriptor is shared by inspection, writing and read-back.
        // Re-opening the path would allow a replacement between those steps.
        let sourceHandle: FileHandle
        do {
            sourceHandle = try FileHandle(forReadingFrom: URL(fileURLWithPath: partPath))
        } catch {
            throw FirmwareImageWriterError.ioFailure(
                "could not open \(partPath) for reading: \(error.localizedDescription)")
        }
        defer { try? sourceHandle.close() }

        // Refuse an incompatible or wrongly signed image before the target is
        // opened. Regular files retain structural inspection for synthetic
        // fixtures; every raw /dev/ target requires the release signature.
        let inspected = try inspectPartImageForWrite(at: partPath,
                                                     targetPath: targetPath,
                                                     sourceHandle: sourceHandle)
        try checkMBROverlap(in: URL(fileURLWithPath: targetPath),
                            seekSectors: seekSectors,
                            writeSectors: inspected.writeSectors)

        let destinationOffset = seekSectors * sectorBytes
        let sourceLength = inspected.residentBytes
        let paddedLength = alignUp(sourceLength, to: sectorBytes)
        let block = UInt64(blockSize)
        let firstBlock = (destinationOffset / block) * block
        let lastEnd = alignUp(destinationOffset + paddedLength, to: block)

        let targetURL = URL(fileURLWithPath: targetPath)
        let targetHandle: FileHandle
        do {
            targetHandle = try FileHandle(forUpdating: targetURL)
        } catch {
            throw FirmwareImageWriterError.ioFailure(
                "could not open \(targetPath) for writing: \(error.localizedDescription)")
        }
        defer { try? targetHandle.close() }

        // A raw repair replaces BOTH boot-state copies. Keep a confirmed
        // fallback even if only the older copy knows about it. Read the
        // aligned prefix before the first write, including for 4K media.
        let prefixSize = Int(alignUp(destinationOffset - firstBlock + 5 * sectorBytes, to: block))
        try targetHandle.seek(toOffset: firstBlock)
        let prefix = [UInt8](try targetHandle.read(upToCount: prefixSize) ?? Data())
        if targetPath.hasPrefix("/dev/") && prefix.count != prefixSize {
            throw FirmwareImageWriterError.ioFailure("Cannot read both boot records. Repair stopped.")
        }
        let base = Int(destinationOffset - firstBlock)
        for copy in 3...4 {
            let start = base + copy * Int(sectorBytes)
            guard prefix.count >= start + 512,
                  prefix[start..<(start + 8)].elementsEqual("DENPSTAT".utf8) else { continue }
            var record = Array(prefix[start..<(start + 512)])
            let stored = u32(record, at: 508)
            record.replaceSubrange(508..<512, with: [0, 0, 0, 0])
            guard StatePartitionPatch.crc32c(record) == stored, u16(record, at: 8) == 1 else {
                throw FirmwareImageWriterError.ioFailure("Ambiguous boot record. Repair stopped.")
            }
            if u16(record, at: 20) == 2 || u16(record, at: 22) == 2 {
                throw FirmwareImageWriterError.ioFailure(
                    "A confirmed firmware slot would be lost. Use a .denpod update in Sync Mode.")
            }
        }

        var blockStart = firstBlock
        while blockStart < lastEnd {
            // Read the current block, zero-padded past end of file, then
            // overlay the slice of the image that falls inside it.
            try targetHandle.seek(toOffset: blockStart)
            var current = [UInt8](repeating: 0, count: blockSize)
            var readCount = 0
            while readCount < blockSize {
                guard let chunk = try targetHandle.read(
                    upToCount: blockSize - readCount), !chunk.isEmpty else { break }
                current.replaceSubrange(readCount..<(readCount + chunk.count),
                                        with: [UInt8](chunk))
                readCount += chunk.count
            }
            if targetPath.hasPrefix("/dev/"), readCount != blockSize {
                throw FirmwareImageWriterError.ioFailure(
                    "short read from \(targetPath) at byte \(blockStart): "
                    + "\(readCount) of \(blockSize) bytes; refusing to zero-fill a raw write")
            }

            let overlapStart = max(blockStart, destinationOffset)
            let overlapEnd = min(blockStart + block, destinationOffset + paddedLength)
            if overlapStart < overlapEnd {
                let sourceOffset = inspected.baseOffset + (overlapStart - destinationOffset)
                let length = Int(overlapEnd - overlapStart)
                try sourceHandle.seek(toOffset: sourceOffset)
                guard let slice = try sourceHandle.read(upToCount: length),
                      slice.count == length else {
                    throw FirmwareImageWriterError.ioFailure(
                        "short read from \(partPath) at byte \(sourceOffset): "
                        + "\(length) bytes required")
                }
                let bytes = [UInt8](slice)
                let at = Int(overlapStart - blockStart)
                current.replaceSubrange(at..<(at + bytes.count), with: bytes)
                // Bytes in the zero-padded final sector beyond the source
                // length are written as zeros.
                let sourceEnd = destinationOffset + sourceLength
                if overlapEnd > sourceEnd {
                    let padStart = Int(max(overlapStart, sourceEnd) - blockStart)
                    let padEnd = Int(overlapEnd - blockStart)
                    for i in padStart..<padEnd { current[i] = 0 }
                }
            }

            try targetHandle.seek(toOffset: blockStart)
            try targetHandle.write(contentsOf: Data(current))
            blockStart += block
        }

        _ = fcntl(targetHandle.fileDescriptor, F_FULLFSYNC)
        try? targetHandle.synchronize()

        return try verifyWrittenImage(partPath: partPath,
                                      targetPath: targetPath,
                                      seekSectors: seekSectors,
                                      sourceHandle: sourceHandle,
                                      targetHandle: targetHandle)
    }

    /// Read the complete authenticated resident image back from a written
    /// target and throw on any mismatch. Returns the proof sentence.
    @discardableResult
    public static func verifyWrittenImage(partPath: String,
                                          targetPath: String,
                                          seekSectors: UInt64) throws -> String {
        try verifyWrittenImage(partPath: partPath,
                               targetPath: targetPath,
                               seekSectors: seekSectors,
                               sourceHandle: nil,
                               targetHandle: nil)
    }

    @discardableResult
    static func verifyWrittenImage(partPath: String,
                                   targetPath: String,
                                   seekSectors: UInt64,
                                   sourceHandle: FileHandle?,
                                   targetHandle: FileHandle?) throws -> String {
        let inspected = try inspectPartImage(
            at: partPath, policy: .structureOnly, sourceHandle: sourceHandle)
        let source: FileHandle
        if let sourceHandle {
            source = sourceHandle
        } else {
            do {
                source = try FileHandle(forReadingFrom: URL(fileURLWithPath: partPath))
            } catch {
                throw FirmwareImageWriterError.ioFailure(
                    "could not open \(partPath) for read-back: \(error.localizedDescription)")
            }
        }
        defer {
            if sourceHandle == nil { try? source.close() }
        }

        let destinationOffset = seekSectors * sectorBytes
        let handle: FileHandle
        if let targetHandle {
            handle = targetHandle
        } else {
            do {
                handle = try FileHandle(forReadingFrom: URL(fileURLWithPath: targetPath))
            } catch {
                throw FirmwareImageWriterError.ioFailure(
                    "could not open \(targetPath) for read-back: \(error.localizedDescription)")
            }
        }
        defer {
            if targetHandle == nil { try? handle.close() }
        }

        func readBack(at offset: UInt64, count: Int) throws -> [UInt8] {
            try handle.seek(toOffset: offset)
            guard let data = try handle.read(upToCount: count) else { return [] }
            return [UInt8](data)
        }

        let bootMagic = try readBack(at: destinationOffset, count: 8)
        guard bootMagic == Array("DENPBOOT".utf8) else {
            throw FirmwareImageWriterError.readBackMismatch(
                detail: "read-back at sector \(seekSectors) is not DENPBOOT: "
                    + "the write did not land where the bootloader reads it")
        }
        let manifestMagic = try readBack(at: destinationOffset + sectorBytes, count: 8)
        guard manifestMagic == Array("DENPMANI".utf8) else {
            throw FirmwareImageWriterError.readBackMismatch(
                detail: "read-back at sector \(seekSectors + 1) is not slot 0 DENPMANI")
        }

        let payloadOffset = destinationOffset + payloadSectorInRecords * sectorBytes
        let actualHex = try hashPayload(at: payloadOffset,
                                        length: UInt64(inspected.imageLength),
                                        in: handle)
        guard actualHex == inspected.imageSHA256 else {
            throw FirmwareImageWriterError.readBackMismatch(
                detail: "read-back payload SHA-256 \(actualHex) does not match "
                    + "the manifest digest \(inspected.imageSHA256)")
        }

        // Magic and payload hashes alone leave state records and padding
        // unchecked. Compare every authenticated resident byte as well.
        var compared: UInt64 = 0
        while compared < inspected.residentBytes {
            let count = Int(min(UInt64(64 * 1024), inspected.residentBytes - compared))
            try source.seek(toOffset: inspected.baseOffset + compared)
            guard let expectedData = try source.read(upToCount: count),
                  expectedData.count == count else {
                throw FirmwareImageWriterError.ioFailure(
                    "short source read during full verification at byte \(compared)")
            }
            let expected = [UInt8](expectedData)
            let actual = try readBack(at: destinationOffset + compared, count: count)
            guard actual.count == count else {
                throw FirmwareImageWriterError.readBackMismatch(
                    detail: "short target read during full verification at byte \(compared)")
            }
            if expected != actual {
                var mismatch = 0
                for index in expected.indices where expected[index] != actual[index] {
                    mismatch = index
                    break
                }
                throw FirmwareImageWriterError.readBackMismatch(
                    detail: "full read-back differs at resident byte \(compared + UInt64(mismatch))")
            }
            compared += UInt64(count)
        }

        return "wrote \(inspected.residentBytes) bytes from \(partPath) "
            + "(\(inspected.origin.rawValue)-origin) to \(targetPath) at sector "
            + "\(seekSectors); verified the full resident read-back, DENPBOOT, "
            + "slot 0 DENPMANI and payload SHA-256 \(actualHex.prefix(12))…"
    }

    // MARK: - field helpers

    private static func makeReleaseVerificationKey() throws -> Curve25519.Signing.PublicKey {
        do {
            return try Curve25519.Signing.PublicKey(
                rawRepresentation: Data(releasePublicKeyBytes))
        } catch {
            throw FirmwareImageWriterError.invalidReleasePublicKey
        }
    }

    /// Check the key label and verify Ed25519 over the wire manifest with only
    /// its signature and CRC fields zeroed, as `den_fw_pack.py` signs it.
    /// Internal so tests can exercise the primitive with their own keypair;
    /// the raw-write path always supplies the compiled-in release key above.
    static func validateManifestSignature(
        _ manifest: [UInt8],
        verificationKey: Curve25519.Signing.PublicKey,
        expectedKeyID: UInt16) throws {
        guard manifest.count == 512 else {
            throw FirmwareImageWriterError.tooShort(
                "slot 0 manifest must be exactly 512 bytes, found \(manifest.count)")
        }
        let foundKeyID = u16(manifest, at: 32)
        guard foundKeyID == expectedKeyID else {
            throw FirmwareImageWriterError.manifestKeyID(
                found: foundKeyID, expected: expectedKeyID)
        }
        guard manifest[68..<132].contains(where: { $0 != 0 }) else {
            throw FirmwareImageWriterError.unsignedManifest
        }

        var signingBytes = manifest
        signingBytes.replaceSubrange(68..<132,
                                     with: [UInt8](repeating: 0, count: 64))
        signingBytes.replaceSubrange(508..<512, with: [0, 0, 0, 0])
        let signature = Data(manifest[68..<132])
        guard verificationKey.isValidSignature(signature, for: Data(signingBytes)) else {
            throw FirmwareImageWriterError.invalidManifestSignature
        }
    }

    private static func hashPayload(at offset: UInt64, length: UInt64,
                                    in handle: FileHandle) throws -> String {
        try handle.seek(toOffset: offset)
        var remaining = length
        var hasher = SHA256()
        while remaining > 0 {
            let want = Int(min(UInt64(64 * 1024), remaining))
            guard let chunk = try handle.read(upToCount: want), !chunk.isEmpty else {
                throw FirmwareImageWriterError.truncatedPayload(
                    expectedBytes: length, actualBytes: length - remaining)
            }
            hasher.update(data: chunk)
            remaining -= UInt64(chunk.count)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }

    private static func alignUp(_ value: UInt64, to alignment: UInt64) -> UInt64 {
        guard alignment > 0 else { return value }
        return ((value + alignment - 1) / alignment) * alignment
    }

    private static func u16(_ block: [UInt8], at offset: Int) -> UInt16 {
        UInt16(block[offset]) | (UInt16(block[offset + 1]) << 8)
    }

    private static func u32(_ block: [UInt8], at offset: Int) -> UInt32 {
        UInt32(u16(block, at: offset)) | (UInt32(u16(block, at: offset + 2)) << 16)
    }

    private static func u64(_ block: [UInt8], at offset: Int) -> UInt64 {
        UInt64(u32(block, at: offset)) | (UInt64(u32(block, at: offset + 4)) << 32)
    }
}
