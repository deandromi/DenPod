// DenPod companion app tests — integration UI helpers and the storage sheet.
//
// The storage sheet is a pure view over `CompanionStore.storageBreakdown`; its
// bar arithmetic is factored into `StorageBreakdownFormatting` so the clamping,
// percentages and count labels can be checked without a window. The store test
// below proves the sheet's input is populated from a real mounted volume,
// including the `Covers/` files the snapshot does not carry as entries.

import SwiftUI
import XCTest
@testable import DenPodApp
import DenPodCompanion

@MainActor
final class IntegrationUIBTests: XCTestCase {

    // MARK: - Formatting helpers

    func testFractionsClampAndNeverDivideByZero() {
        XCTAssertEqual(StorageBreakdownFormatting.fraction(bytes: 0, total: 100), 0)
        XCTAssertEqual(StorageBreakdownFormatting.fraction(bytes: 25, total: 100),
                       0.25, accuracy: 0.0001)
        XCTAssertEqual(StorageBreakdownFormatting.fraction(bytes: 100, total: 100), 1)
        XCTAssertEqual(StorageBreakdownFormatting.fraction(bytes: 150, total: 100), 1)
        XCTAssertEqual(StorageBreakdownFormatting.fraction(bytes: 50, total: 0), 0)
        XCTAssertEqual(StorageBreakdownFormatting.fraction(bytes: UInt64.max, total: 1), 1)
    }

    func testPercentagesRoundAndClamp() {
        XCTAssertEqual(StorageBreakdownFormatting.percentText(bytes: 0, total: 100), "0%")
        XCTAssertEqual(StorageBreakdownFormatting.percentText(bytes: 25, total: 100), "25%")
        XCTAssertEqual(StorageBreakdownFormatting.percentText(bytes: 1, total: 3), "33%")
        XCTAssertEqual(StorageBreakdownFormatting.percentText(bytes: 2, total: 3), "67%")
        XCTAssertEqual(StorageBreakdownFormatting.percentText(bytes: 300, total: 100), "100%")
        XCTAssertEqual(StorageBreakdownFormatting.percentText(bytes: 10, total: 0), "0%")
    }

    func testCountsAndKindLabelsCoverEveryLibraryKind() {
        XCTAssertEqual(StorageBreakdownFormatting.fileCountText(0), "0 files")
        XCTAssertEqual(StorageBreakdownFormatting.fileCountText(1), "1 file")
        XCTAssertEqual(StorageBreakdownFormatting.fileCountText(4), "4 files")
        XCTAssertEqual(StorageBreakdownFormatting.coverCountText(0), "0 covers")
        XCTAssertEqual(StorageBreakdownFormatting.coverCountText(1), "1 cover")
        XCTAssertEqual(StorageBreakdownFormatting.coverCountText(3), "3 covers")

        XCTAssertEqual(
            LibraryKind.designOrder.map(StorageBreakdownFormatting.kindTitle),
            ["Music", "Games", "Settings", "Podcasts", "Audiobooks"])
        for kind in LibraryKind.allCases {
            XCTAssertFalse(StorageBreakdownFormatting.kindSystemImage(kind).isEmpty)
        }

        XCTAssertFalse(StorageBreakdownFormatting.byteCount(0).isEmpty)
        XCTAssertFalse(StorageBreakdownFormatting.byteCount(UInt64.max).isEmpty)
    }

    // MARK: - Sheet wiring

    func testStorageBreakdownViewShowsFromConnectedSnapshotAndCovers() async throws {
        let sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodStorageUI-\(UUID().uuidString)",
                                    isDirectory: true)
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let musicDir = deviceURL.appendingPathComponent("Music/Album", isDirectory: true)
        let coversDir = deviceURL.appendingPathComponent("Covers", isDirectory: true)
        try FileManager.default.createDirectory(at: musicDir,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: coversDir,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: sandbox) }

        let musicBytes = 2_048
        let coverBytes = 512
        try Data(repeating: 0x41, count: musicBytes)
            .write(to: musicDir.appendingPathComponent("Track.flac"))
        try Data(repeating: 0x42, count: coverBytes)
            .write(to: coversDir.appendingPathComponent("cover-a.img"))

        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore())
        store.updateFeedURL = ""
        let device = ConnectedDevice(
            id: "mock-storage-ui",
            name: "DenPod Classic",
            mountURL: deviceURL,
            bsdDisk: "disk99",
            totalBytes: 100_000,
            freeBytes: 97_440,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1,
            failureCode: nil)
        monitor.setDevicesForTesting(connected: device, attached: nil)

        _ = StorageBreakdownView().environment(store)
        XCTAssertNil(store.storageBreakdown)

        await store.refreshFromDevice()

        let breakdown = try XCTUnwrap(store.storageBreakdown)
        XCTAssertEqual(breakdown.entryCount, 1)
        XCTAssertEqual(breakdown.bytes(for: .music), UInt64(musicBytes))
        XCTAssertEqual(breakdown.coverFileCount, 1)
        XCTAssertEqual(breakdown.coverBytes, UInt64(coverBytes))
        XCTAssertEqual(breakdown.totalBytes, UInt64(musicBytes + coverBytes))
        XCTAssertEqual(breakdown.largestAlbums.first?.album, "Album")
        _ = StorageBreakdownView().environment(store)
    }
}
