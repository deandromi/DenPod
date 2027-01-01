// DenPod companion — the Watch Folder / New Music Inbox engine (§7.4).
//
// §7.4 refuses "anything automatic that changes the device without a person
// pressing something." The watch folder honours that line: it only ever
// monitors a user-chosen local Mac folder to discover newly added or modified
// audio files for the local Mac library inbox. The iPod device is NEVER written
// automatically — watch folder output is a diff of Mac-side files, and what
// happens next (staging, sync) is always a person's explicit action.
//
// Two modes, because "watch my folder" means different things to different
// people. `.manual` scans when the person presses the button. `.automatic`
// watches the folder with a debounce so a half-copied album is not emitted
// mid-copy — but only because the person explicitly opted in.

import Foundation

// MARK: - Watch Folder Mode

/// How the watch folder discovers new music: on demand, or continuously.
public enum WatchFolderMode: String, CaseIterable, Codable, Equatable, Sendable {
    /// "Manual scan only" — the person presses a button to scan. Default.
    case manual
    /// "Watch automatically" — the person opted into debounced detection.
    case automatic

    /// The name shown in front of a person.
    public var displayName: String {
        switch self {
        case .manual: return "Manual scan only"
        case .automatic: return "Watch automatically"
        }
    }
}

// MARK: - Watch Folder Config

/// The person's watch folder configuration, persisted as JSON.
public struct WatchFolderConfig: Codable, Equatable, Sendable {
    /// The local Mac folder being watched (or scanned).
    public var folderPath: String
    /// Manual (default) or automatic watching.
    public var mode: WatchFolderMode
    /// Whether newly discovered files should get SonicDNA analysis automatically.
    public var autoAnalyzeSonicDNA: Bool
    /// When the folder was last scanned, for display.
    public var lastScanDate: Date?

    public init(folderPath: String,
                mode: WatchFolderMode = .manual,
                autoAnalyzeSonicDNA: Bool = true,
                lastScanDate: Date? = nil) {
        self.folderPath = folderPath
        self.mode = mode
        self.autoAnalyzeSonicDNA = autoAnalyzeSonicDNA
        self.lastScanDate = lastScanDate
    }
}

// MARK: - Watch Folder Config Store

public enum WatchFolderConfigStoreError: Error, Equatable {
    case corruptFile(URL)
    case unreadableFile(URL)
}

/// The companion's persistent JSON store for the watch folder configuration.
///
/// The file lives at `~/Library/Application Support/DenPod/WatchFolder/config.json`
/// unless `baseURL` names another directory (tests always name one). Fail-closed:
/// a corrupt `config.json` is never silently replaced.
public struct WatchFolderConfigStore: Sendable {
    public static let fileName = "config.json"
    public static let directoryName = "WatchFolder"

    public let baseURL: URL

    public var configFileURL: URL {
        baseURL.appendingPathComponent(Self.fileName, isDirectory: false)
    }

    public init(baseURL: URL = WatchFolderConfigStore.defaultBaseURL()) {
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
            .appendingPathComponent(directoryName, isDirectory: true)
    }

    /// The stored configuration, or nil when no config has been saved yet.
    ///
    /// A missing file is nil; an existing file that is unreadable, zero-byte
    /// or not valid JSON throws `WatchFolderConfigStoreError` instead of
    /// reading as absent, so callers can refuse to overwrite recoverable bytes.
    public func load() throws -> WatchFolderConfig? {
        guard FileManager.default.fileExists(atPath: configFileURL.path) else {
            return nil
        }
        let data: Data
        do {
            data = try Data(contentsOf: configFileURL)
        } catch {
            throw WatchFolderConfigStoreError.unreadableFile(configFileURL)
        }
        guard !data.isEmpty else {
            throw WatchFolderConfigStoreError.corruptFile(configFileURL)
        }
        do {
            let decoder = JSONDecoder()
            decoder.dateDecodingStrategy = .iso8601
            return try decoder.decode(WatchFolderConfig.self, from: data)
        } catch {
            throw WatchFolderConfigStoreError.corruptFile(configFileURL)
        }
    }

    /// Save the configuration atomically.
    ///
    /// Throws `WatchFolderConfigStoreError.corruptFile` without writing when a
    /// file already exists but cannot be decoded, so a corrupt `config.json`
    /// is never silently replaced.
    public func save(_ config: WatchFolderConfig) throws {
        if FileManager.default.fileExists(atPath: configFileURL.path) {
            _ = try load()
        }
        try FileManager.default.createDirectory(
            at: baseURL, withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        encoder.dateEncodingStrategy = .iso8601
        let data = try encoder.encode(config)
        try data.write(to: configFileURL, options: .atomic)
    }
}

// MARK: - Watched File Fingerprint

/// A file's identity for diffing: where it is, how big it is, when it changed.
public struct WatchedFileFingerprint: Codable, Equatable, Sendable {
    /// Path relative to the watched root, `/`-separated, no leading slash.
    public let relativePath: String
    /// Size in bytes at scan time.
    public let fileSize: Int64
    /// Modification time as milliseconds since the Unix epoch.
    public let modificationEpochMs: Int64

    public init(relativePath: String, fileSize: Int64, modificationEpochMs: Int64) {
        self.relativePath = relativePath
        self.fileSize = fileSize
        self.modificationEpochMs = modificationEpochMs
    }
}

// MARK: - Watch Folder Snapshot

/// Persisted state of known files in a watched folder, so diffs survive restarts.
public struct WatchFolderSnapshot: Codable, Equatable, Sendable {
    /// The canonical path of the watched root this snapshot was taken from.
    public let folderPath: String
    /// Every supported audio file found, sorted by `relativePath`.
    public let fingerprints: [WatchedFileFingerprint]
    /// When this snapshot was captured.
    public let capturedAt: Date

    public init(folderPath: String,
                fingerprints: [WatchedFileFingerprint],
                capturedAt: Date = Date()) {
        self.folderPath = folderPath
        self.fingerprints = fingerprints
        self.capturedAt = capturedAt
    }
}

// MARK: - Watch Folder Snapshot Store

/// The companion's persistent JSON store for watch folder snapshots.
///
/// The file lives beside `config.json` under `DenPod/WatchFolder/`. Same
/// fail-closed contract as `WatchFolderConfigStore`.
public struct WatchFolderSnapshotStore: Sendable {
    public static let fileName = "snapshot.json"
    public static let directoryName = "WatchFolder"

    public let baseURL: URL

    public var snapshotFileURL: URL {
        baseURL.appendingPathComponent(Self.fileName, isDirectory: false)
    }

    public init(baseURL: URL = WatchFolderSnapshotStore.defaultBaseURL()) {
        self.baseURL = baseURL
    }

    public static func defaultBaseURL() -> URL {
        WatchFolderConfigStore.defaultBaseURL()
    }

    /// The stored snapshot, or nil when none has been saved yet. Throws on
    /// corrupt or unreadable files rather than reading as absent.
    public func load() throws -> WatchFolderSnapshot? {
        guard FileManager.default.fileExists(atPath: snapshotFileURL.path) else {
            return nil
        }
        let data: Data
        do {
            data = try Data(contentsOf: snapshotFileURL)
        } catch {
            throw WatchFolderConfigStoreError.unreadableFile(snapshotFileURL)
        }
        guard !data.isEmpty else {
            throw WatchFolderConfigStoreError.corruptFile(snapshotFileURL)
        }
        do {
            let decoder = JSONDecoder()
            decoder.dateDecodingStrategy = .iso8601
            return try decoder.decode(WatchFolderSnapshot.self, from: data)
        } catch {
            throw WatchFolderConfigStoreError.corruptFile(snapshotFileURL)
        }
    }

    /// Save the snapshot atomically. Fail-closed on a corrupt existing file.
    public func save(_ snapshot: WatchFolderSnapshot) throws {
        if FileManager.default.fileExists(atPath: snapshotFileURL.path) {
            _ = try load()
        }
        try FileManager.default.createDirectory(
            at: baseURL, withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        encoder.dateEncodingStrategy = .iso8601
        let data = try encoder.encode(snapshot)
        try data.write(to: snapshotFileURL, options: .atomic)
    }
}

// MARK: - Watch Folder Scan Diff

/// The result of comparing a fresh scan against the previous snapshot.
public struct WatchFolderScanDiff: Equatable, Sendable {
    /// Files present now that were not in the previous snapshot.
    public let added: [URL]
    /// Files present in both but with a different size or modification time.
    public let modified: [URL]
    /// Relative paths present in the previous snapshot but no longer on disk.
    public let removedRelativePaths: [String]
    /// Non-audio, hidden, or symlink-escaping entries skipped during enumeration.
    public let ignoredCount: Int
    /// Supported audio files found during this scan.
    public let scannedCount: Int
    /// The exact snapshot this diff was computed from. Committing this
    /// snapshot after importing `added + modified` marks exactly those files
    /// as seen — files that arrive mid-import are NOT in this snapshot, so
    /// the next scan still reports them as new.
    public let snapshot: WatchFolderSnapshot

    public init(added: [URL], modified: [URL], removedRelativePaths: [String],
                ignoredCount: Int, scannedCount: Int,
                snapshot: WatchFolderSnapshot) {
        self.added = added
        self.modified = modified
        self.removedRelativePaths = removedRelativePaths
        self.ignoredCount = ignoredCount
        self.scannedCount = scannedCount
        self.snapshot = snapshot
    }

    /// Whether anything changed since the previous snapshot.
    public var hasChanges: Bool {
        !added.isEmpty || !modified.isEmpty || !removedRelativePaths.isEmpty
    }
}

// MARK: - Watch Folder Scanner

public enum WatchFolderScannerError: Error, Equatable {
    case cannotEnumerate(URL)
    case rootIsNotDirectory(URL)
}

/// Recursively enumerates a watched folder and computes a deterministic diff.
///
/// The scanner skips hidden/dot files, refuses symlinks whose resolved target
/// escapes the watched root (canonical `resolvingSymlinksInPath()` containment
/// check), and filters to the supported DenPod audio extensions.
public struct WatchFolderScanner: Sendable {
    /// Supported DenPod audio extensions for the watch folder inbox.
    /// Matches `CompanionStore.audioFileExtensions` exactly so the watch
    /// folder and the importer agree on what counts as audio.
    public static let supportedAudioExtensions: Set<String> = [
        "flac", "alac", "m4a", "m4b", "mp4", "aac", "wav", "wave",
        "aif", "aiff", "aifc", "mp3", "ogg", "oga", "opus", "wma",
        "ape", "dsf", "dff",
    ]

    /// The folder to scan, as given by the caller.
    public let rootURL: URL

    public init(rootURL: URL) {
        self.rootURL = rootURL
    }

    /// The outcome of one scan: the new snapshot and the diff against the old.
    public struct ScanOutcome: Sendable {
        public let snapshot: WatchFolderSnapshot
        public let diff: WatchFolderScanDiff
    }

    /// Scan the folder and compute a diff against `previousSnapshot`.
    ///
    /// The returned snapshot is sorted by `relativePath` for determinism, so
    /// two scans of an unchanged folder produce equal snapshots.
    public func scan(previousSnapshot: WatchFolderSnapshot?) throws -> ScanOutcome {
        let canonicalRoot = rootURL.resolvingSymlinksInPath().standardizedFileURL
        let rootPath = canonicalRoot.path

        var isDirectory: ObjCBool = false
        guard FileManager.default.fileExists(atPath: rootPath,
                                             isDirectory: &isDirectory),
              isDirectory.boolValue else {
            throw WatchFolderScannerError.rootIsNotDirectory(canonicalRoot)
        }

        let keys: [URLResourceKey] = [
            .isRegularFileKey, .isSymbolicLinkKey, .isDirectoryKey,
            .fileSizeKey, .contentModificationDateKey,
        ]

        // No `.skipsHiddenFiles` here: hidden and dot-files are skipped
        // explicitly below so they are counted in `ignoredCount` rather than
        // silently dropped by the enumerator.
        guard let enumerator = FileManager.default.enumerator(
            at: canonicalRoot,
            includingPropertiesForKeys: keys,
            options: []
        ) else {
            throw WatchFolderScannerError.cannotEnumerate(canonicalRoot)
        }

        var fingerprints: [WatchedFileFingerprint] = []
        var ignoredCount = 0

        for case let entryURL as URL in enumerator {
            let values = try? entryURL.resourceValues(forKeys: Set(keys))

            // Skip hidden/dot files and their descendants.
            if entryURL.lastPathComponent.hasPrefix(".") {
                if values?.isDirectory == true { enumerator.skipDescendants() }
                ignoredCount += 1
                continue
            }

            // Resolve symlinks and refuse any whose target escapes the root.
            var effectiveURL = entryURL
            if values?.isSymbolicLink == true {
                let resolved = entryURL.resolvingSymlinksInPath().standardizedFileURL
                let resolvedPath = resolved.path
                guard resolvedPath == rootPath
                        || resolvedPath.hasPrefix(rootPath + "/") else {
                    // The symlink points outside the watched root. Refuse it
                    // and do not descend into it.
                    if values?.isDirectory == true { enumerator.skipDescendants() }
                    ignoredCount += 1
                    continue
                }
                effectiveURL = resolved
            }

            // Directories are descended into by the enumerator; they are not
            // themselves fingerprints.
            let effectiveValues = effectiveURL == entryURL
                ? values
                : (try? effectiveURL.resourceValues(forKeys: Set(keys)))
            if effectiveValues?.isDirectory == true { continue }

            guard effectiveValues?.isRegularFile == true else {
                ignoredCount += 1
                continue
            }

            // Filter to supported audio extensions.
            let ext = effectiveURL.pathExtension.lowercased()
            guard Self.supportedAudioExtensions.contains(ext) else {
                ignoredCount += 1
                continue
            }

            // Relative path uses the discovered entry's path, not the resolved
            // target's, so a symlink inside the root keeps its own identity.
            let entryPath = entryURL.standardizedFileURL.path
            let relativePath = String(entryPath.dropFirst(rootPath.count + 1))
            let fileSize = Int64(effectiveValues?.fileSize ?? 0)
            let modDate = effectiveValues?.contentModificationDate ?? .distantPast
            let modEpochMs = Int64(modDate.timeIntervalSince1970 * 1000)

            fingerprints.append(WatchedFileFingerprint(
                relativePath: relativePath,
                fileSize: fileSize,
                modificationEpochMs: modEpochMs
            ))
        }

        // Sort for determinism: two scans of an unchanged folder must produce
        // equal snapshots.
        fingerprints.sort { $0.relativePath < $1.relativePath }

        let snapshot = WatchFolderSnapshot(
            folderPath: rootPath,
            fingerprints: fingerprints,
            capturedAt: Date()
        )

        let diff = computeDiff(current: snapshot,
                               previous: previousSnapshot,
                               rootURL: canonicalRoot,
                               ignoredCount: ignoredCount)
        return ScanOutcome(snapshot: snapshot, diff: diff)
    }

    /// Diff the current snapshot against the previous one.
    ///
    /// On the first scan (nil previous), every file is `added`. Otherwise:
    /// `added` is new paths, `modified` is paths whose size or mtime changed,
    /// and `removedRelativePaths` is paths that disappeared.
    private func computeDiff(current: WatchFolderSnapshot,
                             previous: WatchFolderSnapshot?,
                             rootURL: URL,
                             ignoredCount: Int) -> WatchFolderScanDiff {
        guard let previous else {
            let added = current.fingerprints.map { fp in
                rootURL.appendingPathComponent(fp.relativePath)
            }
            return WatchFolderScanDiff(
                added: added,
                modified: [],
                removedRelativePaths: [],
                ignoredCount: ignoredCount,
                scannedCount: current.fingerprints.count,
                snapshot: current
            )
        }

        let previousByPath = Dictionary(
            uniqueKeysWithValues: previous.fingerprints.map { ($0.relativePath, $0) })
        let currentPaths = Set(current.fingerprints.map { $0.relativePath })

        var added: [URL] = []
        var modified: [URL] = []
        var removed: [String] = []

        for fp in current.fingerprints {
            let url = rootURL.appendingPathComponent(fp.relativePath)
            if let prev = previousByPath[fp.relativePath] {
                if prev.fileSize != fp.fileSize
                    || prev.modificationEpochMs != fp.modificationEpochMs {
                    modified.append(url)
                }
            } else {
                added.append(url)
            }
        }

        for fp in previous.fingerprints {
            if !currentPaths.contains(fp.relativePath) {
                removed.append(fp.relativePath)
            }
        }

        added.sort { $0.path < $1.path }
        modified.sort { $0.path < $1.path }
        removed.sort()

        return WatchFolderScanDiff(
            added: added,
            modified: modified,
            removedRelativePaths: removed,
            ignoredCount: ignoredCount,
            scannedCount: current.fingerprints.count,
            snapshot: current
        )
    }
}

// MARK: - Library Watch Folder Monitor

public enum WatchFolderMonitorError: Error, Equatable {
    case notInAutomaticMode
    case cannotWatch(URL)
    case alreadyWatching
}

/// Monitors a watched folder in manual or automatic mode.
///
/// In `.manual` mode, `scanNow()` is the only way to discover changes — the
/// person presses the button. In `.automatic` mode, `startWatching` opens
/// `DispatchSource.makeFileSystemObjectSource` descriptors on the root and
/// every discovered subdirectory, debounces rapid events so a half-copied
/// album is not emitted mid-copy, and refreshes the watched set when new
/// album folders appear. `stopWatching()` and `deinit` cancel every source
/// and close every descriptor.
///
/// This class never writes to the iPod device. §7.4: the device is written
/// only by a person's explicit sync action.
public final class LibraryWatchFolderMonitor: @unchecked Sendable {
    private let scanner: WatchFolderScanner
    private let configStore: WatchFolderConfigStore
    private let snapshotStore: WatchFolderSnapshotStore

    private let lock = NSLock()
    private var watchSources: [DispatchSourceFileSystemObject] = []
    private var watchedPaths: Set<String> = []
    private var debounceWorkItem: DispatchWorkItem?
    private var onChangeCallback: (@Sendable (WatchFolderScanDiff) -> Void)?
    private var debounceMs: Int = 500
    private var watching = false

    /// The snapshot produced by the most recent `scanNow()`, if any. The
    /// caller passes this to `commitSnapshot(_:)` after reviewing the diff.
    public private(set) var latestSnapshot: WatchFolderSnapshot?

    public init(rootURL: URL,
                configStore: WatchFolderConfigStore,
                snapshotStore: WatchFolderSnapshotStore) {
        self.scanner = WatchFolderScanner(rootURL: rootURL)
        self.configStore = configStore
        self.snapshotStore = snapshotStore
    }

    deinit {
        stopWatching()
    }

    // MARK: - Manual and automatic scanning

    /// Scan the watched folder now and return the diff against the last
    /// committed snapshot. Works in both `.manual` and `.automatic` modes.
    ///
    /// The new snapshot is stored in `latestSnapshot`; the caller reviews the
    /// diff and then calls `commitSnapshot(_:)` to persist it.
    public func scanNow() throws -> WatchFolderScanDiff {
        let previous = try snapshotStore.load()
        let outcome = try scanner.scan(previousSnapshot: previous)
        lock.lock()
        latestSnapshot = outcome.snapshot
        lock.unlock()
        return outcome.diff
    }

    /// Persist a snapshot, marking its files as seen/imported. After this,
    /// the next `scanNow()` diffs against this snapshot instead of the old one.
    public func commitSnapshot(_ snapshot: WatchFolderSnapshot) throws {
        try snapshotStore.save(snapshot)
        lock.lock()
        if latestSnapshot == snapshot {
            // Already recorded; nothing else to do.
        }
        lock.unlock()
    }

    // MARK: - Automatic watching

    /// Start watching the folder for changes. Only valid in `.automatic` mode.
    ///
    /// Opens a `DispatchSource.makeFileSystemObjectSource` on the root and
    /// every discovered subdirectory. Events are debounced by `debounceMs`
    /// milliseconds so a rapid multi-file copy produces one callback, not one
    /// per file. When the debounce fires, newly appeared subdirectories are
    /// added to the watched set before the rescan.
    ///
    /// - Throws: `WatchFolderMonitorError.notInAutomaticMode` when the stored
    ///   config is not `.automatic`, `alreadyWatching` when already started.
    public func startWatching(
        debounceMs: Int,
        onChange: @escaping @Sendable (WatchFolderScanDiff) -> Void
    ) throws {
        lock.lock()
        guard !watching else {
            lock.unlock()
            throw WatchFolderMonitorError.alreadyWatching
        }
        lock.unlock()

        let config = try configStore.load()
        guard config?.mode == .automatic else {
            throw WatchFolderMonitorError.notInAutomaticMode
        }

        lock.lock()
        defer { lock.unlock() }
        guard !watching else {
            throw WatchFolderMonitorError.alreadyWatching
        }
        self.debounceMs = debounceMs
        self.onChangeCallback = onChange
        watching = true
        do {
            try setupWatchSourcesLocked()
        } catch {
            watching = false
            onChangeCallback = nil
            throw error
        }
    }

    /// Stop watching and cancel every file descriptor.
    ///
    /// Cancels all dispatch sources (their cancel handlers close the fds),
    /// cancels any pending debounce work, and clears all watching state.
    /// Safe to call multiple times and from `deinit`.
    public func stopWatching() {
        lock.lock()
        let sources = watchSources
        let workItem = debounceWorkItem
        watchSources.removeAll()
        watchedPaths.removeAll()
        debounceWorkItem = nil
        onChangeCallback = nil
        watching = false
        lock.unlock()

        workItem?.cancel()
        for source in sources {
            source.cancel()
        }
    }

    /// Whether the monitor is currently watching for automatic changes.
    public var isWatching: Bool {
        lock.lock()
        defer { lock.unlock() }
        return watching
    }

    // MARK: - Watch source management (callers hold `lock`)

    /// Open watch sources on the root and every existing subdirectory.
    /// Caller must hold `lock`.
    private func setupWatchSourcesLocked() throws {
        let canonicalRoot = scanner.rootURL.resolvingSymlinksInPath()
            .standardizedFileURL
        try watchDirectoryLocked(canonicalRoot)

        guard let enumerator = FileManager.default.enumerator(
            at: canonicalRoot,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        ) else { return }

        for case let entryURL as URL in enumerator {
            if entryURL.lastPathComponent.hasPrefix(".") {
                enumerator.skipDescendants()
                continue
            }
            let values = try? entryURL.resourceValues(forKeys: [.isDirectoryKey])
            if values?.isDirectory == true {
                let resolved = entryURL.resolvingSymlinksInPath().standardizedFileURL
                let rootPath = canonicalRoot.path
                guard resolved.path == rootPath
                        || resolved.path.hasPrefix(rootPath + "/") else {
                    enumerator.skipDescendants()
                    continue
                }
                try? watchDirectoryLocked(resolved)
            }
        }
    }

    /// Open a watch source on one directory. Caller must hold `lock`.
    /// Already-watched paths are skipped.
    private func watchDirectoryLocked(_ url: URL) throws {
        let path = url.standardizedFileURL.path
        guard !watchedPaths.contains(path) else { return }

        let fd = open(path, O_EVTONLY)
        guard fd >= 0 else {
            throw WatchFolderMonitorError.cannotWatch(url)
        }

        let source = DispatchSource.makeFileSystemObjectSource(
            fileDescriptor: fd,
            eventMask: [.write, .delete, .rename, .attrib, .extend],
            queue: DispatchQueue.global(qos: .utility)
        )

        source.setEventHandler { [weak self] in
            self?.handleFileSystemEvent()
        }
        source.setCancelHandler {
            close(fd)
        }

        watchedPaths.insert(path)
        watchSources.append(source)
        source.resume()
    }

    /// Refresh the watched set: add sources for any subdirectories that
    /// appeared since watching started (new album folders).
    private func refreshWatchedSubdirectories() {
        lock.lock()
        defer { lock.unlock() }
        guard watching else { return }

        let canonicalRoot = scanner.rootURL.resolvingSymlinksInPath()
            .standardizedFileURL
        let rootPath = canonicalRoot.path

        guard let enumerator = FileManager.default.enumerator(
            at: canonicalRoot,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        ) else { return }

        for case let entryURL as URL in enumerator {
            if entryURL.lastPathComponent.hasPrefix(".") {
                enumerator.skipDescendants()
                continue
            }
            let values = try? entryURL.resourceValues(forKeys: [.isDirectoryKey])
            guard values?.isDirectory == true else { continue }
            let resolved = entryURL.resolvingSymlinksInPath().standardizedFileURL
            guard resolved.path == rootPath
                    || resolved.path.hasPrefix(rootPath + "/") else {
                enumerator.skipDescendants()
                continue
            }
            try? watchDirectoryLocked(resolved)
        }
    }

    // MARK: - Event handling

    /// Called by every watch source's event handler. Debounces: cancels any
    /// pending scan and schedules a new one after `debounceMs`.
    private func handleFileSystemEvent() {
        lock.lock()
        guard watching, let callback = onChangeCallback else {
            lock.unlock()
            return
        }
        let debounce = debounceMs
        debounceWorkItem?.cancel()
        let workItem = DispatchWorkItem { [weak self] in
            self?.performDebouncedScan(callback: callback)
        }
        debounceWorkItem = workItem
        lock.unlock()

        DispatchQueue.global(qos: .utility).asyncAfter(
            deadline: .now() + .milliseconds(debounce),
            execute: workItem
        )
    }

    /// Runs after the debounce interval: refreshes watched subdirectories,
    /// rescans, and fires the callback if anything changed.
    private func performDebouncedScan(callback: @Sendable (WatchFolderScanDiff) -> Void) {
        lock.lock()
        let stillWatching = watching
        lock.unlock()
        guard stillWatching else { return }

        refreshWatchedSubdirectories()

        do {
            let diff = try scanNow()
            if diff.hasChanges {
                callback(diff)
            }
        } catch {
            // A scan failure during automatic watching (folder unmounted,
            // permission revoked) is not reported through the change callback;
            // the next successful event will try again.
        }
    }
}
