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

    func testLastFMRequestSigningAndFlush() async throws {
        let transport = MockHTTPTransport { request in
            let body = String(decoding: request.httpBody ?? Data(), as: UTF8.self)
            XCTAssertTrue(body.contains("method=track.scrobble"))
            XCTAssertTrue(body.contains("api_sig="))
            XCTAssertTrue(body.contains("sk=sess-key"))
            let resp = HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!
            return (Data("{}".utf8), resp)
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
}
