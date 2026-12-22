// DenPod companion — batch cover-art lookup for tracks missing local art.
//
// §7.5's rule is unchanged: a file's own cover comes first, and the database is
// asked only when nothing local exists. `ArtworkTrack.hasLocalCover` lets the
// caller mark tracks already covered (person or embedded art); those are
// skipped and never sent to the network.
//
// The service groups remaining tracks by `(artist, album)` so one MusicBrainz
// search and one cover download serves every track on the album. Covers are
// stored in `EditorialCacheStore` under the same deterministic
// `album::artist::album` key the editorial pane already uses, so a cover cached
// by either path is found by the other and survives a restart.
//
// For callers that only hold a track's content hash, the service also keeps a
// small persistent map from track hash to that album cache key, and
// `cachedCover(forTrackHash:)`/`loadCachedCover(forTrackHash:from:)` consult
// both the map and the existing `track::<hash>` cache convention. The cover
// bytes themselves are stored once per album, not duplicated per track.
//
// The cache files are bounded by `EditorialCacheStore`'s persistent 64-entry
// LRU count bound (§7.3: no unbounded cache), which covers the cover files
// this service writes; the track map prunes entries whose cover file was
// evicted the next time it persists, so neither file grows without bound.

import Foundation

/// One track to consider for batch lookups.
public struct ArtworkTrack: Hashable, Sendable {
    public let contentHash: ContentHash
    public let artist: String
    public let album: String
    public let title: String
    /// True when the person chose a cover or the file carries embedded art.
    /// Such a track is skipped: §7.5 forbids overwriting what is already there.
    public let hasLocalCover: Bool

    public init(
        contentHash: ContentHash,
        artist: String = "",
        album: String = "",
        title: String = "",
        hasLocalCover: Bool = false
    ) {
        self.contentHash = contentHash
        self.artist = artist
        self.album = album
        self.title = title
        self.hasLocalCover = hasLocalCover
    }

    /// Convenience from an index record; the index stores trimmed tags.
    public init(indexTrack: DenPodIndexTrack, hasLocalCover: Bool = false) {
        self.init(contentHash: indexTrack.contentHash,
                  artist: indexTrack.artist,
                  album: indexTrack.album,
                  title: indexTrack.title,
                  hasLocalCover: hasLocalCover)
    }

    var lookupArtist: String {
        artist.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// Album if present, otherwise the track title — matching the editorial
    /// pane's fallback for a track with no album tag.
    var lookupAlbum: String {
        let trimmedAlbum = album.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmedAlbum.isEmpty { return trimmedAlbum }
        return title.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// The deterministic album cache key, or nil when there is nothing to
    /// search by.
    var lookupCacheKey: String? {
        let artist = lookupArtist
        let album = lookupAlbum
        guard !artist.isEmpty || !album.isEmpty else { return nil }
        return ArtworkBatchService.albumCacheKey(artist: artist, album: album)
    }
}

public enum ArtworkBatchError: Error, Equatable, LocalizedError {
    case insufficientMetadata
    case noMatchingRelease(artist: String, album: String)
    case missingCachedCover(String)

    public var errorDescription: String? {
        switch self {
        case .insufficientMetadata:
            return "not enough metadata to look up cover art"
        case .noMatchingRelease(let artist, let album):
            return "no matching release was found for \(artist) — \(album)"
        case .missingCachedCover(let key):
            return "the cover was fetched but could not be read from the cache (\(key))"
        }
    }
}

public struct ArtworkBatchFailure: Equatable, Sendable {
    public let artist: String
    public let album: String
    public let trackHashes: [ContentHash]
    public let message: String

    public init(artist: String, album: String,
                trackHashes: [ContentHash], message: String) {
        self.artist = artist
        self.album = album
        self.trackHashes = trackHashes
        self.message = message
    }
}

/// Progress for one batch run, emitted after each album group finishes.
public struct ArtworkBatchProgress: Equatable, Sendable {
    public let completedAlbums: Int
    public let totalAlbums: Int
    public let artist: String?
    public let album: String?
    public let fetchedAlbumCount: Int
    public let cachedAlbumCount: Int
    public let failedAlbumCount: Int

    public init(completedAlbums: Int, totalAlbums: Int,
                artist: String? = nil, album: String? = nil,
                fetchedAlbumCount: Int = 0, cachedAlbumCount: Int = 0,
                failedAlbumCount: Int = 0) {
        self.completedAlbums = completedAlbums
        self.totalAlbums = totalAlbums
        self.artist = artist
        self.album = album
        self.fetchedAlbumCount = fetchedAlbumCount
        self.cachedAlbumCount = cachedAlbumCount
        self.failedAlbumCount = failedAlbumCount
    }

    public var fractionCompleted: Double {
        guard totalAlbums > 0 else { return 1 }
        return Double(completedAlbums) / Double(totalAlbums)
    }
}

public struct ArtworkBatchResult: Equatable, Sendable {
    /// Original image bytes keyed by track content hash. Only tracks that
    /// resolved to a cover appear here.
    public let coversByTrack: [ContentHash: Data]
    /// The cache key each resolved track maps to; usable with
    /// `EditorialCacheStore.loadCoverData(forKey:)`.
    public let cacheKeysByTrack: [ContentHash: String]
    public let failures: [ArtworkBatchFailure]
    public let skippedTrackCount: Int
    public let fetchedAlbumCount: Int
    public let cachedAlbumCount: Int
    public let failedAlbumCount: Int
    public let wasCancelled: Bool

    public init(coversByTrack: [ContentHash: Data] = [:],
                cacheKeysByTrack: [ContentHash: String] = [:],
                failures: [ArtworkBatchFailure] = [],
                skippedTrackCount: Int = 0,
                fetchedAlbumCount: Int = 0,
                cachedAlbumCount: Int = 0,
                failedAlbumCount: Int = 0,
                wasCancelled: Bool = false) {
        self.coversByTrack = coversByTrack
        self.cacheKeysByTrack = cacheKeysByTrack
        self.failures = failures
        self.skippedTrackCount = skippedTrackCount
        self.fetchedAlbumCount = fetchedAlbumCount
        self.cachedAlbumCount = cachedAlbumCount
        self.failedAlbumCount = failedAlbumCount
        self.wasCancelled = wasCancelled
    }

    public func coverData(for trackHash: ContentHash) -> Data? {
        coversByTrack[trackHash]
    }
}

public struct ArtworkBatchService: Sendable {
    public static let mappingFileName = "artwork-track-map.json"

    public let cache: EditorialCacheStore
    /// Mirrors the `metadataLookupEnabled` preference. When false, the batch
    /// performs no network calls and records one failure per album group.
    public let metadataLookupEnabled: Bool
    private let client: MetadataLookupClient
    private let transport: any HTTPTransport

    /// - Parameters:
    ///   - cache: Persistent editorial/cover cache. Inject a temp directory in
    ///     tests; the default is the app's Application Support cache.
    ///   - metadataLookupEnabled: The opt-in preference from
    ///     `CompanionPreferences`. Defaults to false, matching
    ///     `MetadataLookupClient`.
    ///   - transport: HTTP transport shared by MusicBrainz search and cover
    ///     download, injectable for offline tests.
    public init(
        cache: EditorialCacheStore = EditorialCacheStore(),
        metadataLookupEnabled: Bool = false,
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) {
        self.cache = cache
        self.metadataLookupEnabled = metadataLookupEnabled
        self.transport = transport
        self.client = MetadataLookupClient(isEnabled: metadataLookupEnabled,
                                          transport: transport)
    }

    // MARK: - deterministic cache keys

    /// The same key the editorial pane uses: `album::<artist>::<album>`.
    public static func albumCacheKey(artist: String, album: String) -> String {
        let cleanArtist = artist.trimmingCharacters(in: .whitespacesAndNewlines)
        let cleanAlbum = album.trimmingCharacters(in: .whitespacesAndNewlines)
        return "album::\(cleanArtist)::\(cleanAlbum)"
    }

    /// The existing per-track cache convention. The batch writes once per
    /// album and maps hashes to the album key, but helpers read this key too
    /// so covers cached by the single-track UI path are found.
    public static func trackCacheKey(for contentHash: ContentHash) -> String {
        "track::\(contentHash.hex)"
    }

    /// Persistent map from track hash to album cache key.
    public var mappingFileURL: URL {
        cache.baseURL.appendingPathComponent(Self.mappingFileName, isDirectory: false)
    }

    // MARK: - loading cached covers (including across restarts)

    /// Load the cover for `hash` from the persistent cache. Checks the saved
    /// track-to-album map first, then the existing `track::<hash>` key.
    public func cachedCover(forTrackHash hash: ContentHash) -> Data? {
        Self.loadCachedCover(forTrackHash: hash, from: cache)
    }

    /// Load the cover for one track using its metadata's deterministic album
    /// key first, then by hash.
    public func cachedCover(for track: ArtworkTrack) -> Data? {
        if let key = track.lookupCacheKey,
           let data = cache.loadCoverData(forKey: key) {
            return data
        }
        return cachedCover(forTrackHash: track.contentHash)
    }

    /// Batch lookup: every track hash with a cached cover.
    public func cachedCovers(forTrackHashes hashes: [ContentHash]) -> [ContentHash: Data] {
        var result: [ContentHash: Data] = [:]
        for hash in hashes {
            if let data = cachedCover(forTrackHash: hash) {
                result[hash] = data
            }
        }
        return result
    }

    /// The cache key known for a track hash, if any. Returns the persisted map
    /// entry, or `track::<hash>` when only that convention has an entry.
    public func cacheKey(forTrackHash hash: ContentHash) -> String? {
        let key = hash.hex.lowercased()
        if let mapped = Self.loadMappings(from: cache)[key], !mapped.isEmpty {
            return mapped
        }
        let trackKey = Self.trackCacheKey(for: hash)
        return cache.loadCoverData(forKey: trackKey) != nil ? trackKey : nil
    }

    /// Static convenience for callers that only hold a cache and a hash.
    public static func loadCachedCover(forTrackHash hash: ContentHash,
                                       from cache: EditorialCacheStore) -> Data? {
        let key = hash.hex.lowercased()
        if let mapped = loadMappings(from: cache)[key],
           let data = cache.loadCoverData(forKey: mapped) {
            return data
        }
        return cache.loadCoverData(forKey: trackCacheKey(for: hash))
    }

    // MARK: - batch fetch

    /// Fetch cover art for every track without local cover art, grouped by
    /// album. Per-album failures are reported in the result; cancellation stops
    /// before the next album and marks `wasCancelled`, keeping whatever was
    /// already resolved.
    ///
    /// - Parameter progress: Called after each album group (cache hit, fetch
    ///   or failure) with `(completedAlbums, totalAlbums)` style counts.
    public func fetchMissingCovers(
        for tracks: [ArtworkTrack],
        progress: (@Sendable (ArtworkBatchProgress) -> Void)? = nil
    ) async -> ArtworkBatchResult {
        struct Group {
            let artist: String
            let album: String
            var trackHashes: [ContentHash]
        }

        let skippedTrackCount = tracks.filter(\.hasLocalCover).count
        let candidates = tracks.filter { !$0.hasLocalCover }

        var groupOrder: [String] = []
        var groups: [String: Group] = [:]
        for track in candidates {
            let artist = track.lookupArtist
            let album = track.lookupAlbum
            let groupKey = "\(artist.lowercased())\u{1F}\(album.lowercased())"
            if var group = groups[groupKey] {
                if !group.trackHashes.contains(track.contentHash) {
                    group.trackHashes.append(track.contentHash)
                    groups[groupKey] = group
                }
            } else {
                groupOrder.append(groupKey)
                groups[groupKey] = Group(artist: artist, album: album,
                                         trackHashes: [track.contentHash])
            }
        }

        let totalAlbums = groupOrder.count
        var coversByTrack: [ContentHash: Data] = [:]
        var cacheKeysByTrack: [ContentHash: String] = [:]
        var failures: [ArtworkBatchFailure] = []
        var pendingMappings: [String: String] = [:]
        var completedAlbums = 0
        var fetchedAlbumCount = 0
        var cachedAlbumCount = 0
        var failedAlbumCount = 0
        var wasCancelled = false

        func emitProgress(for group: Group) {
            progress?(ArtworkBatchProgress(
                completedAlbums: completedAlbums,
                totalAlbums: totalAlbums,
                artist: group.artist,
                album: group.album,
                fetchedAlbumCount: fetchedAlbumCount,
                cachedAlbumCount: cachedAlbumCount,
                failedAlbumCount: failedAlbumCount))
        }

        for groupKey in groupOrder {
            if Task.isCancelled {
                wasCancelled = true
                break
            }
            guard let group = groups[groupKey] else { continue }

            if group.artist.isEmpty && group.album.isEmpty {
                failures.append(ArtworkBatchFailure(
                    artist: group.artist,
                    album: group.album,
                    trackHashes: group.trackHashes,
                    message: ArtworkBatchError.insufficientMetadata.localizedDescription))
                failedAlbumCount += 1
                completedAlbums += 1
                emitProgress(for: group)
                continue
            }

            guard metadataLookupEnabled else {
                failures.append(ArtworkBatchFailure(
                    artist: group.artist,
                    album: group.album,
                    trackHashes: group.trackHashes,
                    message: MetadataLookupError.disabled.errorDescription
                        ?? "Online metadata lookup is turned off."))
                failedAlbumCount += 1
                completedAlbums += 1
                emitProgress(for: group)
                continue
            }

            let cacheKey = Self.albumCacheKey(artist: group.artist, album: group.album)

            if let cached = cache.loadCoverData(forKey: cacheKey), !cached.isEmpty {
                for hash in group.trackHashes {
                    coversByTrack[hash] = cached
                    cacheKeysByTrack[hash] = cacheKey
                    pendingMappings[hash.hex.lowercased()] = cacheKey
                }
                cachedAlbumCount += 1
                completedAlbums += 1
                emitProgress(for: group)
                continue
            }

            do {
                let releases = try await client.searchRelease(
                    artist: group.artist, album: group.album)
                if Task.isCancelled {
                    wasCancelled = true
                    break
                }
                guard let release = releases.first(where: { $0.coverArtURL != nil })
                    ?? releases.first else {
                    throw ArtworkBatchError.noMatchingRelease(
                        artist: group.artist, album: group.album)
                }

                let data: Data
                if let coverURL = release.coverArtURL {
                    _ = try await cache.fetchAndCacheCover(
                        from: coverURL, forKey: cacheKey, transport: transport)
                    if Task.isCancelled {
                        wasCancelled = true
                        break
                    }
                    guard let loaded = cache.loadCoverData(forKey: cacheKey),
                          !loaded.isEmpty else {
                        throw ArtworkBatchError.missingCachedCover(cacheKey)
                    }
                    data = loaded
                } else {
                    let fetched = try await client.fetchFrontCoverArt(
                        releaseMBID: release.releaseMBID)
                    if Task.isCancelled {
                        wasCancelled = true
                        break
                    }
                    _ = try cache.saveCoverData(fetched, forKey: cacheKey)
                    data = fetched
                }

                for hash in group.trackHashes {
                    coversByTrack[hash] = data
                    cacheKeysByTrack[hash] = cacheKey
                    pendingMappings[hash.hex.lowercased()] = cacheKey
                }
                fetchedAlbumCount += 1
            } catch {
                if Task.isCancelled {
                    wasCancelled = true
                    break
                }
                failures.append(ArtworkBatchFailure(
                    artist: group.artist,
                    album: group.album,
                    trackHashes: group.trackHashes,
                    message: error.localizedDescription))
                failedAlbumCount += 1
            }

            completedAlbums += 1
            emitProgress(for: group)
        }

        persistMappings(pendingMappings)

        return ArtworkBatchResult(
            coversByTrack: coversByTrack,
            cacheKeysByTrack: cacheKeysByTrack,
            failures: failures,
            skippedTrackCount: skippedTrackCount,
            fetchedAlbumCount: fetchedAlbumCount,
            cachedAlbumCount: cachedAlbumCount,
            failedAlbumCount: failedAlbumCount,
            wasCancelled: wasCancelled)
    }

    // MARK: - the persistent track map

    private static func loadMappings(from cache: EditorialCacheStore) -> [String: String] {
        let url = cache.baseURL.appendingPathComponent(mappingFileName,
                                                       isDirectory: false)
        guard let data = try? Data(contentsOf: url),
              let decoded = try? JSONDecoder().decode([String: String].self, from: data) else {
            return [:]
        }
        var normalized: [String: String] = [:]
        normalized.reserveCapacity(decoded.count)
        for (key, value) in decoded {
            let lowerKey = key.lowercased()
            if !value.isEmpty { normalized[lowerKey] = value }
        }
        return normalized
    }

    private func persistMappings(_ additions: [String: String]) {
        guard !additions.isEmpty else { return }
        var mappings = Self.loadMappings(from: cache)
        // A cover the cache evicted past its persistent bound must not leave
        // a dangling map entry behind: the map only points at live cover
        // files, so it cannot grow without bound either (§7.3). Existence is
        // checked without recording a use, so pruning does not refresh the
        // recency of every mapped cover.
        mappings = mappings.filter { cache.coverFileExists(forKey: $0.value) }
        for (key, value) in additions {
            mappings[key.lowercased()] = value
        }
        do {
            try FileManager.default.createDirectory(at: cache.baseURL,
                                                    withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys]
            let data = try encoder.encode(mappings)
            try data.write(to: mappingFileURL, options: .atomic)
        } catch {
            // The map is a lookup convenience; the deterministic album key is
            // still on disk and tracks with metadata can find the cover again.
        }
    }
}
