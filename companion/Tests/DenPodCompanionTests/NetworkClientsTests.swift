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
        // The enclosure's declared length matches the bytes the mock serves:
        // a mismatch is now refused as a truncation (see the test below), so
        // the old fixture's length=4096 against 8 served bytes is not a
        // download that can succeed anymore.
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
              <enclosure url="https://example.com/ep1.mp3" length="8" type="audio/mpeg"/>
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
        XCTAssertEqual(feed.episodes[0].byteLength, 8)

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPodcast-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let target = dir.appendingPathComponent("ep1.mp3")
        let downloadedBytes = try await client.downloadEpisode(feed.episodes[0], to: target)
        XCTAssertEqual(downloadedBytes, UInt64(episodePayload.count))
        XCTAssertEqual(try Data(contentsOf: target), episodePayload)
    }

    func testDownloadEpisodeRefusesALengthMismatchAndLeavesTheDestinationUntouched() async throws {
        // The feed declares 4096 bytes; the server delivers 8. The mismatch
        // must throw a clear truncation error BEFORE the destination is
        // published, so a prior download at the same path survives whole.
        let rssXML = """
        <?xml version="1.0" encoding="UTF-8"?>
        <rss version="2.0">
          <channel>
            <title>Analog Stories</title>
            <item>
              <title>Episode 1</title>
              <guid>ep-1</guid>
              <enclosure url="https://example.com/ep1.mp3" length="4096" type="audio/mpeg"/>
            </item>
          </channel>
        </rss>
        """
        let transport = MockHTTPTransport { request in
            let url = request.url!
            let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: nil, headerFields: nil)!
            if url.absoluteString.hasSuffix(".mp3") {
                return (Data("MP3AUDIO".utf8), resp)
            }
            return (Data(rssXML.utf8), resp)
        }
        let client = PodcastFeedClient(transport: transport)
        let feed = try await client.fetchFeed(url: URL(string: "https://example.com/feed.xml")!)
        XCTAssertEqual(feed.episodes[0].byteLength, 4096)

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPodcast-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let target = dir.appendingPathComponent("ep1.mp3")
        let prior = Data("PREVIOUS-GOOD-DOWNLOAD".utf8)
        try prior.write(to: target)

        do {
            _ = try await client.downloadEpisode(feed.episodes[0], to: target)
            XCTFail("expected PodcastFeedError.truncatedDownload")
        } catch let error as PodcastFeedError {
            XCTAssertEqual(error, .truncatedDownload(expected: 4096, received: 8))
            XCTAssertTrue(error.localizedDescription.contains("truncated"),
                          "the refusal must say the download was truncated")
        }
        XCTAssertEqual(try Data(contentsOf: target), prior,
                       "a refused download leaves the prior destination untouched")

        // With no prior file, the refused download creates nothing.
        let freshTarget = dir.appendingPathComponent("fresh.mp3")
        do {
            _ = try await client.downloadEpisode(feed.episodes[0], to: freshTarget)
            XCTFail("expected PodcastFeedError.truncatedDownload")
        } catch let error as PodcastFeedError {
            XCTAssertEqual(error, .truncatedDownload(expected: 4096, received: 8))
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: freshTarget.path))
    }

    func testDownloadEpisodeWithUnknownLengthAcceptsWhatArrived() async throws {
        // byteLength == 0 means the feed declared no length: no promise, no
        // refusal — the bytes that arrived are kept, as before.
        let payload = Data("MP3AUDIO".utf8)
        let transport = MockHTTPTransport { request in
            let resp = HTTPURLResponse(url: request.url!, statusCode: 200,
                                       httpVersion: nil, headerFields: nil)!
            return (payload, resp)
        }
        let client = PodcastFeedClient(transport: transport)
        let episode = PodcastEpisode(
            title: "Episode 1", guid: "ep-1",
            enclosureURL: URL(string: "https://example.com/ep1.mp3")!)

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPodcast-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let target = dir.appendingPathComponent("ep1.mp3")

        let downloadedBytes = try await client.downloadEpisode(episode, to: target)
        XCTAssertEqual(downloadedBytes, UInt64(payload.count))
        XCTAssertEqual(try Data(contentsOf: target), payload)
    }

    func testPodcastFeedParserKeepsCDATATextAndNestedMarkup() throws {
        // CDATA is delivered through foundCDATA, never foundCharacters, and
        // markup nested inside an element folds into the outer text: both
        // must survive exactly, and a CDATA GUID keeps the episode's identity
        // stable instead of falling back to the enclosure URL.
        let rssXML = """
        <?xml version="1.0" encoding="UTF-8"?>
        <rss version="2.0">
          <channel>
            <title><![CDATA[Analog & Stories]]></title>
            <description><![CDATA[<p>Essays about <b>hardware</b>.</p>]]></description>
            <item>
              <title>Episode <b>1</b>: Click Wheel</title>
              <guid isPermaLink="false"><![CDATA[ep-1]]></guid>
              <enclosure url="https://example.com/ep1.mp3" length="8" type="audio/mpeg"/>
            </item>
          </channel>
        </rss>
        """
        let feed = try PodcastFeedClient.parseRSS(
            Data(rssXML.utf8), feedURL: URL(string: "https://example.com/feed.xml")!)

        XCTAssertEqual(feed.title, "Analog & Stories")
        XCTAssertEqual(feed.description, "<p>Essays about <b>hardware</b>.</p>")
        XCTAssertEqual(feed.episodes.count, 1)
        XCTAssertEqual(feed.episodes[0].title, "Episode 1: Click Wheel")
        XCTAssertEqual(feed.episodes[0].guid, "ep-1")
        XCTAssertEqual(feed.episodes[0].id, "ep-1")
    }

    func testParseDurationRefusesExtremeAndMalformedValuesWithoutTrapping() throws {
        func duration(_ raw: String) throws -> Int? {
            let rssXML = """
            <?xml version="1.0" encoding="UTF-8"?>
            <rss version="2.0" xmlns:itunes="http://www.itunes.com/dtds/podcast-1.0.dtd">
              <channel>
                <title>t</title>
                <item>
                  <title>e</title>
                  <guid>g</guid>
                  <itunes:duration>\(raw)</itunes:duration>
                  <enclosure url="https://example.com/e.mp3" length="8"/>
                </item>
              </channel>
            </rss>
            """
            let feed = try PodcastFeedClient.parseRSS(
                Data(rssXML.utf8), feedURL: URL(string: "https://example.com/f.xml")!)
            return feed.episodes[0].durationSeconds
        }

        // Ordinary values keep their meaning.
        XCTAssertEqual(try duration("45"), 45)
        XCTAssertEqual(try duration("12:34"), 12 * 60 + 34)
        XCTAssertEqual(try duration("1:02:03"), 3600 + 2 * 60 + 3)

        // Extreme untrusted components are refused, never trapped.
        XCTAssertNil(try duration("999999999999999999:59:59"))
        XCTAssertNil(try duration("9223372036854775807:00:00"))
        XCTAssertNil(try duration("-999999999999999999:00:00"))
        XCTAssertNil(try duration("9223372036854775807:00"))
        XCTAssertNil(try duration("1:9223372036854775807"))

        // A non-numeric field invalidates the whole value instead of being
        // silently dropped (old behavior turned "1:xx:3" into 63 seconds).
        XCTAssertNil(try duration("1:xx:3"))
        XCTAssertNil(try duration("1:2:3:4"))
        XCTAssertNil(try duration("abc"))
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
