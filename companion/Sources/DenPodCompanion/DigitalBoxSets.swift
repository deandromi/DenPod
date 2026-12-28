// DenPod companion — Digital Box Sets: curated collections of an artist's
// studio albums, demos, live recordings, interviews and printed/digital
// extras.
//
// A box set is companion-side editorial metadata, not a device format: the
// device keeps ordinary audio files and playlists. The store keeps sets as
// plain atomic JSON in Application Support, and `exportDevicePlaylist` turns
// the audio sections into a clean extended M3U (`#EXTM3U`) for iPod playback
// by resolving each track hash through the caller's path map.

import Foundation

/// What one entry in a digital box set is.
public enum BoxSetItemKind: String, CaseIterable, Codable, Hashable, Sendable {
    case studioAlbum
    case demo
    case liveRecording
    case interview
    case photo
    case booklet
    case personalNote

    /// The human label for the section.
    public var displayName: String {
        switch self {
        case .studioAlbum: return "Studio Album"
        case .demo: return "Demo"
        case .liveRecording: return "Live Recording"
        case .interview: return "Interview"
        case .photo: return "Photo"
        case .booklet: return "Booklet"
        case .personalNote: return "Personal Note"
        }
    }

    /// Whether an item of this kind contributes audio tracks to playback.
    public var carriesAudio: Bool {
        switch self {
        case .studioAlbum, .demo, .liveRecording, .interview:
            return true
        case .photo, .booklet, .personalNote:
            return false
        }
    }
}

/// One item or section inside a digital box set.
public struct BoxSetItem: Identifiable, Codable, Equatable, Sendable {
    public let id: String
    public let kind: BoxSetItemKind
    public let title: String
    public let subtitle: String?
    public let year: Int?
    public let trackHashes: [String]
    public let assetRelativePath: String?
    public let noteText: String?

    public init(id: String, kind: BoxSetItemKind, title: String,
                subtitle: String? = nil, year: Int? = nil,
                trackHashes: [String] = [],
                assetRelativePath: String? = nil,
                noteText: String? = nil) {
        self.id = id
        self.kind = kind
        self.title = title
        self.subtitle = subtitle
        self.year = year
        self.trackHashes = trackHashes
        self.assetRelativePath = assetRelativePath
        self.noteText = noteText
    }
}

/// A curated digital box set.
public struct DigitalBoxSet: Identifiable, Codable, Equatable, Sendable {
    public let id: String
    public let title: String
    public let artist: String
    public let era: String?
    public let description: String
    public let coverAssetPath: String?
    public let items: [BoxSetItem]
    public let updatedAtUnixSeconds: UInt64

    public init(id: String, title: String, artist: String, era: String? = nil,
                description: String = "", coverAssetPath: String? = nil,
                items: [BoxSetItem] = [],
                updatedAtUnixSeconds: UInt64 =
                    UInt64(Date().timeIntervalSince1970)) {
        self.id = id
        self.title = title
        self.artist = artist
        self.era = era
        self.description = description
        self.coverAssetPath = coverAssetPath
        self.items = items
        self.updatedAtUnixSeconds = updatedAtUnixSeconds
    }

    /// Every audio track hash in box-set curation order, across the studio,
    /// demo, live and interview sections. Non-audio items are skipped and a
    /// repeated hash is kept only at its first position.
    public var allAudioTrackHashes: [String] {
        var seen = Set<String>()
        var hashes: [String] = []
        for item in items where item.kind.carriesAudio {
            for hash in item.trackHashes where !hash.isEmpty {
                if seen.insert(hash).inserted {
                    hashes.append(hash)
                }
            }
        }
        return hashes
    }

    /// How many items each kind contributes. Kinds with no items are absent
    /// from the dictionary.
    public var sectionCounts: [BoxSetItemKind: Int] {
        var counts: [BoxSetItemKind: Int] = [:]
        for item in items {
            counts[item.kind, default: 0] += 1
        }
        return counts
    }
}

/// Why a Digital Box Sets store operation refused to touch the file on disk.
public enum DigitalBoxSetStoreError: Error, Equatable, LocalizedError {
    /// The store file exists but could not be read at all.
    case unreadableFile(URL)
    /// The store file exists but is not valid box-set JSON — including a
    /// zero-byte file. Writes are refused so recoverable bytes are never
    /// silently replaced by a list that reads as empty.
    case corruptFile(URL)

    public var errorDescription: String? {
        switch self {
        case .unreadableFile(let url):
            return "the box-set store at \(url.path) exists but could not be read"
        case .corruptFile(let url):
            return "the box-set store at \(url.path) is not valid JSON; " +
                "refusing to overwrite it"
        }
    }
}

/// The companion's permanent JSON store for digital box sets.
///
/// The file lives at `~/Library/Application Support/DenPod/BoxSets/boxsets.json`
/// unless `baseURL` names another directory (tests always name one).
public struct DigitalBoxSetStore: Sendable {
    public static let fileName = "boxsets.json"
    public static let directoryName = "BoxSets"

    public let baseURL: URL

    public var fileURL: URL {
        baseURL.appendingPathComponent(Self.fileName, isDirectory: false)
    }

    public init(baseURL: URL = DigitalBoxSetStore.defaultBaseURL()) {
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

    /// Every stored box set in stored order. A missing, empty or unreadable
    /// file is an empty list. This safe load never throws; use
    /// `loadAllStrict()` when the caller must tell "no store yet" apart from
    /// "the store on disk is corrupt".
    public func loadAll() -> [DigitalBoxSet] {
        guard let data = try? Data(contentsOf: fileURL), !data.isEmpty
        else { return [] }
        return (try? JSONDecoder().decode([DigitalBoxSet].self, from: data))
            ?? []
    }

    /// Every stored box set, or an explicit error when the file on disk exists
    /// but cannot be read or decoded. A missing file is an empty list; an
    /// existing file that is unreadable, zero-byte or not valid JSON throws
    /// `DigitalBoxSetStoreError` instead of reading as empty, so callers can
    /// refuse to overwrite recoverable bytes.
    public func loadAllStrict() throws -> [DigitalBoxSet] {
        guard FileManager.default.fileExists(atPath: fileURL.path) else {
            return []
        }
        let data: Data
        do {
            data = try Data(contentsOf: fileURL)
        } catch {
            throw DigitalBoxSetStoreError.unreadableFile(fileURL)
        }
        guard !data.isEmpty else {
            throw DigitalBoxSetStoreError.corruptFile(fileURL)
        }
        do {
            return try JSONDecoder().decode([DigitalBoxSet].self, from: data)
        } catch {
            throw DigitalBoxSetStoreError.corruptFile(fileURL)
        }
    }

    /// Insert or replace one box set by its identifier.
    ///
    /// Throws `DigitalBoxSetStoreError.corruptFile` without writing when the
    /// existing store file cannot be decoded, so a corrupt `boxsets.json` is
    /// never silently replaced by a list holding only the new set.
    public func save(_ boxSet: DigitalBoxSet) throws {
        var sets = try loadAllStrict()
        if let index = sets.firstIndex(where: { $0.id == boxSet.id }) {
            sets[index] = boxSet
        } else {
            sets.append(boxSet)
        }
        try write(sets)
    }

    /// Remove the box set with `id`. Deleting an identifier that is not stored
    /// is a no-op. Like `save`, this refuses to touch a store file that exists
    /// but fails to decode.
    public func delete(id: String) throws {
        var sets = try loadAllStrict()
        let before = sets.count
        sets.removeAll { $0.id == id }
        guard sets.count != before else { return }
        try write(sets)
    }

    /// Write a clean extended M3U playlist for `boxSet`.
    ///
    /// Audio sections appear in curation order. Hashes the caller's
    /// `pathForHash` cannot resolve are skipped, so the playlist never points
    /// at a file that is not there; duplicate hashes appear once. Each track
    /// is preceded by an `#EXTINF:-1,Artist - Item` line. Newlines in labels
    /// are collapsed so they cannot break the playlist's line structure.
    /// Resolved paths are emitted verbatim — characters that are legal in a
    /// file name are never trimmed or collapsed — except that a path
    /// containing CR/LF or beginning with `#` is refused (skipped entirely,
    /// label included): M3U is line-based, so such a path cannot be written on
    /// one line without injecting extra lines, naming a nonexistent file, or
    /// reading as a comment. The hash-to-path mapping itself is entirely the
    /// caller's: this method emits exactly what `pathForHash` returns.
    public func exportDevicePlaylist(
        _ boxSet: DigitalBoxSet,
        pathForHash: (String) -> String?
    ) -> String {
        var lines = ["#EXTM3U"]
        var seen = Set<String>()
        let artist = sanitizedLabel(boxSet.artist)

        for item in boxSet.items where item.kind.carriesAudio {
            let title = sanitizedLabel(item.title)
            for hash in item.trackHashes {
                guard !hash.isEmpty, seen.insert(hash).inserted else {
                    continue
                }
                guard let path = exportablePath(pathForHash(hash)) else {
                    continue
                }

                let label: String
                if artist.isEmpty {
                    label = title
                } else if title.isEmpty {
                    label = artist
                } else {
                    label = "\(artist) - \(title)"
                }
                if !label.isEmpty {
                    lines.append("#EXTINF:-1,\(label)")
                }
                lines.append(path)
            }
        }
        return lines.joined(separator: "\n") + "\n"
    }

    private func write(_ sets: [DigitalBoxSet]) throws {
        try FileManager.default.createDirectory(
            at: baseURL, withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(sets)
        try data.write(to: fileURL, options: .atomic)
    }

    /// The path line to emit for a resolved hash, or nil when the path cannot
    /// be written faithfully on one M3U line.
    ///
    /// Valid path characters are preserved exactly: leading and trailing
    /// spaces and repeated separators are legal in file names, and trimming or
    /// collapsing them would emit a path that does not exist. Only two hazards
    /// are neutralized, both by refusing the entry rather than altering the
    /// path — CR/LF (a line break cannot appear inside one M3U line without
    /// either injecting extra lines or naming a nonexistent file) and a
    /// leading `#` (players read such a line as a comment or directive, not a
    /// path).
    private func exportablePath(_ rawPath: String?) -> String? {
        guard let rawPath, !rawPath.isEmpty else { return nil }
        // Scalar-level check, not Character-based contains("\r")/contains("\n"):
        // a CR followed by an LF fuses into ONE extended grapheme cluster, so
        // the Character-based checks miss both and a CRLF injection would
        // slip through onto its own M3U lines.
        guard !rawPath.unicodeScalars.contains(where: { $0 == "\r" || $0 == "\n" })
        else {
            return nil
        }
        guard !rawPath.hasPrefix("#") else { return nil }
        return rawPath
    }

    /// Collapse line breaks and trim ends so a metadata label stays on one M3U
    /// line. Paths never go through this — see `exportablePath`.
    private func sanitizedLabel(_ raw: String) -> String {
        let singleLine = raw
            .replacingOccurrences(of: "\r\n", with: " ")
            .replacingOccurrences(of: "\n", with: " ")
            .replacingOccurrences(of: "\r", with: " ")
        return singleLine.trimmingCharacters(in: .whitespacesAndNewlines)
    }
}
