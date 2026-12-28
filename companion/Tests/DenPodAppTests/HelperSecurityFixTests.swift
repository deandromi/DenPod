// Regression tests for the privileged-helper security fixes from the
// read-only bug hunt (CC1, CC4, CC10), verified against current HEAD.
//
//   * CC1 — RawImageCapturer staged its image beside the destination and
//     then used path-based chmod/chown/rename after closing the verified
//     descriptor: a same-user directory watcher could swap the staged name
//     between verification and publication. The capture now stages inside a
//     private root-owned mode-0700 directory, sets permissions and ownership
//     through the still-open descriptor (fchmod/fchown), and publishes with
//     one atomic rename out of that directory.
//   * CC4 — the SCSI transport's sendCommands returned the post-command
//     status without the control transport's gate, so a relock that left
//     the disk writable was reported as success. Both transports now share
//     verifyPostCommandStatus.
//   * CC10 — checkMBROverlap returned success on a nil/short 512-byte MBR
//     read, skipping the partition-overlap check entirely, and re-opened
//     the target path for every signature probe. The MBR read now fails
//     closed and every probe reads through the same descriptor.

import CryptoKit
import Darwin
import Foundation
import XCTest

@testable import DenPodHelper

final class HelperSecurityFixTests: XCTestCase {

    // MARK: - CC1: private staging directory and fd-based publish

    func testStagingDirectoryIsPrivateMode0700BesideDestination() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let destination = directory.appendingPathComponent("capture.img").path

        let staging = try RawImageCapturer.makePrivateStagingDirectory(beside: destination)
        defer { Darwin.rmdir(staging) }

        // Inside the destination's parent, so the publish rename stays on
        // one volume…
        XCTAssertEqual((staging as NSString).deletingLastPathComponent, directory.path)
        XCTAssertTrue((staging as NSString).lastPathComponent
            .hasPrefix(".denpod-capture-"))
        // …a real directory, not a link…
        var info = stat()
        XCTAssertEqual(lstat(staging, &info), 0)
        XCTAssertEqual(info.st_mode & S_IFMT, S_IFDIR)
        // …mode exactly 0700, so a same-user watcher of a user-writable
        // destination directory cannot enter it and swap the staged name.
        XCTAssertEqual(Int(info.st_mode & 0o777), 0o700)
    }

    func testStagingDirectoryRefusesWhenParentMissing() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let destination = directory
            .appendingPathComponent("missing-\(UUID().uuidString)")
            .appendingPathComponent("capture.img").path

        XCTAssertThrowsError(
            try RawImageCapturer.makePrivateStagingDirectory(beside: destination)
        ) { error in
            guard case RawImageCapturer.CaptureError.cannotOpenDestination = error else {
                return XCTFail("expected cannotOpenDestination, got \(error)")
            }
        }
    }

    func testCaptureLeavesNoStagingArtifactsOnSuccess() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let byteCount = 350 * 1024 + 123
        let fixture = Data((0..<byteCount).map { UInt8($0 % 251) })
        let sourcePath = directory.appendingPathComponent("source.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path
        try fixture.write(to: URL(fileURLWithPath: sourcePath))

        let result = try RawImageCapturer.capture(sourcePath: sourcePath,
                                                  destinationPath: destinationPath)

        let expectedSHA256 = SHA256.hash(data: fixture)
            .map { String(format: "%02x", $0) }.joined()
        XCTAssertEqual(result.bytes, UInt64(byteCount))
        XCTAssertEqual(result.sha256, expectedSHA256)
        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: destinationPath)),
                       fixture)

        // The private staging directory and the staged name are gone; only
        // the source and the published image remain.
        let remaining = try FileManager.default.contentsOfDirectory(atPath: directory.path)
        XCTAssertFalse(remaining.contains { $0.hasPrefix(".denpod-capture-") },
                       "staging directory must be removed: \(remaining)")
        XCTAssertFalse(remaining.contains { $0.contains(".tmp.") },
                       "no staged name may remain: \(remaining)")

        // Permissions were set through the descriptor: exactly 0644,
        // independent of the umask.
        var info = stat()
        XCTAssertEqual(lstat(destinationPath, &info), 0)
        XCTAssertEqual(info.st_mode & S_IFMT, S_IFREG)
        XCTAssertEqual(Int(info.st_mode & 0o777), 0o644)
    }

    func testCaptureLeavesNoStagingArtifactsOnShortRead() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let fixture = Data(repeating: 0x5A, count: 4096)
        let sourcePath = directory.appendingPathComponent("source.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path
        let oldBackup = Data("known-good-backup".utf8)
        try fixture.write(to: URL(fileURLWithPath: sourcePath))
        try oldBackup.write(to: URL(fileURLWithPath: destinationPath))

        XCTAssertThrowsError(try RawImageCapturer.capture(
            sourcePath: sourcePath,
            destinationPath: destinationPath,
            expectedBytes: UInt64(fixture.count + 1))) { error in
            guard case RawImageCapturer.CaptureError.ioError(_) = error else {
                return XCTFail("expected a short-read I/O error, got \(error)")
            }
        }

        // The old backup is untouched and nothing staged survives.
        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: destinationPath)),
                       oldBackup)
        let remaining = try FileManager.default.contentsOfDirectory(atPath: directory.path)
        XCTAssertFalse(remaining.contains { $0.hasPrefix(".denpod-capture-") },
                       "staging directory must be removed: \(remaining)")
        XCTAssertFalse(remaining.contains { $0.contains(".tmp.") },
                       "no staged name may remain: \(remaining)")
    }

    func testCapturePublishesVerifiedBytesReplacingDestinationSymlink() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let fixture = Data((0..<8192).map { UInt8($0 % 251) })
        let sourcePath = directory.appendingPathComponent("source.img").path
        let victimPath = directory.appendingPathComponent("victim.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path
        let victim = Data("do-not-touch".utf8)
        try fixture.write(to: URL(fileURLWithPath: sourcePath))
        try victim.write(to: URL(fileURLWithPath: victimPath))
        try FileManager.default.createSymbolicLink(
            atPath: destinationPath, withDestinationPath: victimPath)

        _ = try RawImageCapturer.capture(sourcePath: sourcePath,
                                         destinationPath: destinationPath)

        // rename replaces the link itself; the victim is never followed.
        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: victimPath)), victim)
        let values = try URL(fileURLWithPath: destinationPath)
            .resourceValues(forKeys: [.isSymbolicLinkKey, .isRegularFileKey])
        XCTAssertEqual(values.isSymbolicLink, false)
        XCTAssertEqual(values.isRegularFile, true)
        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: destinationPath)), fixture)

        let remaining = try FileManager.default.contentsOfDirectory(atPath: directory.path)
        XCTAssertFalse(remaining.contains { $0.hasPrefix(".denpod-capture-") },
                       "staging directory must be removed: \(remaining)")
    }

    // MARK: - CC4: the post-command status gate on both transports

    private func payload(isReadOnly: Bool, canUnlock: Bool = true) -> ServiceModeStatusPayload {
        ServiceModeStatusPayload(version: 1,
                                 isReadOnly: isReadOnly,
                                 canUnlock: canUnlock,
                                 unlockedOnce: true,
                                 refusalCode: 0)
    }

    func testRelockGateRefusesWhenDeviceStillWritable() {
        XCTAssertThrowsError(try SCSIPassthrough.verifyPostCommandStatus(
            action: .relock, status: payload(isReadOnly: false),
            awaitingHardwareConfirm: false)) { error in
            XCTAssertEqual(error as? SCSIPassthroughError,
                           .taskFailed("Could not verify read-only mode"))
        }
    }

    func testRelockGateAcceptsConfirmedReadOnly() {
        XCTAssertNoThrow(try SCSIPassthrough.verifyPostCommandStatus(
            action: .relock, status: payload(isReadOnly: true),
            awaitingHardwareConfirm: false))
    }

    func testUnlockGateThrowsDefinitiveRefusalWhenStillReadOnly() {
        XCTAssertThrowsError(try SCSIPassthrough.verifyPostCommandStatus(
            action: .unlock, status: payload(isReadOnly: true),
            awaitingHardwareConfirm: false)) { error in
            XCTAssertEqual(error as? SCSIPassthroughError,
                           .writeProtectedAwaitingConfirm)
        }
    }

    func testUnlockGateKeepsTheDATAProtectPayloadContract() {
        // The unlock task itself reported the refusal (DATA_PROTECT), so the
        // payload carries awaitingHardwareConfirm for the app's retry window
        // instead of throwing — the contract HelperServiceModeTransport maps
        // to hardwareConfirmationPending.
        XCTAssertNoThrow(try SCSIPassthrough.verifyPostCommandStatus(
            action: .unlock, status: payload(isReadOnly: true),
            awaitingHardwareConfirm: true))
    }

    func testUnlockGateAcceptsConfirmedWritable() {
        XCTAssertNoThrow(try SCSIPassthrough.verifyPostCommandStatus(
            action: .unlock, status: payload(isReadOnly: false),
            awaitingHardwareConfirm: false))
    }

    func testStatusActionPassesThroughTheGate() {
        XCTAssertNoThrow(try SCSIPassthrough.verifyPostCommandStatus(
            action: .status, status: payload(isReadOnly: true),
            awaitingHardwareConfirm: false))
        XCTAssertNoThrow(try SCSIPassthrough.verifyPostCommandStatus(
            action: .status, status: payload(isReadOnly: false),
            awaitingHardwareConfirm: false))
    }

    /// One 16-byte 0xE0 status reply: "DENP", version 1, flags, refusal.
    private func statusReply(flags: UInt8) -> Data {
        Data([0x44, 0x45, 0x4E, 0x50, 1, flags, 0, 0]
            + [UInt8](repeating: 0, count: 8))
    }

    func testControlRelockRefusesWhenDeviceStillWritable() throws {
        // Probe answers writable-capable; the relock reply still shows the
        // device writable, so the shared gate must refuse the success.
        XCTAssertThrowsError(try SCSIPassthrough.controlRequest(.relock) { _ in
            self.statusReply(flags: 0x06) // canUnlock | unlockedOnce, not read-only
        }) { error in
            XCTAssertEqual(error as? SCSIPassthroughError,
                           .taskFailed("Could not verify read-only mode"))
        }
    }

    func testControlRelockAcceptsConfirmedReadOnly() throws {
        let locked = try SCSIPassthrough.controlRequest(.relock) { _ in
            self.statusReply(flags: 0x07) // read-only | canUnlock | unlockedOnce
        }
        XCTAssertTrue(locked.isReadOnly)
    }

    func testControlUnlockKeepsTheDefinitiveRefusalVocabulary() {
        // An unlock that leaves the device read-only is still the plain
        // DATA_PROTECT refusal, thrown unwrapped for the app's retry window.
        XCTAssertThrowsError(try SCSIPassthrough.controlRequest(.unlock) { _ in
            self.statusReply(flags: 0x03) // read-only | canUnlock
        }) { error in
            XCTAssertEqual(error as? SCSIPassthroughError,
                           .writeProtectedAwaitingConfirm)
        }
    }

    // MARK: - CC10: the MBR read fails closed on one descriptor

    func testReadMBRRefusesAShortRead() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("short.img")
        try Data(repeating: 0xAA, count: 300).write(to: url)

        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        XCTAssertThrowsError(try FirmwareImageWriter.readMBR(
            handle: handle, targetPath: url.path)) { error in
            guard case .ioFailure = error as? FirmwareImageWriterError else {
                return XCTFail("expected ioFailure, got \(error)")
            }
        }
    }

    func testReadMBRReadsAFullSector() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("full.img")
        var sector = Data(repeating: 0, count: 512)
        sector[510] = 0x55
        sector[511] = 0xAA
        try sector.write(to: url)

        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        let mbr = try FirmwareImageWriter.readMBR(handle: handle,
                                                  targetPath: url.path)
        XCTAssertEqual(mbr.count, 512)
        XCTAssertEqual(mbr[510], 0x55)
        XCTAssertEqual(mbr[511], 0xAA)
    }

    func testCheckMBROverlapStillAllowsTargetTooSmallForAnMBR() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tiny.img")
        try Data(repeating: 0, count: 256).write(to: url)

        // Under 512 bytes no MBR can exist; the check returns without
        // reading, exactly as before the fail-closed fix.
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x4000, writeSectors: 8))
    }

    func testCheckMBROverlapStillRefusesAValidatedOverlap() throws {
        // HFS+ entry at 512-unit word 0x100 with its H+ signature at
        // +1024: the signature probe now reads through the same descriptor
        // the MBR came from, and the overlap must still be refused.
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("target-mbr.img")

        func put32(_ value: UInt32, into data: inout Data, at offset: Int) {
            for byte in 0..<4 {
                data[offset + byte] = UInt8(truncatingIfNeeded: value >> (8 * byte))
            }
        }

        var data = Data(repeating: 0, count: 0x40000)
        let entry = 446
        data[entry + 4] = 0xAF
        put32(0x100, into: &data, at: entry + 8)
        put32(0x100, into: &data, at: entry + 12)
        data[510] = 0x55
        data[511] = 0xAA
        let signatureOffset = 0x100 * 512 + 1024
        data.replaceSubrange(signatureOffset..<(signatureOffset + 2),
                             with: Array("H+".utf8))
        try data.write(to: url)

        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x80, writeSectors: 0x100)) { error in
            guard case .mbrOverlap = error as? FirmwareImageWriterError else {
                return XCTFail("expected mbrOverlap, got \(error)")
            }
        }
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x40, writeSectors: 0x40))
    }

    // MARK: - fixtures

    private func makeTemporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("HelperSecurityFixTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        return directory
    }
}
