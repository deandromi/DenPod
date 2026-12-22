// DenPod companion — the on-disk cache behind editorial text and cover art.
//
// The cache is deliberately a plain directory of files, not a database: an
// editorial paragraph and a cover image are both replaceable, and a cache that
// has to be migrated is a cache that can lose the only copy of something the
// person cannot download again. Each key is hashed before it becomes a file
// name, so a key built from an artist, an album and a title can never produce a
// path separator, a `..`, or a name that differs only in case on one filesystem
// and not another.
//
// Two kinds of entry:
//
//   * **Editorial text** — UTF-8, one file, returned as a `String`. Its key is
//     whatever the caller uses to identify the subject, conventionally
//     `"album::artist::title"` or `"track::hash"`.
//   * **Cover bytes** — the original downloaded image, untouched. The file is
//     the cache, not a cache of the rendered RGB565 pair: the two device sizes
//     are a function of the source, so keeping the source lets a different
//     screen size or a corrected crop be rendered without another network
//     request. Every save validates the bytes through `DenPodCoverWriter`, so a
//     cache entry is always an image the device's cover pipeline accepted.
//
// The file name is `editorial-<sha256>.txt` or `cover-<sha256>.img`: SHA-256 of
// the normalised key, lowercase hex. Normalisation trims surrounding whitespace
// and folds case, because "Album::A::B" and "album::a::b" are the same subject
// to a person even though they are different Swift strings. The filesystem is
// not asked to make that judgement.
//
// Bounded persistence (§7.3: "no artwork cache that grows without bound"):
//
//   * At most `maxPersistentEntries` (64) entry files exist in the directory.
//     Editorial text and cover art share ONE count bound, not one per kind.
//     64 reuses the cap the app's in-memory `fetchedCovers` cache already
//     applies (CompanionStore), as a file count; no byte limit is imposed.
//   * Eviction is deterministic LRU over a logical clock persisted in
//     `cache-index.json`: every read hit and every write records a use, and a
//     write that pushes the directory past the bound deletes the entries with
//     the oldest last-use ticks — ties break by file name, and files with no
//     recorded use count as oldest. The order therefore survives a relaunch
//     and never depends on filesystem timestamp resolution.
//   * `cache-index.json` and ArtworkBatchService's `artwork-track-map.json`
//     are metadata, not entries: they never count toward the bound and are
//     never evicted here. The track map prunes entries whose cover file is
//     gone the next time it persists, so it cannot grow without bound either.
//   * The cache stays disposable: an eviction costs a re-fetch, never a
//     record, and a lost or corrupt index only resets recency — the bound is
//     still enforced by counting the files themselves.

import CryptoKit
import Foundation

/// Why an editorial or cover cache write did not happen.
public enum EditorialCacheError: Error, Equatable, LocalizedError {
    /// The bytes are not an image `DenPodCoverWriter` can decode.
    case notAnImage
    /// The HTTP response was not 2xx.
    case httpStatus(Int)
    /// A 2xx response carried no body.
    case emptyResponse
    /// The file could not be written.
    case writeFailed(String)

    public var errorDescription: String? {
        switch self {
        case .notAnImage:
            return "the cover data is not an image"
        case .httpStatus(let code):
            return "the cover server returned HTTP \(code)"
        case .emptyResponse:
            return "the cover server returned an empty body"
        case .writeFailed(let detail):
            return "the cache file could not be written: \(detail)"
        }
    }
}

/// A directory of editorial text and original cover images, keyed safely.
public struct EditorialCacheStore: Sendable {
    public let baseURL: URL

    /// The persistent bound on entry files (editorial text and cover art
    /// share it): the same 64-entry cap the app's in-memory `fetchedCovers`
    /// cache applies, reused as a file count. See the file header for the
    /// full contract.
    public static let maxPersistentEntries = 64

    /// The sidecar holding the persisted LRU logical clock.
    private static let indexFileName = "cache-index.json"

    /// Serialises index read-modify-write cycles across every store instance
    /// in the process; the files themselves are written atomically.
    private static let indexLock = NSLock()

    /// The persisted LRU record. `counter` is a logical clock, not a
    /// timestamp, so recency order is exact and reload-stable.
    private struct CacheIndex: Codable {
        var counter: UInt64 = 0
        var lastUsedByFile: [String: UInt64] = [:]
    }

    /// `~/Library/Application Support/DenPod/EditorialCache` unless the caller
    /// names another directory. Tests always name one.
    public init(baseURL: URL = EditorialCacheStore.defaultBaseURL()) {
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
            .appendingPathComponent("EditorialCache", isDirectory: true)
    }

    // MARK: - editorial text

    /// The cached editorial text for `key`, or nil when nothing is cached or the
    /// file is not UTF-8. A cache miss is nil, never an error: the caller asks
    /// the network next. A hit records a use for the persistent LRU bound.
    public func loadEditorial(key: String) -> String? {
        let url = editorialURL(forKey: key)
        guard let data = try? Data(contentsOf: url) else {
            return nil
        }
        noteUse(ofEntryFile: url.lastPathComponent, evicting: false)
        return String(data: data, encoding: .utf8)
    }

    /// Replace the editorial text for `key`. The write is atomic so a reader
    /// never sees half a paragraph.
    public func saveEditorial(_ text: String, forKey key: String) throws {
        try writeAtomically(Data(text.utf8), to: editorialURL(forKey: key))
    }

    // MARK: - covers

    /// The original image bytes cached for `key`, or nil on a miss. A hit
    /// records a use for the persistent LRU bound.
    public func loadCoverData(forKey key: String) -> Data? {
        let url = coverURL(forKey: key)
        guard let data = try? Data(contentsOf: url) else { return nil }
        noteUse(ofEntryFile: url.lastPathComponent, evicting: false)
        return data
    }

    /// Whether a cover file exists for `key`, without recording a use. For
    /// `ArtworkBatchService`'s track-map pruning, which must not itself
    /// refresh the recency of every mapped cover.
    func coverFileExists(forKey key: String) -> Bool {
        FileManager.default.fileExists(atPath: coverURL(forKey: key).path)
    }

    /// Validate and cache original cover bytes.
    ///
    /// The image is decoded through the same `DenPodCoverWriter.coverData` the
    /// device pipeline uses, so invalid bytes are refused *before* they become a
    /// cache entry. The returned RGB565 pair is what the screens read; the file
    /// on disk is the caller's original bytes, for rendering again later.
    @discardableResult
    public func saveCoverData(_ data: Data, forKey key: String) throws
        -> DenPodCoverImages {
        guard let images = DenPodCoverWriter.coverData(from: data) else {
            throw EditorialCacheError.notAnImage
        }
        try writeAtomically(data, to: coverURL(forKey: key))
        return images
    }

    /// Download one cover, validate it, cache the original bytes and return the
    /// two device sizes.
    ///
    /// The response must be non-empty and 2xx and the body must decode as an
    /// image. Nothing is written until all three hold, so a failed download
    /// cannot replace a working cache entry with a truncated file.
    public func fetchAndCacheCover(
        from url: URL,
        forKey key: String,
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) async throws -> DenPodCoverImages {
        let (data, response) = try await transport.data(for: URLRequest(url: url))
        guard (200..<300).contains(response.statusCode) else {
            throw EditorialCacheError.httpStatus(response.statusCode)
        }
        guard !data.isEmpty else {
            throw EditorialCacheError.emptyResponse
        }
        guard let images = DenPodCoverWriter.coverData(from: data) else {
            throw EditorialCacheError.notAnImage
        }
        try writeAtomically(data, to: coverURL(forKey: key))
        return images
    }

    // MARK: - the files

    private func editorialURL(forKey key: String) -> URL {
        baseURL.appendingPathComponent("editorial-\(stem(forKey: key)).txt",
                                       isDirectory: false)
    }

    private func coverURL(forKey key: String) -> URL {
        baseURL.appendingPathComponent("cover-\(stem(forKey: key)).img",
                                       isDirectory: false)
    }

    /// SHA-256 over the normalised key, lowercase hex. A key never becomes a
    /// path component itself, so `"../../etc/passwd"` and a title containing `/`
    /// are both just bytes to hash.
    private func stem(forKey key: String) -> String {
        let normalised = key.trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
        let digest = SHA256.hash(data: Data(normalised.utf8))
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    private func writeAtomically(_ data: Data, to url: URL) throws {
        do {
            try FileManager.default.createDirectory(at: baseURL,
                                                    withIntermediateDirectories: true)
            try data.write(to: url, options: .atomic)
        } catch {
            throw EditorialCacheError.writeFailed(error.localizedDescription)
        }
        // A write is a use, and it is the growth vector: the persistent
        // bound is enforced after every successful write.
        noteUse(ofEntryFile: url.lastPathComponent, evicting: true)
    }

    // MARK: - the persistent bound

    private var indexURL: URL {
        baseURL.appendingPathComponent(Self.indexFileName, isDirectory: false)
    }

    /// Entry files are `editorial-*.txt` and `cover-*.img`. The index and
    /// the artwork track map are metadata and never count toward the bound.
    private func isEntryFile(_ fileName: String) -> Bool {
        (fileName.hasPrefix("editorial-") && fileName.hasSuffix(".txt"))
            || (fileName.hasPrefix("cover-") && fileName.hasSuffix(".img"))
    }

    /// The persisted index, or a fresh one when it is missing or corrupt: a
    /// lost index only resets recency, and the bound is still enforced by
    /// counting the files themselves.
    private func loadIndex() -> CacheIndex {
        guard let data = try? Data(contentsOf: indexURL),
              let index = try? JSONDecoder().decode(CacheIndex.self, from: data) else {
            return CacheIndex()
        }
        return index
    }

    /// Best-effort: the cache is disposable, so an index that cannot be
    /// written costs recency precision, never an entry.
    private func saveIndex(_ index: CacheIndex) {
        guard let data = try? JSONEncoder().encode(index) else { return }
        try? FileManager.default.createDirectory(at: baseURL,
                                                 withIntermediateDirectories: true)
        try? data.write(to: indexURL, options: .atomic)
    }

    /// Record a use of one entry file on the persisted logical clock, and —
    /// on the write path — evict past the bound.
    private func noteUse(ofEntryFile fileName: String, evicting: Bool) {
        Self.indexLock.lock()
        defer { Self.indexLock.unlock() }
        var index = loadIndex()
        index.counter += 1
        index.lastUsedByFile[fileName] = index.counter
        if evicting {
            evictBeyondBound(&index)
        }
        saveIndex(index)
    }

    /// Delete the least-recently-used entry files until at most
    /// `maxPersistentEntries` remain. Deterministic: ascending logical
    /// clock, ties by file name; files with no recorded use count as
    /// oldest. Index entries for files that no longer exist are forgotten.
    private func evictBeyondBound(_ index: inout CacheIndex) {
        let manager = FileManager.default
        guard let names = try? manager.contentsOfDirectory(atPath: baseURL.path) else {
            return
        }
        let entryNames = names.filter { isEntryFile($0) }
        let existing = Set(entryNames)
        index.lastUsedByFile = index.lastUsedByFile.filter {
            existing.contains($0.key)
        }
        guard entryNames.count > Self.maxPersistentEntries else { return }
        let byAge = entryNames.sorted { lhs, rhs in
            let left = index.lastUsedByFile[lhs] ?? 0
            let right = index.lastUsedByFile[rhs] ?? 0
            if left != right { return left < right }
            return lhs < rhs
        }
        var remaining = entryNames.count
        for victim in byAge {
            guard remaining > Self.maxPersistentEntries else { break }
            try? manager.removeItem(
                at: baseURL.appendingPathComponent(victim, isDirectory: false))
            index.lastUsedByFile.removeValue(forKey: victim)
            remaining -= 1
        }
    }
}
