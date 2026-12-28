// DenPod companion tests — regression coverage for the Companion State bug
// hunt fixes (CC3, PI1, PI4, CC12, CC5, V12, C1, CC4, CC13). Each test names
// the finding it pins in its doc comment; the finding IDs come from the
// read-only bug-hunt register.

import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class BugHuntStateFixTests: XCTestCase {

    private nonisolated(unsafe) var sandbox: URL!
    private nonisolated(unsafe) var deviceURL: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-statefix-\(UUID().uuidString)",
                                    isDirectory: true)
        deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let sandbox { try? FileManager.default.removeItem(at: sandbox) }
        try super.tearDownWithError()
    }

    // MARK: - fixtures

    private func makeStore(monitor: DeviceMonitor = DeviceMonitor(),
                           memoryPinStore: MemoryPinStore? = nil,
                           serviceModeTransport: (any ServiceModeTransport)? = nil) -> CompanionStore {
        let store = CompanionStore(monitor: monitor,
                                   serviceModeTransport: serviceModeTransport,
                                   secretStore: InMemorySecretStore(),
                                   memoryPinStore: memoryPinStore)
        store.updateFeedURL = ""
        return store
    }

    private func connectDevice(_ monitor: DeviceMonitor,
                               mountURL: URL? = nil,
                               id: String = "mock-statefix",
                               isServiceMode: Bool = false) {
        monitor.setDevicesForTesting(connected: ConnectedDevice(
            id: id, name: "DenPod Classic",
            mountURL: mountURL ?? deviceURL,
            bsdDisk: "disk42", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil,
            isServiceMode: isServiceMode), attached: nil)
    }

    private func hash(_ repeating: String) -> ContentHash {
        ContentHash(String(repeating: repeating, count: 32))!
    }

    private func indexTrack(path: String = "Music/Dawn Chorus.flac",
                            hash: ContentHash? = nil,
                            title: String = "Dawn Chorus") -> DenPodIndexTrack {
        DenPodIndexTrack(
            contentHash: hash ?? self.hash("ab"),
            path: path,
            artist: "Boards of Canada",
            album: "Geogaddi",
            title: title,
            lengthBytes: 1_000,
            durationMilliseconds: 200_000,
            format: .flac)
    }

    /// A pin frame for `StateLogFormatter.encodePartition`, carrying the low
    /// hash the index record joins on.
    private func pinFrame(hashLow: UInt64, positionMS: UInt32,
                          sequence: UInt32) -> (type: UInt16, key: UInt32, payload: Data) {
        let pin = DeviceMemoryPin(contentHashLow: hashLow,
                                  positionMS: positionMS,
                                  sequence: sequence)
        return (type: DeviceMemoryPin.stateLogRecordType,
                key: (sequence - 1) & 63,
                payload: Data(pin.encodedPayload))
    }

    private func writeStateImage(frames: [(type: UInt16, key: UInt32, payload: Data)],
                                 named name: String = "state.df") throws -> URL {
        let data = StateLogFormatter.encodePartition(
            bank0Frames: frames,
            bankSize: 32 * 1024 * 1024)
        let url = sandbox.appendingPathComponent(name)
        try data.write(to: url)
        return url
    }

    // MARK: - CC3: an unclean partial snapshot must not publish an index

    /// CC3: a partial NONEMPTY snapshot from an unclean read used to pass the
    /// write gate (only the empty case was refused) and replace a larger
    /// previous index with a smaller one. The gate now refuses any index
    /// publication from an unclean snapshot.
    func testPartialUncleanSnapshotCannotReplaceLargerPreviousIndex() async throws {
        let indexURL = deviceURL.appendingPathComponent(DenPodIndexWriter.fileName)
        let kept = [indexTrack(path: "Music/A.flac", hash: hash("ab"), title: "A"),
                    indexTrack(path: "Music/B.flac", hash: hash("cd"), title: "B")]
        _ = try DenPodIndexWriter.write(kept, to: indexURL)
        let indexBefore = try Data(contentsOf: indexURL)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        // One entry only, and the read that produced it was not clean.
        monitor.setSnapshotForTesting(DeviceSnapshot(
            entries: [DeviceEntry(sourceHash: hash("ab"),
                                  path: "Music/A.flac",
                                  bytes: 1_000,
                                  kind: .music,
                                  format: .flac)],
            freeBytes: 50_000_000,
            readWasClean: false))
        connectDevice(monitor)
        store.markSettingsChanged()

        await store.startSync()

        XCTAssertEqual(try Data(contentsOf: indexURL), indexBefore,
                       "a partial unclean snapshot must not replace the larger previous index")
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL).count, 2)
        XCTAssertTrue(store.statusMessage?.contains("could not be written") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
    }

    /// CC3 control: the same partial entry list from a CLEAN read is the whole
    /// volume, so repairing the index down to it is allowed.
    func testCleanSnapshotMayRepairIndexDownward() async throws {
        let indexURL = deviceURL.appendingPathComponent(DenPodIndexWriter.fileName)
        let kept = [indexTrack(path: "Music/A.flac", hash: hash("ab"), title: "A"),
                    indexTrack(path: "Music/B.flac", hash: hash("cd"), title: "B")]
        _ = try DenPodIndexWriter.write(kept, to: indexURL)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        monitor.setSnapshotForTesting(DeviceSnapshot(
            entries: [DeviceEntry(sourceHash: hash("ab"),
                                  path: "Music/A.flac",
                                  bytes: 1_000,
                                  kind: .music,
                                  format: .flac)],
            freeBytes: 50_000_000,
            readWasClean: true))
        connectDevice(monitor)
        store.markSettingsChanged()

        await store.startSync()

        let records = try DenPodIndexWriter.readTracks(at: indexURL)
        XCTAssertEqual(records.count, 1,
                       "a clean read is the whole volume; the index may be repaired down to it")
        XCTAssertEqual(records.first?.path, "Music/A.flac")
    }

    // MARK: - PI1: index failure must not import pins from the stale cache

    /// PI1: when the device index cannot be read, the import used to resolve
    /// the image's pins against `lastHistoryIndexTracks` — the cache of an
    /// earlier, successful import — permanently saving pins with another
    /// index's metadata, and to retain the rejected snapshot beside the old
    /// tracks. Neither may happen now.
    func testIndexFailureImportsNoPinsAndKeepsRetainedState() async throws {
        let hashLow: UInt64 = 0x1122_3344_5566_7788
        var bytes = [UInt8](repeating: 0, count: 32)
        for index in 0..<8 {
            bytes[index] = UInt8(truncatingIfNeeded: hashLow >> (8 * UInt64(index)))
        }
        let hex = bytes.map { String(format: "%02x", $0) }.joined()
        let trackHash = ContentHash(hex)!

        let indexURL = deviceURL.appendingPathComponent(DenPodIndexWriter.fileName)
        try DenPodIndexWriter.write(
            [indexTrack(hash: trackHash)], to: indexURL)

        let pinStoreURL = sandbox.appendingPathComponent("pins", isDirectory: true)
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor,
                              memoryPinStore: MemoryPinStore(baseURL: pinStoreURL))
        connectDevice(monitor)

        // First import succeeds: one pin resolved against the live index.
        let firstImage = try writeStateImage(
            frames: [pinFrame(hashLow: hashLow, positionMS: 1_000, sequence: 1)],
            named: "first.df")
        _ = await store.importStateLogScrobbles(from: firstImage)
        XCTAssertEqual(store.memoryPinStore.loadAll().count, 1,
                       "the first import resolved its pin against the live index")
        let tracksAfterFirst = store.lastHistoryIndexTracks
        XCTAssertEqual(tracksAfterFirst.count, 1)

        // The index becomes unreadable; a second image carries a new pin.
        try Data("corrupt index".utf8).write(to: indexURL)
        let secondImage = try writeStateImage(
            frames: [pinFrame(hashLow: hashLow, positionMS: 2_000, sequence: 2)],
            named: "second.df")
        let message = await store.importStateLogScrobbles(from: secondImage)

        XCTAssertTrue(message.contains("device index"), message)
        XCTAssertEqual(store.memoryPinStore.loadAll().count, 1,
                       "the failed import must not resolve pins against the stale index cache")
        XCTAssertEqual(store.lastHistoryIndexTracks, tracksAfterFirst,
                       "the retained index records must not be mutated by a failed import")
        XCTAssertEqual(store.lastScrobbledSequence, 0,
                       "the watermark must not move on a failed import")
    }

    // MARK: - V12: a pin-save failure is thrown, not swallowed

    /// V12: `importStateLogPins` used to catch every save error and return 0,
    /// so a pin persistence failure was silent. It now throws.
    func testPinImportSaveFailureThrows() throws {
        let blocked = sandbox.appendingPathComponent("blocked-pins")
        try Data("plain file".utf8).write(to: blocked)
        let store = makeStore(memoryPinStore: MemoryPinStore(baseURL: blocked))

        let track = indexTrack()
        let pin = DeviceMemoryPin(contentHashLow: track.contentHashLow,
                                  positionMS: 1_000, sequence: 1)
        XCTAssertThrowsError(
            try store.importStateLogPins([pin],
                                         indexTracks: [track]))
    }

    /// V12 control: with a working store the same call resolves and persists.
    func testPinImportResolvesAndPersists() throws {
        let pinStoreURL = sandbox.appendingPathComponent("pins-ok", isDirectory: true)
        let store = makeStore(memoryPinStore: MemoryPinStore(baseURL: pinStoreURL))
        let track = indexTrack()

        let pin = DeviceMemoryPin(contentHashLow: track.contentHashLow,
                                  positionMS: 5_000, sequence: 7)
        let added = try store.importStateLogPins([pin], indexTracks: [track])

        XCTAssertEqual(added, 1)
        let stored = store.memoryPinStore.loadAll()
        XCTAssertEqual(stored.count, 1)
        XCTAssertEqual(stored.first?.trackTitle, "Dawn Chorus")
        XCTAssertEqual(stored.first?.artist, "Boards of Canada")
        // A re-import of the same tuple is a no-op.
        XCTAssertEqual(try store.importStateLogPins([pin], indexTracks: [track]), 0)
    }

    // MARK: - PI4 / CC12: import and flush single-flight each other

    /// PI4: a second state-log import asked for mid-flight is refused.
    func testConcurrentImportIsRefused() async throws {
        let store = makeStore()
        store.isImportingStateLog = true
        let image = try writeStateImage(frames: [])

        let message = await store.importStateLogScrobbles(from: image)

        XCTAssertTrue(message.contains("already running"), message)
    }

    /// CC12: a flush asked for while an import is in flight is refused, so the
    /// two never run their store read-modify-writes concurrently.
    func testFlushRefusedWhileImportInFlight() async throws {
        let store = makeStore()
        store.scrobblingEnabled = true
        store.isImportingStateLog = true

        let sent = await store.flushPendingScrobbles(transport: AcceptingTransport())

        XCTAssertEqual(sent, 0)
        XCTAssertTrue(store.statusMessage?.contains("state-log import") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
    }

    /// CC12, the other direction, with a real interlock: a flush parked on the
    /// wire holds `isFlushingScrobbles`, and an import asked for then is
    /// refused instead of interleaving its awaits with the flush's.
    func testImportRefusedWhileFlushInFlight() async throws {
        let entry = ScrobbleEntry(artist: "A", track: "T",
                                  playedAtUnixSeconds: 1, sequence: 1)
        try ScrobbleHistoryStore.write([entry], to: deviceURL)
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        connectDevice(monitor)
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"
        let transport = GatedTransport()

        let flushTask = Task { @MainActor in
            await store.flushPendingScrobbles(transport: transport)
        }
        await transport.waitUntilEntered()

        let image = try writeStateImage(frames: [])
        let message = await store.importStateLogScrobbles(from: image)
        XCTAssertTrue(message.contains("flush"), message)

        transport.openGate()
        let sent = await flushTask.value
        XCTAssertEqual(sent, 1)
    }

    // MARK: - CC5: an empty-outbox flush retires stale tombstones

    /// CC5: the flush used to return before stale-tombstone retirement when
    /// the outbox was empty, leaving a tombstone on the volume forever after a
    /// failed `retireSent` — where it would suppress a genuinely new play that
    /// later reused the same identity. The retirement now runs first.
    func testEmptyOutboxFlushRetiresStaleTombstones() async throws {
        let entry = ScrobbleEntry(artist: "A", track: "T",
                                  playedAtUnixSeconds: 1, sequence: 1)
        // A tombstone with no outbox entry: the cleanup already happened (or
        // the play is gone), but retiring it failed last time.
        try ScrobbleHistoryStore.recordSent([entry], to: deviceURL)
        XCTAssertEqual(try ScrobbleHistoryStore.readSentIdentities(from: deviceURL).count, 1)

        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor)
        connectDevice(monitor)
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"

        let sent = await store.flushPendingScrobbles(transport: AcceptingTransport())

        XCTAssertEqual(sent, 0, "nothing is in the outbox, so nothing is sent")
        XCTAssertTrue(try ScrobbleHistoryStore.readSentIdentities(from: deviceURL).isEmpty,
                      "the stale tombstone is retired even though the outbox was empty")
    }

    // MARK: - C1: lyric sidecar reads are bounded and refuse symlinks

    func testLyricSidecarReadAcceptsASmallRegularFile() throws {
        let url = sandbox.appendingPathComponent("song.lrc")
        try Data("[00:01.00]hello".utf8).write(to: url)
        XCTAssertEqual(readLyricSidecarBounded(at: url),
                       Data("[00:01.00]hello".utf8))
    }

    /// C1: a symlinked sidecar is refused instead of followed.
    func testLyricSidecarReadRefusesSymlink() throws {
        let real = sandbox.appendingPathComponent("real.lrc")
        try Data("[00:01.00]hello".utf8).write(to: real)
        let link = sandbox.appendingPathComponent("link.lrc")
        try FileManager.default.createSymbolicLink(at: link,
                                                   withDestinationURL: real)
        XCTAssertNil(readLyricSidecarBounded(at: link),
                     "a symlinked sidecar must not be followed")
        XCTAssertNotNil(readLyricSidecarBounded(at: real))
    }

    /// C1: a sidecar past the cap is refused instead of read without bound.
    func testLyricSidecarReadRefusesOversizedFile() throws {
        let url = sandbox.appendingPathComponent("big.lrc")
        try Data(repeating: 0x41, count: maxLyricSidecarBytes + 1).write(to: url)
        XCTAssertNil(readLyricSidecarBounded(at: url))
    }

    // MARK: - CC4: a relock is only claimed when the device confirms it

    /// CC4: a relock that still answers writable used to be reported as
    /// "returned to read-only". The store now says what the device answered.
    func testRelockReportsUnconfirmedWhenDeviceStillWritable() async {
        let transport = StubServiceModeTransport(
            relockResult: .success(ServiceModeStatus(isReadOnly: false,
                                                     canUnlock: true,
                                                     unlockedOnce: true)))
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor,
                              serviceModeTransport: transport)
        connectDevice(monitor, isServiceMode: true)

        await store.relockServiceMode()

        XCTAssertTrue(store.statusMessage?.contains("did not confirm") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
        XCTAssertFalse(store.statusMessage?.contains("returned to read-only") ?? true)
        XCTAssertEqual(store.serviceModeStatus?.isReadOnly, false,
                       "the status the device actually answered stays on display")
    }

    /// CC4: a transport failure is carried as an error, not swallowed into a
    /// success-looking status.
    func testRelockTransportFailureIsReported() async {
        struct StubError: Error, LocalizedError {
            var errorDescription: String? { "transport gone" }
        }
        let transport = StubServiceModeTransport(
            relockResult: .failure(StubError()))
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor,
                              serviceModeTransport: transport)
        connectDevice(monitor, isServiceMode: true)

        await store.relockServiceMode()

        XCTAssertTrue(store.statusMessage?.contains("Could not relock") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
        XCTAssertEqual(store.serviceModeStatusError, "transport gone")
    }

    /// CC4 control: a relock the device confirms read-only is still claimed.
    func testRelockConfirmedReadOnlyIsClaimed() async {
        let transport = StubServiceModeTransport(
            relockResult: .success(ServiceModeStatus(isReadOnly: true,
                                                     canUnlock: true,
                                                     unlockedOnce: true)))
        let monitor = DeviceMonitor()
        let store = makeStore(monitor: monitor,
                              serviceModeTransport: transport)
        connectDevice(monitor, isServiceMode: true)

        await store.relockServiceMode()

        XCTAssertEqual(store.statusMessage, "DenPod returned to read-only Service Mode.")
        XCTAssertEqual(store.serviceModeStatus?.isReadOnly, true)
    }

    // MARK: - CC13: the blanket AAC switch re-derives staged paths

    /// CC13: a track staged as `.m4a` while the blanket switch was on used to
    /// keep that path after the switch turned off, so the planner copied its
    /// original bytes under an `.m4a` name. The toggle now re-derives the
    /// staged paths through the same rule staging uses.
    func testBlanketAACToggleRederivesStagedPaths() {
        let store = makeStore()
        let flacHash = hash("ef")
        let source = sandbox.appendingPathComponent("song.flac")
        store.stagedRecords[flacHash] = StagedTrack(
            track: Track(contentHash: flacHash, path: "Music/song.flac",
                         bytes: 100, format: .flac,
                         sampleRate: 44_100, bitDepth: 16, kind: .music),
            sourceURL: source, channels: 2, lyrics: nil)
        store.stagedOrder.append(flacHash)

        store.convertAllToAAC320 = true
        XCTAssertEqual(store.stagedTracks.first?.path, "Music/song.m4a",
                       "under the blanket switch the destination is the AAC container")

        store.convertAllToAAC320 = false
        XCTAssertEqual(store.stagedTracks.first?.path, "Music/song.flac",
                       "after the switch turns off the path names the bytes actually copied")
    }

    /// CC13: re-derivation keeps same-stem destinations unique, the way
    /// staging's counter always did.
    func testBlanketAACToggleKeepsSameStemPathsUnique() {
        let store = makeStore()
        for (hex, ext, format) in [("aa", "flac", AudioFormat.flac),
                                   ("bb", "mp3", AudioFormat.mp3)] {
            let h = hash(hex)
            store.stagedRecords[h] = StagedTrack(
                track: Track(contentHash: h, path: "Music/song.\(ext)",
                             bytes: 100, format: format,
                             sampleRate: 44_100, bitDepth: 16, kind: .music),
                sourceURL: sandbox.appendingPathComponent("song.\(ext)"),
                channels: 2, lyrics: nil)
            store.stagedOrder.append(h)
        }

        store.convertAllToAAC320 = true

        let paths = store.stagedTracks.map(\.path)
        XCTAssertEqual(paths.count, 2)
        XCTAssertEqual(Set(paths).count, 2, "same-stem tracks must not collide: \(paths)")
        XCTAssertTrue(paths.allSatisfy { $0.hasSuffix(".m4a") }, paths.joined())
    }

    /// CC13: playlists name tracks by path, so a re-derived path rewrites the
    /// rows that referenced the old one instead of orphaning them.
    func testBlanketAACToggleRemapsPlaylistReferences() {
        let store = makeStore()
        let flacHash = hash("ef")
        store.stagedRecords[flacHash] = StagedTrack(
            track: Track(contentHash: flacHash, path: "Music/song.flac",
                         bytes: 100, format: .flac,
                         sampleRate: 44_100, bitDepth: 16, kind: .music),
            sourceURL: sandbox.appendingPathComponent("song.flac"),
            channels: 2, lyrics: nil)
        store.stagedOrder.append(flacHash)
        store.addPlaylist(name: "Favourites", trackPaths: ["Music/song.flac"])

        store.convertAllToAAC320 = true

        XCTAssertEqual(store.playlists.first?.trackPaths, ["Music/song.m4a"])
        XCTAssertTrue(store.playlistsDirty,
                      "the rewritten playlist must be marked for the next sync")
    }
}

// MARK: - test doubles

private final class AcceptingTransport: HTTPTransport, @unchecked Sendable {
    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                       httpVersion: nil, headerFields: nil)!
        return (Data(#"{"status":"ok"}"#.utf8), response)
    }
}

/// A transport that holds the request open until the test opens the gate, so
/// a flush is genuinely in flight when the second call is made.
private final class GatedTransport: HTTPTransport, @unchecked Sendable {
    private let lock = NSLock()
    private var requestCount = 0
    private var enterContinuation: CheckedContinuation<Void, Never>?
    private var releaseContinuation: CheckedContinuation<Void, Never>?
    private var released = false

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        lock.withLock { requestCount += 1 }
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in
            lock.withLock {
                if released {
                    cont.resume()
                } else {
                    releaseContinuation = cont
                    let enter = enterContinuation
                    enterContinuation = nil
                    enter?.resume()
                }
            }
        }
        let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                       httpVersion: nil, headerFields: nil)!
        return (Data(#"{"status":"ok"}"#.utf8), response)
    }

    func waitUntilEntered() async {
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in
            lock.withLock {
                if requestCount > 0 {
                    cont.resume()
                } else {
                    enterContinuation = cont
                }
            }
        }
    }

    func openGate() {
        let cont = lock.withLock { () -> CheckedContinuation<Void, Never>? in
            released = true
            let cont = releaseContinuation
            releaseContinuation = nil
            return cont
        }
        cont?.resume()
    }
}

private final class StubServiceModeTransport: ServiceModeTransport, @unchecked Sendable {
    let relockResult: Result<ServiceModeStatus, Error>

    init(relockResult: Result<ServiceModeStatus, Error>) {
        self.relockResult = relockResult
    }

    func queryStatus() async throws -> ServiceModeStatus {
        ServiceModeStatus(isReadOnly: true, canUnlock: true, unlockedOnce: false)
    }

    func requestWriteUnlock() async throws -> ServiceModeStatus {
        ServiceModeStatus(isReadOnly: false, canUnlock: true, unlockedOnce: true)
    }

    func relock() async throws -> ServiceModeStatus {
        try relockResult.get()
    }
}
