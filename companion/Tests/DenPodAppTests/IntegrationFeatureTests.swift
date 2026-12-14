// DenPod companion app tests — the integration features owned by
// `CompanionStore`: persisted preferences, playlist editing, podcast
// persistence/OPML, the merged device library and selective removal,
// cancellation plumbing, storage breakdown and cached cover reuse.

import CoreGraphics
import ImageIO
import os
import XCTest
@testable import DenPodApp
import DenPodCompanion

@MainActor
final class IntegrationFeatureTests: XCTestCase {

    // MARK: - helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodIntegration-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: url,
                                                withIntermediateDirectories: true)
        return url
    }

    private func isolatedPreferences() -> (CompanionPreferencesStore, UserDefaults, String) {
        let suite = "DenPodIntegrationPrefs-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defaults.removePersistentDomain(forName: suite)
        let store = CompanionPreferencesStore(defaults: defaults, environment: [:])
        return (store, defaults, suite)
    }

    private func makeStore(monitor: DeviceMonitor = DeviceMonitor(),
                           preferencesStore: CompanionPreferencesStore? = nil,
                           podcastStore: PodcastStore? = nil,
                           editorialCache: EditorialCacheStore? = nil,
                           lyricsTransport: (any HTTPTransport)? = nil) -> CompanionStore {
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore(),
            preferencesStore: preferencesStore,
            podcastStore: podcastStore,
            editorialCache: editorialCache,
            lyricsLookupTransport: lyricsTransport)
        store.updateFeedURL = ""
        return store
    }

    private func connectedDevice(at mountURL: URL,
                                 id: String = "mock-integration") -> ConnectedDevice {
        ConnectedDevice(
            id: id, name: "DenPod Classic", mountURL: mountURL,
            bsdDisk: "disk77", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil)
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

    private func write(_ data: Data, to url: URL) throws -> URL {
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        try data.write(to: url)
        return url
    }

    private func temporaryFiles(under root: URL) -> [String] {
        guard let walker = FileManager.default.enumerator(
            at: root, includingPropertiesForKeys: [.isRegularFileKey])
        else { return [] }
        var matches: [String] = []
        for case let url as URL in walker {
            let name = url.lastPathComponent
            if name.hasPrefix(".denpod-tmp-")
                || (name.hasPrefix(".") && name.contains("-tmp-")) {
                matches.append(url.path)
            }
        }
        return matches
    }

    // MARK: - preferences

    func testPreferencesRoundTripAndInitIsolation() throws {
        let (preferencesStore, defaults, suite) = isolatedPreferences()
        defer { defaults.removePersistentDomain(forName: suite) }
        let sandbox = try temporaryDirectory("prefs")
        defer { try? FileManager.default.removeItem(at: sandbox) }

        let saved = CompanionPreferences(
            density: .covers,
            convertAllToAAC320: true,
            metadataLookupEnabled: true,
            scrobblingEnabled: true,
            scrobbleProvider: "lastFM",
            updateFeedURL: "https://updates.example/custom-manifest",
            lyricsLookupEnabled: true,
            recentFolders: ["/tmp/First", "/tmp/Second"])
        preferencesStore.save(saved)

        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore(),
            preferencesStore: preferencesStore,
            podcastStore: PodcastStore(
                directoryURL: sandbox.appendingPathComponent("Podcasts")),
            editorialCache: EditorialCacheStore(
                baseURL: sandbox.appendingPathComponent("EditorialCache")))
        XCTAssertEqual(store.density, .covers)
        XCTAssertTrue(store.convertAllToAAC320)
        XCTAssertTrue(store.metadataLookupEnabled)
        XCTAssertTrue(store.scrobblingEnabled)
        XCTAssertEqual(store.scrobbleProvider, .lastFM)
        XCTAssertEqual(store.updateFeedURL,
                       "https://updates.example/custom-manifest")
        XCTAssertTrue(store.lyricsLookupEnabled)
        XCTAssertEqual(store.recentFolders, ["/tmp/First", "/tmp/Second"])
        XCTAssertEqual(preferencesStore.load(), saved,
                       "hydration must not overwrite stored preferences")

        store.density = .standard
        store.convertAllToAAC320 = false
        store.metadataLookupEnabled = false
        store.scrobblingEnabled = false
        store.scrobbleProvider = .listenBrainz
        store.lyricsLookupEnabled = false
        store.updateFeedURL = "https://updates.example/second"
        store.recentFolders = ["/tmp/Third"]

        let updated = preferencesStore.load()
        XCTAssertEqual(updated.density, .standard)
        XCTAssertFalse(updated.convertAllToAAC320)
        XCTAssertFalse(updated.metadataLookupEnabled)
        XCTAssertFalse(updated.scrobblingEnabled)
        XCTAssertEqual(updated.scrobbleProvider, "listenBrainz")
        XCTAssertEqual(updated.updateFeedURL, "https://updates.example/second")
        XCTAssertFalse(updated.lyricsLookupEnabled)
        XCTAssertEqual(updated.recentFolders, ["/tmp/Third"])

        // A store with no injected preferences starts at the documented
        // defaults and does not inherit the suite above.
        let fresh = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore())
        XCTAssertEqual(fresh.density, .compact)
        XCTAssertFalse(fresh.convertAllToAAC320)
        XCTAssertFalse(fresh.metadataLookupEnabled)
        XCTAssertFalse(fresh.scrobblingEnabled)
        XCTAssertEqual(fresh.scrobbleProvider, .listenBrainz)
        XCTAssertFalse(fresh.lyricsLookupEnabled)
        XCTAssertTrue(fresh.recentFolders.isEmpty)
    }

    // MARK: - playlists

    func testPlaylistEditOperationsImportExportAndSyncPersistence() async throws {
        let sandbox = try temporaryDirectory("playlists")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-playlists"),
            attached: nil)
        await store.refreshFromDevice()

        store.addPlaylist(name: "Jazz",
                          trackPaths: ["Music/a.flac", "Music/b.flac"])
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
        let jazzID = try XCTUnwrap(store.playlists.first { $0.name == "Jazz" }?.id)

        XCTAssertNil(store.renamePlaylist(id: jazzID, to: "Late Jazz"))
        let renamed = try XCTUnwrap(store.playlists.first { $0.name == "Late Jazz" })
        XCTAssertEqual(renamed.trackPaths, ["Music/a.flac", "Music/b.flac"])

        store.addPlaylist(name: "Rock")
        let duplicate = store.renamePlaylist(id: renamed.id, to: "rock")
        XCTAssertNotNil(duplicate)
        XCTAssertTrue(duplicate?.localizedCaseInsensitiveContains("already exists") ?? false,
                      duplicate ?? "nil")
        XCTAssertTrue(store.playlists.contains { $0.name == "Late Jazz" })
        XCTAssertTrue(store.playlists.contains { $0.name == "Rock" })

        let invalid = store.renamePlaylist(id: renamed.id, to: "   ")
        XCTAssertNotNil(invalid)
        XCTAssertTrue(store.playlists.contains { $0.name == "Late Jazz" })

        store.addTrack("Music/c.flac", toPlaylistID: renamed.id)
        store.addTrack("Music/c.flac", toPlaylistID: renamed.id)
        store.addTrack("../escape.flac", toPlaylistID: renamed.id)
        var edited = try XCTUnwrap(store.playlists.first { $0.id == renamed.id })
        XCTAssertEqual(edited.trackPaths.filter { $0 == "Music/c.flac" }.count, 1)
        XCTAssertFalse(edited.trackPaths.contains { $0.contains("escape") })

        store.removeTrack(at: 1, fromPlaylistID: renamed.id)
        edited = try XCTUnwrap(store.playlists.first { $0.id == renamed.id })
        XCTAssertEqual(edited.trackPaths, ["Music/a.flac", "Music/c.flac"])
        store.moveTrack(inPlaylistID: renamed.id, from: 0, to: 1)
        edited = try XCTUnwrap(store.playlists.first { $0.id == renamed.id })
        XCTAssertEqual(edited.trackPaths, ["Music/c.flac", "Music/a.flac"])

        let importURL = try write(
            Data("#EXTM3U\n#EXTINF:2,Artist - X\nMusic/x.flac\n\nMusic/y.flac\n".utf8),
            to: sandbox.appendingPathComponent("Imported.m3u"))
        XCTAssertNil(store.importPlaylistM3U(from: importURL))
        let imported = try XCTUnwrap(store.playlists.first { $0.name == "Imported" })
        XCTAssertEqual(imported.trackPaths, ["Music/x.flac", "Music/y.flac"])
        let duplicateImport = store.importPlaylistM3U(from: importURL)
        XCTAssertNotNil(duplicateImport)
        XCTAssertTrue(duplicateImport?.localizedCaseInsensitiveContains("already exists")
                      ?? false)

        let exported = try XCTUnwrap(store.exportPlaylistM3U(id: renamed.id))
        XCTAssertTrue(exported.hasPrefix("#EXTM3U"))
        XCTAssertTrue(exported.contains("Music/a.flac"))
        XCTAssertTrue(exported.contains("Music/c.flac"))
        XCTAssertNil(store.exportPlaylistM3U(id: "missing-playlist"))

        // Playlist edits ride the next sync to /Playlists/*.m3u.
        await store.startSync()
        let onDevice = try PlaylistDirectory.readAll(from: deviceURL)
        XCTAssertEqual(onDevice.map(\.name),
                       ["Imported", "Late Jazz", "Rock"])
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
    }

    // MARK: - podcasts

    func testPodcastPersistenceOPMLAndDownloadedDetection() async throws {
        let sandbox = try temporaryDirectory("podcasts")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let (preferencesStore, defaults, suite) = isolatedPreferences()
        defer { defaults.removePersistentDomain(forName: suite) }
        let podcastStore = PodcastStore(
            directoryURL: sandbox.appendingPathComponent("Podcasts",
                                                         isDirectory: true))

        let feed = PodcastFeed(
            feedURL: URL(string: "https://example.test/feed.xml")!,
            title: "Show",
            episodes: [PodcastEpisode(
                title: "Episode One", guid: "ep-1",
                enclosureURL: URL(string: "https://example.test/ep1.mp3")!)])
        let second = PodcastFeed(
            feedURL: URL(string: "https://example.test/second.xml")!,
            title: "Second")

        let store = makeStore(preferencesStore: preferencesStore,
                              podcastStore: podcastStore)
        store.podcastFeeds.append(feed)
        XCTAssertEqual(try podcastStore.load(), [feed],
                       "a direct append persists through PodcastStore")
        store.podcastFeeds.append(second)
        XCTAssertEqual(try podcastStore.load().map(\.title), ["Show", "Second"])

        let reloaded = makeStore(preferencesStore: preferencesStore,
                                 podcastStore: podcastStore)
        XCTAssertEqual(reloaded.podcastFeeds, [feed, second])

        let opml = reloaded.exportPodcastOPML()
        XCTAssertTrue(opml.contains("<opml"))
        XCTAssertTrue(opml.contains("https://example.test/feed.xml"))
        XCTAssertTrue(opml.contains("Show"))

        let importURL = try write(Data("""
        <?xml version="1.0" encoding="UTF-8"?>
        <opml version="2.0"><head><title>Subscriptions</title></head><body>
        <outline text="Third" title="Third" type="rss" xmlUrl="https://example.test/third.xml"/>
        </body></opml>
        """.utf8), to: sandbox.appendingPathComponent("feeds.opml"))
        let importMessage = await reloaded.importPodcastOPML(from: importURL)
        XCTAssertTrue(importMessage.contains("Imported 1"), importMessage)
        XCTAssertEqual(reloaded.podcastFeeds.map(\.title), ["Show", "Second", "Third"])
        XCTAssertEqual(try podcastStore.load().map(\.title),
                       ["Show", "Second", "Third"])

        let repeatImport = await reloaded.importPodcastOPML(from: importURL)
        XCTAssertTrue(repeatImport.contains("No new"), repeatImport)
        XCTAssertEqual(reloaded.podcastFeeds.count, 3)

        let brokenURL = try write(Data("<not-opml".utf8),
                                  to: sandbox.appendingPathComponent("broken.opml"))
        let brokenMessage = await reloaded.importPodcastOPML(from: brokenURL)
        XCTAssertTrue(brokenMessage.localizedCaseInsensitiveContains("failed"),
                      brokenMessage)
        XCTAssertEqual(reloaded.podcastFeeds.count, 3)

        // A staged podcast track makes the matching episode show as downloaded.
        let episodeFile = try write(Data("podcast-audio".utf8),
                                    to: sandbox.appendingPathComponent("Episode One.mp3"))
        await reloaded.addFiles(urls: [episodeFile], kind: .podcasts)
        XCTAssertEqual(reloaded.stagedTracks.first?.path,
                       "Podcasts/Episode One.mp3")
        XCTAssertTrue(reloaded.isPodcastEpisodeDownloaded(feed.episodes[0]))
        let otherEpisode = PodcastEpisode(
            title: "Episode Two", guid: "ep-2",
            enclosureURL: URL(string: "https://example.test/ep2.mp3")!)
        XCTAssertFalse(reloaded.isPodcastEpisodeDownloaded(otherEpisode))

        // All subscribed episodes are already downloaded: no network is used.
        let count = await reloaded.downloadAllNewPodcastEpisodes()
        XCTAssertEqual(count, 0)
        XCTAssertTrue(reloaded.statusMessage?.contains("No new") ?? false,
                      reloaded.statusMessage ?? "nil")

        let emptyStore = makeStore(
            preferencesStore: preferencesStore,
            podcastStore: PodcastStore(
                directoryURL: sandbox.appendingPathComponent("EmptyPodcasts")))
        XCTAssertEqual(emptyStore.exportPodcastOPML(), "")
        await emptyStore.refreshPodcastFeeds()
        XCTAssertFalse(emptyStore.isRefreshingPodcasts)
        XCTAssertEqual(emptyStore.statusMessage, "No podcast feeds to refresh.")
    }

    // MARK: - device library, merge and removal

    func testDeviceLibraryMergeDedupAndSelectiveRemoval() async throws {
        let sandbox = try temporaryDirectory("library")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let libraryURL = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: libraryURL,
                                                withIntermediateDirectories: true)
        let deviceA = try write(Data("device-a".utf8),
                                to: deviceURL.appendingPathComponent("Music/A.flac"))
        let deviceB = try write(Data("device-b".utf8),
                                to: deviceURL.appendingPathComponent("Music/B.flac"))

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-library"),
            attached: nil)
        await store.refreshFromDevice()

        XCTAssertEqual(store.deviceTracks.map(\.path),
                       ["Music/A.flac", "Music/B.flac"])
        XCTAssertEqual(store.deviceTracks.map(\.kind), [.music, .music])
        XCTAssertEqual(store.deviceTracks.map(\.format), [.flac, .flac])
        XCTAssertEqual(store.deviceTracks.first?.contentHash,
                       try ContentHash.of(fileAt: deviceA))
        XCTAssertEqual(store.libraryTracks.map(\.path),
                       ["Music/A.flac", "Music/B.flac"])
        XCTAssertFalse(store.isStaged(store.deviceTracks[0]))

        // Staged copies merge in; removing a staged track leaves the device alone.
        let stagedD = try write(Data("staged-d".utf8),
                                to: libraryURL.appendingPathComponent("D.flac"))
        await store.addFiles(urls: [stagedD], kind: .music)
        let trackD = try XCTUnwrap(store.stagedTracks.first)
        XCTAssertTrue(store.isStaged(trackD))
        XCTAssertEqual(store.libraryTracks.count, 3)
        store.removeFromLibrary([trackD])
        XCTAssertTrue(store.stagedTracks.isEmpty)
        XCTAssertFalse(store.isStaged(trackD))
        XCTAssertEqual(store.libraryTracks.count, 2)

        // A staged file with the same bytes as a device file is one library row.
        let duplicateA = try write(Data("device-a".utf8),
                                   to: libraryURL.appendingPathComponent("DupA.flac"))
        let stagedC = try write(Data("staged-c".utf8),
                                to: libraryURL.appendingPathComponent("C.flac"))
        await store.addFiles(urls: [duplicateA, stagedC], kind: .music)
        let stagedPaths = Set(store.stagedTracks.map(\.path))
        XCTAssertEqual(stagedPaths, ["Music/DupA.flac", "Music/C.flac"])
        XCTAssertEqual(store.libraryTracks.count, 3,
                       "staged A replaces device A; device B and staged C remain")
        let deviceAHash = try ContentHash.of(fileAt: deviceA)
        let mergedA = try XCTUnwrap(store.libraryTracks.first {
            $0.contentHash == deviceAHash
        })
        XCTAssertEqual(mergedA.path, "Music/DupA.flac",
                       "the staged copy wins by content identity")
        XCTAssertTrue(store.isStaged(mergedA))
        let stagedDup = try XCTUnwrap(store.stagedTracks.first {
            $0.path == "Music/DupA.flac"
        })
        store.removeFromLibrary([stagedDup])
        XCTAssertEqual(Set(store.libraryTracks.map(\.path)),
                       ["Music/A.flac", "Music/B.flac", "Music/C.flac"])

        // Device-only removal is scheduled, not immediate, and passed to the plan.
        let deviceTrackB = try XCTUnwrap(store.deviceTracks.first {
            $0.path == "Music/B.flac"
        })
        store.removeFromLibrary([deviceTrackB])
        XCTAssertEqual(store.pendingDeviceRemovalPaths, ["Music/B.flac"])
        XCTAssertTrue(store.currentPlan?.items.contains {
            $0.action == .remove && $0.path == "Music/B.flac"
        } ?? false)
        XCTAssertTrue(FileManager.default.fileExists(atPath: deviceB.path))

        store.cancelPendingDeviceRemovals()
        XCTAssertTrue(store.pendingDeviceRemovalPaths.isEmpty)
        XCTAssertFalse(store.currentPlan?.items.contains {
            $0.path == "Music/B.flac"
        } ?? false)

        store.removeFromLibrary([deviceTrackB])
        XCTAssertEqual(store.pendingDeviceRemovalPaths, ["Music/B.flac"])
        await store.startSync()
        XCTAssertEqual(store.lastFailures, [])
        XCTAssertTrue(store.statusMessage?.contains("Sync complete.") ?? false,
                      store.statusMessage ?? "nil")
        XCTAssertFalse(FileManager.default.fileExists(atPath: deviceB.path),
                       "the selected device file was removed")
        XCTAssertTrue(FileManager.default.fileExists(atPath: deviceA.path))
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/C.flac").path))
        XCTAssertTrue(store.pendingDeviceRemovalPaths.isEmpty,
                      "successful removals are pruned after the fresh read")
    }

    // MARK: - sync cancellation

    func testCancelSyncResetsFlagAndCancelledRunReportsCancelledWithoutFailures() async throws {
        // Idle cancel is reset by the next start.
        let idleStore = makeStore()
        idleStore.cancelSync()
        XCTAssertTrue(idleStore.isCancellingSync)
        await idleStore.startSync()
        XCTAssertFalse(idleStore.isCancellingSync)

        let sandbox = try temporaryDirectory("cancel")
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
            connected: connectedDevice(at: deviceURL, id: "mock-cancel"),
            attached: nil)
        await store.refreshFromDevice()

        var urls: [URL] = []
        for index in 0..<24 {
            let bytes = Data(repeating: UInt8((index % 250) + 1),
                             count: 1024 * 1024)
            urls.append(try write(bytes,
                                  to: libraryURL.appendingPathComponent("Track\(index).flac")))
        }
        await store.addFiles(urls: urls, kind: .music)
        XCTAssertEqual(store.pendingCount, 24)

        let sync = Task { @MainActor in await store.startSync() }
        for _ in 0..<5000 {
            if store.isSyncing { break }
            try await Task.sleep(nanoseconds: 500_000)
        }
        XCTAssertTrue(store.isSyncing, "the sync must have started")
        store.cancelSync()
        await sync.value

        XCTAssertFalse(store.isSyncing)
        XCTAssertFalse(store.isCancellingSync)
        XCTAssertTrue(store.lastFailures.isEmpty,
                      "cancellation is not a file failure")
        XCTAssertEqual(store.statusMessage, "Sync cancelled.")
        XCTAssertEqual(store.stagedTracks.count, 24,
                       "staged work stays staged for a later sync")
        XCTAssertTrue(temporaryFiles(under: deviceURL).isEmpty,
                      "no partial temporary is left behind")
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Track0.flac").path)
            && store.pendingCount == 0,
            "a cancelled run cannot claim everything landed")
    }

    func testLyricsLookupStaysOfflineWhenDisabled() async throws {
        final class CountingTransport: HTTPTransport, @unchecked Sendable {
            var requestCount: Int { lock.withLock { $0 } }
            private let lock = OSAllocatedUnfairLock(initialState: 0)
            func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
                lock.withLock { $0 += 1 }
                return (Data(), HTTPURLResponse(url: request.url!, statusCode: 200,
                                                httpVersion: nil, headerFields: nil)!)
            }
        }

        let sandbox = try temporaryDirectory("lyrics-off")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let transport = CountingTransport()
        let store = makeStore(lyricsTransport: transport)
        XCTAssertFalse(store.lyricsLookupEnabled)
        XCTAssertFalse(store.metadataLookupEnabled)

        let audio = try write(Data("fake-audio".utf8),
                              to: sandbox.appendingPathComponent("Song.flac"))
        await store.addFiles(urls: [audio], kind: .music)
        let fetched = await store.fetchLyrics(for: store.stagedTracks)
        XCTAssertEqual(fetched, 0)
        XCTAssertFalse(store.isFetchingLyrics)
        XCTAssertEqual(transport.requestCount, 0,
                       "disabled lyrics lookup must not touch the network")
        XCTAssertTrue(store.statusMessage?.contains("turned off") ?? false,
                      store.statusMessage ?? "nil")
    }

    // MARK: - storage breakdown

    func testStorageBreakdownIncludesCoversAndClearsWithoutDevice() async throws {
        let sandbox = try temporaryDirectory("storage")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let musicURL = try write(Data(repeating: 0x41, count: 2_048),
                                 to: deviceURL.appendingPathComponent(
                                    "Music/Album/Track.flac"))
        _ = musicURL
        let coverURL = try write(Data(repeating: 0x42, count: 512),
                                 to: deviceURL.appendingPathComponent(
                                    "Covers/cover-a.rgb68"))
        _ = coverURL

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        XCTAssertNil(store.storageBreakdown)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-storage"),
            attached: nil)
        await store.refreshFromDevice()

        let breakdown = try XCTUnwrap(store.storageBreakdown)
        XCTAssertEqual(breakdown.entryCount, 1)
        XCTAssertEqual(breakdown.bytes(for: .music), 2_048)
        XCTAssertEqual(breakdown.coverFileCount, 1)
        XCTAssertEqual(breakdown.coverBytes, 512)
        XCTAssertEqual(breakdown.totalBytes, 2_560)
        XCTAssertEqual(breakdown.largestAlbums.first?.album, "Album")

        monitor.setDevicesForTesting(connected: nil, attached: nil)
        await store.refreshFromDevice()
        XCTAssertNil(store.storageBreakdown)
    }

    // MARK: - cached artwork

    func testCachedArtworkPersistsAndWritesDeviceOnlyCovers() async throws {
        let sandbox = try temporaryDirectory("artwork")
        defer { try? FileManager.default.removeItem(at: sandbox) }
        let deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        let cacheURL = sandbox.appendingPathComponent("cache", isDirectory: true)
        let audioURL = try write(Data("covered-device-audio".utf8),
                                 to: deviceURL.appendingPathComponent(
                                    "Music/Covered.flac"))
        let audioHash = try ContentHash.of(fileAt: audioURL)
        let png = try solidPNG()
        let cache = EditorialCacheStore(baseURL: cacheURL)

        let first = makeStore(editorialCache: cache)
        let track = Track(contentHash: audioHash, path: "Music/Covered.flac",
                          bytes: 21, format: .flac, sampleRate: 44_100,
                          bitDepth: 16)
        try first.cacheFetchedCover(png, for: [track],
                                    cacheKey: "album::Artist::Album")
        XCTAssertEqual(first.cachedArtwork(for: audioHash), png)
        XCTAssertEqual(cache.loadCoverData(
            forKey: ArtworkBatchService.trackCacheKey(for: audioHash)), png,
            "cacheFetchedCover writes the per-track cache key")

        // A fresh store over the same cache finds the cover after a restart.
        let second = makeStore(editorialCache: cache)
        XCTAssertNil(second.fetchedCovers[audioHash])
        XCTAssertEqual(second.cachedArtwork(for: audioHash), png)

        // Writing the index also writes cached covers for device-only entries.
        let monitor = DeviceMonitor()
        let connectedStore = makeStore(monitor: monitor, editorialCache: cache)
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-artwork"),
            attached: nil)
        await connectedStore.refreshFromDevice()
        XCTAssertTrue(connectedStore.deviceTracks.contains {
            $0.contentHash == audioHash
        })
        XCTAssertEqual(connectedStore.cachedArtwork(for: audioHash), png)

        await connectedStore.startSync()
        XCTAssertTrue(connectedStore.statusMessage?.contains("Index written")
                      ?? false, connectedStore.statusMessage ?? "nil")
        let coversURL = deviceURL.appendingPathComponent("Covers", isDirectory: true)
        let cover68 = coversURL.appendingPathComponent(
            DenPodCoverWriter.fileName(hash64: audioHash.contentHashLow, size: 68))
        let cover112 = coversURL.appendingPathComponent(
            DenPodCoverWriter.fileName(hash64: audioHash.contentHashLow, size: 112))
        XCTAssertTrue(FileManager.default.fileExists(atPath: cover68.path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: cover112.path))
        XCTAssertEqual(try Data(contentsOf: cover68).count,
                       DenPodCoverWriter.bytes68)
        XCTAssertEqual(try Data(contentsOf: cover112).count,
                       DenPodCoverWriter.bytes112)
    }
}
