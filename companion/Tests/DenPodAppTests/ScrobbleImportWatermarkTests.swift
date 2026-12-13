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
}
