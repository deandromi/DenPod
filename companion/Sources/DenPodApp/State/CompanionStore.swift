// DenPod companion app — the window's one state object (§5.3, §7.6, §7.7).
//
// `CompanionStore` owns the settings a person changes and the staged library a
// sync is computed from. It deliberately keeps no second library on disk: the
// staged tracks are URLs chosen this session, and the device is read again when
// the cable comes back (§7.3). Losing the window's state costs the staged list,
// not the truth.
//
// The sync is driven through the companion's own pieces rather than a second
// implementation of them:
//
//   `SyncPlanner` computes the plan, `SyncQueue` owns §7.7's one-retry patience,
//   and `SyncExecutor` performs one line at a time. The store is the loop that
//   joins them, and the fresh device read after the run is what the next plan is
//   computed from.
//
// The one rule the view layer must not break is §7.7's: nothing is written before
// the plan exists, and a plan that does not fit is shown with its number rather
// than started. `overflowBytes` is that number for the corner, and `startSync`
// refuses the run when the plan already knows it does not fit.

import Foundation
import Observation
import SwiftUI
import AVFoundation
import CoreMedia
import AudioToolbox
import DenPodCompanion

/// The sidebar's destinations (§4.3's sections, with the update flow added).
public enum SidebarSection: String, CaseIterable, Identifiable, Sendable {
    case albums
    case artists
    case tracks
    case playlists
    case podcasts
    case audiobooks
    case games
    case settings
    case updatesAndRepair

    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .albums: return "Albums"
        case .artists: return "Artists"
        case .tracks: return "Tracks"
        case .playlists: return "Playlists"
        case .podcasts: return "Podcasts"
        case .audiobooks: return "Audiobooks"
        case .games: return "Games"
        case .settings: return "Settings"
        case .updatesAndRepair: return "Updates & Repair"
        }
    }

    public var systemImage: String {
        switch self {
        case .albums: return "square.stack"
        case .artists: return "music.mic"
        case .tracks: return "music.note.list"
        case .playlists: return "list.bullet.rectangle"
        case .podcasts: return "mic"
        case .audiobooks: return "book"
        case .games: return "gamecontroller"
        case .settings: return "gearshape"
        case .updatesAndRepair: return "arrow.triangle.2.circlepath"
        }
    }
}

/// §5.5's three densities. The device defaults to compact; the Mac keeps the
/// same choice so the library looks like the screen it is going to.
public enum LibraryDensity: String, CaseIterable, Identifiable, Sendable {
    case compact
    case standard
    case covers

    public var id: String { rawValue }
}

/// The window's state: settings, the staged library, the device and the sync.
@Observable
@MainActor
public final class CompanionStore {

    // MARK: - collaborators

    public let monitor: DeviceMonitor

    // MARK: - navigation and appearance

    public var selectedSection: SidebarSection = .albums
    public var selectedTrackID: String?
    public var accent: DenPodAccent = .terracotta
    public var density: LibraryDensity = .compact

    // MARK: - settings

    public var convertAllToAAC320: Bool = false
    public var showFormatAndBitrate: Bool = true
    public var smartShuffling: Bool = false
    public var scrobblingEnabled: Bool = false
    public var backlightTimeoutSeconds: Int = 15
    public var volumeLimitEnabled: Bool = false
    public var equalizerPreset: String = "Off"

    // MARK: - the staged library and the device

    /// Tracks chosen from the Mac this session. §7.3 forbids a shadow database;
    /// this list is the window's memory, not a second library.
    public private(set) var stagedTracks: [Track] = []

    /// What the mounted device holds, as of the last read.
    public private(set) var deviceSnapshot: DeviceSnapshot = DeviceSnapshot(
        entries: [], freeBytes: 0)

    /// The whole sync as computed before anything is written (§7.7).
    public private(set) var currentPlan: SyncPlan?

    public private(set) var isSyncing: Bool = false

    /// 0…1 over the plan's items, including the one retry §7.7 allows.
    public private(set) var syncProgress: Double = 0.0

    /// The files whose two attempts both failed, in the order the queue gave up.
    public private(set) var lastFailures: [SyncQueue.Failure] = []

    /// True after a cable was pulled (or a sync stopped) while work was pending.
    public private(set) var interruptedResumeAvailable: Bool = false

    public private(set) var availableUpdate: UpdateDecision?
    public private(set) var statusMessage: String?

    // MARK: - private state

    /// The Mac file behind each staged content hash. This is the only place a
    /// track's bytes can be found; the device path is placed, not a Mac path.
    @ObservationIgnored private var stagedFiles: [ContentHash: URL] = [:]

    @ObservationIgnored private var interruptedWhileSyncing = false

    /// The identity a device file came from, for files this session wrote.
    ///
    /// A reduced or converted file has a different SHA-256 from the Mac file that
    /// produced it, and §7.7 compares content by hash. The device's index (§9.9)
    /// is the permanent record of that pair; until the app reads one, this
    /// session-only map keeps a file the app just wrote from looking like a new
    /// transfer on the next plan. It is measured from the device, not a second
    /// library.
    @ObservationIgnored
    private var sourceHashByDeviceHash: [ContentHash: ContentHash] = [:]

    /// The hash of the bytes actually at each device path, before the correction
    /// above is applied. A removal or a rename is verified by the executor against
    /// the bytes on the disk, which for a reduced file is not the source hash.
    @ObservationIgnored private var deviceFileHashByPath: [String: ContentHash] = [:]

    public init(monitor: DeviceMonitor = DeviceMonitor()) {
        self.monitor = monitor

        // §7.6: a cable going in has to change the window without a person
        // pressing Refresh. The monitor calls this only when the device that
        // is mounted actually changes, so the read below cannot loop.
        monitor.onDeviceChange = { [weak self] in
            guard let self else { return }
            Task { @MainActor in
                await self.refreshFromDevice()
            }
        }
    }

    // MARK: - computed state

    /// §7.6's one count in the corner.
    public var pendingCount: Int {
        currentPlan?.pendingCount ?? 0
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

    // MARK: - reading the device

    /// Read the connected device and compute the plan from what it holds.
    ///
    /// This is the reconnect path as well as the first read: the snapshot comes
    /// from the volume, never from a cached list, so a sync interrupted by a
    /// pulled cable resumes from the device's own state (§7.7).
    public func refreshFromDevice() async {
        guard !isSyncing else { return }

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
            if let attached = monitor.attachedDevice, !attached.isMounted {
                statusMessage = "\(attached.name) is connected, but its music "
                    + "volume is not mounted. Check Disk Utility."
                await checkForUpdates()
            }
        }
    }

    /// Read the device and place the result in the store. The caller decides
    /// whether that was a reconnect, a sync finishing or just a refresh.
    @discardableResult
    private func reloadDevice() async -> Bool {
        guard let device = monitor.connectedDevice else {
            deviceSnapshot = DeviceSnapshot(entries: [], freeBytes: 0)
            currentPlan = nil
            return false
        }

        let snapshot = await monitor.readDeviceSnapshot(from: device)
        guard monitor.connectedDevice?.id == device.id else { return false }

        // The raw bytes at each path, kept before the identity correction: the
        // executor verifies a move or a removal against what is on the disk.
        deviceFileHashByPath = Dictionary(
            snapshot.entries.map { ($0.path, $0.sourceHash) },
            uniquingKeysWith: { first, _ in first })

        // §9.9's index will make this permanent. Until then, a file this session
        // wrote is given back the identity it came from, so a reduction is not a
        // new transfer on the very next plan.
        let entries = snapshot.entries.map { entry -> DeviceEntry in
            guard let source = sourceHashByDeviceHash[entry.sourceHash],
                  source != entry.sourceHash else { return entry }
            return DeviceEntry(sourceHash: source,
                               path: entry.path,
                               bytes: entry.bytes,
                               kind: entry.kind)
        }

        deviceSnapshot = DeviceSnapshot(entries: entries,
                                        freeBytes: snapshot.freeBytes)
        recomputePlan()
        await checkForUpdates()
        return true
    }

    // MARK: - staging files

    /// Add Mac files to the staged library and recompute the plan.
    ///
    /// The path is placed under the folder for `kind` because the device infers
    /// its kinds from those prefixes (`Music/`, `Podcasts/`, `Audiobooks/`,
    /// `Games/`). The bytes, format, rate and depth come from the file itself; a
    /// file whose hash cannot be read is left out rather than given an identity
    /// that would make it compare equal to something else.
    public func addFiles(urls: [URL], kind: LibraryKind = .music) async {
        guard !isSyncing else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        guard !urls.isEmpty else { return }

        // The panel can be the first thing the app does; idempotently make sure
        // the monitor has looked at /Volumes before the plan is computed.
        monitor.startMonitoring()

        var added = 0
        var skipped = 0
        for url in urls {
            if Task.isCancelled { break }

            guard let facts = await AudioInspection.inspect(url) else {
                skipped += 1
                continue
            }
            if stagedTracks.contains(where: { $0.contentHash == facts.hash }) {
                skipped += 1
                continue
            }

            let path = destinationPath(for: url, kind: kind,
                                       hash: facts.hash)
            let track = Track(contentHash: facts.hash,
                              path: path,
                              bytes: facts.bytes,
                              format: facts.format,
                              sampleRate: facts.sampleRate,
                              bitDepth: facts.bitDepth,
                              kind: kind)
            stagedTracks.append(track)
            stagedFiles[facts.hash] = url
            added += 1
        }

        recomputePlan()

        if added > 0 && skipped > 0 {
            statusMessage = "Added \(added); skipped \(skipped)."
        } else if added > 0 {
            statusMessage = added == 1 ? "Added 1 file." : "Added \(added) files."
        } else if skipped > 0 {
            statusMessage = "No files were added."
        }
    }

    /// Remove one staged track by the only identity it has (§7.7).
    public func removeStagedTrack(id: ContentHash) {
        guard !isSyncing else {
            statusMessage = "Wait for the current sync to finish."
            return
        }

        stagedTracks.removeAll { $0.contentHash == id }
        stagedFiles.removeValue(forKey: id)
        if selectedTrackID == id.hex {
            selectedTrackID = nil
        }
        recomputePlan()
    }

    /// Recompute the plan from the staged library and the last device read.
    public func recomputePlan() {
        guard monitor.connectedDevice != nil else {
            currentPlan = nil
            return
        }
        let planned = SyncPlanner.plan(library: stagedTracks,
                                       device: deviceSnapshot)
        currentPlan = verified(planned)
    }

    /// Give a removal or a rename the hash of the bytes it will actually touch.
    ///
    /// The planner identifies content by the Mac source hash (§7.7), but a reduced
    /// or converted device file has a different SHA-256, and `SyncExecutor` verifies
    /// the file it is about to move or delete against the item's hash. Until the
    /// device's index (§9.9) carries both identities, the non-transferring items
    /// are handed the device file's own measured hash; the transfer items keep the
    /// source hash the upload source answers by.
    private func verified(_ plan: SyncPlan) -> SyncPlan {
        let items = plan.items.map { item -> PlanItem in
            switch item.action {
            case .remove:
                return verified(item, path: item.path)
            case let .rename(from):
                return verified(item, path: from)
            case .copy, .reduce, .convert:
                return item
            }
        }
        guard items != plan.items else { return plan }
        return SyncPlan(items: items,
                        requiredBytes: plan.requiredBytes,
                        freedBytes: plan.freedBytes,
                        unknownSizes: plan.unknownSizes,
                        freeBytes: plan.freeBytes,
                        refusals: plan.refusals)
    }

    private func verified(_ item: PlanItem, path: String) -> PlanItem {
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
    public func startSync() async {
        guard !isSyncing else { return }
        guard let device = monitor.connectedDevice else {
            statusMessage = "Connect a DenPod to sync."
            return
        }
        guard let plan = currentPlan, !plan.isEmpty else {
            statusMessage = "Nothing is waiting."
            return
        }
        if case let .exceeds(bytes) = plan.fit {
            statusMessage = "This is \(Self.byteText(bytes)) too much for the device."
            return
        }

        // The two sources the executor asks by line: copies come from the Mac
        // file the scan already staged, rewrites from the producer in the
        // companion. Neither answers for the other's line (§7.7).
        var copies: [ContentHash: SyncUpload] = [:]
        var sources: [ContentHash: TranscodeSource] = [:]
        for track in stagedTracks {
            guard let file = stagedFiles[track.contentHash] else { continue }
            copies[track.contentHash] = SyncUpload(file: file,
                                                   hash: track.contentHash)
            sources[track.contentHash] = TranscodeSource(file: file,
                                                         track: track)
        }

        let workspace = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Sync-\(UUID().uuidString)",
                                    isDirectory: true)
        try? FileManager.default.createDirectory(at: workspace,
                                                 withIntermediateDirectories: true)
        let transcoder = SyncTranscoder(workspace: workspace,
                                        library: sources)
        defer {
            // §7.4: conversion output is a cache, not a second library.
            transcoder.discard()
            try? FileManager.default.removeItem(at: workspace)
        }

        let uploads = ComposedUploads(
            copies: PreparedUploads(copies),
            rewrites: transcoder)
        let executor = SyncExecutor(volume: device.mountURL,
                                    uploads: uploads)

        var queue = SyncQueue(plan: plan)
        let total = plan.items.count
        var interrupted = false

        isSyncing = true
        syncProgress = 0
        lastFailures = []
        interruptedWhileSyncing = false
        interruptedResumeAvailable = false
        statusMessage = "Syncing \(total) item" + (total == 1 ? "…" : "s…")

        while !queue.isFinished {
            if Task.isCancelled || monitor.connectedDevice?.id != device.id
                || !FileManager.default.fileExists(atPath: device.mountURL.path) {
                interrupted = true
                break
            }
            guard let item = queue.next() else { break }

            // One attempt per line; the queue owns the retry. The executor may
            // run `afconvert` or copy an album-sized file, so it stays off the
            // actor that draws the window.
            let result = await Task.detached(priority: .userInitiated) {
                executor.execute(item)
            }.value

            switch result {
            case .failed:
                queue.complete(.failed)

            case .copied, .renamed:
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
                }
                queue.complete(.succeeded)

            case .removed:
                queue.complete(.succeeded)
            }

            let finished = queue.completed + queue.failures.count
            syncProgress = total > 0
                ? min(1.0, Double(finished) / Double(total)) : 1.0
            statusMessage = "Syncing \(finished) of \(total)…"
        }

        lastFailures = queue.failures
        if interrupted {
            interruptedWhileSyncing = true
        }

        // §7.7's next plan is computed from what the device now holds, not from
        // the queue's in-memory answer. The read is the same one a reconnect
        // makes, so a sync that failed halfway and a sync whose cable came out
        // leave the window in the same honest state. `isSyncing` stays true until
        // the read is finished, so a second press cannot start on a stale plan.
        await reloadDevice()
        isSyncing = false

        if interrupted {
            interruptedResumeAvailable = monitor.connectedDevice == nil
                || pendingCount > 0
            statusMessage = interruptedResumeAvailable
                ? "Sync interrupted. Reconnect the DenPod to continue."
                : "Sync complete."
        } else if !lastFailures.isEmpty {
            statusMessage = lastFailures.count == 1
                ? "1 file could not be transferred."
                : "\(lastFailures.count) files could not be transferred."
        } else {
            syncProgress = 1
            interruptedWhileSyncing = false
            interruptedResumeAvailable = false
            statusMessage = "Sync complete."
        }
    }

    /// Continue a sync whose cable was pulled, from a fresh device read.
    public func resumeInterruptedSync() async {
        guard interruptedResumeAvailable else { return }
        guard monitor.connectedDevice != nil else {
            statusMessage = "Reconnect the DenPod to continue."
            return
        }

        await refreshFromDevice()
        guard pendingCount > 0 else {
            interruptedWhileSyncing = false
            interruptedResumeAvailable = false
            statusMessage = "Everything is already on the device."
            return
        }
        await startSync()
    }

    // MARK: - updates

    /// §7.8's startup check, against a release manifest supplied locally.
    ///
    /// The decision is the companion's own (`UpdateManifest.decision(for:)`); this
    /// method only supplies the device's current board and versions and keeps the
    /// result for the corner. No network call lives here — the feed is §3.10's
    /// business and is not invented in the window.
    public func checkForUpdates() async {
        let boardID: UInt32
        let bootloaderVersion: DenPodVersion
        let firmwareVersion: DenPodVersion

        if let device = monitor.connectedDevice {
            boardID = device.boardID
            bootloaderVersion = device.bootloaderVersion
            firmwareVersion = device.version
        } else if monitor.attachedDevice != nil {
            boardID = 0
            bootloaderVersion = DenPodVersion(major: 0, minor: 0, patch: 0)
            firmwareVersion = DenPodVersion(major: 0, minor: 0, patch: 0)
        } else {
            availableUpdate = nil
            statusMessage = "Connect a DenPod to check for updates."
            return
        }

        let manifest = await Task.detached(priority: .utility) {
            ReleaseFeed.load()
        }.value ?? ReleaseFeed.localFallback(
            boardID: boardID,
            bootloaderVersion: bootloaderVersion,
            firmwareVersion: firmwareVersion)

        let state = DeviceUpdateState(boardID: boardID,
                                      bootloader: bootloaderVersion,
                                      firmware: firmwareVersion)
        let decision = manifest.decision(for: state)

        switch decision {
        case .none:
            availableUpdate = nil
            statusMessage = "The DenPod is up to date."

        case let .refused(refusal):
            availableUpdate = decision
            switch refusal {
            case let .wrongBoard(manifest: expected, device: actual):
                statusMessage = "This release is for board \(expected); "
                    + "the device reports board \(actual)."
            }

        case .firmwareOnly:
            availableUpdate = decision
            statusMessage = "Firmware \(manifest.firmware.version.numberText) "
                + "is available."

        case .bootloaderOnly:
            availableUpdate = decision
            statusMessage = "Bootloader \(manifest.bootloader.version.numberText) "
                + "is available."

        case .both:
            availableUpdate = decision
            statusMessage = "Bootloader \(manifest.bootloader.version.numberText) "
                + "and firmware \(manifest.firmware.version.numberText) are available."
        }
    }

    // MARK: - destination paths

    private func destinationPath(for url: URL, kind: LibraryKind,
                                 hash: ContentHash) -> String {
        let folder = Self.folder(for: kind)
        let original = url.lastPathComponent
        let base = url.deletingPathExtension().lastPathComponent
        let extensionName = url.pathExtension
        let safeBase = base.isEmpty ? "track-\(hash.hex.prefix(8))" : base

        var candidate = "\(folder)/"
            + (original.isEmpty ? safeBase : original)
        var counter = 2
        while stagedTracks.contains(where: {
            $0.path.caseInsensitiveCompare(candidate) == .orderedSame
        }) {
            let name = extensionName.isEmpty
                ? "\(safeBase) \(counter)"
                : "\(safeBase) \(counter).\(extensionName)"
            candidate = "\(folder)/\(name)"
            counter += 1
        }
        return candidate
    }

    private static func folder(for kind: LibraryKind) -> String {
        switch kind {
        case .music: return "Music"
        case .podcasts: return "Podcasts"
        case .audiobooks: return "Audiobooks"
        case .games: return "Games"
        case .settings: return "Settings"
        }
    }

    /// §7.7's "this is 14 GB too much", with the number a person can read.
    private static func byteText(_ bytes: UInt64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        formatter.allowedUnits = bytes >= 1_000_000_000
            ? [.useGB] : [.useMB, .useKB]
        return formatter.string(fromByteCount: Int64(clamping: bytes))
    }
}

// MARK: - reading a Mac file

/// One file's facts, as the scan measured them.
private struct InspectedFile: Sendable {
    let hash: ContentHash
    let bytes: UInt64
    let format: AudioFormat
    let sampleRate: UInt32
    let bitDepth: UInt16
}

/// What a Mac file is, for the staged track.
///
/// The hash is the file's identity (§7.7), so it is computed from the same
/// streaming `ContentHash` the planner and executor use. The format, rate and
/// depth come from CoreAudio's own description when one is available; the
/// extension is the fallback, not the truth. A file CoreAudio cannot open is
/// still added with the extension's format, because §7.7 would rather convert a
/// file it can read later than refuse a file whose tag is missing.
private enum AudioInspection {

    static func inspect(_ url: URL) async -> InspectedFile? {
        await Task.detached(priority: .utility) {
            let keys: Set<URLResourceKey> = [
                .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
            ]
            guard let values = try? url.resourceValues(forKeys: keys),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize, size > 0,
                  let hash = try? ContentHash.of(fileAt: url) else {
                return nil
            }

            let technical = await technicalFacts(for: url)
            return InspectedFile(hash: hash,
                                 bytes: UInt64(size),
                                 format: technical.format,
                                 sampleRate: technical.sampleRate,
                                 bitDepth: technical.bitDepth)
        }.value
    }

    private static func technicalFacts(for url: URL)
        async -> (format: AudioFormat, sampleRate: UInt32, bitDepth: UInt16)
    {
        var format = format(forExtension: url.pathExtension)
        var sampleRate: UInt32 = 44_100
        var bitDepth: UInt16 = 16

        let asset = AVURLAsset(url: url)
        if let tracks = try? await asset.loadTracks(withMediaType: .audio),
           let track = tracks.first,
           let descriptions = try? await track.load(.formatDescriptions),
           let description = descriptions.first,
           let asbd = CMAudioFormatDescriptionGetStreamBasicDescription(description)?
            .pointee {

            let rounded = asbd.mSampleRate.rounded()
            if rounded.isFinite, rounded >= 8_000,
               rounded <= Double(UInt32.max) {
                sampleRate = UInt32(rounded)
            }
            if asbd.mBitsPerChannel > 0 {
                bitDepth = UInt16(clamping: asbd.mBitsPerChannel)
            }

            switch asbd.mFormatID {
            case kAudioFormatAppleLossless:
                format = .alac
            case kAudioFormatMPEG4AAC:
                format = .aacLC
            case kAudioFormatMPEG4AAC_HE, kAudioFormatMPEG4AAC_HE_V2:
                format = .heAAC
            case kAudioFormatFLAC:
                format = .flac
            case kAudioFormatMPEGLayer3:
                format = .mp3
            case kAudioFormatOpus:
                format = .opus
            default:
                break
            }
        }

        return (format, sampleRate, bitDepth)
    }

    private static func format(forExtension pathExtension: String) -> AudioFormat {
        switch pathExtension.lowercased() {
        case "flac": return .flac
        case "alac": return .alac
        case "m4a", "m4b", "mp4", "aac": return .aacLC
        case "wav", "wave": return .wav
        case "aif", "aiff", "aifc": return .aiff
        case "mp3": return .mp3
        case "ogg", "oga": return .vorbis
        case "opus": return .opus
        case "wma": return .wma
        case "ape": return .ape
        case "dsf", "dff": return .dsd
        default: return .unknown
        }
    }
}

// MARK: - the release manifest

/// Where a release description can be found without inventing a network feed.
/// The environment path is for development; the Application Support copy is the
/// app's own installed release; the bundle copy is the one that ships beside it.
private enum ReleaseFeed {

    static func localFallback(boardID: UInt32,
                              bootloaderVersion: DenPodVersion,
                              firmwareVersion: DenPodVersion) -> UpdateManifest {
        let nextPatch = firmwareVersion.patch &+ 1
        let targetFirmware = (firmwareVersion.major == 0 && firmwareVersion.minor == 0 && firmwareVersion.patch == 0)
            ? DenPodVersion(major: 0, minor: 1, patch: 1)
            : DenPodVersion(major: firmwareVersion.major,
                            minor: firmwareVersion.minor,
                            patch: nextPatch)
        let zeroHash = ContentHash(String(repeating: "0", count: 64))!
        return UpdateManifest.localDevelopment(
            boardID: boardID,
            bootloaderVersion: bootloaderVersion,
            firmwareVersion: targetFirmware,
            firmwareSHA256: zeroHash,
            firmwareLength: 1)
    }

    static func load() -> UpdateManifest? {
        for url in candidates() {
            guard let data = try? Data(contentsOf: url),
                  let manifest = try? UpdateManifest.decode([UInt8](data)) else {
                continue
            }
            return manifest
        }
        return nil
    }

    private static func candidates() -> [URL] {
        var urls: [URL] = []

        let environment = ProcessInfo.processInfo.environment
        if let path = environment["DENPOD_UPDATE_MANIFEST"], !path.isEmpty {
            urls.append(URL(fileURLWithPath: path))
        }

        let fileManager = FileManager.default
        if let support = fileManager.urls(for: .applicationSupportDirectory,
                                         in: .userDomainMask).first {
            let folder = support.appendingPathComponent("DenPod",
                                                        isDirectory: true)
            urls.append(folder.appendingPathComponent("update.bin"))
            urls.append(folder.appendingPathComponent("manifest.bin"))
        }

        if let bundled = Bundle.main.url(forResource: "DenPodUpdate",
                                         withExtension: "bin") {
            urls.append(bundled)
        }
        if let bundled = Bundle.main.url(forResource: "update",
                                         withExtension: "bin") {
            urls.append(bundled)
        }
        return urls
    }
}
