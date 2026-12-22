// Wave 1A — `journal-check`'s allowlist vector and the in-process raw
// capture: byte-exact copies of multi-chunk fixtures with a matching
// SHA-256, and refusals that leave no destination file behind (no free
// space, an empty source, a missing source).

import CryptoKit
import XCTest

@testable import DenPodHelper

final class RawImageCapturerTests: XCTestCase {

    // MARK: - journalCheck

    func testJournalCheckWholeDiskVector() throws {
        let vector = try PrivilegedCommand.journalCheck(bsdSlice: "disk7").arguments()
        XCTAssertEqual(vector, ["/sbin/fsck_hfs", "-q", "/dev/rdisk7"])
    }

    func testJournalCheckSliceVector() throws {
        let vector = try PrivilegedCommand.journalCheck(bsdSlice: "disk7s2").arguments()
        XCTAssertEqual(vector, ["/sbin/fsck_hfs", "-q", "/dev/rdisk7s2"])
    }

    func testJournalCheckRefusesSystemDiskSpellings() {
        for spelling in ["disk0", "disk00"] {
            XCTAssertThrowsError(
                try PrivilegedCommand.journalCheck(bsdSlice: spelling).arguments()
            ) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .refusedSystemDisk(spelling),
                               "expected refusedSystemDisk for \(spelling), got \(error)")
            }
        }
    }

    func testJournalCheckRefusesNonVolumeSpellings() {
        for spelling in ["disk0s1", "/dev/disk7", "disk7; id"] {
            XCTAssertThrowsError(
                try PrivilegedCommand.journalCheck(bsdSlice: spelling).arguments()
            ) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidBSDSlice(spelling),
                               "expected invalidBSDSlice for \(spelling), got \(error)")
            }
        }
    }

    // MARK: - capture: the happy path

    func testCaptureCopiesMultiChunkFixtureByteForByte() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        // > 300 KiB, so the default 256 KiB chunking streams more than
        // one chunk and the tail chunk is short.
        let byteCount = 350 * 1024 + 123
        let fixture = Data((0..<byteCount).map { UInt8($0 % 251) })
        let sourcePath = directory.appendingPathComponent("source.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path
        try fixture.write(to: URL(fileURLWithPath: sourcePath))

        let result = try RawImageCapturer.capture(sourcePath: sourcePath,
                                                  destinationPath: destinationPath)

        let expectedSHA256 = SHA256.hash(data: fixture)
            .map { String(format: "%02x", $0) }
            .joined()
        XCTAssertEqual(result.bytes, UInt64(byteCount))
        XCTAssertEqual(result.sha256, expectedSHA256)
        XCTAssertEqual(result.destinationPath, destinationPath)
        XCTAssertTrue(FileManager.default.fileExists(atPath: destinationPath))
        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: destinationPath)),
                       fixture)
    }

    // MARK: - capture: refusals leave nothing behind

    func testCaptureRefusesWhenDestinationVolumeTooSmall() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let byteCount = 64 * 1024
        let sourcePath = directory.appendingPathComponent("source.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path
        try Data(repeating: 0xA5, count: byteCount)
            .write(to: URL(fileURLWithPath: sourcePath))

        do {
            _ = try RawImageCapturer.capture(
                sourcePath: sourcePath,
                destinationPath: destinationPath,
                availableSpaceBytes: UInt64(byteCount - 1))
            XCTFail("a capture larger than the free space must be refused")
        } catch let error as RawImageCapturer.CaptureError {
            XCTAssertEqual(error,
                           .insufficientFreeSpace(requiredBytes: UInt64(byteCount),
                                                  availableBytes: UInt64(byteCount - 1)))
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: destinationPath),
                       "no destination file may be created when free space refuses")
    }

    func testCaptureRefusesEmptySource() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let sourcePath = directory.appendingPathComponent("empty.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path
        try Data().write(to: URL(fileURLWithPath: sourcePath))

        do {
            _ = try RawImageCapturer.capture(sourcePath: sourcePath,
                                             destinationPath: destinationPath)
            XCTFail("an empty source must be refused as emptyDevice")
        } catch let error as RawImageCapturer.CaptureError {
            XCTAssertEqual(error, .emptyDevice)
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: destinationPath),
                       "no destination file may be created for an empty source")
    }

    func testCaptureRefusesMissingSource() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }

        let sourcePath = directory.appendingPathComponent("missing.img").path
        let destinationPath = directory.appendingPathComponent("capture.img").path

        do {
            _ = try RawImageCapturer.capture(sourcePath: sourcePath,
                                             destinationPath: destinationPath)
            XCTFail("a missing source must be refused as cannotOpenSource")
        } catch let error as RawImageCapturer.CaptureError {
            guard case .cannotOpenSource(let path) = error else {
                return XCTFail("expected cannotOpenSource, got \(error)")
            }
            XCTAssertEqual(path.contains(sourcePath), true)
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: destinationPath),
                       "no destination file may be created for a missing source")
    }

    func testShortReadPreservesTheOldBackupAndRemovesOnlyTheTemporaryFile() throws {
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

        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: destinationPath)),
                       oldBackup)
        let remaining = try FileManager.default.contentsOfDirectory(atPath: directory.path)
        XCTAssertFalse(remaining.contains { $0.contains(".tmp.") },
                       "only the temporary file may be removed: \(remaining)")
    }

    func testVerifiedCaptureReplacesALinkWithoutTouchingItsTarget() throws {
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
            atPath: destinationPath,
            withDestinationPath: victimPath)

        _ = try RawImageCapturer.capture(sourcePath: sourcePath,
                                         destinationPath: destinationPath)

        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: victimPath)), victim)
        let values = try URL(fileURLWithPath: destinationPath)
            .resourceValues(forKeys: [.isSymbolicLinkKey, .isRegularFileKey])
        XCTAssertEqual(values.isSymbolicLink, false)
        XCTAssertEqual(values.isRegularFile, true)
        XCTAssertEqual(try Data(contentsOf: URL(fileURLWithPath: destinationPath)), fixture)
    }

    // MARK: - fixtures

    private func makeTemporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawImageCapturerTests-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        return directory
    }
}
