// DenPod companion — Memory Pins: places in a track a listener asked to keep.
//
// The device writes a pin as a state-log record of type
// `DEN_PREFS_TYPE_PIN = 8`. Its payload is fixed at twenty little-endian bytes:
//
//   0..7   contentHash (low 64 bits of the track's SHA-256 digest)
//   8..11  positionMS (playback position in milliseconds)
//   12..15 sequence (the device's monotonic pin counter)
//   16..19 flags (bit 0: the track was marked spoken)
//
// This file mirrors that binary contract for import and keeps the companion's
// richer copy — track title, artist, album, caption — in a plain JSON store.
// Importing the same device pin twice is a no-op: identity is the tuple
// `(contentHashLow, positionMS, sequence)`, the same three facts the device
// record carries.

import Foundation

/// One pin as the device wrote it into the state log.
public struct DeviceMemoryPin: Equatable, Hashable, Codable, Sendable {
    /// `DEN_PREFS_TYPE_PIN`.
    public static let stateLogRecordType: UInt16 = 8
    /// Fixed payload width of a pin record.
    public static let payloadByteCount = 20
    /// Bit 0 of the flags field.
    public static let spokenFlag: UInt32 = 1

    public let contentHashLow: UInt64
    public let positionMS: UInt32
    public let sequence: UInt32
    public let isSpoken: Bool

    public init(contentHashLow: UInt64, positionMS: UInt32,
                sequence: UInt32, isSpoken: Bool = false) {
        self.contentHashLow = contentHashLow
        self.positionMS = positionMS
        self.sequence = sequence
        self.isSpoken = isSpoken
    }

    /// Decode the twenty-byte little-endian payload, or nil when its length is
    /// not the contract's.
    public static func decode(payload: [UInt8]) -> DeviceMemoryPin? {
        guard payload.count == payloadByteCount else { return nil }
        let flags = RecordBytes.u32(payload, at: 16)
        return DeviceMemoryPin(
            contentHashLow: RecordBytes.u64(payload, at: 0),
            positionMS: RecordBytes.u32(payload, at: 8),
            sequence: RecordBytes.u32(payload, at: 12),
            isSpoken: flags & spokenFlag != 0)
    }

    /// The twenty-byte little-endian payload the device writes.
    public var encodedPayload: [UInt8] {
        var payload = [UInt8](repeating: 0, count: Self.payloadByteCount)
        RecordBytes.put(contentHashLow, into: &payload, at: 0)
        RecordBytes.put(positionMS, into: &payload, at: 8)
        RecordBytes.put(sequence, into: &payload, at: 12)
        RecordBytes.put(UInt32(isSpoken ? 1 : 0), into: &payload, at: 16)
        return payload
    }

    /// The flags word the device stores for this pin.
    public var flags: UInt32 {
        isSpoken ? Self.spokenFlag : 0
    }
}

/// A pin kept permanently on the Mac, enriched with the track facts a person
/// needs to recognise it without the device in front of them.
public struct MemoryPin: Identifiable, Equatable, Codable, Sendable {
    public let id: String
    public let contentHashLow: UInt64
    public let trackTitle: String
    public let artist: String
    public let album: String?
    public let positionMS: UInt32
    public let sequence: UInt32?
    public let isSpoken: Bool
    public let caption: String?
    public let createdAtUnixSeconds: UInt64

    public init(id: String, contentHashLow: UInt64, trackTitle: String,
                artist: String, album: String? = nil, positionMS: UInt32,
                sequence: UInt32? = nil, isSpoken: Bool = false,
                caption: String? = nil, createdAtUnixSeconds: UInt64) {
        self.id = id
        self.contentHashLow = contentHashLow
        self.trackTitle = trackTitle
        self.artist = artist
        self.album = album
        self.positionMS = positionMS
        self.sequence = sequence
        self.isSpoken = isSpoken
        self.caption = caption
        self.createdAtUnixSeconds = createdAtUnixSeconds
    }

    /// The pin's position in `m:ss`, using the companion's shared formatter.
    public var formattedPosition: String {
        DenPodLyrics.formatTimestamp(positionMS)
    }

    /// Alias for `formattedPosition`.
    public var formattedTimestamp: String {
        formattedPosition
    }

    /// Alias for `formattedPosition`.
    public var formattedTime: String {
        formattedPosition
    }

    /// The stable identifier a device pin gets when first imported.
    public static func identifier(contentHashLow: UInt64, positionMS: UInt32,
                                  sequence: UInt32?) -> String {
        if let sequence {
            return "pin-\(contentHashLow)-\(positionMS)-\(sequence)"
        }
        return "pin-\(contentHashLow)-\(positionMS)"
    }
}

/// Why a Memory Pins store operation refused to update a record.
public enum MemoryPinStoreError: Error, Equatable, LocalizedError {
    case pinNotFound(String)
    /// The store file exists but could not be read at all.
    case unreadableFile(URL)
    /// The store file exists but is not valid pin JSON — including a zero-byte
    /// file. Writes are refused so recoverable bytes are never silently
    /// replaced by a list that reads as empty.
    case corruptFile(URL)

    public var errorDescription: String? {
        switch self {
        case .pinNotFound(let id):
            return "no memory pin has identifier \(id)"
        case .unreadableFile(let url):
            return "the memory-pin store at \(url.path) exists but could not be read"
        case .corruptFile(let url):
            return "the memory-pin store at \(url.path) is not valid JSON; " +
                "refusing to overwrite it"
        }
    }
}

/// The companion's permanent JSON store for memory pins.
///
/// The file lives at `~/Library/Application Support/DenPod/MemoryPins/pins.json`
/// unless `baseURL` names another directory (tests always name one).
public struct MemoryPinStore: Sendable {
    public static let fileName = "pins.json"
    public static let directoryName = "MemoryPins"
    public static let stateLogRecordType = DeviceMemoryPin.stateLogRecordType
    public static let payloadByteCount = DeviceMemoryPin.payloadByteCount

    public let baseURL: URL

    public var pinsFileURL: URL {
        baseURL.appendingPathComponent(Self.fileName, isDirectory: false)
    }

    public init(baseURL: URL = MemoryPinStore.defaultBaseURL()) {
        self.baseURL = baseURL
    }

    public static func defaultBaseURL() -> URL {
        let manager = FileManager.default
        let support = manager.urls(for: .applicationSupportDirectory,
                                   in: .userDomainMask).first
            ?? manager.homeDirectoryForCurrentUser
                .appendingPathComponent("Library/Application Support",
                                        isDirectory: true)
        return support
            .appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent(directoryName, isDirectory: true)
    }

    /// Every stored pin in the order it was added. A missing, empty or
    /// unreadable file is an empty list. This safe load never throws; use
    /// `loadAllStrict()` when the caller must tell "no store yet" apart from
    /// "the store on disk is corrupt".
    public func loadAll() -> [MemoryPin] {
        guard let data = try? Data(contentsOf: pinsFileURL), !data.isEmpty
        else { return [] }
        return (try? JSONDecoder().decode([MemoryPin].self, from: data)) ?? []
    }

    /// Every stored pin, or an explicit error when the file on disk exists but
    /// cannot be read or decoded. A missing file is an empty list; an existing
    /// file that is unreadable, zero-byte or not valid JSON throws
    /// `MemoryPinStoreError` instead of reading as empty, so callers can refuse
    /// to overwrite recoverable bytes.
    public func loadAllStrict() throws -> [MemoryPin] {
        guard FileManager.default.fileExists(atPath: pinsFileURL.path) else {
            return []
        }
        let data: Data
        do {
            data = try Data(contentsOf: pinsFileURL)
        } catch {
            throw MemoryPinStoreError.unreadableFile(pinsFileURL)
        }
        guard !data.isEmpty else {
            throw MemoryPinStoreError.corruptFile(pinsFileURL)
        }
        do {
            return try JSONDecoder().decode([MemoryPin].self, from: data)
        } catch {
            throw MemoryPinStoreError.corruptFile(pinsFileURL)
        }
    }

    /// Insert a pin, or replace the stored pin with the same identifier.
    /// Throws `MemoryPinStoreError.corruptFile` without writing when the
    /// existing store file cannot be decoded, so a corrupt `pins.json` is never
    /// silently replaced.
    public func add(_ pin: MemoryPin) throws {
        var pins = try loadAllStrict()
        if let index = pins.firstIndex(where: { $0.id == pin.id }) {
            pins[index] = pin
        } else {
            pins.append(pin)
        }
        try save(pins)
    }

    /// Replace the caption of the pin with `id`. Refuses to touch a store file
    /// that exists but fails to decode, like `add`.
    public func updateCaption(id: String, caption: String?) throws {
        var pins = try loadAllStrict()
        guard let index = pins.firstIndex(where: { $0.id == id }) else {
            throw MemoryPinStoreError.pinNotFound(id)
        }
        let old = pins[index]
        pins[index] = MemoryPin(
            id: old.id, contentHashLow: old.contentHashLow,
            trackTitle: old.trackTitle, artist: old.artist, album: old.album,
            positionMS: old.positionMS, sequence: old.sequence,
            isSpoken: old.isSpoken, caption: caption,
            createdAtUnixSeconds: old.createdAtUnixSeconds)
        try save(pins)
    }

    /// Remove the pin with `id`. Deleting an identifier that is not stored is
    /// a no-op. Like `add`, this refuses to touch a store file that exists but
    /// fails to decode.
    public func delete(id: String) throws {
        var pins = try loadAllStrict()
        let before = pins.count
        pins.removeAll { $0.id == id }
        guard pins.count != before else { return }
        try save(pins)
    }

    /// Import device pins, resolving each track's display facts from its low
    /// content hash. Returns how many pins were newly added.
    ///
    /// A pin whose tuple `(contentHashLow, positionMS, sequence)` is already in
    /// the store — or already seen earlier in `devicePins` — is skipped, so a
    /// re-sync never duplicates pins. Pins whose track cannot be resolved are
    /// skipped rather than stored without a title or artist. The import
    /// refuses with `MemoryPinStoreError.corruptFile` when the existing store
    /// file cannot be decoded, rather than overwriting it with only the newly
    /// imported pins.
    @discardableResult
    public func importDevicePins(
        _ devicePins: [DeviceMemoryPin],
        resolveTrack: (UInt64) -> (title: String, artist: String, album: String?)?
    ) throws -> Int {
        var pins = try loadAllStrict()
        var seen = Set(pins.map {
            PinIdentity(contentHashLow: $0.contentHashLow,
                        positionMS: $0.positionMS,
                        sequence: $0.sequence)
        })
        let createdAt = UInt64(Date().timeIntervalSince1970)
        var added = 0

        for devicePin in devicePins {
            let identity = PinIdentity(
                contentHashLow: devicePin.contentHashLow,
                positionMS: devicePin.positionMS,
                sequence: devicePin.sequence)
            guard !seen.contains(identity) else { continue }
            guard let track = resolveTrack(devicePin.contentHashLow) else {
                continue
            }
            let pin = MemoryPin(
                id: MemoryPin.identifier(contentHashLow: devicePin.contentHashLow,
                                         positionMS: devicePin.positionMS,
                                         sequence: devicePin.sequence),
                contentHashLow: devicePin.contentHashLow,
                trackTitle: track.title,
                artist: track.artist,
                album: track.album,
                positionMS: devicePin.positionMS,
                sequence: devicePin.sequence,
                isSpoken: devicePin.isSpoken,
                caption: nil,
                createdAtUnixSeconds: createdAt)
            pins.append(pin)
            seen.insert(identity)
            added += 1
        }

        if added > 0 {
            try save(pins)
        }
        return added
    }

    private func save(_ pins: [MemoryPin]) throws {
        try FileManager.default.createDirectory(
            at: baseURL, withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(pins)
        try data.write(to: pinsFileURL, options: .atomic)
    }

    private struct PinIdentity: Hashable {
        let contentHashLow: UInt64
        let positionMS: UInt32
        let sequence: UInt32?
    }
}
