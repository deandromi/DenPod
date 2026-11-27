// DenPod companion tests — the update check's fixtures.
//
// One place for the values the update suites share, so every test states the
// release it is about instead of rebuilding the same thirty lines. Nothing here
// touches the repository: temporary files live under the system temporary
// directory and are removed when the test's closure returns.

import Foundation
import CryptoKit
@testable import DenPodCompanion

enum UpdateFixtures {
    static func version(_ major: UInt16 = 0, _ minor: UInt16 = 9, _ patch: UInt16 = 0) -> DenPodVersion {
        DenPodVersion(major: major, minor: minor, patch: patch)
    }

    /// A dummy digest with a known number in it, for fields whose value the test
    /// does not hash anything to get.
    static func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    /// The real SHA-256 of some bytes, computed independently of `ContentHash.of`
    /// so a download test compares two implementations rather than one.
    static func contentHash(of bytes: [UInt8]) -> ContentHash {
        let digest = SHA256.hash(data: Data(bytes))
        return ContentHash(digest.map { String(format: "%02x", $0) }.joined())!
    }

    /// A deterministic 64-byte signature. Not a valid ed25519 signature — the
    /// device is the verifier and it is not on this machine — but a value with
    /// every byte distinct, so a copied field is visible.
    static func ed25519(_ seed: UInt8 = 0x10) -> Ed25519Signature {
        Ed25519Signature((0 ..< 64).map { seed &+ UInt8($0) })!
    }

    static func manifest(
        board: UInt32 = 0x6,
        bootloaderVersion: DenPodVersion = version(),
        bootloaderLength: UInt32 = 120_000,
        bootloaderChecksum: UInt32 = 0xDEAD_BEEF,
        bootloaderHash: ContentHash = hash(1),
        firmwareVersion: DenPodVersion = version(),
        firmwareSlot: BootSlot = .zero,
        loadAddress: UInt32 = 0x2202_0800,
        firmwareLength: UInt32 = 600_000,
        keyID: UInt16 = 7,
        firmwareHash: ContentHash = hash(2),
        firmwareSignature: Ed25519Signature = ed25519()
    ) -> UpdateManifest {
        UpdateManifest(
            boardID: board,
            bootloader: UpdateManifest.BootloaderRelease(
                version: bootloaderVersion,
                imageLength: bootloaderLength,
                appleChecksum: bootloaderChecksum,
                imageSHA256: bootloaderHash),
            firmware: UpdateManifest.FirmwareRelease(
                version: firmwareVersion,
                slot: firmwareSlot,
                loadAddress: loadAddress,
                imageLength: firmwareLength,
                keyID: keyID,
                imageSHA256: firmwareHash,
                signature: firmwareSignature))
    }

    static func device(
        board: UInt32 = 0x6,
        bootloader: DenPodVersion = version(),
        firmware: DenPodVersion = version()
    ) -> DeviceUpdateState {
        DeviceUpdateState(boardID: board, bootloader: bootloader, firmware: firmware)
    }

    /// Write bytes to a fresh file in the system temporary directory, run `body`,
    /// then remove the directory. The repository is never a test fixture.
    static func withTemporaryFile(_ bytes: [UInt8],
                                  _ body: (URL) throws -> Void) throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodCompanionTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        let file = directory.appendingPathComponent("image.bin")
        try Data(bytes).write(to: file)
        try body(file)
    }

    /// Recompute a record's checksum after a test has changed a field, so the
    /// parser reaches the semantic check rather than stopping at the CRC.
    static func reseal(_ block: inout [UInt8]) {
        let crc = RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: 508)
        RecordBytes.put(crc, into: &block, at: 508)
    }
}
