// DenPod companion — opt-in lyrics lookup against LRCLIB.
//
// Strictly disabled by default; when `isEnabled == false`, every call refuses
// immediately with `LyricsLookupError.disabled` without touching the HTTP
// transport. When enabled, the client queries LRCLIB's public API:
//
//   * `searchLyrics` — GET /api/search, returning every candidate record;
//   * `getLyrics`    — GET /api/get, returning one record or `.notFound`;
//   * `fetchLyrics`  — search first, preferring timed lyrics over plain-only,
//                      then an exact duration match when one was supplied,
//                      then fall back to /api/get when the album and duration
//                      are known and search found no usable timed record.
//
// The records carry both timed (`syncedLyrics`) and untimed (`plainLyrics`)
// text plus the identifying metadata. `FetchedLyrics.preparedSyncedLyrics`
// runs the timed text through `DenPodLyrics.prepare` so integration gets the
// exact bytes and warnings the device's parser will show.

import Foundation

/// One LRCLIB record: the metadata and either or both lyric forms.
public struct FetchedLyrics: Codable, Equatable, Sendable {
    public var id: Int?
    public var title: String
    public var artist: String
    public var album: String?
    public var durationSeconds: Int?
    public var instrumental: Bool
    public var syncedLyrics: String?
    public var plainLyrics: String?

    public init(
        id: Int? = nil,
        title: String,
        artist: String,
        album: String? = nil,
        durationSeconds: Int? = nil,
        instrumental: Bool = false,
        syncedLyrics: String? = nil,
        plainLyrics: String? = nil
    ) {
        self.id = id
        self.title = title
        self.artist = artist
        self.album = album
        self.durationSeconds = durationSeconds
        self.instrumental = instrumental
        self.syncedLyrics = syncedLyrics
        self.plainLyrics = plainLyrics
    }

    public var hasSyncedLyrics: Bool {
        guard let syncedLyrics else { return false }
        return !syncedLyrics.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    }

    public var hasPlainLyrics: Bool {
        guard let plainLyrics else { return false }
        return !plainLyrics.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    }

    public var hasLyrics: Bool {
        hasSyncedLyrics || hasPlainLyrics
    }

    /// The timed text when present, otherwise the plain text, otherwise nil.
    public var lyricsText: String? {
        if hasSyncedLyrics { return syncedLyrics }
        if hasPlainLyrics { return plainLyrics }
        return nil
    }

    /// The timed lyrics normalised to the device's caps, or nil when the
    /// record has no timed text the device could show (plain-only, an
    /// instrumental, or synced text that is untimed after parsing).
    public var preparedSyncedLyrics: LyricsPreparation? {
        guard hasSyncedLyrics, let syncedLyrics else { return nil }
        let preparation = DenPodLyrics.prepare(text: syncedLyrics)
        return preparation.normalizedData == nil ? nil : preparation
    }
}

public enum LyricsLookupError: Error, Equatable, LocalizedError {
    case disabled
    case invalidQuery
    case httpStatus(Int)
    case notFound
    case invalidResponse

    public var errorDescription: String? {
        switch self {
        case .disabled:
            return "Online lyrics lookup is turned off."
        case .invalidQuery:
            return "Lyrics lookup needs a title and artist."
        case .httpStatus(let code):
            return "Lyrics server returned HTTP \(code)."
        case .notFound:
            return "No lyrics were found for that track."
        case .invalidResponse:
            return "Lyrics response could not be decoded."
        }
    }
}

public struct LyricsLookupClient: Sendable {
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

    /// Every LRCLIB search candidate for the track, in server order.
    public func searchLyrics(
        title: String,
        artist: String,
        album: String? = nil
    ) async throws -> [FetchedLyrics] {
        guard isEnabled else { throw LyricsLookupError.disabled }
        let query = try Self.query(track: title, artist: artist, album: album)
        var items = [
            URLQueryItem(name: "track_name", value: query.track),
            URLQueryItem(name: "artist_name", value: query.artist)
        ]
        if let album = query.album {
            items.append(URLQueryItem(name: "album_name", value: album))
        }
        let request = try Self.request(path: "/api/search", query: items,
                                       userAgent: userAgent)
        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw LyricsLookupError.httpStatus(response.statusCode)
        }
        return try Self.decodeSearchResults(data)
    }

    /// One LRCLIB record fetched through /api/get. A 404 is `.notFound`.
    public func getLyrics(
        title: String,
        artist: String,
        album: String? = nil,
        durationSeconds: Int? = nil
    ) async throws -> FetchedLyrics {
        guard isEnabled else { throw LyricsLookupError.disabled }
        if let durationSeconds, durationSeconds < 0 {
            throw LyricsLookupError.invalidQuery
        }
        let query = try Self.query(track: title, artist: artist, album: album)
        var items = [
            URLQueryItem(name: "track_name", value: query.track),
            URLQueryItem(name: "artist_name", value: query.artist)
        ]
        if let album = query.album {
            items.append(URLQueryItem(name: "album_name", value: album))
        }
        if let durationSeconds {
            items.append(URLQueryItem(name: "duration",
                                      value: String(durationSeconds)))
        }
        let request = try Self.request(path: "/api/get", query: items,
                                       userAgent: userAgent)
        let (data, response) = try await transport.data(for: request)
        if response.statusCode == 404 {
            throw LyricsLookupError.notFound
        }
        guard (200..<300).contains(response.statusCode) else {
            throw LyricsLookupError.httpStatus(response.statusCode)
        }
        return try Self.decodeGetResult(data)
    }

    /// The best lyrics record for a track, or nil when LRCLIB has none.
    ///
    /// Searches first and prefers timed (synced) lyrics over plain-only
    /// records; within the same lyric quality an exact duration match wins
    /// when `durationSeconds` is given, then the closer duration, then server
    /// order. If search has no timed record and both album and duration are
    /// known, /api/get is tried once for a timed match; a plain-only search
    /// result is returned only when that fallback cannot improve on it.
    public func fetchLyrics(
        title: String,
        artist: String,
        album: String? = nil,
        durationSeconds: Int? = nil
    ) async throws -> FetchedLyrics? {
        guard isEnabled else { throw LyricsLookupError.disabled }
        if let durationSeconds, durationSeconds < 0 {
            throw LyricsLookupError.invalidQuery
        }
        let results = try await searchLyrics(title: title, artist: artist,
                                             album: album)
        let best = Self.selectBest(from: results,
                                   durationSeconds: durationSeconds)
        if let best, best.preparedSyncedLyrics != nil || best.instrumental {
            return best
        }

        guard let album = album?.trimmingCharacters(
                  in: .whitespacesAndNewlines),
              !album.isEmpty, let durationSeconds else { return best }
        do {
            let exact = try await getLyrics(title: title, artist: artist,
                                            album: album,
                                            durationSeconds: durationSeconds)
            guard exact.hasLyrics || exact.instrumental else { return best }
            if best == nil || exact.preparedSyncedLyrics != nil
                || exact.instrumental {
                return exact
            }
            return best
        } catch LyricsLookupError.notFound {
            return best
        }
    }

    // MARK: - query and request

    private struct Query {
        let track: String
        let artist: String
        let album: String?
    }

    private static func query(track: String, artist: String,
                              album: String?) throws -> Query {
        let titleText = track.trimmingCharacters(in: .whitespacesAndNewlines)
        let artistText = artist.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !titleText.isEmpty, !artistText.isEmpty else {
            throw LyricsLookupError.invalidQuery
        }
        let albumText = album?.trimmingCharacters(in: .whitespacesAndNewlines)
        return Query(track: titleText, artist: artistText,
                     album: (albumText?.isEmpty == false) ? albumText : nil)
    }

    private static func request(path: String, query: [URLQueryItem],
                                userAgent: String) throws -> URLRequest {
        var components = URLComponents()
        components.scheme = "https"
        components.host = "lrclib.net"
        components.path = path
        components.queryItems = query
        guard let url = components.url else {
            throw LyricsLookupError.invalidQuery
        }
        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.setValue(userAgent, forHTTPHeaderField: "User-Agent")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        return request
    }

    // MARK: - selection

    /// Prefer timed lyrics over plain-only records, then an exact duration
    /// match, then the closest duration, then the server's order. The device
    /// only shows timed lines, so a synced candidate wins even when a
    /// plain-only record has the exact duration.
    static func selectBest(from candidates: [FetchedLyrics],
                           durationSeconds: Int?) -> FetchedLyrics? {
        let usable = candidates.filter { $0.hasLyrics || $0.instrumental }
        guard !usable.isEmpty else { return nil }
        return usable.enumerated().min { lhs, rhs in
            let left = rank(lhs.element, durationSeconds: durationSeconds)
            let right = rank(rhs.element, durationSeconds: durationSeconds)
            if left != right { return left < right }
            return lhs.offset < rhs.offset
        }?.element
    }

    private static func rank(_ item: FetchedLyrics,
                             durationSeconds: Int?)
        -> (lyrics: Int, exact: Int, difference: Int64)
    {
        var exact = 0
        var difference: Int64 = 0
        if let durationSeconds {
            if let itemDuration = item.durationSeconds {
                exact = itemDuration == durationSeconds ? 0 : 1
                // Both durations are untrusted numbers (the item's comes
                // straight from JSON) and can sit at Int's extremes, where
                // the subtraction or the absolute value would trap. The
                // distance is computed with overflow reported; a distance
                // too large to represent saturates, which only ever ranks
                // "farther" and never crashes.
                let (raw, overflow) = Int64(itemDuration)
                    .subtractingReportingOverflow(Int64(durationSeconds))
                if overflow || raw == Int64.min {
                    difference = Int64.max
                } else {
                    difference = abs(raw)
                }
            } else {
                exact = 1
                difference = Int64.max
            }
        }
        let lyrics: Int
        if item.preparedSyncedLyrics != nil {
            lyrics = 0
        } else if item.hasPlainLyrics {
            lyrics = 1
        } else {
            lyrics = 2
        }
        return (lyrics, exact, difference)
    }

    // MARK: - decoding

    private struct LRCLIBRecord: Decodable {
        let id: Int?
        let trackName: String
        let artistName: String
        let albumName: String?
        let duration: Int?
        let instrumental: Bool?
        let plainLyrics: String?
        let syncedLyrics: String?

        var fetched: FetchedLyrics {
            let album = albumName?.trimmingCharacters(
                in: .whitespacesAndNewlines)
            let synced = syncedLyrics.flatMap { text -> String? in
                text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                    ? nil : text
            }
            let plain = plainLyrics.flatMap { text -> String? in
                text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                    ? nil : text
            }
            return FetchedLyrics(
                id: id,
                title: trackName,
                artist: artistName,
                album: (album?.isEmpty == false) ? album : nil,
                durationSeconds: duration,
                instrumental: instrumental ?? false,
                syncedLyrics: synced,
                plainLyrics: plain
            )
        }
    }

    static func decodeSearchResults(_ data: Data) throws -> [FetchedLyrics] {
        do {
            let records = try JSONDecoder().decode([LRCLIBRecord].self,
                                                   from: data)
            return records.map(\.fetched)
        } catch {
            throw LyricsLookupError.invalidResponse
        }
    }

    static func decodeGetResult(_ data: Data) throws -> FetchedLyrics {
        do {
            return try JSONDecoder().decode(LRCLIBRecord.self,
                                            from: data).fetched
        } catch {
            throw LyricsLookupError.invalidResponse
        }
    }
}
