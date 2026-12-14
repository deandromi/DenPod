// DenPod companion — M3U / M3U8 playlists synchronised to `/Playlists/*.m3u`.

import Foundation

/// A named playlist referencing relative device paths such as `Music/Album/01 Track.flac`.
public struct DenPodPlaylist: Codable, Equatable, Identifiable, Hashable, Sendable {
    public var id: String
    public var name: String
    public var trackPaths: [String]

    public init(id: String? = nil, name: String, trackPaths: [String] = []) {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        self.id = id ?? trimmed
        self.name = trimmed
        self.trackPaths = trackPaths
    }

    // MARK: - editing helpers

    /// Append `path` after normalising it to the device's NFD spelling.
    /// Returns `false` when the path is already present, so a repeated drop
    /// cannot duplicate a track.
    @discardableResult
    public mutating func addTrack(_ path: String) throws -> Bool {
        let normalized = try PlaylistCodec.normalizeTrackPath(path)
        guard !trackPaths.contains(normalized) else { return false }
        trackPaths.append(normalized)
        return true
    }

    /// Remove the track at `index`; returns `false` when out of bounds.
    @discardableResult
    public mutating func removeTrack(at index: Int) -> Bool {
        guard trackPaths.indices.contains(index) else { return false }
        trackPaths.remove(at: index)
        return true
    }

    /// Remove every occurrence of `path` after normalising it. Returns whether
    /// anything was removed.
    @discardableResult
    public mutating func removeTrack(path: String) -> Bool {
        guard let normalized = try? PlaylistCodec.normalizeTrackPath(path) else {
            return false
        }
        let before = trackPaths.count
        trackPaths.removeAll { $0 == normalized }
        return trackPaths.count != before
    }

    /// Move the track at `source` so it ends up at `destination` in the
    /// resulting order. Both indices must be valid positions in the playlist.
    @discardableResult
    public mutating func moveTrack(from source: Int, to destination: Int) -> Bool {
        guard trackPaths.indices.contains(source),
              trackPaths.indices.contains(destination),
              source != destination else {
            return false
        }
        let moved = trackPaths.remove(at: source)
        trackPaths.insert(moved, at: destination)
        return true
    }

    /// Rename the playlist. A derived id (`id == old name` or empty) follows
    /// the new sanitized name; a caller-supplied id stays stable.
    public mutating func rename(to newName: String) throws {
        let oldName = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let sanitized = try PlaylistCodec.sanitizeName(newName)
        name = sanitized
        if id.isEmpty || id == oldName {
            id = sanitized
        }
    }

    /// Non-mutating rename convenience for callers that keep playlists in an
    /// array and want the updated value back.
    public func renamed(to newName: String) throws -> DenPodPlaylist {
        var copy = self
        try copy.rename(to: newName)
        return copy
    }

    /// Replace every occurrence of one device track path with another, both
    /// normalised to NFD. Used when a file is renamed and its playlist
    /// membership should follow it. Returns whether anything changed.
    @discardableResult
    public mutating func replaceTrackPath(_ oldPath: String,
                                          with newPath: String) throws -> Bool {
        let oldNormalized = try PlaylistCodec.normalizeTrackPath(oldPath)
        let newNormalized = try PlaylistCodec.normalizeTrackPath(newPath)
        guard oldNormalized != newNormalized else { return false }
        var changed = false
        for index in trackPaths.indices where trackPaths[index] == oldNormalized {
            trackPaths[index] = newNormalized
            changed = true
        }
        return changed
    }
}

public enum PlaylistError: Error, Equatable, LocalizedError {
    case invalidPlaylistName(String)
    case duplicatePlaylistName(String)
    case unsafeTrackPath(String)
    /// An existing `.m3u`/`.m3u8` file on the volume could not be read or
    /// parsed. Named apart from "no playlists" because silently dropping
    /// the file would let a later sync delete it as if it never existed.
    case readFailed(String)

    public var errorDescription: String? {
        switch self {
        case .invalidPlaylistName(let name):
            return "invalid playlist name: \"\(name)\""
        case .duplicatePlaylistName(let name):
            return "a playlist named \"\(name)\" already exists"
        case .unsafeTrackPath(let path):
            return "unsafe playlist track path: \"\(path)\""
        case .readFailed(let path):
            return "a playlist on the device could not be read: \"\(path)\""
        }
    }
}

public enum PlaylistCodec {
    public static func sanitizeName(_ raw: String) throws -> String {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty,
              trimmed != ".",
              trimmed != "..",
              !trimmed.contains("/"),
              !trimmed.contains("\\"),
              !trimmed.contains("\0") else {
            throw PlaylistError.invalidPlaylistName(raw)
        }
        return trimmed
    }

    public static func normalizeTrackPath(_ raw: String) throws -> String {
        var cleaned = raw
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .replacingOccurrences(of: "\\", with: "/")

        guard !cleaned.isEmpty, !cleaned.contains("\0") else {
            throw PlaylistError.unsafeTrackPath(raw)
        }

        while cleaned.hasPrefix("/") {
            cleaned.removeFirst()
        }
        while cleaned.hasPrefix("./") {
            cleaned.removeFirst(2)
        }

        let parts = cleaned.split(separator: "/", omittingEmptySubsequences: false)
        guard !parts.isEmpty else {
            throw PlaylistError.unsafeTrackPath(raw)
        }
        for part in parts {
            if part.isEmpty || part == "." || part == ".." {
                throw PlaylistError.unsafeTrackPath(raw)
            }
        }
        // HFS+ stores names decomposed (NFD), and the index paths are built
        // the same way, so a playlist path only matches the file on the
        // volume byte-for-byte when each segment is decomposed here too.
        return parts.map { String($0).decomposedStringWithCanonicalMapping }
            .joined(separator: "/")
    }

    public static func parseM3U(_ text: String, name: String,
                                skipInvalidLines: Bool = false) throws -> DenPodPlaylist {
        let safeName = try sanitizeName(name)
        var paths: [String] = []
        // A UTF-8 BOM belongs to the encoding, not to the first line; left in
        // place it would become part of a track path or corrupt `#EXTM3U`.
        let withoutBOM = text.hasPrefix("\u{FEFF}")
            ? String(text.dropFirst()) : text
        let lines = withoutBOM
            .replacingOccurrences(of: "\r\n", with: "\n")
            .replacingOccurrences(of: "\r", with: "\n")
            .split(separator: "\n", omittingEmptySubsequences: false)

        for rawLine in lines {
            let trimmed = rawLine.trimmingCharacters(in: .whitespacesAndNewlines)
            if trimmed.isEmpty || trimmed.hasPrefix("#") {
                continue
            }
            if skipInvalidLines {
                if let normalized = try? normalizeTrackPath(trimmed) {
                    paths.append(normalized)
                }
            } else {
                paths.append(try normalizeTrackPath(trimmed))
            }
        }
        return DenPodPlaylist(name: safeName, trackPaths: paths)
    }

    public static func encodeM3U(_ playlist: DenPodPlaylist) throws -> String {
        _ = try sanitizeName(playlist.name)
        var lines: [String] = ["#EXTM3U"]
        lines.reserveCapacity(playlist.trackPaths.count + 1)
        for path in playlist.trackPaths {
            lines.append(try normalizeTrackPath(path))
        }
        return lines.joined(separator: "\n") + "\n"
    }
}

/// Reads and writes `.m3u` files under `mountURL/Playlists`.
public enum PlaylistDirectory {
    public static let folderName = "Playlists"

    public static func directoryURL(for mountURL: URL) -> URL {
        mountURL.appendingPathComponent(folderName, isDirectory: true)
    }

    public static func readAll(from mountURL: URL) throws -> [DenPodPlaylist] {
        let dir = directoryURL(for: mountURL)
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: dir.path, isDirectory: &isDir) else {
            // No `Playlists` directory at all: genuinely no playlists.
            return []
        }
        guard isDir.boolValue else {
            throw PlaylistError.readFailed(dir.lastPathComponent)
        }

        // A listing failure propagates: `[]` here would read as "the
        // device has no playlists" and the next sync would delete them.
        let items = try fm.contentsOfDirectory(
            at: dir,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey],
            options: [.skipsHiddenFiles]
        )

        var playlists: [DenPodPlaylist] = []
        for url in items {
            let ext = url.pathExtension.lowercased()
            guard ext == "m3u" || ext == "m3u8" else { continue }
            // An existing playlist file that is unreadable, not a regular
            // file, or unparseable is thrown, never silently dropped: the
            // caller must leave its own playlist list untouched instead of
            // syncing an empty one over the device's.
            let values: URLResourceValues
            do {
                values = try url.resourceValues(
                    forKeys: [.isRegularFileKey, .isSymbolicLinkKey])
            } catch {
                throw PlaylistError.readFailed(url.lastPathComponent)
            }
            guard values.isRegularFile == true,
                  values.isSymbolicLink != true else {
                throw PlaylistError.readFailed(url.lastPathComponent)
            }
            let data: Data
            do {
                data = try Data(contentsOf: url)
            } catch {
                throw PlaylistError.readFailed(url.lastPathComponent)
            }
            let content = String(data: data, encoding: .utf8)
                ?? String(data: data, encoding: .isoLatin1)
            guard let content else {
                throw PlaylistError.readFailed(url.lastPathComponent)
            }
            let name = url.deletingPathExtension().lastPathComponent
            let parsed: DenPodPlaylist
            do {
                parsed = try PlaylistCodec.parseM3U(content, name: name,
                                                    skipInvalidLines: true)
            } catch {
                throw PlaylistError.readFailed(url.lastPathComponent)
            }
            playlists.append(parsed)
        }

        playlists.sort {
            $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
        }
        return playlists
    }

    public static func sync(_ playlists: [DenPodPlaylist], to mountURL: URL) throws {
        let dir = directoryURL(for: mountURL)
        let fm = FileManager.default

        if playlists.isEmpty {
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: dir.path, isDirectory: &isDir), isDir.boolValue else {
                return
            }
        } else {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }

        var expectedNames = Set<String>()
        for playlist in playlists {
            let safeName = try PlaylistCodec.sanitizeName(playlist.name)
            let fileName = "\(safeName).m3u"
            expectedNames.insert(fileName.lowercased())
            let encoded = try PlaylistCodec.encodeM3U(playlist)
            let target = dir.appendingPathComponent(fileName)
            try Data(encoded.utf8).write(to: target, options: .atomic)
        }

        if let existing = try? fm.contentsOfDirectory(at: dir,
                                                     includingPropertiesForKeys: nil,
                                                     options: [.skipsHiddenFiles]) {
            for url in existing {
                let ext = url.pathExtension.lowercased()
                guard ext == "m3u" || ext == "m3u8" else { continue }
                if !expectedNames.contains(url.lastPathComponent.lowercased()) {
                    try fm.removeItem(at: url)
                }
            }
        }
    }
}
