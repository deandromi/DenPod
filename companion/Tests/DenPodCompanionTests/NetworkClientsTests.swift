import XCTest
@testable import DenPodCompanion

final class MockHTTPTransport: HTTPTransport, @unchecked Sendable {
    var recordedRequests: [URLRequest] = []
    var responder: @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)

    init(responder: @escaping @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)) {
        self.responder = responder
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        recordedRequests.append(request)
        return try responder(request)
    }
}

final class NetworkClientsTests: XCTestCase {

    func testPodcastFeedParserAndDownloadOffline() async throws {
        let rssXML = """
        <?xml version="1.0" encoding="UTF-8"?>
        <rss version="2.0" xmlns:itunes="http://www.itunes.com/dtds/podcast-1.0.dtd">
          <channel>
            <title>Analog Stories</title>
            <description>Independent music hardware essays.</description>
            <itunes:image href="https://example.com/art.jpg"/>
            <item>
              <title>Episode 1: Click Wheel</title>
              <guid>ep-1</guid>
              <pubDate>Mon, 01 Dec 2025 12:00:00 GMT</pubDate>
              <itunes:duration>12:34</itunes:duration>
              <enclosure url="https://example.com/ep1.mp3" length="4096" type="audio/mpeg"/>
            </item>
          </channel>
        </rss>
        """
        let episodePayload = Data("MP3AUDIO".utf8)
        let transport = MockHTTPTransport { request in
            let url = request.url!
            let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: nil, headerFields: nil)!
            if url.absoluteString.hasSuffix(".mp3") {
                return (episodePayload, resp)
            }
            return (Data(rssXML.utf8), resp)
        }

        let client = PodcastFeedClient(transport: transport)
        let feed = try await client.fetchFeed(url: URL(string: "https://example.com/feed.xml")!)
        XCTAssertEqual(feed.title, "Analog Stories")
        XCTAssertEqual(feed.artworkURL?.absoluteString, "https://example.com/art.jpg")
        XCTAssertEqual(feed.episodes.count, 1)
        XCTAssertEqual(feed.episodes[0].durationSeconds, 12 * 60 + 34)
        XCTAssertEqual(feed.episodes[0].byteLength, 4096)

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPodcast-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let target = dir.appendingPathComponent("ep1.mp3")
        let downloadedBytes = try await client.downloadEpisode(feed.episodes[0], to: target)
        XCTAssertEqual(downloadedBytes, UInt64(episodePayload.count))
        XCTAssertEqual(try Data(contentsOf: target), episodePayload)
    }

    func testMetadataLookupIsStrictlyOptInAndParsesResultsWhenEnabled() async throws {
        let mbJSON = """
        {
          "releases": [
            {
              "id": "11111111-2222-3333-4444-555555555555",
              "title": "Spirit of Eden",
              "date": "1988-09-12",
              "artist-credit": [{ "name": "Talk Talk" }]
            }
          ]
        }
        """
        let wikiJSON = """
        {
          "title": "Spirit of Eden",
          "extract": "Fourth studio album by Talk Talk."
        }
        """
        let transport = MockHTTPTransport { request in
            let url = request.url!
            let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: nil, headerFields: nil)!
            if url.host == "en.wikipedia.org" {
                return (Data(wikiJSON.utf8), resp)
            }
            return (Data(mbJSON.utf8), resp)
        }

        let disabledClient = MetadataLookupClient(isEnabled: false, transport: transport)
        do {
            _ = try await disabledClient.searchRelease(artist: "Talk Talk", album: "Spirit of Eden")
            XCTFail("expected MetadataLookupError.disabled")
        } catch let error as MetadataLookupError {
            XCTAssertEqual(error, .disabled)
        }
        XCTAssertTrue(transport.recordedRequests.isEmpty)

        let enabledClient = MetadataLookupClient(isEnabled: true, transport: transport)
        let releases = try await enabledClient.searchRelease(artist: "Talk Talk", album: "Spirit of Eden")
        XCTAssertEqual(releases.count, 1)
        XCTAssertEqual(releases[0].artist, "Talk Talk")
        XCTAssertEqual(releases[0].title, "Spirit of Eden")
        XCTAssertEqual(transport.recordedRequests.first?.value(forHTTPHeaderField: "User-Agent"),
                       enabledClient.userAgent)

        let wiki = try await enabledClient.fetchWikipediaSummary(title: "Spirit of Eden")
        XCTAssertEqual(wiki.extract, "Fourth studio album by Talk Talk.")
    }

    func testScrobbleClientIsDisabledByDefaultAndFormatsWhenEnabled() async throws {
        let transport = MockHTTPTransport { request in
            let resp = HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!
            return (Data("{\"status\":\"ok\"}".utf8), resp)
        }

        let defaultClient = ScrobbleClient(transport: transport)
        XCTAssertFalse(defaultClient.isEnabled)
        defaultClient.enqueue(ScrobbleEntry(artist: "Boards of Canada", track: "Roygbiv", playedAtUnixSeconds: 1000))
        XCTAssertEqual(defaultClient.pendingCount, 0)
        do {
            _ = try await defaultClient.flushPending()
            XCTFail("expected ScrobbleError.disabled")
        } catch let error as ScrobbleError {
            XCTAssertEqual(error, .disabled)
        }
        XCTAssertTrue(transport.recordedRequests.isEmpty)

        let activeClient = ScrobbleClient(
            isEnabled: true,
            service: .listenBrainz(token: "test-token"),
            transport: transport
        )
        activeClient.enqueue(ScrobbleEntry(
            artist: "Boards of Canada",
            track: "Roygbiv",
            album: "Music Has the Right to Children",
            playedAtUnixSeconds: 1_760_000_000
        ))
        XCTAssertEqual(activeClient.pendingCount, 1)
        let sent = try await activeClient.flushPending()
        XCTAssertEqual(sent, 1)
        XCTAssertEqual(activeClient.pendingCount, 0)
        XCTAssertEqual(transport.recordedRequests.first?.value(forHTTPHeaderField: "Authorization"),
                       "Token test-token")
    }

    func testServiceModeSCSIProtocolMatchesFirmwareConstants() {
        XCTAssertEqual(ServiceModeProtocol.unlockCDB,
                       [0xE0, 0x44, 0x45, 0x4E, 0x50, 0x01, 0x52, 0x57, 0x4F, 0x4B])
        XCTAssertEqual(ServiceModeProtocol.relockCDB,
                       [0xE0, 0x44, 0x45, 0x4E, 0x50, 0x02, 0x52, 0x4F, 0x4C, 0x4B])
        XCTAssertEqual(ServiceModeProtocol.statusCDB,
                       [0xE0, 0x44, 0x45, 0x4E, 0x50, 0x03, 0x00, 0x00, 0x00, 0x00])

        let status = ServiceModeStatus(
            version: 1,
            isReadOnly: false,
            canUnlock: true,
            unlockedOnce: true,
            refusalCode: 0x0042
        )
        let encoded = ServiceModeProtocol.encodeStatus(status)
        XCTAssertEqual(encoded.count, 16)
        XCTAssertEqual(ServiceModeProtocol.decodeStatus(encoded), status)
    }
}
