// DenPod companion app tests — Discover sidebar routing, state-log memory-pin
// import deduplication, and the mounted-volume sidecars Discover syncs
// (`.denpod/mood-compass.bin` and personal liner-note `Covers/<hex>.txt`).

import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class DiscoverSyncTests: XCTestCase {

    private func temporaryDirectory(_ label: String) throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodDiscover-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        addTeardownBlock {
            try? FileManager.default.removeItem(at: directory)
        }
        return directory
    }

    private func makeDevice(at mountURL: URL,
                            id: String = "mock-discover") -> ConnectedDevice {
        ConnectedDevice(
            id: id, name: "DenPod Classic", mountURL: mountURL,
            bsdDisk: "disk88", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil)
    }

    private func contentHash(low: UInt64) -> ContentHash {
        var bytes = [UInt8](repeating: 0, count: 32)
        for index in 0..<8 {
            bytes[index] = UInt8(truncatingIfNeeded: low >> (8 * UInt64(index)))
        }
        let hex = bytes.map { String(format: "%02x", $0) }.joined()
        return ContentHash(hex)!
    }

    private func dna(hash: UInt64,
                     bands: [UInt8] = [32, 32, 32, 32, 32, 32, 32, 32],
                     energy: UInt8 = 100,
                     dynamics: UInt8 = 100,
                     bpm: UInt8 = 120,
                     pulse: UInt8 = 100) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 0, count: 74),
                 bands: bands,
                 energy: energy,
                 dynamics: dynamics,
                 bpm: bpm,
                 pulse: pulse)
    }

    // MARK: - Sidebar

    func testDiscoverSidebarSectionIsPresentAndLabelled() {
        XCTAssertTrue(SidebarSection.allCases.contains(.discover))
        XCTAssertEqual(SidebarSection.discover.title, "Discover")
        XCTAssertFalse(SidebarSection.discover.systemImage.isEmpty)
        XCTAssertNil(DenPodLibraryPresentation.sectionKind(for: .discover))
    }

    // MARK: - memory pins import

    func testStateLogPinsImportResolvesAndDeduplicates() async throws {
        let sandbox = try temporaryDirectory("pins")
        let mount = sandbox.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)

        let lowHash: UInt64 = 0x1122_3344_5566_7788
        let track = DenPodIndexTrack(
            contentHash: contentHash(low: lowHash),
            path: "Music/Dawn Chorus.flac",
            artist: "Boards of Canada",
            album: "Geogaddi",
            title: "Dawn Chorus",
            lengthBytes: 1_000,
            durationMilliseconds: 200_000)
        XCTAssertEqual(track.contentHashLow, lowHash)
        try DenPodIndexWriter.write(
            [track],
            to: mount.appendingPathComponent(DenPodIndexWriter.fileName))

        let devicePin = DeviceMemoryPin(
            contentHashLow: lowHash,
            positionMS: 84_000,
            sequence: 7,
            isSpoken: true)
        let frame = (type: DeviceMemoryPin.stateLogRecordType,
                     key: UInt32(7),
                     payload: Data(devicePin.encodedPayload))
        let image = sandbox.appendingPathComponent("state.df")
        let partition = StateLogFormatter.encodePartition(
            bank0Frames: [frame],
            bankSize: 32 * 1024 * 1024)
        try partition.write(to: image)

        let pinStore = MemoryPinStore(
            baseURL: sandbox.appendingPathComponent("MemoryPins",
                                                    isDirectory: true))
        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            memoryPinStore: pinStore)
        store.updateFeedURL = ""
        monitor.setDevicesForTesting(
            connected: makeDevice(at: mount), attached: nil)

        _ = await store.importStateLogScrobbles(from: image)
        let imported = pinStore.loadAll()
        XCTAssertEqual(imported.count, 1)
        XCTAssertEqual(imported.first?.contentHashLow, lowHash)
        XCTAssertEqual(imported.first?.trackTitle, "Dawn Chorus")
        XCTAssertEqual(imported.first?.artist, "Boards of Canada")
        XCTAssertEqual(imported.first?.album, "Geogaddi")
        XCTAssertEqual(imported.first?.positionMS, 84_000)
        XCTAssertEqual(imported.first?.sequence, 7)
        XCTAssertEqual(imported.first?.isSpoken, true)

        // Re-importing the same state image must not duplicate the pin.
        _ = await store.importStateLogScrobbles(from: image)
        XCTAssertEqual(pinStore.loadAll().count, 1)
        // A fresh store over the same permanent directory sees one pin.
        let reopened = MemoryPinStore(
            baseURL: sandbox.appendingPathComponent("MemoryPins",
                                                    isDirectory: true))
        XCTAssertEqual(reopened.loadAll().count, 1)
    }

    // MARK: - mood compass + personal liner notes device sidecars

    func testMoodCompassTableAndPersonalLinerNotesSidecarsSync() throws {
        let sandbox = try temporaryDirectory("sidecars")
        let mount = sandbox.appendingPathComponent("mount", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)

        let profiles = [
            dna(hash: 0x101,
                bands: [0, 0, 0, 0, 255, 255, 255, 255],
                energy: 255, dynamics: 0, bpm: 180, pulse: 255),
            dna(hash: 0x202,
                bands: [255, 255, 255, 0, 0, 0, 0, 0],
                energy: 0, dynamics: 255, bpm: 50, pulse: 0),
        ]
        let written = try CompanionStore.writeMoodCompassTable(
            for: profiles, to: mount)
        XCTAssertEqual(written, 2)
        let loaded = try XCTUnwrap(MoodCompassTable.load(from: mount))
        XCTAssertEqual(
            loaded,
            MoodCompassTable(entries: profiles.map {
                MoodEntry(hash: $0.hash, coordinate: MoodCompass.map($0))
            }))
        // Fewer than two profiles leaves the existing table alone.
        XCTAssertEqual(
            try CompanionStore.writeMoodCompassTable(
                for: [profiles[0]], to: mount),
            0)

        let hashA = contentHash(low: 0xAAAA_BBBB_CCCC_DDDD)
        let hashB = contentHash(low: 0x1111_2222_3333_4444)
        let trackA = DenPodIndexTrack(
            contentHash: hashA,
            path: "Music/The Rainbow.flac",
            artist: "Talk Talk",
            album: "Spirit of Eden",
            title: "The Rainbow",
            lengthBytes: 1_000,
            durationMilliseconds: 200_000)
        let trackB = DenPodIndexTrack(
            contentHash: hashB,
            path: "Music/Eden.flac",
            artist: "Talk Talk",
            album: "Spirit of Eden",
            title: "Eden",
            lengthBytes: 1_000,
            durationMilliseconds: 200_000)
        try DenPodIndexWriter.write(
            [trackA, trackB],
            to: mount.appendingPathComponent(DenPodIndexWriter.fileName))

        let notesStore = PersonalLinerNotesStore(
            baseURL: sandbox.appendingPathComponent("LinerNotes",
                                                    isDirectory: true))
        let trackNote = PersonalLinerNote(
            subject: .track(contentHashHex: hashA.hex),
            story: "A track-specific story for The Rainbow.")
        let albumNote = PersonalLinerNote(
            subject: .album(artist: "Talk Talk", title: "Spirit of Eden"),
            story: "The album story belongs on every track without its own note.")
        try notesStore.save(trackNote)
        try notesStore.save(albumNote)

        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            personalLinerNotesStore: notesStore)
        store.updateFeedURL = ""

        let synced = store.syncPersonalLinerNotes(
            to: mount, store: notesStore)
        XCTAssertEqual(synced, 2)

        let trackAContent = try Data(contentsOf:
            PersonalLinerNotesStore.sidecarURL(
                forHash: trackA.contentHashLow, mount: mount))
        XCTAssertEqual(trackAContent,
                       PersonalLinerNotesStore.formatForDevice(trackNote))

        let trackBContent = try Data(contentsOf:
            PersonalLinerNotesStore.sidecarURL(
                forHash: trackB.contentHashLow, mount: mount))
        XCTAssertEqual(trackBContent,
                       PersonalLinerNotesStore.formatForDevice(albumNote))
    }
}
