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
}
