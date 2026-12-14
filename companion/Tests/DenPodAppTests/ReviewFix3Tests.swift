// DenPod companion app tests — regression coverage for playlist dirty-state
// authority being scoped to the connected device: dirty edits on device A must
// never suppress hydration of device B's playlists or let a later sync delete
// B's `.m3u` files, while same-device edits still survive reload and sync.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class ReviewFix3Tests: XCTestCase {

    // MARK: - helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent(
                "DenPodReviewFix3-\(label)-\(UUID().uuidString)",
                isDirectory: true)
        try FileManager.default.createDirectory(at: url,
                                                withIntermediateDirectories: true)
        return url
    }

    private func connectedDevice(at mountURL: URL,
                                 id: String) -> ConnectedDevice {
        ConnectedDevice(
            id: id, name: "DenPod Classic", mountURL: mountURL,
            bsdDisk: "disk77", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil)
    }

    private func makeStore(monitor: DeviceMonitor) -> CompanionStore {
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore())
        store.updateFeedURL = ""
        return store
    }

    // MARK: - QA8: playlist dirty authority is device-scoped

    func testDirtyPlaylistEditsOnDeviceADoNotSuppressOrOverwriteDeviceBPlaylists() async throws {
        let sandbox = try temporaryDirectory("device-switch")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceAURL = sandbox.appendingPathComponent("device-a", isDirectory: true)
        let deviceBURL = sandbox.appendingPathComponent("device-b", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceAURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: deviceBURL,
                                                withIntermediateDirectories: true)

        try PlaylistDirectory.sync([
            DenPodPlaylist(name: "A Keep", trackPaths: ["Music/a1.flac"]),
            DenPodPlaylist(name: "A Delete", trackPaths: ["Music/a2.flac"]),
            DenPodPlaylist(name: "A Rename", trackPaths: ["Music/a3.flac"]),
        ], to: deviceAURL)
        try PlaylistDirectory.sync([
            DenPodPlaylist(name: "B Keep", trackPaths: ["Music/b1.flac"]),
            DenPodPlaylist(name: "B Untouched", trackPaths: ["Music/b2.flac"]),
        ], to: deviceBURL)
        try DeviceSettingsStore.write(
            DeviceSettings(volume255: 73, updatedUnixSeconds: 12_345),
            to: deviceBURL)

        let bKeepURL = PlaylistDirectory.directoryURL(for: deviceBURL)
            .appendingPathComponent("B Keep.m3u")
        let bUntouchedURL = PlaylistDirectory.directoryURL(for: deviceBURL)
            .appendingPathComponent("B Untouched.m3u")
        let bKeepBytes = try Data(contentsOf: bKeepURL)
        let bUntouchedBytes = try Data(contentsOf: bUntouchedURL)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceAURL, id: "device-A"),
            attached: nil)
        await store.refreshFromDevice()
        XCTAssertEqual(store.playlists.map(\.name),
                       ["A Delete", "A Keep", "A Rename"])

        // Dirty edits made while device A is connected.
        let deleteID = try XCTUnwrap(
            store.playlists.first { $0.name == "A Delete" }?.id)
        store.deletePlaylist(id: deleteID)
        let renameID = try XCTUnwrap(
            store.playlists.first { $0.name == "A Rename" }?.id)
        XCTAssertNil(store.renamePlaylist(id: renameID, to: "A Renamed"))
        store.addPlaylist(name: "A Extra", trackPaths: ["Music/a4.flac"])
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
        XCTAssertEqual(store.playlists.map(\.name),
                       ["A Extra", "A Keep", "A Renamed"])

        // Swap to device B without syncing A. B's playlists must hydrate
        // cleanly instead of inheriting A's dirty authority.
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceBURL, id: "device-B"),
            attached: nil)
        await store.refreshFromDevice()

        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertEqual(store.playlists.map(\.name),
                       ["B Keep", "B Untouched"],
                       "device B's playlists must hydrate untouched")
        XCTAssertEqual(store.playlists.first { $0.name == "B Keep" }?.trackPaths,
                       ["Music/b1.flac"])
        XCTAssertFalse(store.settingsAndPlaylistsDirty,
                       "device A's dirty playlist edits must not carry to B")
        XCTAssertEqual(store.volume255, 73, "device B's settings hydrate")

        // Force the next sync to write settings and playlists to B. With the
        // stale dirty flag gone, the hydrated B list is written and no B
        // playlist file is deleted; A's list never reaches B.
        store.markSettingsChanged()
        await store.startSync()

        XCTAssertEqual(try PlaylistDirectory.readAll(from: deviceBURL).map(\.name),
                       ["B Keep", "B Untouched"])
        XCTAssertEqual(try Data(contentsOf: bKeepURL), bKeepBytes)
        XCTAssertEqual(try Data(contentsOf: bUntouchedURL), bUntouchedBytes)
        let installed = try FileManager.default.contentsOfDirectory(
            atPath: PlaylistDirectory.directoryURL(for: deviceBURL).path)
            .filter { $0.hasSuffix(".m3u") || $0.hasSuffix(".m3u8") }
        XCTAssertEqual(Set(installed), ["B Keep.m3u", "B Untouched.m3u"],
                       "device A's playlist files must never be written to B")
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
    }

    func testSameDeviceDirtyPlaylistEditsSurviveReloadAndSync() async throws {
        let sandbox = try temporaryDirectory("same-device")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try PlaylistDirectory.sync([
            DenPodPlaylist(name: "Keep", trackPaths: ["Music/old.flac"]),
            DenPodPlaylist(name: "Delete Me", trackPaths: ["Music/gone.flac"]),
            DenPodPlaylist(name: "Rename Me", trackPaths: ["Music/move.flac"]),
        ], to: deviceURL)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "device-A"),
            attached: nil)
        await store.refreshFromDevice()

        let deleteID = try XCTUnwrap(
            store.playlists.first { $0.name == "Delete Me" }?.id)
        store.deletePlaylist(id: deleteID)
        let renameID = try XCTUnwrap(
            store.playlists.first { $0.name == "Rename Me" }?.id)
        XCTAssertNil(store.renamePlaylist(id: renameID, to: "Renamed"))
        let keepID = try XCTUnwrap(
            store.playlists.first { $0.name == "Keep" }?.id)
        store.addTrack("Music/new.flac", toPlaylistID: keepID)
        store.addPlaylist(name: "Fresh", trackPaths: ["Music/fresh.flac"])
        let expectedNames = ["Fresh", "Keep", "Renamed"]
        XCTAssertEqual(store.playlists.map(\.name), expectedNames)
        XCTAssertTrue(store.settingsAndPlaylistsDirty)

        // A reload while the same device is connected must keep the dirty
        // local list rather than re-hydrating the old device list.
        await store.refreshFromDevice()
        XCTAssertEqual(store.playlists.map(\.name), expectedNames)
        XCTAssertEqual(store.playlists.first { $0.name == "Keep" }?.trackPaths,
                       ["Music/old.flac", "Music/new.flac"])
        XCTAssertFalse(store.playlists.contains { $0.name == "Delete Me" })
        XCTAssertFalse(store.playlists.contains { $0.name == "Rename Me" })
        XCTAssertTrue(store.settingsAndPlaylistsDirty)

        await store.startSync()
        let onDevice = try PlaylistDirectory.readAll(from: deviceURL)
        XCTAssertEqual(onDevice.map(\.name), expectedNames)
        XCTAssertEqual(onDevice.first { $0.name == "Keep" }?.trackPaths,
                       ["Music/old.flac", "Music/new.flac"])
        XCTAssertFalse(onDevice.contains { $0.name == "Delete Me" })
        XCTAssertFalse(onDevice.contains { $0.name == "Rename Me" })
        XCTAssertFalse(store.settingsAndPlaylistsDirty)

        // Clean reload after the sync hydrates the persisted edited list.
        await store.refreshFromDevice()
        XCTAssertEqual(store.playlists.map(\.name), expectedNames)
    }

    func testDisconnectClearsDeviceBoundPlaylistDirtyAndReconnectHydrates() async throws {
        let sandbox = try temporaryDirectory("disconnect")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try PlaylistDirectory.sync([
            DenPodPlaylist(name: "Original", trackPaths: ["Music/one.flac"]),
        ], to: deviceURL)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "device-A"),
            attached: nil)
        await store.refreshFromDevice()

        store.addPlaylist(name: "Local Edit", trackPaths: ["Music/two.flac"])
        XCTAssertTrue(store.settingsAndPlaylistsDirty)

        monitor.setDevicesForTesting(connected: nil, attached: nil)
        await store.refreshFromDevice()
        XCTAssertFalse(store.settingsAndPlaylistsDirty,
                       "disconnecting must clear device-bound playlist dirty state")

        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "device-A"),
            attached: nil)
        await store.refreshFromDevice()
        XCTAssertEqual(store.playlists.map(\.name), ["Original"],
                       "reconnecting hydrates the device's own playlist list")
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
        XCTAssertEqual(try PlaylistDirectory.readAll(from: deviceURL).map(\.name),
                       ["Original"])
    }
}
