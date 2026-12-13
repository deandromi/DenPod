// DenPod companion tests — the dual-slot `.denpod` update package.
//
// The package is built here byte by byte (`DENPUPD1` header sector, both
// `DENPMANI` slot manifests, payload at 1536) rather than through any
// production encoder, so inspection is held to the format
// `tools/image/den_fw_pack.py --out-update` writes, not to itself. Each
// tamper case breaks exactly one promise the inspector makes.

import CryptoKit
import XCTest
@testable import DenPodCompanion

final class FirmwareUpdatePackageTests: XCTestCase {

    private let boardID: UInt32 = 6
    private let loadAddress: UInt32 = 0x0800_0000
    private let keyID: UInt16 = 0x64B1

    private var payload: [UInt8] { (0..<1500).map { UInt8($0 & 0xFF) } }
    private var payloadHash: ContentHash { UpdateFixtures.contentHash(of: payload) }
    private var signature: Ed25519Signature { UpdateFixtures.ed25519() }

    // MARK: - fixtures

    private func slotRecord(slot: BootSlot, board: UInt32? = nil,
                            sector: UInt64? = nil,
                            signature: Ed25519Signature? = nil) -> BootManifestRecord {
        BootManifestRecord(
            slot: slot,
            boardID: board ?? boardID,
            loadAddress: loadAddress,
            imageLength: UInt32(payload.count),
            imageSector: sector ?? (slot == .zero ? 0x4100 : 0x8100),
            keyID: keyID,
            imageSHA256: payloadHash,
            signature: signature ?? self.signature)
    }

    private func headerBlock(flags: UInt16 = 0, keyID: UInt16? = nil,
                             board: UInt32? = nil) -> [UInt8] {
        var block = [UInt8](repeating: 0, count: 512)
        RecordBytes.put(magic: "DENPUPD1", into: &block, at: 0)
        RecordBytes.put(UInt16(1), into: &block, at: 8)
        RecordBytes.put(flags, into: &block, at: 10)
        RecordBytes.put(board ?? boardID, into: &block, at: 12)
        RecordBytes.put(loadAddress, into: &block, at: 16)
        RecordBytes.put(UInt32(payload.count), into: &block, at: 20)
        RecordBytes.put(keyID ?? self.keyID, into: &block, at: 24)
        RecordBytes.put(UInt16(0), into: &block, at: 26)
        block.replaceSubrange(28..<60, with: Array(hex: payloadHash.hex))
        UpdateFixtures.reseal(&block)
        return block
    }

    private func packageBytes(header: [UInt8]? = nil,
                              slot0: BootManifestRecord? = nil,
                              slot1: BootManifestRecord? = nil,
                              payload: [UInt8]? = nil) -> [UInt8] {
        (header ?? headerBlock())
            + (slot0 ?? slotRecord(slot: .zero)).encoded()
            + (slot1 ?? slotRecord(slot: .one)).encoded()
            + (payload ?? self.payload)
    }

    private func withPackage(_ bytes: [UInt8],
                             _ body: (URL) throws -> Void) throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPackage-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("update.denpod")
        try Data(bytes).write(to: url)
        try body(url)
    }

    private func manifest(firmwareHash: ContentHash? = nil,
                          firmwareLength: UInt32? = nil,
                          board: UInt32? = nil,
                          keyID: UInt16? = nil) -> UpdateManifest {
        UpdateFixtures.manifest(
            board: board ?? boardID,
            loadAddress: loadAddress,
            firmwareLength: firmwareLength ?? UInt32(payload.count),
            keyID: keyID ?? self.keyID,
            firmwareHash: firmwareHash ?? payloadHash,
            firmwareSignature: signature)
    }

    // MARK: - valid package

    func testInspectAcceptsAValidDualSlotPackage() throws {
        try withPackage(packageBytes()) { url in
            let package = try FirmwareUpdatePackage.inspect(at: url)
            XCTAssertEqual(package.header.boardID, boardID)
            XCTAssertEqual(package.header.loadAddress, loadAddress)
            XCTAssertEqual(package.header.keyID, keyID)
            XCTAssertEqual(package.imageLength, UInt32(payload.count))
            XCTAssertEqual(package.payloadSHA256, payloadHash)
            XCTAssertEqual(package.slot0.slot, .zero)
            XCTAssertEqual(package.slot0.imageSector, 0x4100)
            XCTAssertEqual(package.slot1.slot, .one)
            XCTAssertEqual(package.slot1.imageSector, 0x8100)
            XCTAssertEqual(package.totalBytes, UInt64(1536 + payload.count))
            XCTAssertEqual(package.url, url)
        }
    }

    // MARK: - tampering

    func testInspectRefusesABadHeaderMagic() throws {
        var bytes = packageBytes()
        bytes[0] ^= 0xFF
        try withPackage(bytes) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError, .badMagic)
            }
        }
    }

    func testInspectRefusesAHeaderWithBrokenCRC() throws {
        var bytes = packageBytes()
        bytes[12] ^= 0x01 // board id: the header CRC no longer seals it
        try withPackage(bytes) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                guard case .headerChecksum = error as? FirmwareUpdatePackageError else {
                    return XCTFail("expected headerChecksum, got \(error)")
                }
            }
        }
    }

    func testInspectRefusesNonZeroHeaderFlags() throws {
        try withPackage(packageBytes(header: headerBlock(flags: 1))) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError, .flags(found: 1))
            }
        }
    }

    func testInspectRefusesAZeroKeyID() throws {
        try withPackage(packageBytes(header: headerBlock(keyID: 0))) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError, .zeroKeyID)
            }
        }
    }

    func testInspectRefusesATamperedSlotZeroManifest() throws {
        var bytes = packageBytes()
        bytes[512 + 12] ^= 0x01 // slot 0 board id breaks its CRC
        try withPackage(bytes) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                guard case .slotDecodingFailed(let slot, _) =
                    error as? FirmwareUpdatePackageError else {
                    return XCTFail("expected slotDecodingFailed(0), got \(error)")
                }
                XCTAssertEqual(slot, 0)
            }
        }
    }

    func testInspectRefusesSlotZeroAtTheWrongSector() throws {
        let wrong = slotRecord(slot: .zero, sector: 0x4200)
        try withPackage(packageBytes(slot0: wrong)) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError,
                               .slotZeroSector(value: 0x4200))
            }
        }
    }

    func testInspectRefusesATamperedSlotOneSignature() throws {
        var bytes = packageBytes()
        bytes[1024 + 68] ^= 0xFF // slot 1 signature breaks its CRC
        try withPackage(bytes) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                guard case .slotDecodingFailed(let slot, _) =
                    error as? FirmwareUpdatePackageError else {
                    return XCTFail("expected slotDecodingFailed(1), got \(error)")
                }
                XCTAssertEqual(slot, 1)
            }
        }
    }

    func testInspectRefusesSlotOneAtTheWrongSector() throws {
        let wrong = slotRecord(slot: .one, sector: 0x4100)
        try withPackage(packageBytes(slot1: wrong)) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError,
                               .slotOneSector(value: 0x4100))
            }
        }
    }

    func testInspectRefusesASlotThatDisagreesWithTheHeader() throws {
        let wrongBoard = slotRecord(slot: .one, board: 7)
        try withPackage(packageBytes(slot1: wrongBoard)) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError,
                               .slotDisagreesWithHeader(field: "board id"))
            }
        }
    }

    func testInspectRefusesAnUnsignedSlot() throws {
        let zero = Ed25519Signature([UInt8](repeating: 0, count: 64))!
        let unsigned = slotRecord(slot: .zero, signature: zero)
        try withPackage(packageBytes(slot0: unsigned)) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                XCTAssertEqual(error as? FirmwareUpdatePackageError,
                               .zeroSignature(slot: 0))
            }
        }
    }

    func testInspectRefusesATamperedPayloadByte() throws {
        var tampered = payload
        tampered[tampered.count - 1] ^= 0xFF
        try withPackage(packageBytes(payload: tampered)) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                guard case .payloadDigestMismatch = error as? FirmwareUpdatePackageError else {
                    return XCTFail("expected payloadDigestMismatch, got \(error)")
                }
            }
        }
    }

    func testInspectRefusesAnExactSizeMismatch() throws {
        let truncated = Array(packageBytes().dropLast())
        try withPackage(truncated) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                guard case .fileSizeMismatch = error as? FirmwareUpdatePackageError else {
                    return XCTFail("expected fileSizeMismatch, got \(error)")
                }
            }
        }
        try withPackage(packageBytes() + [0x00]) { url in
            XCTAssertThrowsError(try FirmwareUpdatePackage.inspect(at: url)) { error in
                guard case .fileSizeMismatch = error as? FirmwareUpdatePackageError else {
                    return XCTFail("expected fileSizeMismatch, got \(error)")
                }
            }
        }
    }

    // MARK: - manifest comparison

    func testVerifyAcceptsAMatchingManifest() throws {
        try withPackage(packageBytes()) { url in
            XCTAssertNil(FirmwareUpdatePackage.verify(at: url, against: manifest()))
        }
    }

    func testVerifyRefusesADifferentPayloadHash() throws {
        try withPackage(packageBytes()) { url in
            let refusal = FirmwareUpdatePackage.verify(
                at: url, against: manifest(firmwareHash: UpdateFixtures.hash(99)))
            XCTAssertNotNil(refusal)
            XCTAssertTrue(refusal?.contains("does not match") ?? false, refusal ?? "nil")
        }
    }

    func testVerifyRefusesADifferentLength() throws {
        try withPackage(packageBytes()) { url in
            let refusal = FirmwareUpdatePackage.verify(
                at: url, against: manifest(firmwareLength: UInt32(payload.count) + 16))
            XCTAssertNotNil(refusal)
            XCTAssertTrue(refusal?.contains("length") ?? false, refusal ?? "nil")
        }
    }

    func testVerifySkipsTheComparisonForAPlaceholderManifest() throws {
        let zero = ContentHash(String(repeating: "0", count: 64))!
        try withPackage(packageBytes()) { url in
            XCTAssertNil(FirmwareUpdatePackage.verify(
                at: url, against: manifest(firmwareHash: zero, firmwareLength: 0)))
        }
    }

    func testVerifyRefusesATamperedPackage() throws {
        var tampered = payload
        tampered[0] ^= 0xFF
        try withPackage(packageBytes(payload: tampered)) { url in
            XCTAssertNotNil(FirmwareUpdatePackage.verify(at: url, against: manifest()))
        }
    }

    // MARK: - staging

    func testStageWritesAndReadBackVerifiesThePackage() throws {
        let bytes = packageBytes()
        let mount = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodMount-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: mount, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: mount) }

        try withPackage(bytes) { url in
            let staged = try FirmwareUpdatePackage.stage(from: url, toVolume: mount)
            let destination = mount.appendingPathComponent(".denpod/update.denpod")
            XCTAssertEqual(staged.destinationURL, destination)
            XCTAssertEqual(staged.totalBytes, UInt64(bytes.count))
            XCTAssertEqual(staged.payloadSHA256, payloadHash)
            XCTAssertEqual(try Data(contentsOf: destination), Data(bytes))
            XCTAssertFalse(FileManager.default.fileExists(
                atPath: mount.appendingPathComponent(".denpod/update.denpod.tmp").path),
                "the temporary is consumed by the atomic replace")
            let reinspected = try FirmwareUpdatePackage.inspect(at: destination)
            XCTAssertEqual(reinspected.payloadSHA256, payloadHash)
        }
    }

    func testStageReplacesAnExistingStagedPackage() throws {
        let bytes = packageBytes()
        let mount = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodMount-\(UUID().uuidString)", isDirectory: true)
        let stagedDir = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createDirectory(at: stagedDir, withIntermediateDirectories: true)
        try Data("stale junk".utf8).write(
            to: stagedDir.appendingPathComponent("update.denpod"))
        defer { try? FileManager.default.removeItem(at: mount) }

        try withPackage(bytes) { url in
            _ = try FirmwareUpdatePackage.stage(from: url, toVolume: mount)
            XCTAssertEqual(
                try Data(contentsOf: stagedDir.appendingPathComponent("update.denpod")),
                Data(bytes))
        }
    }

    // MARK: - device.json merging: "0.0.0" is a placeholder, not a version

    func testDeviceJSONMergingPreservesNonZeroVersionsOverZeroPlaceholder() {
        let existing = DeviceJSONFile(
            name: "DenPod Classic",
            version: "1.2.3",
            bootloaderVersion: "0.9.0",
            boardID: 1)
        let newer = DeviceJSONFile(
            name: "DenPod Classic",
            version: "0.0.0",
            bootloaderVersion: "0.0.0",
            boardID: 0)

        let merged = existing.merging(newer: newer)
        XCTAssertEqual(merged.version, "1.2.3",
                       "a development 0.0.0 must not erase the reported firmware version")
        XCTAssertEqual(merged.effectiveBootloaderVersion, "0.9.0",
                       "a development 0.0.0 must not erase the reported bootloader version")
        XCTAssertEqual(merged.effectiveBoardID, 1,
                       "a zero board must not erase a non-zero board")
    }

    func testDeviceJSONMergingNewerRealValuesWin() {
        let existing = DeviceJSONFile(
            name: "DenPod Classic",
            version: "1.2.3",
            bootloaderVersion: "0.9.0",
            boardID: 1)
        let newer = DeviceJSONFile(
            name: "DenPod Classic",
            version: "2.0.0",
            bootloaderVersion: "1.0.0",
            boardID: 6)

        let merged = existing.merging(newer: newer)
        XCTAssertEqual(merged.version, "2.0.0")
        XCTAssertEqual(merged.effectiveBootloaderVersion, "1.0.0")
        XCTAssertEqual(merged.effectiveBoardID, 6)
    }

    func testDeviceJSONMergingZeroPlaceholderOverNothingStaysPlaceholder() {
        let merged = DeviceJSONFile().merging(newer: DeviceJSONFile(
            version: "0.0.0", bootloaderVersion: "0.0.0", boardID: 0))
        // With nothing real on the volume to preserve, the placeholder is
        // what remains — merging over an absence invents no version.
        XCTAssertEqual(merged.version, "0.0.0")
        XCTAssertEqual(merged.effectiveBootloaderVersion, "0.0.0")
        XCTAssertNil(merged.effectiveBoardID)
    }

    func testStageRefusesATamperedPackageAndWritesNothing() throws {
        var tampered = payload
        tampered[10] ^= 0xFF
        let mount = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodMount-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: mount, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: mount) }

        try withPackage(packageBytes(payload: tampered)) { url in
            XCTAssertThrowsError(
                try FirmwareUpdatePackage.stage(from: url, toVolume: mount))
            XCTAssertFalse(FileManager.default.fileExists(
                atPath: mount.appendingPathComponent(".denpod/update.denpod").path))
        }
    }
}
