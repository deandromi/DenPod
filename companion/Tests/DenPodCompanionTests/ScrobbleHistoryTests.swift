import XCTest
@testable import DenPodCompanion

final class ScrobbleHistoryTests: XCTestCase {

    func testAppendReadAndClearScrobblesJSON() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScrobbleHistory-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        XCTAssertTrue(try ScrobbleHistoryStore.read(from: dir).isEmpty)

        let e1 = ScrobbleEntry(
            artist: "Boards of Canada",
            track: "Dawn Chorus",
            album: "Geogaddi",
            playedAtUnixSeconds: 1_760_000_010
        )
        let e2 = ScrobbleEntry(
            artist: "Talk Talk",
            track: "Eden",
            album: "Spirit of Eden",
            playedAtUnixSeconds: 1_760_000_320
        )

        try ScrobbleHistoryStore.append(e1, to: dir)
        try ScrobbleHistoryStore.append(e2, to: dir)

        let loaded = try ScrobbleHistoryStore.read(from: dir)
        XCTAssertEqual(loaded, [e1, e2])

        try ScrobbleHistoryStore.clear(at: dir)
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: dir).isEmpty)
    }

    func testWatermarkRoundTripsAndIsRecoveredFromStoredSequences() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScrobbleWatermark-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        // Nothing imported yet.
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), 0)

        try ScrobbleHistoryStore.writeWatermark(7, to: dir)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), 7)

        // The stored entries' own sequences raise a lost watermark: a volume
        // whose watermark file is gone still knows what it already holds.
        let stored = [ScrobbleEntry(artist: "A", track: "T",
                                    playedAtUnixSeconds: 1, sequence: 9)]
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir,
                                                          storedEntries: stored), 9)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), 7)
    }

    func testAppendSkipsAnAlreadyStoredDeviceSequence() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScrobbleDedupe-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let first = ScrobbleEntry(artist: "Boards of Canada",
                                  track: "Dawn Chorus",
                                  playedAtUnixSeconds: 100, sequence: 5)
        // The same ring record re-imported: a new timestamp, same play.
        let reimport = ScrobbleEntry(artist: "Boards of Canada",
                                     track: "Dawn Chorus",
                                     playedAtUnixSeconds: 900, sequence: 5)
        try ScrobbleHistoryStore.append(first, to: dir)
        try ScrobbleHistoryStore.append(reimport, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: dir), [first])

        // A different track with the same sequence is not the same play, and
        // a new sequence of the same track is a second listen.
        let otherTrack = ScrobbleEntry(artist: "Talk Talk", track: "Eden",
                                       playedAtUnixSeconds: 200, sequence: 5)
        let nextPlay = ScrobbleEntry(artist: "Boards of Canada",
                                     track: "Dawn Chorus",
                                     playedAtUnixSeconds: 300, sequence: 6)
        try ScrobbleHistoryStore.append(otherTrack, to: dir)
        try ScrobbleHistoryStore.append(nextPlay, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: dir),
                       [first, otherTrack, nextPlay])
    }

    func testLastFMRequestSigningAndFlush() async throws {
        let transport = MockHTTPTransport { request in
            let body = String(decoding: request.httpBody ?? Data(), as: UTF8.self)
            XCTAssertTrue(body.contains("method=track.scrobble"))
            XCTAssertTrue(body.contains("api_sig="))
            XCTAssertTrue(body.contains("sk=sess-key"))
            let resp = HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!
            return (Data(#"{"scrobbles":{"@attr":{"accepted":"1","ignored":"0"}}}"#.utf8), resp)
        }

        let client = ScrobbleClient(
            isEnabled: true,
            service: .lastFM(apiKey: "key1", sessionKey: "sess-key", apiSecret: "sec1"),
            transport: transport
        )
        client.enqueue(ScrobbleEntry(
            artist: "Burial",
            track: "Archangel",
            album: "Untrue",
            playedAtUnixSeconds: 1_760_001_000
        ))
        let sent = try await client.flushPending()
        XCTAssertEqual(sent, 1)
        XCTAssertEqual(client.pendingCount, 0)
    }

    func testMalformedListenBrainz200KeepsPendingPlays() async throws {
        let transport = MockHTTPTransport { request in
            let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                           httpVersion: nil, headerFields: nil)!
            return (Data("not json".utf8), response)
        }
        let client = ScrobbleClient(isEnabled: true, transport: transport)
        client.enqueue(ScrobbleEntry(artist: "A", track: "T",
                                     playedAtUnixSeconds: 1))
        do {
            _ = try await client.flushPending()
            XCTFail("a malformed or partial success must not flush pending plays")
        } catch {
            // Expected: the outbox remains durable.
        }
        XCTAssertEqual(client.pendingCount, 1)
    }

    func testPartialLastFMAcceptanceKeepsPendingPlays() async throws {
        let transport = MockHTTPTransport { request in
            let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                           httpVersion: nil, headerFields: nil)!
            let body = #"{"scrobbles":{"@attr":{"accepted":"0","ignored":"1"}}}"#
            return (Data(body.utf8), response)
        }
        let client = ScrobbleClient(
            isEnabled: true,
            service: .lastFM(apiKey: "key", sessionKey: "session", apiSecret: "secret"),
            transport: transport)
        client.enqueue(ScrobbleEntry(artist: "A", track: "T",
                                     playedAtUnixSeconds: 1))
        do {
            _ = try await client.flushPending()
            XCTFail("a malformed or partial success must not flush pending plays")
        } catch {
            // Expected: the outbox remains durable.
        }
        XCTAssertEqual(client.pendingCount, 1)
    }

    func testRemoveSentPreservesEntriesAddedDuringFlight() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScrobbleRemoveSent-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let sent = ScrobbleEntry(artist: "A", track: "Old",
                                 playedAtUnixSeconds: 1, sequence: 1)
        let newer = ScrobbleEntry(artist: "A", track: "New",
                                  playedAtUnixSeconds: 2, sequence: 2)
        try ScrobbleHistoryStore.write([sent, newer], to: dir)

        let remaining = try ScrobbleHistoryStore.removeSent([sent], from: dir)
        XCTAssertEqual(remaining, [newer])
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: dir), [newer])
    }

    // MARK: - stable play identity

    /// A ring play re-imported with a freshly synthesised timestamp is the
    /// same play: the identity keys on the device sequence, not the clock.
    func testStableIdentitySurvivesReimportWithANewTimestamp() {
        let first = ScrobbleEntry(artist: "A", track: "T",
                                  playedAtUnixSeconds: 100, sequence: 5)
        let reimport = ScrobbleEntry(artist: "A", track: "T",
                                     playedAtUnixSeconds: 999, sequence: 5)
        XCTAssertEqual(first.identity, reimport.identity)

        // A different sequence is a different play, and a play with no
        // device record is keyed by its own fields.
        let nextPlay = ScrobbleEntry(artist: "A", track: "T",
                                     playedAtUnixSeconds: 100, sequence: 6)
        XCTAssertNotEqual(first.identity, nextPlay.identity)
        let unsequenced = ScrobbleEntry(artist: "A", track: "T",
                                        playedAtUnixSeconds: 100)
        let unsequencedLater = ScrobbleEntry(artist: "A", track: "T",
                                             playedAtUnixSeconds: 101)
        XCTAssertNotEqual(unsequenced.identity, unsequencedLater.identity)
        XCTAssertNotEqual(first.identity, unsequenced.identity)
    }

    func testEnqueueDedupsByStableIdentity() async throws {
        let client = ScrobbleClient(isEnabled: true,
                                    transport: MockHTTPTransport { _ in
            let response = HTTPURLResponse(url: URL(string: "https://example.com")!,
                                           statusCode: 200, httpVersion: nil,
                                           headerFields: nil)!
            return (Data(#"{"status":"ok"}"#.utf8), response)
        })
        let first = ScrobbleEntry(artist: "A", track: "T",
                                  playedAtUnixSeconds: 100, sequence: 5)
        let reimport = ScrobbleEntry(artist: "A", track: "T",
                                     playedAtUnixSeconds: 999, sequence: 5)
        client.enqueue(first)
        client.enqueue(reimport)
        client.enqueue(first)
        XCTAssertEqual(client.pendingCount, 1,
                       "the same play enqueued twice must not go on the wire twice")

        let sent = try await client.flushPending()
        XCTAssertEqual(sent, 1)
        XCTAssertEqual(client.pendingCount, 0)
    }

    // MARK: - sent-entry tombstones

    func testSentTombstonesRoundTripAndRetire() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScrobbleTombstones-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        XCTAssertTrue(try ScrobbleHistoryStore.readSentIdentities(from: dir).isEmpty)

        let e1 = ScrobbleEntry(artist: "A", track: "One",
                               playedAtUnixSeconds: 1, sequence: 1)
        let e2 = ScrobbleEntry(artist: "A", track: "Two",
                               playedAtUnixSeconds: 2, sequence: 2)
        try ScrobbleHistoryStore.recordSent([e1], to: dir)
        try ScrobbleHistoryStore.recordSent([e2], to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readSentIdentities(from: dir),
                       [e1.identity, e2.identity])

        // Recording is merged, not replaced, and retiring forgets only what
        // is confirmed gone.
        try ScrobbleHistoryStore.retireSent([e1.identity], from: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readSentIdentities(from: dir),
                       [e2.identity])
        try ScrobbleHistoryStore.retireSent([e2.identity], from: dir)
        XCTAssertTrue(try ScrobbleHistoryStore.readSentIdentities(from: dir).isEmpty)
    }

    /// A corrupt tombstone file must throw, never read as empty: an empty
    /// read would put already-accepted plays back on the wire.
    func testCorruptSentTombstoneFileFailsClosed() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScrobbleCorruptSent-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let sentURL = ScrobbleHistoryStore.sentURL(for: dir)
        try FileManager.default.createDirectory(
            at: sentURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("not json".utf8).write(to: sentURL)
        XCTAssertThrowsError(try ScrobbleHistoryStore.readSentIdentities(from: dir))
    }
}
