// DenPod companion tests — the download step's verification.
//
// The expected digest and length come from the manifest; the measured digest is
// the existing streaming `ContentHash.of`. A match is `verified`; a tampered,
// truncated or mislabelled file is refused by name. The cases here are the ones a
// flash must never get past.

import XCTest
@testable import DenPodCompanion

final class UpdateDownloadTests: XCTestCase {

    // Same length as the firmware, different bytes: the cross-role case must reach
    // the digest check rather than stopping at the length.
    private let bootloaderBytes: [UInt8] = (0 ..< 1_000).map { UInt8(($0 * 7) & 0xFF) }
    private let firmwareBytes: [UInt8] = (0 ..< 1_000).map { UInt8($0 & 0xFF) }

    private func manifest() -> UpdateManifest {
        UpdateFixtures.manifest(
            bootloaderLength: UInt32(bootloaderBytes.count),
            bootloaderHash: UpdateFixtures.contentHash(of: bootloaderBytes),
            firmwareLength: UInt32(firmwareBytes.count),
            firmwareHash: UpdateFixtures.contentHash(of: firmwareBytes))
    }

    func testAMatchingFirmwareBlobVerifies() throws {
        let manifest = manifest()
        try UpdateFixtures.withTemporaryFile(firmwareBytes) { file in
            XCTAssertEqual(try manifest.checkDownload(at: file, for: .firmware),
                           .verified(UpdateFixtures.contentHash(of: firmwareBytes)))
        }
    }

    func testAMatchingBootloaderBlobVerifies() throws {
        let manifest = manifest()
        try UpdateFixtures.withTemporaryFile(bootloaderBytes) { file in
            XCTAssertEqual(try manifest.checkDownload(at: file, for: .bootloader),
                           .verified(UpdateFixtures.contentHash(of: bootloaderBytes)))
        }
    }

    func testATamperedBlobOfTheSameLengthIsRefusedByDigest() throws {
        let manifest = manifest()
        var tampered = firmwareBytes
        tampered[tampered.count / 2] ^= 0xFF

        try UpdateFixtures.withTemporaryFile(tampered) { file in
            let result = try manifest.checkDownload(at: file, for: .firmware)
            guard case let .refused(.digest(role, expected, actual)) = result else {
                return XCTFail("expected a digest refusal, got \(result)")
            }
            XCTAssertEqual(role, .firmware)
            XCTAssertEqual(expected, manifest.firmware.imageSHA256)
            XCTAssertEqual(actual, UpdateFixtures.contentHash(of: tampered))
            XCTAssertNotEqual(actual, expected)
        }
    }

    func testATruncatedBlobIsRefusedByLength() throws {
        let manifest = manifest()
        let truncated = Array(firmwareBytes.dropLast())

        try UpdateFixtures.withTemporaryFile(truncated) { file in
            XCTAssertEqual(try manifest.checkDownload(at: file, for: .firmware),
                           .refused(.length(role: .firmware,
                                            expected: UInt32(firmwareBytes.count),
                                            actual: UInt64(truncated.count))))
        }
    }

    func testAnExtendedBlobIsRefusedByLength() throws {
        let manifest = manifest()
        let extended = firmwareBytes + [0]

        try UpdateFixtures.withTemporaryFile(extended) { file in
            XCTAssertEqual(try manifest.checkDownload(at: file, for: .firmware),
                           .refused(.length(role: .firmware,
                                            expected: UInt32(firmwareBytes.count),
                                            actual: UInt64(extended.count))))
        }
    }

    func testAnEmptyFileIsRefusedByLength() throws {
        let manifest = manifest()
        try UpdateFixtures.withTemporaryFile([]) { file in
            XCTAssertEqual(try manifest.checkDownload(at: file, for: .firmware),
                           .refused(.length(role: .firmware,
                                            expected: UInt32(firmwareBytes.count),
                                            actual: 0)))
        }
    }

    func testTheTwoImagesAreCheckedAgainstTheirOwnDigests() throws {
        // The bootloader's bytes checked as firmware must fail: the role selects
        // the expected digest, so one image cannot vouch for the other.
        let manifest = manifest()
        try UpdateFixtures.withTemporaryFile(bootloaderBytes) { file in
            let result = try manifest.checkDownload(at: file, for: .firmware)
            guard case let .refused(.digest(role, expected, actual)) = result else {
                return XCTFail("expected a digest refusal, got \(result)")
            }
            XCTAssertEqual(role, .firmware)
            XCTAssertEqual(expected, manifest.firmware.imageSHA256)
            XCTAssertEqual(actual, UpdateFixtures.contentHash(of: bootloaderBytes))
        }
    }

    func testAMissingFileThrowsRatherThanPassingSilently() {
        let manifest = manifest()
        let missing = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodCompanionTests-missing-\(UUID().uuidString)")
        XCTAssertFalse(FileManager.default.fileExists(atPath: missing.path))
        XCTAssertThrowsError(try manifest.checkDownload(at: missing, for: .firmware))
    }
}
