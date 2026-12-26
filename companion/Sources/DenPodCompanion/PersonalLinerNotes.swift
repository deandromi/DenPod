// DenPod companion — personal liner notes (roadmap #15).
//
// A liner note is a small, permanent story attached to an album or a track:
// where a record was bought, who introduced it, or why a song matters. The
// store is deliberately a plain directory of JSON files with no eviction
// budget — unlike the editorial cache, a note is the only copy of something
// the person wrote and must never be discarded to make room for another.
//
// Notes are keyed by a canonical storage key (folded for album/track labels)
// and hashed before becoming a filename, so a title containing `/` or `..`
// can never escape the store or collide on a case-insensitive filesystem.
//
// For the device, a note is formatted as UTF-8 text truncated on a character
// boundary and written beside the music as `Covers/<16-hex>.txt`, using the
// same low-eight-bytes content hash the index and cover files already use.

import CryptoKit
import Foundation

// MARK: - subject

/// What a personal liner note is about.
public enum LinerNoteSubject: Hashable, Codable, Sendable {
    case album(artist: String, title: String)
    case track(contentHashHex: String)

    /// Canonical normalized storage key. Case, diacritics and surrounding
    /// whitespace are folded for album fields; track hashes are lowercased.
    /// A control-character separator keeps artist/title fields from fusing.
    public var storageKey: String {
        switch self {
        case .album(let artist, let title):
            return [
                "album",
                LibrarySearch.folded(artist),
                LibrarySearch.folded(title),
            ].joined(separator: LibrarySearch.fieldSeparator)
        case .track(let contentHashHex):
            return [
                "track",
                contentHashHex.trimmingCharacters(in: .whitespacesAndNewlines)
                    .lowercased(),
            ].joined(separator: LibrarySearch.fieldSeparator)
        }
    }
}

// MARK: - note

/// One personal liner note.
public struct PersonalLinerNote: Codable, Equatable, Sendable {
    public var subject: LinerNoteSubject
    public var story: String
    public var acquiredAt: String?
    public var introducedBy: String?
    public var updatedAtUnixSeconds: UInt64

    public init(subject: LinerNoteSubject,
                story: String,
                acquiredAt: String? = nil,
                introducedBy: String? = nil,
                updatedAtUnixSeconds: UInt64 = UInt64(Date().timeIntervalSince1970)) {
        self.subject = subject
        self.story = story
        self.acquiredAt = acquiredAt
        self.introducedBy = introducedBy
        self.updatedAtUnixSeconds = updatedAtUnixSeconds
    }
}

// MARK: - errors

public enum PersonalLinerNotesError: Error, Equatable, LocalizedError {
    case writeFailed(String)
    case unsafeSidecarPath(String)
    case sidecarWriteFailed(String)

    public var errorDescription: String? {
        switch self {
        case .writeFailed(let detail):
            return "the liner note could not be written: \(detail)"
        case .unsafeSidecarPath(let path):
            return "the device sidecar path is not safe: \(path)"
        case .sidecarWriteFailed(let detail):
            return "the device sidecar could not be written: \(detail)"
        }
    }
}

// MARK: - store

/// Permanent, non-evicting directory store for personal liner notes.
public struct PersonalLinerNotesStore: Sendable {
    public let baseURL: URL

    /// `~/Library/Application Support/DenPod/LinerNotes` unless injected.
    public init(baseURL: URL = PersonalLinerNotesStore.defaultBaseURL()) {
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
            .appendingPathComponent("LinerNotes", isDirectory: true)
    }

    // MARK: CRUD

    /// The note saved for `subject`, or nil when none exists or the file is
    /// unreadable/corrupt. Notes are permanent: a miss is just "not written".
    public func load(for subject: LinerNoteSubject) -> PersonalLinerNote? {
        let url = fileURL(for: subject)
        guard !isSymbolicLink(url),
              let data = try? Data(contentsOf: url) else {
            return nil
        }
        return try? JSONDecoder().decode(PersonalLinerNote.self, from: data)
    }

    /// Insert or replace the note for its subject, atomically.
    public func save(_ note: PersonalLinerNote) throws {
        let url = fileURL(for: note.subject)
        do {
            try FileManager.default.createDirectory(at: baseURL,
                                                    withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
            let data = try encoder.encode(note)
            try data.write(to: url, options: .atomic)
        } catch {
            throw PersonalLinerNotesError.writeFailed(error.localizedDescription)
        }
    }

    /// Remove the note for `subject`. Returns false when none existed.
    @discardableResult
    public func delete(for subject: LinerNoteSubject) -> Bool {
        let url = fileURL(for: subject)
        guard FileManager.default.fileExists(atPath: url.path) else { return false }
        guard !isSymbolicLink(url) else { return false }
        do {
            try FileManager.default.removeItem(at: url)
            return true
        } catch {
            return false
        }
    }

    /// Every readable note in the store, newest first, then by canonical key.
    public func allNotes() -> [PersonalLinerNote] {
        let manager = FileManager.default
        guard let items = try? manager.contentsOfDirectory(
            at: baseURL,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey],
            options: [.skipsHiddenFiles]) else {
            return []
        }
        var notes: [PersonalLinerNote] = []
        for url in items {
            let name = url.lastPathComponent
            guard name.hasPrefix("note-"), name.hasSuffix(".json") else { continue }
            let values = try? url.resourceValues(
                forKeys: [.isRegularFileKey, .isSymbolicLinkKey])
            guard values?.isRegularFile == true,
                  values?.isSymbolicLink != true,
                  let data = try? Data(contentsOf: url),
                  let note = try? JSONDecoder().decode(PersonalLinerNote.self,
                                                       from: data) else {
                continue
            }
            notes.append(note)
        }
        notes.sort { lhs, rhs in
            if lhs.updatedAtUnixSeconds != rhs.updatedAtUnixSeconds {
                return lhs.updatedAtUnixSeconds > rhs.updatedAtUnixSeconds
            }
            return lhs.subject.storageKey < rhs.subject.storageKey
        }
        return notes
    }

    // MARK: device sidecar

    /// Device-side plain UTF-8 text for a note, capped at `maxBytes`.
    ///
    /// Truncation walks extended grapheme clusters so a multi-byte code point
    /// (accents, CJK, emoji) is either kept whole or omitted — never split into
    /// an invalid byte sequence.
    public static func formatForDevice(_ note: PersonalLinerNote,
                                       maxBytes: Int = 2048) -> Data {
        guard maxBytes > 0 else { return Data() }
        let text = note.story
        if text.utf8.count <= maxBytes {
            return Data(text.utf8)
        }
        var result = String()
        var used = 0
        for character in text {
            let cost = character.utf8.count
            if used + cost > maxBytes { break }
            result.append(character)
            used += cost
        }
        return Data(result.utf8)
    }

    /// `Covers/<16 lowercase hex of the low 8 hash bytes>.txt` under a mount.
    public static func sidecarURL(forHash hash: UInt64, mount: URL) -> URL {
        DenPodCoverWriter.directory(in: mount)
            .appendingPathComponent(String(format: "%016llx.txt", hash),
                                    isDirectory: false)
    }

    /// Write the note's device text atomically beside the music, refusing a
    /// `Covers` directory or destination that is a symlink.
    public func writeDeviceSidecar(forHash hash: UInt64,
                                   note: PersonalLinerNote,
                                   to mount: URL,
                                   maxBytes: Int = 2048) throws {
        let manager = FileManager.default
        let directory = DenPodCoverWriter.directory(in: mount)

        // Check a pre-existing destination symlink before touching anything.
        let target = Self.sidecarURL(forHash: hash, mount: mount)
        if isSymbolicLink(target) {
            throw PersonalLinerNotesError.unsafeSidecarPath(target.path)
        }

        do {
            try manager.createDirectory(at: directory,
                                        withIntermediateDirectories: true)
        } catch {
            throw PersonalLinerNotesError.sidecarWriteFailed(
                error.localizedDescription)
        }

        // The directory must resolve to `<mount>/Covers`; a `Covers` symlink
        // pointing anywhere else (or at a file) is refused.
        let resolvedMount = mount.resolvingSymlinksInPath().standardizedFileURL
        let expected = resolvedMount
            .appendingPathComponent(DenPodCoverWriter.directoryName,
                                    isDirectory: true)
            .standardizedFileURL
        let resolvedDirectory = directory.resolvingSymlinksInPath()
            .standardizedFileURL
        guard resolvedDirectory.path == expected.path else {
            throw PersonalLinerNotesError.unsafeSidecarPath(directory.path)
        }
        if isSymbolicLink(target) {
            throw PersonalLinerNotesError.unsafeSidecarPath(target.path)
        }

        let payload = Self.formatForDevice(note, maxBytes: maxBytes)
        do {
            try payload.write(to: target, options: .atomic)
            guard try Data(contentsOf: target) == payload else {
                throw PersonalLinerNotesError.sidecarWriteFailed(
                    "read-back did not match")
            }
        } catch let error as PersonalLinerNotesError {
            throw error
        } catch {
            throw PersonalLinerNotesError.sidecarWriteFailed(
                error.localizedDescription)
        }
    }

    // MARK: private

    private func fileURL(for subject: LinerNoteSubject) -> URL {
        let digest = SHA256.hash(data: Data(subject.storageKey.utf8))
        let stem = digest.map { String(format: "%02x", $0) }.joined()
        return baseURL.appendingPathComponent("note-\(stem).json",
                                              isDirectory: false)
    }

    private func isSymbolicLink(_ url: URL) -> Bool {
        guard let attributes = try? FileManager.default.attributesOfItem(
            atPath: url.path) else {
            return false
        }
        return (attributes[.type] as? FileAttributeType) == .typeSymbolicLink
    }
}
