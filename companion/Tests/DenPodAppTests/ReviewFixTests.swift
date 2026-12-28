// DenPod companion app tests — regression coverage for the companion code
// review fixes: playlist reload authority, pending-removal identity and device
// scoping, duplicate-hash removal selection, lyrics opt-in/timed priority,
// cancelled-sync index failures, podcast staging/identity/persistence,
// environment feed persistence, folder import, test isolation and artwork
// status counts.

import CoreGraphics
import Foundation
import ImageIO
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

private final class ReviewHTTPTransport: HTTPTransport, @unchecked Sendable {
    private let lock = NSLock()
    private var recorded: [URLRequest] = []
    private let handler: @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)

    init(handler: @escaping @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)) {
        self.handler = handler
    }

    var requestCount: Int {
        lock.withLock { recorded.count }
    }

    var requestedPaths: [String] {
        lock.withLock { recorded.compactMap { $0.url?.path } }
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        lock.withLock { recorded.append(request) }
        return try handler(request)
    }
}

private func reviewResponse(_ request: URLRequest,
                            status: Int = 200) -> HTTPURLResponse {
    HTTPURLResponse(url: request.url!, statusCode: status,
                    httpVersion: nil, headerFields: nil)!
}

/// A transport that parks the first request until the test releases it:
/// `waitUntilStarted()` suspends until the request arrives and `release()`
/// answers it. Steps are ordered by continuations and observable flags, not
/// sleeps, so the refresh race the test exercises cannot be won by the
/// scheduler. Thread-safe: the request runs off the test's actor.
private final class PausedFeedTransport: HTTPTransport, @unchecked Sendable {
    private let lock = NSLock()
    private var started = false
    private var released = false
    private var startedWaiter: CheckedContinuation<Void, Never>?
    private var responseWaiter: CheckedContinuation<(Data, HTTPURLResponse), Error>?
    private var parkedRequest: URLRequest?

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        try await withCheckedThrowingContinuation { continuation in
            var startedWaiterToResume: CheckedContinuation<Void, Never>?
            var respondNow = false
            lock.withLock {
                started = true
                startedWaiterToResume = startedWaiter
                startedWaiter = nil
                if released {
                    respondNow = true
                } else {
                    responseWaiter = continuation
                    parkedRequest = request
                }
            }
            startedWaiterToResume?.resume()
            if respondNow {
                continuation.resume(returning: Self.response(for: request))
            }
        }
    }

    func waitUntilStarted() async {
        await withCheckedContinuation {
            (continuation: CheckedContinuation<Void, Never>) in
            var resumeNow = false
            lock.withLock {
                if started {
                    resumeNow = true
                } else {
                    startedWaiter = continuation
                }
            }
            if resumeNow { continuation.resume() }
        }
    }

    func release() {
        var waiterToResume: CheckedContinuation<(Data, HTTPURLResponse), Error>?
        var request: URLRequest?
        lock.withLock {
            released = true
            waiterToResume = responseWaiter
            responseWaiter = nil
            request = parkedRequest
            parkedRequest = nil
        }
        if let waiterToResume, let request {
            waiterToResume.resume(returning: Self.response(for: request))
        }
    }

    private static func response(for request: URLRequest)
        -> (Data, HTTPURLResponse) {
        let xml = """
        <?xml version="1.0"?>
        <rss version="2.0"><channel><title>First Refreshed</title>
        <description>d</description></channel></rss>
        """
        return (Data(xml.utf8), HTTPURLResponse(url: request.url!, statusCode: 200,
                                                httpVersion: nil, headerFields: nil)!)
    }
}

@MainActor
final class ReviewFixTests: XCTestCase {

    // MARK: - helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent(
                "DenPodReviewFix-\(label)-\(UUID().uuidString)",
                isDirectory: true)
        try FileManager.default.createDirectory(at: url,
                                                withIntermediateDirectories: true)
        return url
    }

    private func write(_ data: Data, to url: URL) throws -> URL {
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        try data.write(to: url)
        return url
    }

    private func isolatedPreferences(
        environment: [String: String] = [:]
    ) -> (CompanionPreferencesStore, UserDefaults, String) {
        let suite = "DenPodReviewPrefs-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defaults.removePersistentDomain(forName: suite)
        let store = CompanionPreferencesStore(defaults: defaults,
                                              environment: environment)
        return (store, defaults, suite)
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

    private func makeStore(
        monitor: DeviceMonitor = DeviceMonitor(),
        preferencesStore: CompanionPreferencesStore? = nil,
        podcastStore: PodcastStore? = nil,
        editorialCache: EditorialCacheStore? = nil,
        lyricsTransport: (any HTTPTransport)? = nil,
        artworkTransport: (any HTTPTransport)? = nil
    ) -> CompanionStore {
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore(),
            preferencesStore: preferencesStore,
            podcastStore: podcastStore,
            editorialCache: editorialCache,
            lyricsLookupTransport: lyricsTransport,
            artworkTransport: artworkTransport)
        store.updateFeedURL = ""
        return store
    }

    /// A synthetic MP3 with ID3v2.3 title/artist/album text plus valid MPEG-1
    /// Layer III frames, so AVFoundation reads real metadata and a duration.
    private func syntheticMP3(title: String,
                              artist: String,
                              album: String) -> Data {
        var body: [UInt8] = []
        for (id, text) in [("TIT2", title), ("TPE1", artist), ("TALB", album)] {
            let payload = [UInt8(3)] + Array(text.utf8)
            body += Array(id.utf8)
            let size = payload.count
            body += [UInt8((size >> 24) & 0xFF),
                     UInt8((size >> 16) & 0xFF),
                     UInt8((size >> 8) & 0xFF),
                     UInt8(size & 0xFF), 0, 0]
            body += payload
        }
        let size = body.count
        let header: [UInt8] = [0x49, 0x44, 0x33, 3, 0, 0,
                               UInt8((size >> 21) & 0x7F),
                               UInt8((size >> 14) & 0x7F),
                               UInt8((size >> 7) & 0x7F),
                               UInt8(size & 0x7F)]
        var bytes = header + body
        for index in 0..<8 {
            let is192 = index % 3 == 0
            let bitrate: UInt8 = is192 ? 0xB0 : 0x90
            let length = is192 ? 626 : 417
            var frame = [UInt8](repeating: 0xAA, count: length)
            frame[0] = 0xFF
            frame[1] = 0xFB
            frame[2] = bitrate
            frame[3] = 0x00
            bytes.append(contentsOf: frame)
        }
        return Data(bytes)
    }

    private func solidPNG(width: Int = 68, height: Int = 68) throws -> Data {
        let space = try XCTUnwrap(CGColorSpace(name: CGColorSpace.sRGB))
        let context = try XCTUnwrap(CGContext(
            data: nil, width: width, height: height,
            bitsPerComponent: 8, bytesPerRow: width * 4, space: space,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
                | CGBitmapInfo.byteOrder32Big.rawValue))
        let colour = try XCTUnwrap(CGColor(colorSpace: space,
                                           components: [0.8, 0.2, 0.1, 1]))
        context.setFillColor(colour)
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        let image = try XCTUnwrap(context.makeImage())
        let output = NSMutableData()
        let destination = try XCTUnwrap(CGImageDestinationCreateWithData(
            output, "public.png" as CFString, 1, nil))
        CGImageDestinationAddImage(destination, image, nil)
        XCTAssertTrue(CGImageDestinationFinalize(destination))
        return output as Data
    }

    // MARK: - 1. playlist edits survive reload/sync

    func testPlaylistEditsSurviveSyncReloadAndDeviceWrite() async throws {
        let sandbox = try temporaryDirectory("playlists")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let libraryURL = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: libraryURL,
                                                withIntermediateDirectories: true)
        try PlaylistDirectory.sync([
            DenPodPlaylist(name: "Keep", trackPaths: ["Music/old.flac"]),
            DenPodPlaylist(name: "Delete Me", trackPaths: ["Music/gone.flac"]),
        ], to: deviceURL)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-playlist-fix"),
            attached: nil)
        await store.refreshFromDevice()
        XCTAssertEqual(store.playlists.map(\.name), ["Delete Me", "Keep"])

        let pending = try write(Data("pending-track".utf8),
                                to: libraryURL.appendingPathComponent("Pending.flac"))
        await store.addFiles(urls: [pending], kind: .music)
        XCTAssertEqual(store.stagedTracks.count, 1)

        let keepID = try XCTUnwrap(store.playlists.first { $0.name == "Keep" }?.id)
        XCTAssertNil(store.renamePlaylist(id: keepID, to: "Renamed Keep"))
        let renamed = try XCTUnwrap(store.playlists.first { $0.name == "Renamed Keep" })
        store.addTrack("Music/Pending.flac", toPlaylistID: renamed.id)
        let deleteID = try XCTUnwrap(
            store.playlists.first { $0.name == "Delete Me" }?.id)
        store.deletePlaylist(id: deleteID)
        store.addPlaylist(name: "Fresh", trackPaths: ["Music/fresh.flac"])
        XCTAssertTrue(store.settingsAndPlaylistsDirty)

        await store.startSync()

        XCTAssertEqual(store.lastFailures, [])
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Pending.flac").path))

        let expectedNames = ["Fresh", "Renamed Keep"]
        XCTAssertEqual(store.playlists.map(\.name), expectedNames)
        let editedRenamed = try XCTUnwrap(
            store.playlists.first { $0.name == "Renamed Keep" })
        XCTAssertEqual(editedRenamed.trackPaths,
                       ["Music/old.flac", "Music/Pending.flac"])

        let onDevice = try PlaylistDirectory.readAll(from: deviceURL)
        XCTAssertEqual(onDevice.map(\.name), expectedNames,
                       "deleted device playlists must not be resurrected and local edits must win")
        XCTAssertEqual(onDevice.first { $0.name == "Renamed Keep" }?.trackPaths,
                       ["Music/old.flac", "Music/Pending.flac"])
        XCTAssertFalse(onDevice.contains { $0.name == "Keep" })
        XCTAssertFalse(onDevice.contains { $0.name == "Delete Me" })

        // A clean reload now hydrates the same edited list from the device.
        await store.refreshFromDevice()
        XCTAssertEqual(store.playlists.map(\.name), expectedNames)
        XCTAssertEqual(store.playlists.first { $0.name == "Renamed Keep" }?.trackPaths,
                       ["Music/old.flac", "Music/Pending.flac"])
    }

    // MARK: - 2. pending removal identity survives a replacement check

    func testPendingRemovalClearedWhenSamePathHoldsReplacementContent() async throws {
        let sandbox = try temporaryDirectory("removal-replacement")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let bURL = try write(Data("old-device-b-bytes".utf8),
                             to: deviceURL.appendingPathComponent("Music/B.flac"))
        _ = bURL
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-replacement"),
            attached: nil)
        await store.refreshFromDevice()

        let deviceB = try XCTUnwrap(
            store.deviceTracks.first { $0.path == "Music/B.flac" })
        store.removeFromLibrary([deviceB])
        XCTAssertEqual(store.pendingDeviceRemovalPaths, ["Music/B.flac"])

        // A replacement is copied to the same path before the next sync.
        let replacement = Data("replacement-track-bytes".utf8)
        try replacement.write(to: deviceURL.appendingPathComponent("Music/B.flac"))

        await store.refreshFromDevice()
        XCTAssertTrue(store.pendingDeviceRemovalPaths.isEmpty,
                      "a different hash at the scheduled path clears the stale removal")
        XCTAssertFalse(store.currentPlan?.items.contains {
            $0.action == .remove && $0.path == "Music/B.flac"
        } ?? false)

        await store.startSync()
        XCTAssertEqual(try Data(contentsOf: deviceURL
            .appendingPathComponent("Music/B.flac")), replacement,
            "the replacement track must survive the next sync")
    }

    // MARK: - 3. pending removals do not cross devices

    func testPendingRemovalsAreScopedToTheDeviceThatScheduledThem() async throws {
        let sandbox = try temporaryDirectory("removal-devices")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceAURL = sandbox.appendingPathComponent("device-a", isDirectory: true)
        let deviceBURL = sandbox.appendingPathComponent("device-b", isDirectory: true)
        let aFile = try write(Data("device-a-track".utf8),
                              to: deviceAURL.appendingPathComponent("Music/Shared.flac"))
        let bFile = try write(Data("device-b-track".utf8),
                              to: deviceBURL.appendingPathComponent("Music/Shared.flac"))
        _ = aFile

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceAURL, id: "device-A"),
            attached: nil)
        await store.refreshFromDevice()
        let trackA = try XCTUnwrap(store.deviceTracks.first)
        store.removeFromLibrary([trackA])
        XCTAssertEqual(store.pendingDeviceRemovalPaths, ["Music/Shared.flac"])

        // Swap to a different device id: before any refresh the stale removal
        // must already be ignored by the plan, and the reload clears it.
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceBURL, id: "device-B"),
            attached: nil)
        store.recomputePlan()
        XCTAssertFalse(store.currentPlan?.items.contains {
            $0.action == .remove
        } ?? false, "device A's pending removal must not appear on device B")
        await store.refreshFromDevice()
        XCTAssertTrue(store.pendingDeviceRemovalPaths.isEmpty)
        await store.startSync()
        XCTAssertEqual(try Data(contentsOf: bFile),
                       Data("device-b-track".utf8),
                       "device B's track was not removed by device A's plan")

        // Disconnect also clears pending removals.
        let trackB = try XCTUnwrap(store.deviceTracks.first)
        store.removeFromLibrary([trackB])
        XCTAssertEqual(store.pendingDeviceRemovalPaths, ["Music/Shared.flac"])
        monitor.setDevicesForTesting(connected: nil, attached: nil)
        await store.refreshFromDevice()
        XCTAssertTrue(store.pendingDeviceRemovalPaths.isEmpty)
        XCTAssertEqual(try Data(contentsOf: bFile),
                       Data("device-b-track".utf8))
    }

    // MARK: - 4. duplicate content hashes select by path

    func testRemoveFromLibraryWithDuplicateContentHashesSchedulesSelectedPathOnly() async throws {
        let sandbox = try temporaryDirectory("removal-duplicates")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        _ = try write(Data("same-content".utf8),
                      to: deviceURL.appendingPathComponent("Music/A.flac"))
        _ = try write(Data("same-content".utf8),
                      to: deviceURL.appendingPathComponent("Music/B.flac"))
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-duplicate-hash"),
            attached: nil)
        await store.refreshFromDevice()
        XCTAssertEqual(store.deviceTracks.count, 2)
        XCTAssertEqual(Set(store.deviceTracks.map(\.contentHash)).count, 1,
                       "fixture must have duplicate content hashes")

        let second = try XCTUnwrap(
            store.deviceTracks.first { $0.path == "Music/B.flac" })
        store.removeFromLibrary([second])
        XCTAssertEqual(store.pendingDeviceRemovalPaths, ["Music/B.flac"],
                       "the exact path must win over the first entry sharing the hash")
    }

    // MARK: - 5 & 11. lyrics opt-in and plain-only handling

    func testMetadataLookupDoesNotEnableLyricsNetworkAndAddFilesNeverAutoFetches() async throws {
        let sandbox = try temporaryDirectory("lyrics-optin")
        defer { try? FileManager.default.removeItem(at: sandbox) }

        // metadata lookup on, lyrics lookup off: explicit request refuses offline.
        let firstTransport = ReviewHTTPTransport { request in
            (Data("[]".utf8), reviewResponse(request))
        }
        let first = makeStore(lyricsTransport: firstTransport)
        first.metadataLookupEnabled = true
        first.lyricsLookupEnabled = false
        let songA = try write(syntheticMP3(title: "Song A", artist: "Artist A",
                                           album: "Album A"),
                              to: sandbox.appendingPathComponent("SongA.mp3"))
        let addedA = await first.addFiles(urls: [songA], kind: .music)
        XCTAssertEqual(addedA, 1)
        XCTAssertEqual(firstTransport.requestCount, 0)
        let fetchedWhileMetadataOnly = await first.fetchLyrics(for: first.stagedTracks)
        XCTAssertEqual(fetchedWhileMetadataOnly, 0)
        XCTAssertEqual(firstTransport.requestCount, 0,
                       "metadata lookup must not turn on lyrics network access")
        XCTAssertTrue(first.statusMessage?.contains("turned off") ?? false,
                      first.statusMessage ?? "nil")

        // lyrics lookup on: adding files still makes no request; only the
        // explicit fetchLyrics call does.
        let syncedJSON = """
        [{
          "id": 1,
          "trackName": "Song B",
          "artistName": "Artist B",
          "albumName": "Album B",
          "duration": 0,
          "instrumental": false,
          "plainLyrics": null,
          "syncedLyrics": "[00:01.00]line"
        }]
        """
        let secondTransport = ReviewHTTPTransport { request in
            (Data(syncedJSON.utf8), reviewResponse(request))
        }
        let second = makeStore(lyricsTransport: secondTransport)
        second.lyricsLookupEnabled = true
        let songB = try write(syntheticMP3(title: "Song B", artist: "Artist B",
                                           album: "Album B"),
                              to: sandbox.appendingPathComponent("SongB.mp3"))
        let addedB = await second.addFiles(urls: [songB], kind: .music)
        XCTAssertEqual(addedB, 1)
        XCTAssertEqual(secondTransport.requestCount, 0,
                       "addFiles must not auto-fetch lyrics even when opted in")

        let fetchedExplicit = await second.fetchLyrics(for: second.stagedTracks)
        XCTAssertEqual(fetchedExplicit, 1)
        XCTAssertGreaterThan(secondTransport.requestCount, 0)
        XCTAssertTrue(second.statusMessage?.contains("Fetched lyrics for 1 track") ?? false,
                      second.statusMessage ?? "nil")
    }

    func testPlainOnlyLyricsProducesNoStagedLyricsAndWarnsNoTimedLines() async throws {
        let sandbox = try temporaryDirectory("lyrics-plain")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        let plainRecord = """
        {
          "id": 4,
          "trackName": "Plain Song",
          "artistName": "Plain Artist",
          "albumName": "Plain Album",
          "duration": 0,
          "instrumental": false,
          "plainLyrics": "just plain words",
          "syncedLyrics": null
        }
        """
        let transport = ReviewHTTPTransport { request in
            if request.url?.path == "/api/get" {
                return (Data(plainRecord.utf8), reviewResponse(request))
            }
            return (Data("[\(plainRecord)]".utf8), reviewResponse(request))
        }
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor, lyricsTransport: transport)
        store.lyricsLookupEnabled = true
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-lyrics-plain"),
            attached: nil)
        await store.refreshFromDevice()

        let song = try write(
            syntheticMP3(title: "Plain Song", artist: "Plain Artist",
                         album: "Plain Album"),
            to: sandbox.appendingPathComponent("PlainSong.mp3"))
        await store.addFiles(urls: [song], kind: .music)
        let fetched = await store.fetchLyrics(for: store.stagedTracks)

        XCTAssertEqual(fetched, 0, "plain-only lyrics are not a staged timed supply")
        XCTAssertEqual(store.currentPlan?.items.map(\.path),
                       ["Music/PlainSong.mp3"],
                       "no .lrc line may be planned for plain-only lyrics")
        XCTAssertEqual(store.lyricsWarnings.map(\.warning), [.noTimedLines])
        XCTAssertEqual(store.lyricsWarnings.first?.lyricsPath,
                       "Music/PlainSong.lrc")
        let status = try XCTUnwrap(store.statusMessage)
        XCTAssertTrue(status.localizedCaseInsensitiveContains("no timed lyrics"),
                      status)
        XCTAssertFalse(status.localizedCaseInsensitiveContains("fetched lyrics"),
                       status)
    }

    // MARK: - 6. cancelled sync still reports index failure

    func testCancelledSyncReportsIndexFailureInsteadOfHidingIt() async throws {
        let sandbox = try temporaryDirectory("cancel-index")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let libraryURL = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: libraryURL,
                                                withIntermediateDirectories: true)
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-cancel-index"),
            attached: nil)
        await store.refreshFromDevice()

        var urls: [URL] = []
        for index in 0..<24 {
            let bytes = Data(repeating: UInt8((index % 250) + 1),
                             count: 1024 * 1024)
            urls.append(try write(
                bytes,
                to: libraryURL.appendingPathComponent("Track\(index).flac")))
        }
        await store.addFiles(urls: urls, kind: .music)
        XCTAssertEqual(store.pendingCount, 24)

        let sync = Task { @MainActor in await store.startSync() }
        for _ in 0..<5000 {
            if store.isSyncing { break }
            try await Task.sleep(nanoseconds: 500_000)
        }
        XCTAssertTrue(store.isSyncing)
        store.cancelSync()
        // Disconnect so the post-cancel index write cannot succeed.
        monitor.setDevicesForTesting(connected: nil, attached: nil)
        await sync.value

        XCTAssertFalse(store.isSyncing)
        let message = try XCTUnwrap(store.statusMessage)
        XCTAssertTrue(message.contains("Sync cancelled"), message)
        XCTAssertTrue(message.contains("could not be written")
                        || message.contains("sync failed")
                        || message.contains("Sync failed"),
                      "index failure must not be hidden by cancellation: \(message)")
    }

    // MARK: - 7, 8, 9. podcasts

    func testPodcastDownloadOnlyCountsActuallyStagedEpisodes() async throws {
        let sandbox = try temporaryDirectory("podcast-stage")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let transport = ReviewHTTPTransport { request in
            let path = request.url?.path ?? ""
            if path == "/good.wav" {
                return (Data("good-podcast-audio".utf8), reviewResponse(request))
            }
            if path == "/empty.mp3" {
                return (Data(), reviewResponse(request))
            }
            return (Data(), reviewResponse(request, status: 500))
        }
        let podcastStore = PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts"))
        let store = makeStore(podcastStore: podcastStore)
        let feed = PodcastFeed(
            feedURL: URL(string: "https://example.test/feed.xml")!,
            title: "Show",
            episodes: [
                PodcastEpisode(
                    title: "Good", guid: "good",
                    enclosureURL: URL(string: "https://example.test/good.wav")!),
                PodcastEpisode(
                    title: "Empty", guid: "empty",
                    enclosureURL: URL(string: "https://example.test/empty.mp3")!),
                PodcastEpisode(
                    title: "Missing", guid: "missing",
                    enclosureURL: URL(string: "https://example.test/missing.mp3")!),
            ])
        store.podcastFeeds.append(feed)

        let count = await store.downloadAllNewPodcastEpisodes(
            client: PodcastFeedClient(transport: transport))
        XCTAssertEqual(count, 1, "only the staged episode counts as downloaded")
        XCTAssertEqual(store.stagedTracks.count, 1)
        XCTAssertEqual(store.stagedTracks.first?.kind, .podcasts)
        XCTAssertEqual(store.stagedTracks.first?.path.hasPrefix("Podcasts/Good-"),
                       true)
        let status = try XCTUnwrap(store.statusMessage)
        XCTAssertTrue(status.contains("Downloaded 1 new podcast episode"), status)
        XCTAssertTrue(status.contains("1 skipped"), status)
        XCTAssertTrue(status.contains("1 failed"), status)

        // A single download whose file cannot be staged reports skipped, not success.
        let skippedStore = makeStore(
            podcastStore: PodcastStore(
                directoryURL: sandbox.appendingPathComponent("Podcasts2")))
        let episode = PodcastEpisode(
            title: "Broken", guid: "broken",
            enclosureURL: URL(string: "https://example.test/empty.mp3")!)
        await skippedStore.downloadAndStagePodcastEpisode(
            episode, client: PodcastFeedClient(transport: transport))
        XCTAssertTrue(skippedStore.stagedTracks.isEmpty)
        let skippedStatus = try XCTUnwrap(skippedStore.statusMessage)
        XCTAssertTrue(skippedStatus.localizedCaseInsensitiveContains("skipped")
                        || skippedStatus.localizedCaseInsensitiveContains("could not be staged"),
                      skippedStatus)
        XCTAssertFalse(skippedStatus.contains("Added"), skippedStatus)
    }

    func testPodcastEpisodeIdentityIsUniqueAndMatchingIsExact() async throws {
        let sandbox = try temporaryDirectory("podcast-identity")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let episode1 = PodcastEpisode(
            title: "Episode 1", guid: "guid-1",
            enclosureURL: URL(string: "https://example.test/ep1.mp3")!)
        let episode1DuplicateTitle = PodcastEpisode(
            title: "Episode 1", guid: "guid-1b",
            enclosureURL: URL(string: "https://example.test/ep1b.mp3")!)
        let episode15 = PodcastEpisode(
            title: "Episode 1.5", guid: "guid-15",
            enclosureURL: URL(string: "https://example.test/ep15.mp3")!)

        let name1 = CompanionStore.podcastEpisodeFileName(for: episode1)
        let name1b = CompanionStore.podcastEpisodeFileName(for: episode1DuplicateTitle)
        let name15 = CompanionStore.podcastEpisodeFileName(for: episode15)
        XCTAssertEqual(name1, CompanionStore.podcastEpisodeFileName(for: episode1))
        XCTAssertNotEqual(name1, name1b, "same-title episodes need distinct identities")
        XCTAssertNotEqual(name1, name15, "Episode 1 and Episode 1.5 must not collide")
        XCTAssertTrue(name1.hasPrefix("Episode 1-"), name1)
        XCTAssertTrue(name15.hasPrefix("Episode 1_5-"), name15)

        let transport = ReviewHTTPTransport { request in
            (Data("podcast-audio-ep1".utf8), reviewResponse(request))
        }
        let store = makeStore(podcastStore: PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts")))
        await store.downloadAndStagePodcastEpisode(
            episode1, client: PodcastFeedClient(transport: transport))
        XCTAssertEqual(store.stagedTracks.count, 1)
        XCTAssertTrue(store.stagedTracks.first?.path.hasPrefix("Podcasts/Episode 1-")
                      ?? false, store.stagedTracks.first?.path ?? "nil")
        XCTAssertTrue(store.isPodcastEpisodeDownloaded(episode1))
        XCTAssertFalse(store.isPodcastEpisodeDownloaded(episode1DuplicateTitle))
        XCTAssertFalse(store.isPodcastEpisodeDownloaded(episode15))

        // Legacy title-only exact-name fallback still recognises the old
        // sanitised file name, but Episode 1 must not match a staged
        // Episode 1.5.mp3 by prefix plus separator.
        let legacyStore = makeStore(podcastStore: PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts2")))
        let legacy15 = try write(
            Data("legacy-episode-15".utf8),
            to: sandbox.appendingPathComponent("Episode 1_5.mp3"))
        await legacyStore.addFiles(urls: [legacy15], kind: .podcasts)
        XCTAssertEqual(legacyStore.stagedTracks.first?.path,
                       "Podcasts/Episode 1_5.mp3")
        XCTAssertTrue(legacyStore.isPodcastEpisodeDownloaded(episode15))
        XCTAssertFalse(legacyStore.isPodcastEpisodeDownloaded(episode1),
                       "Episode 1 must not match Episode 1_5 by prefix")

        let prefixStore = makeStore(podcastStore: PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts3")))
        let dotted15 = try write(
            Data("staged-episode-1-5".utf8),
            to: sandbox.appendingPathComponent("Episode 1.5.mp3"))
        await prefixStore.addFiles(urls: [dotted15], kind: .podcasts)
        XCTAssertEqual(prefixStore.stagedTracks.first?.path,
                       "Podcasts/Episode 1.5.mp3")
        XCTAssertFalse(prefixStore.isPodcastEpisodeDownloaded(episode1),
                       "Episode 1 must not match Episode 1.5 by prefix + '.'")
    }

    func testPodcastPersistFailureIsReportedInsteadOfSuccess() async throws {
        let sandbox = try temporaryDirectory("podcast-persist")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let blocker = sandbox.appendingPathComponent("not-a-directory")
        try Data("blocker".utf8).write(to: blocker)
        let blockingStore = PodcastStore(directoryURL: blocker)

        let opmlURL = try write(Data("""
        <?xml version="1.0" encoding="UTF-8"?>
        <opml version="2.0"><head><title>Subscriptions</title></head><body>
        <outline text="Third" title="Third" type="rss" xmlUrl="https://example.test/third.xml"/>
        </body></opml>
        """.utf8), to: sandbox.appendingPathComponent("feeds.opml"))
        let importStore = makeStore(podcastStore: blockingStore)
        let importMessage = await importStore.importPodcastOPML(from: opmlURL)
        XCTAssertTrue(importMessage.contains("could not be saved"), importMessage)
        XCTAssertFalse(importMessage.contains("Imported"), importMessage)
        XCTAssertEqual(importStore.statusMessage, importMessage)
        XCTAssertEqual(importStore.podcastFeeds.map(\.title), ["Third"])

        let refreshStore = makeStore(podcastStore: blockingStore)
        let feed = PodcastFeed(
            feedURL: URL(string: "https://example.test/feed.xml")!,
            title: "Show")
        refreshStore.podcastFeeds.append(feed)
        let transport = ReviewHTTPTransport { request in
            let xml = """
            <?xml version="1.0"?>
            <rss version="2.0"><channel><title>Show Refreshed</title>
            <description>d</description></channel></rss>
            """
            return (Data(xml.utf8), reviewResponse(request))
        }
        await refreshStore.refreshPodcastFeeds(
            client: PodcastFeedClient(transport: transport))
        XCTAssertEqual(refreshStore.podcastFeeds.first?.title, "Show Refreshed")
        let refreshStatus = try XCTUnwrap(refreshStore.statusMessage)
        XCTAssertTrue(refreshStatus.contains("could not be saved"),
                      refreshStatus)
        XCTAssertFalse(refreshStatus.contains("Refreshed 1 podcast feed"),
                       refreshStatus)
    }

    func testCorruptPodcastStoreIsNotOverwrittenByTheNextMutation() throws {
        let sandbox = try temporaryDirectory("podcast-corrupt")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let podcastStore = PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts"))
        let corrupt = Data("not a podcast list".utf8)
        _ = try write(corrupt, to: podcastStore.fileURL)
        let store = makeStore(podcastStore: podcastStore)

        store.podcastFeeds.append(PodcastFeed(
            feedURL: URL(string: "https://example.test/new.xml")!,
            title: "New"))

        XCTAssertEqual(try Data(contentsOf: podcastStore.fileURL), corrupt)
        XCTAssertTrue(store.statusMessage?.contains("not saved until the file is repaired")
            == true, store.statusMessage ?? "nil")
    }

    func testRefreshKeepsAFeedAddedWhileTheRefreshIsInFlight() async throws {
        // The refresh result is computed from the subscription array as it
        // was when the refresh started; assigning it whole after the await
        // used to lose a feed added mid-refresh (Add Feed, OPML import). The
        // transport parks the refresh on the wire until the test has added
        // the second feed, so the race is deterministic, not scheduled.
        let sandbox = try temporaryDirectory("podcast-refresh-race")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let podcastStore = PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts"))
        let store = makeStore(podcastStore: podcastStore)
        store.podcastFeeds.append(PodcastFeed(
            feedURL: URL(string: "https://example.test/first.xml")!,
            title: "First"))

        let transport = PausedFeedTransport()
        let refreshTask = Task { @MainActor in
            await store.refreshPodcastFeeds(
                client: PodcastFeedClient(transport: transport))
        }
        await transport.waitUntilStarted()

        // Add Feed lands while the refresh is suspended on the wire.
        store.podcastFeeds.append(PodcastFeed(
            feedURL: URL(string: "https://example.test/second.xml")!,
            title: "Second"))
        transport.release()
        await refreshTask.value

        XCTAssertEqual(store.podcastFeeds.map(\.title),
                       ["First Refreshed", "Second"])
        XCTAssertEqual(try podcastStore.load().map(\.title),
                       ["First Refreshed", "Second"],
                       "the merged list is what persists")
    }

    // MARK: - 10. environment update feed is not persisted by preference edits

    func testEnvironmentUpdateFeedIsNotPersistedByStorePreferenceEdits() throws {
        let (preferencesStore, defaults, suite) = isolatedPreferences(
            environment: ["DENPOD_UPDATE_URL": "https://env.example/manifest"])
        defer { defaults.removePersistentDomain(forName: suite) }
        let sandbox = try temporaryDirectory("env-feed")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore(),
            preferencesStore: preferencesStore,
            podcastStore: PodcastStore(
                directoryURL: sandbox.appendingPathComponent("Podcasts")),
            editorialCache: EditorialCacheStore(
                baseURL: sandbox.appendingPathComponent("Cache")))
        XCTAssertEqual(store.updateFeedURL, "https://env.example/manifest")

        store.density = .covers
        let withoutEnvironment = CompanionPreferencesStore(
            defaults: defaults, environment: [:])
        XCTAssertEqual(withoutEnvironment.load().density, .covers)
        XCTAssertEqual(withoutEnvironment.load().updateFeedURL,
                       CompanionPreferences.defaultUpdateFeedURL)
        XCTAssertNil(defaults.object(
            forKey: preferencesStore.fullKey(
                CompanionPreferencesStore.KeyName.updateFeedURL)))

        store.updateFeedURL = "https://custom.example/manifest"
        let customLoaded = CompanionPreferencesStore(
            defaults: defaults, environment: [:]).load()
        XCTAssertEqual(customLoaded.updateFeedURL,
                       "https://custom.example/manifest")
    }

    func testExplicitDefaultFeedChoiceInStoreSurvivesEnvironmentOnReload() throws {
        // Editing the feed setting itself is an explicit choice: choosing
        // the default URL must persist even while DENPOD_UPDATE_URL exists,
        // and the environment must not override the choice on reload.
        let (preferencesStore, defaults, suite) = isolatedPreferences(
            environment: ["DENPOD_UPDATE_URL": "https://env.example/manifest"])
        defer { defaults.removePersistentDomain(forName: suite) }
        let sandbox = try temporaryDirectory("env-feed-explicit")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore(),
            preferencesStore: preferencesStore,
            podcastStore: PodcastStore(
                directoryURL: sandbox.appendingPathComponent("Podcasts")),
            editorialCache: EditorialCacheStore(
                baseURL: sandbox.appendingPathComponent("Cache")))
        XCTAssertEqual(store.updateFeedURL, "https://env.example/manifest")

        store.updateFeedURL = CompanionPreferences.defaultUpdateFeedURL

        let reloadedWithEnv = CompanionPreferencesStore(
            defaults: defaults,
            environment: ["DENPOD_UPDATE_URL": "https://env.example/manifest"])
        XCTAssertEqual(reloadedWithEnv.load().updateFeedURL,
                       CompanionPreferences.defaultUpdateFeedURL)
        let reloadedPlain = CompanionPreferencesStore(
            defaults: defaults, environment: [:])
        XCTAssertEqual(reloadedPlain.load().updateFeedURL,
                       CompanionPreferences.defaultUpdateFeedURL)
    }

    // MARK: - 12. folder import expands off the main actor

    func testAddURLsExpandsFolderRecursivelyAndStagesAudioFiles() async throws {
        let sandbox = try temporaryDirectory("folder-import")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let folder = sandbox.appendingPathComponent("Library", isDirectory: true)
        _ = try write(Data("folder-song-one".utf8),
                      to: folder.appendingPathComponent("Song.flac"))
        _ = try write(Data("folder-song-two".utf8),
                      to: folder.appendingPathComponent("Sub/Second.flac"))
        _ = try write(Data("notes".utf8),
                      to: folder.appendingPathComponent("Sub/notes.txt"))
        _ = try write(Data("hidden-song".utf8),
                      to: folder.appendingPathComponent(".Hidden.flac"))

        let store = makeStore()
        await store.addURLs([folder], kind: .music)
        XCTAssertEqual(Set(store.stagedTracks.map(\.path)),
                       ["Music/Song.flac", "Music/Second.flac"])
        XCTAssertEqual(store.recentFolders.first,
                       folder.standardizedFileURL.path)
        XCTAssertFalse(store.stagedTracks.contains {
            $0.path.contains("notes") || $0.path.contains("Hidden")
        })
    }

    // MARK: - 13. test isolation defaults

    func testDefaultStoresUnderXCTestAreIsolatedAndInMemory() {
        let first = CompanionStore()
        let second = CompanionStore()
        XCTAssertFalse(first.hasCompletedFirstInstall)
        first.completeFirstInstallOnboarding()
        XCTAssertTrue(first.hasCompletedFirstInstall)
        XCTAssertFalse(second.hasCompletedFirstInstall,
                       "first-install state must not leak across test stores")
        first.density = .covers
        XCTAssertEqual(second.density, .compact,
                       "preferences must not leak across test stores")
    }

    // MARK: - 14. artwork status separates cached from fetched

    func testCachedArtworkStatusDoesNotClaimCachedCoversWereFetched() async throws {
        let sandbox = try temporaryDirectory("artwork-status")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let oneURL = try write(Data("album-track-one".utf8),
                               to: deviceURL.appendingPathComponent(
                                "Music/Album/One.flac"))
        let twoURL = try write(Data("album-track-two".utf8),
                               to: deviceURL.appendingPathComponent(
                                "Music/Album/Two.flac"))
        let oneHash = try ContentHash.of(fileAt: oneURL)
        let twoHash = try ContentHash.of(fileAt: twoURL)
        let records = [
            DenPodIndexTrack(contentHash: oneHash,
                             path: "Music/Album/One.flac",
                             artist: "Artist", album: "Album", title: "One",
                             lengthBytes: 15, format: .flac),
            DenPodIndexTrack(contentHash: twoHash,
                             path: "Music/Album/Two.flac",
                             artist: "Artist", album: "Album", title: "Two",
                             lengthBytes: 15, format: .flac),
        ]
        _ = try DenPodIndexWriter.write(
            records,
            to: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName))

        let cache = EditorialCacheStore(
            baseURL: sandbox.appendingPathComponent("cache", isDirectory: true))
        let png = try solidPNG()
        try cache.saveCoverData(png, forKey: "album::Artist::Album")

        let transport = ReviewHTTPTransport { request in
            (Data(), reviewResponse(request, status: 500))
        }
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor, editorialCache: cache,
                              artworkTransport: transport)
        store.metadataLookupEnabled = true
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-artwork-status"),
            attached: nil)
        await store.refreshFromDevice()
        await store.fetchMissingArtwork()

        XCTAssertEqual(transport.requestCount, 0,
                       "the cached album cover must not hit the network")
        let message = try XCTUnwrap(store.artworkStatusMessage)
        XCTAssertTrue(message.contains("Loaded cached cover art for 1 album"),
                      message)
        XCTAssertTrue(message.contains("2 tracks"), message)
        XCTAssertFalse(message.contains("Fetched cover art"), message)
    }
}
