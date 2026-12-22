// DenPod companion — RSS 2.0 podcast feed client & episode downloader.

import Foundation

public struct PodcastEpisode: Codable, Equatable, Identifiable, Hashable, Sendable {
    public var id: String
    public var title: String
    public var guid: String
    public var enclosureURL: URL
    public var byteLength: UInt64
    public var durationSeconds: Int?
    public var publishedDateText: String?

    public init(
        id: String? = nil,
        title: String,
        guid: String,
        enclosureURL: URL,
        byteLength: UInt64 = 0,
        durationSeconds: Int? = nil,
        publishedDateText: String? = nil
    ) {
        self.id = id ?? (guid.isEmpty ? enclosureURL.absoluteString : guid)
        self.title = title
        self.guid = guid
        self.enclosureURL = enclosureURL
        self.byteLength = byteLength
        self.durationSeconds = durationSeconds
        self.publishedDateText = publishedDateText
    }
}

public struct PodcastFeed: Codable, Equatable, Identifiable, Hashable, Sendable {
    public var id: URL { feedURL }
    public var feedURL: URL
    public var title: String
    public var description: String
    public var artworkURL: URL?
    public var episodes: [PodcastEpisode]

    public init(
        feedURL: URL,
        title: String,
        description: String = "",
        artworkURL: URL? = nil,
        episodes: [PodcastEpisode] = []
    ) {
        self.feedURL = feedURL
        self.title = title
        self.description = description
        self.artworkURL = artworkURL
        self.episodes = episodes
    }
}

public enum PodcastFeedError: Error, Equatable, LocalizedError {
    case httpStatus(Int)
    case invalidFeedXML
    /// The enclosure declared a length and the body that arrived does not
    /// match it exactly: a truncated (or padded) episode, refused by name.
    case truncatedDownload(expected: UInt64, received: UInt64)

    public var errorDescription: String? {
        switch self {
        case .httpStatus(let code):
            return "podcast server returned HTTP \(code)"
        case .invalidFeedXML:
            return "the podcast feed XML could not be parsed"
        case .truncatedDownload(let expected, let received):
            return "the podcast episode download was truncated: the feed"
                + " declared \(expected) bytes but \(received) arrived"
        }
    }
}

public struct PodcastFeedClient: Sendable {
    private let transport: any HTTPTransport

    public init(transport: any HTTPTransport = URLSessionHTTPTransport()) {
        self.transport = transport
    }

    public func fetchFeed(url: URL) async throws -> PodcastFeed {
        var request = URLRequest(url: url)
        request.setValue("DenPod/0.1.2-fix.1",
                         forHTTPHeaderField: "User-Agent")
        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw PodcastFeedError.httpStatus(response.statusCode)
        }
        return try Self.parseRSS(data, feedURL: url)
    }

    public func downloadEpisode(_ episode: PodcastEpisode, to destinationURL: URL) async throws -> UInt64 {
        var request = URLRequest(url: episode.enclosureURL)
        request.setValue("DenPod/0.1.2-fix.1",
                         forHTTPHeaderField: "User-Agent")
        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw PodcastFeedError.httpStatus(response.statusCode)
        }
        // The enclosure's declared length is the feed's promise about the
        // bytes behind the URL. When it is known (byteLength > 0), the
        // received count must match it exactly BEFORE the destination is
        // published: a short body is a truncated episode, and writing it
        // would replace a good earlier download with a broken one. The check
        // runs before the destination is touched at all, so any prior file
        // there stays untouched on a mismatch. A feed that declares no
        // length (byteLength == 0) makes no promise, and what arrived is
        // kept as before.
        if episode.byteLength > 0, UInt64(data.count) != episode.byteLength {
            throw PodcastFeedError.truncatedDownload(
                expected: episode.byteLength, received: UInt64(data.count))
        }
        try FileManager.default.createDirectory(
            at: destinationURL.deletingLastPathComponent(),
            withIntermediateDirectories: true
        )
        try data.write(to: destinationURL, options: .atomic)
        return UInt64(data.count)
    }

    public static func parseRSS(_ data: Data, feedURL: URL) throws -> PodcastFeed {
        let delegate = RSSParserDelegate(feedURL: feedURL)
        let parser = XMLParser(data: data)
        parser.shouldProcessNamespaces = false
        parser.delegate = delegate
        guard parser.parse(), !delegate.feedTitle.isEmpty || !delegate.episodes.isEmpty else {
            throw PodcastFeedError.invalidFeedXML
        }
        return PodcastFeed(
            feedURL: feedURL,
            title: delegate.feedTitle.isEmpty ? feedURL.host ?? "Podcast" : delegate.feedTitle,
            description: delegate.feedDescription,
            artworkURL: delegate.artworkURL,
            episodes: delegate.episodes
        )
    }
}

private final class RSSParserDelegate: NSObject, XMLParserDelegate {
    private let feedURL: URL

    var feedTitle = ""
    var feedDescription = ""
    var artworkURL: URL?
    var episodes: [PodcastEpisode] = []

    private var insideChannel = false
    private var insideItem = false
    private var insideChannelImage = false

    // One text buffer per open element. Character data appends to the
    // innermost open element; when an element closes, its text folds into
    // the element that contained it. Markup nested inside a title or
    // description therefore keeps the outer text exact instead of resetting
    // it, and a CDATA section — which XMLParser delivers only through
    // foundCDATA, never through foundCharacters — is kept as written.
    private var textStack: [String] = []

    private var itemTitle = ""
    private var itemGUID = ""
    private var itemPubDate: String?
    private var itemEnclosureURL: URL?
    private var itemByteLength: UInt64 = 0
    private var itemDurationSeconds: Int?

    init(feedURL: URL) {
        self.feedURL = feedURL
    }

    func parser(
        _ parser: XMLParser,
        didStartElement elementName: String,
        namespaceURI: String?,
        qualifiedName qName: String?,
        attributes attributeDict: [String: String] = [:]
    ) {
        let name = elementName.lowercased()
        textStack.append("")

        if name == "channel" {
            insideChannel = true
        } else if name == "item" {
            insideItem = true
            itemTitle = ""
            itemGUID = ""
            itemPubDate = nil
            itemEnclosureURL = nil
            itemByteLength = 0
            itemDurationSeconds = nil
        } else if insideChannel && !insideItem && name == "image" {
            insideChannelImage = true
        } else if insideChannel && !insideItem && name == "itunes:image" {
            if let href = attributeDict["href"], let url = URL(string: href) {
                artworkURL = artworkURL ?? url
            }
        } else if insideItem && name == "enclosure" {
            if let urlString = attributeDict["url"], let url = URL(string: urlString) {
                itemEnclosureURL = url
            }
            if let lengthString = attributeDict["length"], let len = UInt64(lengthString) {
                itemByteLength = len
            }
        }
    }

    func parser(_ parser: XMLParser, foundCharacters string: String) {
        guard !textStack.isEmpty else { return }
        textStack[textStack.count - 1].append(string)
    }

    /// CDATA arrives here and never through `foundCharacters`; without this
    /// callback the text of a CDATA title, description or GUID was silently
    /// dropped, and an episode lost the identity its GUID carried.
    func parser(_ parser: XMLParser, foundCDATA CDATABlock: Data) {
        guard !textStack.isEmpty else { return }
        let string = String(data: CDATABlock, encoding: .utf8)
            ?? String(decoding: CDATABlock, as: UTF8.self)
        textStack[textStack.count - 1].append(string)
    }

    func parser(
        _ parser: XMLParser,
        didEndElement elementName: String,
        namespaceURI: String?,
        qualifiedName qName: String?
    ) {
        let name = elementName.lowercased()
        let rawText = textStack.popLast() ?? ""
        // The closed element's exact text folds into its parent, so nested
        // markup preserves the outer element's text whole.
        if !textStack.isEmpty {
            textStack[textStack.count - 1].append(rawText)
        }
        let text = rawText.trimmingCharacters(in: .whitespacesAndNewlines)

        if insideItem {
            switch name {
            case "title":
                if !text.isEmpty { itemTitle = text }
            case "guid":
                if !text.isEmpty { itemGUID = text }
            case "pubdate":
                if !text.isEmpty { itemPubDate = text }
            case "itunes:duration":
                if !text.isEmpty { itemDurationSeconds = parseDuration(text) }
            case "item":
                if let enclosure = itemEnclosureURL {
                    episodes.append(PodcastEpisode(
                        title: itemTitle.isEmpty ? enclosure.lastPathComponent : itemTitle,
                        guid: itemGUID,
                        enclosureURL: enclosure,
                        byteLength: itemByteLength,
                        durationSeconds: itemDurationSeconds,
                        publishedDateText: itemPubDate
                    ))
                }
                insideItem = false
            default:
                break
            }
        } else if insideChannel {
            if insideChannelImage {
                if name == "url", let url = URL(string: text) {
                    artworkURL = artworkURL ?? url
                } else if name == "image" {
                    insideChannelImage = false
                }
            } else {
                switch name {
                case "title":
                    if feedTitle.isEmpty && !text.isEmpty { feedTitle = text }
                case "description":
                    if feedDescription.isEmpty && !text.isEmpty { feedDescription = text }
                case "channel":
                    insideChannel = false
                default:
                    break
                }
            }
        }
    }

    /// An `itunes:duration` as whole seconds, `mm:ss` or `hh:mm:ss`. The
    /// fields are untrusted feed text: every field must be a plain integer
    /// (a non-numeric field invalidates the whole value rather than being
    /// silently dropped, which used to turn `1:xx:3` into 63 seconds), and
    /// the arithmetic is checked — an extreme component that would overflow
    /// Int is refused with nil instead of trapping the process.
    private func parseDuration(_ raw: String) -> Int? {
        if let seconds = Int(raw) {
            return seconds
        }
        let fields = raw.split(separator: ":")
        let parts = fields.compactMap { Int($0) }
        guard parts.count == fields.count else { return nil }
        switch parts.count {
        case 2:
            let (minutes, overflowMinutes) =
                parts[0].multipliedReportingOverflow(by: 60)
            let (total, overflowTotal) =
                minutes.addingReportingOverflow(parts[1])
            return (overflowMinutes || overflowTotal) ? nil : total
        case 3:
            let (hours, overflowHours) =
                parts[0].multipliedReportingOverflow(by: 3600)
            let (minutes, overflowMinutes) =
                parts[1].multipliedReportingOverflow(by: 60)
            let (sum, overflowSum) = hours.addingReportingOverflow(minutes)
            let (total, overflowTotal) = sum.addingReportingOverflow(parts[2])
            return (overflowHours || overflowMinutes || overflowSum
                    || overflowTotal) ? nil : total
        default:
            return nil
        }
    }
}
