// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    // MARK: - computed state

    public var deviceWizardActive: Bool { isShowingFirstInstall || isShowingRepair }

    public var preparingLibrary: Bool {
        activeImports > 0 || !downloadingEpisodeIDs.isEmpty
            || isFetchingArtwork || isFetchingLyrics
    }

    public var canStartLibrarySync: Bool {
        monitor.connectedDevice != nil && isSnapshotLoaded
            && !deviceWizardActive && !preparingLibrary && !isSyncStarting && !isSyncing
            && overflowBytes == nil && !(isServiceMode && serviceModeReadOnly)
            && (pendingCount > 0 || settingsAndPlaylistsDirty || !pendingDeviceRemovalPaths.isEmpty)
    }

    /// §7.6's one count in the corner.
    public var pendingCount: Int {
        currentPlan?.pendingCount ?? 0
    }

    /// Lines the current plan refused, by name — surfaced in the sync footer
    /// and in post-sync status so a refused line is never a silent skip.
    public var planRefusals: [PlanRefusal] {
        currentPlan?.refusals ?? []
    }

    /// The refusals' sentence for a status line, or "" when there are none.
    internal static func refusalNote(for refusals: [PlanRefusal]) -> String {
        guard !refusals.isEmpty else { return "" }
        let noun = refusals.count == 1 ? "item was" : "items were"
        return " \(refusals.count) \(noun) not planned: "
            + refusals.map(\.summary).joined(separator: "; ") + "."
    }

    /// The same count, split per kind, in §7.6's order.
    public var pendingBreakdown: [(LibraryKind, Int)] {
        (currentPlan?.pendingByKind ?? []).map { ($0.kind, $0.count) }
    }

    /// §7.7's number when the plan does not fit. A plan with unknown sizes and no
    /// known overflow is not given an invented number, so this is nil there.
    public var overflowBytes: UInt64? {
        guard let plan = currentPlan,
              case let .exceeds(bytes) = plan.fit else { return nil }
        return bytes
    }

    /// The active stage while a run is in progress, or nil when idle.
    public var syncStage: SyncStage? {
        if case let .running(stage) = syncRunState { return stage }
        return nil
    }

    func beginSyncRun() {
        syncProgress = 0
        syncRunState = .preparing
    }

    /// Advance the stage and the visible progress together. Progress is
    /// monotonic for the lifetime of one run, so leaving transfers at 100%
    /// through post-transfer indexing/analysis can never show 0% again.
    func setSyncStage(_ stage: SyncStage) {
        syncRunState = .running(stage)
        let next = min(1, max(0, stage.progress))
        if next > syncProgress { syncProgress = next }
    }

    func finishSyncRun(_ state: SyncRunState) {
        syncRunState = state
        if state == .completed { syncProgress = 1 }
    }

    /// Recompute the plan from the staged library and the last device read.
    public func recomputePlan() {
        guard monitor.connectedDevice != nil else {
            currentPlan = nil
            refreshLyricsWarnings(plan: nil)
            return
        }
        let planned = SyncPlanner.plan(
            library: stagedTracks,
            device: deviceSnapshot,
            removeUnlistedDeviceEntries: false,
            convertAllToAAC320: convertAllToAAC320,
            lyricsByTrack: stagedLyricsByHash.compactMapValues(\.supply),
            removeDeviceHashes: [],
            removeDevicePaths: activePendingDeviceRemovalPaths)
        currentPlan = verified(planned)
        refreshLyricsWarnings(plan: planned)
    }

    /// The warnings a person can read, from the plan when there is one (it
    /// carries every supplied track's) and from the staged preparations when
    /// there is not — no device connected yet is no reason to hide that a
    /// sidecar was over the device's caps.
    func refreshLyricsWarnings(plan: SyncPlan?) {
        // The plan carries every supplied track's warnings. A track whose
        // lyrics prepared to nothing — no timed line to show — has no supply
        // for the planner to see, so its warning is added from the staged
        // preparation here: "nothing was sent" must be said by someone.
        var records = plan?.lyricsWarnings ?? []
        for track in stagedTracks {
            guard let preparation = stagedRecords[track.contentHash]?.lyrics else { continue }
            let path = DenPodLyrics.devicePath(forTrackPath: track.path)
            for warning in preparation.warnings
            where !records.contains(where: {
                $0.trackHash == track.contentHash && $0.warning == warning
            }) {
                records.append(LyricsWarningRecord(trackHash: track.contentHash,
                                                    lyricsPath: path,
                                                    warning: warning))
            }
        }
        lyricsWarnings = records
    }

    /// Give a removal or a rename the hash of the bytes it will actually touch.
    ///
    /// The planner identifies content by the Mac source hash (§7.7), but a reduced
    /// or converted device file has a different SHA-256, and `SyncExecutor` verifies
    /// the file it is about to move or delete against the item's hash. Until the
    /// device's index (§9.9) carries both identities, the non-transferring items
    /// are handed the device file's own measured hash; the transfer items keep the
    /// source hash the upload source answers by.
    func verified(_ plan: SyncPlan) -> SyncPlan {
        let items = plan.items.map { item -> PlanItem in
            switch item.action {
            case .remove:
                return verified(item, path: item.path)
            case let .rename(from):
                return verified(item, path: from)
            case .copy, .reduce, .convert, .convertToAAC320:
                return item
            }
        }
        guard items != plan.items else { return plan }
        return SyncPlan(items: items,
                        requiredBytes: plan.requiredBytes,
                        freedBytes: plan.freedBytes,
                        unknownSizes: plan.unknownSizes,
                        freeBytes: plan.freeBytes,
                        refusals: plan.refusals,
                        lyricsWarnings: plan.lyricsWarnings)
    }

    func verified(_ item: PlanItem, path: String) -> PlanItem {
        guard let deviceHash = deviceFileHashByPath[path],
              deviceHash != item.sourceHash else { return item }
        return PlanItem(action: item.action,
                        sourceHash: deviceHash,
                        path: item.path,
                        bytes: item.bytes,
                        kind: item.kind)
    }
    // MARK: - syncing

    /// Run the plan through the queue and the executor, then read the device.
    ///
    /// Nothing is started when the plan's known bytes already exceed the free
    /// space: §7.7 asks for the number before the transfer, and the executor
    /// would refuse the whole run anyway. A line that fails twice is listed and
    /// the rest of the library still goes (§7.7's patience).
    /// Ask the running sync to stop after the item in progress. The flag is
    /// lock-backed so the executor's and transcoder's `@Sendable` predicates
    /// observe it on any thread; the run finishes with "Sync cancelled.",
    /// leaves no partial file and does not list cancelled lines as failures.
    public func cancelSync() {
        syncCancellationLock.withLock { $0 = true }
        isCancellingSync = true
        prefetchTask?.cancel()
    }

    /// A pending removal is finished when its path is gone, stale when the
    /// snapshot at that path now holds different content (a replacement was
    /// copied), and never valid on another device. Keep only removals whose
    /// path still holds the exact content the person selected.
    func prunePendingDeviceRemovals() {
        guard !pendingDeviceRemovalPaths.isEmpty else { return }
        guard let connectedID = monitor.connectedDevice?.id,
              pendingDeviceRemovalDeviceID == connectedID else {
            clearPendingDeviceRemovals()
            recomputePlan()
            return
        }
        guard isSnapshotLoaded else { return }
        var entriesByFoldedPath: [String: DeviceEntry] = [:]
        for entry in deviceSnapshot.entries {
            let folded = SyncPlanner.foldedDevicePath(entry.path)
            if entriesByFoldedPath[folded] == nil {
                entriesByFoldedPath[folded] = entry
            }
        }
        let stillPending = pendingDeviceRemovalPaths.filter { path in
            let folded = SyncPlanner.foldedDevicePath(path)
            guard let entry = entriesByFoldedPath[folded] else { return false }
            if let expected = pendingDeviceRemovalIdentities[folded] {
                return entry.sourceHash == expected
            }
            return true
        }
        if stillPending != pendingDeviceRemovalPaths {
            pendingDeviceRemovalPaths = stillPending
            recomputePlan()
        }
    }

    public func startSync() async {
        guard !deviceWizardActive, !isSyncing, !isSyncStarting else { return }
        guard !preparingLibrary else {
            statusMessage = "Wait for imports and downloads to finish before syncing."
            return
        }
        isSyncStarting = true
        defer { isSyncStarting = false }
        syncCancellationLock.withLock { $0 = false }
        isCancellingSync = false
        defer { isCancellingSync = false }
        guard let device = monitor.connectedDevice else {
            statusMessage = "Connect a DenPod to sync."
            return
        }
        if isServiceMode && serviceModeReadOnly {
            statusMessage = "DenPod is in read-only Service Mode. Unlock write access first."
            return
        }
        // The snapshot gate: until this device has been read cleanly, the
        // snapshot is the empty placeholder the store started with, and an
        // empty-plan/settings-only sync from it would overwrite
        // `/denpod-index` with zero records and delete the device's
        // playlists. Join (or run) the read first; only a clean read lets
        // any write proceed, and the plan below is the one that read made.
        if !isSnapshotLoaded {
            let loaded = await reloadDevice()
            guard loaded, isSnapshotLoaded,
                  monitor.connectedDevice?.id == device.id else {
                statusMessage = "Reading device…"
                return
            }
        }
        // Collect the hidden temporaries an interrupted earlier sync left
        // on the volume (`.denpod-tmp-*` copies and friends). `isSyncStarting`
        // is held across this await, so no second sync can be sweeping or
        // writing while it runs — a live temporary cannot be swept from
        // under its writer.
        if let staleTemporarySweeper {
            await staleTemporarySweeper(device.mountURL)
        } else {
            _ = await Task.detached(priority: .utility) {
                SyncExecutor.sweepStaleTemporaries(at: device.mountURL)
            }.value
        }
        // The sweep awaited, and paths are reused across unplug/replug: the
        // reported identity now mounted at the captured URL need not be the
        // one the plan is about. Recheck before the plan is taken, so a sync
        // begun under one reported identity never writes (or deletes) under
        // another. Limitation: the reported identity is the BSD disk name
        // or mount path (`DeviceMonitor.device(at:)`), both reusable — a
        // replug that reuses the same ID is not detectable here. Full mount
        // identity (volume UUID/serial) is a separate task.
        guard monitor.connectedDevice?.id == device.id,
              FileManager.default.fileExists(atPath: device.mountURL.path) else {
            statusMessage = "Sync stopped: the connected DenPod changed "
                + "before the sync began."
            return
        }
        // Make sure the plan reflects the staged library, blanket switch and
        // pending device removals exactly as they stand at the start.
        recomputePlan()
        guard var plan = currentPlan else {
            statusMessage = "Nothing is waiting."
            return
        }
        let refusalNote = Self.refusalNote(for: plan.refusals)
        if plan.isEmpty {
            // An empty track plan is not an empty sync: settings, playlists
            // and — the E-09 fix — the index itself may still be owed. A
            // volume with no `/denpod-index` gets one now (with 0 device
            // tracks when that is what it holds), and a failure to write it
            // is the sync's failure, not a note under "synced".
            let indexURL = device.mountURL
                .appendingPathComponent(DenPodIndexWriter.fileName)
            let indexExists = FileManager.default.fileExists(atPath: indexURL.path)
            let deviceJSONExists = FileManager.default.fileExists(
                atPath: DeviceBootstrap.deviceJSONURL(at: device.mountURL).path)
            guard settingsAndPlaylistsDirty || !indexExists || !deviceJSONExists else {
                statusMessage = refusalNote.isEmpty
                    ? "Nothing is waiting."
                    : "Nothing is waiting." + refusalNote
                return
            }

            isSyncing = true
            beginSyncRun()
            defer { isSyncing = false }
            // Settings go to the captured mount while the index write reads
            // the currently connected device: recheck and pin both to the
            // reported identity this sync began for, so a change between
            // the two writes cannot split one sync across two identities
            // (same-ID replug limitation as at the sweep recheck).
            guard monitor.connectedDevice?.id == device.id else {
                statusMessage = "Sync stopped: the connected DenPod changed "
                    + "before settings were written." + refusalNote
                finishSyncRun(.failed)
                return
            }
            var failures: [String] = []
            if settingsAndPlaylistsDirty {
                let note = await writeSettingsAndPlaylists(to: device.mountURL)
                if !note.isEmpty { failures.append(note) }
            }
            setSyncStage(.writingIndex)
            let indexResult = await writeDeviceIndexChecked(
                expectedDeviceID: device.id, analyseAudio: false)
            if !indexResult.ok { failures.append(indexResult.note) }

            if isCancellingSync && failures.isEmpty {
                statusMessage = "Sync cancelled." + indexResult.note + refusalNote
                finishSyncRun(.cancelled)
            } else if failures.isEmpty {
                statusMessage = (settingsAndPlaylistsDirty
                    ? "Settings and playlists synced."
                    : "Device index written.") + indexResult.note + refusalNote
                finishSyncRun(.completed)
            } else {
                statusMessage = "Sync failed:" + failures.joined() + refusalNote
                finishSyncRun(.failed)
            }
            return
        }
        if case let .exceeds(bytes) = plan.fit {
            statusMessage = "This is \(Self.byteText(bytes)) too much for the device."
            return
        }

        let workspace = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Sync-\(UUID().uuidString)",
                                    isDirectory: true)
        try? FileManager.default.createDirectory(at: workspace,
                                                 withIntermediateDirectories: true)

        // The two sources the executor asks by line: copies come from the Mac
        // file the scan already staged, rewrites from the producer in the
        // companion. Neither answers for the other's line (§7.7). A `.lrc`
        // line is a copy too — of the normalised bytes `DenPodLyrics`
        // prepared, written into the workspace under the supply's own hash
        // so the executor verifies the file it writes against the identity
        // the plan named, exactly as it does for audio.
        var copies: [ContentHash: SyncUpload] = [:]
        var sources: [ContentHash: TranscodeSource] = [:]
        for track in stagedTracks {
            guard let staged = stagedRecords[track.contentHash] else { continue }
            let file = staged.sourceURL
            copies[track.contentHash] = SyncUpload(file: file,
                                                   hash: track.contentHash)
            sources[track.contentHash] = TranscodeSource(
                file: file, track: track,
                channels: staged.channels)
            if let supply = staged.lyrics?.supply,
               copies[supply.contentHash] == nil {
                let lyricsFile = workspace.appendingPathComponent(
                    "lyrics-\(supply.contentHash.hex).lrc")
                try? supply.normalizedData.write(to: lyricsFile)
                copies[supply.contentHash] = SyncUpload(
                    file: lyricsFile, hash: supply.contentHash)
            }
        }
        let cancelLock = syncCancellationLock
        let isSyncCancelled: @Sendable () -> Bool = {
            cancelLock.withLock { $0 }
        }
        let transcoder = SyncTranscoder(workspace: workspace,
                                        library: sources,
                                        isCancelled: isSyncCancelled)
        defer {
            // §7.4: conversion output is a cache, not a second library.
            transcoder.discard()
            try? FileManager.default.removeItem(at: workspace)
        }

        // Prepare every rewrite before the queue's first removal. The measured
        // artefact sizes turn the initial unknown-fit plan into a proven one;
        // the executor reuses these exact uploads rather than converting again.
        let prefetcher = PrefetchedUploads(transcoder: transcoder)
        let uploads = ComposedUploads(
            copies: PreparedUploads(copies),
            rewrites: prefetcher)
        let executor = SyncExecutor(volume: device.mountURL,
                                    uploads: uploads,
                                    isCancelled: isSyncCancelled)
        let rewriteItems = plan.items.filter {
            PrefetchedUploads.needsPreparation($0)
        }
        var preflightFailures: [String] = []
        var prefetch: Task<Void, Never>?
        if !rewriteItems.isEmpty {
            statusMessage = "Measuring conversion sizes before syncing…"
            let prefetchItems = rewriteItems
            let task = Task.detached(priority: .userInitiated) {
                await prefetcher.prefetch(prefetchItems)
            }
            prefetchTask = task
            prefetch = task
            await task.value
            prefetchTask = nil
            if cancelLock.withLock({ $0 }) || Task.isCancelled {
                statusMessage = "Sync cancelled before any removal."
                return
            }

            var measured: [PrefetchedUploads.UploadKey: UInt64] = [:]
            for item in rewriteItems {
                let key = PrefetchedUploads.UploadKey(item)
                switch prefetcher.cachedPreparation(for: item) {
                case let .prepared(upload)?:
                    let attributes = try? FileManager.default.attributesOfItem(
                        atPath: upload.file.path)
                    if let bytes = (attributes?[.size] as? NSNumber)?.uint64Value {
                        measured[key] = bytes
                    } else {
                        preflightFailures.append(
                            "\(item.path): the converted file's size could not be read")
                    }
                case let .refused(reason)?:
                    preflightFailures.append("\(item.path): \(reason)")
                case .absent?:
                    preflightFailures.append("\(item.path): no converted file was produced")
                case nil:
                    preflightFailures.append("\(item.path): conversion did not finish")
                }
            }

            let measuredItems = plan.items.map { item -> PlanItem in
                guard PrefetchedUploads.needsPreparation(item) else { return item }
                return PlanItem(
                    action: item.action, sourceHash: item.sourceHash,
                    path: item.path,
                    bytes: measured[PrefetchedUploads.UploadKey(item)],
                    kind: item.kind)
            }
            var requiredBytes: UInt64 = 0
            var unknownSizes = 0
            for item in measuredItems where item.transfers {
                if let bytes = item.bytes {
                    requiredBytes += bytes
                } else {
                    unknownSizes += 1
                }
            }
            plan = verified(SyncPlan(
                items: measuredItems, requiredBytes: requiredBytes,
                freedBytes: plan.freedBytes, unknownSizes: unknownSizes,
                freeBytes: plan.freeBytes, refusals: plan.refusals,
                lyricsWarnings: plan.lyricsWarnings))
            currentPlan = plan
        }

        switch plan.fit {
        case .fits:
            break
        case let .exceeds(bytes):
            statusMessage = "This is \(Self.byteText(bytes)) too much for the device. No files were removed."
            return
        case let .unknown(_, unknownSizes):
            let detail = preflightFailures.prefix(3).joined(separator: "; ")
            statusMessage = "Sync stopped before any removal: \(unknownSizes) conversion output size"
                + (unknownSizes == 1 ? " is" : "s are") + " still unknown."
                + (detail.isEmpty ? "" : " " + detail)
            return
        }

        var queue = SyncQueue(plan: plan)
        let total = plan.items.count
        var interrupted = false
        var cancelledByUser = false
        var failedRemovalPaths: Set<String> = []

        isSyncing = true
        beginSyncRun()
        setSyncStage(.transferring(completed: 0, total: total))
        lastFailures = []
        interruptedWhileSyncing = false
        interruptedResumeAvailable = false
        statusMessage = "Syncing \(total) item" + (total == 1 ? "…" : "s…")
        let activePrefetch = prefetch

        syncLoop: while !queue.isFinished {
            if cancelLock.withLock({ $0 }) {
                cancelledByUser = true
                queue.cancel()
                break syncLoop
            }
            if Task.isCancelled || monitor.connectedDevice?.id != device.id
                || !FileManager.default.fileExists(atPath: device.mountURL.path) {
                interrupted = true
                queue.cancel()
                break syncLoop
            }
            guard let item = queue.next() else { break syncLoop }

            if PrefetchedUploads.needsPreparation(item) {
                _ = await withTaskCancellationHandler(operation: {
                    await prefetcher.awaitPreparation(for: item)
                }, onCancel: {
                    activePrefetch?.cancel()
                })
                if cancelLock.withLock({ $0 }) {
                    cancelledByUser = true
                    queue.cancel()
                    break syncLoop
                }
                if Task.isCancelled {
                    interrupted = true
                    queue.cancel()
                    break syncLoop
                }
                if monitor.connectedDevice?.id != device.id
                    || !FileManager.default.fileExists(atPath: device.mountURL.path) {
                    interrupted = true
                    queue.cancel()
                    break syncLoop
                }
            }

            // One attempt per line; the queue owns the retry. The executor may
            // run `afconvert` or copy an album-sized file, so it stays off the
            // actor that draws the window. Replacement is allowed for resume,
            // except where an earlier removal of this path failed.
            let foldedPath = SyncPlanner.foldedDevicePath(item.path)
            let allowReplacement = !item.transfers
                || !failedRemovalPaths.contains(foldedPath)
            let result = await Task.detached(priority: .userInitiated) {
                executor.execute(item,
                                 allowingDestinationReplacement: allowReplacement)
            }.value
            if case .failed = result, case .remove = item.action {
                failedRemovalPaths.insert(foldedPath)
            }

            switch result {
            case .failed(.cancelled):
                if cancelLock.withLock({ $0 }) {
                    cancelledByUser = true
                } else {
                    interrupted = true
                }
                queue.cancel()
                break syncLoop

            case .failed:
                queue.complete(.failed)

            case .copied, .renamed:
                if let upload = prefetcher.preparedUpload(for: item) {
                    transcoder.discard(upload)
                }
                // The written file's own hash is what a later read will see.
                // Remember the source identity it stands for, so §7.7's next
                // comparison does not call a reduction a new transfer.
                let destination = device.mountURL
                    .appendingPathComponent(item.path)
                let deviceHash = await Task.detached(priority: .utility) {
                    try? ContentHash.of(fileAt: destination)
                }.value
                if let deviceHash {
                    // A rename's verification hash is the device file's own (see
                    // `verified(_:)`); the identity it stands for is the staged
                    // track at the destination path.
                    let identity = stagedTracks.first {
                        $0.path == item.path
                    }?.contentHash ?? item.sourceHash
                    sourceHashByDeviceHash[deviceHash] = identity
                    // Persisted at once, not at sync end: a cable pull
                    // after this line must not lose the pair, or the next
                    // session re-transfers the file this one just wrote.
                    persistSyncIdentities(to: device.mountURL)
                }
                queue.complete(.succeeded)

            case .removed:
                queue.complete(.succeeded)
            }

            let finished = queue.completed + queue.failures.count
            setSyncStage(.transferring(completed: finished, total: total))
            statusMessage = "Syncing \(finished) of \(total)…"
        }

        // Stop any prefetch still running and wait for its children to finish
        // before the defer removes the workspace they write into.
        if let activePrefetch {
            activePrefetch.cancel()
            await activePrefetch.value
            prefetchTask = nil
        }

        lastFailures = queue.failures
        if interrupted {
            interruptedWhileSyncing = true
        }

        setSyncStage(.writingIndex)

        // §7.7's next plan is computed from what the device now holds, not from
        // the queue's in-memory answer. The read is the same one a reconnect
        // makes, so a sync that failed halfway and a sync whose cable came out
        // leave the window in the same honest state. `isSyncing` stays true until
        // the read is finished, so a second press cannot start on a stale plan.
        await reloadDevice()
        prunePendingDeviceRemovals()

        // §9.9's index describes the same device the read just measured, so it
        // is written after that read and before the run is called finished —
        // including after an interrupted or cancelled run, so whatever tracks
        // landed get a consistent index instead of booting E-09. A failure to
        // write it fails the run below; it is never folded into a success note.
        // Both finishing writes are pinned to the reported identity this
        // sync began for: the reload above may have measured a different
        // identity than the captured mount the settings write uses, and
        // one sync must never split its writes across two identities
        // (same-ID replug limitation as at the sweep recheck).
        let indexResult = await writeDeviceIndexChecked(
            expectedDeviceID: device.id, analyseAudio: !interrupted && !cancelledByUser)
        setSyncStage(.finishing)
        cancelledByUser = cancelledByUser || isCancellingSync
        let indexNote = indexResult.note
        let stoppedEarly = interrupted || cancelledByUser
        let configNote: String
        if stoppedEarly {
            configNote = ""
        } else if monitor.connectedDevice?.id == device.id {
            configNote = await writeSettingsAndPlaylists(to: device.mountURL)
        } else {
            configNote = " Settings were not written: the connected "
                + "DenPod changed during the sync."
        }
        var scrobbleNote = ""
        if !stoppedEarly && scrobblingEnabled && pendingScrobbleCount > 0 {
            let sent = await flushPendingScrobbles()
            if sent > 0 {
                scrobbleNote = " \(sent) scrobble" + (sent == 1 ? "" : "s") + " sent."
            }
        }
        let extraNotes = indexNote + configNote + scrobbleNote + refusalNote
        // A run with refused lines is finished, not "complete": the status
        // must not claim every file is synced while the plan declined some.
        let completionNote = refusalNote.isEmpty ? "Sync complete." : "Sync finished."

        isSyncing = false
        isCancellingSync = false

        if cancelledByUser {
            finishSyncRun(.cancelled)
            // A cancelled run still writes the index; if that write failed,
            // the failure must be reported beside the cancellation, never
            // hidden behind a bare "Sync cancelled."
            if indexResult.ok {
                statusMessage = "Sync cancelled." + refusalNote
            } else {
                statusMessage = "Sync cancelled; sync failed."
                    + indexResult.note + configNote + scrobbleNote + refusalNote
            }
        } else if interrupted {
            finishSyncRun(.interrupted)
            interruptedResumeAvailable = monitor.connectedDevice == nil
                || pendingCount > 0
            if !indexResult.ok {
                statusMessage = (interruptedResumeAvailable
                    ? "Sync interrupted; sync failed."
                    : "Sync failed.") + extraNotes
            } else {
                statusMessage = interruptedResumeAvailable
                    ? "Sync interrupted. Reconnect the DenPod to continue." + extraNotes
                    : completionNote + extraNotes
            }
        } else if !indexResult.ok {
            finishSyncRun(.failed)
            // The tracks landed (or not) but the index did not: the run is a
            // failure, however the transfers went, because the device boots
            // from that file (§9.9).
            statusMessage = "Sync failed." + indexResult.note + configNote + scrobbleNote + refusalNote
        } else if !lastFailures.isEmpty {
            finishSyncRun(.failed)
            statusMessage = (lastFailures.count == 1
                ? "1 file could not be transferred."
                : "\(lastFailures.count) files could not be transferred.")
                + extraNotes
        } else {
            finishSyncRun(.completed)
            interruptedWhileSyncing = false
            interruptedResumeAvailable = false
            statusMessage = completionNote + extraNotes
        }
    }

    /// Test hook: put the store into the reconnected, work-left state
    /// `resumeInterruptedSync()` acts on, without pulling a cable mid-sync
    /// (the `DeviceMonitor.setDevicesForTesting` shape).
    internal func setInterruptedResumeAvailableForTesting(_ value: Bool) {
        interruptedResumeAvailable = value
    }

    /// Continue a sync whose cable was pulled, from a fresh device read.
    public func resumeInterruptedSync() async {
        guard !deviceWizardActive, interruptedResumeAvailable else { return }
        // Share `startSync()`'s single-flight gate on this path too. While a
        // sync is starting or running, `refreshFromDevice()` below returns
        // at once — and the index-only branch used to write anyway, racing
        // the sync that owned the volume. A resume asked during that window
        // leaves the work to the sync already in flight.
        guard !isSyncing, !isSyncStarting, !preparingLibrary, !deviceWizardActive else { return }
        // Capture the reported identity before the refresh, so the guards
        // after it compare against the device this resume set out for —
        // never a different device the refresh happened to read instead.
        guard let expectedDeviceID = monitor.connectedDevice?.id else {
            statusMessage = "Reconnect the DenPod to continue."
            return
        }

        await refreshFromDevice()

        // The refresh awaited, and a `startSync()` (or a second resume) may
        // have claimed the gate meanwhile; a claimant that wins owns the
        // volume, and this resume writes nothing. Then pin both branches
        // to the captured identity and to the snapshot that read was for:
        // a failed read, or a device that changed or vanished during the
        // refresh, must not be written from a stale snapshot, and a pending
        // plan must not be handed to `startSync()` under a changed identity.
        guard !isSyncing, !isSyncStarting, !preparingLibrary, !deviceWizardActive else { return }
        guard monitor.connectedDevice?.id == expectedDeviceID,
              snapshotLoadedDeviceID == expectedDeviceID else {
            if monitor.connectedDevice == nil {
                statusMessage = "Reconnect the DenPod to continue."
            }
            return
        }

        guard pendingCount > 0 || settingsAndPlaylistsDirty || !pendingDeviceRemovalPaths.isEmpty else {
            isSyncStarting = true
            isSyncing = true
            beginSyncRun()
            isCancellingSync = false
            syncCancellationLock.withLock { $0 = false }
            defer {
                isSyncStarting = false
                isSyncing = false
                isCancellingSync = false
            }
            interruptedWhileSyncing = false
            interruptedResumeAvailable = false
            // Nothing is waiting, but this is the point §9.9's file is allowed
            // to catch up: the device was just read, and a volume that has never
            // had an index (or one written by an older build) gets the current
            // record from the same read. Index-only: no Sonic DNA sweep.
            setSyncStage(.writingIndex)
            let indexResult = await writeDeviceIndexChecked(
                expectedDeviceID: expectedDeviceID, analyseAudio: false)
            let refusalNote = Self.refusalNote(for: currentPlan?.refusals ?? [])
            let summary = isCancellingSync ? "Sync cancelled."
                : "Everything is already on the device."
            if indexResult.ok {
                statusMessage = summary + indexResult.note + refusalNote
                finishSyncRun(isCancellingSync ? .cancelled : .completed)
            } else {
                statusMessage = "Sync failed." + indexResult.note + refusalNote
                finishSyncRun(.failed)
            }
            return
        }
        // Pending transfers go through `startSync()`'s own gate, claimed by
        // its first synchronous steps before its first await — no window
        // opens between the guards above and that claim.
        await startSync()
    }
}
