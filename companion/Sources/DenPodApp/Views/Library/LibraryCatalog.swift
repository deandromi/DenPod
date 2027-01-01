// DenPod companion — bounded, file-first media catalog.
//
// §7.5's precedence starts with the file. Nothing here looks a cover up in a
// database: a missing cover stays a placeholder until a person asks for a
// lookup, and a cover already in the file is never overwritten.
//
// The caches are bounded LRUs. An unbounded static dictionary promised
// "maybe forever" at 200k tracks (§3.9); the LRU keeps the working set hot
// without letting a long session grow without limit. Only positive answers are
// cached: a miss usually means the file was unreachable at that moment (the
// device was not mounted), and caching it would make the miss permanent.

import Foundation
import AppKit
import AVFoundation
import DenPodCompanion

// MARK: - Bounded LRU

/// A small doubly-linked LRU cache. Lookups refresh recency; insertions evict
/// the least recently used entry once the capacity is exceeded.
final class LRUCache<Key: Hashable, Value> {
    private final class Node {
        let key: Key
        var value: Value
        var previous: Node?
        var next: Node?

        init(key: Key, value: Value) {
            self.key = key
            self.value = value
        }
    }

    let capacity: Int
    private var storage: [Key: Node] = [:]
    private var head: Node?
    private var tail: Node?

    init(capacity: Int) {
        self.capacity = max(1, capacity)
    }

    var count: Int { storage.count }

    func value(forKey key: Key) -> Value? {
        guard let node = storage[key] else { return nil }
        moveToHead(node)
        return node.value
    }

    func insert(_ value: Value, forKey key: Key) {
        if let node = storage[key] {
            node.value = value
            moveToHead(node)
            return
        }

        let node = Node(key: key, value: value)
        storage[key] = node
        addToHead(node)
        while storage.count > capacity, let oldest = tail {
            detach(oldest)
            storage.removeValue(forKey: oldest.key)
        }
    }

    func removeValue(forKey key: Key) {
        guard let node = storage.removeValue(forKey: key) else { return }
        detach(node)
    }

    func removeAll() {
        storage.removeAll()
        head = nil
        tail = nil
    }

    private func addToHead(_ node: Node) {
        node.previous = nil
        node.next = head
        head?.previous = node
        head = node
        if tail == nil { tail = node }
    }

    private func detach(_ node: Node) {
        if let previous = node.previous {
            previous.next = node.next
        } else {
            head = node.next
        }
        if let next = node.next {
            next.previous = node.previous
        } else {
            tail = node.previous
        }
        node.previous = nil
        node.next = nil
    }

    private func moveToHead(_ node: Node) {
        guard head !== node else { return }
        detach(node)
        addToHead(node)
    }
}

// MARK: - Catalog

@MainActor
final class LibraryCatalog {
    static let shared = LibraryCatalog()

    static let defaultFactsCapacity = 4096
    static let defaultArtworkCapacity = 256

    private let factsCache: LRUCache<ContentHash, TrackFacts>
    private let artworkCache: LRUCache<ContentHash, NSImage>

    init(factsCapacity: Int = LibraryCatalog.defaultFactsCapacity,
         artworkCapacity: Int = LibraryCatalog.defaultArtworkCapacity) {
        factsCache = LRUCache(capacity: factsCapacity)
        artworkCache = LRUCache(capacity: artworkCapacity)
    }

    var factsCount: Int { factsCache.count }
    var artworkCount: Int { artworkCache.count }

    func reset() {
        factsCache.removeAll()
        artworkCache.removeAll()
    }

    /// Evict every cached entry for one content hash — facts and artwork.
    ///
    /// Called after a tag edit rewrites a staged file: the old hash's cached
    /// facts describe bytes that no longer exist, and the new hash must not
    /// inherit a stale entry either.
    public func invalidate(contentHash: ContentHash) {
        factsCache.removeValue(forKey: contentHash)
        artworkCache.removeValue(forKey: contentHash)
    }

    /// Evict every cached entry. Called when the staged library changes in a
    /// way that could affect any track (bulk tag edits, re-imports).
    public func invalidateAll() {
        reset()
    }

    func cachedFacts(for hash: ContentHash) -> TrackFacts? {
        factsCache.value(forKey: hash)
    }

    func cachedArtwork(for hash: ContentHash) -> NSImage? {
        artworkCache.value(forKey: hash)
    }

    func storeFacts(_ facts: TrackFacts, for hash: ContentHash) {
        factsCache.insert(facts, forKey: hash)
    }

    func storeArtwork(_ image: NSImage, for hash: ContentHash) {
        artworkCache.insert(image, forKey: hash)
    }

    /// Where the file is, if this app can reach it.
    ///
    /// A staged file usually carries an absolute path; a device file carries a
    /// path inside the music volume, which only means something with the mount
    /// point in front of it. Both are tried, and `~/Music` is the last resort
    /// for a store that staged a path relative to the user's music folder.
    ///
    /// `sourceURL` is the one exact answer: the Mac file behind a staged track,
    /// from `CompanionStore.sourceURL(for:)` / `stagedSourceURLs`. It resolves
    /// files imported from outside `~/Music` so their tags and artwork appear
    /// immediately, before any sync.
    static func fileURL(for track: Track, deviceRoot: URL?,
                        sourceURL: URL? = nil) -> URL? {
        let fileManager = FileManager.default

        if let sourceURL, fileManager.fileExists(atPath: sourceURL.path) {
            return sourceURL
        }

        if track.path.hasPrefix("file://"), let url = URL(string: track.path) {
            return fileManager.fileExists(atPath: url.path) ? url : nil
        }

        if track.path.hasPrefix("/") {
            let url = URL(fileURLWithPath: track.path)
            return fileManager.fileExists(atPath: url.path) ? url : nil
        }

        if let deviceRoot {
            let url = deviceRoot.appendingPathComponent(track.path)
            if fileManager.fileExists(atPath: url.path) { return url }
        }

        let home = fileManager.homeDirectoryForCurrentUser
        let homeURL = home.appendingPathComponent(track.path)
        if fileManager.fileExists(atPath: homeURL.path) { return homeURL }

        if let music = fileManager.urls(for: .musicDirectory, in: .userDomainMask).first {
            let name = URL(fileURLWithPath: track.path).lastPathComponent
            let url = music.appendingPathComponent(name)
            if fileManager.fileExists(atPath: url.path) { return url }
        }

        return nil
    }

    /// The tags and average bitrate, from the file first.
    ///
    /// A file this app cannot reach is not rejected: it is reported with empty
    /// metadata, which is exactly the condition §7.5 sends to
    /// `Unknown//Unsorted`. That is a display decision, not a deletion.
    func facts(for track: Track, deviceRoot: URL?,
               sourceURL: URL? = nil) async -> TrackFacts {
        if let cached = cachedFacts(for: track.contentHash) { return cached }
        let loaded = await Self.loadFacts(for: track, deviceRoot: deviceRoot,
                                          sourceURL: sourceURL)
        // Only a reachable file is cached. A miss is not a fact and a bounded
        // cache must never make a miss permanent.
        if loaded.reachable {
            storeFacts(loaded.facts, for: track.contentHash)
        }
        return loaded.facts
    }

    /// Load a set of tracks with a small concurrency limit.
    ///
    /// The limit matters on a spinning disk: six readers at once make the head
    /// move more than a hundred do, and the result is a library that appears
    /// faster than it is read. Cached tracks are answered without I/O.
    func allFacts(for tracks: [Track], deviceRoot: URL?,
                  sourceURLs: [ContentHash: URL] = [:]) async -> [ContentHash: TrackFacts] {
        var results: [ContentHash: TrackFacts] = [:]
        var missing: [Track] = []

        for track in tracks {
            if let cached = cachedFacts(for: track.contentHash) {
                results[track.contentHash] = cached
            } else {
                missing.append(track)
            }
        }

        let limit = 6
        var start = 0
        while start < missing.count {
            if Task.isCancelled { break }
            let end = min(start + limit, missing.count)
            let chunk = Array(missing[start..<end])

            await withTaskGroup(of: (ContentHash, TrackFacts, Bool).self) { group in
                for track in chunk {
                    let sourceURL = sourceURLs[track.contentHash]
                    group.addTask {
                        let loaded = await Self.loadFacts(
                            for: track,
                            deviceRoot: deviceRoot,
                            sourceURL: sourceURL
                        )
                        return (track.contentHash, loaded.facts, loaded.reachable)
                    }
                }
                for await (hash, facts, reachable) in group {
                    // Misses are never cached (see `facts(for:)`).
                    if reachable {
                        storeFacts(facts, for: hash)
                    }
                    results[hash] = facts
                }
            }

            start = end
        }

        return results
    }

    /// The file's own cover art, or nil. A lookup is never automatic (§7.5).
    ///
    /// Only a found image is cached; there is deliberately no miss cache.
    func artwork(for track: Track, deviceRoot: URL?,
                 sourceURL: URL? = nil) async -> NSImage? {
        if let cached = cachedArtwork(for: track.contentHash) { return cached }

        guard let url = Self.fileURL(for: track, deviceRoot: deviceRoot,
                                     sourceURL: sourceURL) else {
            return nil
        }

        let asset = AVURLAsset(url: url)
        let items = await Self.allMetadataItems(for: asset)

        for item in items {
            let isArtwork = item.commonKey == .commonKeyArtwork
                || item.identifier == .iTunesMetadataCoverArt
                || item.identifier == .id3MetadataAttachedPicture
            if isArtwork, let data = try? await item.load(.dataValue),
               let image = NSImage(data: data) {
                storeArtwork(image, for: track.contentHash)
                return image
            }
        }

        return nil
    }

    // MARK: Reading the asset

    /// The file's facts and whether the file was reachable at all. The two
    /// are different facts: an unreachable file reports `.empty` for display
    /// but must not be cached as if its emptiness were measured.
    private static func loadFacts(for track: Track, deviceRoot: URL?,
                                  sourceURL: URL? = nil) async -> (facts: TrackFacts, reachable: Bool) {
        guard let url = fileURL(for: track, deviceRoot: deviceRoot,
                                sourceURL: sourceURL) else {
            return (.empty, false)
        }

        let asset = AVURLAsset(url: url)
        let items = await commonMetadataItems(for: asset)

        var title: String?
        var artist: String?
        var album: String?
        var hasArtwork = false

        for item in items {
            if item.commonKey == .commonKeyTitle, title == nil {
                title = try? await item.load(.stringValue)
            } else if item.commonKey == .commonKeyArtist, artist == nil {
                artist = try? await item.load(.stringValue)
            } else if item.commonKey == .commonKeyAlbumName, album == nil {
                album = try? await item.load(.stringValue)
            } else if item.commonKey == .commonKeyArtwork {
                hasArtwork = true
            }
        }

        var bitrate: Int?
        if let audioTracks = try? await asset.loadTracks(withMediaType: .audio),
           let audio = audioTracks.first,
           let rate = try? await audio.load(.estimatedDataRate),
           rate.isFinite, rate > 0 {
            bitrate = Int((rate / 1000).rounded())
        }

        return (TrackFacts(
            metadata: TrackMetadata(
                title: title,
                artist: artist,
                album: album,
                hasEmbeddedCover: hasArtwork
            ),
            bitrateKbps: bitrate
        ), true)
    }

    private static func commonMetadataItems(for asset: AVURLAsset) async -> [AVMetadataItem] {
        (try? await asset.load(.commonMetadata)) ?? []
    }

    /// Common metadata first, then the format-specific tables.
    ///
    /// The second pass is only used for artwork: some containers carry the
    /// cover in an ID3 or iTunes table that AVFoundation does not mirror into
    /// the common keys, and a cover the file already has must not be lost.
    private static func allMetadataItems(for asset: AVURLAsset) async -> [AVMetadataItem] {
        var items = await commonMetadataItems(for: asset)

        if let formats = try? await asset.load(.availableMetadataFormats) {
            for format in formats {
                if let more = try? await asset.loadMetadata(for: format) {
                    items.append(contentsOf: more)
                }
            }
        }

        return items
    }
}

// MARK: - Compatibility facade

/// The historical entry point used by the library, the editorial page and the
/// Discover tools. It forwards to the bounded `LibraryCatalog.shared` so those
/// callers and the cache tests share one implementation.
@MainActor
enum LibraryMedia {
    static var factsCacheCountForTesting: Int { LibraryCatalog.shared.factsCount }
    static var artworkCacheCountForTesting: Int { LibraryCatalog.shared.artworkCount }

    static func resetCachesForTesting() {
        LibraryCatalog.shared.reset()
    }

    static func fileURL(for track: Track, deviceRoot: URL?,
                        sourceURL: URL? = nil) -> URL? {
        LibraryCatalog.fileURL(for: track, deviceRoot: deviceRoot,
                               sourceURL: sourceURL)
    }

    static func facts(for track: Track, deviceRoot: URL?,
                      sourceURL: URL? = nil) async -> TrackFacts {
        await LibraryCatalog.shared.facts(for: track, deviceRoot: deviceRoot,
                                          sourceURL: sourceURL)
    }

    static func allFacts(for tracks: [Track], deviceRoot: URL?,
                         sourceURLs: [ContentHash: URL] = [:]) async -> [ContentHash: TrackFacts] {
        await LibraryCatalog.shared.allFacts(for: tracks, deviceRoot: deviceRoot,
                                             sourceURLs: sourceURLs)
    }

    static func artwork(for track: Track, deviceRoot: URL?,
                        sourceURL: URL? = nil) async -> NSImage? {
        await LibraryCatalog.shared.artwork(for: track, deviceRoot: deviceRoot,
                                            sourceURL: sourceURL)
    }
}
