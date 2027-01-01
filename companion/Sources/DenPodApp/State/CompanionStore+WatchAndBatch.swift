// DenPod companion — CompanionStore extension: the Watch Folder and the
// batch Sonic DNA analyzer, wired to the window's state.
//
// Both features honour §7.4's line — "anything automatic that changes the
// device without a person pressing something" is refused — in the same way:
//
//   * The watch folder only ever monitors a user-chosen Mac folder and
//     fills an inbox. Importing stages tracks in the Mac library; getting
//     them onto the iPod remains the person's explicit sync. The automatic
//     mode is an opt-in the person turns on (and can turn off), persisted in
//     `WatchFolderConfig`, and it never writes to the device.
//   * The batch analyzer runs only from an explicit press, reports progress
//     through the store, and pauses/resumes/cancels on the person's word.
//
// All observed state lives in `CompanionStore.swift` (the @Observable macro
// only tracks the class body); this file holds the actions.

import Foundation
import DenPodCompanion

extension CompanionStore {

    // MARK: - Watch Folder

    /// The directory the watch-folder config and snapshot stores live in.
    /// Under XCTest this redirects into the per-test temporary root so a
    /// suite never reads or writes the person's real configuration.
    private var watchFolderBaseURL: URL {
        if let testRoot = testRootToCleanUp {
            return testRoot.appendingPathComponent("WatchFolder", isDirectory: true)
        }
        return WatchFolderConfigStore.defaultBaseURL()
    }

    /// The monitor for the configured folder, created lazily and recreated
    /// when the folder changes. The monitor owns the dispatch sources; the
    /// store only owns the monitor.
    private func monitorForWatchFolder(config: WatchFolderConfig) -> LibraryWatchFolderMonitor {
        let path = config.folderPath
        if let existing = watchFolderMonitor, watchFolderMonitorPath == path {
            return existing
        }
        watchFolderMonitor?.stopWatching()
        let base = watchFolderBaseURL
        let monitor = LibraryWatchFolderMonitor(
            rootURL: URL(fileURLWithPath: path, isDirectory: true),
            configStore: WatchFolderConfigStore(baseURL: base),
            snapshotStore: WatchFolderSnapshotStore(baseURL: base))
        watchFolderMonitor = monitor
        watchFolderMonitorPath = path
        isWatchingFolderAutomatically = false
        return monitor
    }

    /// Load the persisted watch-folder configuration and, when the person
    /// had opted into automatic watching, resume it. A corrupt config file
    /// is surfaced in `watchFolderStatus`, never silently replaced.
    public func loadWatchFolderState() async {
        let base = watchFolderBaseURL
        do {
            let config = try await Task.detached(priority: .utility) {
                try WatchFolderConfigStore(baseURL: base).load()
            }.value
            watchFolderConfig = config
        } catch {
            watchFolderStatus = "The saved watch folder configuration could not be read: "
                + error.localizedDescription
        }
        if watchFolderConfig?.mode == .automatic {
            startAutomaticWatchIfNeeded()
        }
    }

    /// Choose the watched folder and persist the configuration. Any previous
    /// automatic watcher is stopped first; a new one starts only when the
    /// mode is `.automatic`.
    public func setWatchFolder(_ folder: URL, mode: WatchFolderMode? = nil) async {
        stopAutomaticWatch()
        let resolvedMode = mode ?? watchFolderConfig?.mode ?? .manual
        let config = WatchFolderConfig(
            folderPath: folder.standardizedFileURL.path,
            mode: resolvedMode,
            autoAnalyzeSonicDNA: watchFolderConfig?.autoAnalyzeSonicDNA ?? true,
            lastScanDate: watchFolderConfig?.lastScanDate)
        let base = watchFolderBaseURL
        do {
            try await Task.detached(priority: .utility) {
                try WatchFolderConfigStore(baseURL: base).save(config)
            }.value
            watchFolderConfig = config
            watchInboxURLs = []
            watchInboxSnapshot = nil
            watchRemovedPaths = []
            watchIgnoredCount = 0
            watchFolderStatus = nil
            watchFolderMonitor = nil
            watchFolderMonitorPath = nil
            if resolvedMode == .automatic {
                startAutomaticWatchIfNeeded()
            }
        } catch {
            watchFolderStatus = "The watch folder configuration could not be saved: "
                + error.localizedDescription
        }
    }

    /// Switch between manual scanning and automatic watching. Automatic
    /// watching starts only from this explicit choice (or a persisted one
    /// loaded by `loadWatchFolderState()`).
    public func setWatchFolderMode(_ mode: WatchFolderMode) async {
        guard let current = watchFolderConfig else {
            watchFolderStatus = "Choose a folder first."
            return
        }
        if mode == .manual {
            stopAutomaticWatch()
        }
        var updated = current
        updated.mode = mode
        let config = updated
        let base = watchFolderBaseURL
        do {
            try await Task.detached(priority: .utility) {
                try WatchFolderConfigStore(baseURL: base).save(config)
            }.value
            watchFolderConfig = config
            if mode == .automatic {
                startAutomaticWatchIfNeeded()
            } else {
                watchFolderStatus = nil
            }
        } catch {
            watchFolderStatus = "The watch folder configuration could not be saved: "
                + error.localizedDescription
        }
    }

    /// Scan the watched folder now (both modes). The diff is computed against
    /// the last committed snapshot, so files the person has not imported yet
    /// stay in the inbox across scans. The new snapshot is committed only by
    /// `importWatchFolderInbox()` — after the person's explicit import.
    public func scanWatchFolderNow() async {
        guard let config = watchFolderConfig, !config.folderPath.isEmpty else {
            watchFolderStatus = "Choose a folder to scan first."
            return
        }
        guard !isScanningWatchFolder, !isImportingWatchInbox else { return }
        isScanningWatchFolder = true
        defer { isScanningWatchFolder = false }
        let monitor = monitorForWatchFolder(config: config)
        do {
            let diff = try await Task.detached(priority: .utility) {
                try monitor.scanNow()
            }.value
            applyWatchDiff(diff)
            var updated = config
            updated.lastScanDate = Date()
            let scanned = updated
            watchFolderConfig = scanned
            let base = watchFolderBaseURL
            try? await Task.detached(priority: .utility) {
                try WatchFolderConfigStore(baseURL: base).save(scanned)
            }.value
        } catch {
            watchFolderStatus = "The watch folder could not be scanned: "
                + error.localizedDescription
        }
    }

    /// Apply one scan diff to the observable inbox state: the URLs, the exact
    /// snapshot that produced them, the removed paths and the ignored count.
    /// Both the manual scan and the automatic watcher funnel through here so
    /// the inbox always carries the snapshot that produced its URLs.
    private func applyWatchDiff(_ diff: WatchFolderScanDiff) {
        watchInboxURLs = (diff.added + diff.modified)
            .sorted { $0.path < $1.path }
        watchInboxSnapshot = diff.snapshot
        watchRemovedPaths = diff.removedRelativePaths
        watchIgnoredCount = diff.ignoredCount
        watchFolderStatus = diff.hasChanges
            ? "\(watchInboxURLs.count) new or changed track"
                + (watchInboxURLs.count == 1 ? "" : "s") + " found."
            : "No changes since the last scan."
    }

    /// Stage the inbox tracks into the Mac library and commit the exact
    /// snapshot that produced those URLs, so the next scan diffs against
    /// what was imported. Files that arrived mid-import are NOT in that
    /// snapshot, so a re-scan afterward still surfaces them as new.
    /// Runs only from the person's explicit press; the iPod is never written.
    public func importWatchFolderInbox() async {
        guard !watchInboxURLs.isEmpty else { return }
        guard !isImportingWatchInbox else { return }
        guard !isSyncing, !isSyncStarting else {
            watchFolderStatus = "Wait for the current sync to finish."
            return
        }
        isImportingWatchInbox = true
        defer { isImportingWatchInbox = false }

        // Capture BOTH the URLs and the exact snapshot that produced them
        // BEFORE the first await. Committing monitor.latestSnapshot here
        // would be a race: a scan that landed mid-import could have added
        // files to that snapshot that were never staged.
        let urls = watchInboxURLs
        let snapshot = watchInboxSnapshot

        let staged = await addFiles(urls: urls, kind: .music)
        guard staged > 0 else {
            watchFolderStatus = "None of the \(urls.count) track"
                + (urls.count == 1 ? "" : "s")
                + " could be staged; the inbox was kept."
            return
        }
        if let monitor = watchFolderMonitor, let snapshot {
            try? await Task.detached(priority: .utility) {
                try monitor.commitSnapshot(snapshot)
            }.value
        }
        watchInboxURLs = []
        watchInboxSnapshot = nil
        watchFolderStatus = "Imported \(staged) of \(urls.count) track"
            + (urls.count == 1 ? "" : "s")
            + " into the library. Sync to the iPod when you are ready."

        // Re-scan so anything that arrived mid-import is surfaced now,
        // rather than sitting invisible until the next manual scan.
        await scanWatchFolderNow()
    }

    /// Prune staged tracks whose Mac source file no longer exists on disk.
    /// Offered from the Watch Folder panel when a scan reports removed
    /// files, so the library does not keep pointing at dead paths.
    /// Returns the number of staged tracks removed.
    @discardableResult
    public func removeMissingFromLibrary() -> Int {
        guard !isSyncing, !isSyncStarting else {
            watchFolderStatus = "Wait for the current sync to finish."
            return 0
        }
        var removed = 0
        for hash in stagedOrder {
            guard let record = stagedRecords[hash] else { continue }
            if !FileManager.default.fileExists(atPath: record.sourceURL.path) {
                stagedRecords.removeValue(forKey: hash)
                removed += 1
            }
        }
        if removed > 0 {
            stagedOrder.removeAll { stagedRecords[$0] == nil }
            if let selected = selectedTrackID,
               !stagedRecords.keys.contains(where: { $0.hex == selected }) {
                selectedTrackID = nil
            }
            watchRemovedPaths = []
            recomputePlan()
            watchFolderStatus = "Removed \(removed) missing track"
                + (removed == 1 ? "" : "s") + " from the library."
        }
        return removed
    }

    /// Start the automatic watcher when the configuration opts in and the
    /// folder is set. The change callback replaces the inbox (idempotent:
    /// the diff is always against the last committed snapshot) and hops to
    /// the main actor before touching store state.
    private func startAutomaticWatchIfNeeded() {
        guard let config = watchFolderConfig,
              config.mode == .automatic,
              !config.folderPath.isEmpty
        else { return }
        guard !isWatchingFolderAutomatically else { return }
        let monitor = monitorForWatchFolder(config: config)
        do {
            try monitor.startWatching(debounceMs: 500) { [weak self] diff in
                Task { @MainActor in self?.handleWatchFolderChange(diff) }
            }
            isWatchingFolderAutomatically = true
            watchFolderStatus = "Watching for new music in this folder."
        } catch {
            watchFolderStatus = "Automatic watching could not start: "
                + error.localizedDescription
        }
    }

    /// One debounced automatic-watch result, applied on the main actor.
    private func handleWatchFolderChange(_ diff: WatchFolderScanDiff) {
        applyWatchDiff(diff)
    }

    /// Stop the automatic watcher, if one is running. Safe to call when
    /// nothing is watching.
    public func stopAutomaticWatch() {
        watchFolderMonitor?.stopWatching()
        isWatchingFolderAutomatically = false
    }

    // MARK: - Batch Sonic DNA

    /// The directory the batch outcome cache lives in. Under XCTest this
    /// redirects into the per-test temporary root.
    private var batchCacheBaseURL: URL {
        if let testRoot = testRootToCleanUp {
            return testRoot.appendingPathComponent("BatchLoudness", isDirectory: true)
        }
        let support = FileManager.default.urls(
            for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        return support.appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent("BatchLoudness", isDirectory: true)
    }

    /// The batch's work list: every track this session can actually read —
    /// the staged library's Mac sources first, then the mounted device's
    /// files — deduplicated by path. Hashing runs detached; unreadable files
    /// are skipped rather than failing the batch.
    private func batchItems() async -> [BatchAnalysisItem] {
        var factsByLowHash: [UInt64: (title: String, artist: String)] = [:]
        for track in lastHistoryIndexTracks where factsByLowHash[track.contentHashLow] == nil {
            factsByLowHash[track.contentHashLow] = (track.title, track.artist)
        }

        var sources: [(url: URL, title: String?, artist: String)] = []
        for track in stagedTracks {
            guard let url = stagedRecords[track.contentHash]?.sourceURL else { continue }
            let facts = factsByLowHash[track.contentHash.contentHashLow]
            sources.append((url, facts?.title, facts?.artist ?? ""))
        }
        if let mount = monitor.connectedDevice?.mountURL {
            let mountPath = mount.resolvingSymlinksInPath().path
            for entry in deviceSnapshot.entries {
                let url = mount.appendingPathComponent(entry.path)
                    .standardizedFileURL.resolvingSymlinksInPath()
                guard url.path.hasPrefix(mountPath + "/") else { continue }
                let facts = factsByLowHash[entry.sourceHash.contentHashLow]
                sources.append((url, facts?.title, facts?.artist ?? ""))
            }
        }

        return await Task.detached(priority: .utility) {
            var items: [BatchAnalysisItem] = []
            var seenPaths = Set<String>()
            for (url, title, artist) in sources {
                guard seenPaths.insert(url.path).inserted else { continue }
                guard let item = try? BatchAnalysisItem.fromFile(
                    url, title: title, artist: artist
                ) else { continue }
                items.append(item)
            }
            return items
        }.value
    }

    /// Run one batch Sonic DNA analysis over the readable library. Awaits the
    /// whole run (the main actor stays free, so pause/resume/cancel work
    /// mid-flight); progress arrives through `batchAnalysisProgress`. Profiles
    /// the batch produces are kept in the local `.dna` cache so the rest of
    /// the app — Find Similar, the waveform progress bar — sees them too.
    ///
    /// The hashing phase (building the work list) runs under
    /// `isPreparingBatchSonicDNA` with a live Cancel, so the person gets
    /// immediate feedback and an immediate way out even before the analyzer
    /// starts.
    public func startBatchSonicDNA(budget: BatchAnalysisBudget) async {
        guard !batchRunInFlight else {
            batchAnalysisStatus = "A batch analysis is already running."
            return
        }
        batchRunInFlight = true
        defer { batchRunInFlight = false }
        batchAnalysisBudget = budget

        // Hashing phase: set the flag synchronously before the first await
        // so the UI shows "Hashing library files…" and a live Cancel
        // immediately, not only once the analyzer starts.
        isPreparingBatchSonicDNA = true
        batchAnalysisStatus = "Hashing library files…"
        let preparingTask = Task { @MainActor in
            await batchItems()
        }
        batchPreparingTask = preparingTask
        let items = await preparingTask.value
        batchPreparingTask = nil
        isPreparingBatchSonicDNA = false

        if preparingTask.isCancelled {
            batchAnalysisStatus = "Batch cancelled during hashing."
            return
        }

        guard !items.isEmpty else {
            batchAnalysisStatus = "No readable audio files in the library to analyze."
            return
        }

        let cacheURL = batchCacheBaseURL
        let dnaCacheURL = sonicDNACacheDirectory
        let analyzer = BatchSonicDNAAnalyzer(
            cache: BatchLoudnessCache(baseURL: cacheURL),
            budget: budget,
            profileStore: { item in
                let lowHash = item.contentHash.contentHashLow
                let url = dnaCacheURL.appendingPathComponent(
                    String(format: "%016llx.dna", lowHash))
                guard let data = try? Data(contentsOf: url) else { return nil }
                return SonicDNA.decode(data, hash: lowHash)
            })
        batchAnalyzer = analyzer
        batchAnalysisStatus = nil
        await analyzer.setProgressHandler { [weak self] progress in
            Task { @MainActor in self?.batchAnalysisProgress = progress }
        }

        let outcomes = await analyzer.run(items: items)
        for outcome in outcomes {
            if let profile = outcome.profile {
                cacheLocalSonicDNA(profile)
            }
        }
        // Bump the generation so open Discover views refresh with the new
        // profiles immediately.
        sonicDNAGeneration &+= 1
        let progress = await analyzer.snapshot()
        batchAnalysisProgress = progress
        batchAnalysisStatus = progress.isCancelled
            ? "Batch cancelled — \(progress.completed) of \(progress.total) finished."
            : "Batch complete — \(progress.analyzed) analyzed, "
                + "\(progress.cachedHits) cached"
                + (progress.failed > 0 ? ", \(progress.failed) failed" : "") + "."
        batchAnalyzer = nil
    }

    public func pauseBatchSonicDNA() async {
        guard let analyzer = batchAnalyzer else { return }
        await analyzer.pause()
        batchAnalysisProgress = await analyzer.snapshot()
    }

    public func resumeBatchSonicDNA() async {
        guard let analyzer = batchAnalyzer else { return }
        await analyzer.resume()
        batchAnalysisProgress = await analyzer.snapshot()
    }

    public func cancelBatchSonicDNA() async {
        // Cancel during the hashing phase: cancel the preparing task and
        // update the UI immediately — the person pressed Cancel and expects
        // an immediate response, not one that waits for hashing to finish.
        if isPreparingBatchSonicDNA {
            batchPreparingTask?.cancel()
            isPreparingBatchSonicDNA = false
            batchAnalysisStatus = "Batch cancelled during hashing."
            return
        }
        guard let analyzer = batchAnalyzer else { return }
        await analyzer.cancel()
        batchAnalysisProgress = await analyzer.snapshot()
    }

    /// Retune the CPU budget. Takes effect mid-run through the analyzer's
    /// permit gate; with no batch running it simply sets the budget the next
    /// batch starts with.
    public func setBatchBudget(_ budget: BatchAnalysisBudget) async {
        batchAnalysisBudget = budget
        guard let analyzer = batchAnalyzer else { return }
        await analyzer.setBudget(budget)
    }
}
