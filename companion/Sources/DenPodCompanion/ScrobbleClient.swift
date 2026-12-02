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

    public init(
        artist: String,
        track: String,
        album: String? = nil,
        playedAtUnixSeconds: UInt64
    ) {
        self.artist = artist
        self.track = track
        self.album = album
        self.playedAtUnixSeconds = playedAtUnixSeconds
    }
}

public enum ScrobbleError: Error, Equatable, LocalizedError {
    case disabled
    case httpStatus(Int)

    public var errorDescription: String? {
        switch self {
        case .disabled:
            return "Scrobbling is disabled."
        case .httpStatus(let code):
            return "Scrobble server returned HTTP \(code)."
        }
    }
}

public final class ScrobbleClient: @unchecked Sendable {
    public var isEnabled: Bool
    public var service: ScrobbleService
    private let transport: any HTTPTransport
    private let lock = NSLock()
    private var pendingStorage: [ScrobbleEntry] = []

    public var pendingCount: Int {
        lock.withLock { pendingStorage.count }
    }

    public init(
        isEnabled: Bool = false,
        service: ScrobbleService = .listenBrainz(token: ""),
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) {
        self.isEnabled = isEnabled
        self.service = service
        self.transport = transport
    }

    public func enqueue(_ entry: ScrobbleEntry) {
        guard isEnabled else { return }
        lock.withLock {
            pendingStorage.append(entry)
        }
    }

    @discardableResult
    public func flushPending() async throws -> Int {
        guard isEnabled else { throw ScrobbleError.disabled }
        let batch = lock.withLock { pendingStorage }
        guard !batch.isEmpty else { return 0 }

        let request = try buildRequest(for: batch)
        let (_, response) = try await transport.data(for: request)
        guard (200..<300).contains(response.statusCode) else {
            throw ScrobbleError.httpStatus(response.statusCode)
        }

        lock.withLock {
            let removeCount = min(batch.count, pendingStorage.count)
            pendingStorage.removeFirst(removeCount)
        }
        return batch.count
    }

    func buildRequest(for entries: [ScrobbleEntry]) throws -> URLRequest {
        switch service {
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
