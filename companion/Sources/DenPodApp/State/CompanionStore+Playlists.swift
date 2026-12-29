// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    func markPlaylistsDirty() {
        let currentDeviceID = monitor.connectedDevice?.id
        if !playlistsDirty || playlistDirtyDeviceID == nil {
            playlistDirtyDeviceID = currentDeviceID
        }
        playlistsDirty = true
        settingsAndPlaylistsDirty = true
    }

    func clearPlaylistDirtyState() {
        playlistsDirty = false
        playlistDirtyDeviceID = nil
        settingsAndPlaylistsDirty = !dirtySettingsFields.isEmpty
    }
    public func addPlaylist(name: String, trackPaths: [String] = []) {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty,
              let sanitized = try? PlaylistCodec.sanitizeName(trimmed),
              !playlists.contains(where: { $0.name.caseInsensitiveCompare(sanitized) == .orderedSame }) else {
            return
        }
        let cleaned = trackPaths.compactMap { try? PlaylistCodec.normalizeTrackPath($0) }
        playlists.append(DenPodPlaylist(name: sanitized, trackPaths: cleaned))
        playlists.sort {
            $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
        }
        markPlaylistsDirty()
    }

    public func addTrack(_ path: String, toPlaylist named: String) {
        guard let normalizedPath = try? PlaylistCodec.normalizeTrackPath(path),
              let index = playlists.firstIndex(where: { $0.name == named }) else {
            return
        }
        if !playlists[index].trackPaths.contains(normalizedPath) {
            playlists[index].trackPaths.append(normalizedPath)
            markPlaylistsDirty()
        }
    }

    public func deletePlaylist(id: String) {
        let before = playlists.count
        playlists.removeAll { $0.id == id }
        if playlists.count != before {
            markPlaylistsDirty()
        }
    }

    static func readablePlaylistError(_ error: Error) -> String {
        let text = (error as? LocalizedError)?.errorDescription
            ?? error.localizedDescription
        guard let first = text.first else { return "Playlist operation failed." }
        return first.uppercased() + text.dropFirst()
    }

    /// Rename one playlist; returns a readable error message on failure and
    /// nil when the rename is written to the local playlist list (which the
    /// next sync pushes to the device).
    public func renamePlaylist(id: String, to newName: String) -> String? {
        guard let index = playlists.firstIndex(where: { $0.id == id }) else {
            let message = "That playlist no longer exists."
            statusMessage = message
            return message
        }
        do {
            let safeName = try PlaylistCodec.sanitizeName(newName)
            guard !playlists.contains(where: {
                $0.id != id
                    && $0.name.caseInsensitiveCompare(safeName) == .orderedSame
            }) else {
                throw PlaylistError.duplicatePlaylistName(safeName)
            }
            try playlists[index].rename(to: safeName)
            playlists.sort {
                $0.name.localizedCaseInsensitiveCompare($1.name)
                    == .orderedAscending
            }
            markPlaylistsDirty()
            statusMessage = "Renamed playlist to \(safeName)."
            return nil
        } catch {
            let message = Self.readablePlaylistError(error)
            statusMessage = message
            return message
        }
    }

    public func removeTrack(at index: Int, fromPlaylistID id: String) {
        guard let playlistIndex = playlists.firstIndex(where: { $0.id == id })
        else { return }
        if playlists[playlistIndex].removeTrack(at: index) {
            markPlaylistsDirty()
        }
    }

    public func moveTrack(inPlaylistID id: String, from: Int, to: Int) {
        guard let playlistIndex = playlists.firstIndex(where: { $0.id == id })
        else { return }
        if playlists[playlistIndex].moveTrack(from: from, to: to) {
            markPlaylistsDirty()
        }
    }

    public func addTrack(_ path: String, toPlaylistID id: String) {
        guard let playlistIndex = playlists.firstIndex(where: { $0.id == id })
        else { return }
        do {
            if try playlists[playlistIndex].addTrack(path) {
                markPlaylistsDirty()
            }
        } catch {
            statusMessage = Self.readablePlaylistError(error)
        }
    }

    /// Import one `.m3u`/`.m3u8` file through `PlaylistTransfer`. Returns a
    /// readable error message on failure and nil on success.
    public func importPlaylistM3U(from url: URL) -> String? {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return statusMessage
        }
        let scoped = url.startAccessingSecurityScopedResource()
        defer {
            if scoped { url.stopAccessingSecurityScopedResource() }
        }
        do {
            let playlist = try PlaylistTransfer.importM3U(from: url)
            let safeName = try PlaylistCodec.sanitizeName(playlist.name)
            guard !playlists.contains(where: {
                $0.name.caseInsensitiveCompare(safeName) == .orderedSame
            }) else {
                throw PlaylistError.duplicatePlaylistName(safeName)
            }
            playlists.append(DenPodPlaylist(name: safeName,
                                            trackPaths: playlist.trackPaths))
            playlists.sort {
                $0.name.localizedCaseInsensitiveCompare($1.name)
                    == .orderedAscending
            }
            markPlaylistsDirty()
            statusMessage = "Imported playlist \(safeName)."
            return nil
        } catch {
            let message = Self.readablePlaylistError(error)
            statusMessage = message
            return message
        }
    }

    /// The `#EXTM3U` text for one playlist, or nil when the playlist is gone
    /// or cannot be encoded. The caller chooses where to write it.
    public func exportPlaylistM3U(id: String) -> String? {
        guard let playlist = playlists.first(where: { $0.id == id }) else {
            statusMessage = "Playlist not found."
            return nil
        }
        do {
            return try PlaylistTransfer.exportM3U(playlist)
        } catch {
            statusMessage = Self.readablePlaylistError(error)
            return nil
        }
    }

    // MARK: - On-the-Go import (state-log type 10, key 1)

    /// One On-the-Go entry resolved against the library this session holds:
    /// the device path a playlist needs plus the display facts a mixtape spec
    /// carries. The full content hash travels along when a source knows it,
    /// so a mixtape can match the track in another library.
    public struct ResolvedOnTheGoTrack: Equatable, Sendable {
        public let lowHash: UInt64
        public let contentHash: ContentHash
        public let path: String
        public let title: String
        public let artist: String
        public let album: String?
        public let durationMilliseconds: UInt64

        public init(lowHash: UInt64, contentHash: ContentHash, path: String,
                    title: String, artist: String, album: String?,
                    durationMilliseconds: UInt64) {
            self.lowHash = lowHash
            self.contentHash = contentHash
            self.path = path
            self.title = title
            self.artist = artist
            self.album = album
            self.durationMilliseconds = durationMilliseconds
        }
    }

    /// Resolve the imported On-the-Go hashes, in play order, against every
    /// index this session holds: the state-log import's index records first
    /// (they carry the richest facts), then the mounted device snapshot, then
    /// the staged library. Hashes no source knows are counted as unresolved
    /// and skipped — never guessed at.
    public func resolvedOnTheGoTracks() -> (tracks: [ResolvedOnTheGoTrack], unresolved: Int) {
        var byLowHash: [UInt64: ResolvedOnTheGoTrack] = [:]

        func offer(_ lowHash: UInt64, _ make: () -> ResolvedOnTheGoTrack) {
            guard byLowHash[lowHash] == nil else { return }
            byLowHash[lowHash] = make()
        }

        for track in lastHistoryIndexTracks {
            let lowHash = track.contentHashLow
            offer(lowHash) {
                let filename = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                return ResolvedOnTheGoTrack(
                    lowHash: lowHash,
                    contentHash: track.contentHash,
                    path: track.path,
                    title: track.title.isEmpty
                        ? (filename.isEmpty ? track.path : filename)
                        : track.title,
                    artist: track.artist.isEmpty ? "Unknown Artist" : track.artist,
                    album: track.album.isEmpty ? nil : track.album,
                    durationMilliseconds: track.durationMilliseconds)
            }
        }
        for entry in deviceSnapshot.entries {
            let lowHash = entry.sourceHash.contentHashLow
            offer(lowHash) {
                let filename = URL(fileURLWithPath: entry.path)
                    .deletingPathExtension().lastPathComponent
                return ResolvedOnTheGoTrack(
                    lowHash: lowHash,
                    contentHash: entry.sourceHash,
                    path: entry.path,
                    title: filename.isEmpty ? entry.path : filename,
                    artist: "Unknown Artist",
                    album: nil,
                    durationMilliseconds: 0)
            }
        }
        for track in stagedTracks {
            let lowHash = track.contentHash.contentHashLow
            offer(lowHash) {
                let filename = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                return ResolvedOnTheGoTrack(
                    lowHash: lowHash,
                    contentHash: track.contentHash,
                    path: track.path,
                    title: filename.isEmpty ? track.path : filename,
                    artist: "Unknown Artist",
                    album: nil,
                    durationMilliseconds: 0)
            }
        }

        var resolved: [ResolvedOnTheGoTrack] = []
        var unresolved = 0
        for lowHash in onTheGoHashes {
            if let track = byLowHash[lowHash] {
                resolved.append(track)
            } else {
                unresolved += 1
            }
        }
        return (resolved, unresolved)
    }

    /// The name a one-click On-the-Go import uses, made unique against the
    /// existing playlists so the click never silently no-ops on a duplicate.
    private func uniquePlaylistName(basedOn base: String) -> String {
        guard playlists.contains(where: {
            $0.name.caseInsensitiveCompare(base) == .orderedSame
        }) else { return base }
        var suffix = 2
        while playlists.contains(where: {
            $0.name.caseInsensitiveCompare("\(base) \(suffix)") == .orderedSame
        }) { suffix += 1 }
        return "\(base) \(suffix)"
    }

    /// Import the device's On-the-Go playlist as a local playlist, resolving
    /// each hash to its device path. Returns a readable error message on
    /// failure and nil on success, matching `importPlaylistM3U`'s contract.
    /// Nothing is written to the iPod; the playlist syncs like any other on
    /// the person's next explicit sync.
    @discardableResult
    public func importOnTheGoAsPlaylist(name: String) -> String? {
        let hashes = onTheGoHashes
        guard !hashes.isEmpty else {
            let message = "The device has no On-the-Go playlist to import."
            statusMessage = message
            return message
        }
        let resolved = resolvedOnTheGoTracks()
        guard !resolved.tracks.isEmpty else {
            let message = "None of the \(hashes.count) On-the-Go track"
                + (hashes.count == 1 ? "" : "s")
                + " match a track in the library index."
            statusMessage = message
            return message
        }
        let base: String
        do {
            base = try PlaylistCodec.sanitizeName(name)
        } catch {
            let message = Self.readablePlaylistError(error)
            statusMessage = message
            return message
        }
        let uniqueName = uniquePlaylistName(basedOn: base)
        addPlaylist(name: uniqueName, trackPaths: resolved.tracks.map(\.path))
        let skipped = resolved.unresolved
        statusMessage = "Imported On-the-Go as playlist “\(uniqueName)” — "
            + "\(resolved.tracks.count) track" + (resolved.tracks.count == 1 ? "" : "s")
            + (skipped > 0
               ? ", \(skipped) not in the library index"
               : "") + "."
        return nil
    }

    /// The directory one-click On-the-Go mixtape imports are saved in.
    /// Under XCTest this redirects into the per-test temporary root so a
    /// suite never writes into the person's Application Support.
    var onTheGoMixtapeDirectory: URL {
        if let testRoot = testRootToCleanUp {
            return testRoot.appendingPathComponent("Mixtapes", isDirectory: true)
        }
        let support = FileManager.default.urls(
            for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        return support.appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent("Mixtapes", isDirectory: true)
    }

    /// Import the device's On-the-Go playlist as a mixtape document: the
    /// resolved tracks split across the two sides (first half on side A) and
    /// saved as `<title>.denpod-mixtape` in the companion's Mixtapes folder,
    /// atomically. Returns the document on success and nil with a readable
    /// `statusMessage` on failure. Nothing is written to the iPod.
    @discardableResult
    public func importOnTheGoAsMixtape(title: String) -> MixtapeDocument? {
        let hashes = onTheGoHashes
        guard !hashes.isEmpty else {
            statusMessage = "The device has no On-the-Go playlist to import."
            return nil
        }
        let resolved = resolvedOnTheGoTracks()
        guard !resolved.tracks.isEmpty else {
            statusMessage = "None of the \(hashes.count) On-the-Go track"
                + (hashes.count == 1 ? "" : "s")
                + " match a track in the library index."
            return nil
        }
        let trimmed = title.trimmingCharacters(in: .whitespacesAndNewlines)
        let documentTitle = trimmed.isEmpty ? "On-the-Go from iPod" : trimmed
        let specs = resolved.tracks.map { track in
            MixtapeTrackSpec(
                title: track.title,
                artist: track.artist,
                album: track.album,
                durationSeconds: Int(track.durationMilliseconds / 1000),
                contentHashHex: track.contentHash.hex)
        }
        let split = (specs.count + 1) / 2
        let document = MixtapeDocument(
            title: documentTitle,
            sideA: Array(specs.prefix(split)),
            sideB: Array(specs.suffix(specs.count - split)))
        do {
            let data = try document.exportData()
            let directory = onTheGoMixtapeDirectory
            try FileManager.default.createDirectory(
                at: directory, withIntermediateDirectories: true)
            let stem = DiscoverFormat.safeName(documentTitle,
                                               fallback: "On-the-Go")
            var url = directory.appendingPathComponent("\(stem).denpod-mixtape")
            var suffix = 2
            while FileManager.default.fileExists(atPath: url.path) {
                url = directory.appendingPathComponent(
                    "\(stem) \(suffix).denpod-mixtape")
                suffix += 1
            }
            try data.write(to: url, options: .atomic)
            let skipped = resolved.unresolved
            statusMessage = "Imported On-the-Go as mixtape “\(documentTitle)” — "
                + "\(specs.count) track" + (specs.count == 1 ? "" : "s")
                + (skipped > 0 ? ", \(skipped) not in the library index" : "")
                + ", saved as \(url.lastPathComponent)."
            return document
        } catch {
            statusMessage = "The mixtape could not be saved: \(error.localizedDescription)"
            return nil
        }
    }
}
