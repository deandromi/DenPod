// DenPod companion — a pure storage breakdown of what is on the device.
//
// The input is the same `DeviceSnapshot` the sync planner receives, so the
// storage view and the sync arithmetic cannot disagree about which files exist
// or how large they are. Nothing here touches the filesystem: optional cover
// file sizes are handed in by the caller because covers are files beside the
// music (§9.10), not entries in the snapshot.
//
// Totals include both audio entries and lyric sidecars (`lyricsEntries`), each
// under its own `LibraryKind`, because a `.lrc` occupies real space on the
// volume. Totals are reported for all five `LibraryKind`s in §7.6's order,
// including zeroes, so the corner's breakdown has one shape whether the device
// is empty or full. "Largest albums" groups entries by a caller-supplied
// resolver or, by default, by the album directory inside the kind folder
// (`Music/Artist/Album/Track` → `Artist/Album`).

import Foundation

public struct StorageBreakdown: Equatable, Sendable {
    /// One file from the snapshot (an audio entry or a lyric sidecar), for
    /// the largest-files list.
    public struct FileItem: Equatable, Sendable, Identifiable {
        public let path: String
        public let bytes: UInt64
        public let kind: LibraryKind

        public var id: String { path }

        public init(path: String, bytes: UInt64, kind: LibraryKind) {
            self.path = path
            self.bytes = bytes
            self.kind = kind
        }
    }

    /// One album's total, for the largest-albums list.
    public struct AlbumTotal: Equatable, Sendable, Identifiable {
        public let album: String
        public let bytes: UInt64
        public let fileCount: Int

        public var id: String { album }

        public init(album: String, bytes: UInt64, fileCount: Int) {
            self.album = album
            self.bytes = bytes
            self.fileCount = fileCount
        }
    }

    /// One kind's total with its file count, in §7.6's order.
    public struct KindTotal: Equatable, Sendable, Identifiable {
        public let kind: LibraryKind
        public let bytes: UInt64
        public let fileCount: Int

        public var id: LibraryKind { kind }

        public init(kind: LibraryKind, bytes: UInt64, fileCount: Int) {
            self.kind = kind
            self.bytes = bytes
            self.fileCount = fileCount
        }
    }

    /// Bytes per kind for `snapshot.entries` plus `snapshot.lyricsEntries`.
    /// Every `LibraryKind` is present, with zero for kinds the device does not
    /// carry.
    public let totalsByKind: [LibraryKind: UInt64]
    /// File counts per kind (audio entries and lyric sidecars), all kinds
    /// present.
    public let fileCountsByKind: [LibraryKind: Int]
    /// Sum of all snapshot entries and lyric sidecars.
    public let entriesBytes: UInt64
    /// Sum of optional cover file sizes supplied by the caller.
    public let coverBytes: UInt64
    /// `entriesBytes + coverBytes`.
    public let totalBytes: UInt64
    /// Number of files in `snapshot.entries` plus `snapshot.lyricsEntries`.
    public let entryCount: Int
    public let coverFileCount: Int
    /// Largest entries by bytes, ties ordered by path ascending.
    public let largestFiles: [FileItem]
    /// Largest album totals by bytes, ties ordered by album name ascending.
    public let largestAlbums: [AlbumTotal]

    public var kindTotals: [KindTotal] {
        LibraryKind.designOrder.map {
            KindTotal(kind: $0,
                      bytes: totalsByKind[$0] ?? 0,
                      fileCount: fileCountsByKind[$0] ?? 0)
        }
    }

    public func bytes(for kind: LibraryKind) -> UInt64 {
        totalsByKind[kind] ?? 0
    }

    public func fileCount(for kind: LibraryKind) -> Int {
        fileCountsByKind[kind] ?? 0
    }

    /// The name root files use when no album folder can be inferred.
    public static let ungroupedAlbumName = "Ungrouped"

    /// Default album grouping from a device path: drop the file name and a
    /// leading kind folder, leaving `Artist/Album` (or just `Album` when a
    /// path has fewer components). Root-level files group as `Ungrouped`.
    public static func defaultAlbumName(for path: String) -> String {
        let parts = path.split(separator: "/", omittingEmptySubsequences: true)
            .map(String.init)
        guard let first = parts.first else { return ungroupedAlbumName }
        guard parts.count > 1 else { return ungroupedAlbumName }

        var directories = Array(parts.dropLast())
        let kindRoots = Set(LibraryKind.allCases.map(\.rawValue.capitalized))
        if let head = directories.first, kindRoots.contains(head) {
            directories.removeFirst()
        }
        if directories.isEmpty { return first }
        return directories.joined(separator: "/")
    }

    /// Compute the breakdown over `snapshot.entries` and
    /// `snapshot.lyricsEntries` plus optional cover files keyed by name/path.
    ///
    /// - Parameters:
    ///   - snapshot: The device read to summarize.
    ///   - coverFileSizes: Optional cover file name/path → size in bytes.
    ///   - topLimit: Maximum entries in `largestFiles` and `largestAlbums`;
    ///     negative values are treated as zero.
    ///   - albumResolver: Optional custom album name per entry (e.g. from index
    ///     metadata). Returning nil or whitespace falls back to
    ///     `defaultAlbumName(for:)`. Lyric sidecars reach the resolver as a
    ///     synthetic `DeviceEntry` carrying their path, hash, bytes and kind;
    ///     their folder beside the track groups them with its album by default.
    public static func compute(
        snapshot: DeviceSnapshot,
        coverFileSizes: [String: UInt64] = [:],
        topLimit: Int = 10,
        albumResolver: ((DeviceEntry) -> String?)? = nil
    ) -> StorageBreakdown {
        var totals: [LibraryKind: UInt64] = [:]
        var counts: [LibraryKind: Int] = [:]
        for kind in LibraryKind.allCases {
            totals[kind] = 0
            counts[kind] = 0
        }

        struct AlbumAccumulator {
            var bytes: UInt64 = 0
            var fileCount: Int = 0
        }
        var albumTotals: [String: AlbumAccumulator] = [:]
        var files: [FileItem] = []
        files.reserveCapacity(snapshot.entries.count
            + snapshot.lyricsEntries.count)

        var entriesBytes: UInt64 = 0
        func accumulate(path: String, bytes: UInt64, kind: LibraryKind,
                        albumName: String) {
            totals[kind, default: 0] += bytes
            counts[kind, default: 0] += 1
            entriesBytes += bytes

            var accumulator = albumTotals[albumName] ?? AlbumAccumulator()
            accumulator.bytes += bytes
            accumulator.fileCount += 1
            albumTotals[albumName] = accumulator

            files.append(FileItem(path: path, bytes: bytes, kind: kind))
        }

        for entry in snapshot.entries {
            let resolved = albumResolver?(entry)?
                .trimmingCharacters(in: .whitespacesAndNewlines)
            let albumName: String
            if let resolved, !resolved.isEmpty {
                albumName = resolved
            } else {
                albumName = defaultAlbumName(for: entry.path)
            }
            accumulate(path: entry.path, bytes: entry.bytes, kind: entry.kind,
                       albumName: albumName)
        }

        // A lyric sidecar occupies bytes and belongs to its track's kind and
        // album folder; omitting it undercounted both totals and album sizes.
        for lyric in snapshot.lyricsEntries {
            let entry = DeviceEntry(sourceHash: lyric.sourceHash,
                                    path: lyric.path,
                                    bytes: lyric.bytes,
                                    kind: lyric.kind)
            let resolved = albumResolver?(entry)?
                .trimmingCharacters(in: .whitespacesAndNewlines)
            let albumName: String
            if let resolved, !resolved.isEmpty {
                albumName = resolved
            } else {
                albumName = defaultAlbumName(for: lyric.path)
            }
            accumulate(path: lyric.path, bytes: lyric.bytes, kind: lyric.kind,
                       albumName: albumName)
        }

        let coverBytes = coverFileSizes.values.reduce(UInt64(0), +)
        let limit = max(0, topLimit)

        let sortedFiles = files.sorted {
            if $0.bytes != $1.bytes { return $0.bytes > $1.bytes }
            return $0.path < $1.path
        }
        let sortedAlbums = albumTotals.map {
            AlbumTotal(album: $0.key, bytes: $0.value.bytes,
                       fileCount: $0.value.fileCount)
        }.sorted {
            if $0.bytes != $1.bytes { return $0.bytes > $1.bytes }
            return $0.album < $1.album
        }

        return StorageBreakdown(
            totalsByKind: totals,
            fileCountsByKind: counts,
            entriesBytes: entriesBytes,
            coverBytes: coverBytes,
            totalBytes: entriesBytes + coverBytes,
            entryCount: snapshot.entries.count + snapshot.lyricsEntries.count,
            coverFileCount: coverFileSizes.count,
            largestFiles: Array(sortedFiles.prefix(limit)),
            largestAlbums: Array(sortedAlbums.prefix(limit)))
    }
}
