// DenPod companion — the dual-slot `.denpod` update package (Option A/B).
//
// `tools/image/den_fw_pack.py --out-update` writes one file the firmware can
// install over USB Sync Mode without any raw-disk access:
//
//   sector 0   DENPUPD1 envelope header (board/load/length/key + payload SHA-256)
//   sector 1   DENPMANI manifest for slot 0 (image sector 0x4100)
//   sector 2   DENPMANI manifest for slot 1 (image sector 0x8100)
//   byte 1536  the raw firmware payload, exactly as given (no tail padding)
//
// Both manifests describe the same payload; the slot words (and therefore the
// signatures) differ, because §9.6 signatures are slot-specific. The device
// verifies the Ed25519 signature on a slot, hashes the payload, writes its
// inactive A/B slot and reboots — so the companion's job here is narrower and
// stricter: prove the envelope, both manifests and the payload all agree
// before a single byte is staged onto the music volume at
// `.denpod/update.denpod`. A package that fails any check is refused whole;
// there is no "mostly valid" staging.

import CryptoKit
import Darwin
import Foundation

/// Why a `.denpod` file is not a package this companion can stage.
public enum FirmwareUpdatePackageError: Error, Equatable, Sendable, LocalizedError {
    case unreadable(String)
    case tooShort(actual: UInt64)
    case fileSizeMismatch(expected: UInt64, actual: UInt64)
    case badMagic
    case formatVersion(found: UInt16)
    case flags(found: UInt16)
    case reserved(found: UInt16)
    case headerChecksum(stored: UInt32, computed: UInt32)
    case imageLength(value: UInt32)
    case zeroKeyID
    case slotZeroSector(value: UInt64)
    case slotOneSector(value: UInt64)
    case slotDisagreesWithHeader(field: String)
    case zeroSignature(slot: UInt16)
    case slotDecodingFailed(slot: UInt16, reason: String)
    case payloadDigestMismatch(expected: String, actual: String)
    case stagedDigestMismatch(expected: String, actual: String)

    public var errorDescription: String? {
        switch self {
        case .unreadable(let path):
            return "the update package could not be read: \(path)"
        case .tooShort(let actual):
            return "the update package is \(actual) bytes, shorter than its 1,536-byte header"
        case .fileSizeMismatch(let expected, let actual):
            return "the update package is \(actual) bytes, expected exactly \(expected) (1,536 + image length)"
        case .badMagic:
            return "not a DENPUPD1 update package"
        case .formatVersion(let found):
            return "unsupported update-package format version \(found) (expected 1)"
        case .flags(let found):
            return "update-package flags \(found) must be zero"
        case .reserved(let found):
            return "update-package reserved field \(found) must be zero"
        case .headerChecksum(let stored, let computed):
            return "update-package header CRC-32C mismatch (stored "
                + String(format: "0x%08X", stored) + ", computed "
                + String(format: "0x%08X", computed) + ")"
        case .imageLength(let value):
            return "update-package image length \(value) is outside 1…8,388,608 bytes"
        case .zeroKeyID:
            return "update-package key id is zero; a signed package names its key"
        case .slotZeroSector(let value):
            return "slot 0 manifest names image sector \(value), expected 0x4100"
        case .slotOneSector(let value):
            return "slot 1 manifest names image sector \(value), expected 0x8100"
        case .slotDisagreesWithHeader(let field):
            return "a slot manifest disagrees with the DENPUPD1 header on \(field)"
        case .zeroSignature(let slot):
            return "slot \(slot) manifest signature is all zero (unsigned)"
        case .slotDecodingFailed(let slot, let reason):
            return "slot \(slot) manifest could not be decoded: \(reason)"
        case .payloadDigestMismatch(let expected, let actual):
            return "payload SHA-256 \(actual) does not match the package digest \(expected)"
        case .stagedDigestMismatch(let expected, let actual):
            return "staged update SHA-256 \(actual) does not match the source package \(expected)"
        }
    }
}

/// A verified dual-slot update package, as inspected from disk.
public struct FirmwareUpdatePackage: Equatable, Sendable {

    /// The `DENPUPD1` envelope header (sector 0), field by field.
    public struct Header: Equatable, Sendable {
        public let boardID: UInt32
        public let loadAddress: UInt32
        public let imageLength: UInt32
        public let keyID: UInt16
        public let payloadSHA256: ContentHash
    }

    public static let magic = "DENPUPD1"
    public static let headerBytes = 1536
    public static let slotZeroImageSector: UInt64 = 0x4100
    public static let slotOneImageSector: UInt64 = 0x8100

    public let header: Header
    public let slot0: BootManifestRecord
    public let slot1: BootManifestRecord
    public let imageLength: UInt32
    public let payloadSHA256: ContentHash
    public let url: URL
    public let totalBytes: UInt64

    init(header: Header, slot0: BootManifestRecord, slot1: BootManifestRecord,
         url: URL, totalBytes: UInt64) {
        self.header = header
        self.slot0 = slot0
        self.slot1 = slot1
        self.imageLength = header.imageLength
        self.payloadSHA256 = header.payloadSHA256
        self.url = url
        self.totalBytes = totalBytes
    }

    // MARK: - inspection

    /// Read and fully verify a package at `packageURL`.
    ///
    /// Checks, in order: the header sector (magic, format version, flags,
    /// reserved, CRC-32C, image length, non-zero key id, exact file size),
    /// both slot manifests (decoded as their slots, at their canonical image
    /// sectors, agreeing with the header, neither unsigned), and finally the
    /// streamed payload SHA-256 against the digest both manifests name.
    public static func inspect(at packageURL: URL) throws -> FirmwareUpdatePackage {
        let handle: FileHandle
        do {
            handle = try FileHandle(forReadingFrom: packageURL)
        } catch {
            throw FirmwareUpdatePackageError.unreadable(packageURL.path)
        }
        defer { try? handle.close() }

        let fileSize = try handle.seekToEnd()
        guard fileSize >= UInt64(headerBytes) else {
            throw FirmwareUpdatePackageError.tooShort(actual: fileSize)
        }

        func sector(at offset: UInt64) throws -> [UInt8] {
            try handle.seek(toOffset: offset)
            guard let data = try handle.read(upToCount: 512), data.count == 512 else {
                throw FirmwareUpdatePackageError.tooShort(actual: fileSize)
            }
            return [UInt8](data)
        }

        let headerBlock = try sector(at: 0)
        guard Array(headerBlock[0..<8]) == Array(magic.utf8) else {
            throw FirmwareUpdatePackageError.badMagic
        }
        let version = RecordBytes.u16(headerBlock, at: 8)
        guard version == 1 else {
            throw FirmwareUpdatePackageError.formatVersion(found: version)
        }
        let flags = RecordBytes.u16(headerBlock, at: 10)
        guard flags == 0 else {
            throw FirmwareUpdatePackageError.flags(found: flags)
        }
        let boardID = RecordBytes.u32(headerBlock, at: 12)
        let loadAddress = RecordBytes.u32(headerBlock, at: 16)
        let imageLength = RecordBytes.u32(headerBlock, at: 20)
        guard imageLength >= 1, imageLength <= 0x0080_0000 else {
            throw FirmwareUpdatePackageError.imageLength(value: imageLength)
        }
        let keyID = RecordBytes.u16(headerBlock, at: 24)
        guard keyID != 0 else {
            throw FirmwareUpdatePackageError.zeroKeyID
        }
        let reserved = RecordBytes.u16(headerBlock, at: 26)
        guard reserved == 0 else {
            throw FirmwareUpdatePackageError.reserved(found: reserved)
        }
        let payloadSHA256 = RecordBytes.hash(headerBlock, at: 28)
        let storedCRC = RecordBytes.u32(headerBlock, at: 508)
        let computedCRC = RecordCRC32C.checksumWithFieldZeroed(headerBlock, fieldAt: 508)
        guard storedCRC == computedCRC else {
            throw FirmwareUpdatePackageError.headerChecksum(stored: storedCRC,
                                                            computed: computedCRC)
        }
        let expectedSize = UInt64(headerBytes) + UInt64(imageLength)
        guard fileSize == expectedSize else {
            throw FirmwareUpdatePackageError.fileSizeMismatch(expected: expectedSize,
                                                              actual: fileSize)
        }

        let header = Header(boardID: boardID,
                            loadAddress: loadAddress,
                            imageLength: imageLength,
                            keyID: keyID,
                            payloadSHA256: payloadSHA256)

        guard let slot0 = try? BootManifestRecord.decode(
            try sector(at: 512), expectingSlot: .zero) else {
            let reason = slotFailure(at: packageURL, offset: 512, slot: .zero)
            throw FirmwareUpdatePackageError.slotDecodingFailed(slot: 0, reason: reason)
        }
        guard slot0.imageSector == slotZeroImageSector else {
            throw FirmwareUpdatePackageError.slotZeroSector(value: slot0.imageSector)
        }
        guard let slot1 = try? BootManifestRecord.decode(
            try sector(at: 1024), expectingSlot: .one) else {
            let reason = slotFailure(at: packageURL, offset: 1024, slot: .one)
            throw FirmwareUpdatePackageError.slotDecodingFailed(slot: 1, reason: reason)
        }
        guard slot1.imageSector == slotOneImageSector else {
            throw FirmwareUpdatePackageError.slotOneSector(value: slot1.imageSector)
        }

        for (slot, record) in [(slot0.slot, slot0), (slot1.slot, slot1)] {
            guard record.boardID == header.boardID else {
                throw FirmwareUpdatePackageError.slotDisagreesWithHeader(field: "board id")
            }
            guard record.loadAddress == header.loadAddress else {
                throw FirmwareUpdatePackageError.slotDisagreesWithHeader(field: "load address")
            }
            guard record.imageLength == header.imageLength else {
                throw FirmwareUpdatePackageError.slotDisagreesWithHeader(field: "image length")
            }
            guard record.keyID == header.keyID else {
                throw FirmwareUpdatePackageError.slotDisagreesWithHeader(field: "key id")
            }
            guard record.imageSHA256 == header.payloadSHA256 else {
                throw FirmwareUpdatePackageError.slotDisagreesWithHeader(field: "payload SHA-256")
            }
            guard !record.signature.isAllZero else {
                throw FirmwareUpdatePackageError.zeroSignature(slot: slot.rawValue)
            }
        }

        try handle.seek(toOffset: UInt64(headerBytes))
        var remaining = Int(imageLength)
        var hasher = SHA256()
        while remaining > 0 {
            let want = min(64 * 1024, remaining)
            guard let chunk = try handle.read(upToCount: want), !chunk.isEmpty else {
                throw FirmwareUpdatePackageError.payloadDigestMismatch(
                    expected: payloadSHA256.hex, actual: "<truncated>")
            }
            hasher.update(data: chunk)
            remaining -= chunk.count
        }
        let actualHex = hasher.finalize().map { String(format: "%02x", $0) }.joined()
        guard actualHex == payloadSHA256.hex else {
            throw FirmwareUpdatePackageError.payloadDigestMismatch(
                expected: payloadSHA256.hex, actual: actualHex)
        }

        return FirmwareUpdatePackage(header: header,
                                     slot0: slot0,
                                     slot1: slot1,
                                     url: packageURL,
                                     totalBytes: fileSize)
    }

    /// The decode refusal for the slot sector at `offset`, named for the error.
    private static func slotFailure(at packageURL: URL, offset: UInt64,
                                    slot: BootSlot) -> String {
        guard let handle = try? FileHandle(forReadingFrom: packageURL) else {
            return "unreadable"
        }
        defer { try? handle.close() }
        do {
            try handle.seek(toOffset: offset)
            guard let data = try handle.read(upToCount: 512) else { return "unreadable" }
            _ = try BootManifestRecord.decode([UInt8](data), expectingSlot: slot)
            return "invalid record"
        } catch {
            return String(describing: error)
        }
    }

    // MARK: - manifest comparison

    /// Verify a package against a release manifest. Returns nil when valid,
    /// or the refusal sentence otherwise.
    ///
    /// The package is always inspected in full first. A manifest carrying the
    /// all-zero placeholder hash or a zero firmware length (the local
    /// development fallback) skips the manifest comparison entirely: there is
    /// no release digest to hold the package to, and inventing one would
    /// refuse every development package.
    public static func verify(at packageURL: URL,
                              against manifest: UpdateManifest) -> String? {
        let package: FirmwareUpdatePackage
        do {
            package = try inspect(at: packageURL)
        } catch {
            return "The update package could not be verified: "
                + error.localizedDescription
        }

        let expectedHash = manifest.imageSHA256(for: .firmware)
        let expectedLength = manifest.imageLength(for: .firmware)
        if expectedHash.hex == String(repeating: "0", count: 64) || expectedLength == 0 {
            return nil
        }
        guard package.header.boardID == manifest.boardID else {
            return "Refused update package: manifest board \(manifest.boardID), "
                + "package board \(package.header.boardID)."
        }
        guard package.header.loadAddress == manifest.firmware.loadAddress else {
            return "Refused update package: load address "
                + String(format: "0x%08X", package.header.loadAddress)
                + ", release says "
                + String(format: "0x%08X", manifest.firmware.loadAddress) + "."
        }
        guard package.header.keyID == manifest.firmware.keyID else {
            return "Refused update package: key id \(package.header.keyID), "
                + "release says \(manifest.firmware.keyID)."
        }
        guard package.imageLength == expectedLength else {
            return "Refused update package: image length \(package.imageLength) bytes, "
                + "expected \(expectedLength) bytes."
        }
        guard package.payloadSHA256 == expectedHash else {
            return "Refused update package: payload SHA-256 "
                + package.payloadSHA256.hex.prefix(12)
                + "… does not match release " + expectedHash.hex.prefix(12) + "…."
        }
        return nil
    }

    // MARK: - staging (Option A: Sync Mode)

    /// Stage a verified package onto a mounted music volume at
    /// `.denpod/update.denpod`, atomically.
    ///
    /// The source is inspected first, so a bad package writes nothing. The
    /// copy lands at `update.denpod.tmp`, is `fsync`ed, then replaces the
    /// destination atomically and the `.denpod` directory is `fsync`ed; the
    /// staged file is re-hashed and must match the source byte for byte
    /// before this returns. The device then verifies and installs it on the
    /// next boot's Sync Mode pass.
    public static func stage(from packageURL: URL,
                             toVolume mountURL: URL) throws -> StagedUpdate {
        let package = try inspect(at: packageURL)

        // The staging directory is created only through the verified helper:
        // a `.denpod` symlink — or any symlink component between the mount
        // and the directory — is refused before AND after creation, so no
        // package byte is ever staged outside the mounted volume (C2/CC7
        // class). Throws `SafeMountPathError` when the path is unsafe.
        let directory = try SafeMountPath.createVerifiedDirectory(
            mountURL.appendingPathComponent(".denpod", isDirectory: true),
            relativeTo: mountURL)
        let temporary = try SafeMountPath.verifiedFileURL(
            directory.appendingPathComponent("update.denpod.tmp"),
            relativeTo: mountURL)
        let destination = try SafeMountPath.verifiedFileURL(
            directory.appendingPathComponent("update.denpod"),
            relativeTo: mountURL)

        if FileManager.default.fileExists(atPath: temporary.path) {
            try FileManager.default.removeItem(at: temporary)
        }
        try FileManager.default.copyItem(at: packageURL, to: temporary)

        let stagingHandle = try FileHandle(forUpdating: temporary)
        try? stagingHandle.synchronize()
        try? stagingHandle.close()

        if FileManager.default.fileExists(atPath: destination.path) {
            _ = try FileManager.default.replaceItem(
                at: destination, withItemAt: temporary,
                backupItemName: nil, options: [], resultingItemURL: nil)
        } else {
            try FileManager.default.moveItem(at: temporary, to: destination)
        }

        let directoryFD = open(directory.path, O_RDONLY)
        if directoryFD >= 0 {
            _ = fsync(directoryFD)
            _ = close(directoryFD)
        }

        let sourceHash = try hashWholeFile(at: packageURL)
        let stagedHash = try hashWholeFile(at: destination)
        guard stagedHash == sourceHash else {
            throw FirmwareUpdatePackageError.stagedDigestMismatch(
                expected: sourceHash, actual: stagedHash)
        }
        _ = try inspect(at: destination)

        return StagedUpdate(destinationURL: destination,
                            totalBytes: package.totalBytes,
                            payloadSHA256: package.payloadSHA256)
    }

    private static func hashWholeFile(at url: URL) throws -> String {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        var hasher = SHA256()
        while let chunk = try handle.read(upToCount: 64 * 1024), !chunk.isEmpty {
            hasher.update(data: chunk)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
}

/// The result of staging a package onto a volume.
public struct StagedUpdate: Equatable, Sendable {
    public let destinationURL: URL
    public let totalBytes: UInt64
    public let payloadSHA256: ContentHash
}
