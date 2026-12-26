// DenPod companion app tests — Audit D: consolidated staging, sync stages,
// device-status presentation, one-click preview, Find Everywhere state and
// settings-only sync safety.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class CompanionUXTests: XCTestCase {

    // MARK: - Helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent(
                "DenPodUX-\(label)-\(UUID().uuidString)",
                isDirectory: true)
        try FileManager.default.createDirectory(
            at: url, withIntermediateDirectories: true)
        return url
    }

    private func connectedDevice(at mountURL: URL,
                                 id: String,
                                 name: String = "DenPod Classic",
                                 serviceMode: Bool = false) -> ConnectedDevice {
        ConnectedDevice(
            id: id,
            name: name,
            mountURL: mountURL,
            bsdDisk: "disk77",
            totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 2, patch: 1),
            bootloaderVersion: DenPodVersion(major: 1, minor: 4, patch: 0),
            boardID: 1,
            failureCode: nil,
            isServiceMode: serviceMode)
    }

    private func hash(_ key: String) -> ContentHash {
        ContentHash.of(data: Data(key.utf8))
    }

    /// A small valid silent WAV so Sonic DNA analysis would succeed if run.
    private func writeSilentWAV(to url: URL) throws {
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        let frames = 4_410
        let dataBytes = frames * 4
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
        append16(1)
        append16(2)
        append32(44_100)
        append32(44_100 * 4)
        append16(4)
        append16(16)
        data.append(contentsOf: Array("data".utf8))
        append32(UInt32(dataBytes))
        data.append(Data(repeating: 0, count: dataBytes))
        try data.write(to: url)
    }

    // MARK: - Canonical StagedTrack map

    func testStagedTrackRecordMapExposesSourceURLAndCompatibilityViews() async throws {
        let sandbox = try temporaryDirectory("staged")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let song = sandbox.appendingPathComponent("Song.flac")
        try Data("staged-track-bytes".utf8).write(to: song)

        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore())
        let added = await store.addFiles(urls: [song], kind: .music)
        XCTAssertEqual(added, 1)

        let track = try XCTUnwrap(store.stagedTracks.first)
        XCTAssertEqual(store.stagedTracks.count, 1)
        XCTAssertEqual(store.sourceURL(for: track.contentHash), song)
        XCTAssertEqual(store.stagedSourceURLs[track.contentHash], song)
        XCTAssertEqual(store.simulatorStagedFiles[track.contentHash], song)
        XCTAssertTrue(store.isStaged(track))

        // Re-adding the same file is deduplicated by the one record map.
        let duplicate = await store.addFiles(urls: [song], kind: .music)
        XCTAssertEqual(duplicate, 0)
        XCTAssertEqual(store.stagedTracks.count, 1)

        store.removeStagedTrack(id: track.contentHash)
        XCTAssertTrue(store.stagedTracks.isEmpty)
        XCTAssertNil(store.sourceURL(for: track.contentHash))
        XCTAssertTrue(store.stagedSourceURLs.isEmpty)
        XCTAssertFalse(store.isStaged(track))
    }

    // MARK: - SyncPreview

    func testSyncPreviewCountsActionsBytesAndContext() throws {
        let copyItem = PlanItem(action: .copy,
                                sourceHash: hash("copy"),
                                path: "Music/copy.flac",
                                bytes: 100, kind: .music)
        let reduceItem = PlanItem(action: .reduce(rate: 44_100, depth: 16),
                                  sourceHash: hash("reduce"),
                                  path: "Music/reduce.flac",
                                  bytes: 50, kind: .music)
        let convertItem = PlanItem(action: .convert,
                                   sourceHash: hash("convert"),
                                   path: "Music/convert.wma",
                                   bytes: nil, kind: .music)
        let blanketItem = PlanItem(action: .convertToAAC320,
                                   sourceHash: hash("blanket"),
                                   path: "Music/blanket.flac",
                                   bytes: nil, kind: .music)
        let removeItem = PlanItem(action: .remove,
                                  sourceHash: hash("remove"),
                                  path: "Music/remove.flac",
                                  bytes: nil, kind: .music)
        let renameItem = PlanItem(action: .rename(from: "Music/Old.flac"),
                                  sourceHash: hash("rename"),
                                  path: "Music/New.flac",
                                  bytes: nil, kind: .music)
        let refusal = PlanRefusal.caseOnlyRename(
            heldPath: "Music/Held.flac", path: "Music/held.flac")
        let warning = LyricsWarningRecord(
            trackHash: hash("lyrics"),
            lyricsPath: "Music/Lyrics.lrc",
            warning: .linesTruncated(count: 2))

        let plan = SyncPlan(
            items: [copyItem, reduceItem, convertItem, blanketItem,
                    removeItem, renameItem],
            requiredBytes: 1_500,
            freedBytes: 400,
            unknownSizes: 0,
            freeBytes: 10_000,
            refusals: [refusal],
            lyricsWarnings: [warning])

        let withSupply = LyricsPreparation(
            normalizedData: Data("[00:01.00]line".utf8),
            warnings: [.linesTruncated(count: 2)])
        let withoutSupply = LyricsPreparation(
            normalizedData: nil,
            warnings: [.noTimedLines])

        let preview = SyncPreview(
            plan: plan,
            settingsAndPlaylistsDirty: true,
            stagedLyrics: [hash("a"): withSupply, hash("b"): withoutSupply],
            stagedTrackCount: 3,
            personalLinerNotesCount: 4,
            sonicDNAProfileCount: 5,
            moodCompassEntryCount: 6,
            refusals: [refusal],
            lyricsWarnings: [warning])

        XCTAssertTrue(preview.hasPlan)
        XCTAssertEqual(preview.copyCount, 1)
        XCTAssertEqual(preview.reduceCount, 1)
        XCTAssertEqual(preview.convertCount, 2)
        XCTAssertEqual(preview.removeCount, 1)
        XCTAssertEqual(preview.renameCount, 1)
        XCTAssertEqual(preview.pendingCount, 6)
        XCTAssertEqual(preview.knownWriteBytes, 1_500)
        XCTAssertEqual(preview.freedBytes, 400)
        XCTAssertEqual(preview.spareBytes, 8_900)
        XCTAssertNil(preview.overflowBytes)
        XCTAssertFalse(preview.fitIsUnknown)
        XCTAssertEqual(preview.spareDescription, SyncPreview.byteText(8_900))
        XCTAssertTrue(preview.settingsAndPlaylistsPending)
        XCTAssertEqual(preview.stagedTrackCount, 3)
        XCTAssertEqual(preview.lyricsPreparedTrackCount, 2)
        XCTAssertEqual(preview.lyricsSupplyCount, 1)
        XCTAssertEqual(preview.personalLinerNoteCount, 4)
        XCTAssertEqual(preview.sonicDNAProfileCount, 5)
        XCTAssertEqual(preview.moodCompassEntryCount, 6)
        XCTAssertEqual(preview.refusals, [refusal])
        XCTAssertEqual(preview.lyricsWarnings, [warning])
        XCTAssertTrue(preview.hasAnyActivity)
    }

    func testSyncPreviewLabelsUnknownFitHonestly() {
        let plan = SyncPlan(
            items: [PlanItem(action: .convert,
                             sourceHash: hash("unknown"),
                             path: "Music/unknown.wma",
                             bytes: nil, kind: .music)],
            requiredBytes: 100,
            freedBytes: 0,
            unknownSizes: 1,
            freeBytes: 10_000)
        let preview = SyncPreview(
            plan: plan,
            settingsAndPlaylistsDirty: false,
            stagedLyrics: [:],
            stagedTrackCount: 1,
            personalLinerNotesCount: 0,
            sonicDNAProfileCount: 0,
            moodCompassEntryCount: 0,
            refusals: [],
            lyricsWarnings: [])
        XCTAssertTrue(preview.fitIsUnknown)
        XCTAssertEqual(preview.unknownSizes, 1)
        XCTAssertNil(preview.spareBytes)
        XCTAssertEqual(preview.spareDescription,
                       "unknown until conversion is measured")
    }

    func testSyncPreviewShowsOverflowAndNoPlanStates() {
        let overflow = SyncPlan(
            items: [PlanItem(action: .copy,
                             sourceHash: hash("big"),
                             path: "Music/big.flac",
                             bytes: 20_000, kind: .music)],
            requiredBytes: 20_000,
            freedBytes: 0,
            unknownSizes: 0,
            freeBytes: 10_000)
        let overflowPreview = SyncPreview(
            plan: overflow,
            settingsAndPlaylistsDirty: false,
            stagedLyrics: [:],
            stagedTrackCount: 1,
            personalLinerNotesCount: 0,
            sonicDNAProfileCount: 0,
            moodCompassEntryCount: 0,
            refusals: [],
            lyricsWarnings: [])
        XCTAssertEqual(overflowPreview.overflowBytes, 10_000)
        XCTAssertNil(overflowPreview.spareBytes)
        XCTAssertTrue(overflowPreview.spareDescription.contains("too much"),
                      overflowPreview.spareDescription)

        let empty = SyncPreview(
            plan: nil,
            settingsAndPlaylistsDirty: false,
            stagedLyrics: [:],
            stagedTrackCount: 0,
            personalLinerNotesCount: 0,
            sonicDNAProfileCount: 0,
            moodCompassEntryCount: 0,
            refusals: [],
            lyricsWarnings: [])
        XCTAssertFalse(empty.hasPlan)
        XCTAssertEqual(empty.pendingCount, 0)
        XCTAssertEqual(empty.spareDescription, "No plan yet")
        XCTAssertFalse(empty.hasAnyActivity)
    }

    func testStoreSyncPreviewReflectsStagedLibrary() async throws {
        let sandbox = try temporaryDirectory("store-preview")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let song = sandbox.appendingPathComponent("Preview.flac")
        try Data("preview-bytes".utf8).write(to: song)
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore())
        await store.addFiles(urls: [song], kind: .music)
        let preview = store.syncPreview
        XCTAssertFalse(preview.hasPlan)
        XCTAssertEqual(preview.stagedTrackCount, 1)
    }

    // MARK: - DeviceStatusPresentation

    func testDeviceStatusPresentationCoversNoDeviceAndAttachedStates() {
        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore())

        let none = store.deviceStatus
        XCTAssertEqual(none.title, "No DenPod")
        XCTAssertEqual(none.subtitle, "Connect via USB")
        XCTAssertNil(none.pillText)
        XCTAssertFalse(none.showsConnectionPill)
        XCTAssertEqual(none.tone, .neutral)
        XCTAssertEqual(none.systemImage, "internaldrive")

        monitor.setDevicesForTesting(
            connected: nil,
            attached: AttachedDevice(
                name: "DenPod USB",
                vendorID: 0x1209,
                productID: 0x0001,
                bsdDisks: ["disk7"],
                isMounted: false))
        let attached = store.deviceStatus
        XCTAssertEqual(attached.title, "DenPod USB")
        XCTAssertEqual(attached.pillText, "DenPod USB")
        XCTAssertEqual(attached.subtitle, "Connected over USB · volume not mounted")
        XCTAssertEqual(attached.tone, .neutral)
        XCTAssertEqual(attached.systemImage, "externaldrive.badge.exclamationmark")

        monitor.setDevicesForTesting(
            connected: nil,
            attached: AttachedDevice(
                name: "Apple DFU",
                vendorID: 0x05AC,
                productID: 0x1227,
                bsdDisks: [],
                isMounted: false,
                isDFU: true))
        let dfu = store.deviceStatus
        XCTAssertEqual(dfu.title, "Apple DFU")
        XCTAssertEqual(dfu.pillText, "Apple DFU · DFU/Recovery")
        XCTAssertEqual(dfu.tone, .error)
        XCTAssertTrue(dfu.opensUpdatesAndRepair)
        XCTAssertTrue(dfu.isServiceMode)
    }

    func testDeviceStatusPresentationUsesUnifiedConnectedAndServiceStrings() async throws {
        let sandbox = try temporaryDirectory("status")
        defer { try? FileManager.default.removeItem(at: sandbox) }

        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let device = connectedDevice(at: sandbox, id: "mock-status")
        monitor.setDevicesForTesting(connected: device, attached: nil)

        let reading = store.deviceStatus
        XCTAssertEqual(reading.title, device.name)
        XCTAssertEqual(reading.pillText, device.name)
        XCTAssertEqual(reading.subtitle, "Reading device…")
        XCTAssertEqual(reading.tone, .neutral)

        await store.refreshFromDevice()
        let upToDate = store.deviceStatus
        XCTAssertEqual(upToDate.subtitle, "Up to date")
        XCTAssertEqual(upToDate.tone, .sync)
        XCTAssertEqual(upToDate.help, "Connected to \(device.name)")

        let serviceMonitor = DeviceMonitor()
        let serviceStore = CompanionStore(
            monitor: serviceMonitor,
            secretStore: InMemorySecretStore())
        serviceMonitor.setDevicesForTesting(
            connected: connectedDevice(at: sandbox,
                                       id: "mock-service",
                                       serviceMode: true),
            attached: nil)
        let service = serviceStore.deviceStatus
        XCTAssertEqual(service.title, "DenPod Classic")
        XCTAssertEqual(service.pillText, "DenPod Classic · Service (Read-Only)")
        XCTAssertEqual(service.subtitle, "Service Mode · Read-Only")
        XCTAssertEqual(service.tone, .error)
        XCTAssertTrue(service.opensUpdatesAndRepair)
        XCTAssertTrue(service.isServiceMode)
    }

    // MARK: - SyncStage / SyncRunState monotonic progression

    func testSyncStageProgressIsMonotonicAcrossTheWholeRun() {
        let stages: [SyncStage] = [
            .preparing,
            .transferring(completed: 0, total: 4),
            .transferring(completed: 2, total: 4),
            .transferring(completed: 4, total: 4),
            .writingIndex,
            .analysing(completed: 0, total: 10),
            .analysing(completed: 5, total: 10),
            .analysing(completed: 10, total: 10),
            .finishing,
        ]
        var previous = 0.0
        for stage in stages {
            XCTAssertGreaterThanOrEqual(stage.progress, previous, "\(stage)")
            XCTAssertLessThanOrEqual(stage.progress, 1, "\(stage)")
            previous = stage.progress
        }
        XCTAssertEqual(SyncStage.preparing.progress, 0)
        XCTAssertEqual(SyncStage.transferring(completed: 4, total: 4).progress,
                       0.80, accuracy: 0.0001)
        XCTAssertEqual(SyncStage.writingIndex.progress, 0.82, accuracy: 0.0001)
        XCTAssertEqual(SyncStage.analysing(completed: 0, total: 10).progress,
                       0.84, accuracy: 0.0001)
        XCTAssertEqual(SyncStage.finishing.progress, 0.98, accuracy: 0.0001)
    }

    func testStoreProgressNeverMovesBackwardsWithinOneRun() {
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore())
        store.beginSyncRun()
        XCTAssertEqual(store.syncRunState, .preparing)
        XCTAssertEqual(store.syncProgress, 0)

        store.setSyncStage(.transferring(completed: 3, total: 4))
        let afterTransfer = store.syncProgress
        XCTAssertEqual(afterTransfer, 0.60, accuracy: 0.0001)
        XCTAssertEqual(store.syncStage, .transferring(completed: 3, total: 4))

        store.setSyncStage(.analysing(completed: 0, total: 20))
        XCTAssertGreaterThanOrEqual(store.syncProgress, afterTransfer)

        let floor = store.syncProgress
        store.setSyncStage(.preparing)
        XCTAssertEqual(store.syncProgress, floor,
                       "a lower stage must never move the bar backwards")

        store.setSyncStage(.finishing)
        store.finishSyncRun(.completed)
        XCTAssertEqual(store.syncProgress, 1)
        XCTAssertEqual(store.syncRunState, .completed)
        XCTAssertNil(store.syncStage)

        // A new run is the only place progress may reset to zero.
        store.beginSyncRun()
        XCTAssertEqual(store.syncProgress, 0)
        XCTAssertEqual(store.syncRunState, .preparing)
    }

    func testWriteProfilesDoesNotDropProgressAfterTransfersFinish() async throws {
        let sandbox = try temporaryDirectory("profile-progress")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore())
        let device = connectedDevice(at: sandbox, id: "mock-progress")
        monitor.setDevicesForTesting(connected: device, attached: nil)

        store.beginSyncRun()
        store.setSyncStage(.transferring(completed: 1, total: 1))
        let beforeProfile = store.syncProgress
        XCTAssertEqual(beforeProfile, 0.80, accuracy: 0.0001)

        let track = DenPodIndexTrack(
            contentHash: hash("not-audio"),
            path: "Music/Track.flac",
            lengthBytes: 3,
            format: .flac)
        _ = await store.writeProfiles([track],
                                      mount: sandbox,
                                      deviceID: device.id)
        XCTAssertGreaterThanOrEqual(store.syncProgress, beforeProfile)
        XCTAssertNotEqual(store.syncProgress, 0)
    }

    // MARK: - Settings-only / empty-plan sync does not analyse audio

    func testSettingsOnlySyncDoesNotRunSonicDNAAnalysis() async throws {
        let sandbox = try temporaryDirectory("settings-only")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let musicURL = sandbox.appendingPathComponent("Music/Existing.wav")
        try writeSilentWAV(to: musicURL)

        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: sandbox, id: "mock-settings-only"),
            attached: nil)
        await store.refreshFromDevice()
        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertTrue(store.currentPlan?.isEmpty == true)

        store.batteryIconVisibility = .always
        store.markSettingsChanged()
        XCTAssertTrue(store.settingsAndPlaylistsDirty)

        await store.startSync()

        let covers = sandbox.appendingPathComponent("Covers", isDirectory: true)
        let files = (try? FileManager.default.contentsOfDirectory(
            atPath: covers.path)) ?? []
        XCTAssertFalse(files.contains { $0.hasSuffix(".dna") },
                       "settings-only sync must not analyse Sonic DNA: \(files)")
        XCTAssertFalse(files.contains { $0.hasSuffix(".sim") },
                       "settings-only sync must not write match sidecars: \(files)")
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: sandbox.appendingPathComponent(".denpod/mood-compass.bin").path),
            "settings-only sync must not write the mood compass")
        XCTAssertFalse(store.statusMessage?.contains("Sonic DNA") ?? false,
                       store.statusMessage ?? "nil")
        XCTAssertFalse(store.statusMessage?.contains("failed") ?? true,
                       store.statusMessage ?? "nil")
    }

    // MARK: - LibrarySearchState (Find Everywhere)

    func testLibrarySearchStateDefaultsMutationAndFocusCounter() {
        let state = LibrarySearchState()
        XCTAssertEqual(state.query, "")
        XCTAssertEqual(state.sortOrder, .artist)
        XCTAssertEqual(state.filter, .all)
        XCTAssertEqual(state.focusRequestCount, 0)

        state.query = "miles"
        state.sortOrder = .album
        state.filter = .staged
        state.requestFocus()
        state.requestFocus()

        XCTAssertEqual(state.query, "miles")
        XCTAssertEqual(state.sortOrder, .album)
        XCTAssertEqual(state.filter, .staged)
        XCTAssertEqual(state.focusRequestCount, 2)
    }

    func testLibrarySearchStateIsOnStoreAndInjectable() {
        let state = LibrarySearchState(query: "kind of blue",
                                       sortOrder: .title,
                                       filter: .device)
        let store = CompanionStore(
            secretStore: InMemorySecretStore(),
            searchState: state)
        XCTAssertTrue(store.searchState === state)
        XCTAssertEqual(store.searchState.query, "kind of blue")
        XCTAssertEqual(store.searchState.sortOrder, .title)
        XCTAssertEqual(store.searchState.filter, .device)

        store.searchState.requestFocus()
        XCTAssertEqual(store.searchState.focusRequestCount, 1)

        let other = CompanionStore(secretStore: InMemorySecretStore())
        XCTAssertEqual(other.searchState.focusRequestCount, 0)
        XCTAssertEqual(other.searchState.query, "")
        XCTAssertFalse(other.searchState === state)
    }

    // MARK: - Visible warning summary

    func testLyricsWarningCollectionSummaryNamesTracksAndReasons() {
        let records = [
            LyricsWarningRecord(trackHash: hash("a"),
                                lyricsPath: "Music/A.lrc",
                                warning: .linesTruncated(count: 2)),
            LyricsWarningRecord(trackHash: hash("b"),
                                lyricsPath: "Music/B.lrc",
                                warning: .noTimedLines),
        ]
        let summary = records.denPodSummary
        XCTAssertTrue(summary.contains("2 tracks"), summary)
        XCTAssertTrue(summary.contains("shortened"), summary)
        XCTAssertTrue(summary.contains("no timed lines"), summary)
    }
}
