// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    // MARK: - Sonic DNA and lyrics, interactive (user-initiated only)

    /// A pure snapshot of what the next sync will do, for the one-click
    /// preview popover. Reads the current plan, settings dirty flag, prepared
    /// lyrics, the permanent liner-notes store and the Sonic DNA/Mood Compass
    /// caches — never triggers analysis or writes anything.
    public var syncPreview: SyncPreview {
        SyncPreview(
            plan: currentPlan,
            settingsAndPlaylistsDirty: settingsAndPlaylistsDirty,
            stagedLyrics: stagedLyricsByHash,
            stagedTrackCount: stagedTracks.count,
            personalLinerNotesCount: personalLinerNotesStore.allNotes().count,
            sonicDNAProfileCount: cachedSonicDNAProfileCount(),
            moodCompassEntryCount: moodCompassEntryCount(),
            refusals: planRefusals,
            lyricsWarnings: lyricsWarnings)
    }

    func cachedSonicDNAProfileCount() -> Int {
        var names = Set<String>()
        if let local = try? FileManager.default.contentsOfDirectory(
            atPath: sonicDNACacheDirectory.path) {
            for name in local where name.hasSuffix(".dna") {
                names.insert(name)
            }
        }
        if let mount = monitor.connectedDevice?.mountURL {
            let covers = DenPodCoverWriter.directory(in: mount)
            if let items = try? FileManager.default.contentsOfDirectory(
                atPath: covers.path) {
                for name in items where name.hasSuffix(".dna") {
                    names.insert(name)
                }
            }
        }
        return names.count
    }

    func moodCompassEntryCount() -> Int {
        guard let mount = monitor.connectedDevice?.mountURL,
              let table = MoodCompassTable.load(from: mount) else { return 0 }
        return table.entries.count
    }

    /// The local Sonic DNA cache: `Application Support/DenPod/SonicDNA`.
    /// Profiles analysed on demand are stored here so "Find Similar" works
    /// without a device connected. Under XCTest this redirects into the
    /// per-test temporary root so suites never pollute each other.
    var sonicDNACacheDirectory: URL {
        if let testRoot = testRootToCleanUp {
            return testRoot.appendingPathComponent("SonicDNA", isDirectory: true)
        }
        let support = FileManager.default.urls(
            for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        return support.appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent("SonicDNA", isDirectory: true)
    }

    /// The low 8 bytes of a content hash as the `.dna`/`.sim` file name
    /// carries them — the same little-endian reading `DenPodIndexTrack`
    /// uses for the record's `content_hash` field.
    static func sonicHash(_ contentHash: ContentHash) -> UInt64 {
        let digest = DenPodIndexWriter.hexBytes(contentHash.hex)
        var value: UInt64 = 0
        for index in 0..<min(8, digest.count) {
            value |= UInt64(digest[index]) << (8 * UInt64(index))
        }
        return value
    }

    /// The local cache file for one track's Sonic DNA profile.
    func localSonicDNAURL(for hash: UInt64) -> URL {
        sonicDNACacheDirectory.appendingPathComponent(
            String(format: "%016llx.dna", hash))
    }

    /// Read a cached `.dna` from the local cache directory.
    func localCachedSonicDNA(hash: UInt64) -> SonicDNA? {
        let url = localSonicDNAURL(for: hash)
        guard let values = try? url.resourceValues(
                  forKeys: [.fileSizeKey, .isSymbolicLinkKey]),
              values.fileSize == 128, values.isSymbolicLink != true,
              let data = try? Data(contentsOf: url)
        else { return nil }
        return SonicDNA.decode(data, hash: hash)
    }

    /// Write a profile into the local cache, best-effort.
    func cacheLocalSonicDNA(_ profile: SonicDNA) {
        let directory = sonicDNACacheDirectory
        try? FileManager.default.createDirectory(
            at: directory, withIntermediateDirectories: true)
        try? profile.encoded.write(
            to: localSonicDNAURL(for: profile.hash), options: .atomic)
    }

    /// The Mac file behind a track, when this session can reach it: the
    /// staged copy first, then the connected device's mounted volume.
    func localFileURL(for track: Track) -> URL? {
        if let staged = stagedRecords[track.contentHash]?.sourceURL,
           FileManager.default.isReadableFile(atPath: staged.path) {
            return staged
        }
        guard let mount = monitor.connectedDevice?.mountURL else { return nil }
        let deviceFile = mount.appendingPathComponent(track.path)
            .standardizedFileURL.resolvingSymlinksInPath()
        guard deviceFile.path.hasPrefix(
                  mount.resolvingSymlinksInPath().path + "/"),
              FileManager.default.isReadableFile(atPath: deviceFile.path)
        else { return nil }
        return deviceFile
    }

    /// The Sonic DNA profile for one track, if one is already cached —
    /// from the connected device's `Covers/<hash>.dna` first, then the
    /// local cache. Never analyses; that is `analyseSonicDNA(for:)`.
    public func sonicDNA(for track: Track) async -> SonicDNA? {
        let hash = Self.sonicHash(track.contentHash)
        if let mount = monitor.connectedDevice?.mountURL,
           let cached = SonicDNA.cached(hash: hash, mount: mount) {
            return cached
        }
        return localCachedSonicDNA(hash: hash)
    }

    /// Analyse Sonic DNA for the given tracks on demand (user-initiated
    /// only, §7.4). Reachable local or device audio files are analysed and
    /// the resulting `.dna` profiles are stored in the local cache.
    /// Returns the profiles keyed by their UInt64 fingerprint hash.
    public func analyseSonicDNA(for tracks: [Track]) async -> [UInt64: SonicDNA] {
        var results: [UInt64: SonicDNA] = [:]
        for track in tracks {
            if Task.isCancelled { break }
            let hash = Self.sonicHash(track.contentHash)
            if let existing = await sonicDNA(for: track) {
                results[hash] = existing
                continue
            }
            guard let file = localFileURL(for: track) else { continue }
            do {
                let profile = try await Task.detached(priority: .utility) {
                    try SonicDNA.analyse(file, hash: hash)
                }.value
                cacheLocalSonicDNA(profile)
                results[hash] = profile
            } catch {
                continue
            }
        }
        return results
    }

    /// Find tracks that sound similar to the given one, ranked by
    /// similarity. Profiles come from the device's `Covers/*.dna` and the
    /// local cache across the current library; only tracks with a cached
    /// profile participate. User-initiated only (§7.4).
    public func findSimilarTracks(
        to track: Track,
        limit: Int = SonicDNAMatches.maxMatches
    ) async -> [(track: Track, similarityPercent: UInt8)] {
        guard let source = await sonicDNA(for: track) else { return [] }

        // Gather every profile we already hold for the library tracks.
        var profiles: [UInt64: SonicDNA] = [source.hash: source]
        for candidate in libraryTracks {
            if Task.isCancelled { break }
            let hash = Self.sonicHash(candidate.contentHash)
            if profiles[hash] != nil { continue }
            if let profile = await sonicDNA(for: candidate) {
                profiles[hash] = profile
            }
        }

        let all = Array(profiles.values)
        let matches = source.nearestMatches(in: all, limit: limit)

        // Map fingerprint hashes back to library tracks.
        var trackByHash: [UInt64: Track] = [:]
        for candidate in libraryTracks {
            trackByHash[Self.sonicHash(candidate.contentHash)] = candidate
        }

        return matches.compactMap { match in
            guard let matched = trackByHash[match.hash] else { return nil }
            return (track: matched, similarityPercent: match.similarityPercent)
        }
    }

    /// Save a set of tracks as a playlist in one click, using the existing
    /// playlist creation path so the result syncs like any other playlist.
    public func createSimilarPlaylist(name: String, tracks: [Track]) {
        addPlaylist(name: name, trackPaths: tracks.map(\.path))
    }

    /// Export saved personal liner notes as device sidecars beside the music:
    /// `Covers/<16-hex>.txt`, keyed by the track's low eight hash bytes.
    ///
    /// A track-specific note (`.track(contentHashHex:)`) always wins over an
    /// album note (`.album(artist:title:)`); an album note is written onto
    /// each of the album's tracks that has no track note of its own. Track
    /// notes are written from their content hash directly; album notes are
    /// matched against the mounted volume's `denpod-index` and the session's
    /// loaded index records. Returns how many sidecars were written.
    @discardableResult
    public func syncPersonalLinerNotes(
        to mount: URL,
        store: PersonalLinerNotesStore = PersonalLinerNotesStore()
    ) -> Int {
        let notes = store.allNotes()
        guard !notes.isEmpty else { return 0 }

        var trackNotesByHash: [String: PersonalLinerNote] = [:]
        var albumNotesByKey: [String: PersonalLinerNote] = [:]
        for note in notes {
            switch note.subject {
            case .track(let contentHashHex):
                let key = contentHashHex
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                    .lowercased()
                if !key.isEmpty { trackNotesByHash[key] = note }
            case .album:
                albumNotesByKey[note.subject.storageKey] = note
            }
        }

        var written = 0
        var handledHashes = Set<UInt64>()
        for (hex, note) in trackNotesByHash {
            guard let contentHash = ContentHash(hex),
                  handledHashes.insert(contentHash.contentHashLow).inserted
            else { continue }
            do {
                try store.writeDeviceSidecar(
                    forHash: contentHash.contentHashLow,
                    note: note, to: mount)
                written += 1
            } catch {
                continue
            }
        }

        guard !albumNotesByKey.isEmpty else { return written }

        var indexTracks: [DenPodIndexTrack] = []
        let indexURL = mount.appendingPathComponent(DenPodIndexWriter.fileName)
        if let mounted = try? DenPodIndexWriter.readTracks(at: indexURL) {
            indexTracks.append(contentsOf: mounted)
        }
        indexTracks.append(contentsOf: lastHistoryIndexTracks)

        for track in indexTracks {
            let low = track.contentHashLow
            guard handledHashes.insert(low).inserted else { continue }
            guard !track.album.isEmpty else { continue }
            let albumSubject = LinerNoteSubject.album(
                artist: track.artist, title: track.album)
            guard let albumNote = albumNotesByKey[albumSubject.storageKey]
            else { continue }
            do {
                try store.writeDeviceSidecar(
                    forHash: low, note: albumNote, to: mount)
                written += 1
            } catch {
                continue
            }
        }
        return written
    }
}
