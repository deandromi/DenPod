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
    ///
    /// `LibrarySearch.folded` strips control characters (C6), so a folded
    /// field can never contain the separator itself and two different
    /// field splits cannot produce the same key. The scheme is deliberately
    /// stable: any artist/title without control characters folds to exactly
    /// the bytes it folded to before, so existing notes keep their keys and
    /// filenames; only metadata that carried control characters — the
    /// ambiguous inputs this fix exists for — hashes to a new key.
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
    /// Control characters except newline are replaced with a single space
    /// before the cap is applied (UT1): the device's glyph atlas starts at
    /// 0x20, so a raw tab or any other control byte renders as "?" with the
    /// fallback glyph advance. Newlines are kept — they are the note's line
    /// structure, and the device's line wrapper handles them.
    ///
    /// Truncation walks extended grapheme clusters so a multi-byte code point
    /// (accents, CJK, emoji) is either kept whole or omitted — never split into
    /// an invalid byte sequence.
    public static func formatForDevice(_ note: PersonalLinerNote,
                                       maxBytes: Int = 2048) -> Data {
        guard maxBytes > 0 else { return Data() }
        let text = sanitizedForDevice(note.story)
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

    /// The story as the device can render it: every control character except
    /// newline (U+000A) becomes one space. Text with no control characters is
    /// returned untouched, so ordinary notes format byte-for-byte as before.
    private static func sanitizedForDevice(_ text: String) -> String {
        guard text.unicodeScalars.contains(where: {
            $0 != "\n" && CharacterSet.controlCharacters.contains($0)
        }) else {
            return text
        }
        var result = String()
        result.reserveCapacity(text.count)
        for scalar in text.unicodeScalars {
            if scalar == "\n" || !CharacterSet.controlCharacters.contains(scalar) {
                result.unicodeScalars.append(scalar)
            } else {
                result.append(" ")
            }
        }
        return result
    }

    /// `Covers/<16 lowercase hex of the low 8 hash bytes>.txt` under a mount.
    public static func sidecarURL(forHash hash: UInt64, mount: URL) -> URL {
        DenPodCoverWriter.directory(in: mount)
            .appendingPathComponent(String(format: "%016llx.txt", hash),
                                    isDirectory: false)
    }

    /// Write the note's device text atomically beside the music, refusing any
    /// path that escapes the mount. The `Covers` chain and the destination
    /// are verified through `SafeMountPath` (C2) — the same canonical check
    /// every other device-mount sidecar writer uses — instead of an ad-hoc
    /// partial check: an existing destination symlink is refused before
    /// anything is touched, the directory is created only after verification
    /// and verified again after creation, and the destination is re-verified
    /// beneath it. `SafeMountPathError` maps to `unsafeSidecarPath`.
    public func writeDeviceSidecar(forHash hash: UInt64,
                                   note: PersonalLinerNote,
                                   to mount: URL,
                                   maxBytes: Int = 2048) throws {
        let directory = DenPodCoverWriter.directory(in: mount)
        let target = Self.sidecarURL(forHash: hash, mount: mount)

        let verifiedTarget: URL
        do {
            // Refuse an existing destination symlink before touching anything.
            _ = try SafeMountPath.verifiedFileURL(target, relativeTo: mount)
            // createVerifiedDirectory verifies the chain before AND after
            // creation, so a raced symlink swap is caught before the write.
            let verifiedDirectory = try SafeMountPath.createVerifiedDirectory(
                directory, relativeTo: mount)
            verifiedTarget = try SafeMountPath.verifiedFileURL(
                verifiedDirectory.appendingPathComponent(target.lastPathComponent),
                relativeTo: mount)
        } catch let error as SafeMountPathError {
            throw PersonalLinerNotesError.unsafeSidecarPath(error.offendingPath)
        } catch {
            throw PersonalLinerNotesError.sidecarWriteFailed(
                error.localizedDescription)
        }

        let payload = Self.formatForDevice(note, maxBytes: maxBytes)
        do {
            try payload.write(to: verifiedTarget, options: .atomic)
            guard try Data(contentsOf: verifiedTarget) == payload else {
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

// MARK: - error mapping

private extension SafeMountPathError {
    /// The offending path, for `PersonalLinerNotesError.unsafeSidecarPath`.
    var offendingPath: String {
        switch self {
        case .outsideMount(let path, _),
             .symlinkComponent(let path),
             .symlinkTarget(let path),
             .notRegularFile(let path),
             .fileTooLarge(let path, _, _):
            return path
        }
    }
}
