// DenPod companion — podcast persistence, OPML 2.0 import/export and feed
// refresh.
//
// Podcast feeds are companion state, not device truth: §7.3 says the app keeps
// no shadow library, so the store lives in Application Support and can be
// rebuilt or re-imported from an OPML file at any time. Saving is atomic so a
// crash during a refresh cannot leave half a JSON array.
//
// OPML is the interchange format every podcast app exports. Parsing walks
// nested outlines (folders) and collects every outline carrying a valid
// http(s) `xmlUrl`; outlines without one are treated as folders or skipped,
// never as a malformed document. Writing escapes every attribute and the head
// title, and can emit the same nested tree it parsed.

import Foundation

// MARK: - persistence

/// A small JSON store for the person's podcast subscriptions.
public struct PodcastStore: Sendable {
    public static let fileName = "podcasts.json"
    public static let directoryName = "DenPod"

    /// The JSON file this store reads and writes.
    public let fileURL: URL

    /// `~/Library/Application Support/DenPod/podcasts.json` unless the caller
    /// names another directory or file. Tests always name one.
    public init(directoryURL: URL = PodcastStore.defaultDirectoryURL()) {
        self.fileURL = directoryURL.appendingPathComponent(Self.fileName,
                                                           isDirectory: false)
    }

    /// Open exactly `fileURL`; useful when the app already resolved its
    /// Application Support location.
    public init(fileURL: URL) {
        self.fileURL = fileURL
    }

    public static func defaultDirectoryURL() -> URL {
        let manager = FileManager.default
        let support = manager.urls(for: .applicationSupportDirectory,
                                   in: .userDomainMask).first
            ?? manager.homeDirectoryForCurrentUser
                .appendingPathComponent("Library/Application Support",
                                        isDirectory: true)
        return support.appendingPathComponent(directoryName, isDirectory: true)
    }

    public var directoryURL: URL {
        fileURL.deletingLastPathComponent()
    }

    /// Load the saved feeds. A missing or empty file is no subscriptions, not
    /// an error; malformed JSON throws so the caller can report it rather than
    /// overwrite a recoverable file with an empty list.
    public func load() throws -> [PodcastFeed] {
        let fm = FileManager.default
        guard fm.fileExists(atPath: fileURL.path) else { return [] }
        let data = try Data(contentsOf: fileURL)
        guard !data.isEmpty else { return [] }
        return try JSONDecoder().decode([PodcastFeed].self, from: data)
    }

    /// Replace the stored subscriptions atomically, creating the directory if
    /// needed.
    public func save(_ feeds: [PodcastFeed]) throws {
        try FileManager.default.createDirectory(at: directoryURL,
                                                withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(feeds)
        try data.write(to: fileURL, options: .atomic)
    }

    /// Insert or replace one feed by its URL and save the array, returning the
    /// new list.
    @discardableResult
    public func upsert(_ feed: PodcastFeed) throws -> [PodcastFeed] {
        var feeds = try load()
        if let index = feeds.firstIndex(where: { $0.feedURL == feed.feedURL }) {
            feeds[index] = feed
        } else {
            feeds.append(feed)
        }
        try save(feeds)
        return feeds
    }
}

// MARK: - OPML 2.0

/// A parsed or to-be-written OPML document. Outlines nest naturally, so a
/// folder exported by another podcast app round-trips without losing its
/// grouping.
public struct OPMLDocument: Equatable, Sendable {
    public var title: String
    public var outlines: [OPMLOutline]

    public init(title: String = "DenPod Podcasts", outlines: [OPMLOutline] = []) {
        self.title = title
        self.outlines = outlines
    }

    /// Every feed in document order, flattening folders.
    public var feeds: [PodcastFeed] {
        outlines.flatMap(\.feeds)
    }
}

/// One OPML `<outline>`. A leaf with `feedURL` is a subscription; a node
/// without `feedURL` is a folder carrying `children`.
public struct OPMLOutline: Equatable, Sendable {
    public var title: String
    public var feedURL: URL?
    public var children: [OPMLOutline]

    public init(title: String, feedURL: URL? = nil, children: [OPMLOutline] = []) {
        self.title = title
        self.feedURL = feedURL
        self.children = children
    }

    /// All feeds in this subtree, document order.
    public var feeds: [PodcastFeed] {
        var result: [PodcastFeed] = []
        collectFeeds(into: &result)
        return result
    }

    private func collectFeeds(into result: inout [PodcastFeed]) {
        if let feedURL {
            let cleaned = title.trimmingCharacters(in: .whitespacesAndNewlines)
            let fallback = feedURL.host ?? feedURL.absoluteString
            result.append(PodcastFeed(feedURL: feedURL,
                                      title: cleaned.isEmpty ? fallback : cleaned))
        }
        for child in children {
            child.collectFeeds(into: &result)
        }
    }
}

public enum OPMLError: Error, Equatable, LocalizedError {
    case invalidXML
    case notOPML

    public var errorDescription: String? {
        switch self {
        case .invalidXML:
            return "the OPML XML could not be parsed"
        case .notOPML:
            return "the document is not an OPML outline"
        }
    }
}

/// OPML 2.0 parse/write. Parsing skips malformed individual outlines (missing
/// or non-http(s) `xmlUrl`) while keeping valid siblings; only invalid XML or a
/// root that is not `<opml>` fails the whole document.
public enum OPMLCodec {
    public static func parse(_ data: Data) throws -> [PodcastFeed] {
        try parseDocument(data).feeds
    }

    public static func parse(_ text: String) throws -> [PodcastFeed] {
        try parse(Data(text.utf8))
    }

    public static func parseDocument(_ text: String) throws -> OPMLDocument {
        try parseDocument(Data(text.utf8))
    }

    public static func parseDocument(_ data: Data) throws -> OPMLDocument {
        let delegate = OPMLParserDelegate()
        let parser = XMLParser(data: data)
        parser.shouldProcessNamespaces = false
        parser.shouldReportNamespacePrefixes = false
        parser.shouldResolveExternalEntities = false
        parser.delegate = delegate
        guard parser.parse() else { throw OPMLError.invalidXML }
        guard delegate.sawOPML else { throw OPMLError.notOPML }
        let title = delegate.rootTitle.isEmpty ? "DenPod Podcasts" : delegate.rootTitle
        return OPMLDocument(title: title,
                            outlines: delegate.topLevelOutlines.map(\.snapshot))
    }

    /// Serialize feeds as flat OPML 2.0 outlines.
    public static func write(_ feeds: [PodcastFeed],
                             title: String = "DenPod Podcasts") -> String {
        let outlines = feeds.map {
            OPMLOutline(title: $0.title, feedURL: $0.feedURL)
        }
        return write(OPMLDocument(title: title, outlines: outlines))
    }

    /// Serialize a document, preserving nested outlines.
    public static func write(_ document: OPMLDocument) -> String {
        var lines: [String] = [
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>",
            "<opml version=\"2.0\">",
            "  <head>",
            "    <title>\(escape(document.title))</title>",
            "  </head>",
            "  <body>",
        ]
        for outline in document.outlines {
            lines.append(contentsOf: outlineLines(outline, indent: 2))
        }
        lines.append("  </body>")
        lines.append("</opml>")
        return lines.joined(separator: "\n") + "\n"
    }

    /// Write OPML to `url` atomically, creating its directory.
    public static func write(_ feeds: [PodcastFeed],
                             to url: URL,
                             title: String = "DenPod Podcasts") throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try Data(write(feeds, title: title).utf8).write(to: url, options: .atomic)
    }

    /// Read and parse an OPML file.
    public static func read(from url: URL) throws -> [PodcastFeed] {
        try parse(Data(contentsOf: url))
    }

    // MARK: - writing helpers

    private static func outlineLines(_ outline: OPMLOutline,
                                     indent: Int) -> [String] {
        let pad = String(repeating: "  ", count: indent)
        let escapedTitle = escape(outline.title)
        var attributes = ""
        if let feedURL = outline.feedURL {
            let escapedURL = escape(feedURL.absoluteString)
            attributes = " type=\"rss\" text=\"\(escapedTitle)\" "
                + "title=\"\(escapedTitle)\" xmlUrl=\"\(escapedURL)\""
        } else {
            attributes = " text=\"\(escapedTitle)\" title=\"\(escapedTitle)\""
        }

        if outline.children.isEmpty {
            return ["\(pad)<outline\(attributes)/>"]
        }
        var lines = ["\(pad)<outline\(attributes)>"]
        for child in outline.children {
            lines.append(contentsOf: outlineLines(child, indent: indent + 1))
        }
        lines.append("\(pad)</outline>")
        return lines
    }

    static func escape(_ text: String) -> String {
        var result = ""
        result.reserveCapacity(text.count)
        for scalar in text.unicodeScalars {
            switch scalar {
            case "&":
                result += "&amp;"
            case "<":
                result += "&lt;"
            case ">":
                result += "&gt;"
            case "\"":
                result += "&quot;"
            case "'":
                result += "&apos;"
            default:
                // XML 1.0 forbids most C0 controls even escaped; drop them
                // rather than emit a document no parser can read.
                let value = scalar.value
                if value == 0x09 || value == 0x0A || value == 0x0D || value >= 0x20 {
                    result.unicodeScalars.append(scalar)
                }
            }
        }
        return result
    }
}

private final class OPMLOutlineNode {
    let title: String
    let feedURL: URL?
    var children: [OPMLOutlineNode] = []

    init(title: String, feedURL: URL?) {
        self.title = title
        self.feedURL = feedURL
    }

    var snapshot: OPMLOutline {
        OPMLOutline(title: title, feedURL: feedURL,
                    children: children.map(\.snapshot))
    }
}

private final class OPMLParserDelegate: NSObject, XMLParserDelegate {
    var sawOPML = false
    var topLevelOutlines: [OPMLOutlineNode] = []
    var rootTitle = ""

    private var stack: [OPMLOutlineNode] = []
    private var sawRootElement = false
    private var insideHead = false
    private var capturingHeadTitle = false
    private var headTitleBuffer = ""

    func parser(
        _ parser: XMLParser,
        didStartElement elementName: String,
        namespaceURI: String?,
        qualifiedName qName: String?,
        attributes attributeDict: [String: String] = [:]
    ) {
        let name = elementName.lowercased()
        if !sawRootElement {
            sawRootElement = true
            if name == "opml" { sawOPML = true }
        }
        if name == "head" {
            insideHead = true
            capturingHeadTitle = false
            return
        }
        if insideHead && name == "title" {
            capturingHeadTitle = true
            headTitleBuffer = ""
            return
        }
        guard name == "outline" else { return }

        let rawTitle = value(for: ["title", "text"], in: attributeDict)
        let rawFeedURL = value(for: ["xmlUrl", "xmlurl"], in: attributeDict)
        let feedURL = validFeedURL(rawFeedURL)
        let title = nonEmpty(rawTitle)
            ?? feedURL?.host
            ?? feedURL?.absoluteString
            ?? "Untitled"

        let node = OPMLOutlineNode(title: title, feedURL: feedURL)
        if let parent = stack.last {
            parent.children.append(node)
        } else {
            topLevelOutlines.append(node)
        }
        stack.append(node)
    }

    func parser(_ parser: XMLParser, foundCharacters string: String) {
        if capturingHeadTitle {
            headTitleBuffer.append(string)
        }
    }

    func parser(
        _ parser: XMLParser,
        didEndElement elementName: String,
        namespaceURI: String?,
        qualifiedName qName: String?
    ) {
        let name = elementName.lowercased()
        if capturingHeadTitle && name == "title" {
            let trimmed = headTitleBuffer
                .trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmed.isEmpty { rootTitle = trimmed }
            capturingHeadTitle = false
            headTitleBuffer = ""
            return
        }
        if name == "head" {
            insideHead = false
            capturingHeadTitle = false
            return
        }
        if name == "outline", !stack.isEmpty {
            stack.removeLast()
        }
    }

    private func value(for names: [String], in attributes: [String: String]) -> String? {
        for name in names {
            if let value = attributes[name] { return value }
        }
        for (key, value) in attributes {
            if names.contains(where: {
                $0.caseInsensitiveCompare(key) == .orderedSame
            }) {
                return value
            }
        }
        return nil
    }

    private func validFeedURL(_ raw: String?) -> URL? {
        guard let raw = nonEmpty(raw),
              let url = URL(string: raw),
              let scheme = url.scheme?.lowercased(),
              scheme == "http" || scheme == "https",
              url.host != nil else {
            return nil
        }
        return url
    }

    private func nonEmpty(_ value: String?) -> String? {
        guard let value else { return nil }
        let trimmed = value.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }
}

// MARK: - refreshing all feeds

/// One feed that could not be refreshed. The existing feed stays in the list; a
/// single unreachable server must not erase subscriptions or stop the rest.
public struct PodcastRefreshFailure: Equatable, Sendable {
    public let feedURL: URL
    public let title: String
    public let message: String

    public init(feedURL: URL, title: String, message: String) {
        self.feedURL = feedURL
        self.title = title
        self.message = message
    }
}

public struct PodcastRefreshResult: Equatable, Sendable {
    public let feeds: [PodcastFeed]
    public let failures: [PodcastRefreshFailure]

    public init(feeds: [PodcastFeed], failures: [PodcastRefreshFailure]) {
        self.feeds = feeds
        self.failures = failures
    }
}

/// Refreshes a list of feeds through `PodcastFeedClient`, preserving order and
/// keeping the old copy of any feed whose request failed.
public struct PodcastFeedRefresher: Sendable {
    private let client: PodcastFeedClient

    public init(client: PodcastFeedClient = PodcastFeedClient()) {
        self.client = client
    }

    /// Refresh every feed. Never throws for one feed's error; failures are
    /// returned beside the list. `progress(completed, total)` runs after each
    /// feed is attempted.
    public func refreshAll(
        _ feeds: [PodcastFeed],
        progress: (@Sendable (Int, Int) -> Void)? = nil
    ) async -> PodcastRefreshResult {
        var updated: [PodcastFeed] = []
        updated.reserveCapacity(feeds.count)
        var failures: [PodcastRefreshFailure] = []

        for (index, feed) in feeds.enumerated() {
            if Task.isCancelled {
                updated.append(contentsOf: feeds[index...])
                break
            }
            do {
                let refreshed = try await client.fetchFeed(url: feed.feedURL)
                updated.append(refreshed)
            } catch {
                updated.append(feed)
                failures.append(PodcastRefreshFailure(
                    feedURL: feed.feedURL,
                    title: feed.title,
                    message: error.localizedDescription))
            }
            progress?(index + 1, feeds.count)
        }

        return PodcastRefreshResult(feeds: updated, failures: failures)
    }

    /// Refresh and atomically save the resulting list.
    @discardableResult
    public func refreshAllAndSave(
        _ feeds: [PodcastFeed],
        in store: PodcastStore,
        progress: (@Sendable (Int, Int) -> Void)? = nil
    ) async throws -> PodcastRefreshResult {
        let result = await refreshAll(feeds, progress: progress)
        try store.save(result.feeds)
        return result
    }
}
