// DenPod companion — opt-in ListenBrainz / Last.fm scrobbling client.
//
// Strictly disabled (`isEnabled == false`) by default. When disabled, pending
// scrobbles are never sent to any network transport.

import CryptoKit
import Foundation

public enum ScrobbleService: Codable, Equatable, Sendable {
    case listenBrainz(token: String)
    case lastFM(apiKey: String, sessionKey: String, apiSecret: String)
}

public struct ScrobbleEntry: Codable, Equatable, Hashable, Sendable {
    public var artist: String
    public var track: String
    public var album: String?
    public var playedAtUnixSeconds: UInt64
    /// The device ring sequence this play was imported from, when it came
    /// from the state log. It is the play's identity on the device, so a
    /// re-import of the same ring record can be recognised instead of
    /// appended twice; nil for a caller with no device record behind it.
    public var sequence: UInt32?

    public init(
        artist: String,
        track: String,
        album: String? = nil,
        playedAtUnixSeconds: UInt64,
        sequence: UInt32? = nil
    ) {
        self.artist = artist
        self.track = track
        self.album = album
        self.playedAtUnixSeconds = playedAtUnixSeconds
        self.sequence = sequence
    }
}

public enum ScrobbleError: Error, Equatable, LocalizedError {
    case disabled
    case httpStatus(Int)
    case apiError(String)

    public var errorDescription: String? {
        switch self {
        case .disabled:
            return "Scrobbling is disabled."
        case .httpStatus(let code):
            return "Scrobble server returned HTTP \(code)."
        case .apiError(let message):
            return "Scrobble server refused the batch: \(message)"
        }
    }
}

public final class ScrobbleClient: @unchecked Sendable {
    private var _isEnabled: Bool
    private var _service: ScrobbleService
    private let transport: any HTTPTransport
    private let lock = NSLock()
    private var nextEntryID: UInt64 = 1
    private var pendingStorage: [(id: UInt64, entry: ScrobbleEntry)] = []
    private var inFlightIDs: Set<UInt64> = []

    public var isEnabled: Bool {
        get { lock.withLock { _isEnabled } }
        set { lock.withLock { _isEnabled = newValue } }
    }

    public var service: ScrobbleService {
        get { lock.withLock { _service } }
        set { lock.withLock { _service = newValue } }
    }

    public var pendingCount: Int {
        lock.withLock { pendingStorage.count }
    }

    public init(
        isEnabled: Bool = false,
        service: ScrobbleService = .listenBrainz(token: ""),
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) {
        self._isEnabled = isEnabled
        self._service = service
        self.transport = transport
    }

    public func enqueue(_ entry: ScrobbleEntry) {
        lock.withLock {
            guard _isEnabled else { return }
            let id = nextEntryID
            nextEntryID += 1
            pendingStorage.append((id: id, entry: entry))
        }
    }

    @discardableResult
    public func flushPending() async throws -> Int {
        let snapshot: (service: ScrobbleService, items: [(id: UInt64, entry: ScrobbleEntry)]) = try lock.withLock {
            guard _isEnabled else { throw ScrobbleError.disabled }
            let available = pendingStorage.filter { !inFlightIDs.contains($0.id) }
            for item in available {
                inFlightIDs.insert(item.id)
            }
            return (_service, available)
        }
        let batchIDs = snapshot.items.map(\.id)
        defer {
            if !batchIDs.isEmpty {
                lock.withLock {
                    inFlightIDs.subtract(batchIDs)
                }
            }
        }
        let entries = snapshot.items.map(\.entry)
        guard !entries.isEmpty else { return 0 }

        let request = try buildRequest(for: entries, using: snapshot.service)
        let (data, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw ScrobbleError.httpStatus(response.statusCode)
        }
        if case .lastFM = snapshot.service, !data.isEmpty,
           let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
           let errorCode = json["error"] {
            let message = (json["message"] as? String) ?? "error \(errorCode)"
            throw ScrobbleError.apiError(message)
        }

        lock.withLock {
            let sent = Set(batchIDs)
            pendingStorage.removeAll { sent.contains($0.id) }
            inFlightIDs.subtract(sent)
        }
        return entries.count
    }

    func buildRequest(for entries: [ScrobbleEntry]) throws -> URLRequest {
        try buildRequest(for: entries, using: service)
    }

    private func buildRequest(for entries: [ScrobbleEntry],
                              using activeService: ScrobbleService) throws -> URLRequest {
        switch activeService {
        case let .listenBrainz(token):
            let url = URL(string: "https://api.listenbrainz.org/1/submit-listens")!
            var request = URLRequest(url: url)
            request.httpMethod = "POST"
            request.setValue("Token \(token)", forHTTPHeaderField: "Authorization")
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")

            let payloadListens: [[String: Any]] = entries.map { entry in
                var metadata: [String: Any] = [
                    "artist_name": entry.artist,
                    "track_name": entry.track
                ]
                if let album = entry.album, !album.isEmpty {
                    metadata["release_name"] = album
                }
                return [
                    "listened_at": entry.playedAtUnixSeconds,
                    "track_metadata": metadata
                ]
            }
            let body: [String: Any] = [
                "listen_type": entries.count == 1 ? "single" : "import",
                "payload": payloadListens
            ]
            request.httpBody = try JSONSerialization.data(withJSONObject: body,
                                                          options: [.sortedKeys])
            return request

        case let .lastFM(apiKey, sessionKey, apiSecret):
            let url = URL(string: "https://ws.audioscrobbler.com/2.0/")!
            var request = URLRequest(url: url)
            request.httpMethod = "POST"
            request.setValue("application/x-www-form-urlencoded",
                             forHTTPHeaderField: "Content-Type")

            var params: [String: String] = [
                "method": "track.scrobble",
                "api_key": apiKey,
                "sk": sessionKey
            ]
            for (index, entry) in entries.enumerated() {
                params["artist[\(index)]"] = entry.artist
                params["track[\(index)]"] = entry.track
                params["timestamp[\(index)]"] = String(entry.playedAtUnixSeconds)
                if let album = entry.album, !album.isEmpty {
                    params["album[\(index)]"] = album
                }
            }
            params["api_sig"] = lastFMSignature(params: params, secret: apiSecret)
            params["format"] = "json"

            var components = URLComponents()
            components.queryItems = params.keys.sorted().map {
                URLQueryItem(name: $0, value: params[$0])
            }
            request.httpBody = Data((components.percentEncodedQuery ?? "").utf8)
            return request
        }
    }

    private func lastFMSignature(params: [String: String], secret: String) -> String {
        let base = params.keys.sorted().map { "\($0)\(params[$0] ?? "")" }.joined() + secret
        let digest = Insecure.MD5.hash(data: Data(base.utf8))
        return digest.map { String(format: "%02x", $0) }.joined()
    }
}
