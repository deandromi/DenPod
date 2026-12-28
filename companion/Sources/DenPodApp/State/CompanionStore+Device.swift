// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    /// One device-status presentation for the toolbar pill, sync footer,
    /// menu bar and connection banner — never four drifting strings.
    public var deviceStatus: DeviceStatusPresentation {
        if let device = monitor.connectedDevice {
            if isServiceMode {
                let readOnly = serviceModeReadOnly
                let lockText = readOnly ? "Read-Only" : "Write Unlocked"
                return DeviceStatusPresentation(
                    title: device.name,
                    subtitle: "Service Mode · \(lockText)",
                    pillText: "\(device.name) · Service (\(lockText))",
                    help: "DenPod Service Mode (\(lockText))",
                    tone: readOnly ? .error : .sync,
                    systemImage: "internaldrive",
                    isServiceMode: true,
                    opensUpdatesAndRepair: true)
            }
            let subtitle: String
            let tone: DeviceStatusPresentation.Tone
            if !isSnapshotLoaded {
                subtitle = "Reading device…"
                tone = .neutral
            } else if isSyncing {
                if isCancellingSync {
                    subtitle = "Cancelling sync…"
                } else {
                    let percent = Int((min(max(syncProgress, 0), 1) * 100).rounded())
                    subtitle = "Syncing · \(percent)%"
                }
                tone = .sync
            } else if let overflow = overflowBytes {
                subtitle = "This is \(SyncPreview.byteText(overflow)) too much"
                tone = .warning
            } else if preparingLibrary {
                subtitle = "Preparing library…"
                tone = .neutral
            } else if pendingCount > 0 {
                subtitle = "\(pendingCount) pending"
                tone = .sync
            } else if !pendingDeviceRemovalPaths.isEmpty {
                let count = pendingDeviceRemovalPaths.count
                subtitle = count == 1 ? "1 removal pending" : "\(count) removals pending"
                tone = .sync
            } else if settingsAndPlaylistsDirty {
                subtitle = "Settings or playlists updated"
                tone = .sync
            } else if !planRefusals.isEmpty {
                let noun = planRefusals.count == 1 ? "item" : "items"
                subtitle = "\(planRefusals.count) \(noun) not planned"
                tone = .warning
            } else {
                subtitle = "Up to date"
                tone = .sync
            }
            return DeviceStatusPresentation(
                title: device.name,
                subtitle: subtitle,
                pillText: device.name,
                help: "Connected to \(device.name)",
                tone: tone,
                systemImage: "internaldrive",
                isServiceMode: false,
                opensUpdatesAndRepair: false)
        }
        if let attached = monitor.attachedDevice {
            if attached.isDFU {
                return DeviceStatusPresentation(
                    title: attached.name,
                    subtitle: "DFU/Recovery mode · volume not mounted",
                    pillText: "\(attached.name) · DFU/Recovery",
                    help: "DFU/Recovery mode: no volume mounts in DFU. "
                        + "Open Updates & Repair to flash the bootloader.",
                    tone: .error,
                    systemImage: "externaldrive.badge.exclamationmark",
                    isServiceMode: true,
                    opensUpdatesAndRepair: true)
            }
            if attached.isServiceMode || isServiceMode {
                let readOnly = serviceModeReadOnly
                let lockText = readOnly ? "Read-Only" : "Write Unlocked"
                return DeviceStatusPresentation(
                    title: attached.name,
                    subtitle: "Service Mode · \(lockText) · volume not mounted",
                    pillText: "\(attached.name) · Service Mode",
                    help: "Service Mode attached over USB; music volume not mounted.",
                    tone: readOnly ? .error : .sync,
                    systemImage: "externaldrive.badge.exclamationmark",
                    isServiceMode: true,
                    opensUpdatesAndRepair: true)
            }
            return DeviceStatusPresentation(
                title: attached.name,
                subtitle: "Connected over USB · volume not mounted",
                pillText: attached.name,
                help: "\(attached.name) is connected over USB, but its music "
                    + "volume is not mounted",
                tone: .neutral,
                systemImage: "externaldrive.badge.exclamationmark",
                isServiceMode: false,
                opensUpdatesAndRepair: false)
        }
        return DeviceStatusPresentation(
            title: "No DenPod",
            subtitle: "Connect via USB",
            pillText: nil,
            help: "No DenPod is connected. Connect one with a cable.",
            tone: .neutral,
            systemImage: "internaldrive",
            isServiceMode: false,
            opensUpdatesAndRepair: false)
    }

    /// True when the connected device's snapshot has been read cleanly.
    public var isSnapshotLoaded: Bool {
        guard let snapshotLoadedDeviceID,
              let connectedID = monitor.connectedDevice?.id else { return false }
        return snapshotLoadedDeviceID == connectedID
    }

    /// Belt-and-braces alongside the dirty-field hydration: while a device
    /// is connected but its snapshot has not been read cleanly yet, the
    /// settings controls are disabled so an edit cannot even start racing
    /// the read. With nothing connected the controls stay enabled — the
    /// settings are editable (and dirty-tracked) before a device arrives.
    public var settingsEditingDisabled: Bool {
        monitor.connectedDevice != nil && !isSnapshotLoaded
    }

    /// The hash of the bytes actually at each device path, before the correction
    /// above is applied. A removal or a rename is verified by the executor against
    /// the bytes on the disk, which for a reduced file is not the source hash.
    // Retain the on-disk hashes, before any transcoded identities are
    // mapped back to their Mac source, for post-repair comparison.
    func repairBaseline(for disk: String) -> [String: ContentHash]? {
        guard isSnapshotLoaded, deviceSnapshot.readWasClean,
              monitor.connectedDevice?.bsdDisk == disk else { return nil }
        return deviceFileHashByPath
    }
    /// `.denpod/sync-identities.json`: the persisted
    /// `deviceHashHex -> sourceHashHex` map (see `sourceHashByDeviceHash`).
    internal nonisolated static let syncIdentitiesFileName = "sync-identities.json"

    internal nonisolated static func syncIdentitiesURL(for mountURL: URL) -> URL {
        DeviceSettingsStore.directoryURL(for: mountURL)
            .appendingPathComponent(syncIdentitiesFileName)
    }

    /// Load the persisted identity map from a volume, best-effort: a
    /// missing or corrupt file (or a malformed hex pair in it) yields what
    /// could be read, never a failure — the map is a cross-session cache,
    /// and losing it costs a re-transfer, not a blocked sync.
    internal nonisolated static func loadSyncIdentities(
        from mountURL: URL
    ) -> [ContentHash: ContentHash] {
        guard let data = try? Data(contentsOf: syncIdentitiesURL(for: mountURL)),
              let raw = try? JSONDecoder().decode([String: String].self,
                                                  from: data) else {
            return [:]
        }
        var loaded: [ContentHash: ContentHash] = [:]
        for (deviceHex, sourceHex) in raw {
            if let deviceHash = ContentHash(deviceHex),
               let sourceHash = ContentHash(sourceHex) {
                loaded[deviceHash] = sourceHash
            }
        }
        return loaded
    }

    /// Persist `sourceHashByDeviceHash` to `.denpod/sync-identities.json`,
    /// atomically with `fsync` (the `DeviceSettingsStore.writeAtomically`
    /// pattern), so the next session's `reloadDevice()` can merge it back
    /// instead of re-transferring every reduced/converted file.
    func persistSyncIdentities(to mountURL: URL) {
        // The `.denpod` directory may not exist yet on a first sync (the
        // atomic write's temporary sibling lives inside it).
        try? FileManager.default.createDirectory(
            at: DeviceSettingsStore.directoryURL(for: mountURL),
            withIntermediateDirectories: true)
        let raw = Dictionary(uniqueKeysWithValues: sourceHashByDeviceHash.map {
            ($0.key.hex, $0.value.hex)
        })
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        guard let data = try? encoder.encode(raw) else { return }
        try? DeviceSettingsStore.writeAtomically(
            data, to: Self.syncIdentitiesURL(for: mountURL))
    }
    /// §5.3's room, in the companion's four states plus idle.
    public var roomState: VinylRoomState {
        guard let device = monitor.connectedDevice else { return .idle }
        if device.failureCode != nil { return .error }
        if isSyncing { return .syncing(progress: syncProgress) }
        if deviceSnapshot.entries.isEmpty && stagedTracks.isEmpty { return .empty }
        return .connected
    }

    /// A DenPod the Mac sees over USB while its music volume is not mounted.
    ///
    /// This is the state §7.6 has to distinguish from "nothing is plugged in":
    /// the device enumerated, but macOS has not mounted the volume the
    /// companion reads. The window says so rather than showing "No DenPod".
    public var attachedButUnmounted: AttachedDevice? {
        guard monitor.connectedDevice == nil else { return nil }
        return monitor.attachedDevice
    }

    public var isServiceMode: Bool {
        monitor.connectedDevice?.isServiceMode == true
            || monitor.attachedDevice?.isServiceMode == true
    }

    /// True when the USB-attached device is in Apple DFU/Recovery mode,
    /// where no volume mounts by design.
    public var attachedDeviceIsDFU: Bool {
        monitor.attachedDevice?.isDFU == true
    }

    /// What a person with a cable in and no mounted volume should do next.
    /// Non-nil exactly in the attached-but-unmounted state, so no view has
    /// to dead-end on "No DenPod" while the device is on the bus (§7.6).
    public var attachedDeviceGuidance: String? {
        guard monitor.connectedDevice == nil,
              let attached = monitor.attachedDevice else { return nil }
        if attached.isDFU {
            return "\(attached.name) is in DFU/Recovery mode, so no volume "
                + "mounts — that is expected. Flash the bootloader from "
                + "Updates & Repair, or reboot the device to leave DFU."
        }
        if attached.isServiceMode {
            return "\(attached.name) is in Service Mode over USB but its "
                + "music volume is not mounted. Check Disk Utility."
        }
        return "\(attached.name) is connected over USB, but its music "
            + "volume is not mounted. Check Disk Utility, or use Service Mode "
            + "for raw disk access."
    }

    public var serviceModeReadOnly: Bool {
        serviceModeStatus?.isReadOnly ?? isServiceMode
    }
    public var serviceRefusalCode: UInt16? {
        guard let code = serviceModeStatus?.refusalCode, code != 0 else { return nil }
        return code
    }
    /// Query Service Mode status on explicit user action only. This is
    /// deliberately not called from `reloadDevice()`: the query elevates
    /// through `osascript`, and polling it on every device refresh put an
    /// administrator prompt on a timer. A failed query leaves the status
    /// unknown with the error carried, never a fabricated fallback.
    public func refreshServiceModeStatus() async {
        guard isServiceMode else {
            serviceModeStatus = nil
            serviceModeStatusError = nil
            serviceModeAwaitingConfirm = false
            return
        }
        do {
            let status = try await serviceModeTransport.queryStatus()
            serviceModeStatus = status
            serviceModeStatusError = nil
            if !status.isReadOnly {
                serviceModeAwaitingConfirm = false
            }
        } catch {
            serviceModeStatus = nil
            serviceModeAwaitingConfirm = false
            serviceModeStatusError = error.localizedDescription
            statusMessage = "Service Mode status could not be read: "
                + error.localizedDescription
        }
    }

    /// Ask Service Mode for write access and report the exact outcome:
    /// `.unlocked` only when the device confirmed writable, so no caller
    /// writes into a disk that is still read-only.
    @discardableResult
    public func requestServiceWriteUnlock() async -> ServiceUnlockOutcome {
        guard isServiceMode else {
            return .failed("The DenPod is not in Service Mode.")
        }
        serviceModeAwaitingConfirm = true
        do {
            let status = try await serviceModeTransport.requestWriteUnlock()
            serviceModeStatus = status
            serviceModeStatusError = nil
            serviceModeAwaitingConfirm = status.isReadOnly
            statusMessage = status.isReadOnly
                ? "Hold Centre on the DenPod to confirm write unlock."
                : "Write access unlocked for this repair session."
            return status.isReadOnly ? .awaitingHardwareConfirm : .unlocked
        } catch let error as ServiceModeError where error == .hardwareConfirmationPending {
            statusMessage = error.errorDescription
            return .awaitingHardwareConfirm
        } catch {
            serviceModeAwaitingConfirm = false
            statusMessage = error.localizedDescription
            return .failed(error.localizedDescription)
        }
    }

    public func relockServiceMode() async {
        guard isServiceMode else { return }
        do {
            let status = try await serviceModeTransport.relock()
            serviceModeStatus = status
            serviceModeAwaitingConfirm = false
            if status.isReadOnly {
                serviceModeStatusError = nil
                statusMessage = "DenPod returned to read-only Service Mode."
            } else {
                // CC4: a relock that still answers writable is not a relock.
                // Say so instead of claiming read-only, and keep the status
                // the device actually reported (writable) on display.
                serviceModeStatusError = "The DenPod did not confirm read-only mode after the relock."
                statusMessage = "The DenPod did not confirm read-only Service Mode; treat it as still writable."
            }
        } catch {
            // CC4: a transport failure must not leave the previous status
            // looking like a confirmed relock — carry the error beside it.
            serviceModeStatusError = error.localizedDescription
            statusMessage = "Could not relock Service Mode: \(error.localizedDescription)"
        }
    }

    /// Eject the connected device's whole disk through `DeviceEjector`. The
    /// returned sentence is also stored in `statusMessage`.
    public func ejectConnectedDevice() async -> String {
        guard !deviceWizardActive else { return "Finish setup or repair before ejecting." }
        guard let device = monitor.connectedDevice else {
            let message = "Connect a DenPod to eject."
            statusMessage = message
            return message
        }
        // Keep eject blocked through both preparation and the final writes.
        guard !isSyncing, !isSyncStarting else {
            let message = "Wait for the current sync to finish before ejecting."
            statusMessage = message
            return message
        }
        guard let disk = device.bsdDisk else {
            let message = "The connected DenPod does not report a disk to eject."
            statusMessage = message
            return message
        }
        do {
            let result = try await deviceEjector.eject(bsdDisk: disk)
            let message = result.displayText
            statusMessage = message
            return message
        } catch {
            let message = "Could not eject \(device.name): "
                + error.localizedDescription
            statusMessage = message
            return message
        }
    }
    // MARK: - reading the device

    /// Read the connected device and compute the plan from what it holds.
    ///
    /// This is the reconnect path as well as the first read: the snapshot comes
    /// from the volume, never from a cached list, so a sync interrupted by a
    /// pulled cable resumes from the device's own state (§7.7).
    public func refreshFromDevice() async {
        // `isSyncStarting` covers the setup window before `isSyncing` is
        // set (snapshot join, temporary sweep), during which a reconnect
        // read must not swap the snapshot out from under the starting sync.
        guard !isSyncing, !isSyncStarting else { return }

        // A window may reach Refresh before its scene task has started the
        // monitor. This call is idempotent, so the read never depends on the
        // order the view happens to appear in.
        monitor.startMonitoring()

        let connected = await reloadDevice()

        if connected {
            if interruptedWhileSyncing {
                if pendingCount > 0 {
                    interruptedResumeAvailable = true
                    statusMessage = "Reconnected. \(pendingCount) item"
                        + (pendingCount == 1 ? " is" : "s are") + " still waiting."
                } else {
                    interruptedWhileSyncing = false
                    interruptedResumeAvailable = false
                }
            }
        } else if !interruptedWhileSyncing {
            interruptedResumeAvailable = false
            if monitor.attachedDevice != nil {
                statusMessage = attachedDeviceGuidance
                await checkForUpdates()
            }
        }
    }

    /// Read the device and place the result in the store. The caller decides
    /// whether that was a reconnect, a sync finishing or just a refresh.
    ///
    /// Concurrent callers coalesce onto one task instead of spin-waiting:
    /// a caller that arrives while a read is in flight marks
    /// `reloadPendingAfterCurrent` and awaits that task, and the owner runs
    /// the read once more after it if the mark was set (the joined read may
    /// predate whatever the late caller just saw).
    @discardableResult
    func reloadDevice() async -> Bool {
        if isReloading, let inFlight = reloadInFlightTask {
            reloadPendingAfterCurrent = true
            await inFlight.value
            if Task.isCancelled { return isSnapshotLoaded }
            return lastReloadResult
        }

        isReloading = true
        reloadPendingAfterCurrent = false
        let task = Task<Void, Never> { [weak self] in
            guard let self else { return }
            lastReloadResult = await performReloadDevice()
        }
        reloadInFlightTask = task
        await task.value
        reloadInFlightTask = nil

        if reloadPendingAfterCurrent {
            reloadPendingAfterCurrent = false
            return await reloadDevice()
        }

        isReloading = false
        return lastReloadResult
    }

    /// One actual read of the device, driven by `reloadDevice()`'s task.
    func performReloadDevice() async -> Bool {
        guard let device = monitor.connectedDevice else {
            snapshotLoadedDeviceID = nil
            deviceSnapshot = DeviceSnapshot(entries: [], freeBytes: 0)
            storageBreakdown = nil
            currentPlan = nil
            // Claim/Unlock unmount the volume while the device stays on the
            // bus in Service Mode: the status and the pending hardware
            // confirmation are exactly what the person is acting on, so a
            // volume unmount must not wipe them. They clear only when the
            // device is no longer in Service Mode (or is gone entirely).
            if monitor.attachedDevice?.isServiceMode != true {
                serviceModeStatus = nil
                serviceModeStatusError = nil
                serviceModeAwaitingConfirm = false
            }
            pendingScrobbleCount = importedScrobbles.count
            rebuildListeningHistory(storedEntries: importedScrobbles)
            clearPendingDeviceRemovals()
            // Playlist edits made on a device are not authority once that
            // device is gone; an unbound edit made offline stays pending for
            // whichever device arrives next.
            if playlistDirtyDeviceID != nil {
                clearPlaylistDirtyState()
            }
            return false
        }

        // Pending removals belong to the device they were chosen on. A cable
        // unplugged and another DenPod mounted must never inherit them.
        if let pendingDeviceID = pendingDeviceRemovalDeviceID,
           pendingDeviceID != device.id {
            clearPendingDeviceRemovals()
        }

        // Playlist edits belong to the device they were made on too. When a
        // different device is mounted, discard the previous device's dirty
        // playlist authority so this device's playlists hydrate cleanly and
        // are never overwritten by a stale list. Offline edits (no device
        // binding) adopt the newly connected device instead.
        if playlistsDirty {
            if playlistDirtyDeviceID == nil {
                playlistDirtyDeviceID = device.id
            } else if playlistDirtyDeviceID != device.id {
                clearPlaylistDirtyState()
            }
        }

        // A different device than the one last read cleanly: the loaded flag
        // is stale from the first line of this read, so the UI shows
        // "Reading device…" until this read finishes and sets it again.
        let previouslyLoadedForThisDevice = snapshotLoadedDeviceID == device.id
        if !previouslyLoadedForThisDevice {
            snapshotLoadedDeviceID = nil
        }

        // Capture the edit state BEFORE the first await: a field edited
        // before this read starts is already in `dirtySettingsFields`, and
        // one edited while "Reading device…" shows lands there (and bumps
        // the generation) before hydration below consults it. Either way the
        // person's value wins over the device's for that field only.
        let playlistsDirtyAtReadStart = playlistsDirty
        let editGenerationAtReadStart = settingsEditGeneration

        let snapshot = await monitor.readDeviceSnapshot(from: device)
        guard monitor.connectedDevice?.id == device.id else {
            snapshotLoadedDeviceID = nil
            storageBreakdown = nil
            return false
        }
        let editedDuringRead = settingsEditGeneration != editGenerationAtReadStart

        // The raw bytes at each path, kept before the identity correction: the
        // executor verifies a move or a removal against what is on the disk.
        deviceFileHashByPath = Dictionary(
            snapshot.entries.map { ($0.path, $0.sourceHash) }
                + snapshot.lyricsEntries.map { ($0.path, $0.sourceHash) },
            uniquingKeysWith: { first, _ in first })

        // Cross-session identities (`.denpod/sync-identities.json`): load
        // and merge the persisted device->source map BEFORE the snapshot's
        // identities are corrected below, so a file an earlier session
        // wrote reduced/converted is recognised as that source's content
        // again — never a new transfer, and `destinationPath` dedups
        // against it. Entries whose device hash is no longer on the volume
        // are pruned, in the merged map as in the file's next write.
        let snapshotDeviceHashes = Set(snapshot.entries.map(\.sourceHash))
        let persistedIdentities = await Task.detached(priority: .utility) {
            Self.loadSyncIdentities(from: device.mountURL)
        }.value
        guard monitor.connectedDevice?.id == device.id else {
            snapshotLoadedDeviceID = nil
            return false
        }
        for (deviceHash, source) in persistedIdentities
        where snapshotDeviceHashes.contains(deviceHash) {
            if sourceHashByDeviceHash[deviceHash] == nil {
                sourceHashByDeviceHash[deviceHash] = source
            }
        }
        sourceHashByDeviceHash = sourceHashByDeviceHash.filter {
            snapshotDeviceHashes.contains($0.key)
        }

        // §9.9's index will make this permanent. Until then, a file this
        // session (or an earlier one, via the persisted map above) wrote is
        // given back the identity it came from, so a reduction is not a new
        // transfer on the very next plan.
        let entries = snapshot.entries.map { entry -> DeviceEntry in
            guard let source = sourceHashByDeviceHash[entry.sourceHash],
                  source != entry.sourceHash else { return entry }
            return DeviceEntry(sourceHash: source,
                               path: entry.path,
                               bytes: entry.bytes,
                               kind: entry.kind,
                               format: entry.format,
                               bitrateKilobits: entry.bitrateKilobits)
        }

        deviceSnapshot = DeviceSnapshot(entries: entries,
                                         freeBytes: snapshot.freeBytes,
                                         lyricsEntries: snapshot.lyricsEntries,
                                         readWasClean: snapshot.readWasClean)

        let coverSizes = await Task.detached(priority: .utility) {
            Self.coverFileSizes(at: device.mountURL)
        }.value
        guard monitor.connectedDevice?.id == device.id else {
            snapshotLoadedDeviceID = nil
            storageBreakdown = nil
            return false
        }
        storageBreakdown = StorageBreakdown.compute(
            snapshot: deviceSnapshot, coverFileSizes: coverSizes)

        // Settings and playlists are read strictly: a corrupt settings
        // file or an unreadable playlist is a failure the person must see,
        // never an empty list. On ANY such error the local playlists stay
        // untouched, the device is NOT marked loaded (so every sync stays
        // blocked behind the snapshot gate), and the reason is the status.
        let loadedState: (settings: DeviceSettings?,
                          lists: [DenPodPlaylist],
                          scrobbles: [ScrobbleEntry])
        do {
            loadedState = try await Task.detached(priority: .utility) {
                let settings = try DeviceSettingsStore.read(
                    from: device.mountURL)
                let lists = try PlaylistDirectory.readAll(
                    from: device.mountURL)
                let scrobbles = try ScrobbleHistoryStore.read(
                    from: device.mountURL)
                return (settings, lists, scrobbles)
            }.value
        } catch {
            statusMessage = "The device settings or playlists could not "
                + "be read: " + error.localizedDescription
                + " Sync is blocked until the device can be read cleanly."
            snapshotLoadedDeviceID = nil
            recomputePlan()
            return false
        }
        guard monitor.connectedDevice?.id == device.id else {
            snapshotLoadedDeviceID = nil
            storageBreakdown = nil
            return false
        }

        // Hydrate only the fields nobody edited (before or during the
        // read); edited fields keep the person's values and stay dirty.
        if let settings = loadedState.settings {
            hydrateDeviceSettings(settings)
            if editedDuringRead {
                // A mark/edit landed mid-read: something is pending even
                // if it named no field the bitset can see.
                settingsAndPlaylistsDirty = true
            }
        }

        if !(playlistsDirty || playlistsDirtyAtReadStart) {
            // Only hydrate playlists from the device when there are no local
            // edits. When the user has edited any playlist (add, rename,
            // delete, reorder or track change), the local list is the
            // authority: merging device lists by name would resurrect deleted
            // playlists and overwrite edits to a same-named playlist before
            // the sync writes the user's list back.
            playlists = loadedState.lists
        }
        loadScrobbleWatermark(from: device.mountURL,
                              storedEntries: loadedState.scrobbles)
        pendingScrobbleCount = loadedState.scrobbles.count
            + importedScrobbles.count
        rebuildListeningHistory(
            storedEntries: loadedState.scrobbles + importedScrobbles)
        recomputePlan()
        // Only now — snapshot, settings and playlists all read cleanly — is
        // the device "loaded" for the snapshot gate: before this line a
        // settings-only sync would write an index from the empty starting
        // snapshot and erase the playlists it never read.
        if monitor.connectedDevice?.id == device.id {
            snapshotLoadedDeviceID = device.id
            prunePendingDeviceRemovals()
        }
        // Service Mode status is NOT polled here: it elevates through
        // `osascript`, so it is queried only on explicit user action in
        // the Service Mode UI (`refreshServiceModeStatus()`).
        await checkForUpdates()
        return monitor.connectedDevice?.id == device.id
    }
}
