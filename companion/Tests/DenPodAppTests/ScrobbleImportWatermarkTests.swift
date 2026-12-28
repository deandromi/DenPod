// DenPod companion tests — the scrobble import watermark survives a relaunch.
//
// The bug: `CompanionStore.lastScrobbledSequence` was session memory only, so
// after a relaunch the same 0xDF state image re-appended the whole 32-slot
// ring to `.denpod/scrobbles.json`: play counts inflated and an opt-in flush
// would have re-sent plays. The watermark now lives beside the entries it
// guards, and each entry carries its device sequence as a second guard.
//
// The state image is a real partition, built by `StateLogFormatter` at the
// device's 32 MiB bank size, and the index is written by the app's own
// `DenPodIndexWriter`: the import path here is the one the app runs.

import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class ScrobbleImportWatermarkTests: XCTestCase {

    // `setUpWithError`/`tearDownWithError` are nonisolated XCTest hooks;
    // the suite itself only ever runs on the main actor.
    private nonisolated(unsafe) var sandbox: URL!
    private nonisolated(unsafe) var deviceURL: URL!
    /// The digest's first eight bytes, read little-endian: the value the index
    /// record, the state image and the reader all join on.
    private let hashLow: UInt64 = 0x1122_3344_5566_7788

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-watermark-\(UUID().uuidString)",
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

    private func indexTrack() -> DenPodIndexTrack {
        var bytes = [UInt8](repeating: 0, count: 32)
        for index in 0..<8 {
            bytes[index] = UInt8(truncatingIfNeeded: hashLow >> (8 * UInt64(index)))
        }
        let hex = bytes.map { String(format: "%02x", $0) }.joined()
        return DenPodIndexTrack(
            contentHash: ContentHash(hex)!,
            path: "Music/Dawn Chorus.flac",
            artist: "Boards of Canada",
            album: "Geogaddi",
            title: "Dawn Chorus",
            lengthBytes: 1_000,
            durationMilliseconds: 200_000)
    }

    private func scrobbleFrame(sequence: UInt32)
        -> (type: UInt16, key: UInt32, payload: Data) {
        var payload = [UInt8](repeating: 0, count: 24)
        RecordBytes.put(hashLow, into: &payload, at: 0)
        RecordBytes.put(UInt32(100_000), into: &payload, at: 8)
        RecordBytes.put(UInt32(200_000), into: &payload, at: 12)
        RecordBytes.put(sequence, into: &payload, at: 16)
        RecordBytes.put(UInt32(0), into: &payload, at: 20)
        return (type: 5, key: (sequence - 1) & 31, payload: Data(payload))
    }

    /// A two-bank 0xDF image with ring sequences 1 and 2, at the device's own
    /// bank size so `StateLogReader.read(from:)` opens it as it opens a device.
    private func writeStateImage() throws -> URL {
        let data = StateLogFormatter.encodePartition(
            bank0Frames: [scrobbleFrame(sequence: 1), scrobbleFrame(sequence: 2)],
            bankSize: 32 * 1024 * 1024)
        let url = sandbox.appendingPathComponent("state.df")
        try data.write(to: url)
        return url
    }

    private func makeStore() -> CompanionStore {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let device = ConnectedDevice(
            id: "mock-watermark",
            name: "DenPod Classic",
            mountURL: deviceURL,
            bsdDisk: "disk42",
            totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1,
            failureCode: nil)
        monitor.setDevicesForTesting(connected: device, attached: nil)
        return store
    }

    private final class AcceptingTransport: HTTPTransport, @unchecked Sendable {
        var requests: [URLRequest] = []
        func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
            requests.append(request)
            let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                           httpVersion: nil, headerFields: nil)!
            return (Data(#"{"status":"ok"}"#.utf8), response)
        }
    }

    private final class AppendingTransport: HTTPTransport, @unchecked Sendable {
        let mountURL: URL
        let newEntry: ScrobbleEntry

        init(mountURL: URL, newEntry: ScrobbleEntry) {
            self.mountURL = mountURL
            self.newEntry = newEntry
        }

        func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
            try ScrobbleHistoryStore.append(newEntry, to: mountURL)
            let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                           httpVersion: nil, headerFields: nil)!
            return (Data(#"{"status":"ok"}"#.utf8), response)
        }
    }

    // MARK: - the regression

    func testReimportAfterRelaunchKeepsStoredPlaysAndHistoryUnchanged() async throws {
        try DenPodIndexWriter.write(
            [indexTrack()],
            to: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName))
        let image = try writeStateImage()

        // First import: two ring plays stored, watermark persisted beside them.
        let first = makeStore()
        _ = await first.importStateLogScrobbles(from: image)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL).count, 2)
        XCTAssertEqual(first.lastScrobbledSequence, 2)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: deviceURL), 2)
        XCTAssertEqual(first.listeningHistory.totalPlayCount, 2)
        XCTAssertEqual(first.listeningHistory.playCounts.first?.count, 2)

        // A fresh store is a relaunch: the watermark comes back from the
        // volume, not from the previous store's memory.
        let second = makeStore()
        _ = await second.importStateLogScrobbles(from: image)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL).count, 2,
                       "a re-import after relaunch appended the ring again")
        XCTAssertEqual(second.lastScrobbledSequence, 2)
        XCTAssertEqual(second.listeningHistory.totalPlayCount, 2)
        XCTAssertEqual(second.listeningHistory.playCounts.first?.count, 2)

        // Even a lost watermark file cannot duplicate the stored plays: the
        // entries carry their device sequence, and the watermark is rewritten.
        try FileManager.default.removeItem(
            at: ScrobbleHistoryStore.watermarkURL(for: deviceURL))
        let third = makeStore()
        _ = await third.importStateLogScrobbles(from: image)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL).count, 2)
        XCTAssertEqual(third.lastScrobbledSequence, 2)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: deviceURL), 2)

        // The opt-in flush is unchanged: it sends the stored plays once,
        // clears them, and the ring remains the history record afterwards.
        second.scrobblingEnabled = true
        second.listenBrainzToken = "test-token"
        let transport = AcceptingTransport()
        let sent = await second.flushPendingScrobbles(transport: transport)
        XCTAssertEqual(sent, 2)
        XCTAssertEqual(transport.requests.count, 1)
        XCTAssertEqual(second.pendingScrobbleCount, 0)
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: deviceURL).isEmpty)
        XCTAssertEqual(second.listeningHistory.totalPlayCount, 2)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: deviceURL), 2,
                       "a flush must not reset the watermark, or the ring re-imports")

        // The re-send case: after a flush the stored plays are gone, so only
        // the persisted watermark can stop the same ring being imported (and
        // flushed) a second time.
        let fourth = makeStore()
        _ = await fourth.importStateLogScrobbles(from: image)
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: deviceURL).isEmpty,
                      "the flushed ring was imported again")
        XCTAssertEqual(fourth.pendingScrobbleCount, 0)
        XCTAssertEqual(fourth.listeningHistory.totalPlayCount, 2)
    }

    func testIndexFailureStopsImportBeforeTheWatermarkAdvances() async throws {
        let image = try writeStateImage()
        let indexURL = deviceURL.appendingPathComponent(DenPodIndexWriter.fileName)
        try Data("corrupt index".utf8).write(to: indexURL)
        let store = makeStore()

        let message = await store.importStateLogScrobbles(from: image)

        XCTAssertTrue(message.contains("device index"), message)
        XCTAssertEqual(store.lastScrobbledSequence, 0)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: deviceURL), 0)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL), [])
    }

    func testFlushKeepsAPlayAppendedWhileTheRequestWasInFlight() async throws {
        let first = ScrobbleEntry(artist: "A", track: "First",
                                  playedAtUnixSeconds: 1, sequence: 1)
        let newer = ScrobbleEntry(artist: "A", track: "Newer",
                                  playedAtUnixSeconds: 2, sequence: 2)
        try ScrobbleHistoryStore.write([first], to: deviceURL)
        try ScrobbleHistoryStore.writeWatermark(1, to: deviceURL)
        let store = makeStore()
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"
        let transport = AppendingTransport(mountURL: deviceURL, newEntry: newer)

        let sent = await store.flushPendingScrobbles(transport: transport)

        XCTAssertEqual(sent, 1)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL), [newer])
        XCTAssertEqual(store.pendingScrobbleCount, 1)
    }

    // MARK: - crash, retry and fault injection

    /// The crash state this suite exists for: the service accepted the plays
    /// and the tombstone was written, but the process died before the local
    /// cleanup. The next flush must finish the cleanup without putting the
    /// accepted plays on the wire again.
    func testFlushRecoversAcceptedPlaysWithoutResendingThem() async throws {
        let e1 = ScrobbleEntry(artist: "A", track: "One",
                               playedAtUnixSeconds: 1, sequence: 1)
        let e2 = ScrobbleEntry(artist: "A", track: "Two",
                               playedAtUnixSeconds: 2, sequence: 2)
        try ScrobbleHistoryStore.write([e1, e2], to: deviceURL)
        try ScrobbleHistoryStore.recordSent([e1, e2], to: deviceURL)

        let store = makeStore()
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"
        let transport = AcceptingTransport()

        let sent = await store.flushPendingScrobbles(transport: transport)

        XCTAssertEqual(sent, 0, "already-accepted plays are never re-sent")
        XCTAssertEqual(transport.requests.count, 0,
                       "the recovery run must not put a request on the wire")
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: deviceURL).isEmpty,
                      "the recovery run finishes the local cleanup")
        XCTAssertTrue(try ScrobbleHistoryStore.readSentIdentities(from: deviceURL).isEmpty,
                      "tombstones are retired once the removal is confirmed")
        XCTAssertEqual(store.pendingScrobbleCount, 0)
        XCTAssertTrue(store.statusMessage?.contains("without re-sending") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
    }

    /// Fault injection: the cable comes out mid-request, after the service
    /// accepted the batch but before any local record could be written. The
    /// flush must report what actually happened — accepted, kept, and
    /// possibly re-sent — instead of claiming a cleanup that never ran.
    func testAcceptedThenCleanupFailureKeepsPlaysAndSaysAtLeastOnce() async throws {
        let e1 = ScrobbleEntry(artist: "A", track: "One",
                               playedAtUnixSeconds: 1, sequence: 1)
        let e2 = ScrobbleEntry(artist: "A", track: "Two",
                               playedAtUnixSeconds: 2, sequence: 2)
        try ScrobbleHistoryStore.write([e1, e2], to: deviceURL)

        let store = makeStore()
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"
        let transport = CablePullTransport(mountURL: deviceURL)

        let sent = await store.flushPendingScrobbles(transport: transport)

        XCTAssertEqual(sent, 2, "the service accepted the batch")
        XCTAssertEqual(transport.requests.count, 1)
        XCTAssertTrue(store.statusMessage?.contains("at-least-once") ?? false,
                      "the failure must be honest about possible re-sends, got: \(store.statusMessage ?? "nil")")
        XCTAssertTrue(store.statusMessage?.contains("may be sent again") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
    }

    /// Fault injection on the import side: the store directory is blocked by
    /// a plain file, so every append fails. The watermark must not advance
    /// over plays that never landed, and the retry must store them exactly
    /// once — in the store, not twice across store and session.
    func testImportStoreFailureDoesNotAdvanceWatermarkAndRetryDoesNotDuplicate() async throws {
        try DenPodIndexWriter.write(
            [indexTrack()],
            to: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName))
        let image = try writeStateImage()
        let denpod = deviceURL.appendingPathComponent(ScrobbleHistoryStore.directoryName)
        try Data("blocked".utf8).write(to: denpod)

        let first = makeStore()
        _ = await first.importStateLogScrobbles(from: image)

        XCTAssertEqual(first.lastScrobbledSequence, 0,
                       "the watermark must not advance over plays that never landed")
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: deviceURL), 0)
        XCTAssertEqual(first.importedScrobbles.count, 2,
                       "the plays stay pending in the session for a retry")
        XCTAssertEqual(first.pendingScrobbleCount, 2)

        // The volume accepts writes again: the retry stores the plays, and
        // neither the store nor the session may hold them twice.
        try FileManager.default.removeItem(at: denpod)
        _ = await first.importStateLogScrobbles(from: image)

        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL).count, 2)
        XCTAssertEqual(first.lastScrobbledSequence, 2)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: deviceURL), 2)
        XCTAssertEqual(first.importedScrobbles.count, 0,
                       "session copies are dropped once the plays are durably stored")
        XCTAssertEqual(first.pendingScrobbleCount, 2)

        // A relaunch re-imports nothing: the watermark and the stored
        // sequences agree, and the pending count still sees the store.
        let second = makeStore()
        _ = await second.importStateLogScrobbles(from: image)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: deviceURL).count, 2)
        XCTAssertEqual(second.pendingScrobbleCount, 2)
        XCTAssertEqual(second.listeningHistory.totalPlayCount, 2)
    }

    /// A corrupt outbox fails closed: nothing is sent, because reading the
    /// store as empty would lose plays, and guessing would risk duplicates.
    func testCorruptOutboxFailsClosedOnFlush() async throws {
        let denpod = deviceURL.appendingPathComponent(ScrobbleHistoryStore.directoryName,
                                                     isDirectory: true)
        try FileManager.default.createDirectory(at: denpod, withIntermediateDirectories: true)
        try Data("not json".utf8).write(
            to: ScrobbleHistoryStore.fileURL(for: deviceURL))

        let store = makeStore()
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"
        let transport = AcceptingTransport()

        let sent = await store.flushPendingScrobbles(transport: transport)

        XCTAssertEqual(sent, 0)
        XCTAssertEqual(transport.requests.count, 0,
                       "a corrupt store must stop the flush before anything is sent")
        XCTAssertTrue(store.statusMessage?.contains("Could not read") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
    }

    /// One flush at a time: a second flush asked for while the first is on
    /// the wire would read the same outbox and duplicate the send.
    func testConcurrentFlushIsRefusedWhileOneIsInFlight() async throws {
        let entry = ScrobbleEntry(artist: "A", track: "T",
                                  playedAtUnixSeconds: 1, sequence: 1)
        try ScrobbleHistoryStore.write([entry], to: deviceURL)
        let store = makeStore()
        store.scrobblingEnabled = true
        store.listenBrainzToken = "test-token"
        let transport = GatedTransport()

        let firstTask = Task { @MainActor in
            await store.flushPendingScrobbles(transport: transport)
        }
        await transport.waitUntilEntered()
        let second = await store.flushPendingScrobbles(transport: transport)
        XCTAssertEqual(second, 0)
        XCTAssertTrue(store.statusMessage?.contains("already running") ?? false,
                      "got: \(store.statusMessage ?? "nil")")
        transport.openGate()
        let sent = await firstTask.value

        XCTAssertEqual(sent, 1)
        XCTAssertEqual(transport.requests, 1,
                       "the refused flush must not put a second request on the wire")
    }
}

/// Fault injection: the cable comes out mid-request. The `.denpod` store
/// directory is replaced by a plain file, so every store write after the
/// service's acceptance fails.
private final class CablePullTransport: HTTPTransport, @unchecked Sendable {
    let mountURL: URL
    var requests: [URLRequest] = []

    init(mountURL: URL) {
        self.mountURL = mountURL
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        requests.append(request)
        let denpod = mountURL.appendingPathComponent(ScrobbleHistoryStore.directoryName,
                                                     isDirectory: true)
        try? FileManager.default.removeItem(at: denpod)
        try? Data("gone".utf8).write(
            to: mountURL.appendingPathComponent(ScrobbleHistoryStore.directoryName))
        let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                       httpVersion: nil, headerFields: nil)!
        return (Data(#"{"status":"ok"}"#.utf8), response)
    }
}

/// A transport that holds the request open until the test opens the gate,
/// so a second flush can be asked for while the first is genuinely in
/// flight.
private final class GatedTransport: HTTPTransport, @unchecked Sendable {
    private let lock = NSLock()
    private var requestCount = 0
    private var enterContinuation: CheckedContinuation<Void, Never>?
    private var releaseContinuation: CheckedContinuation<Void, Never>?
    private var released = false

    var requests: Int {
        lock.withLock { requestCount }
    }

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
