// DenPod companion — the device's library, as browsable rows and removal
// requests.
//
// `DeviceSnapshot` is the sync arithmetic's view of the volume: hashes, paths,
// sizes and kinds, with the lyric sidecars kept in their own list. The UI needs a
// small, pure projection of that same snapshot — a filename and title fallback to
// draw, deterministic sections to group by, and a removal request that feeds
// `SyncPlanner.plan`'s selective-removal parameters without switching the whole
// sync into mirror mode.
//
// Nothing here touches the disk, AppKit or AVFoundation: these are value
// transforms over the snapshot the app already holds, so they are testable
// without a window or a device.

import Foundation

public enum DeviceLibrarySupport {

    // MARK: - browsable entries

    /// One row of the device's library.
    ///
    /// The device index carries paths, not tags, so the display title is the
    /// filename's stem and falls back to the whole filename when there is no
    /// extension. The path and `sourceHash` are carried untouched so the row can
    /// speak to the planner and executor without a second lookup.
    public struct BrowsableEntry: Hashable, Sendable, Identifiable {
        public let path: String
        public let sourceHash: ContentHash
        public let kind: LibraryKind
        public let bytes: UInt64
        public let displayFilename: String
        public let displayTitle: String
        public let folderPath: String
        public let fileExtension: String
        public let hasLyrics: Bool

        /// Stable, unique row identity under §9.4's volume fold.
        /// `browsableEntries` collapses case and Unicode composition variants
        /// onto one deterministic row before rows are returned, so this id is
        /// unique across the rows a snapshot produces.
        public var id: String { SyncPlanner.foldedDevicePath(path) }

        public init(path: String, sourceHash: ContentHash, kind: LibraryKind,
                    bytes: UInt64, displayFilename: String,
                    displayTitle: String, folderPath: String,
                    fileExtension: String, hasLyrics: Bool) {
            self.path = path
            self.sourceHash = sourceHash
            self.kind = kind
            self.bytes = bytes
            self.displayFilename = displayFilename
            self.displayTitle = displayTitle
            self.folderPath = folderPath
            self.fileExtension = fileExtension
            self.hasLyrics = hasLyrics
        }

        /// The filename to show: the last non-empty path component.
        public static func displayFilename(forPath path: String) -> String {
            let components = path.split(separator: "/",
                                        omittingEmptySubsequences: true)
            return components.last.map(String.init) ?? path
        }

        /// The title fallback: the filename without its final extension, or
        /// the whole filename when it has none (or only a leading-dot name).
        public static func displayTitle(forPath path: String) -> String {
            let filename = displayFilename(forPath: path)
            guard let dot = filename.lastIndex(of: "."),
                  dot != filename.startIndex else {
                return filename.isEmpty ? path : filename
            }
            let stem = String(filename[..<dot])
            return stem.isEmpty ? filename : stem
        }

        /// The directory path inside the volume, without a trailing slash;
        /// empty for a file at the volume's root.
        public static func folderPath(forPath path: String) -> String {
            let components = path.split(separator: "/",
                                        omittingEmptySubsequences: true)
            guard components.count > 1 else { return "" }
            return components.dropLast().joined(separator: "/")
        }
    }

    /// Map a snapshot's audio entries to sorted, folded-unique browsable rows.
    ///
    /// A lyric sidecar is never a row of its own: it is reported as
    /// `hasLyrics` on the track whose derived `.lrc` path it matches. The
    /// volume (§9.4) folds case and Unicode composition, so entries whose paths
    /// fold to one HFS+ path are one row: the deterministic first path wins
    /// (raw UTF-8 path-byte order, independent of input order), which keeps
    /// `BrowsableEntry.id` unique for row identity and matches the volume's
    /// lookup semantics. The result is sorted by path so two calls over the
    /// same snapshot draw the same list.
    public static func browsableEntries(from snapshot: DeviceSnapshot)
        -> [BrowsableEntry]
    {
        browsableEntries(from: snapshot.entries,
                         lyricsEntries: snapshot.lyricsEntries)
    }

    /// Map device entries to sorted, folded-unique browsable rows, using the
    /// sidecar paths to answer `hasLyrics`.
    public static func browsableEntries(
        from entries: [DeviceEntry],
        lyricsEntries: [LyricsDeviceEntry] = []) -> [BrowsableEntry]
    {
        let lyricFolds = Set(lyricsEntries.map {
            SyncPlanner.foldedDevicePath($0.path)
        })

        let sortedEntries = entries.sorted {
            deterministicOrderPrecedes($0, $1)
        }
        var seenFolds: Set<String> = []
        seenFolds.reserveCapacity(sortedEntries.count)
        var rows: [BrowsableEntry] = []
        rows.reserveCapacity(sortedEntries.count)

        for entry in sortedEntries {
            let fold = SyncPlanner.foldedDevicePath(entry.path)
            guard seenFolds.insert(fold).inserted else { continue }
            let filename = BrowsableEntry.displayFilename(forPath: entry.path)
            let title = BrowsableEntry.displayTitle(forPath: entry.path)
            let folder = BrowsableEntry.folderPath(forPath: entry.path)
            let fileExtension = extensionOf(filename)
            let sidecar = DenPodLyrics.devicePath(forTrackPath: entry.path)
            rows.append(BrowsableEntry(
                path: entry.path,
                sourceHash: entry.sourceHash,
                kind: entry.kind,
                bytes: entry.bytes,
                displayFilename: filename,
                displayTitle: title,
                folderPath: folder,
                fileExtension: fileExtension,
                hasLyrics: lyricFolds.contains(
                    SyncPlanner.foldedDevicePath(sidecar))))
        }
        return rows
    }

    /// Strict total order used to pick one deterministic winner among entries
    /// that fold to one path. Raw UTF-8 bytes first so canonically equivalent
    /// spellings have a stable order even though Swift's `String ==` folds
    /// them; exact-path ties use hash, bytes and kind.
    private static func deterministicOrderPrecedes(_ lhs: DeviceEntry,
                                                   _ rhs: DeviceEntry) -> Bool {
        if lhs.path.utf8.lexicographicallyPrecedes(rhs.path.utf8) { return true }
        if rhs.path.utf8.lexicographicallyPrecedes(lhs.path.utf8) { return false }
        if lhs.sourceHash.hex != rhs.sourceHash.hex {
            return lhs.sourceHash.hex < rhs.sourceHash.hex
        }
        if lhs.bytes != rhs.bytes { return lhs.bytes < rhs.bytes }
        return lhs.kind.rawValue < rhs.kind.rawValue
    }

    private static func extensionOf(_ filename: String) -> String {
        guard let dot = filename.lastIndex(of: "."),
              dot != filename.startIndex else { return "" }
        let ext = String(filename[filename.index(after: dot)...])
        return ext.lowercased()
    }

    // MARK: - groupings

    /// One kind's rows, in §7.6's order.
    public struct Section: Hashable, Sendable, Identifiable {
        public let kind: LibraryKind
        public let entries: [BrowsableEntry]
        public let bytes: UInt64

        public var id: String { kind.rawValue }
        public var count: Int { entries.count }

        public init(kind: LibraryKind, entries: [BrowsableEntry],
                    bytes: UInt64) {
            self.kind = kind
            self.entries = entries
            self.bytes = bytes
        }
    }

    /// Group rows by §7.6's kind, in design order, omitting empty kinds.
    public static func sections(from entries: [BrowsableEntry]) -> [Section] {
        LibraryKind.designOrder.compactMap { kind in
            let matching = entries.filter { $0.kind == kind }
            guard !matching.isEmpty else { return nil }
            return Section(kind: kind, entries: matching,
                           bytes: matching.reduce(0) { $0 + $1.bytes })
        }
    }

    public static func sections(from snapshot: DeviceSnapshot) -> [Section] {
        sections(from: browsableEntries(from: snapshot))
    }

    /// Rows grouped by their folder inside the volume, sorted by folder path.
    public struct FolderGroup: Hashable, Sendable, Identifiable {
        public let folderPath: String
        public let entries: [BrowsableEntry]
        public let bytes: UInt64

        public var id: String { SyncPlanner.foldedDevicePath(folderPath) }
        public var title: String { folderPath.isEmpty ? "/" : folderPath }

        public init(folderPath: String, entries: [BrowsableEntry],
                    bytes: UInt64) {
            self.folderPath = folderPath
            self.entries = entries
            self.bytes = bytes
        }
    }

    public static func folderGroups(from entries: [BrowsableEntry])
        -> [FolderGroup]
    {
        var byFolder: [String: [BrowsableEntry]] = [:]
        for entry in entries {
            byFolder[entry.folderPath, default: []].append(entry)
        }
        return byFolder.keys.sorted().map { folder in
            let matching = (byFolder[folder] ?? [])
                .sorted { $0.path < $1.path }
            return FolderGroup(
                folderPath: folder, entries: matching,
                bytes: matching.reduce(0) { $0 + $1.bytes })
        }
    }

    public static func folderGroups(from snapshot: DeviceSnapshot)
        -> [FolderGroup]
    {
        folderGroups(from: browsableEntries(from: snapshot))
    }

    // MARK: - removal requests

    /// The planner parameters a UI selection produces.
    ///
    /// `paths` feeds `SyncPlanner.plan(removeDevicePaths:)` and `hashes` feeds
    /// `removeDeviceHashes:`. Entry selections use paths so one selected row
    /// removes exactly that device file and its matching sidecar; callers that
    /// select by content identity use hashes.
    public struct RemovalRequest: Equatable, Sendable {
        public let paths: Set<String>
        public let hashes: Set<ContentHash>

        public init(paths: Set<String> = [],
                    hashes: Set<ContentHash> = []) {
            self.paths = paths
            self.hashes = hashes
        }

        public var isEmpty: Bool { paths.isEmpty && hashes.isEmpty }
    }

    /// A removal request for selected browsable rows: exact snapshot paths,
    /// which the planner folds case- and Unicode-insensitively and expands to
    /// matching lyric sidecars.
    public static func removalRequest(for selection: [BrowsableEntry])
        -> RemovalRequest
    {
        RemovalRequest(paths: Set(selection.map(\.path)))
    }

    public static func removalRequest(for selection: Set<BrowsableEntry>)
        -> RemovalRequest
    {
        removalRequest(for: selection.sorted { $0.path < $1.path })
    }

    /// A path-based request directly, for callers holding row ids or paths.
    public static func removalRequest(forPaths paths: Set<String>)
        -> RemovalRequest
    {
        RemovalRequest(paths: paths)
    }

    /// A hash-based request directly: every device entry whose `sourceHash`
    /// is in `hashes` is selected, including duplicate entries.
    public static func removalRequest(forHashes hashes: Set<ContentHash>)
        -> RemovalRequest
    {
        RemovalRequest(hashes: hashes)
    }

    /// Normalise UI-selected paths against a snapshot: case and Unicode
    /// composition folds like §9.4's volume, unmatched selections are dropped,
    /// and the result carries the snapshot's own spellings.
    public static func removalRequest(selectedPaths: Set<String>,
                                      in snapshot: DeviceSnapshot)
        -> RemovalRequest
    {
        let folded = Set(selectedPaths.map(SyncPlanner.foldedDevicePath))
        let matched = snapshot.entries.filter {
            folded.contains(SyncPlanner.foldedDevicePath($0.path))
        }
        return RemovalRequest(paths: Set(matched.map(\.path)))
    }

    /// Normalise UI-selected content hashes against a snapshot, keeping only
    /// hashes the device actually holds.
    public static func removalRequest(selectedHashes: Set<ContentHash>,
                                      in snapshot: DeviceSnapshot)
        -> RemovalRequest
    {
        let present = Set(snapshot.entries.map(\.sourceHash))
        return RemovalRequest(hashes: selectedHashes.intersection(present))
    }
}
