// DenPod companion tests — lyrics through the whole stack.
//
// The companion core's `LyricsTests` proves the normaliser, the plan and the
// executor against each other. This file proves the app's half: `addFiles`
// finding the sidecar beside a staged file, the plan gaining its `.lrc` line,
// the sync writing the normalised bytes beside the track on the volume, and
// the warning reaching the store when the source was over the device's caps.
// The fixture is the same shape as `EndToEndSyncAndUpdateTests`': a real
// temporary library and a real temporary volume, nothing mocked.

import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class LyricsSyncTests: XCTestCase {

    nonisolated(unsafe) private var sandbox: URL!
    nonisolated(unsafe) private var deviceURL: URL!
    nonisolated(unsafe) private var libraryURL: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-lyrics-e2e-\(UUID().uuidString)",
                                    isDirectory: true)
        deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        libraryURL = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: libraryURL,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let sandbox { try? FileManager.default.removeItem(at: sandbox) }
        try super.tearDownWithError()
    }

    private func makeStore() -> CompanionStore {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        monitor.setDevicesForTesting(
            connected: ConnectedDevice(
                id: "mock-disk", name: "DenPod Classic",
                mountURL: deviceURL, bsdDisk: "disk99",
                totalBytes: 2_000_000_000, freeBytes: 1_000_000_000,
                version: DenPodVersion(major: 0, minor: 1, patch: 0),
                bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
                boardID: 1, failureCode: nil),
            attached: nil)
        return store
    }

    private func writeLibraryFile(_ name: String, _ text: String) throws -> URL {
        let url = libraryURL.appendingPathComponent(name)
        try Data(text.utf8).write(to: url)
        return url
    }

    /// A sidecar beside a staged track is planned, warned about when it is
    /// over the device's caps, and written beside the track — normalised, so
    /// the device's own parser shows exactly what the plan promised.
    func testSidecarLyricsArePlannedWarnedAndSynced() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        let audio = try writeLibraryFile("Song.flac", "fake-flac-bytes")
        // Eight timed lines past the device's line cap.
        let lineCount = DenPodLyrics.maxLines + 8
        let sidecarText = (0..<lineCount).map { index in
            String(format: "[%02d:%02d.00]line%d", index / 60, index % 60,
                   index)
        }.joined(separator: "\n")
        _ = try writeLibraryFile("Song.lrc", sidecarText)

        await store.addFiles(urls: [audio], kind: .music)

        // The plan names both files, and the count §7.6 shows includes both.
        XCTAssertEqual(store.currentPlan?.items.map(\.path),
                       ["Music/Song.flac", "Music/Song.lrc"])
        XCTAssertEqual(store.pendingCount, 2)
        XCTAssertEqual(store.lyricsWarnings.map(\.warning),
                       [.linesDroppedBeyondCap(dropped: 8)])
        XCTAssertEqual(store.lyricsWarnings.first?.lyricsPath, "Music/Song.lrc")

        await store.startSync()

        let written = try Data(contentsOf: deviceURL
            .appendingPathComponent("Music/Song.lrc"))
        let text = String(decoding: written, as: UTF8.self)
        let lines = text.split(separator: "\n",
                               omittingEmptySubsequences: true)
        let last = DenPodLyrics.maxLines - 1
        XCTAssertEqual(lines.count, DenPodLyrics.maxLines)
        XCTAssertEqual(lines.first, "[00:00.000]line0")
        XCTAssertEqual(String(lines.last ?? ""),
                       String(format: "[%02d:%02d.000]line%d", last / 60,
                              last % 60, last))
        XCTAssertLessThanOrEqual(written.count,
                                 DenPodLyrics.maxScratchBytes)
        XCTAssertEqual(store.pendingCount, 0)
        XCTAssertTrue(store.lastFailures.isEmpty)
    }

    /// A sidecar with no timed line supplies nothing and says so: the plan
    /// carries the audio alone, and no `.lrc` appears on the volume.
    func testUntimedSidecarSuppliesNothingAndSaysSo() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        let audio = try writeLibraryFile("Song.flac", "fake-flac-bytes")
        _ = try writeLibraryFile("Song.lrc", "just words\nmore words")

        await store.addFiles(urls: [audio], kind: .music)

        XCTAssertEqual(store.currentPlan?.items.map(\.path),
                       ["Music/Song.flac"])
        XCTAssertEqual(store.lyricsWarnings.map(\.warning), [.noTimedLines])

        await store.startSync()

        XCTAssertFalse(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Song.lrc").path))
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Song.flac").path))
    }
}
