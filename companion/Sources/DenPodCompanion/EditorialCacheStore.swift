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
    /// the network next.
    public func loadEditorial(key: String) -> String? {
        guard let data = try? Data(contentsOf: editorialURL(forKey: key)) else {
            return nil
        }
        return String(data: data, encoding: .utf8)
    }

    /// Replace the editorial text for `key`. The write is atomic so a reader
    /// never sees half a paragraph.
    public func saveEditorial(_ text: String, forKey key: String) throws {
        try writeAtomically(Data(text.utf8), to: editorialURL(forKey: key))
    }

    // MARK: - covers

    /// The original image bytes cached for `key`, or nil on a miss.
    public func loadCoverData(forKey key: String) -> Data? {
        try? Data(contentsOf: coverURL(forKey: key))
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
    }
}
