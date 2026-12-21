// DenPod companion — opt-in metadata, cover art and liner-notes lookup.
//
// Strictly disabled by default; when `isEnabled == false`, calls refuse
// immediately without touching the HTTP transport.

import Foundation

public struct ReleaseLookupResult: Codable, Equatable, Sendable {
    public var releaseMBID: String
    public var title: String
    public var artist: String
    public var date: String?
    public var coverArtURL: URL?

    public init(
        releaseMBID: String,
        title: String,
        artist: String,
        date: String? = nil,
        coverArtURL: URL? = nil
    ) {
        self.releaseMBID = releaseMBID
        self.title = title
        self.artist = artist
        self.date = date
        self.coverArtURL = coverArtURL
    }
}

public struct WikipediaSummary: Codable, Equatable, Sendable {
    public var title: String
    public var extract: String

    public init(title: String, extract: String) {
        self.title = title
        self.extract = extract
    }
}

public enum MetadataLookupError: Error, Equatable, LocalizedError {
    case disabled
    case httpStatus(Int)
    case invalidResponse

    public var errorDescription: String? {
        switch self {
        case .disabled:
            return "Online metadata lookup is turned off."
        case .httpStatus(let code):
            return "Metadata server returned HTTP \(code)."
        case .invalidResponse:
            return "Metadata response could not be decoded."
        }
    }
}

public struct MetadataLookupClient: Sendable {
    public let isEnabled: Bool
    public let userAgent: String
    private let transport: any HTTPTransport

    public init(
        isEnabled: Bool = false,
        userAgent: String = "DenPod/0.1.2-fix.1 (https://denpod.org)",
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) {
        self.isEnabled = isEnabled
        self.userAgent = userAgent
        self.transport = transport
    }

    public func searchRelease(artist: String, album: String) async throws -> [ReleaseLookupResult] {
        guard isEnabled else { throw MetadataLookupError.disabled }

        var components = URLComponents(string: "https://musicbrainz.org/ws/2/release/")!
        let query = "artist:\"\(artist)\" AND release:\"\(album)\""
        components.queryItems = [
            URLQueryItem(name: "query", value: query),
            URLQueryItem(name: "fmt", value: "json"),
            URLQueryItem(name: "limit", value: "5")
        ]
        var request = URLRequest(url: components.url!)
        request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
        request.setValue("application/json", forHTTPHeaderField: "Accept")

        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw MetadataLookupError.httpStatus(response.statusCode)
        }
        return try Self.decodeMusicBrainzReleases(data)
    }

    public func fetchFrontCoverArt(releaseMBID: String) async throws -> Data {
        guard isEnabled else { throw MetadataLookupError.disabled }

        let escaped = releaseMBID.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed)
            ?? releaseMBID
        let url = URL(string: "https://coverartarchive.org/release/\(escaped)/front")!
        var request = URLRequest(url: url)
        request.setValue(userAgent, forHTTPHeaderField: "User-Agent")

        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw MetadataLookupError.httpStatus(response.statusCode)
        }
        return data
    }

    public func fetchWikipediaSummary(title: String) async throws -> WikipediaSummary {
        guard isEnabled else { throw MetadataLookupError.disabled }

        let underscored = title.trimmingCharacters(in: .whitespacesAndNewlines)
            .replacingOccurrences(of: " ", with: "_")
        let escaped = underscored.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed)
            ?? underscored
        let url = URL(string: "https://en.wikipedia.org/api/rest_v1/page/summary/\(escaped)")!
        var request = URLRequest(url: url)
        request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
        request.setValue("application/json", forHTTPHeaderField: "Accept")

        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw MetadataLookupError.httpStatus(response.statusCode)
        }
        return try Self.decodeWikipediaSummary(data)
    }

    static func decodeMusicBrainzReleases(_ data: Data) throws -> [ReleaseLookupResult] {
        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              let releases = root["releases"] as? [[String: Any]] else {
            throw MetadataLookupError.invalidResponse
        }

        return releases.compactMap { item in
            guard let id = item["id"] as? String,
                  let title = item["title"] as? String else {
                return nil
            }
            let artistCredits = item["artist-credit"] as? [[String: Any]]
            let artistName = artistCredits?
                .compactMap { $0["name"] as? String }
                .joined(separator: ", ") ?? ""
            let date = item["date"] as? String
            let coverURL = URL(string: "https://coverartarchive.org/release/\(id)/front")
            return ReleaseLookupResult(
                releaseMBID: id,
                title: title,
                artist: artistName,
                date: date,
                coverArtURL: coverURL
            )
        }
    }

    static func decodeWikipediaSummary(_ data: Data) throws -> WikipediaSummary {
        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              let title = root["title"] as? String,
              let extract = root["extract"] as? String else {
            throw MetadataLookupError.invalidResponse
        }
        return WikipediaSummary(title: title, extract: extract)
    }
}
