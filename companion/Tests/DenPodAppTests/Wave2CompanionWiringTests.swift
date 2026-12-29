// DenPod companion app tests — the Wave 2 wiring: playback speed in the
// store, the On-the-Go (state-log type 10, key 1) import helpers, the watch
// folder actions and the batch Sonic DNA controls.
//
// Every test runs against a `CompanionStore` created under XCTest, so the
// store's stores (watch-folder config, batch cache, mixtape imports) redirect
// into the per-test temporary root and never touch the person's real files.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class Wave2CompanionWiringTests: XCTestCase {

    // MARK: - helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWave2-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        return directory
    }

    /// A tiny, valid 1-second stereo PCM WAV — enough for the stager and the
    /// batch analyzer to read for real.
    private func makeSilentWAV(at url: URL) throws {
        let frames = 44_100                  // 1 s at 44.1 kHz
        let dataBytes = frames * 4           // stereo, 16-bit
        var data = Data()

        func append16(_ value: UInt16) {
            data.append(UInt8(value & 0xFF))
            data.append(UInt8((value >> 8) & 0xFF))
        }
        func append32(_ value: UInt32) {
            data.append(UInt8(value & 0xFF))
            data.append(UInt8((value >> 8) & 0xFF))
            data.append(UInt8((value >> 16) & 0xFF))
            data.append(UInt8((value >> 24) & 0xFF))
        }

        data.append(contentsOf: Array("RIFF".utf8))
        append32(UInt32(36 + dataBytes))
        data.append(contentsOf: Array("WAVEfmt ".utf8))
        append32(16)
        append16(1)                          // PCM
        append16(2)                          // channels
        append32(44_100)
        append32(44_100 * 4)                 // byte rate
        append16(4)                          // block align
        append16(16)                         // bits per sample
        data.append(contentsOf: Array("data".utf8))
        append32(UInt32(dataBytes))
        data.append(Data(repeating: 0, count: dataBytes))

        try data.write(to: url)
    }

    /// A state-log snapshot whose only record is the On-the-Go list.
    private func onTheGoSnapshot(hashes: [UInt64]) throws -> StateLogSnapshot {
        var payload = [UInt8](repeating: 0, count: 8 + hashes.count * 8)
        RecordBytes.put(UInt32(1), into: &payload, at: 0)
        RecordBytes.put(UInt16(hashes.count), into: &payload, at: 4)
        RecordBytes.put(UInt16(0), into: &payload, at: 6)
        for (index, hash) in hashes.enumerated() {
            RecordBytes.put(hash, into: &payload, at: 8 + index * 8)
        }
        let partition = StateLogFormatter.encodePartition(
            bank0Frames: [(type: 10, key: 1, payload: Data(payload))],
            bankSize: 65536)
        return try StateLogReader.read(data: partition, bankSize: 65536)
    }

    private func indexTrack(hex: String, path: String, title: String,
                            artist: String = "Artist") -> DenPodIndexTrack {
        DenPodIndexTrack(
            contentHash: ContentHash(hex)!,
            path: path,
            artist: artist,
            album: "Album",
            title: title,
            lengthBytes: 1_000,
            durationMilliseconds: 61_000)
    }

    // MARK: - playback speed in the store

    func testPlaybackSpeedPropertyMarksItsDirtyField() {
        let store = CompanionStore()
        XCTAssertEqual(store.playbackSpeed, .normal)
        store.playbackSpeed = .fast
        XCTAssertEqual(store.playbackSpeed, .fast)
        XCTAssertTrue(store.dirtySettingsFields.contains(.playbackSpeed))
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
    }

    func testPlaybackSpeedEnumMatchesTheFirmwareWireDomain() {
        // settings.bin byte 36 accepts exactly the firmware's five levels.
        XCTAssertEqual(DevicePlaybackSpeed.allCases.map(\.rawValue), [0, 1, 2, 3, 4])
        XCTAssertEqual(DevicePlaybackSpeed.allCases.map(\.displayName),
                       ["1.0x", "0.85x", "1.15x", "1.25x", "1.5x"])
        XCTAssertNil(DevicePlaybackSpeed(rawValue: 5))
    }

    // MARK: - On-the-Go import

    func testOnTheGoHashesSurfaceFromTheRetainedSnapshot() throws {
        let store = CompanionStore()
        XCTAssertTrue(store.onTheGoHashes.isEmpty)

        let hashes: [UInt64] = [0xAAAA, 0xBBBB, 0xCCCC]
        store.lastStateLogSnapshot = try onTheGoSnapshot(hashes: hashes)
        XCTAssertEqual(store.onTheGoHashes, hashes)
    }

    func testImportOnTheGoAsPlaylistResolvesIndexPathsInPlayOrder() throws {
        let store = CompanionStore()
        let trackA = indexTrack(hex: String(repeating: "a", count: 64),
                                path: "Music/Album/01 A.mp3", title: "A")
        let trackB = indexTrack(hex: String(repeating: "b", count: 64),
                                path: "Music/Album/02 B.mp3", title: "B")
        let unknown: UInt64 = 0xDEAD_BEEF_CAFE_F00D
        store.lastStateLogSnapshot = try onTheGoSnapshot(
            hashes: [trackA.contentHashLow, unknown, trackB.contentHashLow])
        store.lastHistoryIndexTracks = [trackA, trackB]

        let error = store.importOnTheGoAsPlaylist(name: "On-the-Go")
        XCTAssertNil(error)
        XCTAssertEqual(store.playlists.count, 1)
        XCTAssertEqual(store.playlists[0].name, "On-the-Go")
        XCTAssertEqual(store.playlists[0].trackPaths,
                       ["Music/Album/01 A.mp3", "Music/Album/02 B.mp3"])
        XCTAssertTrue(store.playlistsDirty)
        XCTAssertEqual(store.statusMessage?.contains("1 not in the library index"), true)
    }

    func testImportOnTheGoAsPlaylistDerivesAUniqueNameOnCollision() throws {
        let store = CompanionStore()
        let trackA = indexTrack(hex: String(repeating: "a", count: 64),
                                path: "Music/A.mp3", title: "A")
        store.lastStateLogSnapshot = try onTheGoSnapshot(
            hashes: [trackA.contentHashLow])
        store.lastHistoryIndexTracks = [trackA]
        store.addPlaylist(name: "On-the-Go", trackPaths: ["Music/Existing.mp3"])

        XCTAssertNil(store.importOnTheGoAsPlaylist(name: "On-the-Go"))
        XCTAssertEqual(store.playlists.map(\.name), ["On-the-Go", "On-the-Go 2"])
    }

    func testImportOnTheGoWithNothingImportedReportsCalmly() {
        let store = CompanionStore()
        let error = store.importOnTheGoAsPlaylist(name: "On-the-Go")
        XCTAssertEqual(error, "The device has no On-the-Go playlist to import.")
        XCTAssertTrue(store.playlists.isEmpty)
        XCTAssertNil(store.importOnTheGoAsMixtape(title: "Nope"))
    }

    func testImportOnTheGoAsMixtapeWritesADocument() throws {
        let store = CompanionStore()
        let trackA = indexTrack(hex: String(repeating: "a", count: 64),
                                path: "Music/A.mp3", title: "A")
        let trackB = indexTrack(hex: String(repeating: "b", count: 64),
                                path: "Music/B.mp3", title: "B")
        store.lastStateLogSnapshot = try onTheGoSnapshot(
            hashes: [trackA.contentHashLow, trackB.contentHashLow])
        store.lastHistoryIndexTracks = [trackA, trackB]

        let document = store.importOnTheGoAsMixtape(title: "Road Tape")
        let unwrapped = try XCTUnwrap(document)
        XCTAssertEqual(unwrapped.title, "Road Tape")
        XCTAssertEqual(unwrapped.sideA.count + unwrapped.sideB.count, 2)
        XCTAssertEqual(unwrapped.sideA[0].contentHashHex, trackA.contentHash.hex)

        let files = try FileManager.default.contentsOfDirectory(
            atPath: store.onTheGoMixtapeDirectory.path)
        XCTAssertEqual(files.count, 1)
        XCTAssertTrue(files[0].hasSuffix(".denpod-mixtape"))
        XCTAssertEqual(store.statusMessage?.contains(".denpod-mixtape"), true)
    }

    // MARK: - watch folder

    func testWatchFolderScanFillsTheInboxAndKeepsItUntilImport() async throws {
        let store = CompanionStore()
        let folder = try temporaryDirectory("watch")
        defer { try? FileManager.default.removeItem(at: folder) }
        // The scanner filters on the extension, not the content.
        try Data(repeating: 0xAB, count: 128).write(
            to: folder.appendingPathComponent("one.mp3"))
        try Data(repeating: 0xCD, count: 256).write(
            to: folder.appendingPathComponent("two.flac"))
        try Data(repeating: 0xEF, count: 8).write(
            to: folder.appendingPathComponent("notes.txt"))

        await store.setWatchFolder(folder, mode: .manual)
        XCTAssertEqual(store.watchFolderConfig?.mode, .manual)
        XCTAssertFalse(store.isWatchingFolderAutomatically)

        await store.scanWatchFolderNow()
        XCTAssertEqual(store.watchInboxURLs.count, 2)

        // Not imported yet, so the un-committed diff still lists them.
        await store.scanWatchFolderNow()
        XCTAssertEqual(store.watchInboxURLs.count, 2)
    }

    func testWatchFolderImportStagesTracksAndCommitsTheSnapshot() async throws {
        let store = CompanionStore()
        let folder = try temporaryDirectory("inbox")
        defer { try? FileManager.default.removeItem(at: folder) }
        let wav = folder.appendingPathComponent("tone.wav")
        try makeSilentWAV(at: wav)

        await store.setWatchFolder(folder, mode: .manual)
        await store.scanWatchFolderNow()
        XCTAssertEqual(store.watchInboxURLs.count, 1)

        await store.importWatchFolderInbox()
        XCTAssertEqual(store.stagedTracks.count, 1)
        XCTAssertTrue(store.watchInboxURLs.isEmpty)

        // The snapshot was committed with the import, so a rescan is clean.
        await store.scanWatchFolderNow()
        XCTAssertTrue(store.watchInboxURLs.isEmpty)
    }

    func testWatchFolderAutomaticModeStartsAndStopsWithTheChoice() async throws {
        let store = CompanionStore()
        let folder = try temporaryDirectory("auto")
        defer { try? FileManager.default.removeItem(at: folder) }

        await store.setWatchFolder(folder, mode: .automatic)
        XCTAssertEqual(store.watchFolderConfig?.mode, .automatic)
        XCTAssertTrue(store.isWatchingFolderAutomatically)

        await store.setWatchFolderMode(.manual)
        XCTAssertEqual(store.watchFolderConfig?.mode, .manual)
        XCTAssertFalse(store.isWatchingFolderAutomatically)
    }

    func testWatchFolderConfigPersistsAcrossLoads() async throws {
        let store = CompanionStore()
        let folder = try temporaryDirectory("persist")
        defer { try? FileManager.default.removeItem(at: folder) }

        await store.setWatchFolder(folder, mode: .manual)
        store.watchFolderConfig = nil
        await store.loadWatchFolderState()
        XCTAssertEqual(store.watchFolderConfig?.folderPath,
                       folder.standardizedFileURL.path)
        XCTAssertEqual(store.watchFolderConfig?.mode, .manual)
    }

    // MARK: - batch Sonic DNA

    func testBatchBudgetAndIdleControlsAreSafe() async {
        let store = CompanionStore()
        await store.setBatchBudget(.quiet)
        XCTAssertEqual(store.batchAnalysisBudget, .quiet)
        await store.pauseBatchSonicDNA()
        await store.resumeBatchSonicDNA()
        await store.cancelBatchSonicDNA()
        XCTAssertNil(store.batchAnalysisProgress)
    }

    func testStartBatchWithAnEmptyLibraryReportsCalmly() async {
        let store = CompanionStore()
        await store.startBatchSonicDNA(budget: .balanced)
        XCTAssertNil(store.batchAnalysisProgress)
        XCTAssertEqual(store.batchAnalysisStatus,
                       "No readable audio files in the library to analyze.")
    }

    func testBatchAnalyzesAStagedTrackToCompletion() async throws {
        let store = CompanionStore()
        let folder = try temporaryDirectory("batch")
        defer { try? FileManager.default.removeItem(at: folder) }
        let wav = folder.appendingPathComponent("tone.wav")
        try makeSilentWAV(at: wav)

        let staged = await store.addFiles(urls: [wav], kind: .music)
        XCTAssertEqual(staged, 1)

        await store.startBatchSonicDNA(budget: .quiet)
        let progress = try XCTUnwrap(store.batchAnalysisProgress)
        XCTAssertEqual(progress.total, 1)
        XCTAssertEqual(progress.completed, 1)
        XCTAssertFalse(progress.isRunning)
        XCTAssertFalse(progress.isCancelled)
        XCTAssertNotNil(store.batchAnalysisStatus)
    }
}
