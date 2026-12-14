// DenPod companion tests — podcast JSON persistence, OPML 2.0 and refresh-all.

import XCTest
@testable import DenPodCompanion

private final class PodcastMockTransport: HTTPTransport, @unchecked Sendable {
    private let lock = NSLock()
    private var _requests: [URLRequest] = []
    private let handler: @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)

    init(handler: @escaping @Sendable (URLRequest) throws -> (Data, HTTPURLResponse)) {
        self.handler = handler
    }

    var requests: [URLRequest] {
        lock.lock()
        defer { lock.unlock() }
        return _requests
    }

    private func record(_ request: URLRequest) {
        lock.lock()
        _requests.append(request)
        lock.unlock()
    }

    func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
        record(request)
        return try handler(request)
    }
}

final class PodcastStoreTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPodcastStore-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func sampleFeeds() -> [PodcastFeed] {
        [
            PodcastFeed(
                feedURL: URL(string: "https://example.com/feed.xml")!,
                title: "Analog Stories",
                description: "Essays",
                artworkURL: URL(string: "https://example.com/art.jpg"),
                episodes: [
                    PodcastEpisode(
                        title: "Episode 1",
                        guid: "ep-1",
                        enclosureURL: URL(string: "https://example.com/ep1.mp3")!,
                        byteLength: 4096,
                        durationSeconds: 754,
                        publishedDateText: "Mon, 01 Dec 2025 12:00:00 GMT")
                ]),
            PodcastFeed(
                feedURL: URL(string: "https://example.org/other.xml")!,
                title: "Other Show"),
        ]
    }

    // MARK: - JSON persistence

    func testMissingFileLoadsEmptyAndSaveLoadRoundTrips() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let nested = dir.appendingPathComponent("Application Support/DenPod",
                                                isDirectory: true)
        let store = PodcastStore(directoryURL: nested)

        XCTAssertEqual(try store.load(), [])
        XCTAssertEqual(store.fileURL.lastPathComponent, "podcasts.json")

        let feeds = sampleFeeds()
        try store.save(feeds)
        XCTAssertTrue(FileManager.default.fileExists(atPath: store.fileURL.path))

        // A new store over the same directory simulates a relaunch.
        let reopened = PodcastStore(fileURL: store.fileURL)
        XCTAssertEqual(try reopened.load(), feeds)
    }

    func testUpsertAddsAndReplacesByFeedURL() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = PodcastStore(directoryURL: dir)

        let first = sampleFeeds()[0]
        let second = sampleFeeds()[1]
        XCTAssertEqual(try store.upsert(first).map(\.feedURL),
                       [first.feedURL])
        XCTAssertEqual(try store.upsert(second).map(\.feedURL),
                       [first.feedURL, second.feedURL])

        var updated = first
        updated.title = "Analog Stories (New)"
        let afterUpdate = try store.upsert(updated)
        XCTAssertEqual(afterUpdate.count, 2)
        XCTAssertEqual(afterUpdate.first?.title, "Analog Stories (New)")
        XCTAssertEqual(try store.load(), afterUpdate)
    }

    func testMalformedJSONThrowsInsteadOfReturningEmpty() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = PodcastStore(directoryURL: dir)
        try FileManager.default.createDirectory(at: store.directoryURL,
                                                withIntermediateDirectories: true)
        try Data("not a podcast list".utf8).write(to: store.fileURL)
        XCTAssertThrowsError(try store.load())
    }

    // MARK: - OPML parse/write

    func testOPMLFlatRoundTripEscapesAttributesAndTitle() throws {
        let title = "Talk & Talk <Live> \"Eden\" '88"
        let feedURL = URL(string: "https://example.com/feed?a=1&b=2")!
        let feeds = [PodcastFeed(feedURL: feedURL, title: title)]
        let xml = OPMLCodec.write(feeds, title: "My & <Pods>")

        XCTAssertTrue(xml.contains("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"))
        XCTAssertTrue(xml.contains("<opml version=\"2.0\">"))
        XCTAssertTrue(xml.contains("&amp;"))
        XCTAssertTrue(xml.contains("&lt;Live&gt;"))
        XCTAssertTrue(xml.contains("xmlUrl=\"https://example.com/feed?a=1&amp;b=2\""))

        let document = try OPMLCodec.parseDocument(xml)
        XCTAssertEqual(document.title, "My & <Pods>")
        XCTAssertEqual(document.feeds.count, 1)
        XCTAssertEqual(document.feeds[0].title, title)
        XCTAssertEqual(document.feeds[0].feedURL, feedURL)
    }

    func testOPMLNestedOutlinesPreserveFoldersAndOrder() throws {
        let document = OPMLDocument(
            title: "Subscriptions",
            outlines: [
                OPMLOutline(title: "Music", children: [
                    OPMLOutline(title: "Show A",
                                feedURL: URL(string: "https://a.example/feed.xml")!),
                    OPMLOutline(title: "Show B",
                                feedURL: URL(string: "https://b.example/feed.xml")!),
                ]),
                OPMLOutline(title: "Standalone",
                            feedURL: URL(string: "https://c.example/rss")!),
            ])
        let xml = OPMLCodec.write(document)
        let parsed = try OPMLCodec.parseDocument(xml)

        XCTAssertEqual(parsed.title, "Subscriptions")
        XCTAssertEqual(parsed.outlines.count, 2)
        XCTAssertEqual(parsed.outlines[0].title, "Music")
        XCTAssertNil(parsed.outlines[0].feedURL)
        XCTAssertEqual(parsed.outlines[0].children.map(\.title),
                       ["Show A", "Show B"])
        XCTAssertEqual(parsed.feeds.map(\.title),
                       ["Show A", "Show B", "Standalone"])
        XCTAssertEqual(parsed.feeds.map(\.feedURL.absoluteString), [
            "https://a.example/feed.xml",
            "https://b.example/feed.xml",
            "https://c.example/rss",
        ])
    }

    func testOPMLParseToleratesPartialOutlinesAndSkipsBadFeedURLs() throws {
        let xml = """
        <?xml version="1.0" encoding="UTF-8"?>
        <opml version="2.0">
          <head><title>Imported</title></head>
          <body>
            <outline text="Folder">
              <outline text="Missing URL"/>
              <outline text="Bad URL" xmlUrl="not a url"/>
              <outline text="Not HTTP" xmlUrl="ftp://example.com/feed"/>
              <outline title="Valid Nested" xmlUrl="https://nested.example/feed.xml"/>
              <outline text="Text Only Valid" xmlurl="https://lower.example/rss"/>
            </outline>
            <outline xmlUrl="https://untitled.example/feed.xml"/>
          </body>
        </opml>
        """
        let feeds = try OPMLCodec.parse(xml)
        XCTAssertEqual(feeds.map(\.title),
                       ["Valid Nested", "Text Only Valid", "untitled.example"])
        XCTAssertEqual(feeds.map(\.feedURL.absoluteString), [
            "https://nested.example/feed.xml",
            "https://lower.example/rss",
            "https://untitled.example/feed.xml",
        ])
    }

    func testOPMLMalformedXMLAndNonOPMLRootThrow() {
        XCTAssertThrowsError(try OPMLCodec.parse("<opml><body><outline>")) {
            XCTAssertEqual($0 as? OPMLError, .invalidXML)
        }
        XCTAssertThrowsError(try OPMLCodec.parse("<rss version=\"2.0\"><channel/></rss>")) {
            XCTAssertEqual($0 as? OPMLError, .notOPML)
        }
    }

    func testOPMLFileWriteAndReadRoundTrip() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let url = dir.appendingPathComponent("nested/podcasts.opml")
        let feeds = sampleFeeds()
        try OPMLCodec.write(feeds, to: url)
        let loaded = try OPMLCodec.read(from: url)
        XCTAssertEqual(loaded.map(\.feedURL), feeds.map(\.feedURL))
        XCTAssertEqual(loaded.map(\.title), feeds.map(\.title))
    }

    // MARK: - refresh-all

    private let updatedRSS = """
    <?xml version="1.0" encoding="UTF-8"?>
    <rss version="2.0">
      <channel>
        <title>Analog Stories (Fresh)</title>
        <description>New description</description>
        <item>
          <title>Episode 2</title>
          <guid>ep-2</guid>
          <enclosure url="https://example.com/ep2.mp3" length="8192" type="audio/mpeg"/>
        </item>
      </channel>
    </rss>
    """

    func testRefreshAllKeepsFailuresBesideSuccessfulUpdatesInOrder() async throws {
        let feeds = sampleFeeds()
        let updatedRSS = self.updatedRSS
        let transport = PodcastMockTransport { request in
            let url = request.url!
            if url == feeds[0].feedURL {
                let response = HTTPURLResponse(url: url, statusCode: 200,
                                               httpVersion: nil, headerFields: nil)!
                return (Data(updatedRSS.utf8), response)
            }
            let response = HTTPURLResponse(url: url, statusCode: 500,
                                           httpVersion: nil, headerFields: nil)!
            return (Data(), response)
        }
        let refresher = PodcastFeedRefresher(client: PodcastFeedClient(transport: transport))
        let result = await refresher.refreshAll(feeds)

        XCTAssertEqual(result.feeds.count, 2)
        XCTAssertEqual(result.feeds[0].title, "Analog Stories (Fresh)")
        XCTAssertEqual(result.feeds[0].episodes.map(\.title), ["Episode 2"])
        XCTAssertEqual(result.feeds[1], feeds[1], "failed feed keeps its old copy")
        XCTAssertEqual(result.failures.count, 1)
        XCTAssertEqual(result.failures[0].feedURL, feeds[1].feedURL)
        XCTAssertEqual(result.failures[0].title, feeds[1].title)
        XCTAssertTrue(result.failures[0].message.contains("HTTP 500"))

        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = PodcastStore(directoryURL: dir)
        let saved = try await refresher.refreshAllAndSave(feeds, in: store)
        XCTAssertEqual(try store.load(), saved.feeds)
        XCTAssertEqual(saved.failures.count, 1)
    }

    func testRefreshAllReportsInvalidFeedWithoutDroppingIt() async throws {
        let feed = PodcastFeed(feedURL: URL(string: "https://bad.example/feed.xml")!,
                               title: "Broken")
        let transport = PodcastMockTransport { request in
            let response = HTTPURLResponse(url: request.url!, statusCode: 200,
                                           httpVersion: nil, headerFields: nil)!
            return (Data("<not-rss/>".utf8), response)
        }
        let refresher = PodcastFeedRefresher(client: PodcastFeedClient(transport: transport))
        let result = await refresher.refreshAll([feed])
        XCTAssertEqual(result.feeds, [feed])
        XCTAssertEqual(result.failures.count, 1)
        XCTAssertEqual(result.failures[0].feedURL, feed.feedURL)
    }
}
