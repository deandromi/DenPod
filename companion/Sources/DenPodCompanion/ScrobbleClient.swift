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

    /// The play's stable identity, the key deduplication and sent-entry
    /// tombstones use.
    ///
    /// A play imported from the device ring is identified by the same
    /// `(sequence, artist, track)` key `ScrobbleHistoryStore.append` dedups
    /// on, so a re-import that synthesises a fresh timestamp is still the
    /// same play. A play with no device record behind it is identified by
    /// its own fields; two such plays are distinct only when every field
    /// differs. The identity never includes a session-local counter, so it
    /// survives a relaunch and matches the entry a later flush reads back
    /// from the store.
    public var identity: String {
        if let sequence {
            return "seq:\(sequence)|\(artist)|\(track)"
        }
        return "local|\(artist)|\(track)|\(album ?? "")|\(playedAtUnixSeconds)"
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

    /// Add one play to the outbox, unless the same play is already pending.
    ///
    /// The dedup key is the entry's stable `identity`, not the session-local
    /// id: enqueuing the same play twice (a re-import, a repeated flush
    /// setup) must not put it on the wire twice. Delivery stays
    /// at-least-once across a relaunch — the durable dedup against a service
    /// that already accepted a play lives in `ScrobbleHistoryStore`'s sent
    /// tombstones, not in this in-memory outbox.
    public func enqueue(_ entry: ScrobbleEntry) {
        lock.withLock {
            guard _isEnabled else { return }
            guard !pendingStorage.contains(where: {
                $0.entry.identity == entry.identity
            }) else { return }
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
        try validateSuccess(data: data, service: snapshot.service,
                            expectedCount: entries.count)

        lock.withLock {
            let sent = Set(batchIDs)
            pendingStorage.removeAll { sent.contains($0.id) }
            inFlightIDs.subtract(sent)
        }
        return entries.count
    }

    private func validateSuccess(data: Data, service: ScrobbleService,
                                 expectedCount: Int) throws {
        func integer(_ value: Any?) -> Int? {
            if let number = value as? NSNumber { return number.intValue }
            if let text = value as? String { return Int(text) }
            return nil
        }
        guard !data.isEmpty,
              let json = try? JSONSerialization.jsonObject(with: data),
              let object = json as? [String: Any] else {
            throw ScrobbleError.apiError("malformed success response; pending plays were kept")
        }
        if let errorCode = object["error"] {
            let message = (object["message"] as? String) ?? "error \(errorCode)"
            throw ScrobbleError.apiError(message)
        }
        switch service {
        case .listenBrainz:
            guard object["status"] as? String == "ok" else {
                throw ScrobbleError.apiError(
                    "ListenBrainz returned no explicit ok status; pending plays were kept")
            }
        case .lastFM:
            guard let scrobbles = object["scrobbles"] as? [String: Any],
                  let attributes = scrobbles["@attr"] as? [String: Any],
                  let accepted = integer(attributes["accepted"]),
                  let ignored = integer(attributes["ignored"]) else {
                throw ScrobbleError.apiError(
                    "Last.fm returned no scrobble acceptance counts; pending plays were kept")
            }
            guard accepted == expectedCount, ignored == 0 else {
                throw ScrobbleError.apiError(
                    "Last.fm accepted \(accepted) of \(expectedCount) plays and ignored \(ignored); pending plays were kept")
            }
        }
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
