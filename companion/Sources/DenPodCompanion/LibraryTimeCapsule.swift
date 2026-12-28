// DenPod companion — library time capsules (roadmap #17).
//
// A time capsule snapshots the library's structure — tracks with their
// metadata, playlists, play-count total and personal liner notes — as of a
// date. Snapshots are independent JSON files, permanent and never evicted;
// they are tiny next to the audio, and their whole purpose is to survive
// years of library churn.
//
// To reconstruct a playable collection, the snapshot is paired with a
// separately preserved archive of music files: tracks are looked up by their
// content hash (the one identity the whole sync already agrees on), and a
// track with no archived file is reported as missing rather than dropped.

import Foundation

// MARK: - snapshot pieces

public struct TimeCapsuleTrack: Codable, Equatable, Hashable, Sendable {
    public var contentHashHex: String
    public var path: String
    public var title: String
    public var artist: String
    public var album: String
    public var durationMS: UInt32

    public init(contentHashHex: String,
                path: String,
                title: String,
                artist: String,
                album: String,
                durationMS: UInt32) {
        self.contentHashHex = contentHashHex
        self.path = path
        self.title = title
        self.artist = artist
        self.album = album
        self.durationMS = durationMS
    }
}

public struct TimeCapsulePlaylist: Codable, Equatable, Sendable {
    public var name: String
    public var trackHashes: [String]

    public init(name: String, trackHashes: [String]) {
        self.name = name
        self.trackHashes = trackHashes
    }
}

public struct TimeCapsuleSnapshot: Identifiable, Codable, Equatable, Sendable {
    public var id: String
    public var label: String
    public var capturedAtUnixSeconds: UInt64
    public var tracks: [TimeCapsuleTrack]
    public var playlists: [TimeCapsulePlaylist]
    public var listeningPlayCount: Int
    public var notes: [PersonalLinerNote]

    public init(id: String,
                label: String,
                capturedAtUnixSeconds: UInt64,
                tracks: [TimeCapsuleTrack],
                playlists: [TimeCapsulePlaylist],
                listeningPlayCount: Int,
                notes: [PersonalLinerNote]) {
        self.id = id
        self.label = label
        self.capturedAtUnixSeconds = capturedAtUnixSeconds
        self.tracks = tracks
        self.playlists = playlists
        self.listeningPlayCount = listeningPlayCount
        self.notes = notes
    }
}

// MARK: - comparison and reconstruction

public struct TimeCapsuleDiff: Equatable, Sendable {
    public var addedTracks: [TimeCapsuleTrack]
    public var removedTracks: [TimeCapsuleTrack]
    public var addedPlaylists: [String]
    public var removedPlaylists: [String]

    public init(addedTracks: [TimeCapsuleTrack] = [],
                removedTracks: [TimeCapsuleTrack] = [],
                addedPlaylists: [String] = [],
                removedPlaylists: [String] = []) {
        self.addedTracks = addedTracks
        self.removedTracks = removedTracks
        self.addedPlaylists = addedPlaylists
        self.removedPlaylists = removedPlaylists
    }
}

public struct TimeCapsuleReconstruction: Equatable, Sendable {
    public var matched: [(TimeCapsuleTrack, URL)]
    public var missing: [TimeCapsuleTrack]

    public init(matched: [(TimeCapsuleTrack, URL)] = [],
                missing: [TimeCapsuleTrack] = []) {
        self.matched = matched
        self.missing = missing
    }

    public static func == (lhs: TimeCapsuleReconstruction,
                           rhs: TimeCapsuleReconstruction) -> Bool {
        guard lhs.missing == rhs.missing,
              lhs.matched.count == rhs.matched.count else {
            return false
        }
        for index in lhs.matched.indices {
            guard lhs.matched[index].0 == rhs.matched[index].0,
                  lhs.matched[index].1 == rhs.matched[index].1 else {
                return false
            }
        }
        return true
    }
}

// MARK: - store

public enum TimeCapsuleError: Error, Equatable, LocalizedError {
    case invalidID(String)
    case writeFailed(String)

    public var errorDescription: String? {
        switch self {
        case .invalidID(let id):
            return "invalid time capsule id: \"\(id)\""
        case .writeFailed(let detail):
            return "the time capsule could not be written: \(detail)"
        }
    }
}

/// Directory of permanent time-capsule snapshots.
public struct LibraryTimeCapsuleStore: Sendable {
    public let baseURL: URL

    public init(baseURL: URL = LibraryTimeCapsuleStore.defaultBaseURL()) {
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
            .appendingPathComponent("TimeCapsules", isDirectory: true)
    }

    /// Snapshot the library as it stands now and persist it.
    ///
    /// The id must be safe (see `isSafeID`): in particular it may not start
    /// with a dot, because the listing skips hidden files and a leading-dot id
    /// would write a capsule that `listSnapshots()` could never show.
    @discardableResult
    public func capture(label: String,
                        tracks: [TimeCapsuleTrack],
                        playlists: [TimeCapsulePlaylist],
                        listeningPlayCount: Int,
                        notes: [PersonalLinerNote],
                        id: String = UUID().uuidString,
                        capturedAtUnixSeconds: UInt64 = UInt64(Date().timeIntervalSince1970)) throws -> TimeCapsuleSnapshot {
        guard Self.isSafeID(id) else {
            throw TimeCapsuleError.invalidID(id)
        }
        let snapshot = TimeCapsuleSnapshot(
            id: id,
            label: label,
            capturedAtUnixSeconds: capturedAtUnixSeconds,
            tracks: tracks,
            playlists: playlists,
            listeningPlayCount: listeningPlayCount,
            notes: notes)
        let url = fileURL(for: id)
        do {
            try FileManager.default.createDirectory(at: baseURL,
                                                    withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
            let data = try encoder.encode(snapshot)
            try data.write(to: url, options: .atomic)
        } catch {
            throw TimeCapsuleError.writeFailed(error.localizedDescription)
        }
        return snapshot
    }

    /// All readable snapshots, newest first (ties by id). Hidden files are
    /// skipped, which is why `isSafeID` refuses leading-dot ids: every capsule
    /// `capture` can write is a capsule this listing can show.
    public func listSnapshots() -> [TimeCapsuleSnapshot] {
        let manager = FileManager.default
        guard let items = try? manager.contentsOfDirectory(
            at: baseURL,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey],
            options: [.skipsHiddenFiles]) else {
            return []
        }
        var snapshots: [TimeCapsuleSnapshot] = []
        for url in items {
            guard url.pathExtension.lowercased() == "json" else { continue }
            let values = try? url.resourceValues(
                forKeys: [.isRegularFileKey, .isSymbolicLinkKey])
            guard values?.isRegularFile == true,
                  values?.isSymbolicLink != true,
                  let data = try? Data(contentsOf: url),
                  let snapshot = try? JSONDecoder().decode(
                    TimeCapsuleSnapshot.self, from: data) else {
                continue
            }
            snapshots.append(snapshot)
        }
        snapshots.sort { lhs, rhs in
            if lhs.capturedAtUnixSeconds != rhs.capturedAtUnixSeconds {
                return lhs.capturedAtUnixSeconds > rhs.capturedAtUnixSeconds
            }
            return lhs.id < rhs.id
        }
        return snapshots
    }

    /// One snapshot by id, or nil when absent, unsafe or corrupt.
    public func load(id: String) -> TimeCapsuleSnapshot? {
        guard Self.isSafeID(id), !isSymbolicLink(fileURL(for: id)),
              let data = try? Data(contentsOf: fileURL(for: id)) else {
            return nil
        }
        return try? JSONDecoder().decode(TimeCapsuleSnapshot.self, from: data)
    }

    /// Remove one snapshot. Returns false when it did not exist.
    @discardableResult
    public func delete(id: String) -> Bool {
        guard Self.isSafeID(id) else { return false }
        let url = fileURL(for: id)
        guard FileManager.default.fileExists(atPath: url.path),
              !isSymbolicLink(url) else {
            return false
        }
        do {
            try FileManager.default.removeItem(at: url)
            return true
        } catch {
            return false
        }
    }

    // MARK: diff

    /// What was added and removed between two snapshots. Tracks are compared
    /// by content hash; playlists by name.
    public static func diff(from older: TimeCapsuleSnapshot,
                            to newer: TimeCapsuleSnapshot) -> TimeCapsuleDiff {
        let olderHashes = Set(older.tracks.map { $0.contentHashHex.lowercased() })
        let newerHashes = Set(newer.tracks.map { $0.contentHashHex.lowercased() })

        var seenAdded = Set<String>()
        let addedTracks = newer.tracks.filter { track in
            let key = track.contentHashHex.lowercased()
            guard !olderHashes.contains(key),
                  seenAdded.insert(key).inserted else { return false }
            return true
        }
        var seenRemoved = Set<String>()
        let removedTracks = older.tracks.filter { track in
            let key = track.contentHashHex.lowercased()
            guard !newerHashes.contains(key),
                  seenRemoved.insert(key).inserted else { return false }
            return true
        }

        let olderNames = Set(older.playlists.map(\.name))
        let newerNames = Set(newer.playlists.map(\.name))
        var seenPlaylist = Set<String>()
        let addedPlaylists = newer.playlists.map(\.name).filter { name in
            !olderNames.contains(name) && seenPlaylist.insert(name).inserted
        }
        var seenRemovedPlaylist = Set<String>()
        let removedPlaylists = older.playlists.map(\.name).filter { name in
            !newerNames.contains(name) && seenRemovedPlaylist.insert(name).inserted
        }

        return TimeCapsuleDiff(addedTracks: addedTracks,
                               removedTracks: removedTracks,
                               addedPlaylists: addedPlaylists,
                               removedPlaylists: removedPlaylists)
    }

    // MARK: reconstruction

    /// Pair a snapshot with an archive of music files. Every track whose
    /// content hash is present in `archiveFiles` is matched to its URL; the
    /// rest are reported missing, in snapshot order.
    public static func reconstruct(_ snapshot: TimeCapsuleSnapshot,
                                   againstArchive archiveFiles: [ContentHash: URL]) -> TimeCapsuleReconstruction {
        var matched: [(TimeCapsuleTrack, URL)] = []
        var missing: [TimeCapsuleTrack] = []
        for track in snapshot.tracks {
            if let hash = ContentHash(track.contentHashHex.lowercased()),
               let url = archiveFiles[hash] {
                matched.append((track, url))
            } else {
                missing.append(track)
            }
        }
        return TimeCapsuleReconstruction(matched: matched, missing: missing)
    }

    // MARK: private

    private func fileURL(for id: String) -> URL {
        baseURL.appendingPathComponent("\(id).json", isDirectory: false)
    }

    private static func isSafeID(_ id: String) -> Bool {
        // A leading dot would name a hidden file, which the `.skipsHiddenFiles`
        // listing never shows: write, list, load and delete all refuse such ids
        // so the four operations always agree about which capsules exist.
        guard !id.isEmpty, id != ".", id != "..",
              !id.hasPrefix("."),
              !id.contains("/"), !id.contains("\\"),
              !id.unicodeScalars.contains(where: { $0.value < 0x20 || $0.value == 0x7F })
        else { return false }
        return true
    }

    private func isSymbolicLink(_ url: URL) -> Bool {
        guard let attributes = try? FileManager.default.attributesOfItem(
            atPath: url.path) else {
            return false
        }
        return (attributes[.type] as? FileAttributeType) == .typeSymbolicLink
    }
}
