// DenPod companion tests — Wave 2A's library-level pieces.
//
// The bootstrap pair a prepared volume must carry (an empty valid
// `/denpod-index` and a real `.denpod/device.json`), the volume-name rule
// that blocked `DEANDRO'S IPOD`, the shrouded-LUN assessment, and the
// 0xDF/DNB1 bytes §8.8's prepare leaves in the DENSTATE gap. All pure or
// temp-directory work: no cable, no device (§14.5's `tested`).

import XCTest
@testable import DenPodCompanion

final class Wave2ACompanionTests: XCTestCase {

    private var volumeDir: URL!

    override func setUpWithError() throws {
        volumeDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWave2A-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: volumeDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let volumeDir {
            try? FileManager.default.removeItem(at: volumeDir)
        }
        volumeDir = nil
    }

    // MARK: - device.json

    func testDeviceJSONRoundTripsWithBothBootloaderAndBoardSpellings() throws {
        let file = DeviceJSONFile(name: "DEANDRO'S IPOD",
                                  version: "0.2.1",
                                  bootloader: "1.4.0",
                                  board: 0x3647_0001)
        let data = try JSONEncoder().encode(file)
        let object = try XCTUnwrap(
            JSONSerialization.jsonObject(with: data) as? [String: Any])
        XCTAssertEqual(object["name"] as? String, "DEANDRO'S IPOD")
        XCTAssertEqual(object["version"] as? String, "0.2.1")
        XCTAssertEqual(object["bootloader"] as? String, "1.4.0")
        XCTAssertEqual(object["bootloaderVersion"] as? String, "1.4.0")
        XCTAssertEqual((object["board"] as? NSNumber)?.uint32Value, 0x3647_0001)
        XCTAssertEqual((object["boardID"] as? NSNumber)?.uint32Value, 0x3647_0001)

        let decoded = try JSONDecoder().decode(DeviceJSONFile.self, from: data)
        XCTAssertEqual(decoded, file)
        XCTAssertEqual(decoded.effectiveBoardID, 0x3647_0001)
    }

    func testDeviceJSONMergePreservesKnownBootloaderAndBoard() {
        let existing = DeviceJSONFile(name: "DenPod", version: "0.1.0",
                                      bootloader: "1.2.3", board: 0x3647_0001,
                                      failureCode: "E-07")
        let newer = DeviceJSONFile(name: "DenPod", version: "0.2.0",
                                   bootloader: nil, board: 0)
        let merged = existing.merging(newer: newer)
        XCTAssertEqual(merged.version, "0.2.0")
        XCTAssertEqual(merged.effectiveBootloaderVersion, "1.2.3",
                       "an unknown bootloader must not erase the known one")
        XCTAssertEqual(merged.effectiveBoardID, 0x3647_0001,
                       "board 0 is unknown, not a board")
        XCTAssertEqual(merged.failureCode, "E-07")
    }

    // MARK: - the bootstrap pair

    func testBootstrapWritesEmptyIndexAndDeviceJSON() throws {
        try DeviceBootstrap.writeBootstrapFiles(at: volumeDir,
                                                deviceName: "DEANDRO'S IPOD",
                                                version: "0.2.1",
                                                bootloader: "1.4.0",
                                                boardID: 0x3647_0001)

        let indexURL = volumeDir.appendingPathComponent(DenPodIndexWriter.fileName)
        XCTAssertTrue(FileManager.default.fileExists(atPath: indexURL.path))
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL), [],
                       "the empty index is a valid index with zero records")

        let json = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: volumeDir))
        XCTAssertEqual(json.name, "DEANDRO'S IPOD")
        XCTAssertEqual(json.version, "0.2.1")
        XCTAssertEqual(json.effectiveBootloaderVersion, "1.4.0")
        XCTAssertEqual(json.effectiveBoardID, 0x3647_0001)
    }

    func testBootstrapDoesNotOverwriteAReadableIndex() throws {
        let hash = ContentHash(String(repeating: "a", count: 64))!
        let track = DenPodIndexTrack(contentHash: hash, path: "Music/Existing.flac",
                                     lengthBytes: 1234)
        let indexURL = volumeDir.appendingPathComponent(DenPodIndexWriter.fileName)
        _ = try DenPodIndexWriter.write([track], to: indexURL)

        let wrote = try DeviceBootstrap.ensureEmptyIndex(at: volumeDir)
        XCTAssertFalse(wrote)
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL).map(\.path),
                       ["Music/Existing.flac"])
    }

    func testBootstrapRewritesAnUnreadableIndex() throws {
        let indexURL = volumeDir.appendingPathComponent(DenPodIndexWriter.fileName)
        try Data("not an index".utf8).write(to: indexURL)

        let wrote = try DeviceBootstrap.ensureEmptyIndex(at: volumeDir)
        XCTAssertTrue(wrote)
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL), [])
    }

    // MARK: - volume names

    func testApostropheVolumeNamesAreAccepted() {
        for name in ["DEANDRO'S IPOD", "DFA 'POD'", "DENPOD", "My iPod 2",
                     String(repeating: "A", count: 31)] {
            XCTAssertTrue(VolumeNameValidator.isValid(name), name)
        }
    }

    func testUnsafeVolumeNamesStayRefused() {
        for name in ["", "   ", String(repeating: "A", count: 32),
                     "DENPOD/2", "DENPOD:2", "..", "DEN..POD",
                     #"DFA "POD""#, #"DFA\POD"#, "DFA$POD", "DFA`POD`",
                     "DFA;POD", "DFA|POD", "DFA&POD", "DFA<POD>",
                     " DENPOD", "DENPOD ", "DENPOD\n"] {
            XCTAssertFalse(VolumeNameValidator.isValid(name), name)
        }
    }

    /// One argv element that begins with `-` is read by `diskutil`'s option
    /// parser as a flag, not as the volume's name — refused in both the app
    /// validator and the helper's mirror.
    func testLeadingDashVolumeNamesAreRefused() {
        for name in ["-f", "--help", "-DENPOD", "-"] {
            XCTAssertFalse(VolumeNameValidator.isValid(name), name)
        }
        // A dash inside the name is a name, not an option.
        XCTAssertTrue(VolumeNameValidator.isValid("Music-2026"))
        XCTAssertTrue(VolumeNameValidator.isValid("My - Pod"))
    }

    // MARK: - failureCode

    /// A recorded failure is retired only by an explicit clear: a write that
    /// says nothing about the failure keeps it, because a record that does
    /// not mention a failure does not know it is gone.
    func testFailureCodeIsRetiredOnlyByAnExplicitClear() throws {
        try DeviceBootstrap.writeDeviceJSON(at: volumeDir,
                                            deviceName: "DenPod",
                                            version: "0.1.0",
                                            bootloader: "1.2.3",
                                            boardID: 0x3647_0001,
                                            failureCode: "E-07")
        XCTAssertEqual(DeviceBootstrap.readDeviceJSON(at: volumeDir)?.failureCode, "E-07")

        try DeviceBootstrap.writeDeviceJSON(at: volumeDir,
                                            deviceName: "DenPod",
                                            version: "0.2.0",
                                            bootloader: "1.4.0",
                                            boardID: 0x3647_0001)
        let afterPlainWrite = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: volumeDir))
        XCTAssertEqual(afterPlainWrite.failureCode, "E-07",
                       "a plain write must not erase a recorded failure")
        XCTAssertEqual(afterPlainWrite.version, "0.2.0")

        XCTAssertTrue(try DeviceBootstrap.clearFailureCode(at: volumeDir))
        let cleared = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: volumeDir))
        XCTAssertNil(cleared.failureCode)
        XCTAssertEqual(cleared.name, "DenPod")
        XCTAssertEqual(cleared.version, "0.2.0")
        XCTAssertEqual(cleared.effectiveBootloaderVersion, "1.4.0")
        XCTAssertEqual(cleared.effectiveBoardID, 0x3647_0001,
                       "the clear preserves every other field")

        XCTAssertFalse(try DeviceBootstrap.clearFailureCode(at: volumeDir),
                       "nothing to clear is not an error")
    }

    // MARK: - the shrouded LUN

    func testSyncModeUSBIsShroudedEvenWithAWholeDiskLayout() {
        let facts = RawDiskFacts(usbProductName: "DenPod Classic",
                                 usbVendorID: 0x1209, usbProductID: 0x0001,
                                 wholeDiskLayoutKnown: true)
        XCTAssertEqual(RawDiskSafety.assess(facts), .shroudedSyncLUN)
        XCTAssertNotNil(RawDiskSafety.refusalMessage(for: facts))
        XCTAssertTrue(RawDiskSafety.shroudedLUNRefusalMessage.contains("Service Mode"))
    }

    func testServiceModeUSBIsAnUnshroudedWholeDisk() {
        let facts = RawDiskFacts(usbProductName: "DenPod Service",
                                 usbVendorID: 0x1209, usbProductID: 0x0001)
        XCTAssertEqual(RawDiskSafety.assess(facts), .unshroudedWholeDisk)
        XCTAssertNil(RawDiskSafety.refusalMessage(for: facts))
    }

    func testAppleDiskModeIsWholeWhenLayoutKnownAndUnknownOtherwise() {
        let appleWhole = RawDiskFacts(usbProductName: "iPod",
                                      usbVendorID: 0x05AC, usbProductID: 0x1261,
                                      wholeDiskLayoutKnown: true)
        XCTAssertEqual(RawDiskSafety.assess(appleWhole), .unshroudedWholeDisk)

        let appleUnverified = RawDiskFacts(usbProductName: "iPod",
                                           usbVendorID: 0x05AC, usbProductID: 0x1261,
                                           wholeDiskLayoutKnown: false)
        XCTAssertEqual(RawDiskSafety.assess(appleUnverified), .unknown)
        XCTAssertNotNil(RawDiskSafety.refusalMessage(for: appleUnverified))

        let appleDFU = RawDiskFacts(usbProductName: "Apple Mobile Device (DFU Mode)",
                                    usbVendorID: 0x05AC, usbProductID: 0x1223,
                                    wholeDiskLayoutKnown: true)
        XCTAssertEqual(RawDiskSafety.assess(appleDFU), .shroudedSyncLUN)

        let appleOther = RawDiskFacts(usbProductName: "iPod",
                                      usbVendorID: 0x05AC, usbProductID: 0x129E,
                                      wholeDiskLayoutKnown: true)
        XCTAssertEqual(RawDiskSafety.assess(appleOther), .shroudedSyncLUN)

        let card = RawDiskFacts(wholeDiskLayoutKnown: true)
        XCTAssertEqual(RawDiskSafety.assess(card), .unshroudedWholeDisk)

        XCTAssertEqual(RawDiskSafety.assess(RawDiskFacts()), .unknown)
    }

    // MARK: - 0xDF + DNB1

    private func syntheticMBR() -> Data {
        var mbr = [UInt8](repeating: 0, count: 512)
        // Entry 0 (DENBOOT) and entry 1 (DENSTATE) with plausible LBAs.
        mbr[446 + 4] = 0x0B
        let entry1 = 446 + 16
        mbr[entry1 + 8] = 0x00 // start 0x40000 little-endian below
        mbr[entry1 + 9] = 0x00
        mbr[entry1 + 10] = 0x04
        mbr[entry1 + 11] = 0x00
        mbr[entry1 + 12] = 0x00 // count 0x20000
        mbr[entry1 + 13] = 0x00
        mbr[entry1 + 14] = 0x02
        mbr[entry1 + 15] = 0x00
        mbr[510] = 0x55
        mbr[511] = 0xAA
        return Data(mbr)
    }

    func testPatchedMBRTypesTheStateEntry0xDFAndNothingElse() throws {
        let mbr = syntheticMBR()
        let patched = try XCTUnwrap(StatePartitionLayout.patchedMBR(mbr))
        var expected = [UInt8](mbr)
        expected[446 + 16 + 4] = 0xDF
        XCTAssertEqual(patched, Data(expected))
        XCTAssertEqual(StatePartitionLayout.stateStartSector(in: patched), 0x0004_0000)
    }

    func testPatchedMBRRefusesANonMBR() {
        XCTAssertNil(StatePartitionLayout.patchedMBR(Data(repeating: 0, count: 511)))
        XCTAssertNil(StatePartitionLayout.patchedMBR(Data(repeating: 0, count: 512)),
                     "no 0x55AA signature, no patch")
    }

    /// What a real `diskutil partitionDisk ... DENBOOT ... DENSTATE ...
    /// JHFS+` leaves behind: only entry 0 (`0xAF`), entries 1...3 zeroed.
    private func diskutilMBR(hfsStart: UInt32) -> Data {
        var mbr = [UInt8](repeating: 0, count: 512)
        mbr[446 + 4] = 0xAF
        for (index, value) in [hfsStart, UInt32(1_000_000)].enumerated() {
            let at = 446 + 8 + index * 4
            mbr[at] = UInt8(truncatingIfNeeded: value)
            mbr[at + 1] = UInt8(truncatingIfNeeded: value >> 8)
            mbr[at + 2] = UInt8(truncatingIfNeeded: value >> 16)
            mbr[at + 3] = UInt8(truncatingIfNeeded: value >> 24)
        }
        mbr[510] = 0x55
        mbr[511] = 0xAA
        return Data(mbr)
    }

    private func littleEndian(_ bytes: [UInt8], at offset: Int) -> UInt32 {
        UInt32(bytes[offset]) | (UInt32(bytes[offset + 1]) << 8)
            | (UInt32(bytes[offset + 2]) << 16) | (UInt32(bytes[offset + 3]) << 24)
    }

    func testPatchedMBRSynthesisesEntry1ForARealDiskutilMBR() throws {
        let hfsStart: UInt32 = 396_000
        let mbr = diskutilMBR(hfsStart: hfsStart)
        let patched = try XCTUnwrap(StatePartitionLayout.patchedMBR(mbr))
        let bytes = [UInt8](patched)
        let original = [UInt8](mbr)

        XCTAssertEqual(Array(bytes[446..<462]), Array(original[446..<462]),
                       "entry 0 (the HFS+ volume) is untouched")
        XCTAssertTrue(bytes[478..<510].allSatisfy { $0 == 0 },
                      "entries 2 and 3 stay zeroed")
        XCTAssertEqual(bytes[462], 0x00, "inactive")
        XCTAssertEqual(Array(bytes[463..<466]), [0xFE, 0xFF, 0xFF], "CHS first")
        XCTAssertEqual(bytes[466], 0xDF, "DENSTATE type")
        XCTAssertEqual(Array(bytes[467..<470]), [0xFE, 0xFF, 0xFF], "CHS last")

        let expectedStart = ((hfsStart - 131_072) / 8) * 8
        XCTAssertEqual(expectedStart, 264_928)
        XCTAssertEqual(expectedStart % 8, 0, "8-sector (4 KiB) aligned")
        XCTAssertGreaterThanOrEqual(expectedStart, 262_144)
        XCTAssertLessThanOrEqual(expectedStart + 131_072, hfsStart)
        XCTAssertEqual(littleEndian(bytes, at: 470), expectedStart)
        XCTAssertEqual(littleEndian(bytes, at: 474), 131_072)
        XCTAssertEqual(StatePartitionLayout.stateStartSector(in: patched),
                       expectedStart)
        XCTAssertNotEqual(StatePartitionLayout.stateStartSector(in: patched), 0)
    }

    func testPatchedMBRRefusesARealDiskutilMBRWithTooSmallAGap() {
        // 183 MiB of decimal-megabyte reserving: 375,039 < 393,216 sectors.
        XCTAssertNil(StatePartitionLayout.patchedMBR(
            diskutilMBR(hfsStart: 375_039)))
    }

    func testEmptyBankSectorsAreValidDNB1Headers() throws {
        let (bank0, bank1) = StatePartitionLayout.emptyBankSectors()
        for (sector, sequence) in [(bank0, UInt32(1)), (bank1, UInt32(0))] {
            XCTAssertEqual(sector.count, 512)
            XCTAssertEqual([UInt8](sector.prefix(4)), Array("DNB1".utf8))
            let header = [UInt8](sector)
            XCTAssertEqual(StateLogReader.u16(header, 4), 1, "bank version")
            XCTAssertEqual(StateLogReader.u32(header, 8), sequence)
            XCTAssertEqual(StateLogReader.u32(header, 12), 512, "used = frame area offset")
            XCTAssertEqual(StateLogReader.u32(header, 16),
                           RecordCRC32C.checksum(header[0..<16]),
                           "CRC-32C over the first 16 bytes")
            XCTAssertTrue(header[20...].allSatisfy { $0 == 0 },
                          "the rest of the sector is the clean end")
        }
    }

    func testEmptyBanksOpenAsAnEmptyStateLog() throws {
        let bankSize = 65536
        let (bank0, bank1) = StatePartitionLayout.emptyBankSectors()
        var partition = Data(repeating: 0, count: bankSize * 2)
        partition.replaceSubrange(0..<512, with: bank0)
        partition.replaceSubrange(bankSize..<(bankSize + 512), with: bank1)

        let snapshot = try StateLogReader.read(data: partition, bankSize: bankSize)
        XCTAssertEqual(snapshot.activeBank, 0)
        XCTAssertEqual(snapshot.sequence, 1)
        XCTAssertEqual(snapshot.rawRecordCount, 0)
    }
}
