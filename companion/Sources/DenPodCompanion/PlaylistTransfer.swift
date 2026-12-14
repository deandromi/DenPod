// DenPod companion — playlist collection editing and M3U import/export.
//
// `Playlist.swift` owns the device contract (`.m3u` under `/Playlists`,
// `#EXTM3U`, NFD track paths). This file adds the companion-side editing
// layer: a value-type playlist collection with track remove/reorder/rename
// helpers, and file import/export that stays byte-compatible with
// `PlaylistDirectory` while tolerating comments, `#EXTINF` lines and a UTF-8
// BOM found in playlists from other players.

import Foundation

/// An editable collection of playlists with unique case-insensitive names.
///
/// Value semantics make it easy to test and to stage in the app: every mutation
/// either returns whether it changed anything or throws a named
/// `PlaylistError`, leaving the collection untouched on failure.
public struct DenPodPlaylistStore: Codable, Equatable, Sendable {
    public private(set) var playlists: [DenPodPlaylist]

    public init(playlists: [DenPodPlaylist] = []) {
        self.playlists = playlists
    }

    public func playlist(id: String) -> DenPodPlaylist? {
        playlists.first { $0.id == id }
    }

    public func playlist(named name: String) -> DenPodPlaylist? {
        playlists.first {
            $0.name.caseInsensitiveCompare(name) == .orderedSame
        }
    }

    // MARK: - playlist lifecycle

    /// Add a new playlist. Throws when the name is unsafe or already used.
    @discardableResult
    public mutating func add(name: String,
                             trackPaths: [String] = []) throws -> DenPodPlaylist {
        let safeName = try PlaylistCodec.sanitizeName(name)
        guard !containsName(safeName, excludingID: nil) else {
            throw PlaylistError.duplicatePlaylistName(safeName)
        }
        let normalized = try trackPaths.map {
            try PlaylistCodec.normalizeTrackPath($0)
        }
        let playlist = DenPodPlaylist(name: safeName, trackPaths: normalized)
        playlists.append(playlist)
        sortByName()
        return playlist
    }

    @discardableResult
    public mutating func removePlaylist(id: String) -> Bool {
        let before = playlists.count
        playlists.removeAll { $0.id == id }
        return playlists.count != before
    }

    /// Rename the playlist with `id`. Throws on an unsafe or duplicate name;
    /// returns false when the id does not exist.
    @discardableResult
    public mutating func renamePlaylist(id: String, to newName: String) throws -> Bool {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            return false
        }
        let safeName = try PlaylistCodec.sanitizeName(newName)
        guard !containsName(safeName, excludingID: id) else {
            throw PlaylistError.duplicatePlaylistName(safeName)
        }
        try playlists[index].rename(to: safeName)
        sortByName()
        return true
    }

    // MARK: - track editing

    @discardableResult
    public mutating func addTrack(_ path: String, toPlaylist id: String) throws -> Bool {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            return false
        }
        return try playlists[index].addTrack(path)
    }

    @discardableResult
    public mutating func removeTrack(at trackIndex: Int, fromPlaylist id: String) -> Bool {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            return false
        }
        return playlists[index].removeTrack(at: trackIndex)
    }

    @discardableResult
    public mutating func removeTrack(_ path: String, fromPlaylist id: String) throws -> Bool {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            return false
        }
        return playlists[index].removeTrack(path: path)
    }

    @discardableResult
    public mutating func moveTrack(inPlaylist id: String,
                                   from source: Int, to destination: Int) -> Bool {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            return false
        }
        return playlists[index].moveTrack(from: source, to: destination)
    }

    @discardableResult
    public mutating func renameTrackPath(inPlaylist id: String,
                                         from oldPath: String,
                                         to newPath: String) throws -> Bool {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            return false
        }
        return try playlists[index].replaceTrackPath(oldPath, with: newPath)
    }

    // MARK: - helpers

    private func containsName(_ name: String, excludingID: String?) -> Bool {
        playlists.contains { playlist in
            guard playlist.id != excludingID else { return false }
            return playlist.name.caseInsensitiveCompare(name) == .orderedSame
        }
    }

    private mutating func sortByName() {
        playlists.sort {
            $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
        }
    }
}

/// M3U parse/export helpers compatible with `PlaylistDirectory`'s `.m3u`
/// format. UTF-8 throughout; `#EXTM3U`, `#EXTINF`, other `#` comment lines and
/// blank lines are tolerated on import; exported track paths are NFD.
public enum PlaylistTransfer {

    /// Parse M3U/M3U8 text. Invalid/unsafe track lines are skipped when
    /// `skipInvalidLines` is true (the tolerant import default) and throw
    /// `PlaylistError.unsafeTrackPath` otherwise.
    public static func parseM3U(
        _ text: String,
        name: String,
        skipInvalidLines: Bool = true
    ) throws -> DenPodPlaylist {
        try PlaylistCodec.parseM3U(text, name: name,
                                   skipInvalidLines: skipInvalidLines)
    }

    /// Parse UTF-8 M3U bytes. Invalid UTF-8 throws `PlaylistError.readFailed`.
    public static func parseM3U(
        data: Data,
        name: String,
        skipInvalidLines: Bool = true
    ) throws -> DenPodPlaylist {
        guard let text = String(data: data, encoding: .utf8) else {
            throw PlaylistError.readFailed(name)
        }
        return try parseM3U(text, name: name,
                            skipInvalidLines: skipInvalidLines)
    }

    /// Export one playlist in the same `#EXTM3U` format `PlaylistDirectory`
    /// writes, with every path normalised to NFD and `/` separators.
    public static func exportM3U(_ playlist: DenPodPlaylist) throws -> String {
        try PlaylistCodec.encodeM3U(playlist)
    }

    /// UTF-8 bytes of `exportM3U`.
    public static func exportM3UData(_ playlist: DenPodPlaylist) throws -> Data {
        Data(try exportM3U(playlist).utf8)
    }

    /// Write a playlist as UTF-8 `.m3u`, atomically, creating its directory.
    public static func export(_ playlist: DenPodPlaylist, to url: URL) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try exportM3UData(playlist).write(to: url, options: .atomic)
    }

    /// Import one M3U/M3U8 file. `name` defaults to the file stem; invalid
    /// path lines are skipped, comments and `#EXTINF` lines are ignored.
    public static func importM3U(
        from url: URL,
        name: String? = nil,
        skipInvalidLines: Bool = true
    ) throws -> DenPodPlaylist {
        let data: Data
        do {
            data = try Data(contentsOf: url)
        } catch {
            throw PlaylistError.readFailed(url.lastPathComponent)
        }
        guard let text = String(data: data, encoding: .utf8) else {
            throw PlaylistError.readFailed(url.lastPathComponent)
        }
        let playlistName = name ?? url.deletingPathExtension().lastPathComponent
        return try parseM3U(text, name: playlistName,
                            skipInvalidLines: skipInvalidLines)
    }
}
