// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

/// The most a lyric sidecar read may take, in bytes. Timed lyrics are a few
/// KB; a sidecar past this cap is refused rather than read without bound (C1).
let maxLyricSidecarBytes = 1_048_576

/// Read a lyric sidecar with bounded, symlink-refusing I/O (C1): a symlink, a
/// non-regular file, an unreadable size, or a file past `maxLyricSidecarBytes`
/// is refused instead of followed or read without limit.
func readLyricSidecarBounded(at url: URL) -> Data? {
    let keys: Set<URLResourceKey> = [
        .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
    ]
    guard let values = try? url.resourceValues(forKeys: keys),
          values.isRegularFile == true,
          values.isSymbolicLink != true,
          let size = values.fileSize,
          size >= 0, size <= maxLyricSidecarBytes else {
        return nil
    }
    return try? Data(contentsOf: url)
}

extension CompanionStore {
    func evictFetchedCoversIfNeeded() {
        guard !isEvictingCovers, fetchedCovers.count > 64 else { return }
        isEvictingCovers = true
        defer { isEvictingCovers = false }
        while fetchedCovers.count > 64, let oldest = fetchedCoverOrder.first {
            fetchedCoverOrder.removeFirst()
            fetchedCovers.removeValue(forKey: oldest)
        }
        while fetchedCovers.count > 64, let anyKey = fetchedCovers.keys.first {
            fetchedCovers.removeValue(forKey: anyKey)
            fetchedCoverOrder.removeAll { $0 == anyKey }
        }
    }
    public func cacheFetchedCover(_ data: Data,
                                  for tracks: [Track],
                                  cacheKey: String) throws {
        try editorialCache.saveCoverData(data, forKey: cacheKey)
        for track in tracks {
            // Persist under the per-track convention too so a cover fetched
            // from the editorial pane is found again after a restart and by
            // `writeCovers` for staged and device-only entries alike.
            _ = try? editorialCache.saveCoverData(
                data, forKey: ArtworkBatchService.trackCacheKey(for: track.contentHash))
            fetchedCovers[track.contentHash] = data
        }
    }

    /// Cover bytes for a track from the in-memory cache first, then the
    /// persistent editorial cache (album mapping or `track::<hash>` key).
    public func cachedArtwork(for hash: ContentHash) -> Data? {
        if let data = fetchedCovers[hash] { return data }
        return ArtworkBatchService.loadCachedCover(forTrackHash: hash,
                                                  from: editorialCache)
    }
    // MARK: - batch artwork and lyrics lookup

    /// Fetch missing cover art for every staged and device track with no
    /// local art, grouping by album through `ArtworkBatchService`. Network
    /// access only happens when `metadataLookupEnabled` is on; cached album
    /// covers are reused either way.
    public func fetchMissingArtwork() async {
        guard !isFetchingArtwork else { return }
        guard !isSyncing, !isSyncStarting else {
            artworkStatusMessage = "Wait for the current sync to finish."
            return
        }
        let tracks = libraryTracks
        guard !tracks.isEmpty else {
            artworkStatusMessage = "No tracks to look up."
            return
        }

        isFetchingArtwork = true
        artworkStatusMessage = nil
        artworkBatchProgress = nil
        artworkCancellationLock.withLock { $0 = false }
        defer {
            isFetchingArtwork = false
            artworkFetchTask = nil
        }

        let deviceRoot = monitor.connectedDevice?.mountURL
        var indexByPath: [String: DenPodIndexTrack] = [:]
        var indexByHash: [ContentHash: DenPodIndexTrack] = [:]
        if let deviceRoot {
            let indexURL = deviceRoot.appendingPathComponent(DenPodIndexWriter.fileName)
            let records = await Task.detached(priority: .utility) {
                (try? DenPodIndexWriter.readTracks(at: indexURL)) ?? []
            }.value
            for record in records {
                indexByPath[SyncPlanner.foldedDevicePath(record.path)] = record
                indexByHash[record.contentHash] = record
            }
        }

        var artworkTracks: [ArtworkTrack] = []
        artworkTracks.reserveCapacity(tracks.count)
        for track in tracks {
            if Task.isCancelled || artworkCancellationLock.withLock({ $0 }) {
                artworkStatusMessage = "Cover fetch cancelled."
                return
            }
            let fileURL: URL?
            if let staged = stagedRecords[track.contentHash]?.sourceURL {
                fileURL = staged
            } else if let deviceRoot {
                let candidate = deviceRoot.appendingPathComponent(track.path)
                fileURL = FileManager.default.fileExists(atPath: candidate.path)
                    ? candidate : nil
            } else {
                fileURL = nil
            }

            var title = ""
            var artist = ""
            var album = ""
            var hasLocalCover = false
            if let fileURL {
                let facts = await AudioInspection.indexFacts(for: fileURL)
                title = facts.title
                artist = facts.artist
                album = facts.album
                hasLocalCover = await CoverArt.imageData(for: fileURL) != nil
            }
            if title.isEmpty && artist.isEmpty && album.isEmpty {
                let fallback = indexByPath[SyncPlanner.foldedDevicePath(track.path)]
                    ?? indexByHash[track.contentHash]
                if let fallback {
                    title = fallback.title
                    artist = fallback.artist
                    album = fallback.album
                }
            }
            artworkTracks.append(ArtworkTrack(
                contentHash: track.contentHash,
                artist: artist,
                album: album,
                title: title,
                hasLocalCover: hasLocalCover))
        }

        if Task.isCancelled || artworkCancellationLock.withLock({ $0 }) {
            artworkStatusMessage = "Cover fetch cancelled."
            return
        }

        let service = ArtworkBatchService(
            cache: editorialCache,
            metadataLookupEnabled: metadataLookupEnabled,
            transport: artworkTransport ?? URLSessionHTTPTransport())
        let progressHandler: @Sendable (ArtworkBatchProgress) -> Void = { [weak self] progress in
            Task { @MainActor [weak self] in
                guard let self, self.isFetchingArtwork else { return }
                if let current = self.artworkBatchProgress,
                   progress.completedAlbums < current.completedAlbums {
                    return
                }
                self.artworkBatchProgress = progress
            }
        }
        let task = Task {
            await service.fetchMissingCovers(for: artworkTracks,
                                             progress: progressHandler)
        }
        artworkFetchTask = task
        let result = await withTaskCancellationHandler(operation: {
            await task.value
        }, onCancel: {
            task.cancel()
        })

        for (hash, data) in result.coversByTrack {
            fetchedCovers[hash] = data
        }
        let wasCancelled = result.wasCancelled
            || artworkCancellationLock.withLock { $0 }
        // Three distinct facts: albums fetched over the network, albums read
        // from the cache, and unique tracks that ended up with cover bytes.
        // Counting coversByTrack as "fetched" claimed cached art was fetched.
        let resolvedTrackCount = result.coversByTrack.count
        let fetchedAlbumCount = result.fetchedAlbumCount
        let cachedAlbumCount = result.cachedAlbumCount
        if wasCancelled {
            artworkStatusMessage = resolvedTrackCount > 0
                ? "Cover fetch cancelled; \(resolvedTrackCount) cover"
                    + (resolvedTrackCount == 1 ? " found." : "s found.")
                : "Cover fetch cancelled."
        } else if resolvedTrackCount == 0 && fetchedAlbumCount == 0
                    && cachedAlbumCount == 0 && result.failures.isEmpty {
            artworkStatusMessage = result.skippedTrackCount > 0
                ? "Every track already has local cover art."
                : "No cover art was found."
        } else {
            var parts: [String] = []
            if fetchedAlbumCount > 0 {
                parts.append("Fetched cover art for \(fetchedAlbumCount) album"
                    + (fetchedAlbumCount == 1 ? "." : "s."))
            }
            if cachedAlbumCount > 0 {
                parts.append("Loaded cached cover art for \(cachedAlbumCount) album"
                    + (cachedAlbumCount == 1 ? "." : "s."))
            }
            if resolvedTrackCount > 0 {
                parts.append("Cover art available for \(resolvedTrackCount) track"
                    + (resolvedTrackCount == 1 ? "." : "s."))
            }
            if !result.failures.isEmpty {
                parts.append("\(result.failures.count) album"
                    + (result.failures.count == 1 ? " could not be looked up." : "s could not be looked up.")
                    + (result.failures.first.map { " \($0.message)" } ?? ""))
            }
            artworkStatusMessage = parts.isEmpty
                ? "No cover art was found." : parts.joined(separator: " ")
        }
    }

    /// Stop a running batch artwork fetch before the next album group. The
    /// fetch task finishes with a cancelled status and keeps covers already
    /// resolved.
    public func cancelArtworkFetch() {
        artworkCancellationLock.withLock { $0 = true }
        artworkFetchTask?.cancel()
    }

    /// Fetch timed lyrics for staged tracks through LRCLIB only when
    /// `lyricsLookupEnabled` is on and only on this explicit user action.
    /// Metadata lookup never enables lyrics network access. Returns how many
    /// tracks gained a timed lyrics supply; device-only tracks are ignored.
    public func fetchLyrics(for tracks: [Track]) async -> Int {
        await fetchLyricsInternal(for: tracks, updateStatus: true)
    }

    func fetchLyricsInternal(for tracks: [Track],
                                     updateStatus: Bool) async -> Int {
        guard !isFetchingLyrics, !isSyncing, !isSyncStarting else { return 0 }
        guard lyricsLookupEnabled else {
            if updateStatus {
                statusMessage = LyricsLookupError.disabled.errorDescription
                    ?? "Online lyrics lookup is turned off."
            }
            return 0
        }

        var targets: [Track] = []
        var seen = Set<ContentHash>()
        for track in tracks {
            let staged = stagedTracks.first(where: {
                $0.contentHash == track.contentHash
            }) ?? (isStaged(track)
                ? stagedTracks.first(where: {
                    Self.foldedPathKey($0.path) == Self.foldedPathKey(track.path)
                })
                : nil)
            guard let staged, seen.insert(staged.contentHash).inserted else { continue }
            targets.append(staged)
        }
        guard !targets.isEmpty else {
            if updateStatus { statusMessage = "No staged tracks to fetch lyrics for." }
            return 0
        }

        isFetchingLyrics = true
        defer { isFetchingLyrics = false }

        let client = LyricsLookupClient(
            isEnabled: true,
            transport: lyricsLookupTransport ?? URLSessionHTTPTransport())
        var fetched = 0
        var failed = 0
        var noTimed = 0
        var skippedExisting = 0
        var cancelled = false

        for track in targets {
            if Task.isCancelled {
                cancelled = true
                break
            }
            if stagedRecords[track.contentHash]?.lyrics?.supply != nil {
                skippedExisting += 1
                continue
            }
            guard let staged = stagedRecords[track.contentHash] else {
                failed += 1
                continue
            }
            let file = staged.sourceURL
            let facts = await AudioInspection.indexFacts(for: file)
            let title = facts.title.trimmingCharacters(in: .whitespacesAndNewlines)
            let rawArtist = facts.artist.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                ? facts.displayArtist : facts.artist
            let artist = rawArtist.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !title.isEmpty, !artist.isEmpty else {
                failed += 1
                continue
            }
            let album = facts.album.trimmingCharacters(in: .whitespacesAndNewlines)
            let durationSeconds: Int? = facts.durationMilliseconds > 0
                ? Int((facts.durationMilliseconds + 500) / 1000) : nil
            do {
                if let record = try await client.fetchLyrics(
                    title: title, artist: artist,
                    album: album.isEmpty ? nil : album,
                    durationSeconds: durationSeconds) {
                    if let prepared = record.preparedSyncedLyrics {
                        setStagedLyrics(prepared, for: track.contentHash)
                        fetched += 1
                    } else if record.hasLyrics || record.instrumental {
                        // The device only shows timed lyrics. A plain-only or
                        // untimed record is "no timed lyrics" — carry the
                        // warning and never stage a fake or failed supply.
                        if let existing = stagedRecords[track.contentHash]?.lyrics {
                            if !existing.warnings.contains(.noTimedLines) {
                                setStagedLyrics(
                                    LyricsPreparation(
                                        normalizedData: existing.normalizedData,
                                        warnings: existing.warnings + [.noTimedLines]),
                                    for: track.contentHash)
                            }
                        } else {
                            setStagedLyrics(
                                LyricsPreparation(normalizedData: nil,
                                                  warnings: [.noTimedLines]),
                                for: track.contentHash)
                        }
                        noTimed += 1
                    } else {
                        failed += 1
                    }
                } else {
                    failed += 1
                }
            } catch is CancellationError {
                cancelled = true
                break
            } catch {
                if Task.isCancelled {
                    cancelled = true
                    break
                }
                failed += 1
            }
        }

        if fetched > 0 || noTimed > 0 {
            recomputePlan()
        }
        if updateStatus {
            if cancelled {
                statusMessage = fetched > 0
                    ? "Lyrics fetch cancelled after \(fetched) track"
                        + (fetched == 1 ? "." : "s.")
                    : "Lyrics fetch cancelled."
            } else if fetched > 0 {
                var details: [String] = []
                if failed > 0 { details.append("\(failed) could not be fetched") }
                if noTimed > 0 { details.append("\(noTimed) had no timed lyrics") }
                statusMessage = "Fetched lyrics for \(fetched) track"
                    + (fetched == 1 ? "" : "s")
                    + (details.isEmpty ? "." : "; " + details.joined(separator: ", ") + ".")
            } else if skippedExisting == targets.count {
                statusMessage = "Lyrics are already prepared for the selected tracks."
            } else if failed > 0 {
                statusMessage = "Lyrics lookup failed for \(failed) track"
                    + (failed == 1 ? "" : "s")
                    + (noTimed > 0 ? "; \(noTimed) had no timed lyrics." : ".")
            } else if noTimed > 0 {
                statusMessage = noTimed == 1
                    ? "No timed lyrics were found for that track."
                    : "No timed lyrics were found for those tracks."
            } else {
                statusMessage = "No synced lyrics were found."
            }
        }
        return fetched
    }

    /// A track's lyrics, prepared for the plan: the person's sidecar beside
    /// the file first, then the file's own embedded tag — the same order
    /// §7.5 gives a person's cover over a file's. A sidecar that holds
    /// nothing timed is the authority even so: its warning says why nothing
    /// was sent, which falling back to the tag would hide. Both sources are
    /// local files the person already owns; nothing is fetched (§3.10).
    ///
    /// The normalisation itself is `DenPodLyrics`' — this is only the
    /// finding. It runs here, when the file is added, so the warnings are
    /// the store's from the first plan on.
    ///
    /// The whole lookup — the sidecar directory listing, the bounded sidecar
    /// read and the embedded-tag scan — runs on a detached task: none of it
    /// may block the main actor (C1).
    func prepareLyrics(for url: URL) async -> LyricsPreparation? {
        await Task.detached(priority: .utility) {
            if let sidecar = DenPodLyrics.sidecarURL(forAudioURL: url),
               let data = readLyricSidecarBounded(at: sidecar) {
                return DenPodLyrics.prepare(data: data)
            }
            if let embedded = DenPodLyrics.embeddedLyrics(at: url) {
                return DenPodLyrics.prepare(text: embedded)
            }
            return nil
        }.value
    }
    /// Load the timed lyric lines for a track: the sidecar `.lrc` beside
    /// the local audio file or on the connected device mount, or the
    /// file's own embedded timed lyrics. Parsed without the device's
    /// 96-line cap so Companion search covers the whole song.
    ///
    /// The sidecar read is bounded and refuses symlinks (C1). The sidecar
    /// directory listing and the embedded-tag scan still touch the disk on
    /// the calling actor, so a caller that can await should prefer
    /// `loadLyricsLinesAsync(for:)`, which runs the whole lookup detached.
    public func loadLyricsLines(for track: Track) -> [LyricsLine] {
        guard let file = localFileURL(for: track) else { return [] }

        // Sidecar first (§7.5's file-first order).
        if let sidecar = DenPodLyrics.sidecarURL(forAudioURL: file),
           let data = readLyricSidecarBounded(at: sidecar) {
            let lines = DenPodLyrics.parseTimedLines(from: data)
            if !lines.isEmpty { return lines }
        }

        // Embedded timed lyrics second.
        if let embedded = DenPodLyrics.embeddedLyrics(at: file) {
            return DenPodLyrics.parseTimedLines(from: embedded)
        }

        return []
    }

    /// `loadLyricsLines(for:)` with the entire lookup — sidecar directory
    /// listing, bounded sidecar read and embedded-tag scan — running on a
    /// detached task instead of the main actor (C1).
    public func loadLyricsLinesAsync(for track: Track) async -> [LyricsLine] {
        guard let file = localFileURL(for: track) else { return [] }
        return await Task.detached(priority: .utility) {
            if let sidecar = DenPodLyrics.sidecarURL(forAudioURL: file),
               let data = readLyricSidecarBounded(at: sidecar) {
                let lines = DenPodLyrics.parseTimedLines(from: data)
                if !lines.isEmpty { return lines }
            }
            if let embedded = DenPodLyrics.embeddedLyrics(at: file) {
                return DenPodLyrics.parseTimedLines(from: embedded)
            }
            return []
        }.value
    }
}
